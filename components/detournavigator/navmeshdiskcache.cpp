#include "navmeshdiskcache.hpp"

#include "recastmesh.hpp"
#include "settings.hpp"

#include <components/debug/debuglog.hpp>

#include <extern/PicoSHA2/picosha2.h>

#include <boost/filesystem/operations.hpp>

#include <DetourAlloc.h>
#include <DetourNavMesh.h>

#include <lz4.h>

#include <cstring>
#include <type_traits>

namespace DetourNavigator
{
    namespace
    {
        struct IndexHeader
        {
            char mMagic[8] = { 'n', 'a', 'v', 'm', 'e', 's', 'h', 0 };
            // To be increased when the same input leads to other tiles, or when the files change
            std::uint32_t mVersion = 1;
            std::uint32_t mDetourVersion = DT_NAVMESH_VERSION;
        };

        constexpr std::uint32_t sMaxTileSize = 64 * 1024 * 1024;

        class Hash
        {
        public:
            template <class T>
            void add(const T& value)
            {
                static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
                addBytes(&value, sizeof(value));
            }

            template <class T>
            void add(const std::vector<T>& values)
            {
                static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
                add(static_cast<std::uint64_t>(values.size()));
                addBytes(values.data(), values.size() * sizeof(T));
            }

            void add(const osg::Vec3f& v)
            {
                add(v.x());
                add(v.y());
                add(v.z());
            }

            // The fourth component is not used and can be anything
            void add(const btVector3& v)
            {
                add(v.x());
                add(v.y());
                add(v.z());
            }

            NavMeshDiskCache::Key get()
            {
                mHasher.finish();
                NavMeshDiskCache::Key result;
                mHasher.get_hash_bytes(result.begin(), result.end());
                return result;
            }

        private:
            picosha2::hash256_one_by_one mHasher;

            void addBytes(const void* data, std::size_t size)
            {
                const auto begin = static_cast<const unsigned char*>(data);
                mHasher.process(begin, begin + size);
            }
        };
    }

    NavMeshDiskCache::NavMeshDiskCache(const std::string& directory, std::uint64_t maxSize)
        : mDirectory(directory)
        , mMaxSize(maxSize)
    {
    }

    NavMeshDiskCache::Key NavMeshDiskCache::makeKey(const osg::Vec3f& agentHalfExtents, const TilePosition& tile,
        const RecastMesh& recastMesh, const std::vector<OffMeshConnection>& offMeshConnections, const Settings& settings)
    {
        Hash hash;
        hash.add(settings.mCellHeight);
        hash.add(settings.mCellSize);
        hash.add(settings.mDetailSampleDist);
        hash.add(settings.mDetailSampleMaxError);
        hash.add(settings.mMaxClimb);
        hash.add(settings.mMaxSimplificationError);
        hash.add(settings.mMaxSlope);
        hash.add(settings.mRecastScaleFactor);
        hash.add(settings.mSwimHeightScale);
        hash.add(settings.mBorderSize);
        hash.add(settings.mMaxEdgeLen);
        hash.add(settings.mMaxVertsPerPoly);
        hash.add(settings.mRegionMergeSize);
        hash.add(settings.mRegionMinSize);
        hash.add(settings.mTileSize);
        hash.add(agentHalfExtents);
        hash.add(tile.x());
        hash.add(tile.y());
        hash.add(recastMesh.getIndices());
        hash.add(recastMesh.getVertices());
        hash.add(recastMesh.getAreaTypes());
        hash.add(static_cast<std::uint64_t>(recastMesh.getWater().size()));
        for (const RecastMesh::Water& water : recastMesh.getWater())
        {
            hash.add(water.mCellSize);
            hash.add(water.mTransform.getOrigin());
            for (int i = 0; i < 3; ++i)
                hash.add(water.mTransform.getBasis()[i]);
        }
        hash.add(static_cast<std::uint64_t>(offMeshConnections.size()));
        for (const OffMeshConnection& connection : offMeshConnections)
        {
            hash.add(connection.mStart);
            hash.add(connection.mEnd);
            hash.add(connection.mAreaType);
        }
        return hash.get();
    }

    // Only has to notice a damaged file
    std::uint32_t NavMeshDiskCache::getChecksum(const Entry& entry, const std::vector<char>& packed)
    {
        std::uint32_t result = 2166136261u;
        const auto add = [&](const void* data, std::size_t size) {
            for (std::size_t i = 0; i < size; ++i)
                result = (result ^ static_cast<const unsigned char*>(data)[i]) * 16777619u;
        };
        add(entry.mKey.data(), entry.mKey.size());
        add(&entry.mSize, sizeof(entry.mSize));
        add(packed.data(), packed.size());
        return result;
    }

