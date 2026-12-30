#include "occlusion.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <vsg/app/RecordTraversal.h>
#include <vsg/commands/Command.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/VertexInputState.h>
#include <vsg/vk/DeviceMemory.h>
#include <vsg/vk/State.h>

#include <components/pipeline/layout.hpp>
#include <components/pipeline/sets.hpp>
#include <components/pipeline/worldpipelines.hpp>
#include <components/vsgutil/readshader.hpp>

#include "condition.hpp"
#include "download.hpp"
#include "splitgraph.hpp"

namespace Render
{
    namespace
    {
        constexpr uint32_t sMaxGroups = 2048;
        constexpr uint32_t sMaxBoxes = 8192;
        // What the processor reads for each frame: the marks and the condition
        constexpr VkDeviceSize sConditionOffset = sMaxGroups * sizeof(uint32_t);
        constexpr VkDeviceSize sReadSize = sConditionOffset + sizeof(uint32_t);
        // The boxes of a visible group are tested in every eighth frame
        constexpr uint32_t sVisiblePeriod = 8;
        // Below this it costs more to interrupt the render pass than to draw what is hidden. In that case there is only a
        // test in every eighth frame to see if that has changed.
        constexpr uint32_t sMinHiddenIndices = 600'000;
        constexpr uint32_t sIdlePeriod = 8;

        class Slots
        {
        public:
            uint32_t acquire()
            {
                std::lock_guard lock(mMutex);
                if (mFree.empty())
                    return mCount++;
                const uint32_t slot = mFree.back();
                mFree.pop_back();
                return slot;
            }
            void release(uint32_t slot)
            {
                std::lock_guard lock(mMutex);
                mFree.push_back(slot);
            }

        private:
            std::mutex mMutex;
            std::vector<uint32_t> mFree;
            uint32_t mCount = 0;
        };

        Slots& slots()
        {
            // Never deleted, because static objects may still have groups when the program ends
            static Slots* const slots = new Slots;
            return *slots;
        }

        uint32_t nextId()
        {
            static std::atomic<uint32_t> last{ 0 };
            return ++last;
        }

        thread_local OcclusionTest* sTest = nullptr;

        // Stays mapped
        vsg::ref_ptr<vsg::Buffer> createHostBuffer(
            vsg::Device* device, VkDeviceSize size, VkBufferUsageFlags usage, bool readback, void** memory)
        {
            auto buffer = vsg::Buffer::create(size, usage, VK_SHARING_MODE_EXCLUSIVE);
            buffer->compile(device);
            const VkMemoryRequirements requirements = buffer->getMemoryRequirements(device->deviceID);
            const VkMemoryPropertyFlags properties = readback
                ? readbackMemoryProperties(device, requirements.memoryTypeBits)
                : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            auto deviceMemory = vsg::DeviceMemory::create(device, requirements, properties);
            buffer->bind(deviceMemory, 0);
            if (deviceMemory->map(0, size, 0, memory) != VK_SUCCESS)
                throw std::runtime_error("Failed to map the memory of the occlusion test");
            std::memset(*memory, 0, size);
            return buffer;
        }

        void memoryBarrier(VkCommandBuffer commands, VkPipelineStageFlags fromStages, VkAccessFlags fromAccess,
            VkPipelineStageFlags toStages, VkAccessFlags toAccess)
        {
            VkMemoryBarrier barrier = {};
            barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            barrier.srcAccessMask = fromAccess;
            barrier.dstAccessMask = toAccess;
            vkCmdPipelineBarrier(commands, fromStages, toStages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }
    }

    OcclusionGroup::OcclusionGroup(const vsg::dsphere& bound, std::vector<vsg::dbox> in_boxes, uint32_t in_indexCount)
        : Inherit(bound)
        , boxes(std::move(in_boxes))
        , indexCount(in_indexCount)
        , slot(slots().acquire())
        , id(nextId())
    {
    }

    OcclusionGroup::~OcclusionGroup()
    {
        slots().release(slot);
    }

