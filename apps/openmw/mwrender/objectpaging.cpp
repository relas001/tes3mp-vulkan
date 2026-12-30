#include "objectpaging.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <numeric>
#include <set>
#include <sstream>
#include <thread>
#include <typeinfo>
#include <unordered_map>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>

#include <osg/Quat>

#include <vsg/commands/Commands.h>
#include <vsg/core/Array.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/nodes/VertexIndexDraw.h>
#include <vsg/state/BufferInfo.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/threading/OperationThreads.h>
#include <vsg/utils/ComputeBounds.h>
#include <vsg/vk/Device.h>

#include <meshoptimizer.h>

#include <components/animation/billboard.hpp>
#include <components/animation/meta.hpp>
#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/esm/loadacti.hpp>
#include <components/esm/loadcell.hpp>
#include <components/esm/loaddoor.hpp>
#include <components/esm/loadligh.hpp>
#include <components/esm/loadstat.hpp>
#include <components/misc/constants.hpp>
#include <components/misc/stringops.hpp>
#include <components/misc/threadname.hpp>
#include <components/mwanimation/color.hpp>
#include <components/pipeline/mode.hpp>
#include <components/render/occlusion.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/view/pointlight.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/bounds.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/distancelod.hpp>
#include <components/vsgutil/id.hpp>
#include <components/vsgutil/mergeddraw.hpp>
#include <components/vsgutil/operation.hpp>
#include <components/vsgutil/uploadbudget.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"
#include "../mwworld/esmstore.hpp"

#include "objectreader.hpp"

namespace MWRender
{
    namespace
    {
        constexpr double sCell = Constants::CellSizeInUnits;
        constexpr int sRootSize = 16; // of the chunk tree, in cells
        constexpr int sMergeBlock = 4; // objects are merged per block of this many cells
        constexpr double sOcclusionBox = 4096.0; // size of the boxes inside of a block, see Render::BoxGrid
        // Limits for chunks that are built but not shown
        constexpr size_t sCachedChunks = 256;
        constexpr size_t sCachedMergedVertices = 1500000;
        constexpr size_t sCachedCells = 1024; // cells whose references are remembered
        constexpr double sReselectMove = 0.5; // cells to move before the chunks are chosen again
        constexpr double sStaleTimeout = 10.0; // seconds an old chunk waits for its replacement
        constexpr double sPreloadOffset = 0.25; // cells from the middle of the centre cell

        ToUTF8::FromType sPluginEncoding = ToUTF8::WINDOWS_1252;

        void lowerThreadPriority()
        {
#if defined(__linux__)
            setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 19);
#elif defined(_WIN32)
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
        }

        // Same rotation as makeObjectOsgQuat in MWWorld::Scene
        vsg::dmat4 objectMatrix(const ObjectRef& ref)
        {
            const osg::Quat rotation = osg::Quat(ref.rotation[2], osg::Vec3(0, 0, -1))
                * osg::Quat(ref.rotation[1], osg::Vec3(0, -1, 0)) * osg::Quat(ref.rotation[0], osg::Vec3(-1, 0, 0));
            return vsg::translate(vsg::dvec3(ref.position[0], ref.position[1], ref.position[2]))
                * vsg::dmat4(vsg::rotate(toVsg(rotation))) * vsg::scale(double(ref.scale));
        }

        int floorDiv(int value, int divisor)
        {
            return value >= 0 ? value / divisor : -((-value + divisor - 1) / divisor);
        }

        double seconds()
        {
            using namespace std::chrono;
            static const auto start = steady_clock::now();
            return duration<double>(steady_clock::now() - start).count();
        }

        double terrainLodFactor()
        {
            return std::max(0.1f, Settings::Manager::getFloat("lod factor", "Terrain"));
        }

        /*
            Simplified models for the distance. Level n allows an error of sLodBaseError * 2^(n-1) model units, and an
            object gets the highest level that stays below a pixel.

            meshoptimizer handles solid meshes. It can do nothing about foliage, hundreds of separate cards of 2-4
            triangles, so some of the cards are dropped there and the others grow to keep the area.
        */
        constexpr double sLodBaseError = 8.0;
        constexpr int sLodLevels = 6;
        constexpr double sLodPixels = 1.0;
        constexpr size_t sLodCacheSize = 4096;

        // Open edges can move from this level on. Trunks and branches are tubes without caps, with locked edges they
        // barely get simpler.
        constexpr int sFreeEdgeLevel = 3;

        int lodLevel(double distance, double scale, double pixelAngle)
        {
            if (pixelAngle <= 0.0 || scale <= 0.0)
                return 0;
            const double allowed = distance * pixelAngle * sLodPixels / scale; // in model units
            if (allowed < sLodBaseError)
                return 0;
            return std::min(sLodLevels, 1 + static_cast<int>(std::floor(std::log2(allowed / sLodBaseError))));
        }

        double lodError(int level)
        {
            return sLodBaseError * double(1 << (level - 1));
        }

        // Share of the foliage cards that stays
        double cardKeep(int level)
        {
            return level <= 2 ? 1.0 : level == 3 ? 0.35 : level == 4 ? 0.25 : 0.175;
        }

        // A part of the pipeline, null if there is none
        template <class State>
        const State* pipelineState(const vsg::StateGroup& stateGroup)
        {
            for (const auto& command : stateGroup.stateCommands)
            {
                auto* bind = dynamic_cast<const vsg::BindGraphicsPipeline*>(command.get());
                if (!bind || !bind->pipeline)
                    continue;
                for (const auto& state : bind->pipeline->pipelineStates)
                    if (auto* found = dynamic_cast<const State*>(state.get()))
                        return found;
            }
            return nullptr;
        }

        VkPrimitiveTopology topology(const vsg::StateGroup& stateGroup)
        {
            auto* inputAssembly = pipelineState<vsg::InputAssemblyState>(stateGroup);
            return inputAssembly ? inputAssembly->topology : VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
        }

        // Without a depth test it can be seen through everything else
        bool canBeHidden(const vsg::StateGroup& stateGroup)
        {
            auto* depthStencil = pipelineState<vsg::DepthStencilState>(stateGroup);
            return depthStencil && depthStencil->depthTestEnable;
        }

        uint32_t indexAt(const vsg::Data& indices, uint32_t i)
        {
            if (typeid(indices) == typeid(vsg::ushortArray))
                return static_cast<const vsg::ushortArray&>(indices)[i];
            return static_cast<const vsg::uintArray&>(indices)[i];
        }

        template <class ArrayType>
        vsg::ref_ptr<vsg::Data> gatherAs(const vsg::Data& from, const std::vector<unsigned int>& order)
        {
            const auto& source = static_cast<const ArrayType&>(from);
            auto target = ArrayType::create(static_cast<uint32_t>(order.size()));
            for (size_t i = 0; i < order.size(); ++i)
                (*target)[i] = source[order[i]];
            return target;
        }

        vsg::ref_ptr<vsg::Data> gather(const vsg::Data& from, const std::vector<unsigned int>& order)
        {
            if (typeid(from) == typeid(vsg::vec2Array))
                return gatherAs<vsg::vec2Array>(from, order);
            if (typeid(from) == typeid(vsg::vec3Array))
                return gatherAs<vsg::vec3Array>(from, order);
            return gatherAs<vsg::vec4Array>(from, order);
        }

        // A single instance of indexed triangles with float arrays, positions first
        bool isPlainMesh(const vsg::VertexIndexDraw& draw)
        {
            if (draw.instanceCount != 1 || draw.firstIndex != 0 || draw.vertexOffset != 0 || draw.firstInstance != 0
                || draw.arrays.empty() || !draw.indices || !draw.indices->data)
                return false;
            const vsg::Data& indices = *draw.indices->data;
            if ((typeid(indices) != typeid(vsg::ushortArray) && typeid(indices) != typeid(vsg::uintArray))
                || draw.indexCount > indices.valueCount() || draw.indexCount % 3 != 0)
                return false;
            for (const auto& info : draw.arrays)
                if (!info || !info->data)
                    return false;
            const vsg::Data& positions = *draw.arrays[0]->data;
            if (typeid(positions) != typeid(vsg::vec3Array))
                return false;
            for (const auto& info : draw.arrays)
            {
                const vsg::Data& array = *info->data;
                if ((typeid(array) != typeid(vsg::vec2Array) && typeid(array) != typeid(vsg::vec3Array)
                        && typeid(array) != typeid(vsg::vec4Array))
                    || array.valueCount() != positions.valueCount())
                    return false;
            }
            return true;
        }

