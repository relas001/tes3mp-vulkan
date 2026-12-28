#include "debugview.hpp"

#include <algorithm>
#include <bit>

#include <osg/Geometry>
#include <osg/NodeVisitor>

#include <vsg/maths/transform.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/VertexDraw.h>

#include <components/debug/debuglog.hpp>
#include <components/detournavigator/navmeshcacheitem.hpp>
#include <components/detournavigator/recastmesh.hpp>
#include <components/esm/loadcell.hpp>
#include <components/esm/loadland.hpp>
#include <components/esm/loadpgrd.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/sceneutil/agentpath.hpp>
#include <components/sceneutil/navmesh.hpp>
#include <components/sceneutil/pathgridutil.hpp>
#include <components/sceneutil/recastmesh.hpp>
#include <components/settings/settings.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwworld/cellstore.hpp"
#include "../mwworld/esmstore.hpp"

#include "mask.hpp"

namespace MWRender
{
    namespace
    {
        struct Vertices
        {
            std::vector<vsg::vec3> positions;
            std::vector<vsg::vec4> colors;
        };

        // The helpers in components/sceneutil create OSG geometry
        class GeometryCollector : public osg::NodeVisitor
        {
        public:
            Vertices points, lines, triangles;

            GeometryCollector()
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            {
            }

            void apply(osg::Drawable& drawable) override
            {
                if (osg::Geometry* geometry = drawable.asGeometry())
                    collect(*geometry);
            }

        private:
            void collect(osg::Geometry& geometry)
            {
                const auto* positions = dynamic_cast<const osg::Vec3Array*>(geometry.getVertexArray());
                const auto* colors = dynamic_cast<const osg::Vec4Array*>(geometry.getColorArray());
                if (!positions || !colors || colors->size() < positions->size())
                    return;
                for (unsigned int i = 0; i < geometry.getNumPrimitiveSets(); ++i)
                {
                    const osg::PrimitiveSet& set = *geometry.getPrimitiveSet(i);
                    auto add = [&](Vertices& to, unsigned int index) {
                        const unsigned int vertex = set.index(index);
                        if (vertex >= positions->size())
                            return;
                        const osg::Vec3f& position = (*positions)[vertex];
                        const osg::Vec4f& color = (*colors)[vertex];
                        to.positions.emplace_back(position.x(), position.y(), position.z());
                        to.colors.emplace_back(color.r(), color.g(), color.b(), color.a());
                    };
                    const unsigned int count = set.getNumIndices();
                    switch (set.getMode())
                    {
                        case osg::PrimitiveSet::POINTS:
                            for (unsigned int k = 0; k < count; ++k)
                                add(points, k);
                            break;
                        case osg::PrimitiveSet::LINES:
                            for (unsigned int k = 0; k < count; ++k)
                                add(lines, k);
                            break;
                        case osg::PrimitiveSet::LINE_STRIP:
                            for (unsigned int k = 1; k < count; ++k)
                            {
                                add(lines, k - 1);
                                add(lines, k);
                            }
                            break;
                        case osg::PrimitiveSet::TRIANGLES:
                            for (unsigned int k = 0; k < count; ++k)
                                add(triangles, k);
                            break;
                        case osg::PrimitiveSet::QUADS:
                            for (unsigned int k = 0; k + 3 < count; k += 4)
                                for (unsigned int corner : { 0, 1, 2, 0, 2, 3 })
                                    add(triangles, k + corner);
                            break;
                        default:
                            break;
                    }
                }
            }
        };
    }

    DebugView::DebugView(Resource::ResourceSystem* resourceSystem, const vsgUtil::CompileContext& compileContext,
        DetourNavigator::Navigator& navigator, TerrainHeight terrainHeight)
        : mResourceSystem(resourceSystem)
        , mCompileContext(compileContext.clone(Mask_Debug))
        , mNavigator(navigator)
        , mTerrainHeight(std::move(terrainHeight))
        , mNavMeshShown(Settings::Manager::getBool("enable nav mesh render", "Navigator"))
        , mRecastMeshShown(Settings::Manager::getBool("enable recast mesh render", "Navigator"))
        , mActorPathsShown(Settings::Manager::getBool("enable agents paths render", "Navigator"))
    {
        mNode = vsg::Group::create();
    }

