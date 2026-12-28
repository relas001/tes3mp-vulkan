#ifndef OPENMW_MWRENDER_DEBUGVIEW_H
#define OPENMW_MWRENDER_DEBUGVIEW_H

#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <osg/Vec3f>

#include <vsg/core/Array.h>
#include <vsg/nodes/Group.h>

#include <components/detournavigator/navigator.hpp>
#include <components/vsgutil/composite.hpp>

#include "../mwworld/ptr.hpp"

#include "rendermode.hpp"

namespace osg
{
    class Node;
}
namespace vsg
{
    class VertexDraw;
}
namespace vsgUtil
{
    class CompileContext;
}
namespace Resource
{
    class ResourceSystem;
}

namespace MWRender
{
    // Everything the debugging commands of the console can show: path grids, collision shapes, cell borders, navigation
    // meshes, the geometry they were made of and the paths of actors
    class DebugView : public vsgUtil::Composite<vsg::Group>
    {
    public:
        using TerrainHeight = std::function<float(const osg::Vec3f&)>;

        DebugView(Resource::ResourceSystem* resourceSystem, const vsgUtil::CompileContext& compileContext,
            DetourNavigator::Navigator& navigator, TerrainHeight terrainHeight);
        ~DebugView();

        // Pathgrid, NavMesh, RecastMesh and ActorsPaths
        bool toggle(RenderMode mode);
        bool toggleBorders();

        void addCell(const MWWorld::CellStore* store);
        void removeCell(const MWWorld::CellStore* store);

        void updateActorPath(const MWWorld::ConstPtr& actor, const std::deque<osg::Vec3f>& path,
            const osg::Vec3f& halfExtents, const osg::Vec3f& start, const osg::Vec3f& end);
        void removeActorPath(const MWWorld::ConstPtr& actor);
        void updatePtr(const MWWorld::ConstPtr& old, const MWWorld::ConstPtr& updated);

        // Pairs of vertices, nothing is shown if they are empty
        void setCollisionShapes(const std::vector<vsg::vec3>& vertices, const std::vector<vsg::vec4>& colors);

        void setNavMeshNumber(size_t value) { mNavMeshNumber = value; }
        // Once per frame
        void updateNavMeshes();

    private:
        using NodePtr = vsg::ref_ptr<vsg::Node>;
        // The navigation meshes have numbers that change with their contents
        struct Versioned
        {
            size_t id = 0;
            size_t generation = 0;
            size_t revision = 0;
            bool built = false;
            NodePtr node;
        };

        NodePtr createNode(osg::Node& geometry, const vsg::dvec3& origin = {}) const;
        NodePtr createDraw(const std::vector<vsg::vec3>& vertices, const std::vector<vsg::vec4>& colors,
            VkPrimitiveTopology topology) const;
        NodePtr createPathgrid(const MWWorld::CellStore& store) const;
        NodePtr createBorder(int x, int y) const;
        // Puts a node in the place of another one. Both can be null.
        void replace(NodePtr& current, NodePtr node);
        void updateNavMesh();
        void updateRecastMesh();

        Resource::ResourceSystem* mResourceSystem;
        vsg::ref_ptr<vsgUtil::CompileContext> mCompileContext;
        DetourNavigator::Navigator& mNavigator;
        TerrainHeight mTerrainHeight;

        bool mPathgridsShown = false;
        bool mBordersShown = false;
        bool mNavMeshShown;
        bool mRecastMeshShown;
        bool mActorPathsShown;

        struct Cell
        {
            NodePtr pathgrid;
            NodePtr border;
        };
        std::map<const MWWorld::CellStore*, Cell> mCells;
        std::map<MWWorld::ConstPtr, NodePtr> mActorPaths;
        Versioned mNavMesh;
        size_t mNavMeshNumber = 0;
        std::map<DetourNavigator::TilePosition, Versioned> mRecastTiles;

        NodePtr mCollisionShapes;
        vsg::ref_ptr<vsg::vec3Array> mCollisionVertices;
        vsg::ref_ptr<vsg::vec4Array> mCollisionColors;
        vsg::ref_ptr<vsg::VertexDraw> mCollisionDraw;
    };
}

#endif
