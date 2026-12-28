#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_NAVMESHDISKCACHE_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_NAVMESHDISKCACHE_H

#include "navmeshdata.hpp"
#include "offmeshconnection.hpp"
#include "tileposition.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/interprocess/sync/file_lock.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

namespace DetourNavigator
{
    class RecastMesh;
    struct Settings;

    // Keeps the tiles of the navigation mesh on the disk, so that they don't have to be built again in the next session.
    // A tile is found by the hash of everything it is built from, so the result is always the same as without the cache.
    class NavMeshDiskCache
    {
    public:
        using Key = std::array<unsigned char, 32>;

        // Only one process can use the directory at a time, for the others the cache stays empty
        NavMeshDiskCache(const std::string& directory, std::uint64_t maxSize);

        static Key makeKey(const osg::Vec3f& agentHalfExtents, const TilePosition& tile, const RecastMesh& recastMesh,
            const std::vector<OffMeshConnection>& offMeshConnections, const Settings& settings);

        // The data is null if there is nothing to walk on in this tile
        std::optional<NavMeshData> get(const Key& key);

        void set(const Key& key, const NavMeshData& data);

    private:
        // The index file is a list of these
        struct Entry
        {
            Key mKey{};
            std::uint64_t mOffset = 0;
            std::uint32_t mSize = 0;
            std::uint32_t mPackedSize = 0;
            std::uint32_t mChecksum = 0;
            std::uint32_t mReserved = 0;
        };

        const boost::filesystem::path mDirectory;
        const std::uint64_t mMaxSize;
        std::mutex mMutex;
        bool mOpened = false;
        boost::interprocess::file_lock mLock;
        boost::filesystem::fstream mTiles;
        boost::filesystem::fstream mIndex;
        std::uint64_t mTilesSize = 0;
        std::map<Key, Entry> mEntries;

        static std::uint32_t getChecksum(const Entry& entry, const std::vector<char>& packed);
        void open();
        void close(const char* reason);
    };
}

#endif