    DebugView::~DebugView() = default;

    void DebugView::replace(NodePtr& current, NodePtr node)
    {
        if (current == node)
            return;
        if (node && !mCompileContext->compile(node))
            node = {};
        vsgUtil::beforeSceneChange("debug view");
        auto& children = static_cast<vsg::Group&>(*mNode).children;
        if (current)
        {
            children.erase(std::remove(children.begin(), children.end(), current), children.end());
            mCompileContext->detach(current);
        }
        if (node)
            children.push_back(node);
        current = node;
    }

    DebugView::NodePtr DebugView::createDraw(const std::vector<vsg::vec3>& vertices,
        const std::vector<vsg::vec4>& colors, VkPrimitiveTopology topology) const
    {
        auto positionArray = vsg::vec3Array::create(vertices.size());
        std::copy(vertices.begin(), vertices.end(), positionArray->begin());
        auto colorArray = vsg::vec4Array::create(colors.size());
        std::copy(colors.begin(), colors.end(), colorArray->begin());
        auto draw = vsg::VertexDraw::create();
        draw->assignArrays({ positionArray, colorArray });
        draw->vertexCount = static_cast<uint32_t>(vertices.size());
        draw->instanceCount = 1;

        const bool blend = std::any_of(colors.begin(), colors.end(), [](const vsg::vec4& color) { return color.a < 1.f; });
        auto stateGroup = vsg::StateGroup::create();
        stateGroup->add(mResourceSystem->builder->graphics->getOrCreate(
            { .shader = { "debug", Pipeline::modes({ Pipeline::Mode::VERTEX, Pipeline::Mode::COLOR }) },
                .primitiveTopology = topology,
                .depthWrite = !blend,
                .blend = blend,
                .cullMode = VK_CULL_MODE_NONE }));
        stateGroup->addChild(draw);
        return stateGroup;
    }

