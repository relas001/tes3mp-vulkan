#include "makenavmesh.hpp"
#include "debug.hpp"
#include "exceptions.hpp"
#include "movingtiles.hpp"
#include "recastmesh.hpp"
#include "settings.hpp"
#include "navmeshdiskcache.hpp"
#include "settingsutils.hpp"
#include "sharednavmesh.hpp"
#include "flags.hpp"
#include "navmeshtilescache.hpp"

#include <components/misc/convert.hpp>

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <Recast.h>
#include <RecastAlloc.h>

#include <components/debug/debuglog.hpp>

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <limits>
#include <array>

namespace
{
    using namespace DetourNavigator;

    void initPolyMeshDetail(rcPolyMeshDetail& value)
    {
        value.meshes = nullptr;
        value.verts = nullptr;
        value.tris = nullptr;
    }

    struct PolyMeshDetailStackDeleter
    {
        void operator ()(rcPolyMeshDetail* value) const
        {
            rcFree(value->meshes);
            rcFree(value->verts);
            rcFree(value->tris);
        }
    };

    using PolyMeshDetailStackPtr = std::unique_ptr<rcPolyMeshDetail, PolyMeshDetailStackDeleter>;

    struct WaterBounds
    {
        osg::Vec3f mMin;
        osg::Vec3f mMax;
    };

    WaterBounds getWaterBounds(const RecastMesh::Water& water, const Settings& settings,
        const osg::Vec3f& agentHalfExtents)
    {
        if (water.mCellSize == std::numeric_limits<int>::max())
        {
            const auto transform = getSwimLevelTransform(settings, water.mTransform, agentHalfExtents.z());
            const auto min = toNavMeshCoordinates(settings, Misc::Convert::makeOsgVec3f(transform(btVector3(-1, -1, 0))));
            const auto max = toNavMeshCoordinates(settings, Misc::Convert::makeOsgVec3f(transform(btVector3(1, 1, 0))));
            return WaterBounds {
                osg::Vec3f(-std::numeric_limits<float>::max(), min.y(), -std::numeric_limits<float>::max()),
                osg::Vec3f(std::numeric_limits<float>::max(), max.y(), std::numeric_limits<float>::max())
            };
        }
        else
        {
            const auto transform = getSwimLevelTransform(settings, water.mTransform, agentHalfExtents.z());
            const auto halfCellSize = water.mCellSize / 2.0f;
            return WaterBounds {
                toNavMeshCoordinates(settings, Misc::Convert::makeOsgVec3f(transform(btVector3(-halfCellSize, -halfCellSize, 0)))),
                toNavMeshCoordinates(settings, Misc::Convert::makeOsgVec3f(transform(btVector3(halfCellSize, halfCellSize, 0))))
            };
        }
    }

    std::vector<float> getOffMeshVerts(const std::vector<OffMeshConnection>& connections)
    {
        std::vector<float> result;

        result.reserve(connections.size() * 6);

        const auto add = [&] (const osg::Vec3f& v)
        {
            result.push_back(v.x());
            result.push_back(v.y());
            result.push_back(v.z());
        };

        for (const auto& v : connections)
        {
            add(v.mStart);
            add(v.mEnd);
        }

        return result;
    }

    Flag getFlag(AreaType areaType)
    {
        switch (areaType)
        {
            case AreaType_null:
                return Flag_none;
            case AreaType_ground:
                return Flag_walk;
            case AreaType_water:
                return Flag_swim;
            case AreaType_door:
                return Flag_openDoor;
            case AreaType_pathgrid:
                return Flag_usePathgrid;
        }
        return Flag_none;
    }

    std::vector<unsigned char> getOffMeshConAreas(const std::vector<OffMeshConnection>& connections)
    {
        std::vector<unsigned char> result;
        result.reserve(connections.size());
        std::transform(connections.begin(), connections.end(), std::back_inserter(result),
                       [] (const OffMeshConnection& v) { return v.mAreaType; });
        return result;
    }

    std::vector<unsigned short> getOffMeshFlags(const std::vector<OffMeshConnection>& connections)
    {
        std::vector<unsigned short> result;
        result.reserve(connections.size());
        std::transform(connections.begin(), connections.end(), std::back_inserter(result),
                       [] (const OffMeshConnection& v) { return getFlag(v.mAreaType); });
        return result;
    }

