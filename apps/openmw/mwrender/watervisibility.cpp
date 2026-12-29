#include "watervisibility.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include <vsg/app/RecordTraversal.h>
#include <vsg/commands/Commands.h>
#include <vsg/commands/Dispatch.h>
#include <vsg/commands/Draw.h>
#include <vsg/commands/DrawIndirect.h>
#include <vsg/commands/PipelineBarrier.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/ComputePipeline.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/VertexInputState.h>

#include <components/pipeline/layout.hpp>
#include <components/pipeline/sets.hpp>
#include <components/view/barriers.hpp>
#include <components/vsgutil/readshader.hpp>

namespace MWRender
{
    namespace
    {
#include "files/shaders/water/visibility/tiles.glsl"

        // Neither pipeline writes colors
        vsg::ref_ptr<vsg::BindGraphicsPipeline> createPipeline(
            vsg::ref_ptr<vsg::PipelineLayout> layout, const vsg::ShaderStages& shaders, bool depthWrite)
        {
            auto rasterization = vsg::RasterizationState::create();
            rasterization->cullMode = VK_CULL_MODE_NONE;
            auto depthStencil = vsg::DepthStencilState::create();
            depthStencil->depthWriteEnable = depthWrite;
            const vsg::GraphicsPipelineStates states{ vsg::VertexInputState::create(),
                vsg::InputAssemblyState::create(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP), rasterization,
                vsg::ColorBlendState::create(
                    vsg::ColorBlendState::ColorBlendAttachments{ VkPipelineColorBlendAttachmentState{} }),
                vsg::MultisampleState::create(), depthStencil };
            return vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(layout, shaders, states));
        }