    void OcclusionGroup::accept(vsg::RecordTraversal& visitor) const
    {
        if (!sTest)
            vsgUtil::ScopedCullGroup::accept(visitor);
        else if (!vsgUtil::isCulled(visitor, bound) && !sTest->postpone(*this))
            traverse(visitor);
    }

    void OcclusionScene::accept(vsg::RecordTraversal& visitor) const
    {
        OcclusionTest* const test = SplitRenderGraph::occlusionTest();
        if (test)
            test->start(*visitor.getState());
        sTest = test;
        visitor.apply(static_cast<const vsg::Switch&>(*this));
        sTest = nullptr;
        if (test)
            test->finish(visitor);
    }

    void BoxGrid::add(const vsg::dbox& box)
    {
        const vsg::dvec3 center = (box.min + box.max) * (0.5 / mCellSize);
        mCells[{ static_cast<int>(std::floor(center.x)), static_cast<int>(std::floor(center.y)),
                   static_cast<int>(std::floor(center.z)) }]
            .add(box);
    }

    std::vector<vsg::dbox> BoxGrid::boxes() const
    {
        std::vector<vsg::dbox> result;
        result.reserve(mCells.size());
        for (const auto& [index, box] : mCells)
            result.push_back(box);
        return result;
    }

    class OcclusionTest::DrawBoxes : public vsg::Inherit<vsg::Command, DrawBoxes>
    {
    public:
        vsg::ref_ptr<vsg::Buffer> buffer;
        uint32_t first = 0;
        uint32_t count = 0;
        void record(vsg::CommandBuffer& commands) const override
        {
            const VkBuffer handle = buffer->vk(commands.deviceID);
            const VkDeviceSize offset = first * sizeof(Box);
            vkCmdBindVertexBuffers(commands, 0, 1, &handle, &offset);
            // Not more than three sides of a box are visible at the same time
            vkCmdDraw(commands, 18, count, 0, 0);
        }
    };

    bool OcclusionTest::sSupported = false;
    std::atomic<bool> OcclusionTest::sEnabled{ true };