        // Returns null if the draw should stay as it is. collapsed is set when nothing is left of it.
        vsg::ref_ptr<vsg::VertexIndexDraw> simplifyDraw(
            const vsg::VertexIndexDraw& draw, double error, double keep, bool lockBorder, bool& collapsed)
        {
            if (!isPlainMesh(draw) || draw.indexCount < 3)
                return {};
            const vsg::Data& indexData = *draw.indices->data;
            const auto& positions = static_cast<const vsg::vec3Array&>(*draw.arrays[0]->data);
            const size_t vertexCount = positions.size();
            std::vector<unsigned int> indices(draw.indexCount);
            for (uint32_t i = 0; i < draw.indexCount; ++i)
            {
                indices[i] = indexAt(indexData, i);
                if (indices[i] >= vertexCount)
                    return {};
            }
            const size_t triangles = indices.size() / 3;

            // Split the mesh into pieces by shared vertices, many small ones are foliage cards
            std::vector<unsigned int> parent(vertexCount);
            std::iota(parent.begin(), parent.end(), 0u);
            auto root = [&parent](unsigned int x) {
                while (parent[x] != x)
                {
                    parent[x] = parent[parent[x]];
                    x = parent[x];
                }
                return x;
            };
            for (size_t t = 0; t < indices.size(); t += 3)
                for (size_t k = 1; k < 3; ++k)
                {
                    // The lowest vertex stands for the piece, whatever the order of the triangles is
                    const unsigned int a = root(indices[t]), b = root(indices[t + k]);
                    parent[std::max(a, b)] = std::min(a, b);
                }
            std::unordered_map<unsigned int, unsigned int> pieceTriangles;
            for (size_t t = 0; t < indices.size(); t += 3)
                ++pieceTriangles[root(indices[t])];
            const bool cards = pieceTriangles.size() >= 8 && triangles <= pieceTriangles.size() * 4;

            std::vector<unsigned int> kept;
            vsg::ref_ptr<vsg::vec3Array> grown; // positions of the enlarged cards
            if (cards)
            {
                if (keep >= 1.0)
                    return {};
                struct Piece
                {
                    bool stays = false;
                    vsg::dvec3 sum;
                    unsigned int count = 0;
                };
                // Chosen by a hash, so that every build drops the same cards
                std::unordered_map<unsigned int, Piece> pieces;
                for (const auto& [piece, count] : pieceTriangles)
                {
                    const uint32_t hash = (piece * 2654435761u) >> 16;
                    pieces[piece].stays = double(hash & 0xffff) < keep * 65536.0;
                }
                for (unsigned int v = 0; v < vertexCount; ++v)
                {
                    auto found = pieces.find(root(v));
                    if (found == pieces.end())
                        continue;
                    found->second.sum += vsg::dvec3(positions[v]);
                    ++found->second.count;
                }
                const double grow = 1.0 / std::sqrt(keep);

                // Enlarged cards must not stick out of the crown, so they stay inside an ellipsoid around it
                auto divide = [](const vsg::dvec3& a, const vsg::dvec3& b) {
                    return vsg::dvec3(a.x / b.x, a.y / b.y, a.z / b.z);
                };
                const double big = std::numeric_limits<double>::max();
                vsg::dvec3 low(big, big, big), high(-big, -big, -big);
                for (unsigned int v = 0; v < vertexCount; ++v)
                {
                    if (pieces.find(root(v)) == pieces.end())
                        continue;
                    const vsg::dvec3 p(positions[v]);
                    for (int i = 0; i < 3; ++i)
                    {
                        low[i] = std::min(low[i], p[i]);
                        high[i] = std::max(high[i], p[i]);
                    }
                }
                const vsg::dvec3 crownCenter = (low + high) * 0.5;
                vsg::dvec3 crownRadius;
                for (int i = 0; i < 3; ++i)
                    crownRadius[i] = std::max((high[i] - low[i]) * 0.5, 1.0);
                double stretch = 1.0;
                for (unsigned int v = 0; v < vertexCount; ++v)
                {
                    if (pieces.find(root(v)) != pieces.end())
                        stretch = std::max(
                            stretch, vsg::length(divide(vsg::dvec3(positions[v]) - crownCenter, crownRadius)));
                }
                crownRadius = crownRadius * stretch;

                grown = vsg::vec3Array::create(static_cast<uint32_t>(vertexCount));
                for (unsigned int v = 0; v < vertexCount; ++v)
                {
                    vsg::vec3 p = positions[v];
                    auto found = pieces.find(root(v));
                    if (found != pieces.end() && found->second.stays && found->second.count)
                    {
                        const vsg::dvec3 center = found->second.sum / double(found->second.count);
                        vsg::dvec3 moved = center + (vsg::dvec3(p) - center) * grow;
                        const double outside = vsg::length(divide(moved - crownCenter, crownRadius));
                        if (outside > 1.0)
                            moved = crownCenter + (moved - crownCenter) / outside;
                        p = vsg::vec3(moved);
                    }
                    (*grown)[v] = p;
                }
                for (size_t t = 0; t < indices.size(); t += 3)
                    if (pieces[root(indices[t])].stays)
                        kept.insert(kept.end(), { indices[t], indices[t + 1], indices[t + 2] });
                if (kept.empty())
                    return {};
            }
            else
            {
                kept.resize(indices.size());
                float resultError = 0.f;
                const size_t count = meshopt_simplify(kept.data(), indices.data(), indices.size(), &positions[0].x,
                    vertexCount, sizeof(vsg::vec3), 0, static_cast<float>(error),
                    (lockBorder ? unsigned(meshopt_SimplifyLockBorder) : 0u) | meshopt_SimplifyErrorAbsolute,
                    &resultError);
                if (count < 3)
                {
                    collapsed = true; // the whole mesh is smaller than the error
                    return {};
                }
                if (count * 20 >= indices.size() * 19)
                    return {}; // less than 5% saved, not worth a copy
                kept.resize(count);
            }

            // Only the vertices that are still used, in the order they are first needed
            std::vector<int> remap(vertexCount, -1);
            std::vector<unsigned int> order;
            for (unsigned int& index : kept)
            {
                if (remap[index] < 0)
                {
                    remap[index] = static_cast<int>(order.size());
                    order.push_back(index);
                }
                index = static_cast<unsigned int>(remap[index]);
            }
            vsg::DataList arrays;
            for (size_t a = 0; a < draw.arrays.size(); ++a)
            {
                const vsg::Data& source = (a == 0 && grown) ? static_cast<const vsg::Data&>(*grown) : *draw.arrays[a]->data;
                auto array = gather(source, order);
                if (auto* id = vsgUtil::ID::get(*draw.arrays[a]->data))
                    vsgUtil::setID(*array, id->id);
                arrays.push_back(array);
            }
            vsg::ref_ptr<vsg::Data> indexArray;
            if (order.size() > 0xffff)
            {
                auto longIndices = vsg::uintArray::create(static_cast<uint32_t>(kept.size()));
                std::copy(kept.begin(), kept.end(), longIndices->begin());
                indexArray = longIndices;
            }
            else
            {
                auto shortIndices = vsg::ushortArray::create(static_cast<uint32_t>(kept.size()));
                for (size_t i = 0; i < kept.size(); ++i)
                    (*shortIndices)[i] = static_cast<uint16_t>(kept[i]);
                indexArray = shortIndices;
            }
            auto result = vsg::VertexIndexDraw::create();
            result->assignArrays(arrays);
            result->assignIndices(indexArray);
            result->indexCount = static_cast<uint32_t>(kept.size());
            result->instanceCount = 1;
            return result;
        }

        /*
            Inside a chunk the objects are split into blocks of cells. Parts of a block with the same state and the same
            array layout become one draw, culled together with the block. Transparent parts are merged the same way,
            each set under a DepthSorted of its own. At this distance nobody sees the order inside a set.

            An object stays separate if it has billboards, blending without a DepthSorted, something other than
            triangle lists or nodes that aren't known here. Switches use the branches that are on.
        */
        struct MergePiece
        {
            const vsg::StateGroup* stateGroup = nullptr;
            const vsg::VertexIndexDraw* draw = nullptr;
            vsg::dmat4 matrix; // to world space
            int bin = -1; // of the DepthSorted, -1 for opaque parts
        };

        struct MergeKey
        {
            std::vector<const vsg::StateCommand*> state;
            std::vector<std::pair<size_t, int>> arrays; // type and vsgUtil::ID
            int bin = -1;
            bool operator<(const MergeKey& rhs) const
            {
                return std::tie(state, arrays, bin) < std::tie(rhs.state, rhs.arrays, rhs.bin);
            }
        };

        struct MergeBlock
        {
            std::map<MergeKey, std::vector<MergePiece>> sets;
            double distance = std::numeric_limits<double>::max(); // to the nearest object
        };

        int arrayId(const vsg::Data& data)
        {
            auto id = vsgUtil::ID::get(data);
            return id ? id->id : -1;
        }

        // Pipeline::Graphics leaves the defines of a shader in the hints of its module
        bool pipelineHasDefine(const vsg::GraphicsPipeline& pipeline, const std::string& define)
        {
            for (const auto& stage : pipeline.stages)
                if (stage && stage->module && stage->module->hints && stage->module->hints->defines.count(define))
                    return true;
            return false;
        }

        // Particles don't work without an object of their own, so the model is drawn without them, like in 0.47
        bool particleState(const vsg::StateGroup& stateGroup)
        {
            for (const auto& command : stateGroup.stateCommands)
                if (auto* bind = dynamic_cast<const vsg::BindGraphicsPipeline*>(command.get()))
                    if (bind->pipeline && pipelineHasDefine(*bind->pipeline, "PARTICLE"))
                        return true;
            return false;
        }