    DebugView::NodePtr DebugView::createNode(osg::Node& geometry, const vsg::dvec3& origin) const
    {
        GeometryCollector collector;
        geometry.accept(collector);
        auto transform = vsg::MatrixTransform::create(vsg::translate(origin));
        auto add = [&](const Vertices& vertices, VkPrimitiveTopology topology) {
            if (!vertices.positions.empty())
                transform->addChild(createDraw(vertices.positions, vertices.colors, topology));
        };
        add(collector.triangles, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        add(collector.lines, VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
        add(collector.points, VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
        if (transform->children.empty())
            return {};
        return transform;
    }

    bool DebugView::toggle(RenderMode mode)
    {
        switch (mode)
        {
            case Render_Pathgrid:
                mPathgridsShown = !mPathgridsShown;
                for (auto& [store, cell] : mCells)
                    replace(cell.pathgrid, mPathgridsShown ? createPathgrid(*store) : NodePtr());
                return mPathgridsShown;
            case Render_NavMesh:
                mNavMeshShown = !mNavMeshShown;
                if (!mNavMeshShown)
                {
                    replace(mNavMesh.node, {});
                    mNavMesh = {};
                }
                return mNavMeshShown;
            case Render_RecastMesh:
                mRecastMeshShown = !mRecastMeshShown;
                if (!mRecastMeshShown)
                {
                    for (auto& [position, tile] : mRecastTiles)
                        replace(tile.node, {});
                    mRecastTiles.clear();
                }
                return mRecastMeshShown;
            case Render_ActorsPaths:
                mActorPathsShown = !mActorPathsShown;
                if (!mActorPathsShown)
                {
                    for (auto& [actor, node] : mActorPaths)
                        replace(node, {});
                    mActorPaths.clear();
                }
                return mActorPathsShown;
            default:
                return false;
        }
    }

    bool DebugView::toggleBorders()
    {
        mBordersShown = !mBordersShown;
        for (auto& [store, cell] : mCells)
        {
            const ESM::Cell& record = *store->getCell();
            const bool show = mBordersShown && record.isExterior();
            replace(cell.border, show ? createBorder(record.getGridX(), record.getGridY()) : NodePtr());
        }
        return mBordersShown;
    }

    void DebugView::addCell(const MWWorld::CellStore* store)
    {
        Cell& cell = mCells[store];
        const ESM::Cell& record = *store->getCell();
        if (mPathgridsShown)
            replace(cell.pathgrid, createPathgrid(*store));
        if (mBordersShown && record.isExterior())
            replace(cell.border, createBorder(record.getGridX(), record.getGridY()));
    }

    void DebugView::removeCell(const MWWorld::CellStore* store)
    {
        auto found = mCells.find(store);
        if (found != mCells.end())
        {
            replace(found->second.pathgrid, {});
            replace(found->second.border, {});
            mCells.erase(found);
        }
        for (auto it = mActorPaths.begin(); it != mActorPaths.end();)
        {
            if (it->first.isInCell() && it->first.getCell() == store)
            {
                replace(it->second, {});
                it = mActorPaths.erase(it);
            }
            else
                ++it;
        }
    }

    DebugView::NodePtr DebugView::createPathgrid(const MWWorld::CellStore& store) const
    {
        const ESM::Cell& cell = *store.getCell();
        const auto& pathgrids = MWBase::Environment::get().getWorld()->getStore().get<ESM::Pathgrid>();
        const ESM::Pathgrid* pathgrid = pathgrids.search(cell);
        if (!pathgrid)
            return {};
        vsg::dvec3 origin;
        if (cell.isExterior())
            origin = vsg::dvec3(double(cell.getGridX()) * ESM::Land::REAL_SIZE, double(cell.getGridY()) * ESM::Land::REAL_SIZE, 0.0);
        return createNode(*SceneUtil::createPathgridGeometry(*pathgrid), origin);
    }

    // The south and the east side, the others belong to the neighbours
    DebugView::NodePtr DebugView::createBorder(int x, int y) const
    {
        const int segments = 40;
        const float offset = 10.f;
        const float size = ESM::Land::REAL_SIZE;
        const float step = size / segments;

        Vertices points;
        for (int i = 0; i <= 2 * segments; ++i)
        {
            osg::Vec3f position = i < segments ? osg::Vec3f(i * step, 0.f, 0.f) : osg::Vec3f(size, (i - segments) * step, 0.f);
            position += osg::Vec3f(x * size, y * size, 0.f);
            points.positions.emplace_back(position.x(), position.y(), mTerrainHeight(position) + offset);
            points.colors.push_back(i % 2 == 0 ? vsg::vec4(0.f, 0.f, 0.f, 1.f) : vsg::vec4(1.f, 1.f, 0.f, 1.f));
        }
        Vertices lines;
        for (size_t i = 1; i < points.positions.size(); ++i)
        {
            for (size_t end : { i - 1, i })
            {
                lines.positions.push_back(points.positions[end]);
                lines.colors.push_back(points.colors[end]);
            }
        }
        return createDraw(lines.positions, lines.colors, VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
    }

    void DebugView::updateActorPath(const MWWorld::ConstPtr& actor, const std::deque<osg::Vec3f>& path,
        const osg::Vec3f& halfExtents, const osg::Vec3f& start, const osg::Vec3f& end)
    {
        if (!mActorPathsShown)
            return;
        const auto group = SceneUtil::createAgentPathGroup(path, halfExtents, start, end, mNavigator.getSettings());
        replace(mActorPaths[actor], group ? createNode(*group) : NodePtr());
    }

    void DebugView::removeActorPath(const MWWorld::ConstPtr& actor)
    {
        auto found = mActorPaths.find(actor);
        if (found == mActorPaths.end())
            return;
        replace(found->second, {});
        mActorPaths.erase(found);
    }

    void DebugView::updatePtr(const MWWorld::ConstPtr& old, const MWWorld::ConstPtr& updated)
    {
        auto node = mActorPaths.extract(old);
        if (node.empty())
            return;
        node.key() = updated;
        mActorPaths.insert(std::move(node));
    }

    void DebugView::updateNavMeshes()
    {
        try
        {
            if (mNavMeshShown)
                updateNavMesh();
            if (mRecastMeshShown)
                updateRecastMesh();
        }
        catch (const std::exception& e)
        {
            Log(Debug::Error) << "NavMesh render update exception: " << e.what();
        }
    }

    void DebugView::updateNavMesh()
    {
        const auto navMeshes = mNavigator.getNavMeshes();
        if (mNavMeshNumber >= navMeshes.size())
        {
            replace(mNavMesh.node, {});
            mNavMesh = {};
            return;
        }
        const auto locked = std::next(navMeshes.begin(), mNavMeshNumber)->second->lockConst();
        if (mNavMesh.built && mNavMesh.id == mNavMeshNumber && mNavMesh.generation == locked->getGeneration()
            && mNavMesh.revision == locked->getNavMeshRevision())
            return;
        mNavMesh.built = true;
        mNavMesh.id = mNavMeshNumber;
        mNavMesh.generation = locked->getGeneration();
        mNavMesh.revision = locked->getNavMeshRevision();
        const auto group = SceneUtil::createNavMeshGroup(locked->getImpl(), mNavigator.getSettings());
        replace(mNavMesh.node, group ? createNode(*group) : NodePtr());
    }

    void DebugView::updateRecastMesh()
    {
        const auto tiles = mNavigator.getRecastMeshTiles();
        for (auto it = mRecastTiles.begin(); it != mRecastTiles.end();)
        {
            if (tiles.count(it->first))
                ++it;
            else
            {
                replace(it->second.node, {});
                it = mRecastTiles.erase(it);
            }
        }
        for (const auto& [position, mesh] : tiles)
        {
            auto [it, inserted] = mRecastTiles.try_emplace(position);
            Versioned& tile = it->second;
            if (!inserted && tile.generation == mesh->getGeneration() && tile.revision == mesh->getRevision())
                continue;
            tile.generation = mesh->getGeneration();
            tile.revision = mesh->getRevision();
            const auto group = SceneUtil::createRecastMeshGroup(*mesh, mNavigator.getSettings());
            replace(tile.node, group ? createNode(*group) : NodePtr());
        }
    }

    void DebugView::setCollisionShapes(const std::vector<vsg::vec3>& vertices, const std::vector<vsg::vec4>& colors)
    {
        if (vertices.empty())
        {
            replace(mCollisionShapes, {});
            mCollisionDraw = {};
            return;
        }
        if (!mCollisionDraw || mCollisionVertices->size() < vertices.size())
        {
            const size_t capacity = std::bit_ceil(vertices.size());
            mCollisionVertices = vsg::vec3Array::create(capacity);
            mCollisionColors = vsg::vec4Array::create(capacity);
            mCollisionVertices->properties.dataVariance = vsg::DataVariance::DYNAMIC_DATA;
            mCollisionColors->properties.dataVariance = vsg::DataVariance::DYNAMIC_DATA;
            mCollisionDraw = vsg::VertexDraw::create();
            mCollisionDraw->assignArrays({ mCollisionVertices, mCollisionColors });
            mCollisionDraw->instanceCount = 1;
            auto stateGroup = vsg::StateGroup::create();
            stateGroup->add(mResourceSystem->builder->graphics->getOrCreate(
                { .shader = { "debug", Pipeline::modes({ Pipeline::Mode::VERTEX, Pipeline::Mode::COLOR }) },
                    .primitiveTopology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                    .cullMode = VK_CULL_MODE_NONE }));
            stateGroup->addChild(mCollisionDraw);
            replace(mCollisionShapes, stateGroup);
        }
        vsgUtil::beforeSceneChange("collision shapes");
        std::copy(vertices.begin(), vertices.end(), mCollisionVertices->begin());
        std::copy(colors.begin(), colors.end(), mCollisionColors->begin());
        mCollisionVertices->dirty();
        mCollisionColors->dirty();
        mCollisionDraw->vertexCount = static_cast<uint32_t>(vertices.size());
    }
}
