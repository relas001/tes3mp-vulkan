#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_MOVINGTILES_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_MOVINGTILES_H

#include "navmeshdata.hpp"
#include "offmeshconnection.hpp"
#include "tileposition.hpp"

#include <components/misc/hash128.hpp>

#include <osg/Vec3f>

#include <list>
#include <memory>
#include <mutex>
#include <vector>

namespace DetourNavigator
{
    class RecastMesh;

    // The spans of all columns of a heightfield, one after the other
    template <class Span>
    struct Columns
    {
        std::vector<int> mBegin { 0 };
        std::vector<Span> mSpans;

        const Span* begin(std::size_t column) const { return mSpans.data() + mBegin[column]; }

        const Span* end(std::size_t column) const { return mSpans.data() + mBegin[column + 1]; }

        std::size_t size() const { return mBegin.size() - 1; }

        void finishColumn() { mBegin.push_back(static_cast<int>(mSpans.size())); }
    };

    struct SolidSpan
    {
        unsigned mMin : 13;
        unsigned mMax : 13;
        unsigned mArea : 6;

        friend bool operator==(const SolidSpan& lhs, const SolidSpan& rhs)
        {
            return lhs.mMin == rhs.mMin && lhs.mMax == rhs.mMax && lhs.mArea == rhs.mArea;
        }
    };

    // Without the free height above the span, it's only used to find the connections
    struct OpenSpan
    {
        unsigned mConnections : 24;
        unsigned mArea : 8;
        unsigned mY;
    };

    // The last builds of a tile with moving objects
    struct MovingTile
    {
        struct Result
        {
            Misc::Hash128 mOpen;
            NavMeshData mNavMeshData;
        };

        osg::Vec3f mAgentHalfExtents;
        TilePosition mPosition;
        osg::Vec3f mBoundsMin;
        osg::Vec3f mBoundsMax;
        std::shared_ptr<const RecastMesh> mRecastMesh;
        std::vector<OffMeshConnection> mOffMeshConnections;
        std::vector<Columns<SolidSpan>> mWater;
        Columns<SolidSpan> mSolid;
        Columns<OpenSpan> mOpen;
        // Things that swing come back to the same places. The last used one is in front.
        std::vector<Result> mResults;
    };

    // Signs and boats move all the time, but only a few voxels change. With the last build of a tile only the columns
    // around them have to be built again.
    class MovingTiles
    {
    public:
        std::unique_ptr<MovingTile> take(const osg::Vec3f& agentHalfExtents, const TilePosition& position);

        void put(std::unique_ptr<MovingTile> tile);

    private:
        std::mutex mMutex;
        // The last used one is in front
        std::list<std::unique_ptr<MovingTile>> mTiles;
    };
}

#endif