    vsg::ref_ptr<vsg::BindGraphicsPipeline> OcclusionTest::createPipeline(
        vsg::ref_ptr<const vsg::Options> shaderOptions)
    {
        auto setLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
            { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr } });
        vsg::DescriptorSetLayouts setLayouts = Pipeline::getCompatibleDescriptorSetLayouts();
        setLayouts.push_back(setLayout);
        auto layout = vsg::PipelineLayout::create(setLayouts,
            vsg::PushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0, Pipeline::getCompatiblePushConstantSize() } });

        auto rasterization = vsg::RasterizationState::create();
        rasterization->cullMode = VK_CULL_MODE_NONE;
        // The near plane must not cut off a side. In the views of the water it is the surface of the water.
        rasterization->depthClampEnable = VK_TRUE;
        auto depthStencil = vsg::DepthStencilState::create();
        depthStencil->depthWriteEnable = VK_FALSE;
        const vsg::GraphicsPipelineStates states{
            vsg::VertexInputState::create(
                vsg::VertexInputState::Bindings{ { 0, sizeof(Box), VK_VERTEX_INPUT_RATE_INSTANCE } },
                vsg::VertexInputState::Attributes{ { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Box, min) },
                    { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Box, max) },
                    { 2, 0, VK_FORMAT_R32_UINT, offsetof(Box, mark) } }),
            vsg::InputAssemblyState::create(), rasterization,
            vsg::ColorBlendState::create(vsg::ColorBlendState::ColorBlendAttachments{
                VkPipelineColorBlendAttachmentState{} }), // writes nothing
            vsg::MultisampleState::create(), depthStencil
        };
        const vsg::ShaderStages shaders{ vsgUtil::readShader("occlusion/box.vert", shaderOptions),
            vsgUtil::readShader("occlusion/box.frag", shaderOptions) };
        return vsg::BindGraphicsPipeline::create(Pipeline::createWorldPipeline(layout, shaders, states));
    }

    OcclusionTest::OcclusionTest(vsg::Device* device, vsg::ref_ptr<vsg::BindGraphicsPipeline> pipeline,
        vsg::ref_ptr<const vsg::BufferInfo> condition)
        : mCondition(condition)
        , mDrawBoxes(DrawBoxes::create())
    {
        constexpr VkDeviceSize marksSize = sMaxGroups * sizeof(uint32_t);
        mMarks = vsg::createBufferAndMemory(device, marksSize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT
                | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_SHARING_MODE_EXCLUSIVE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        void* memory = nullptr;
        mReadBuffer
            = createHostBuffer(device, sFrames * sReadSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, &memory);
        mReadMemory = static_cast<const uint32_t*>(memory);
        mBoxBuffer = createHostBuffer(
            device, sFrames * sMaxBoxes * sizeof(Box), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, false, &memory);
        mBoxMemory = static_cast<Box*>(memory);

        const auto& layout = pipeline->pipeline->layout;
        auto set = vsg::DescriptorSet::create(layout->setLayouts.back(),
            vsg::Descriptors{
                vsg::DescriptorBuffer::create(vsg::BufferInfoList{ vsg::BufferInfo::create(mMarks, 0, marksSize) }, 0, 0,
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) });
        mDrawBoxes->buffer = mBoxBuffer;
        mBoxes = vsg::StateGroup::create();
        mBoxes->stateCommands = { pipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, Pipeline::TEXTURE_SET, set) };
        mBoxes->children = { mDrawBoxes };
    }

    OcclusionTest::~OcclusionTest() {}

    bool OcclusionTest::prepare(vsg::CommandBuffer& commands)
    {
        ++mFrame;
        // The frame that has filled this part is finished
        const uint32_t oldest = (mFrame + 1) % sFrames;
        readMarks(oldest);

        const uint32_t hidden = std::exchange(mHiddenIndices, 0);
        const bool enabled = sEnabled.load(std::memory_order_relaxed) && !isSkipped(oldest);
        mPostponing = enabled && hidden >= (mPostponing ? sMinHiddenIndices / 2 : sMinHiddenIndices);
        mTesting = mPostponing || (enabled && mFrame % sIdlePeriod == 0);
        mDrawBoxes->first = mFrame % sFrames * sMaxBoxes;
        mDrawBoxes->count = 0;

        const uint32_t part = mFrame % sFrames;
        std::vector<Tested>& copied = mCopied[part];
        copied.clear();
        copied.swap(mTested);
        const VkDeviceSize copySize = copied.size() * sizeof(uint32_t);
        const VkDeviceSize clearSize = mCleared ? copySize : VK_WHOLE_SIZE;
        if (clearSize == 0 && !mCondition)
            return mPostponing;

        const VkBuffer marks = mMarks->vk(commands.deviceID);
        const VkBuffer readBuffer = mReadBuffer->vk(commands.deviceID);
        // The last frame has finished using the marks
        memoryBarrier(commands, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT,
            VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        if (copySize != 0)
        {
            const VkBufferCopy copy{ 0, part * sReadSize, copySize };
            vkCmdCopyBuffer(commands, marks, readBuffer, 1, &copy);
        }
        if (mCondition)
        {
            const VkBufferCopy copy{ mCondition->offset, part * sReadSize + sConditionOffset, sizeof(uint32_t) };
            vkCmdCopyBuffer(commands, mCondition->buffer->vk(commands.deviceID), readBuffer, 1, &copy);
        }
        if (clearSize != 0)
        {
            memoryBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, 0);
            vkCmdFillBuffer(commands, marks, 0, clearSize, 0);
            mCleared = true;
        }
        memoryBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT
                | VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT
                | VK_ACCESS_HOST_READ_BIT);
        return mPostponing;
    }

    bool OcclusionTest::isSkipped(uint32_t frame) const
    {
        return mCondition && mReadMemory[(frame * sReadSize + sConditionOffset) / sizeof(uint32_t)] == 0;
    }

    void OcclusionTest::readMarks(uint32_t frame)
    {
        const std::vector<Tested>& groups = mCopied[frame];
        const uint32_t* const marks = mReadMemory + frame * sReadSize / sizeof(uint32_t);
        for (size_t i = 0; i < groups.size(); ++i)
        {
            Known& known = mKnown[groups[i].slot];
            if (known.id == groups[i].id)
                known.hidden = marks[i] == 0;
        }
    }

    void OcclusionTest::start(const vsg::State& state)
    {
        const vsg::dmat4& view = state.modelviewMatrixStack.top();
        const vsg::dmat4 inverse = vsg::inverse(view);
        mEye = vsg::dvec3(inverse[3][0], inverse[3][1], inverse[3][2]);
        mEyeMatrix = view * vsg::translate(mEye);
    }

    // Returns true if the group is drawn by finish()
    bool OcclusionTest::postpone(const OcclusionGroup& group)
    {
        if (group.slot >= mKnown.size())
            mKnown.resize(group.slot + 1);
        Known& known = mKnown[group.slot];
        if (known.id != group.id)
            known = { group.id, false };
        if (known.hidden)
            mHiddenIndices += group.indexCount;
        if (!mTesting || group.boxes.empty())
            return false;
        const bool postponed = known.hidden && mPostponing;
        const uint32_t turn = mPostponing ? mFrame : mFrame / sIdlePeriod;
        if ((!postponed && (turn + group.slot) % sVisiblePeriod != 0) || !addBoxes(group))
            return false;
        if (postponed)
            mPostponed.push_back({ &group, static_cast<uint32_t>(mTested.size()) });
        mTested.push_back({ group.slot, group.id });
        return postponed;
    }

    // Returns false if the group has to be drawn anyway
    bool OcclusionTest::addBoxes(const OcclusionGroup& group)
    {
        if (mTested.size() == sMaxGroups || mDrawBoxes->count + group.boxes.size() > sMaxBoxes)
            return false;
        Box* const target = mBoxMemory + mDrawBoxes->first + mDrawBoxes->count;
        const uint32_t mark = static_cast<uint32_t>(mTested.size());
        for (size_t i = 0; i < group.boxes.size(); ++i)
        {
            const vsg::dvec3 min = group.boxes[i].min - mEye;
            const vsg::dvec3 max = group.boxes[i].max - mEye;
            // A little larger, so that rounding errors can't hide anything
            const double distance = std::max({ std::abs(min.x), std::abs(min.y), std::abs(min.z), std::abs(max.x),
                std::abs(max.y), std::abs(max.z) });
            const double margin = 2.0 + distance * 1e-4;
            const vsg::dvec3 border(margin, margin, margin);
            const Box box{ vsg::vec3(min - border), mark, vsg::vec3(max + border), 0 };
            // The eye is inside of the box
            if (box.min.x <= 0.f && box.min.y <= 0.f && box.min.z <= 0.f && box.max.x >= 0.f && box.max.y >= 0.f
                && box.max.z >= 0.f)
                return false;
            target[i] = box;
        }
        mDrawBoxes->count += static_cast<uint32_t>(group.boxes.size());
        return true;
    }

    void OcclusionTest::finish(vsg::RecordTraversal& visitor)
    {
        if (mDrawBoxes->count == 0)
            return;
        vsg::State& state = *visitor.getState();
        state.modelviewMatrixStack.push(mEyeMatrix);
        state.dirty = true;
        mBoxes->accept(visitor);
        state.modelviewMatrixStack.pop();
        state.dirty = true;
        if (mPostponed.empty())
            return;

        vsg::CommandBuffer& commands = *visitor.getCommandBuffer();
        const Condition::Pause pause(commands);
        SplitRenderGraph::interrupt(visitor, [&] {
            memoryBarrier(commands, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT, VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT);
        });
        for (const auto& [group, mark] : mPostponed)
        {
            const Condition condition(commands, *mMarks, mark * sizeof(uint32_t));
            state.push(group->stateCommands);
            group->traverse(visitor);
            state.pop(group->stateCommands);
        }
        mPostponed.clear();
    }
}
