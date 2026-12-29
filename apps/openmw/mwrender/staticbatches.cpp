#include "staticbatches.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <thread>
#include <tuple>
#include <typeinfo>
#include <vector>

#ifdef __SSE2__
#include <emmintrin.h>
#endif

#include <vsg/app/Camera.h>
#include <vsg/app/RecordTraversal.h>
#include <vsg/app/RenderGraph.h>
#include <vsg/app/View.h>
#include <vsg/app/ViewMatrix.h>
#include <vsg/maths/box.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/VertexIndexDraw.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorSet.h>
#include <vsg/state/ViewportState.h>
#include <vsg/vk/CommandBuffer.h>
#include <vsg/vk/RenderPass.h>
#include <vsg/vk/State.h>

#include <components/animation/controller.hpp>
#include <components/animation/transform.hpp>
#include <components/misc/debugswitch.hpp>
#include <components/misc/threadname.hpp>
#include <components/mwanimation/rootbound.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/sets.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/nightdayswitch.hpp>
#include <components/vsgutil/transparentrecording.hpp>

namespace MWRender::StaticBatches
{
    namespace
    {
        const bool sOff = Misc::isSwitchedOff("staticbatches");

        // A smaller chunk has better bounds, a larger one saves more state changes
        constexpr size_t sMaxChunkObjects = 192;
        // Fewer new objects than this are recorded as usual until there are more
        constexpr size_t sMinChunkObjects = 16;
        // Per cell and frame, building one takes about 0.1 ms
        constexpr int sMaxNewChunks = 2;

        constexpr uint32_t sNone = std::numeric_limits<uint32_t>::max();

        // VSG waits for the frame before the last two, so a fourth set of command buffers is never in use
        constexpr uint32_t sFrameSlots = 4;

        // The matrix of some meshes in world space
        struct Part
        {
            double translation[3];
            float axes[9]; // rotation and scale
        };

        // A bounding sphere, and the meshes in it if there are any. The nodes of an object are stored depth first.
        struct CullEntry
        {
            vsg::dsphere sphere; // a negative radius is always visible
            uint32_t skip = 0; // the next entry that isn't below this one
            uint32_t leaf = sNone;
        };

        struct Leaf
        {
            uint32_t part = 0;
            uint8_t modes = 0; // one bit for each mode of NightDaySwitch
        };

        struct ObjectEntry
        {
            vsg::dsphere sphere;
            vsg::Mask mask = vsg::MASK_OFF; // off if the object is gone
            uint32_t firstEntry = 0;
            uint32_t endEntry = 0;
        };

        struct Draw
        {
            VkDescriptorSet material = VK_NULL_HANDLE; // set 2
            VkBuffer indexBuffer = VK_NULL_HANDLE;
            uint32_t pipeline = 0;
            uint32_t firstArray = 0; // also identifies the geometry
            uint16_t arrayCount = 0;
            uint16_t firstBinding = 0;
            VkIndexType indexType = VK_INDEX_TYPE_UINT16;
            uint32_t indexCount = 0;
            uint32_t firstIndex = 0;
            int32_t vertexOffset = 0;
        };

        // What is needed when the object moves or changes
        struct ObjectSource
        {
            vsg::ref_ptr<const vsg::Node> root;
            vsg::Group::Children children;
            std::vector<const vsg::Node*> rest; // the children that are recorded as usual
            vsg::vec3 translation;
            vsg::mat3 rotation;
            vsg::vec3 scale;
            uint32_t firstPart = 0;
            uint32_t endPart = 0;
            uint64_t stamp = 0;
        };

        struct Chunk
        {
            vsg::dbox bounds;
            std::vector<ObjectEntry> objects;
            std::vector<CullEntry> entries;
            std::vector<Leaf> leaves;
            std::vector<Part> parts;
            // The leaves are kept apart, because most of the draws are skipped
            std::vector<uint32_t> drawLeaf;
            std::vector<Draw> draws;
            std::vector<VkBuffer> arrayBuffers;
            std::vector<VkDeviceSize> arrayOffsets;
            std::vector<const vsg::GraphicsPipeline*> pipelines;
            const vsg::PipelineLayout* layout = nullptr;

            std::vector<ObjectSource> sources;
            // Relative to the root of the object
            std::vector<vsg::dmat4> localMatrices;
            std::vector<vsg::dsphere> localSpheres;
            std::vector<uint32_t> entryPart;
            size_t alive = 0;
        };

        // VSG has no public access to these handles
        struct BindDescriptorSetAccess : vsg::BindDescriptorSet
        {
            static VkDescriptorSet handle(const vsg::BindDescriptorSet& bind, uint32_t deviceID)
            {
                return (bind.*(&BindDescriptorSetAccess::_vulkanData))[deviceID]._vkDescriptorSet;
            }
        };
        struct BindDescriptorSetsAccess : vsg::BindDescriptorSets
        {
            static VkDescriptorSet first(const vsg::BindDescriptorSets& bind, uint32_t deviceID)
            {
                const auto& sets = (bind.*(&BindDescriptorSetsAccess::_vulkanData))[deviceID]._vkDescriptorSets;
                return sets.empty() ? VK_NULL_HANDLE : sets.front();
            }
        };
        struct VertexIndexDrawAccess : vsg::VertexIndexDraw
        {
            static const vsg::VulkanArrayData& arrays(const vsg::VertexIndexDraw& draw, uint32_t deviceID)
            {
                return (draw.*(&VertexIndexDrawAccess::_vulkanData))[deviceID];
            }
            static VkIndexType indexTypeOf(const vsg::VertexIndexDraw& draw)
            {
                return draw.*(&VertexIndexDrawAccess::indexType);
            }
        };

        // The descriptor set that is bound by this command, if it binds nothing else
        VkDescriptorSet descriptorSet(const vsg::StateCommand* command, uint32_t set, uint32_t deviceID)
        {
            if (!command)
                return VK_NULL_HANDLE;
            if (typeid(*command) == typeid(vsg::BindDescriptorSet))
            {
                const auto& bind = static_cast<const vsg::BindDescriptorSet&>(*command);
                if (bind.firstSet == set && bind.dynamicOffsets.empty()
                    && bind.pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS)
                    return BindDescriptorSetAccess::handle(bind, deviceID);
            }
            else if (typeid(*command) == typeid(vsg::BindDescriptorSets))
            {
                const auto& bind = static_cast<const vsg::BindDescriptorSets&>(*command);
                if (bind.firstSet == set && bind.dynamicOffsets.empty() && bind.descriptorSets.size() == 1
                    && bind.pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS)
                    return BindDescriptorSetsAccess::first(bind, deviceID);
            }
            return VK_NULL_HANDLE;
        }

        bool isControlled(const vsg::Object& object)
        {
            return object.getAuxiliary() && object.getObject(Anim::Controller::sAttachKey);
        }

        double maxScale(const vsg::dmat4& m)
        {
            double scale2 = 0.0;
            for (int i = 0; i < 3; ++i)
                scale2 = std::max(scale2, m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2]);
            return std::sqrt(scale2);
        }