    rcConfig makeConfig(const osg::Vec3f& agentHalfExtents, const osg::Vec3f& boundsMin, const osg::Vec3f& boundsMax,
        const Settings& settings)
    {
        rcConfig config;

        config.cs = settings.mCellSize;
        config.ch = settings.mCellHeight;
        config.walkableSlopeAngle = settings.mMaxSlope;
        config.walkableHeight = static_cast<int>(std::ceil(getHeight(settings, agentHalfExtents) / config.ch));
        config.walkableClimb = static_cast<int>(std::floor(getMaxClimb(settings) / config.ch));
        config.walkableRadius = static_cast<int>(std::ceil(getRadius(settings, agentHalfExtents) / config.cs));
        config.maxEdgeLen = static_cast<int>(std::round(settings.mMaxEdgeLen / config.cs));
        config.maxSimplificationError = settings.mMaxSimplificationError;
        config.minRegionArea = settings.mRegionMinSize * settings.mRegionMinSize;
        config.mergeRegionArea = settings.mRegionMergeSize * settings.mRegionMergeSize;
        config.maxVertsPerPoly = settings.mMaxVertsPerPoly;
        config.detailSampleDist = settings.mDetailSampleDist < 0.9f ? 0 : config.cs * settings.mDetailSampleDist;
        config.detailSampleMaxError = config.ch * settings.mDetailSampleMaxError;
        config.borderSize = settings.mBorderSize;
        config.width = settings.mTileSize + config.borderSize * 2;
        config.height = settings.mTileSize + config.borderSize * 2;
        rcVcopy(config.bmin, boundsMin.ptr());
        rcVcopy(config.bmax, boundsMax.ptr());
        config.bmin[0] -= getBorderSize(settings);
        config.bmin[2] -= getBorderSize(settings);
        config.bmax[0] += getBorderSize(settings);
        config.bmax[2] += getBorderSize(settings);
        config.tileSize = settings.mTileSize;

        return config;
    }

    void createHeightfield(rcContext& context, rcHeightfield& solid, const rcConfig& config)
    {
        const auto result = rcCreateHeightfield(&context, solid, config.width, config.height, config.bmin, config.bmax,
            config.cs, config.ch);

        if (!result)
            throw NavigatorException("Failed to create heightfield for navmesh");
    }

    bool rasterizeSolidObjectsTriangles(rcContext& context, const std::vector<float>& vertices,
        const std::vector<int>& indices, const std::vector<AreaType>& areaTypes, const rcConfig& config,
        rcHeightfield& solid)
    {
        std::vector<unsigned char> areas(areaTypes.begin(), areaTypes.end());

        rcClearUnwalkableTriangles(
            &context,
            config.walkableSlopeAngle,
            vertices.data(),
            static_cast<int>(vertices.size() / 3),
            indices.data(),
            static_cast<int>(areas.size()),
            areas.data()
        );

        return rcRasterizeTriangles(
            &context,
            vertices.data(),
            static_cast<int>(vertices.size() / 3),
            indices.data(),
            areas.data(),
            static_cast<int>(areas.size()),
            solid,
            config.walkableClimb
        );
    }

    void rasterizeWaterTriangles(rcContext& context, const osg::Vec3f& agentHalfExtents,
        const std::vector<RecastMesh::Water>& waters, const Settings& settings, const rcConfig& config,
        rcHeightfield& solid)
    {
        const std::array<unsigned char, 2> areas {{AreaType_water, AreaType_water}};

        for (const auto& water : waters)
        {
            const auto bounds = getWaterBounds(water, settings, agentHalfExtents);

            const osg::Vec2f tileBoundsMin(
                std::min(config.bmax[0], std::max(config.bmin[0], bounds.mMin.x())),
                std::min(config.bmax[2], std::max(config.bmin[2], bounds.mMin.z()))
            );
            const osg::Vec2f tileBoundsMax(
                std::min(config.bmax[0], std::max(config.bmin[0], bounds.mMax.x())),
                std::min(config.bmax[2], std::max(config.bmin[2], bounds.mMax.z()))
            );

            if (tileBoundsMax == tileBoundsMin)
                continue;

            const std::array<osg::Vec3f, 4> vertices {{
                osg::Vec3f(tileBoundsMin.x(), bounds.mMin.y(), tileBoundsMin.y()),
                osg::Vec3f(tileBoundsMin.x(), bounds.mMin.y(), tileBoundsMax.y()),
                osg::Vec3f(tileBoundsMax.x(), bounds.mMin.y(), tileBoundsMax.y()),
                osg::Vec3f(tileBoundsMax.x(), bounds.mMin.y(), tileBoundsMin.y()),
            }};

            std::array<float, 4 * 3> convertedVertices;
            auto convertedVerticesIt = convertedVertices.begin();

            for (const auto& vertex : vertices)
                convertedVerticesIt = std::copy(vertex.ptr(), vertex.ptr() + 3, convertedVerticesIt);

            const std::array<int, 6> indices {{
                0, 1, 2,
                0, 2, 3,
            }};

            const auto trianglesRasterized = rcRasterizeTriangles(
                &context,
                convertedVertices.data(),
                static_cast<int>(convertedVertices.size() / 3),
                indices.data(),
                areas.data(),
                static_cast<int>(areas.size()),
                solid,
                config.walkableClimb
            );

            if (!trianglesRasterized)
                throw NavigatorException("Failed to create rasterize water triangles for navmesh");
        }
    }

    bool rasterizeTriangles(rcContext& context, const osg::Vec3f& agentHalfExtents, const RecastMesh& recastMesh,
        const rcConfig& config, const Settings& settings, rcHeightfield& solid)
    {
        if (!rasterizeSolidObjectsTriangles(context, recastMesh.getVertices(), recastMesh.getIndices(),
                recastMesh.getAreaTypes(), config, solid))
            return false;

        rasterizeWaterTriangles(context, agentHalfExtents, recastMesh.getWater(), settings, config, solid);

        return true;
    }