        vsg::ref_ptr<vsg::PipelineBarrier> memoryBarrier(VkPipelineStageFlags fromStages, VkAccessFlags fromAccess,
            VkPipelineStageFlags toStages, VkAccessFlags toAccess)
        {
            return vsg::PipelineBarrier::create(
                fromStages, toStages, 0, vsg::MemoryBarrier::create(fromAccess, toAccess));
        }
    }

    WaterVisibility::Support WaterVisibility::sSupport;

    // The same as WaterVisibilityData in water/visibility/data.glsl
    struct WaterVisibility::Data
    {
        uint32_t visible;
        uint32_t unused[3];
        VkDrawIndirectCommand covers[2];
        uint32_t water[waterTiles * waterTiles];
        uint32_t reach;
        uint32_t rectangles[waterTiles * waterTiles / 2];
    };

    // The rectangles don't need it, they are written before they are read
    class WaterVisibility::Clear : public vsg::Inherit<vsg::Command, Clear>
    {
    public:
        vsg::ref_ptr<vsg::Buffer> buffer;
        uint32_t reach = 0;
        void record(vsg::CommandBuffer& commands) const override
        {
            const VkBuffer handle = buffer->vk(commands.deviceID);
            vkCmdFillBuffer(commands, handle, 0, offsetof(Data, reach), 0);
            vkCmdFillBuffer(commands, handle, offsetof(Data, reach), sizeof(Data::reach), reach);
        }
    };

    // Ends the first part of the frame
    class WaterVisibility::Test : public vsg::Inherit<vsg::Group, Test>
    {
    public:
        void accept(vsg::RecordTraversal& visitor) const override
        {
            if (!Render::SplitRenderGraph::inFirstPart())
                return;
            traverse(visitor);
            Render::SplitRenderGraph::startSecondPart(visitor);
        }
    };

    class WaterVisibility::Cover : public vsg::Inherit<vsg::Group, Cover>
    {
    public:
        std::shared_ptr<const Render::SplitRenderGraph::Split> split;
        void accept(vsg::RecordTraversal& visitor) const override
        {
            if (split->enabled)
                traverse(visitor);
        }
    };

    class WaterVisibility::Condition : public vsg::Inherit<vsg::Group, Condition>
    {
    public:
        std::shared_ptr<const Render::SplitRenderGraph::Split> split;
        vsg::ref_ptr<vsg::Buffer> buffer;
        PFN_vkCmdBeginConditionalRenderingEXT begin = nullptr;
        PFN_vkCmdEndConditionalRenderingEXT end = nullptr;
        void accept(vsg::RecordTraversal& visitor) const override
        {
            if (!split->enabled)
            {
                traverse(visitor);
                return;
            }
            vsg::CommandBuffer& commands = *visitor.getCommandBuffer();
            VkConditionalRenderingBeginInfoEXT info = {};
            info.sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT;
            info.buffer = buffer->vk(commands.deviceID);
            info.offset = offsetof(Data, visible);
            begin(commands, &info);
            traverse(visitor);
            end(commands);
        }
    };

    WaterVisibility::WaterVisibility(vsg::Device* device, vsg::ref_ptr<const vsg::Options> shaderOptions)
        : mSplit(std::make_shared<Render::SplitRenderGraph::Split>())
        , mClear(Clear::create())
    {
        VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
            | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkPipelineStageFlags readStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
        VkAccessFlags readAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        if (sSupport.conditionalRendering)
        {
            usage |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
            readStages |= VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT;
            readAccess |= VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT;
            device->getProcAddr(mBeginCondition, "vkCmdBeginConditionalRenderingEXT");
            device->getProcAddr(mEndCondition, "vkCmdEndConditionalRenderingEXT");
        }
        mBuffer = vsg::createBufferAndMemory(
            device, sizeof(Data), usage, VK_SHARING_MODE_EXCLUSIVE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        auto setLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
            { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, nullptr } });
        mSet = vsg::DescriptorSet::create(setLayout,
            vsg::Descriptors{ vsg::DescriptorBuffer::create(
                vsg::BufferInfoList{ vsg::BufferInfo::create(mBuffer, 0, sizeof(Data)) }, 0, 0,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) });
        vsg::DescriptorSetLayouts setLayouts = Pipeline::getCompatibleDescriptorSetLayouts();
        setLayouts.push_back(setLayout);
        mDrawLayout = vsg::PipelineLayout::create(setLayouts,
            vsg::PushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0, Pipeline::getCompatiblePushConstantSize() } });

        auto bindSet = vsg::BindDescriptorSet::create(
            VK_PIPELINE_BIND_POINT_GRAPHICS, mDrawLayout, Pipeline::TEXTURE_SET, mSet);
        // The vertex shader of the water itself
        auto test = vsg::StateGroup::create();
        test->stateCommands = { createPipeline(mDrawLayout,
                                    { vsgUtil::readShader("water/main.vert", shaderOptions),
                                        vsgUtil::readShader("water/visibility/test.frag", shaderOptions) },
                                    false),
            bindSet };
        test->children = { vsg::Draw::create(4, 1, 0, 0) };
        mTest = Test::create();
        mTest.cast<Test>()->children = { test };
        mCoverState = { createPipeline(
                            mDrawLayout, { vsgUtil::readShader("water/visibility/cover.vert", shaderOptions) }, true),
            bindSet };

        mClear->buffer = mBuffer;
        auto before = vsg::Commands::create();
        before->children = { View::postComputeBarrier(),
            // The last frame has finished reading the images
            memoryBarrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                    | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                0),
            // and the buffer
            memoryBarrier(readStages | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT),
            mClear,
            memoryBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) };
        mSplit->before = before;

        auto evaluationLayout
            = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ setLayout }, vsg::PushConstantRanges{});
        auto evaluation = vsg::Commands::create();
        evaluation->children = { memoryBarrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
            vsg::BindComputePipeline::create(vsg::ComputePipeline::create(
                evaluationLayout, vsgUtil::readShader("water/visibility/evaluate.comp", shaderOptions))),
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, evaluationLayout, 0, mSet),
            vsg::Dispatch::create(1, 1, 1),
            memoryBarrier(
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, readStages, readAccess) };
        mSplit->between = evaluation;
    }

    WaterVisibility::~WaterVisibility() {}

    vsg::ref_ptr<vsg::Node> WaterVisibility::testNode() const
    {
        return mTest;
    }

    vsg::ref_ptr<vsg::Node> WaterVisibility::createCover(bool upsideDown) const
    {
        auto state = vsg::StateGroup::create();
        state->stateCommands = mCoverState;
        state->children = { vsg::DrawIndirect::create(mBuffer,
            offsetof(Data, covers) + (upsideDown ? sizeof(VkDrawIndirectCommand) : 0), 1,
            static_cast<uint32_t>(sizeof(VkDrawIndirectCommand))) };
        auto cover = Cover::create();
        cover->split = mSplit;
        cover->children = { state };
        return cover;
    }

    vsg::ref_ptr<vsg::Node> WaterVisibility::createCondition(vsg::ref_ptr<vsg::Node> child) const
    {
        if (!mBeginCondition || !mEndCondition)
            return child;
        auto condition = Condition::create();
        condition->split = mSplit;
        condition->buffer = mBuffer;
        condition->begin = mBeginCondition;
        condition->end = mEndCondition;
        condition->children = { child };
        return condition;
    }

    void WaterVisibility::update(bool enabled, float distortion, uint32_t imageSize)
    {
        mSplit->enabled = enabled;
        // The filter reads the neighbours too
        const float reach = distortion + 2.f / static_cast<float>(imageSize);
        mClear->reach = static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(reach * waterTiles)), 1, waterTiles));
    }
}