        void expand(vsg::dsphere& sphere, const vsg::dsphere& other)
        {
            if (!sphere.valid())
            {
                sphere = other;
                return;
            }
            const double distance = vsg::length(other.center - sphere.center);
            if (distance + other.radius <= sphere.radius)
                return;
            if (distance + sphere.radius <= other.radius)
            {
                sphere = other;
                return;
            }
            const double radius = (distance + sphere.radius + other.radius) * 0.5;
            sphere.center += (other.center - sphere.center) * ((radius - sphere.radius) / distance);
            sphere.radius = radius;
        }

        // Adds the meshes of an object to a chunk
        class Flatten
        {
        public:
            Flatten(Chunk& chunk, uint32_t deviceID)
                : mChunk(chunk)
                , mDeviceID(deviceID)
            {
            }

            // Returns false if this node can't be drawn from the lists. Nothing is added in that case.
            bool addChild(const vsg::Node& node)
            {
                const size_t entries = mChunk.entries.size();
                const size_t leaves = mChunk.leaves.size();
                const size_t parts = mChunk.parts.size();
                const size_t draws = mChunk.draws.size();
                const size_t arrays = mChunk.arrayBuffers.size();
                const uint32_t part = mPart;
                mBounded = false;
                if (add(node, vsg::dmat4(), true, 0xff))
                    return true;
                mPart = part;
                mChunk.entries.resize(entries);
                mChunk.entryPart.resize(entries);
                mChunk.localSpheres.resize(entries);
                mChunk.leaves.resize(leaves);
                mChunk.parts.resize(parts);
                mChunk.localMatrices.resize(parts);
                mChunk.draws.resize(draws);
                mChunk.drawLeaf.resize(draws);
                mChunk.arrayBuffers.resize(arrays);
                mChunk.arrayOffsets.resize(arrays);
                return false;
            }

        private:
            Chunk& mChunk;
            const uint32_t mDeviceID;
            uint32_t mPart = sNone; // of the current matrix, created when something needs it
            bool mBounded = false; // inside of a cull node

            uint32_t part(const vsg::dmat4& matrix)
            {
                if (mPart == sNone)
                {
                    mPart = static_cast<uint32_t>(mChunk.parts.size());
                    mChunk.parts.emplace_back();
                    mChunk.localMatrices.push_back(matrix);
                }
                return mPart;
            }

            uint32_t addEntry(const vsg::dmat4& matrix, const vsg::dsphere& sphere)
            {
                const uint32_t index = static_cast<uint32_t>(mChunk.entries.size());
                mChunk.entries.emplace_back();
                mChunk.localSpheres.push_back(sphere);
                mChunk.entryPart.push_back(part(matrix));
                return index;
            }

            void endEntry(uint32_t index) { mChunk.entries[index].skip = static_cast<uint32_t>(mChunk.entries.size()); }

            template <class Children>
            bool addChildren(const Children& children, const vsg::dmat4& matrix, bool identity, uint8_t modes)
            {
                for (const auto& child : children)
                    if (!child || !add(*child, matrix, identity, modes))
                        return false;
                return true;
            }

            bool add(const vsg::Node& node, const vsg::dmat4& matrix, bool identity, uint8_t modes)
            {
                if (isControlled(node))
                    return false;
                const std::type_info& type = typeid(node);
                if (type == typeid(vsg::StateGroup))
                    return addState(static_cast<const vsg::StateGroup&>(node), matrix, modes, sNone);
                if (type == typeid(vsgUtil::ScopedCullNode))
                {
                    const auto& cull = static_cast<const vsg::CullNode&>(node);
                    if (!cull.child || !cull.bound.valid())
                        return false;
                    const bool outer = mBounded;
                    mBounded = true;
                    const uint32_t entry = addEntry(matrix, cull.bound);
                    if (typeid(*cull.child) == typeid(vsg::StateGroup))
                    {
                        if (!addState(static_cast<const vsg::StateGroup&>(*cull.child), matrix, modes, entry))
                            return false;
                    }
                    else if (!add(*cull.child, matrix, identity, modes))
                        return false;
                    endEntry(entry);
                    mBounded = outer;
                    return true;
                }
                if (type == typeid(vsgUtil::ScopedCullGroup))
                {
                    const auto& cull = static_cast<const vsg::CullGroup&>(node);
                    if (!cull.bound.valid())
                        return false;
                    const bool outer = mBounded;
                    mBounded = true;
                    const uint32_t entry = addEntry(matrix, cull.bound);
                    if (!addChildren(cull.children, matrix, identity, modes))
                        return false;
                    endEntry(entry);
                    mBounded = outer;
                    return true;
                }
                if (type == typeid(vsgUtil::NightDaySwitch))
                {
                    const auto& children = static_cast<const vsg::Switch&>(node).children;
                    for (size_t i = 0; i < children.size(); ++i)
                    {
                        // The same as NightDaySwitch::activeChild()
                        uint8_t shown = 0;
                        for (size_t mode = 0; mode < 8; ++mode)
                            if ((mode < children.size() ? mode : 0) == i)
                                shown |= static_cast<uint8_t>(1u << mode);
                        if (children[i].node && !add(*children[i].node, matrix, identity, modes & shown))
                            return false;
                    }
                    return true;
                }
                if (type == typeid(Anim::Transform))
                {
                    const auto& transform = static_cast<const Anim::Transform&>(node);
                    if (transform.mayMove)
                        return false;
                    const uint32_t outer = mPart;
                    mPart = sNone;
                    const vsg::dmat4 local = transform.t_matrix<double>();
                    const bool added = addChildren(transform.children, identity ? local : matrix * local, false, modes);
                    mPart = outer;
                    return added;
                }
                if (type == typeid(vsg::Group))
                    return addChildren(static_cast<const vsg::Group&>(node).children, matrix, identity, modes);
                return type == typeid(vsg::Node); // empty
            }

            // Only opaque meshes, everything else has to stay in order
            static bool canReorder(const Pipeline::Options& options)
            {
                return !options.blend && options.depthTest && options.depthWrite && options.colorWrite;
            }