        // The draw below a state group, or null if it can't be merged
        const vsg::VertexIndexDraw* mergeableDraw(const vsg::StateGroup& stateGroup, bool allowBlend)
        {
            if (stateGroup.children.size() != 1 || !stateGroup.children[0]
                || typeid(*stateGroup.children[0]) != typeid(vsg::VertexIndexDraw))
                return nullptr;
            bool pipelineFound = false;
            for (const auto& command : stateGroup.stateCommands)
            {
                auto* bind = dynamic_cast<const vsg::BindGraphicsPipeline*>(command.get());
                if (!bind || !bind->pipeline)
                    continue;
                pipelineFound = true;
                for (const auto& state : bind->pipeline->pipelineStates)
                {
                    if (auto* inputAssembly = dynamic_cast<const vsg::InputAssemblyState*>(state.get()))
                        if (inputAssembly->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
                            return nullptr;
                    if (auto* blend = dynamic_cast<const vsg::ColorBlendState*>(state.get()))
                        for (const auto& attachment : blend->attachments)
                            if (attachment.blendEnable && !allowBlend)
                                return nullptr;
                }
                if (pipelineHasDefine(*bind->pipeline, "BILLBOARD"))
                    return nullptr;
            }
            if (!pipelineFound)
                return nullptr;
            const auto* draw = static_cast<const vsg::VertexIndexDraw*>(stateGroup.children[0].get());
            if (!isPlainMesh(*draw) || arrayId(*draw->arrays[0]->data) != -1)
                return nullptr;
            return draw;
        }

        // Adds the parts of a model. False if the model can't be merged and has to stay a separate object.
        bool collectPieces(const vsg::Node& node, const vsg::dmat4& matrix, const vsg::dvec3& eye,
            std::vector<MergePiece>& out)
        {
            const auto& type = typeid(node);
            if (type == typeid(vsg::StateGroup))
            {
                const auto& stateGroup = static_cast<const vsg::StateGroup&>(node);
                if (particleState(stateGroup))
                    return true;
                const vsg::VertexIndexDraw* draw = mergeableDraw(stateGroup, false);
                if (!draw)
                    return false;
                out.push_back({ &stateGroup, draw, matrix });
                return true;
            }
            if (type == typeid(vsg::DepthSorted))
            {
                const auto& depthSorted = static_cast<const vsg::DepthSorted&>(node);
                // The compute part of a particle system
                if (depthSorted.child && typeid(*depthSorted.child) == typeid(vsg::Commands))
                    return true;
                if (!depthSorted.child || typeid(*depthSorted.child) != typeid(vsg::StateGroup))
                    return false;
                const auto& stateGroup = static_cast<const vsg::StateGroup&>(*depthSorted.child);
                if (particleState(stateGroup))
                    return true;
                const vsg::VertexIndexDraw* draw = mergeableDraw(stateGroup, true);
                if (!draw)
                    return false;
                out.push_back({ &stateGroup, draw, matrix, depthSorted.binNumber });
                return true;
            }
            auto children = [&](const vsg::Group& group, const vsg::dmat4& m) {
                for (const auto& child : group.children)
                    if (child && !collectPieces(*child, m, eye, out))
                        return false;
                return true;
            };
            if (type == typeid(vsg::Group) || type == typeid(vsg::CullGroup) || type == typeid(vsgUtil::ScopedCullGroup))
                return children(static_cast<const vsg::Group&>(node), matrix);
            if (type == typeid(vsg::MatrixTransform))
            {
                const auto& transform = static_cast<const vsg::MatrixTransform&>(node);
                return children(transform, matrix * transform.matrix);
            }
            if (type == typeid(Anim::Transform))
            {
                const auto& transform = static_cast<const Anim::Transform&>(node);
                return children(transform, matrix * transform.t_transform(vsg::dmat4()));
            }
            if (type == typeid(vsg::CullNode) || type == typeid(vsgUtil::ScopedCullNode))
            {
                const auto& cullNode = static_cast<const vsg::CullNode&>(node);
                return !cullNode.child || collectPieces(*cullNode.child, matrix, eye, out);
            }
            if (type == typeid(vsgUtil::DistanceLOD))
            {
                // The level for the current distance, measured in model units
                const auto& lod = static_cast<const vsgUtil::DistanceLOD&>(node);
                const double scale = vsg::length(vsg::dvec3(matrix[0][0], matrix[0][1], matrix[0][2]));
                const double distance = vsg::length(matrix * lod.center - eye) / (scale > 0.0 ? scale : 1.0);
                const size_t count = std::min(lod.children.size(), lod.ranges.size());
                for (size_t i = 0; i < count; ++i)
                    if (lod.children[i] && distance >= lod.ranges[i].first && distance < lod.ranges[i].second
                        && !collectPieces(*lod.children[i], matrix, eye, out))
                        return false;
                return true;
            }
            if (type == typeid(vsg::Switch))
            {
                for (const auto& child : static_cast<const vsg::Switch&>(node).children)
                    if (child.mask != vsg::MASK_OFF && child.node && !collectPieces(*child.node, matrix, eye, out))
                        return false;
                return true;
            }
            return false;
        }

        MergeKey mergeKey(const MergePiece& piece)
        {
            MergeKey key;
            for (const auto& command : piece.stateGroup->stateCommands)
                key.state.push_back(command.get());
            for (const auto& info : piece.draw->arrays)
                key.arrays.emplace_back(typeid(*info->data).hash_code(), arrayId(*info->data));
            key.bin = piece.bin;
            return key;
        }

        template <class ArrayType>
        void copyInto(const vsg::Data& from, vsg::Data& to, uint32_t offset)
        {
            const auto& source = static_cast<const ArrayType&>(from);
            auto& target = static_cast<ArrayType&>(to);
            for (size_t i = 0; i < source.size(); ++i)
                target[offset + i] = source[i];
        }

        vsg::dsphere boundingSphere(const vsg::vec3Array& vertices, size_t begin, size_t end)
        {
            vsg::box box;
            for (size_t i = begin; i < end; ++i)
                box.add(vertices[i]);
            if (!box.valid())
                return {};
            const vsg::vec3 center = (box.min + box.max) * 0.5f;
            float radius2 = 0.f;
            for (size_t i = begin; i < end; ++i)
                radius2 = std::max(radius2, vsg::length2(vertices[i] - center));
            return { vsg::dvec3(center), std::sqrt(static_cast<double>(radius2)) };
        }

        // Bakes the parts of a set into one draw: positions relative to origin, normals with the inverse transpose.
        // boxes gets the box of each part.
        vsg::ref_ptr<vsgUtil::MergedDraw> mergeSet(
            const std::vector<MergePiece>& pieces, const vsg::dvec3& origin, std::vector<vsg::dbox>& boxes)
        {
            const int normalId = static_cast<int>(Pipeline::Mode::NORMAL);
            const MergePiece& first = pieces.front();
            uint32_t vertexCount = 0, indexCount = 0;
            for (const MergePiece& piece : pieces)
            {
                vertexCount += piece.draw->arrays[0]->data->valueCount();
                indexCount += piece.draw->indexCount;
            }

            vsg::DataList arrays;
            for (size_t a = 0; a < first.draw->arrays.size(); ++a)
            {
                const vsg::Data& prototype = *first.draw->arrays[a]->data;
                vsg::ref_ptr<vsg::Data> merged;
                if (typeid(prototype) == typeid(vsg::vec2Array))
                    merged = vsg::vec2Array::create(vertexCount);
                else if (typeid(prototype) == typeid(vsg::vec3Array))
                    merged = vsg::vec3Array::create(vertexCount);
                else
                    merged = vsg::vec4Array::create(vertexCount);
                const int id = arrayId(prototype);
                if (id != -1)
                    vsgUtil::setID(*merged, id);
                uint32_t offset = 0;
                for (const MergePiece& piece : pieces)
                {
                    const vsg::Data& source = *piece.draw->arrays[a]->data;
                    const vsg::dmat4& m = piece.matrix;
                    if (a == 0)
                    {
                        const auto& positions = static_cast<const vsg::vec3Array&>(source);
                        auto& target = static_cast<vsg::vec3Array&>(*merged);
                        vsg::dbox& box = boxes.emplace_back();
                        for (size_t i = 0; i < positions.size(); ++i)
                        {
                            const vsg::dvec3 world = m * vsg::dvec3(positions[i]);
                            box.add(world);
                            target[offset + i] = vsg::vec3(world - origin);
                        }
                    }
                    else if (id == normalId && typeid(source) == typeid(vsg::vec3Array))
                    {
                        const vsg::dmat4 inverse = vsg::inverse(m);
                        const auto& normals = static_cast<const vsg::vec3Array&>(source);
                        auto& target = static_cast<vsg::vec3Array&>(*merged);
                        for (size_t i = 0; i < normals.size(); ++i)
                        {
                            const vsg::dvec3 n(normals[i]);
                            vsg::dvec3 baked(inverse[0][0] * n.x + inverse[0][1] * n.y + inverse[0][2] * n.z,
                                inverse[1][0] * n.x + inverse[1][1] * n.y + inverse[1][2] * n.z,
                                inverse[2][0] * n.x + inverse[2][1] * n.y + inverse[2][2] * n.z);
                            const double length = vsg::length(baked);
                            if (length > 0.0)
                                baked /= length;
                            target[offset + i] = vsg::vec3(baked);
                        }
                    }
                    else if (typeid(source) == typeid(vsg::vec2Array))
                        copyInto<vsg::vec2Array>(source, *merged, offset);
                    else if (typeid(source) == typeid(vsg::vec3Array))
                        copyInto<vsg::vec3Array>(source, *merged, offset);
                    else
                        copyInto<vsg::vec4Array>(source, *merged, offset);
                    offset += source.valueCount();
                }
                arrays.push_back(merged);
            }

            vsg::ref_ptr<vsg::Data> indices;
            vsg::ref_ptr<vsg::ushortArray> shortIndices;
            vsg::ref_ptr<vsg::uintArray> longIndices;
            if (vertexCount > 0xffff)
                indices = longIndices = vsg::uintArray::create(indexCount);
            else
                indices = shortIndices = vsg::ushortArray::create(indexCount);
            auto draw = vsgUtil::MergedDraw::create();
            draw->parts.reserve(pieces.size());
            const auto& positions = static_cast<const vsg::vec3Array&>(*arrays[0]);
            uint32_t base = 0, at = 0;
            for (const MergePiece& piece : pieces)
            {
                const vsg::Data& source = *piece.draw->indices->data;
                for (uint32_t i = 0; i < piece.draw->indexCount; ++i, ++at)
                {
                    const uint32_t index = indexAt(source, i) + base;
                    if (longIndices)
                        (*longIndices)[at] = index;
                    else
                        (*shortIndices)[at] = static_cast<uint16_t>(index);
                }
                const uint32_t next = base + piece.draw->arrays[0]->data->valueCount();
                draw->parts.push_back({ boundingSphere(positions, base, next), at });
                base = next;
            }

            draw->assignArrays(arrays);
            draw->assignIndices(indices);
            draw->indexCount = indexCount;
            draw->instanceCount = 1;
            return draw;
        }

        /*
            Copies a model with its draws simplified. State, textures and nodes that aren't known here are shared with
            the original.
        */
        class LodBuilder
        {
        public:
            explicit LodBuilder(int level)
                : mError(lodError(level))
                , mKeep(cardKeep(level))
                , mLockBorder(level < sFreeEdgeLevel)
            {
            }

            vsg::ref_ptr<vsg::Node> rebuild(const vsg::ref_ptr<vsg::Node>& node)
            {
                if (!node)
                    return node;
                auto found = mDone.find(node.get());
                if (found != mDone.end())
                    return found->second;
                vsg::ref_ptr<vsg::Node> result = node;
                const auto& type = typeid(*node);
                if (type == typeid(vsg::StateGroup))
                {
                    const auto& stateGroup = static_cast<const vsg::StateGroup&>(*node);
                    const bool triangleList = topology(stateGroup) == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                    vsg::Group::Children children;
                    bool changed = false;
                    for (const auto& child : stateGroup.children)
                    {
                        vsg::ref_ptr<vsg::Node> copy = child;
                        if (child && typeid(*child) == typeid(vsg::VertexIndexDraw))
                        {
                            bool collapsed = false;
                            if (triangleList)
                                if (auto simplified = simplifyDraw(static_cast<const vsg::VertexIndexDraw&>(*child),
                                        mError, mKeep, mLockBorder, collapsed))
                                    copy = simplified;
                            if (collapsed)
                            {
                                changed = true;
                                continue;
                            }
                        }
                        else
                            copy = rebuild(child);
                        changed = changed || copy != child;
                        children.push_back(copy);
                    }
                    // Nothing left to draw: an empty group, because collectPieces doesn't take state without a draw
                    if (children.empty() && !stateGroup.children.empty())
                        result = vsg::Group::create();
                    else if (changed)
                    {
                        auto copy = vsg::StateGroup::create();
                        copy->stateCommands = stateGroup.stateCommands;
                        copy->children = std::move(children);
                        result = copy;
                    }
                }
                else if (type == typeid(vsg::Group) || type == typeid(vsg::MatrixTransform) || type == typeid(Anim::Transform)
                    || type == typeid(vsg::CullGroup) || type == typeid(vsgUtil::ScopedCullGroup)
                    || type == typeid(vsgUtil::DistanceLOD))
                {
                    const auto& group = static_cast<const vsg::Group&>(*node);
                    vsg::Group::Children children;
                    bool changed = false;
                    for (const auto& child : group.children)
                    {
                        children.push_back(rebuild(child));
                        changed = changed || children.back() != child;
                    }
                    if (changed)
                        if (auto copy = shallow<vsg::Group>(*node))
                        {
                            copy->children = std::move(children);
                            result = copy;
                        }
                }
                else if (type == typeid(vsg::CullNode) || type == typeid(vsgUtil::ScopedCullNode))
                {
                    const auto& cullNode = static_cast<const vsg::CullNode&>(*node);
                    auto child = rebuild(cullNode.child);
                    if (child != cullNode.child)
                        if (auto copy = shallow<vsg::CullNode>(*node))
                        {
                            copy->child = child;
                            result = copy;
                        }
                }
                else if (type == typeid(vsg::DepthSorted))
                {
                    const auto& depthSorted = static_cast<const vsg::DepthSorted&>(*node);
                    auto child = rebuild(depthSorted.child);
                    if (child && typeid(*child) == typeid(vsg::Group) && static_cast<const vsg::Group&>(*child).children.empty())
                        result = child;
                    else if (child != depthSorted.child)
                        if (auto copy = shallow<vsg::DepthSorted>(*node))
                        {
                            copy->child = child;
                            result = copy;
                        }
                }
                else if (type == typeid(vsg::Switch))
                {
                    const auto& sw = static_cast<const vsg::Switch&>(*node);
                    auto copy = vsg::Switch::create();
                    bool changed = false;
                    for (const auto& child : sw.children)
                    {
                        copy->children.push_back({ child.mask, rebuild(child.node) });
                        changed = changed || copy->children.back().node != child.node;
                    }
                    if (changed)
                        result = copy;
                }
                mDone[node.get()] = result;
                return result;
            }

        private:
            template <class T>
            static vsg::ref_ptr<T> shallow(const vsg::Node& node)
            {
                vsg::ref_ptr<vsg::Object> copy = node.clone(vsg::CopyOp{});
                return vsg::ref_ptr<T>(dynamic_cast<T*>(copy.get()));
            }

            const double mError;
            const double mKeep;
            const bool mLockBorder;
            std::unordered_map<const vsg::Node*, vsg::ref_ptr<vsg::Node>> mDone; // shared subtrees are copied once
        };

        double boxDistance(int x, int y, int size, const vsg::dvec3& eye)
        {
            const double ex = eye.x / sCell, ey = eye.y / sCell;
            const double dx = std::max({ double(x) - ex, 0.0, ex - double(x + size) });
            const double dy = std::max({ double(y) - ey, 0.0, ey - double(y + size) });
            return std::sqrt(dx * dx + dy * dy);
        }

        /*
            How close the eye can get to a chunk while it is shown, in units. A chunk of one cell goes away when its cell
            is loaded, so never closer than a cell. For larger ones the limit follows from ObjectPaging::collect.

            Models are simplified for this distance and not for the one at build time. Otherwise a chunk that was built
            far away would keep its coarse trees until the player stands in front of them.
        */
        double nearestMargin(int size, double lodFactor)
        {
            if (size <= 1)
                return sCell;
            return std::max(1.0, size * lodFactor - sReselectMove) * sCell;
        }

        // The same for an object inside the chunk
        double nearestApproach(const vsg::dvec3& position, int x, int y, int size, double margin)
        {
            const double x0 = x * sCell, y0 = y * sCell, x1 = (x + size) * sCell, y1 = (y + size) * sCell;
            const double inside
                = std::max(0.0, std::min({ position.x - x0, x1 - position.x, position.y - y0, y1 - position.y }));
            return margin + inside;
        }
    }