    void filterSpans(rcContext& context, const rcConfig& config, rcHeightfield& solid)
    {
        rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, solid);
        rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, solid);
        rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, solid);
    }

    void buildCompactHeightfield(rcContext& context, const int walkableHeight, const int walkableClimb,
                                 rcHeightfield& solid, rcCompactHeightfield& compact)
    {
        const auto result = rcBuildCompactHeightfield(&context, walkableHeight,
            walkableClimb, solid, compact);

        if (!result)
            throw NavigatorException("Failed to build compact heightfield for navmesh");
    }

    void erodeWalkableArea(rcContext& context, int walkableRadius, rcCompactHeightfield& compact)
    {
        const auto result = rcErodeWalkableArea(&context, walkableRadius, compact);

        if (!result)
            throw NavigatorException("Failed to erode walkable area for navmesh");
    }

    void buildDistanceField(rcContext& context, rcCompactHeightfield& compact)
    {
        const auto result = rcBuildDistanceField(&context, compact);

        if (!result)
            throw NavigatorException("Failed to build distance field for navmesh");
    }

    void buildRegions(rcContext& context, rcCompactHeightfield& compact, const int borderSize,
        const int minRegionArea, const int mergeRegionArea)
    {
        const auto result = rcBuildRegions(&context, compact, borderSize, minRegionArea, mergeRegionArea);

        if (!result)
            throw NavigatorException("Failed to build distance field for navmesh");
    }

    void buildContours(rcContext& context, rcCompactHeightfield& compact, const float maxError, const int maxEdgeLen,
        rcContourSet& contourSet, const int buildFlags = RC_CONTOUR_TESS_WALL_EDGES)
    {
        const auto result = rcBuildContours(&context, compact, maxError, maxEdgeLen, contourSet, buildFlags);

        if (!result)
            throw NavigatorException("Failed to build contours for navmesh");
    }

    void buildPolyMesh(rcContext& context, rcContourSet& contourSet, const int maxVertsPerPoly, rcPolyMesh& polyMesh)
    {
        const auto result = rcBuildPolyMesh(&context, contourSet, maxVertsPerPoly, polyMesh);

        if (!result)
            throw NavigatorException("Failed to build poly mesh for navmesh");
    }

    void buildPolyMeshDetail(rcContext& context, const rcPolyMesh& polyMesh, const rcCompactHeightfield& compact,
        const float sampleDist, const float sampleMaxError, rcPolyMeshDetail& polyMeshDetail)
    {
        const auto result = rcBuildPolyMeshDetail(&context, polyMesh, compact, sampleDist, sampleMaxError,
                                                  polyMeshDetail);

        if (!result)
            throw NavigatorException("Failed to build detail poly mesh for navmesh");
    }

    void setPolyMeshFlags(rcPolyMesh& polyMesh)
    {
        for (int i = 0; i < polyMesh.npolys; ++i)
            polyMesh.flags[i] = getFlag(static_cast<AreaType>(polyMesh.areas[i]));
    }

    bool fillPolyMesh(rcContext& context, const rcConfig& config, rcCompactHeightfield& compact, rcPolyMesh& polyMesh,
        rcPolyMeshDetail& polyMeshDetail)
    {
        erodeWalkableArea(context, config.walkableRadius, compact);
        buildDistanceField(context, compact);
        buildRegions(context, compact, config.borderSize, config.minRegionArea, config.mergeRegionArea);

        rcContourSet contourSet;
        buildContours(context, compact, config.maxSimplificationError, config.maxEdgeLen, contourSet);

        if (contourSet.nconts == 0)
            return false;

        buildPolyMesh(context, contourSet, config.maxVertsPerPoly, polyMesh);

        buildPolyMeshDetail(context, polyMesh, compact, config.detailSampleDist, config.detailSampleMaxError,
                            polyMeshDetail);

        setPolyMeshFlags(polyMesh);

        return true;
    }

    NavMeshData makeNavMeshTileData(rcContext& context, const rcConfig& config, rcCompactHeightfield& compact,
        const osg::Vec3f& agentHalfExtents, const std::vector<OffMeshConnection>& offMeshConnections,
        const TilePosition& tile, const Settings& settings)
    {
        rcPolyMesh polyMesh;
        rcPolyMeshDetail polyMeshDetail;
        initPolyMeshDetail(polyMeshDetail);
        const PolyMeshDetailStackPtr polyMeshDetailPtr(&polyMeshDetail);
        if (!fillPolyMesh(context, config, compact, polyMesh, polyMeshDetail))
            return NavMeshData();

        const auto offMeshConVerts = getOffMeshVerts(offMeshConnections);
        const std::vector<float> offMeshConRad(offMeshConnections.size(), getRadius(settings, agentHalfExtents));
        const std::vector<unsigned char> offMeshConDir(offMeshConnections.size(), 0);
        const std::vector<unsigned char> offMeshConAreas = getOffMeshConAreas(offMeshConnections);
        const std::vector<unsigned short> offMeshConFlags = getOffMeshFlags(offMeshConnections);

        dtNavMeshCreateParams params;
        params.verts = polyMesh.verts;
        params.vertCount = polyMesh.nverts;
        params.polys = polyMesh.polys;
        params.polyAreas = polyMesh.areas;
        params.polyFlags = polyMesh.flags;
        params.polyCount = polyMesh.npolys;
        params.nvp = polyMesh.nvp;
        params.detailMeshes = polyMeshDetail.meshes;
        params.detailVerts = polyMeshDetail.verts;
        params.detailVertsCount = polyMeshDetail.nverts;
        params.detailTris = polyMeshDetail.tris;
        params.detailTriCount = polyMeshDetail.ntris;
        params.offMeshConVerts = offMeshConVerts.data();
        params.offMeshConRad = offMeshConRad.data();
        params.offMeshConDir = offMeshConDir.data();
        params.offMeshConAreas = offMeshConAreas.data();
        params.offMeshConFlags = offMeshConFlags.data();
        params.offMeshConUserID = nullptr;
        params.offMeshConCount = static_cast<int>(offMeshConnections.size());
        params.walkableHeight = getHeight(settings, agentHalfExtents);
        params.walkableRadius = getRadius(settings, agentHalfExtents);
        params.walkableClimb = getMaxClimb(settings);
        rcVcopy(params.bmin, polyMesh.bmin);
        rcVcopy(params.bmax, polyMesh.bmax);
        params.cs = config.cs;
        params.ch = config.ch;
        params.buildBvTree = true;
        params.userId = 0;
        params.tileX = tile.x();
        params.tileY = tile.y();
        params.tileLayer = 0;

        unsigned char* navMeshData;
        int navMeshDataSize;
        const auto navMeshDataCreated = dtCreateNavMeshData(&params, &navMeshData, &navMeshDataSize);

        if (!navMeshDataCreated)
            throw NavigatorException("Failed to create navmesh tile data");

        return NavMeshData(navMeshData, navMeshDataSize);
    }

    NavMeshData makeNavMeshTileData(const osg::Vec3f& agentHalfExtents, const RecastMesh& recastMesh,
        const std::vector<OffMeshConnection>& offMeshConnections, const TilePosition& tile,
        const osg::Vec3f& boundsMin, const osg::Vec3f& boundsMax, const Settings& settings)
    {
        rcContext context;
        const auto config = makeConfig(agentHalfExtents, boundsMin, boundsMax, settings);

        rcHeightfield solid;
        createHeightfield(context, solid, config);

        if (!rasterizeTriangles(context, agentHalfExtents, recastMesh, config, settings, solid))
            return NavMeshData();

        filterSpans(context, config, solid);

        rcCompactHeightfield compact;
        buildCompactHeightfield(context, config.walkableHeight, config.walkableClimb, solid, compact);

        return makeNavMeshTileData(context, config, compact, agentHalfExtents, offMeshConnections, tile, settings);
    }

    struct CellRect
    {
        int mMinX;
        int mMinY;
        int mMaxX;
        int mMaxY;
    };

    // Results that a tile with moving objects keeps
    constexpr std::size_t sMaxResults = 16;

    // Columns of a heightfield
    class CellSet
    {
    public:
        CellSet(int width, int height)
            : mWidth(width), mHeight(height), mCells(static_cast<std::size_t>(width * height)) {}

        void add(int cell) { mCells[static_cast<std::size_t>(cell)] = 1; }

        void add(CellRect rect)
        {
            clip(rect);
            for (int y = rect.mMinY; y <= rect.mMaxY; ++y)
                for (int x = rect.mMinX; x <= rect.mMaxX; ++x)
                    add(x + y * mWidth);
        }

        bool contains(int cell) const { return mCells[static_cast<std::size_t>(cell)] != 0; }

        bool overlaps(CellRect rect) const
        {
            clip(rect);
            for (int y = rect.mMinY; y <= rect.mMaxY; ++y)
                for (int x = rect.mMinX; x <= rect.mMaxX; ++x)
                    if (contains(x + y * mWidth))
                        return true;
            return false;
        }

        bool empty() const { return std::find(mCells.begin(), mCells.end(), 1) == mCells.end(); }

        CellSet grow(int distance) const
        {
            CellSet result(mWidth, mHeight);
            forEach([&] (int cell) {
                const int x = cell % mWidth;
                const int y = cell / mWidth;
                result.add(CellRect {x - distance, y - distance, x + distance, y + distance});
            });
            return result;
        }

        template <class Function>
        void forEach(Function&& function) const
        {
            for (int cell = 0; cell < mWidth * mHeight; ++cell)
                if (contains(cell))
                    function(cell);
        }

    private:
        int mWidth;
        int mHeight;
        std::vector<char> mCells;

        void clip(CellRect& rect) const
        {
            rect.mMinX = std::max(rect.mMinX, 0);
            rect.mMinY = std::max(rect.mMinY, 0);
            rect.mMaxX = std::min(rect.mMaxX, mWidth - 1);
            rect.mMaxY = std::min(rect.mMaxY, mHeight - 1);
        }
    };

    // All columns that a triangle can touch. The rasterizer rounds while it cuts the triangle, that's why there is one
    // more on each side.
    CellRect getCellRect(const RecastMesh& recastMesh, std::size_t triangle, const rcConfig& config)
    {
        const auto position = [&] (std::size_t corner, std::size_t axis) {
            return recastMesh.getVertices()[static_cast<std::size_t>(recastMesh.getIndices()[triangle * 3 + corner]) * 3 + axis];
        };
        const auto cell = [&] (float value, int axis) { return static_cast<int>((value - config.bmin[axis]) / config.cs); };
        const auto x = std::minmax({position(0, 0), position(1, 0), position(2, 0)});
        const auto y = std::minmax({position(0, 2), position(1, 2), position(2, 2)});
        return CellRect {cell(x.first, 0) - 1, cell(y.first, 2) - 1, cell(x.second, 0) + 1, cell(y.second, 2) + 1};
    }

    bool isSameTriangle(const RecastMesh& lhs, std::size_t lhsTriangle, const RecastMesh& rhs, std::size_t rhsTriangle)
    {
        if (lhs.getAreaTypes()[lhsTriangle] != rhs.getAreaTypes()[rhsTriangle])
            return false;
        for (std::size_t i = 0; i < 3; ++i)
        {
            const auto* l = lhs.getVertices().data() + lhs.getIndices()[lhsTriangle * 3 + i] * 3;
            const auto* r = rhs.getVertices().data() + rhs.getIndices()[rhsTriangle * 3 + i] * 3;
            if (!std::equal(l, l + 3, r))
                return false;
        }
        return true;
    }

    // The columns that moved triangles touch now or touched before. The other triangles are the same in both meshes and
    // have the same order.
    CellSet getTouchedCells(const RecastMesh& last, const RecastMesh& current, const rcConfig& config)
    {
        CellSet result(config.width, config.height);
        const std::size_t lastSize = last.getTrianglesCount();
        const std::size_t currentSize = current.getTrianglesCount();
        const std::size_t size = std::min(lastSize, currentSize);
        if (lastSize == currentSize)
        {
            for (std::size_t i = 0; i < size; ++i)
            {
                if (isSameTriangle(last, i, current, i))
                    continue;
                result.add(getCellRect(last, i, config));
                result.add(getCellRect(current, i, config));
            }
            return result;
        }
        std::size_t begin = 0;
        while (begin < size && isSameTriangle(last, begin, current, begin))
            ++begin;
        std::size_t end = 0;
        while (end < size - begin && isSameTriangle(last, lastSize - end - 1, current, currentSize - end - 1))
            ++end;
        for (std::size_t i = begin; i < lastSize - end; ++i)
            result.add(getCellRect(last, i, config));
        for (std::size_t i = begin; i < currentSize - end; ++i)
            result.add(getCellRect(current, i, config));
        return result;
    }

    Columns<SolidSpan> getColumns(const rcHeightfield& solid)
    {
        Columns<SolidSpan> result;
        for (int i = 0; i < solid.width * solid.height; ++i)
        {
            for (const rcSpan* span = solid.spans[i]; span != nullptr; span = span->next)
                result.mSpans.push_back(SolidSpan {span->smin, span->smax, span->area});
            result.finishColumn();
        }
        return result;
    }

    Columns<OpenSpan> getColumns(const rcCompactHeightfield& compact)
    {
        Columns<OpenSpan> result;
        result.mSpans.reserve(static_cast<std::size_t>(compact.spanCount));
        for (int i = 0; i < compact.width * compact.height; ++i)
        {
            const rcCompactCell& cell = compact.cells[i];
            for (unsigned j = cell.index; j < cell.index + cell.count; ++j)
                result.mSpans.push_back(OpenSpan {compact.spans[j].con, compact.areas[j], compact.spans[j].y});
            result.finishColumn();
        }
        return result;
    }

    template <class Span>
    bool isSameColumn(const Columns<Span>& lhs, const Columns<Span>& rhs, int column)
    {
        const auto i = static_cast<std::size_t>(column);
        return std::equal(lhs.begin(i), lhs.end(i), rhs.begin(i), rhs.end(i));
    }

    template <class Span>
    void replaceColumns(Columns<Span>& target, const Columns<Span>& source, const CellSet& cells)
    {
        Columns<Span> result;
        result.mBegin.reserve(target.mBegin.size());
        result.mSpans.reserve(target.mSpans.size() + 64);
        for (std::size_t i = 0; i < target.size(); ++i)
        {
            const Columns<Span>& from = cells.contains(static_cast<int>(i)) ? source : target;
            result.mSpans.insert(result.mSpans.end(), from.begin(i), from.end(i));
            result.finishColumn();
        }
        target = std::move(result);
    }

    void addSpans(rcContext& context, const Columns<SolidSpan>& columns, int column, const rcConfig& config, rcHeightfield& solid)
    {
        const auto i = static_cast<std::size_t>(column);
        for (const SolidSpan* span = columns.begin(i); span != columns.end(i); ++span)
            if (!rcAddSpan(&context, solid, column % config.width, column / config.width, span->mMin, span->mMax,
                    static_cast<unsigned char>(span->mArea), config.walkableClimb))
                throw NavigatorException("Failed to add span for navmesh");
    }

    void buildCompactHeightfield(rcContext& context, const rcConfig& config, const Columns<OpenSpan>& columns,
        rcCompactHeightfield& compact)
    {
        // An empty one for everything except for the spans
        rcHeightfield empty;
        createHeightfield(context, empty, config);
        buildCompactHeightfield(context, config.walkableHeight, config.walkableClimb, empty, compact);

        const std::size_t size = columns.mSpans.size();
        rcFree(compact.spans);
        rcFree(compact.areas);
        compact.spans = static_cast<rcCompactSpan*>(rcAlloc(std::max<std::size_t>(size, 1) * sizeof(rcCompactSpan), RC_ALLOC_PERM));
        compact.areas = static_cast<unsigned char*>(rcAlloc(std::max<std::size_t>(size, 1), RC_ALLOC_PERM));
        if (compact.spans == nullptr || compact.areas == nullptr)
            throw NavigatorException("Failed to allocate compact heightfield for navmesh");
        compact.spanCount = static_cast<int>(size);
        for (std::size_t i = 0; i < size; ++i)
        {
            const OpenSpan& span = columns.mSpans[i];
            compact.spans[i].y = static_cast<unsigned short>(span.mY);
            compact.spans[i].reg = 0;
            compact.spans[i].con = span.mConnections;
            compact.spans[i].h = 0;
            compact.areas[i] = static_cast<unsigned char>(span.mArea);
        }
        for (std::size_t i = 0; i < columns.size(); ++i)
        {
            compact.cells[i].index = static_cast<unsigned>(columns.mBegin[i]);
            compact.cells[i].count = static_cast<unsigned>(columns.mBegin[i + 1] - columns.mBegin[i]);
        }
    }

    bool isSameWater(const std::vector<RecastMesh::Water>& lhs, const std::vector<RecastMesh::Water>& rhs)
    {
        return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
            [] (const RecastMesh::Water& l, const RecastMesh::Water& r) {
                return l.mCellSize == r.mCellSize && l.mTransform == r.mTransform;
            });
    }

    void buildMovingTile(rcContext& context, const rcConfig& config, const RecastMesh& recastMesh, const Settings& settings,
        MovingTile& tile)
    {
        rcHeightfield solid;
        createHeightfield(context, solid, config);

        if (!rasterizeTriangles(context, tile.mAgentHalfExtents, recastMesh, config, settings, solid))
            throw NavigatorException("Failed to rasterize triangles for navmesh");

        tile.mSolid = getColumns(solid);
        tile.mWater.clear();
        for (const auto& water : recastMesh.getWater())
        {
            rcHeightfield field;
            createHeightfield(context, field, config);
            rasterizeWaterTriangles(context, tile.mAgentHalfExtents, {water}, settings, config, field);
            tile.mWater.push_back(getColumns(field));
        }

        filterSpans(context, config, solid);
        rcCompactHeightfield compact;
        buildCompactHeightfield(context, config.walkableHeight, config.walkableClimb, solid, compact);
        tile.mOpen = getColumns(compact);
    }

    void updateMovingTile(rcContext& context, const rcConfig& config, const RecastMesh& recastMesh, MovingTile& tile)
    {
        const CellSet touched = getTouchedCells(*tile.mRecastMesh, recastMesh, config);

        // The spans of a column depend on all triangles in it and on their order
        std::vector<int> indices;
        std::vector<AreaType> areaTypes;
        for (std::size_t i = 0; i < recastMesh.getTrianglesCount(); ++i)
        {
            if (!touched.overlaps(getCellRect(recastMesh, i, config)))
                continue;
            const auto triangle = recastMesh.getIndices().begin() + static_cast<std::ptrdiff_t>(i * 3);
            indices.insert(indices.end(), triangle, triangle + 3);
            areaTypes.push_back(recastMesh.getAreaTypes()[i]);
        }

        rcHeightfield solid;
        createHeightfield(context, solid, config);
        if (!rasterizeSolidObjectsTriangles(context, recastMesh.getVertices(), indices, areaTypes, config, solid))
            throw NavigatorException("Failed to rasterize triangles for navmesh");
        touched.forEach([&] (int cell) {
            for (const auto& water : tile.mWater)
                addSpans(context, water, cell, config, solid);
        });

        const Columns<SolidSpan> solidColumns = getColumns(solid);
        CellSet changed(config.width, config.height);
        touched.forEach([&] (int cell) {
            if (!isSameColumn(solidColumns, tile.mSolid, cell))
                changed.add(cell);
        });
        if (changed.empty())
            return;
        replaceColumns(tile.mSolid, solidColumns, changed);

        // The filters and the connections look at the next columns, so a change can be seen two columns away
        rcHeightfield around;
        createHeightfield(context, around, config);
        changed.grow(4).forEach([&] (int cell) { addSpans(context, tile.mSolid, cell, config, around); });
        filterSpans(context, config, around);
        rcCompactHeightfield compact;
        buildCompactHeightfield(context, config.walkableHeight, config.walkableClimb, around, compact);
        replaceColumns(tile.mOpen, getColumns(compact), changed.grow(2));
    }

    // The result is the same as without the last builds
    NavMeshData makeNavMeshTileData(MovingTile& tile, const std::shared_ptr<const RecastMesh>& recastMesh,
        const std::vector<OffMeshConnection>& offMeshConnections, const osg::Vec3f& boundsMin,
        const osg::Vec3f& boundsMax, const Settings& settings)
    {
        rcContext context;
        const auto config = makeConfig(tile.mAgentHalfExtents, boundsMin, boundsMax, settings);

        const bool isSame = tile.mRecastMesh != nullptr && tile.mBoundsMin == boundsMin && tile.mBoundsMax == boundsMax
            && isSameWater(tile.mRecastMesh->getWater(), recastMesh->getWater())
            && !(tile.mOffMeshConnections < offMeshConnections) && !(offMeshConnections < tile.mOffMeshConnections);
        if (isSame)
            updateMovingTile(context, config, *recastMesh, tile);
        else
        {
            tile.mResults.clear();
            buildMovingTile(context, config, *recastMesh, settings, tile);
        }

        tile.mRecastMesh = recastMesh;
        tile.mBoundsMin = boundsMin;
        tile.mBoundsMax = boundsMax;
        tile.mOffMeshConnections = offMeshConnections;

        const Misc::Hash128 hash = Misc::hash128(tile.mOpen.mSpans.data(), tile.mOpen.mSpans.size() * sizeof(OpenSpan),
            Misc::hash128(tile.mOpen.mBegin.data(), tile.mOpen.mBegin.size() * sizeof(int)));
        const auto found = std::find_if(tile.mResults.begin(), tile.mResults.end(),
            [&] (const MovingTile::Result& result) { return result.mOpen == hash; });
        if (found != tile.mResults.end())
            std::rotate(tile.mResults.begin(), found, found + 1);
        else
        {
            rcCompactHeightfield compact;
            buildCompactHeightfield(context, config, tile.mOpen, compact);
            if (tile.mResults.size() == sMaxResults)
                tile.mResults.pop_back();
            tile.mResults.insert(tile.mResults.begin(), MovingTile::Result {hash, makeNavMeshTileData(context, config,
                compact, tile.mAgentHalfExtents, offMeshConnections, tile.mPosition, settings)});
        }

        const NavMeshData& data = tile.mResults.front().mNavMeshData;
        if (!data.mValue)
            return NavMeshData();
        // The navigation mesh writes into its tiles
        NavMeshData copy(static_cast<unsigned char*>(dtAlloc(static_cast<std::size_t>(data.mSize), DT_ALLOC_PERM)), data.mSize);
        if (!copy.mValue)
            throw NavigatorException("Failed to allocate navmesh tile data");
        std::memcpy(copy.mValue.get(), data.mValue.get(), static_cast<std::size_t>(data.mSize));
        return copy;
    }

    template <class T>
    unsigned long getMinValuableBitsNumber(const T value)
    {
        unsigned long power = 0;
        while (power < sizeof(T) * 8 && (static_cast<T>(1) << power) < value)
            ++power;
        return power;
    }
}