            bool addState(const vsg::StateGroup& group, const vsg::dmat4& matrix, uint8_t modes, uint32_t entry)
            {
                if (!mBounded || isControlled(group) || group.stateCommands.size() != 2)
                    return false;
                const vsg::GraphicsPipeline* pipeline = nullptr;
                VkDescriptorSet material = VK_NULL_HANDLE;
                for (const auto& command : group.stateCommands)
                {
                    if (!command || isControlled(*command))
                        return false;
                    if (typeid(*command) == typeid(Pipeline::BindGraphicsPipeline))
                    {
                        const auto& bind = static_cast<const Pipeline::BindGraphicsPipeline&>(*command);
                        if (!canReorder(bind.options))
                            return false;
                        pipeline = bind.pipeline;
                    }
                    else
                        material = descriptorSet(command.get(), Pipeline::TEXTURE_SET, mDeviceID);
                }
                if (!pipeline || !pipeline->layout || material == VK_NULL_HANDLE)
                    return false;
                if (!mChunk.layout)
                    mChunk.layout = pipeline->layout;
                else if (mChunk.layout != pipeline->layout.get())
                    return false;

                if (entry == sNone)
                {
                    entry = addEntry(matrix, vsg::dsphere(0.0, 0.0, 0.0, -1.0));
                    endEntry(entry);
                }
                const uint32_t leaf = static_cast<uint32_t>(mChunk.leaves.size());
                mChunk.leaves.push_back({ part(matrix), modes });
                mChunk.entries[entry].leaf = leaf;

                const auto known = std::find(mChunk.pipelines.begin(), mChunk.pipelines.end(), pipeline);
                const uint32_t pipelineIndex = static_cast<uint32_t>(known - mChunk.pipelines.begin());
                if (known == mChunk.pipelines.end())
                    mChunk.pipelines.push_back(pipeline);

                for (const auto& child : group.children)
                {
                    if (!child || typeid(*child) != typeid(vsg::VertexIndexDraw) || isControlled(*child))
                        return false;
                    if (!addDraw(static_cast<const vsg::VertexIndexDraw&>(*child), pipelineIndex, material, leaf))
                        return false;
                }
                return true;
            }

            bool addDraw(const vsg::VertexIndexDraw& source, uint32_t pipeline, VkDescriptorSet material, uint32_t leaf)
            {
                if (source.instanceCount != 1 || source.firstInstance != 0 || !source.indices || !source.indices->buffer)
                    return false;
                const auto& arrays = VertexIndexDrawAccess::arrays(source, mDeviceID);
                if (arrays.vkBuffers.empty() || arrays.vkBuffers.size() != arrays.offsets.size())
                    return false;
                Draw draw;
                draw.material = material;
                draw.pipeline = pipeline;
                draw.indexBuffer = source.indices->buffer->vk(mDeviceID);
                draw.indexType = VertexIndexDrawAccess::indexTypeOf(source);
                draw.indexCount = source.indexCount;
                draw.vertexOffset = static_cast<int32_t>(source.vertexOffset);
                // Many meshes share a buffer. With the offset in the first index, it only has to be bound once.
                const VkDeviceSize indexSize = draw.indexType == VK_INDEX_TYPE_UINT32 ? 4 : 2;
                if (draw.indexBuffer == VK_NULL_HANDLE || source.indices->offset % indexSize != 0
                    || (draw.indexType != VK_INDEX_TYPE_UINT32 && draw.indexType != VK_INDEX_TYPE_UINT16))
                    return false;
                draw.firstIndex = source.firstIndex + static_cast<uint32_t>(source.indices->offset / indexSize);
                draw.firstBinding = static_cast<uint16_t>(source.firstBinding);
                draw.arrayCount = static_cast<uint16_t>(arrays.vkBuffers.size());
                draw.firstArray = static_cast<uint32_t>(mChunk.arrayBuffers.size());
                for (VkBuffer buffer : arrays.vkBuffers)
                    if (buffer == VK_NULL_HANDLE)
                        return false;
                mChunk.arrayBuffers.insert(mChunk.arrayBuffers.end(), arrays.vkBuffers.begin(), arrays.vkBuffers.end());
                mChunk.arrayOffsets.insert(mChunk.arrayOffsets.end(), arrays.offsets.begin(), arrays.offsets.end());
                mChunk.draws.push_back(draw);
                mChunk.drawLeaf.push_back(leaf);
                return true;
            }
        };

        // Calculates everything that depends on the position of the object
        void place(Chunk& chunk, size_t index)
        {
            ObjectSource& source = chunk.sources[index];
            ObjectEntry& object = chunk.objects[index];
            const auto& root = static_cast<const Anim::Transform&>(*source.root);
            source.translation = root.translation;
            source.rotation = root.rotation;
            source.scale = root.scale;
            const vsg::dmat4 rootMatrix = root.t_matrix<double>();
            for (uint32_t p = source.firstPart; p < source.endPart; ++p)
            {
                const vsg::dmat4 matrix = rootMatrix * chunk.localMatrices[p];
                Part& part = chunk.parts[p];
                for (int r = 0; r < 3; ++r)
                    part.translation[r] = matrix[3][r];
                for (int c = 0; c < 3; ++c)
                    for (int r = 0; r < 3; ++r)
                        part.axes[c * 3 + r] = static_cast<float>(matrix[c][r]);
            }
            vsg::dsphere bounds;
            for (uint32_t e = object.firstEntry; e < object.endEntry; ++e)
            {
                const vsg::dsphere& local = chunk.localSpheres[e];
                CullEntry& entry = chunk.entries[e];
                if (local.radius < 0.0)
                    continue;
                const vsg::dmat4 matrix = rootMatrix * chunk.localMatrices[chunk.entryPart[e]];
                entry.sphere = vsg::dsphere(matrix * local.center, local.radius * maxScale(matrix));
                expand(bounds, entry.sphere);
            }
            object.sphere = bounds;
            // The sphere of the object is tested first, so there is no need to test the same one again
            if (object.endEntry - object.firstEntry == 1)
                chunk.entries[object.firstEntry].sphere.radius = -1.0;
            if (bounds.valid())
            {
                const vsg::dvec3 r(bounds.radius, bounds.radius, bounds.radius);
                chunk.bounds.add(bounds.center - r);
                chunk.bounds.add(bounds.center + r);
            }
        }

        bool hasMoved(const ObjectSource& source)
        {
            const auto& root = static_cast<const Anim::Transform&>(*source.root);
            return std::memcmp(&source.translation, &root.translation, sizeof(root.translation)) != 0
                || std::memcmp(&source.rotation, &root.rotation, sizeof(root.rotation)) != 0
                || std::memcmp(&source.scale, &root.scale, sizeof(root.scale)) != 0;
        }

        // Returns false if the object has nothing for the lists
        bool addObject(Chunk& chunk, const vsg::Node& root, vsg::Mask mask, uint32_t deviceID)
        {
            const auto& transform = static_cast<const Anim::Transform&>(root);
            if (isControlled(root))
                return false;
            ObjectEntry object;
            object.mask = mask;
            object.firstEntry = static_cast<uint32_t>(chunk.entries.size());
            ObjectSource source;
            source.firstPart = static_cast<uint32_t>(chunk.parts.size());
            Flatten flatten(chunk, deviceID);
            const size_t draws = chunk.draws.size();
            for (const auto& child : transform.children)
                if (child && !flatten.addChild(*child))
                    source.rest.push_back(child.get());
            if (chunk.draws.size() == draws)
            {
                // Entries without meshes are useless
                chunk.entries.resize(object.firstEntry);
                chunk.entryPart.resize(object.firstEntry);
                chunk.localSpheres.resize(object.firstEntry);
                chunk.parts.resize(source.firstPart);
                chunk.localMatrices.resize(source.firstPart);
                return false;
            }
            object.endEntry = static_cast<uint32_t>(chunk.entries.size());
            source.endPart = static_cast<uint32_t>(chunk.parts.size());
            source.root = &root;
            source.children = transform.children;
            chunk.objects.push_back(object);
            chunk.sources.push_back(std::move(source));
            place(chunk, chunk.objects.size() - 1);
            ++chunk.alive;
            return true;
        }