    std::optional<NavMeshData> NavMeshDiskCache::get(const Key& key)
    {
        Entry entry;
        std::vector<char> packed;
        {
            const std::lock_guard<std::mutex> lock(mMutex);
            open();
            const auto found = mEntries.find(key);
            if (found == mEntries.end())
                return std::nullopt;
            entry = found->second;
            packed.resize(entry.mPackedSize);
            mTiles.seekg(static_cast<std::streamoff>(entry.mOffset));
            mTiles.read(packed.data(), static_cast<std::streamsize>(packed.size()));
            if (!mTiles)
            {
                close("a tile can't be read");
                return std::nullopt;
            }
            if (getChecksum(entry, packed) != entry.mChecksum)
            {
                mEntries.erase(found);
                return std::nullopt;
            }
        }
        if (entry.mSize == 0)
            return NavMeshData(nullptr, 0);
        NavMeshData result(
            static_cast<unsigned char*>(dtAlloc(entry.mSize, DT_ALLOC_PERM)), static_cast<int>(entry.mSize));
        if (!result.mValue
            || LZ4_decompress_safe(packed.data(), reinterpret_cast<char*>(result.mValue.get()),
                   static_cast<int>(packed.size()), result.mSize)
                != result.mSize)
            return std::nullopt;
        return result;
    }

    void NavMeshDiskCache::set(const Key& key, const NavMeshData& data)
    {
        Entry entry;
        entry.mKey = key;
        std::vector<char> packed;
        if (data.mValue)
        {
            packed.resize(static_cast<std::size_t>(LZ4_compressBound(data.mSize)));
            const int size = LZ4_compress_default(reinterpret_cast<const char*>(data.mValue.get()), packed.data(),
                data.mSize, static_cast<int>(packed.size()));
            if (size <= 0)
                return;
            packed.resize(static_cast<std::size_t>(size));
            entry.mSize = static_cast<std::uint32_t>(data.mSize);
        }
        entry.mPackedSize = static_cast<std::uint32_t>(packed.size());
        entry.mChecksum = getChecksum(entry, packed);

        const std::lock_guard<std::mutex> lock(mMutex);
        open();
        if (!mTiles.is_open() || mTilesSize + packed.size() > mMaxSize || mEntries.count(key) > 0)
            return;
        entry.mOffset = mTilesSize;
        mTiles.seekp(static_cast<std::streamoff>(entry.mOffset));
        mTiles.write(packed.data(), static_cast<std::streamsize>(packed.size()));
        mIndex.write(reinterpret_cast<const char*>(&entry), sizeof(entry));
        if (!mTiles || !mIndex)
        {
            close("a tile can't be written");
            return;
        }
        mTilesSize += packed.size();
        mEntries.emplace(key, entry);
    }

    // Called by the first thread that needs a tile, so the start of the game doesn't have to wait
    void NavMeshDiskCache::open()
    {
        if (mOpened)
            return;
        mOpened = true;
        try
        {
            boost::filesystem::create_directories(mDirectory);
            const boost::filesystem::path lockPath = mDirectory / "lock";
            boost::filesystem::ofstream(lockPath, std::ios::binary | std::ios::app).close();
            mLock = boost::interprocess::file_lock(lockPath.c_str());
            if (!mLock.try_lock())
                return close("another process is using it");

            const boost::filesystem::path tilesPath = mDirectory / "tiles";
            const boost::filesystem::path indexPath = mDirectory / "index";
            constexpr auto mode = std::ios::binary | std::ios::in | std::ios::out;
            const IndexHeader expected;
            boost::system::error_code error;
            const std::uint64_t tilesSize = boost::filesystem::file_size(tilesPath, error);
            const std::uint64_t indexSize = error ? 0 : boost::filesystem::file_size(indexPath, error);
            // When the files are full, start again. Many of the tiles may belong to places nobody visits anymore.
            if (!error && indexSize >= sizeof(IndexHeader) && tilesSize < mMaxSize - mMaxSize / 50)
            {
                mTiles.open(tilesPath, mode);
                mIndex.open(indexPath, mode);
                IndexHeader header;
                mIndex.read(reinterpret_cast<char*>(&header), sizeof(header));
                if (mTiles && mIndex && std::memcmp(&header, &expected, sizeof(expected)) == 0)
                {
                    std::vector<Entry> entries((indexSize - sizeof(header)) / sizeof(Entry));
                    mIndex.read(reinterpret_cast<char*>(entries.data()),
                        static_cast<std::streamsize>(entries.size() * sizeof(Entry)));
                    for (const Entry& entry : entries)
                        if (entry.mOffset + entry.mPackedSize <= tilesSize && entry.mSize < sMaxTileSize)
                            mEntries.insert_or_assign(entry.mKey, entry);
                    // An entry can be incomplete after a crash
                    mIndex.seekp(static_cast<std::streamoff>(sizeof(header) + entries.size() * sizeof(Entry)));
                    mTilesSize = tilesSize;
                }
            }
            if (mTilesSize == 0)
            {
                mEntries.clear();
                for (boost::filesystem::fstream* file : { &mTiles, &mIndex })
                {
                    if (file->is_open())
                        file->close();
                    file->clear();
                }
                mTiles.open(tilesPath, mode | std::ios::trunc);
                mIndex.open(indexPath, mode | std::ios::trunc);
                mIndex.write(reinterpret_cast<const char*>(&expected), sizeof(expected));
            }
            if (!mTiles || !mIndex)
                return close("the files can't be opened");
            Log(Debug::Info) << "Navigation mesh cache: " << mEntries.size() << " tiles, " << mTilesSize / (1024 * 1024)
                             << " MB";
        }
        catch (const std::exception& e)
        {
            close(e.what());
        }
    }

    void NavMeshDiskCache::close(const char* reason)
    {
        Log(Debug::Warning) << "Navigation mesh cache " << mDirectory << " is off: " << reason;
        mTiles.close();
        mIndex.close();
        mEntries.clear();
    }
}