    void setPluginEncoding(ToUTF8::FromType encoding)
    {
        sPluginEncoding = encoding;
    }

    ToUTF8::FromType pluginEncoding()
    {
        return sPluginEncoding;
    }

    // Builds chunks and reads the far lights in a thread of its own
    struct ObjectPaging::Worker
    {
        // Skinned models need an object of their own and are left out. Particles are dropped when a model is merged, so
        // a model that has them is left out if it can't be merged.
        enum Kind
        {
            Kind_Skinned = 0,
            Kind_Plain = 1,
            Kind_Particles = 2,
        };
        struct Bounds
        {
            vsg::dvec3 center;
            double radius = 0.0;
            int kind = Kind_Plain;
        };
        struct CachedBounds
        {
            uint64_t stamp = 0; // of the model file
            Bounds bounds;
        };
        struct Model
        {
            bool known = false;
            bool failed = false; // can't be read, don't try again
            Bounds bounds;
        };
        struct Request
        {
            Key key;
            vsg::dvec3 eye;
            float minSize = 0.f;
            double distance = 0.0; // to the chunk, in cells
            double pixelAngle = 0.0; // radians per pixel
            double margin = 0.0; // see nearestMargin
        };
        struct Result
        {
            Key key;
            bool skipped = false; // it was no longer needed
            ChunkNodes nodes;
            std::vector<vsg::ref_ptr<vsg::BufferInfo>> mergedData;
            size_t mergedVertices = 0;
        };
        struct FarLightType
        {
            vsg::vec3 color;
            float radius = 0.f;
        };
        struct FarLight
        {
            vsg::dvec3 position;
            uint32_t type = 0;
        };

        MWAnim::Context context;
        const VFS::Manager* vfs = nullptr;
        std::unique_ptr<ObjectReader> reader;
        std::unique_ptr<ObjectReader> lightReader; // light records instead of models
        std::vector<FarLightType> lightTypes; // for the records of lightReader
        std::map<std::pair<int, int>, ESM::Cell> cells; // copies of the exterior cell records

        // Only used by the thread
        std::map<std::pair<int, int>, std::vector<ObjectRef>> refs;
        std::vector<Model> models;
        std::vector<std::string> lowerPaths;
        std::map<std::pair<uint32_t, int>, vsg::ref_ptr<vsg::Node>> lods; // by model and level
        std::unordered_map<std::string, CachedBounds> boundsCache; // by path, kept on disk
        boost::filesystem::path boundsPath;
        bool boundsDirty = false;

        std::thread thread;
        // The main thread may have to wait for the compile queue, so a thread with normal priority does this part
        vsg::ref_ptr<vsg::OperationThreads> compileThread = vsg::OperationThreads::create(1);
        std::mutex mutex; // for everything below
        std::condition_variable wake;
        bool quit = false;
        std::vector<Request> requests;
        std::set<Key> wanted;
        std::set<Key> preload; // for the next grid, built after the wanted ones
        std::set<ESM::RefNum> disabled;
        std::set<ESM::RefNum> blacklisted; // a subset of disabled
        std::vector<Result> results;
        std::vector<std::pair<int, int>> lightRequests; // the nearest cell is the last one
        std::vector<std::pair<std::pair<int, int>, std::vector<FarLight>>> lightResults;