        void sortDraws(Chunk& chunk)
        {
            // Give all draws of the same geometry the same arrays
            std::vector<uint32_t> order(chunk.draws.size());
            std::iota(order.begin(), order.end(), 0);
            auto geometry = [&](const Draw& draw) {
                return std::tie(chunk.arrayBuffers[draw.firstArray], chunk.arrayOffsets[draw.firstArray]);
            };
            std::sort(order.begin(), order.end(), [&](uint32_t l, uint32_t r) {
                const Draw& a = chunk.draws[l];
                const Draw& b = chunk.draws[r];
                if (a.pipeline != b.pipeline)
                    return a.pipeline < b.pipeline;
                if (a.material != b.material)
                    return a.material < b.material;
                if (geometry(a) != geometry(b))
                    return geometry(a) < geometry(b);
                return l < r;
            });
            auto sameGeometry = [&](const Draw& a, const Draw& b) {
                return a.arrayCount == b.arrayCount && a.firstBinding == b.firstBinding
                    && std::equal(chunk.arrayBuffers.begin() + a.firstArray,
                        chunk.arrayBuffers.begin() + a.firstArray + a.arrayCount, chunk.arrayBuffers.begin() + b.firstArray)
                    && std::equal(chunk.arrayOffsets.begin() + a.firstArray,
                        chunk.arrayOffsets.begin() + a.firstArray + a.arrayCount, chunk.arrayOffsets.begin() + b.firstArray);
            };
            std::vector<Draw> draws;
            std::vector<uint32_t> leaves;
            draws.reserve(order.size());
            leaves.reserve(order.size());
            for (uint32_t i : order)
            {
                Draw draw = chunk.draws[i];
                if (!draws.empty() && sameGeometry(draws.back(), draw))
                    draw.firstArray = draws.back().firstArray;
                draws.push_back(draw);
                leaves.push_back(chunk.drawLeaf[i]);
            }
            chunk.draws = std::move(draws);
            chunk.drawLeaf = std::move(leaves);
        }

        // Everything a view needs to draw the chunks
        struct ViewData
        {
            vsg::dmat4 projection;
            vsg::dmat4 view;
            vsg::Frustum frustum; // in world space
            vsgUtil::CullRules rules;
            std::array<vsg::dvec4, vsgUtil::CullRules::maxPlanes> planes; // of the rules, in world space
            vsg::Mask mask = vsg::MASK_OFF;
            bool everything = false; // the override mask lets all objects pass
            uint8_t mode = 0;
            uint32_t viewID = 0;
            uint32_t deviceID = 0;
            VkDescriptorSet sets[2] = {}; // view and object
        };

        uint8_t nightDayBit()
        {
            const uint32_t mode = vsgUtil::NightDaySwitch::sMode.load(std::memory_order_relaxed);
            return static_cast<uint8_t>(1u << (mode < 8 ? mode : 0));
        }

        bool culled(const ViewData& view, const vsg::dsphere& sphere)
        {
            return vsgUtil::isCulled(view.rules, view.frustum, view.view, sphere);
        }

        bool behind(const vsg::dvec4& plane, const vsg::dbox& box)
        {
            const double x = plane.x > 0.0 ? box.max.x : box.min.x;
            const double y = plane.y > 0.0 ? box.max.y : box.min.y;
            const double z = plane.z > 0.0 ? box.max.z : box.min.z;
            return plane.x * x + plane.y * y + plane.z * z + plane.w < 0.0;
        }

        bool culled(const ViewData& view, const vsg::dbox& box)
        {
            for (const auto& face : view.frustum.face)
                if (behind(vsg::dvec4(face[0], face[1], face[2], face[3]), box))
                    return true;
            for (size_t i = 0; i < view.rules.planeCount; ++i)
                if (behind(view.planes[i], box))
                    return true;
            return false;
        }

        void setRules(ViewData& view, const vsgUtil::CullRules& rules)
        {
            view.rules = rules;
            for (size_t i = 0; i < rules.planeCount; ++i)
                view.planes[i] = rules.planes[i] * view.view;
        }

        // What is visible in a chunk
        struct Visible
        {
            bool any = false;
            std::vector<uint8_t> leaves;
            std::vector<uint8_t> partReady;
            std::vector<vsg::mat4> modelviews; // for each part
        };

        // The same as multiplying the matrices of all nodes
        vsg::mat4 modelview(const vsg::dmat4& view, const Part& part)
        {
            vsg::mat4 result;
            for (int c = 0; c < 3; ++c)
            {
                const float* axis = part.axes + c * 3;
                for (int r = 0; r < 3; ++r)
                    result[c][r] = static_cast<float>(view[0][r] * axis[0] + view[1][r] * axis[1] + view[2][r] * axis[2]);
                result[c][3] = 0.f;
            }
            const double* t = part.translation;
            for (int r = 0; r < 3; ++r)
                result[3][r] = static_cast<float>(view[0][r] * t[0] + view[1][r] * t[1] + view[2][r] * t[2] + view[3][r]);
            result[3][3] = 1.f;
            return result;
        }

        void cull(const Chunk& chunk, const ViewData& view, Visible& visible)
        {
            visible.any = false;
            visible.leaves.assign(chunk.leaves.size(), 0);
            visible.partReady.assign(chunk.parts.size(), 0);
            visible.modelviews.resize(chunk.parts.size());
            for (const ObjectEntry& object : chunk.objects)
            {
                if ((view.mask & object.mask) == 0 && (!view.everything || object.mask == 0))
                    continue;
                if (culled(view, object.sphere))
                    continue;
                for (uint32_t e = object.firstEntry; e < object.endEntry;)
                {
                    const CullEntry& entry = chunk.entries[e];
                    if (entry.sphere.radius >= 0.0 && culled(view, entry.sphere))
                    {
                        e = entry.skip;
                        continue;
                    }
                    ++e;
                    if (entry.leaf == sNone)
                        continue;
                    const Leaf& leaf = chunk.leaves[entry.leaf];
                    if ((leaf.modes & view.mode) == 0)
                        continue;
                    visible.leaves[entry.leaf] = 1;
                    visible.any = true;
                    if (!visible.partReady[leaf.part])
                    {
                        visible.partReady[leaf.part] = 1;
                        visible.modelviews[leaf.part] = modelview(view.view, chunk.parts[leaf.part]);
                    }
                }
            }
        }

        // Remembers what is bound in a command buffer
        struct Bound
        {
            VkPipelineLayout layout = VK_NULL_HANDLE;
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkDescriptorSet material = VK_NULL_HANDLE;
            VkBuffer indexBuffer = VK_NULL_HANDLE;
            VkIndexType indexType = VK_INDEX_TYPE_UINT16;
        };