namespace DetourNavigator
{
    NavMeshPtr makeEmptyNavMesh(const Settings& settings)
    {
        // Max tiles and max polys affect how the tile IDs are caculated.
        // There are 22 bits available for identifying a tile and a polygon.
        const int polysAndTilesBits = 22;
        const auto polysBits = getMinValuableBitsNumber(settings.mMaxPolys);

        if (polysBits >= polysAndTilesBits)
            throw InvalidArgument("Too many polygons per tile");

        const auto tilesBits = polysAndTilesBits - polysBits;

        dtNavMeshParams params;
        std::fill_n(params.orig, 3, 0.0f);
        params.tileWidth = settings.mTileSize * settings.mCellSize;
        params.tileHeight = settings.mTileSize * settings.mCellSize;
        params.maxTiles = 1 << tilesBits;
        params.maxPolys = 1 << polysBits;

        NavMeshPtr navMesh(dtAllocNavMesh(), &dtFreeNavMesh);
        const auto status = navMesh->init(&params);

        if (!dtStatusSucceed(status))
            throw NavigatorException("Failed to init navmesh");

        return navMesh;
    }

    UpdateNavMeshStatus updateNavMesh(const osg::Vec3f& agentHalfExtents,
        const std::shared_ptr<const RecastMesh>& recastMesh, const TilePosition& changedTile,
        const TilePosition& playerTile, const std::vector<OffMeshConnection>& offMeshConnections,
        const Settings& settings, const SharedNavMeshCacheItem& navMeshCacheItem, NavMeshTilesCache& navMeshTilesCache,
        NavMeshDiskCache* navMeshDiskCache, MovingTiles* movingTiles)
    {
        Log(Debug::Debug) << std::fixed << std::setprecision(2) <<
            "Update NavMesh with multiple tiles:" <<
            " agentHeight=" << getHeight(settings, agentHalfExtents) <<
            " agentMaxClimb=" << getMaxClimb(settings) <<
            " agentRadius=" << getRadius(settings, agentHalfExtents) <<
            " changedTile=(" << changedTile << ")" <<
            " playerTile=(" << playerTile << ")" <<
            " changedTileDistance=" << getDistance(changedTile, playerTile);

        const auto params = *navMeshCacheItem->lockConst()->getImpl().getParams();
        const osg::Vec3f origin(params.orig[0], params.orig[1], params.orig[2]);

        if (!recastMesh)
        {
            Log(Debug::Debug) << "Ignore add tile: recastMesh is null";
            return navMeshCacheItem->lock()->removeTile(changedTile);
        }

        auto recastMeshBounds = recastMesh->getBounds();

        for (const auto& water : recastMesh->getWater())
        {
            const auto waterBounds = getWaterBounds(water, settings, agentHalfExtents);
            recastMeshBounds.mMin.y() = std::min(recastMeshBounds.mMin.y(), waterBounds.mMin.y());
            recastMeshBounds.mMax.y() = std::max(recastMeshBounds.mMax.y(), waterBounds.mMax.y());
        }

        if (isEmpty(recastMeshBounds))
        {
            Log(Debug::Debug) << "Ignore add tile: recastMesh is empty";
            return navMeshCacheItem->lock()->removeTile(changedTile);
        }

        if (!shouldAddTile(changedTile, playerTile, std::min(settings.mMaxTilesNumber, params.maxTiles)))
        {
            Log(Debug::Debug) << "Ignore add tile: too far from player";
            return navMeshCacheItem->lock()->removeTile(changedTile);
        }

        auto cachedNavMeshData = navMeshTilesCache.get(agentHalfExtents, changedTile, *recastMesh, offMeshConnections);
        bool cached = static_cast<bool>(cachedNavMeshData);

        if (!cachedNavMeshData)
        {
            const auto tileBounds = makeTileBounds(settings, changedTile);
            const osg::Vec3f tileBorderMin(tileBounds.mMin.x(), recastMeshBounds.mMin.y() - 1, tileBounds.mMin.y());
            const osg::Vec3f tileBorderMax(tileBounds.mMax.x(), recastMeshBounds.mMax.y() + 1, tileBounds.mMax.y());

            // Not for the cache, moving objects hardly ever come back to exactly the same place
            if (movingTiles)
            {
                auto tile = movingTiles->take(agentHalfExtents, changedTile);
                if (!tile)
                {
                    tile = std::make_unique<MovingTile>();
                    tile->mAgentHalfExtents = agentHalfExtents;
                    tile->mPosition = changedTile;
                }
                auto navMeshData = makeNavMeshTileData(*tile, recastMesh, offMeshConnections, tileBorderMin,
                    tileBorderMax, settings);
                movingTiles->put(std::move(tile));

                if (!navMeshData.mValue)
                {
                    Log(Debug::Debug) << "Ignore add tile: NavMeshData is null";
                    return navMeshCacheItem->lock()->removeTile(changedTile);
                }
                return navMeshCacheItem->lock()->updateTile(changedTile, std::move(navMeshData));
            }

            NavMeshDiskCache::Key diskCacheKey;
            std::optional<NavMeshData> stored;
            if (navMeshDiskCache)
            {
                diskCacheKey = NavMeshDiskCache::makeKey(agentHalfExtents, changedTile, *recastMesh, offMeshConnections, settings);
                stored = navMeshDiskCache->get(diskCacheKey);
            }

            auto navMeshData = stored ? std::move(*stored) : makeNavMeshTileData(agentHalfExtents, *recastMesh,
                offMeshConnections, changedTile, tileBorderMin, tileBorderMax, settings);

            if (navMeshDiskCache && !stored)
                navMeshDiskCache->set(diskCacheKey, navMeshData);

            if (!navMeshData.mValue)
            {
                Log(Debug::Debug) << "Ignore add tile: NavMeshData is null";
                return navMeshCacheItem->lock()->removeTile(changedTile);
            }

            cachedNavMeshData = navMeshTilesCache.set(agentHalfExtents, changedTile, *recastMesh,
                                                      offMeshConnections, std::move(navMeshData));

            if (!cachedNavMeshData)
            {
                Log(Debug::Debug) << "Navigator cache overflow";
                return navMeshCacheItem->lock()->updateTile(changedTile, std::move(navMeshData));
            }
        }

        const auto updateStatus = navMeshCacheItem->lock()->updateTile(changedTile, std::move(cachedNavMeshData));

        return UpdateNavMeshStatusBuilder(updateStatus).cached(cached).getResult();
    }
}