        void readLights(const std::pair<int, int>& grid)
        {
            std::vector<ObjectRef> list;
            auto cell = cells.find(grid);
            if (cell != cells.end())
            {
                try
                {
                    lightReader->read(cell->second, list);
                }
                catch (const std::exception& e)
                {
                    Log(Debug::Error) << "Object paging: lights of cell " << grid.first << "," << grid.second << ": "
                                      << e.what();
                }
            }
            std::vector<FarLight> lights;
            std::lock_guard lock(mutex);
            for (const ObjectRef& ref : list)
            {
                if (!disabled.count(ref.refNum))
                    lights.push_back({ vsg::dvec3(ref.position[0], ref.position[1], ref.position[2]), ref.model });
            }
            lightResults.emplace_back(grid, std::move(lights));
        }

        // The merged arrays go to the GPU with the next frame, and too much at once makes it stutter. A chunk that is
        // larger than the whole budget goes when nothing else is waiting.
        void waitForUploadBudget(size_t bytes)
        {
            const auto start = std::chrono::steady_clock::now();
            while (true)
            {
                const uint64_t pending = vsgUtil::pendingUploadBytes();
                if (pending == 0 || pending + bytes <= vsgUtil::sUploadBudget)
                    return;
                if (std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(250))
                    return;
                {
                    std::lock_guard lock(mutex);
                    if (quit)
                        return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }

        // Valid until the next call
        const std::vector<ObjectRef>& cellRefs(int x, int y)
        {
            const std::pair<int, int> grid(x, y);
            auto found = refs.find(grid);
            if (found != refs.end())
                return found->second;
            if (refs.size() >= sCachedCells)
                refs.clear();
            std::vector<ObjectRef>& list = refs[grid];
            auto cell = cells.find(grid);
            if (cell != cells.end())
                reader->read(cell->second, list);
            return list;
        }

        bool loadModel(uint32_t index, vsg::ref_ptr<vsg::Node>& node)
        {
            Model& m = models[index];
            if (m.failed)
                return false;
            try
            {
                node = context.readNode(reader->modelPath(index));
                const auto box = node ? vsg::visit<vsg::ComputeBounds>(node).bounds : vsg::dbox();
                if (!box.valid())
                {
                    m.failed = true;
                    node = {};
                    return false;
                }
                m.bounds.center = (box.min + box.max) * 0.5;
                m.bounds.radius = vsg::length(box.max - box.min) * 0.5;
                const Anim::Contents contents = Anim::Meta::getContents(*node);
                m.bounds.kind = contents.contains(Anim::Contents::Skins) ? Kind_Skinned
                    : contents.contains(Anim::Contents::Particles)       ? Kind_Particles
                                                                         : Kind_Plain;
                m.known = true;
                CachedBounds& cached = boundsCache[lowerPaths[index]];
                const uint64_t stamp = vfs->getStamp(lowerPaths[index]);
                boundsDirty |= cached.stamp != stamp;
                cached = { stamp, m.bounds };
                return true;
            }
            catch (const std::exception& e)
            {
                m.failed = true;
                node = {};
                Log(Debug::Warning) << "Object paging: model '" << reader->modelPath(index) << "': " << e.what();
                return false;
            }
        }

        // Fills in the bounds. The model itself is only read if they aren't in the cache, node is set in that case.
        bool findBounds(uint32_t index, vsg::ref_ptr<vsg::Node>& node)
        {
            Model& m = models[index];
            if (m.known)
                return true;
            auto cached = boundsCache.find(lowerPaths[index]);
            if (m.failed || cached == boundsCache.end() || cached->second.stamp != vfs->getStamp(lowerPaths[index]))
                return loadModel(index, node);
            m.bounds = cached->second.bounds;
            m.known = true;
            return true;
        }

        vsg::ref_ptr<vsg::Node> simplified(uint32_t model, int level, const vsg::ref_ptr<vsg::Node>& node)
        {
            auto& lod = lods[{ model, level }];
            if (!lod)
                lod = LodBuilder(level).rebuild(node);
            return lod;
        }

        void build(const Request& request, Result& result)
        {
            std::set<ESM::RefNum> disabledRefs;
            {
                std::lock_guard lock(mutex);
                disabledRefs = disabled;
            }
            // Only here: the pieces collected below point into these models
            if (lods.size() >= sLodCacheSize)
                lods.clear();
            std::unordered_map<uint32_t, vsg::ref_ptr<vsg::Node>> loaded;

            // Separate objects with their model and distance for sorting
            std::vector<std::tuple<const vsg::Node*, double, vsg::ref_ptr<vsg::Node>>> instances;
            std::map<std::pair<int, int>, MergeBlock> blocks;
            vsg::dbox instancesBox;
            for (int x = request.key.x; x < request.key.x + request.key.size; ++x)
                for (int y = request.key.y; y < request.key.y + request.key.size; ++y)
                    for (const ObjectRef& ref : cellRefs(x, y))
                    {
                        if (disabledRefs.count(ref.refNum))
                            continue;
                        vsg::ref_ptr<vsg::Node> node;
                        auto known = loaded.find(ref.model);
                        if (known != loaded.end())
                            node = known->second;
                        else if (!findBounds(ref.model, node))
                            continue;
                        const Bounds& bounds = models[ref.model].bounds;
                        if (bounds.kind == Kind_Skinned)
                            continue;
                        const vsg::dvec3 position(ref.position[0], ref.position[1], ref.position[2]);
                        const double radius = bounds.radius * ref.scale;
                        const double distance = vsg::length(position - request.eye);
                        if (radius < distance * request.minSize)
                            continue;
                        // The cached bounds can be out of date, so look at the kind again
                        if (!node && (!loadModel(ref.model, node) || bounds.kind == Kind_Skinned))
                            continue;
                        loaded[ref.model] = node;

                        const double nearest = nearestApproach(
                            position, request.key.x, request.key.y, request.key.size, request.margin);
                        const int level = lodLevel(nearest, ref.scale, request.pixelAngle);
                        const vsg::ref_ptr<vsg::Node> shown = level > 0 ? simplified(ref.model, level, node) : node;

                        const vsg::dmat4 matrix = objectMatrix(ref);
                        const vsg::dsphere sphere(matrix * bounds.center, radius);
                        std::vector<MergePiece> pieces;
                        const bool mergeable = collectPieces(*shown, matrix, request.eye, pieces);
                        if (!mergeable && bounds.kind == Kind_Particles)
                            continue;
                        if (mergeable)
                        {
                            const int cellX = static_cast<int>(std::floor(ref.position[0] / sCell));
                            const int cellY = static_cast<int>(std::floor(ref.position[1] / sCell));
                            MergeBlock& block = blocks[{ floorDiv(cellX - request.key.x, sMergeBlock),
                                floorDiv(cellY - request.key.y, sMergeBlock) }];
                            for (const MergePiece& piece : pieces)
                                block.sets[mergeKey(piece)].push_back(piece);
                            block.distance = std::min(block.distance, distance);
                        }
                        else
                        {
                            instancesBox.add(sphere.center - vsg::dvec3(radius, radius, radius));
                            instancesBox.add(sphere.center + vsg::dvec3(radius, radius, radius));
                            auto transform = vsg::MatrixTransform::create(matrix);
                            transform->addChild(shown);
                            instances.emplace_back(
                                shown.get(), distance, vsgUtil::ScopedCullNode::create(sphere, transform.get()));
                        }
                    }
            if (instances.empty() && blocks.empty())
                return;

            std::vector<std::pair<double, vsg::ref_ptr<vsg::Node>>> merged;
            vsg::dbox mergedBox;
            for (auto& [index, block] : blocks)
            {
                // Vertices are relative to the middle of the block, floats aren't precise enough for the whole world
                const double size = sMergeBlock * sCell;
                const vsg::dvec3 origin((request.key.x * sCell) + (index.first + 0.5) * size,
                    (request.key.y * sCell) + (index.second + 0.5) * size, 0.0);
                auto transform = vsg::MatrixTransform::create(vsg::translate(origin));
                vsg::dbox blockBox;
                Render::BoxGrid opaqueBoxes(sOcclusionBox);
                uint32_t opaqueIndices = 0;
                bool hideable = true;
                for (auto& [key, pieces] : block.sets)
                {
                    auto stateGroup = vsg::StateGroup::create();
                    stateGroup->stateCommands = pieces.front().stateGroup->stateCommands;
                    std::vector<vsg::dbox> boxes;
                    auto draw = mergeSet(pieces, origin, boxes);
                    stateGroup->addChild(draw);
                    vsg::dbox setBox;
                    for (const vsg::dbox& box : boxes)
                        setBox.add(box);
                    if (!setBox.valid())
                        continue;
                    result.mergedVertices += draw->arrays.front()->data->valueCount();
                    result.mergedData.insert(result.mergedData.end(), draw->arrays.begin(), draw->arrays.end());
                    result.mergedData.push_back(draw->indices);
                    blockBox.add(setBox);
                    const vsg::dsphere setBound(
                        (setBox.min + setBox.max) * 0.5 - origin, vsg::length(setBox.max - setBox.min) * 0.5);
                    // The view draws the sorted sets later than the block, so it doesn't matter for them if the block is
                    // hidden
                    if (key.bin >= 0)
                        transform->addChild(vsg::DepthSorted::create(key.bin, setBound, stateGroup));
                    else
                    {
                        transform->addChild(vsgUtil::ScopedCullNode::create(setBound, stateGroup.get()));
                        for (const vsg::dbox& box : boxes)
                            opaqueBoxes.add(box);
                        opaqueIndices += draw->indexCount;
                        hideable = hideable && canBeHidden(*stateGroup);
                    }
                }
                if (!blockBox.valid())
                    continue;
                auto group = Render::OcclusionGroup::create(vsgUtil::toSphere(blockBox),
                    hideable ? opaqueBoxes.boxes() : std::vector<vsg::dbox>(), opaqueIndices);
                group->children.push_back(transform);
                merged.emplace_back(block.distance, group);
                mergedBox.add(blockBox);
            }

            // Nearest first, so that they hide what is behind them. The separate objects are grouped by model, which
            // saves state changes.
            std::stable_sort(merged.begin(), merged.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            std::stable_sort(instances.begin(), instances.end(), [](const auto& a, const auto& b) {
                return std::get<0>(a) != std::get<0>(b) ? std::get<0>(a) < std::get<0>(b) : std::get<1>(a) < std::get<1>(b);
            });

            ChunkNodes nodes;
            auto compileGroup = vsg::Group::create();
            if (!merged.empty())
            {
                auto group = vsgUtil::ScopedCullGroup::create(vsgUtil::toSphere(mergedBox));
                for (auto& [distance, node] : merged)
                    group->children.push_back(node);
                nodes.merged = group;
                compileGroup->addChild(group);
            }
            if (!instances.empty())
            {
                auto group = vsgUtil::ScopedCullGroup::create(vsgUtil::toSphere(instancesBox));
                for (auto& [model, distance, instance] : instances)
                    group->children.push_back(instance);
                nodes.separate = group;
                compileGroup->addChild(group);
            }

            size_t uploadBytes = 0;
            for (const auto& info : result.mergedData)
                if (info && info->data)
                    uploadBytes += info->data->dataSize();
            waitForUploadBudget(uploadBytes);
            bool compiled = false;
            auto compile = vsg::ref_ptr{ new vsgUtil::OperationFunc(
                [&] { compiled = context.compileContext->compile(compileGroup); }) };
            compileThread->add(compile);
            compile->wait();
            if (!compiled)
            {
                Log(Debug::Error) << "Object paging: failed to compile chunk " << request.key.x << "," << request.key.y;
                return;
            }
            result.nodes = nodes;
        }

        void loadBounds()
        {
            boost::filesystem::ifstream in(boundsPath);
            std::string line;
            while (std::getline(in, line))
            {
                const size_t tab = line.find('\t');
                if (tab == std::string::npos)
                    continue;
                std::istringstream numbers(line.substr(tab + 1));
                CachedBounds cached;
                Bounds& bounds = cached.bounds;
                if (numbers >> cached.stamp >> bounds.center.x >> bounds.center.y >> bounds.center.z >> bounds.radius
                    >> bounds.kind)
                    boundsCache[line.substr(0, tab)] = cached;
            }
        }

        void saveBounds()
        {
            if (!boundsDirty)
                return;
            boost::filesystem::path temporary = boundsPath;
            temporary += ".tmp";
            {
                boost::filesystem::ofstream out(temporary, std::ios::trunc);
                out.precision(9);
                for (const auto& [path, cached] : boundsCache)
                {
                    const Bounds& bounds = cached.bounds;
                    out << path << '\t' << cached.stamp << ' ' << bounds.center.x << ' ' << bounds.center.y << ' '
                        << bounds.center.z << ' ' << bounds.radius << ' ' << bounds.kind << '\n';
                }
                if (!out)
                    return;
            }
            boost::system::error_code error;
            boost::filesystem::rename(temporary, boundsPath, error);
            boundsDirty = false;
        }

        void run()
        {
            Misc::setCurrentThreadName("paging");
            lowerThreadPriority();
            loadBounds();
            while (true)
            {
                std::pair<int, int> lightCell;
                bool haveLightCell = false;
                Request request;
                bool haveRequest = false;
                bool needed = false;
                {
                    std::lock_guard lock(mutex);
                    if (quit)
                        return;
                    // Lights first, a cell takes only milliseconds
                    if (!lightRequests.empty())
                    {
                        lightCell = lightRequests.back();
                        lightRequests.pop_back();
                        haveLightCell = true;
                    }
                    else if (!requests.empty())
                    {
                        // Requests nobody needs any more cost nothing and go first, preloading goes last
                        auto rank = [this](const Request& r) {
                            return wanted.count(r.key) ? 1 : preload.count(r.key) ? 2 : 0;
                        };
                        auto best = std::min_element(
                            requests.begin(), requests.end(), [&rank](const Request& a, const Request& b) {
                                const int ra = rank(a), rb = rank(b);
                                return ra != rb ? ra < rb : a.distance < b.distance;
                            });
                        request = *best;
                        requests.erase(best);
                        needed = rank(request) != 0;
                        haveRequest = true;
                    }
                }
                if (haveLightCell)
                {
                    readLights(lightCell);
                    continue;
                }
                if (!haveRequest)
                {
                    saveBounds();
                    std::unique_lock lock(mutex);
                    wake.wait(lock, [this] { return quit || !requests.empty() || !lightRequests.empty(); });
                    continue;
                }
                Result result;
                result.key = request.key;
                result.skipped = !needed;
                if (needed)
                {
                    try
                    {
                        build(request, result);
                    }
                    catch (const std::exception& e)
                    {
                        Log(Debug::Error) << "Object paging: chunk " << request.key.x << "," << request.key.y << ": "
                                          << e.what();
                        result = {};
                        result.key = request.key;
                    }
                }
                std::lock_guard lock(mutex);
                results.push_back(std::move(result));
            }
        }
    };

    ObjectPaging::ObjectPaging(const MWAnim::Context& context)
        : mContext(context)
    {
        mFarLights = vsg::Group::create();
        mMerged = vsg::Group::create();
        mSeparate = vsg::Group::create();
        mRoot = vsg::Group::create();
        mRoot->children = { mMerged, mSeparate };
    }

    ObjectPaging::~ObjectPaging()
    {
        if (!mWorker)
            return;
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->quit = true;
        }
        mWorker->wake.notify_all();
        if (mWorker->thread.joinable())
            mWorker->thread.join();
        mWorker->saveBounds();
    }

    void ObjectPaging::setStore(const MWWorld::ESMStore& store, const VFS::Manager& vfs,
        const boost::filesystem::path& cacheDirectory, ToUTF8::FromType encoding)
    {
        if (mWorker || !Settings::Manager::getBool("object paging", "Terrain"))
            return;
        std::map<std::string, std::string> models;
        auto add = [&](const std::string& id, const std::string& model) {
            if (model.empty())
                return;
            // The game hides the editor markers too
            const std::string lowerId = Misc::StringUtils::lowerCase(id);
            if (lowerId == "prisonmarker" || lowerId == "divinemarker" || lowerId == "templemarker" || lowerId == "northmarker"
                || lowerId == "doormarker" || lowerId == "travelmarker")
                return;
            std::string file = Misc::StringUtils::lowerCase(model);
            const size_t slash = file.find_last_of("\\/");
            if (slash != std::string::npos)
                file = file.substr(slash + 1);
            if (file.rfind("marker", 0) == 0)
                return;
            models[lowerId] = "meshes\\" + model;
        };
        for (const ESM::Static& record : store.get<ESM::Static>())
            add(record.mId, record.mModel);
        for (const ESM::Activator& record : store.get<ESM::Activator>())
            add(record.mId, record.mModel);
        for (const ESM::Door& record : store.get<ESM::Door>())
            add(record.mId, record.mModel);

        mWorker = std::make_unique<Worker>();
        mWorker->context = mContext;
        mWorker->vfs = &vfs;
        mWorker->reader = std::make_unique<ObjectReader>(models, encoding);
        mWorker->models.resize(mWorker->reader->modelCount());
        for (size_t i = 0; i < mWorker->reader->modelCount(); ++i)
            mWorker->lowerPaths.push_back(
                Misc::StringUtils::lowerCase(mWorker->reader->modelPath(static_cast<uint32_t>(i))));
        mWorker->boundsPath = cacheDirectory / "model_sizes.txt";

        // Lights that would also be on in a loaded cell
        std::map<std::string, std::string> lightIds;
        std::unordered_map<std::string, Worker::FarLightType> lightTypes;
        for (const ESM::Light& record : store.get<ESM::Light>())
        {
            if ((record.mData.mFlags & ESM::Light::OffDefault) || record.mData.mRadius <= 0)
                continue;
            Worker::FarLightType type;
            type.color = MWAnim::rgbColor(record.mData.mColor);
            if (record.mData.mFlags & ESM::Light::Negative)
                type.color *= -1.f;
            type.radius = static_cast<float>(record.mData.mRadius);
            const std::string id = Misc::StringUtils::lowerCase(record.mId);
            lightIds[id] = id;
            lightTypes[id] = type;
        }
        mWorker->lightReader = std::make_unique<ObjectReader>(lightIds, encoding);
        for (size_t i = 0; i < mWorker->lightReader->modelCount(); ++i)
            mWorker->lightTypes.push_back(lightTypes[mWorker->lightReader->modelPath(static_cast<uint32_t>(i))]);

        const auto& cells = store.get<ESM::Cell>();
        size_t count = 0;
        for (auto it = cells.extBegin(); it != cells.extEnd(); ++it)
        {
            const int x = it->getGridX(), y = it->getGridY();
            mWorker->cells[{ x, y }] = *it;
            if (count == 0)
            {
                mCellMin[0] = mCellMax[0] = x;
                mCellMin[1] = mCellMax[1] = y;
            }
            mCellMin[0] = std::min(mCellMin[0], x);
            mCellMin[1] = std::min(mCellMin[1], y);
            mCellMax[0] = std::max(mCellMax[0], x);
            mCellMax[1] = std::max(mCellMax[1], y);
            ++count;
        }
        Worker* worker = mWorker.get();
        mWorker->thread = std::thread([worker] { worker->run(); });
        Log(Debug::Info) << "Object paging: " << count << " exterior cells, " << models.size() << " models";
    }

    vsg::ref_ptr<vsg::Node> ObjectPaging::node() const
    {
        return mRoot;
    }

    vsg::ref_ptr<vsg::Node> ObjectPaging::mergedObjects() const
    {
        return mMerged;
    }

    vsg::ref_ptr<vsg::Node> ObjectPaging::separateObjects() const
    {
        return mSeparate;
    }

    bool ObjectPaging::overlapsGrid(const Key& key, const int* grid) const
    {
        return mGridKnown && key.x < grid[2] && key.x + key.size > grid[0] && key.y < grid[3] && key.y + key.size > grid[1];
    }

    void ObjectPaging::setActiveGrid(int x0, int y0, int x1, int y1)
    {
        // Walking into the next cell, not a jump to another place
        const bool step = mGridKnown && x1 - x0 == mGrid[2] - mGrid[0] && y1 - y0 == mGrid[3] - mGrid[1]
            && std::max(std::abs(x0 - mGrid[0]), std::abs(y0 - mGrid[1])) <= 1;
        mGrid[0] = x0;
        mGrid[1] = y0;
        mGrid[2] = x1;
        mGrid[3] = y1;
        mGridKnown = true;
        mDirty = true;
        mFarLightsDirty = true;
        mPreloadDirty = true;
        // After a step dropStale() takes care of the chunks above the loaded cells
        if (step)
            return;
        for (auto& [key, chunk] : mChunks)
            if (overlapsGrid(key, mGrid))
                hide(chunk);
        if (mChildrenDirty)
            rebuildChildren();
    }

    void ObjectPaging::collect(int x, int y, int size, const vsg::dvec3& eye, double viewCells, double lodFactor,
        const int* grid, std::vector<Key>& out) const
    {
        if (x > mCellMax[0] || y > mCellMax[1] || x + size <= mCellMin[0] || y + size <= mCellMin[1])
            return;
        const double distance = boxDistance(x, y, size, eye);
        if (distance >= viewCells)
            return;
        const Key key{ x, y, size };
        const bool onGrid = overlapsGrid(key, grid);
        // Same rule as for the terrain
        if (!onGrid && size <= std::max(1.0, distance / lodFactor))
        {
            out.push_back(key);
            return;
        }
        if (size == 1)
            return;
        const int half = size / 2;
        collect(x, y, half, eye, viewCells, lodFactor, grid, out);
        collect(x + half, y, half, eye, viewCells, lodFactor, grid, out);
        collect(x, y + half, half, eye, viewCells, lodFactor, grid, out);
        collect(x + half, y + half, half, eye, viewCells, lodFactor, grid, out);
    }

    std::vector<ObjectPaging::Key> ObjectPaging::collect(
        const vsg::dvec3& eye, float viewDistance, const int* grid) const
    {
        std::vector<Key> keys;
        if (mCellMin[0] > mCellMax[0])
            return keys;
        const double lodFactor = terrainLodFactor();
        for (int x = floorDiv(mCellMin[0], sRootSize) * sRootSize; x <= mCellMax[0]; x += sRootSize)
            for (int y = floorDiv(mCellMin[1], sRootSize) * sRootSize; y <= mCellMax[1]; y += sRootSize)
                collect(x, y, sRootSize, eye, viewDistance / sCell, lodFactor, grid, keys);
        return keys;
    }

    void ObjectPaging::request(const std::vector<Key>& keys, const vsg::dvec3& eye)
    {
        const double lodFactor = terrainLodFactor();
        const float minSize = Settings::Manager::getFloat("object paging min size", "Terrain");
        std::vector<Worker::Request> requests;
        for (const Key& key : keys)
        {
            Chunk& chunk = mChunks[key];
            if (chunk.built || chunk.requested)
                continue;
            chunk.requested = true;
            requests.push_back({ key, eye, minSize, boxDistance(key.x, key.y, key.size, eye), mPixelAngle,
                nearestMargin(key.size, lodFactor) });
        }
        if (requests.empty())
            return;
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->requests.insert(mWorker->requests.end(), requests.begin(), requests.end());
        }
        mWorker->wake.notify_one();
    }