        void draw(VkCommandBuffer commands, const Chunk& chunk, const ViewData& view, const Visible& visible, Bound& bound)
        {
            const VkPipelineLayout layout = chunk.layout->vk(view.deviceID);
            if (bound.layout != layout)
            {
                bound.layout = layout;
                bound.material = VK_NULL_HANDLE;
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, view.sets, 0, nullptr);
                const vsg::mat4 projection(view.projection);
                vkCmdPushConstants(
                    commands, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(projection), projection.data());
            }
            uint32_t pipeline = sNone;
            uint32_t part = sNone;
            uint32_t arrays = sNone;
            bool usable = false;
            const size_t count = chunk.draws.size();
            for (size_t i = 0; i < count; ++i)
            {
                const uint32_t leaf = chunk.drawLeaf[i];
                if (!visible.leaves[leaf])
                    continue;
                const Draw& item = chunk.draws[i];
                if (item.pipeline != pipeline)
                {
                    pipeline = item.pipeline;
                    const VkPipeline handle = chunk.pipelines[pipeline]->validated_vk(view.viewID);
                    usable = handle != VK_NULL_HANDLE;
                    if (usable && handle != bound.pipeline)
                        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, handle);
                    if (usable)
                        bound.pipeline = handle;
                }
                if (!usable)
                    continue;
                if (item.material != bound.material)
                {
                    bound.material = item.material;
                    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, Pipeline::TEXTURE_SET, 1,
                        &item.material, 0, nullptr);
                }
                if (chunk.leaves[leaf].part != part)
                {
                    part = chunk.leaves[leaf].part;
                    vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_VERTEX_BIT, sizeof(vsg::mat4), sizeof(vsg::mat4),
                        visible.modelviews[part].data());
                }
                if (item.firstArray != arrays)
                {
                    arrays = item.firstArray;
                    vkCmdBindVertexBuffers(commands, item.firstBinding, item.arrayCount,
                        chunk.arrayBuffers.data() + arrays, chunk.arrayOffsets.data() + arrays);
                }
                if (item.indexBuffer != bound.indexBuffer || item.indexType != bound.indexType)
                {
                    bound.indexBuffer = item.indexBuffer;
                    bound.indexType = item.indexType;
                    vkCmdBindIndexBuffer(commands, item.indexBuffer, 0, item.indexType);
                }
                vkCmdDrawIndexed(commands, item.indexCount, 1, item.firstIndex, item.vertexOffset, 0);
            }
        }

        // VSG doesn't know about our commands, so it has to bind everything again
        void invalidateState(vsg::State& state)
        {
            state.dirtyStateStacks();
            state.projectionMatrixStack.dirty = true;
            state.modelviewMatrixStack.dirty = true;
        }

        const vsg::StateCommand* topCommand(const vsg::State& state, uint32_t set)
        {
            const uint32_t slot = 1 + set;
            if (slot >= state.stateStacks.size() || state.stateStacks[slot].empty())
                return nullptr;
            return state.stateStacks[slot].top();
        }

        // Returns false if the lists can't be used for this traversal
        bool viewData(vsg::RecordTraversal& visitor, ViewData& view)
        {
            const vsg::State& state = *visitor.getState();
            // The lists are in world space
            if (state.modelviewMatrixStack.matrixStack.size() != 1 || state._frustumStack.empty())
                return false;
            const vsg::CommandBuffer& commands = *state._commandBuffer;
            view.deviceID = commands.deviceID;
            view.viewID = commands.viewID;
            view.sets[0] = descriptorSet(topCommand(state, Pipeline::VIEW_SET), Pipeline::VIEW_SET, view.deviceID);
            view.sets[1] = descriptorSet(topCommand(state, Pipeline::OBJECT_SET), Pipeline::OBJECT_SET, view.deviceID);
            if (view.sets[0] == VK_NULL_HANDLE || view.sets[1] == VK_NULL_HANDLE)
                return false;
            view.projection = state.projectionMatrixStack.top();
            view.view = state.modelviewMatrixStack.top();
            view.frustum = state.currentFrustum();
            setRules(view, vsgUtil::activeCullRules());
            view.mask = visitor.traversalMask;
            view.everything = (visitor.traversalMask & visitor.overrideMask) != vsg::MASK_OFF;
            view.mode = nightDayBit();
            return true;
        }

        struct CommandSlot
        {
            VkCommandPool pool = VK_NULL_HANDLE;
            std::vector<VkCommandBuffer> buffers;
            size_t used = 0;
            uint64_t frame = 0;
        };

        // What a thread needs to record chunks. The first one belongs to the thread that records the frame.
        struct Worker
        {
            std::array<CommandSlot, sFrameSlots> slots;
            Visible visible;
        };

        struct StartedChunk
        {
            const Chunk* chunk = nullptr;
            VkCommandBuffer commands = VK_NULL_HANDLE; // null if nothing is visible
            Visible visible; // only without nested command buffers
        };

        // The chunks of the main view in this frame
        struct Started
        {
            uint64_t frame = 0;
            uint32_t wake = 0; // the value of sWake
            uint32_t count = 0;
            bool active = false;
            ViewData view;
            VkRenderPass renderPass = VK_NULL_HANDLE;
            VkViewport viewport{};
            VkRect2D scissor{};
            std::vector<StartedChunk> chunks;
        };

        bool sNested = false;
        MainView sMainView;
        vsg::ref_ptr<vsg::Device> sDevice;
        Started sStarted;
        // The last frame of sStarted that was drawn. Its command buffers can only be used once, but not every frame has
        // a start(), and the next one may be recorded by another thread.
        std::atomic<uint64_t> sDrawnFrame{ 0 };
        std::vector<Worker> sWorkers;
        std::vector<std::thread> sThreads;
        std::atomic<bool> sQuit{ false };
        // The next chunk to take. The upper half is the number of the frame, so a thread that wakes up too late can't take
        // a chunk of the next one. The middle is the number of chunks.
        std::atomic<uint64_t> sNext{ 0 };
        std::atomic<uint32_t> sFinished{ 0 };
        // Goes up with each frame, the threads sleep on it
        std::atomic<uint32_t> sWake{ 0 };
        // The chunks of the main view are drawn already
        thread_local bool sChunksDrawn = false;

        constexpr uint64_t pack(uint32_t frame, uint32_t count) { return uint64_t(frame) << 32 | uint64_t(count) << 16; }

        VkCommandBuffer beginCommands(Worker& worker)
        {
            const VkDevice device = sDevice->vk();
            CommandSlot& slot = worker.slots[sStarted.frame % sFrameSlots];
            if (slot.frame != sStarted.frame)
            {
                slot.frame = sStarted.frame;
                slot.used = 0;
                if (slot.pool != VK_NULL_HANDLE)
                    vkResetCommandPool(device, slot.pool, 0);
            }
            if (slot.pool == VK_NULL_HANDLE)
            {
                VkCommandPoolCreateInfo info{};
                info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                info.queueFamilyIndex = static_cast<uint32_t>(sMainView.queueFamily);
                if (vkCreateCommandPool(device, &info, nullptr, &slot.pool) != VK_SUCCESS)
                    return VK_NULL_HANDLE;
            }
            if (slot.used == slot.buffers.size())
            {
                VkCommandBufferAllocateInfo info{};
                info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                info.commandPool = slot.pool;
                info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
                info.commandBufferCount = 1;
                VkCommandBuffer buffer = VK_NULL_HANDLE;
                if (vkAllocateCommandBuffers(device, &info, &buffer) != VK_SUCCESS)
                    return VK_NULL_HANDLE;
                slot.buffers.push_back(buffer);
            }
            const VkCommandBuffer commands = slot.buffers[slot.used++];
            VkCommandBufferInheritanceInfo inheritance{};
            inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
            inheritance.renderPass = sStarted.renderPass;
            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            begin.pInheritanceInfo = &inheritance;
            if (vkBeginCommandBuffer(commands, &begin) != VK_SUCCESS)
                return VK_NULL_HANDLE;
            // Secondary command buffers don't inherit the viewport
            vkCmdSetViewport(commands, 0, 1, &sStarted.viewport);
            vkCmdSetScissor(commands, 0, 1, &sStarted.scissor);
            return commands;
        }

        void recordChunk(StartedChunk& started, Worker& worker)
        {
            started.commands = VK_NULL_HANDLE;
            if (!sNested)
            {
                cull(*started.chunk, sStarted.view, started.visible);
                return;
            }
            cull(*started.chunk, sStarted.view, worker.visible);
            if (!worker.visible.any)
                return;
            const VkCommandBuffer commands = beginCommands(worker);
            if (commands == VK_NULL_HANDLE)
                return;
            Bound bound;
            draw(commands, *started.chunk, sStarted.view, worker.visible, bound);
            if (vkEndCommandBuffer(commands) == VK_SUCCESS)
                started.commands = commands;
        }

        // Records chunks of this frame until there are none left
        void work(uint32_t frame, Worker& worker)
        {
            uint64_t next = sNext.load(std::memory_order_acquire);
            while (static_cast<uint32_t>(next >> 32) == frame)
            {
                const uint32_t count = next >> 16 & 0xffff;
                const uint32_t index = next & 0xffff;
                if (index >= count)
                    return;
                if (!sNext.compare_exchange_weak(next, next + 1, std::memory_order_acq_rel, std::memory_order_acquire))
                    continue;
                recordChunk(sStarted.chunks[index], worker);
                sFinished.fetch_add(1, std::memory_order_acq_rel);
                sFinished.notify_all();
                next = sNext.load(std::memory_order_acquire);
            }
        }

        void waitFinished(uint32_t count)
        {
            // It's a matter of microseconds, so don't sleep right away
            for (int i = 0; i < 4000; ++i)
            {
                if (sFinished.load(std::memory_order_acquire) >= count)
                    return;
#ifdef __SSE2__
                _mm_pause();
#endif
            }
            for (uint32_t finished; (finished = sFinished.load(std::memory_order_acquire)) < count;)
                sFinished.wait(finished, std::memory_order_acquire);
        }

        // Nobody can take another chunk afterwards, and those that were taken are finished
        void stop()
        {
            const uint64_t next = sNext.exchange(0, std::memory_order_acq_rel);
            if (next != 0)
                waitFinished(next & 0xffff);
            sStarted.active = false;
        }

        void runThread(size_t index)
        {
            uint32_t seen = 0;
            while (true)
            {
                sWake.wait(seen, std::memory_order_acquire);
                if (sQuit.load(std::memory_order_acquire))
                    return;
                seen = sWake.load(std::memory_order_acquire);
                work(seen, sWorkers[index]);
            }
        }

        size_t threadCount()
        {
            const unsigned int cores = std::thread::hardware_concurrency();
            return cores >= 8 ? 2 : cores >= 4 ? 1 : 0;
        }
    }

    struct CellBatch
    {
        using Link = MWAnim::BatchLink;

        struct Rest
        {
            const vsg::Node* node = nullptr; // the published children keep it alive
            vsg::Mask mask = vsg::MASK_OFF;
            const ObjectSource* source = nullptr; // null if the whole object is recorded as usual
        };

        uint64_t version = 0;
        uint64_t stamp = 0;
        bool restDirty = false;
        std::vector<std::unique_ptr<Chunk>> chunks; // null if it was dissolved
        std::vector<std::pair<vsg::ref_ptr<const vsg::Node>, vsg::Mask>> waiting;
        std::vector<Rest> rest;

        CellBatch() = default;
        CellBatch(const CellBatch&) = delete;
        CellBatch& operator=(const CellBatch&) = delete;

        void remove(Chunk& chunk, size_t index, const Link& newLink)
        {
            ObjectSource& source = chunk.sources[index];
            if (!source.root)
                return;
            Link* link = MWAnim::rootBatchLink(*source.root);
            // It may belong to another cell already
            if (link->owner == this)
                *link = newLink;
            chunk.objects[index].mask = vsg::MASK_OFF;
            source.root = nullptr;
            source.children.clear();
            source.rest.clear();
            --chunk.alive;
            restDirty = true;
        }

        void synchronize(const vsg::Switch::Children& published)
        {
            ++stamp;
            waiting.clear();
            for (const auto& child : published)
            {
                Link* link = child.node ? MWAnim::rootBatchLink(*child.node) : nullptr;
                if (!link)
                    continue;
                if (link->owner != this)
                    *link = { this, 0, 0, Link::Waiting };
                if (link->state == Link::Listed)
                {
                    Chunk& chunk = *chunks[link->chunk];
                    chunk.sources[link->index].stamp = stamp;
                    chunk.objects[link->index].mask = child.mask;
                }
                else if (link->state == Link::Waiting)
                    waiting.emplace_back(child.node, child.mask);
            }
            for (auto& chunk : chunks)
            {
                if (!chunk)
                    continue;
                for (size_t i = 0; i < chunk->sources.size(); ++i)
                    if (chunk->sources[i].stamp != stamp)
                        remove(*chunk, i, {});
                // Half of it is gone, so distribute the others again
                if (chunk->alive * 2 < chunk->sources.size())
                {
                    for (size_t i = 0; i < chunk->sources.size(); ++i)
                    {
                        if (!chunk->sources[i].root)
                            continue;
                        waiting.emplace_back(chunk->sources[i].root, chunk->objects[i].mask);
                        remove(*chunk, i, { this, 0, 0, Link::Waiting });
                    }
                    chunk.reset();
                }
            }
            restDirty = true;
        }

        // Makes a chunk of neighbouring objects
        void buildChunk(uint32_t deviceID)
        {
            using Item = std::pair<vsg::ref_ptr<const vsg::Node>, vsg::Mask>;
            auto position = [](const Item& item) -> const vsg::vec3& {
                return static_cast<const Anim::Transform&>(*item.first).translation;
            };
            size_t begin = 0;
            while (waiting.size() - begin > sMaxChunkObjects)
            {
                vsg::vec3 low = position(waiting[begin]);
                vsg::vec3 high = low;
                for (size_t i = begin; i < waiting.size(); ++i)
                {
                    const vsg::vec3& p = position(waiting[i]);
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        low[axis] = std::min(low[axis], p[axis]);
                        high[axis] = std::max(high[axis], p[axis]);
                    }
                }
                int axis = 0;
                for (int i = 1; i < 3; ++i)
                    if (high[i] - low[i] > high[axis] - low[axis])
                        axis = i;
                const size_t middle = begin + (waiting.size() - begin) / 2;
                std::nth_element(waiting.begin() + begin, waiting.begin() + middle, waiting.end(),
                    [&](const Item& a, const Item& b) { return position(a)[axis] < position(b)[axis]; });
                begin = middle;
            }

            auto chunk = std::make_unique<Chunk>();
            auto hole = std::find(chunks.begin(), chunks.end(), nullptr);
            const uint32_t chunkIndex = static_cast<uint32_t>(hole - chunks.begin());
            for (size_t i = begin; i < waiting.size(); ++i)
            {
                const vsg::Node& root = *waiting[i].first;
                Link* link = MWAnim::rootBatchLink(root);
                const uint32_t index = static_cast<uint32_t>(chunk->objects.size());
                if (addObject(*chunk, root, waiting[i].second, deviceID))
                    *link = { this, chunkIndex, index, Link::Listed };
                else
                    link->state = Link::Unsuitable;
            }
            waiting.resize(begin);
            restDirty = true;
            if (chunk->alive == 0)
                return;
            sortDraws(*chunk);
            if (hole == chunks.end())
                chunks.push_back(std::move(chunk));
            else
                *hole = std::move(chunk);
        }

        void collectRest(const vsg::Switch::Children& published)
        {
            rest.clear();
            for (const auto& child : published)
            {
                if (!child.node)
                    continue;
                const Link* link = MWAnim::rootBatchLink(*child.node);
                const ObjectSource* source = nullptr;
                if (link && link->owner == this && link->state == Link::Listed)
                {
                    source = &chunks[link->chunk]->sources[link->index];
                    if (source->rest.empty())
                        continue;
                }
                rest.push_back({ child.node.get(), child.mask, source });
            }
            restDirty = false;
        }

        void clear()
        {
            for (auto& chunk : chunks)
                for (size_t i = 0; chunk && i < chunk->sources.size(); ++i)
                    if (chunk->sources[i].root)
                        if (Link* link = MWAnim::rootBatchLink(*chunk->sources[i].root); link->owner == this)
                            *link = {};
            for (auto& item : waiting)
                if (Link* link = MWAnim::rootBatchLink(*item.first); link->owner == this)
                    *link = {};
            chunks.clear();
            waiting.clear();
            rest.clear();
            version = 0;
        }
    };

    namespace
    {
        std::vector<std::shared_ptr<CellBatch>> sRetired;
    }

    void beginUpdate()
    {
        stop();
        for (auto& batch : sRetired)
            batch->clear();
        sRetired.clear();
    }

    void objectChanged(const vsg::Node& root)
    {
        MWAnim::BatchLink* link = MWAnim::rootBatchLink(root);
        if (!link || !link->owner || link->state != MWAnim::BatchLink::Listed)
            return;
        auto& batch = *static_cast<CellBatch*>(link->owner);
        Chunk& chunk = *batch.chunks[link->chunk];
        const ObjectSource& source = chunk.sources[link->index];
        if (source.children != static_cast<const vsg::Group&>(root).children)
            batch.remove(chunk, link->index, { &batch, 0, 0, MWAnim::BatchLink::Unsuitable });
        else if (hasMoved(source))
            place(chunk, link->index);
    }

    void update(Cell& cell, bool compiled)
    {
        if (sOff || !sDevice)
            return;
        if (!cell.batch)
            cell.batch = std::make_shared<CellBatch>();
        CellBatch& batch = *cell.batch;
        if (batch.version != cell.publishedVersion())
        {
            batch.version = cell.publishedVersion();
            batch.synchronize(cell.published());
        }
        for (int i = 0; compiled && i < sMaxNewChunks && batch.waiting.size() >= sMinChunkObjects; ++i)
            batch.buildChunk(sDevice->deviceID);
        if (batch.restDirty)
            batch.collectRest(cell.published());
    }

    void retire(const Cell& cell)
    {
        if (cell.batch)
            sRetired.push_back(cell.batch);
    }

    void setNestedSupported(bool supported)
    {
        sNested = supported;
    }

    void setMainView(const MainView& mainView)
    {
        sMainView = mainView;
        sDevice = mainView.device;
        sWorkers.resize(1 + (sOff ? 0 : threadCount()));
        if (sWorkers.size() > 1 && sNested)
            mainView.graph->contents = VK_SUBPASS_CONTENTS_INLINE_AND_SECONDARY_COMMAND_BUFFERS_EXT;
    }

    void start()
    {
        const MainView& main = sMainView;
        if (sWorkers.size() < 2 || !main.view || !main.view->camera || !main.view->camera->viewportState)
            return;
        stop();
        const vsg::Camera& camera = *main.view->camera;
        const auto& viewportState = *camera.viewportState;
        vsg::RenderPass* renderPass = main.graph->getRenderPass();
        if (viewportState.viewports.size() != 1 || viewportState.scissors.size() != 1 || !renderPass)
            return;
        ViewData& view = sStarted.view;
        view.mask = main.traversal->traversalMask & main.view->mask;
        view.everything = (view.mask & main.traversal->overrideMask) != vsg::MASK_OFF;
        if (view.mask == vsg::MASK_OFF)
            return;
        view.mode = nightDayBit();
        view.deviceID = sDevice->deviceID;
        view.viewID = main.view->viewID;
        view.projection = camera.projectionMatrix->transform();
        view.view = camera.viewMatrix->transform();
        vsg::Frustum projected;
        projected.set(vsg::Frustum(), view.projection);
        view.frustum.set(projected, view.view);
        view.frustum.computeLodScale(view.projection, view.view);
        setRules(view, main.culling->rules(view.projection));
        for (uint32_t set : { Pipeline::VIEW_SET, Pipeline::OBJECT_SET })
        {
            view.sets[set] = VK_NULL_HANDLE;
            for (const auto& command : main.state->stateCommands)
                if (VkDescriptorSet found = descriptorSet(command.get(), set, view.deviceID))
                    view.sets[set] = found;
            if (view.sets[set] == VK_NULL_HANDLE)
                return;
        }

        // Near chunks first, they hide a lot of the others
        const vsg::dmat4& v = view.view;
        vsg::dvec3 eye;
        for (int i = 0; i < 3; ++i)
            eye[i] = -(v[i][0] * v[3][0] + v[i][1] * v[3][1] + v[i][2] * v[3][2]);
        static std::vector<std::pair<double, const Chunk*>> order;
        order.clear();
        for (const auto& child : main.cells->published())
        {
            const Cell& cell = static_cast<const Cell&>(*child.node);
            if ((!view.everything && (view.mask & child.mask) == vsg::MASK_OFF) || !cell.batch
                || cell.batch->version != cell.publishedVersion())
                continue;
            for (const auto& chunk : cell.batch->chunks)
            {
                if (!chunk || chunk->alive == 0 || culled(view, chunk->bounds))
                    continue;
                const vsg::dbox& box = chunk->bounds;
                const vsg::dvec3 nearest(std::clamp(eye.x, box.min.x, box.max.x),
                    std::clamp(eye.y, box.min.y, box.max.y), std::clamp(eye.z, box.min.z, box.max.z));
                order.emplace_back(vsg::length2(nearest - eye), chunk.get());
            }
        }
        if (order.empty() || order.size() > 0xffff)
            return;
        std::sort(order.begin(), order.end());
        if (sStarted.chunks.size() < order.size())
            sStarted.chunks.resize(order.size());
        for (size_t i = 0; i < order.size(); ++i)
            sStarted.chunks[i].chunk = order[i].second;
        sStarted.count = static_cast<uint32_t>(order.size());
        sStarted.renderPass = renderPass->vk();
        sStarted.viewport = viewportState.viewports[0];
        sStarted.scissor = viewportState.scissors[0];
        ++sStarted.frame;
        sStarted.active = true;

        if (sThreads.empty())
        {
            sQuit = false;
            for (size_t i = 1; i < sWorkers.size(); ++i)
            {
                sThreads.emplace_back(runThread, i);
                Misc::setThreadName(sThreads.back(), "mt-objects-" + std::to_string(i));
            }
        }
        sFinished.store(0, std::memory_order_relaxed);
        const uint32_t frame = sWake.load(std::memory_order_relaxed) + 1;
        sStarted.wake = frame;
        sNext.store(pack(frame, sStarted.count), std::memory_order_release);
        sWake.store(frame, std::memory_order_release);
        sWake.notify_all();
    }

    void release()
    {
        stop();
        sQuit.store(true, std::memory_order_release);
        sWake.fetch_add(1, std::memory_order_release);
        sWake.notify_all();
        for (auto& thread : sThreads)
            thread.join();
        sThreads.clear();
        if (sDevice)
        {
            const VkDevice device = sDevice->vk();
            vkDeviceWaitIdle(device);
            for (Worker& worker : sWorkers)
                for (CommandSlot& slot : worker.slots)
                    if (slot.pool != VK_NULL_HANDLE)
                        vkDestroyCommandPool(device, slot.pool, nullptr);
        }
        sWorkers.clear();
        beginUpdate();
        sStarted = {};
        sDrawnFrame = 0;
        sMainView = {};
        sDevice = nullptr;
    }

    namespace
    {
        // Draws the chunks of start(), if this is the main view
        bool drawStarted(vsg::RecordTraversal& visitor)
        {
            if (!sStarted.active || sDrawnFrame.load(std::memory_order_relaxed) == sStarted.frame
                || vsgUtil::TransparentRecording::active())
                return false;
            ViewData view;
            const ViewData& started = sStarted.view;
            if (!viewData(visitor, view) || view.viewID != started.viewID || view.mask != started.mask
                || view.everything != started.everything || view.sets[0] != started.sets[0]
                || view.sets[1] != started.sets[1] || view.rules.planeCount != started.rules.planeCount
                || view.rules.minimumRatio != started.rules.minimumRatio || !(view.projection == started.projection)
                || !(view.view == started.view))
                return false;
            sDrawnFrame.store(sStarted.frame, std::memory_order_relaxed);

            work(sStarted.wake, sWorkers[0]);
            waitFinished(sStarted.count);
            const VkCommandBuffer commands = *visitor.getCommandBuffer();
            Bound bound;
            static thread_local std::vector<VkCommandBuffer> buffers;
            buffers.clear();
            for (uint32_t i = 0; i < sStarted.count; ++i)
            {
                const StartedChunk& chunk = sStarted.chunks[i];
                if (chunk.commands != VK_NULL_HANDLE)
                    buffers.push_back(chunk.commands);
                else if (!sNested && chunk.visible.any)
                    draw(commands, *chunk.chunk, started, chunk.visible, bound);
            }
            if (!buffers.empty())
            {
                vkCmdExecuteCommands(commands, static_cast<uint32_t>(buffers.size()), buffers.data());
                // The state is undefined after secondary command buffers
                vkCmdSetViewport(commands, 0, 1, &sStarted.viewport);
                vkCmdSetScissor(commands, 0, 1, &sStarted.scissor);
            }
            if (!buffers.empty() || bound.layout != VK_NULL_HANDLE)
                invalidateState(*visitor.getState());
            return true;
        }

        bool recordCell(const CellBatch& batch, vsg::RecordTraversal& visitor)
        {
            vsg::State& state = *visitor.getState();
            if (!sChunksDrawn)
            {
                ViewData view;
                if (!viewData(visitor, view))
                    return false;
                static thread_local Visible visible;
                Bound bound;
                for (const auto& chunk : batch.chunks)
                {
                    if (!chunk || chunk->alive == 0 || culled(view, chunk->bounds))
                        continue;
                    cull(*chunk, view, visible);
                    if (visible.any)
                        draw(*visitor.getCommandBuffer(), *chunk, view, visible, bound);
                }
                if (bound.layout != VK_NULL_HANDLE)
                    invalidateState(state);
            }
            for (const CellBatch::Rest& item : batch.rest)
            {
                if ((visitor.traversalMask & (visitor.overrideMask | item.mask)) == vsg::MASK_OFF)
                    continue;
                if (!item.source)
                {
                    item.node->accept(visitor);
                    continue;
                }
                // The same as RecordTraversal does for the root, but only with some of its children
                if (MWAnim::rootRecordCulled(*item.node, visitor))
                    continue;
                const auto& transform = static_cast<const vsg::Transform&>(*item.node);
                state.modelviewMatrixStack.push(transform);
                state.dirty = true;
                if (transform.subgraphRequiresLocalFrustum)
                    state.pushFrustum();
                for (const vsg::Node* child : item.source->rest)
                    child->accept(visitor);
                if (transform.subgraphRequiresLocalFrustum)
                    state.popFrustum();
                state.modelviewMatrixStack.pop();
                state.dirty = true;
            }
            return true;
        }
    }

    void Cell::accept(vsg::RecordTraversal& visitor) const
    {
        if (!batch || batch->version != publishedVersion() || vsgUtil::TransparentRecording::active()
            || !recordCell(*batch, visitor))
            vsgUtil::PublishedSwitch::accept(visitor);
    }

    void Chunks::accept(vsg::RecordTraversal& visitor) const
    {
        sChunksDrawn = drawStarted(visitor);
    }

    void Cells::accept(vsg::RecordTraversal& visitor) const
    {
        if (!sChunksDrawn)
            sChunksDrawn = drawStarted(visitor);
        vsgUtil::PublishedSwitch::accept(visitor);
        sChunksDrawn = false;
    }
}