    void ObjectPaging::select(const vsg::dvec3& eye, float viewDistance)
    {
        mDirty = false;
        mSelectedEye = eye;
        mSelectedDistance = viewDistance;
        const std::vector<Key> keys = collect(eye, viewDistance, mGrid);

        for (auto& [key, chunk] : mChunks)
            if (chunk.wanted)
            {
                chunk.wanted = false;
                if (chunk.shown)
                    chunk.staleSince = mTime;
            }

        for (const Key& key : keys)
        {
            Chunk& chunk = mChunks[key];
            chunk.wanted = true;
            chunk.staleSince = -1.0;
            chunk.usedFrame = mFrame;
            if (chunk.built && !chunk.nodes.empty() && !waitsForStale(key))
                show(chunk);
        }
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->wanted = std::set<Key>(keys.begin(), keys.end());
        }
        request(keys, eye);
        mPreloadDirty = true;
    }

    void ObjectPaging::rebuildChildren()
    {
        // Nearest first, like the objects in a chunk
        std::vector<std::pair<double, const ChunkNodes*>> shown;
        for (const auto& [key, chunk] : mChunks)
            if (chunk.shown)
                shown.emplace_back(boxDistance(key.x, key.y, key.size, mSelectedEye), &chunk.nodes);
        std::stable_sort(shown.begin(), shown.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        mMerged->children.clear();
        mSeparate->children.clear();
        if (!mFarLights->children.empty())
            mSeparate->children.push_back(mFarLights);
        for (const auto& [distance, nodes] : shown)
        {
            if (nodes->merged)
                mMerged->children.push_back(nodes->merged);
            if (nodes->separate)
                mSeparate->children.push_back(nodes->separate);
        }
        mChildrenDirty = false;
    }

    void ObjectPaging::setDisabled(const ESM::RefNum& refNum, int cellX, int cellY, bool disabled)
    {
        if (!mWorker)
            return;
        {
            std::lock_guard lock(mWorker->mutex);
            if (!disabled && mWorker->blacklisted.count(refNum))
                return;
            if (disabled ? !mWorker->disabled.insert(refNum).second : !mWorker->disabled.erase(refNum))
                return;
        }
        invalidateCell(cellX, cellY);
    }

    void ObjectPaging::blacklist(const ESM::RefNum& refNum, int cellX, int cellY)
    {
        if (!mWorker)
            return;
        {
            std::lock_guard lock(mWorker->mutex);
            // Nothing to rebuild if it was disabled before
            if (!mWorker->blacklisted.insert(refNum).second || !mWorker->disabled.insert(refNum).second)
                return;
        }
        invalidateCell(cellX, cellY);
    }

    void ObjectPaging::invalidateCell(int cellX, int cellY)
    {
        // The old nodes stay for now: what is shown remains until the new chunk is ready, and the GPU can still be
        // drawing what was removed a moment ago
        const Key cell{ cellX, cellY, 1 };
        for (auto& [key, chunk] : mChunks)
        {
            if (!chunk.built || !key.overlaps(cell))
                continue;
            chunk.built = false;
            chunk.requested = false;
            if (chunk.wanted)
                mDirty = true;
        }
        mPreloadDirty = true;
        auto lights = mFarLightCells.find({ cellX, cellY });
        if (lights != mFarLightCells.end())
        {
            lights->second.ready = false;
            lights->second.requested = false;
            mFarLightsDirty = true;
        }
    }

    void ObjectPaging::clear()
    {
        if (mWorker)
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->disabled.clear();
            mWorker->blacklisted.clear();
        }
        hideAll();
    }

    void ObjectPaging::hideAll()
    {
        bool changed = !mFarLights->children.empty();
        for (auto& [key, chunk] : mChunks)
        {
            changed = changed || chunk.shown;
            chunk.shown = false;
            chunk.wanted = false;
        }
        if (mWorker)
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->wanted.clear();
            mWorker->preload.clear();
        }
        mPreloadShifts.clear();
        mPreloadDirty = true;
        mDirty = true;
        dropFarLights();
        if (changed)
            rebuildChildren();
    }

    void ObjectPaging::dropFarLights()
    {
        mFarLightCells.clear();
        mFarLights->children.clear();
        mFarLightsDirty = true;
        if (mWorker)
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->lightRequests.clear();
            mWorker->lightResults.clear();
        }
    }

    void ObjectPaging::setFarLights(bool enabled, float distance)
    {
        // Called by the settings, so the frame may still be recorded. The graph is changed in update.
        distance = std::max(0.f, distance);
        if (enabled == mFarLightsEnabled && distance == mFarLightDistance)
            return;
        mFarLightsEnabled = enabled;
        mFarLightDistance = distance;
        mFarLightsDirty = true;
    }

    void ObjectPaging::updateFarLights(const vsg::dvec3& eye, float viewDistance)
    {
        std::vector<std::pair<std::pair<int, int>, std::vector<Worker::FarLight>>> results;
        {
            std::lock_guard lock(mWorker->mutex);
            std::swap(results, mWorker->lightResults);
        }
        bool changed = false;
        for (auto& [grid, lights] : results)
        {
            auto found = mFarLightCells.find(grid);
            if (found == mFarLightCells.end() || !found->second.requested)
                continue;
            FarLightCell& cell = found->second;
            cell.requested = false;
            cell.ready = true;
            changed = changed || cell.node || !lights.empty();
            cell.node = nullptr;
            if (lights.empty())
                continue;
            cell.node = vsg::Group::create();
            for (const Worker::FarLight& light : lights)
            {
                const Worker::FarLightType& type = mWorker->lightTypes[light.type];
                auto node = View::PointLight::create();
                node->position = light.position;
                node->color = type.color;
                node->intensity = type.radius;
                node->visibleSource = true;
                cell.node->addChild(node);
            }
        }

        const std::pair<int, int> eyeCell(
            static_cast<int>(std::floor(eye.x / sCell)), static_cast<int>(std::floor(eye.y / sCell)));
        if (mFarLightsDirty || eyeCell != mFarLightEyeCell || viewDistance != mFarLightViewDistance)
        {
            mFarLightsDirty = false;
            mFarLightEyeCell = eyeCell;
            mFarLightViewDistance = viewDistance;
            const double reach = (mFarLightDistance > 0.f ? double(mFarLightDistance) : double(viewDistance)) / sCell;
            std::vector<std::pair<double, std::pair<int, int>>> wanted;
            if (mFarLightsEnabled && reach > 0.0)
            {
                const int radius = static_cast<int>(std::ceil(reach)) + 1;
                for (int x = eyeCell.first - radius; x <= eyeCell.first + radius; ++x)
                    for (int y = eyeCell.second - radius; y <= eyeCell.second + radius; ++y)
                    {
                        if (x < mCellMin[0] || x > mCellMax[0] || y < mCellMin[1] || y > mCellMax[1]
                            || overlapsGrid({ x, y, 1 }, mGrid))
                            continue;
                        // A light at the edge of a cell reaches into the next one
                        const double distance = boxDistance(x, y, 1, eye);
                        if (distance <= reach + 0.5)
                            wanted.emplace_back(distance, std::make_pair(x, y));
                    }
            }
            std::set<std::pair<int, int>> keep;
            for (const auto& [distance, grid] : wanted)
                keep.insert(grid);
            for (auto it = mFarLightCells.begin(); it != mFarLightCells.end();)
            {
                if (keep.count(it->first))
                {
                    ++it;
                    continue;
                }
                changed = changed || it->second.node;
                it = mFarLightCells.erase(it);
            }
            // The queue is made anew every time. The thread takes the last cell first.
            std::sort(wanted.begin(), wanted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::vector<std::pair<int, int>> requests;
            for (const auto& [distance, grid] : wanted)
            {
                FarLightCell& cell = mFarLightCells[grid];
                if (cell.ready)
                    continue;
                cell.requested = true;
                requests.push_back(grid);
            }
            const bool any = !requests.empty();
            {
                std::lock_guard lock(mWorker->mutex);
                mWorker->lightRequests = std::move(requests);
            }
            if (any)
                mWorker->wake.notify_one();
        }
        if (changed)
        {
            vsg::Group::Children children;
            for (const auto& [grid, cell] : mFarLightCells)
                if (cell.node)
                    children.push_back(cell.node);
            mFarLights->children = std::move(children);
            mChildrenDirty = true;
        }
    }

    void ObjectPaging::update(const vsg::dvec3& eye, float viewDistance, double pixelAngle, bool cellsReady)
    {
        if (!mWorker)
            return;
        ++mFrame;
        mTime = seconds();
        mPixelAngle = pixelAngle;

        // The disabled and moved objects are remembered indoors too, until a new game
        const MWBase::World* world = MWBase::Environment::get().getWorld();
        if (!world || !world->isCellExterior() || !mGridKnown)
        {
            if (mExterior)
            {
                mExterior = false;
                hideAll();
            }
            return;
        }
        if (!mExterior)
        {
            mExterior = true;
            mDirty = true;
        }

        updateFarLights(eye, viewDistance);

        std::vector<Worker::Result> results;
        {
            std::lock_guard lock(mWorker->mutex);
            std::swap(results, mWorker->results);
        }
        for (Worker::Result& result : results)
        {
            Chunk& chunk = mChunks[result.key];
            chunk.requested = false;
            if (result.skipped)
            {
                // It may be wanted again by now
                if (chunk.wanted)
                    mDirty = true;
                continue;
            }
            chunk.built = true;
            detach(chunk.nodes);
            chunk.nodes = std::move(result.nodes);
            chunk.mergedData = std::move(result.mergedData);
            chunk.mergedVertices = result.mergedVertices;
            chunk.usedFrame = mFrame;
            if (chunk.shown)
                mChildrenDirty = true; // built again because of a disabled object, takes the place of the old one
            else if (chunk.wanted && !chunk.nodes.empty() && !waitsForStale(result.key))
                show(chunk);
        }

        const double moved = std::hypot(eye.x - mSelectedEye.x, eye.y - mSelectedEye.y);
        if (mDirty || moved > sReselectMove * sCell || viewDistance != mSelectedDistance)
            select(eye, viewDistance);

        dropStale(eye, viewDistance, cellsReady);
        releaseMergedData();
        trimCache();
        preload(eye, viewDistance);

        if (mChildrenDirty)
            rebuildChildren();
    }

    // Chunks that are shown but no longer wanted go away when everything that replaces them can be drawn
    void ObjectPaging::dropStale(const vsg::dvec3& eye, float viewDistance, bool cellsReady)
    {
        for (auto& [key, chunk] : mChunks)
        {
            if (!chunk.shown || chunk.wanted)
                continue;
            bool replaced = cellsReady || !overlapsGrid(key, mGrid);
            for (auto it = mChunks.begin(); replaced && it != mChunks.end(); ++it)
                replaced = !it->second.wanted || it->second.built || !it->first.overlaps(key);
            if (replaced || mTime - chunk.staleSince > sStaleTimeout
                || boxDistance(key.x, key.y, key.size, eye) >= viewDistance / sCell)
            {
                hide(chunk);
                showReplacements(key);
            }
        }
    }

    // The graphics card may still be drawing what was visible a moment ago
    void ObjectPaging::detach(const ChunkNodes& nodes) const
    {
        if (!mContext.compileContext)
            return;
        if (nodes.merged)
            mContext.compileContext->detach(nodes.merged);
        if (nodes.separate)
            mContext.compileContext->detach(nodes.separate);
    }

    // Removes the chunks that haven't been used for the longest time
    void ObjectPaging::trimCache()
    {
        size_t count = 0, vertices = 0;
        for (const auto& [key, chunk] : mChunks)
            if (chunk.isIdle())
            {
                ++count;
                vertices += chunk.mergedVertices;
            }
        if (count <= sCachedChunks && vertices <= sCachedMergedVertices)
            return;
        std::vector<std::pair<uint64_t, Key>> order;
        for (const auto& [key, chunk] : mChunks)
            if (chunk.isIdle())
                order.emplace_back(chunk.usedFrame, key);
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [frame, key] : order)
        {
            if (count <= sCachedChunks && vertices <= sCachedMergedVertices)
                break;
            auto found = mChunks.find(key);
            --count;
            vertices -= found->second.mergedVertices;
            detach(found->second.nodes);
            mChunks.erase(found);
        }
    }

    void ObjectPaging::show(Chunk& chunk)
    {
        mChildrenDirty = mChildrenDirty || !chunk.shown;
        chunk.shown = true;
    }

    void ObjectPaging::hide(Chunk& chunk)
    {
        mChildrenDirty = mChildrenDirty || chunk.shown;
        chunk.shown = false;
    }

    // Frees the merged arrays once they are on the GPU, which can be tens of megabytes. Only data that has been copied:
    // vsg::TransferTask doesn't check the pointer while a buffer is still in its queue.
    void ObjectPaging::releaseMergedData()
    {
        const vsg::Device* device = mContext.compileContext ? mContext.compileContext->device : nullptr;
        if (!device)
            return;
        const uint32_t deviceID = device->deviceID;
        for (auto& [key, chunk] : mChunks)
        {
            const bool transferred = std::none_of(chunk.mergedData.begin(), chunk.mergedData.end(), [&](const auto& info) {
                return info && (info->requiresAllocation(deviceID) || info->requiresCopy(deviceID));
            });
            if (!transferred)
                continue;
            for (auto& info : chunk.mergedData)
                if (info)
                    info->data = nullptr;
            chunk.mergedData.clear();
        }
    }

    bool ObjectPaging::waitsForStale(const Key& key) const
    {
        for (const auto& [other, chunk] : mChunks)
            if (chunk.shown && !chunk.wanted && other.overlaps(key))
                return true;
        return false;
    }

    void ObjectPaging::showReplacements(const Key& key)
    {
        for (auto& [other, chunk] : mChunks)
            if (chunk.wanted && chunk.built && !chunk.nodes.empty() && other.overlaps(key) && !waitsForStale(other))
                show(chunk);
    }

    void ObjectPaging::preload(const vsg::dvec3& eye, float viewDistance)
    {
        // The grid moves when the player is half a cell and [Cells] cell loading threshold away from the middle of the
        // centre cell, see MWWorld::Scene::playerMoved
        const int cx = floorDiv(mGrid[0] + mGrid[2] - 1, 2);
        const int cy = floorDiv(mGrid[1] + mGrid[3] - 1, 2);
        const double dx = eye.x / sCell - (cx + 0.5), dy = eye.y / sCell - (cy + 0.5);
        const int sx = dx > sPreloadOffset ? 1 : dx < -sPreloadOffset ? -1 : 0;
        const int sy = dy > sPreloadOffset ? 1 : dy < -sPreloadOffset ? -1 : 0;
        std::vector<std::pair<int, int>> shifts;
        if (sx)
            shifts.emplace_back(sx, 0);
        if (sy)
            shifts.emplace_back(0, sy);
        if (sx && sy)
            shifts.emplace_back(sx, sy);
        if (shifts == mPreloadShifts && !mPreloadDirty)
            return;
        mPreloadShifts = shifts;
        mPreloadDirty = false;

        std::set<Key> keys;
        for (const auto& [shiftX, shiftY] : shifts)
        {
            const int grid[4] = { mGrid[0] + shiftX, mGrid[1] + shiftY, mGrid[2] + shiftX, mGrid[3] + shiftY };
            const std::vector<Key> list = collect(eye, viewDistance, grid);
            keys.insert(list.begin(), list.end());
        }
        for (const Key& key : keys)
            mChunks[key].usedFrame = mFrame;
        {
            std::lock_guard lock(mWorker->mutex);
            mWorker->preload = keys;
        }
        request(std::vector<Key>(keys.begin(), keys.end()), eye);
    }
}
