#include "render.hpp"

#include <algorithm>
#include <string>

#include <vsg/app/CompileManager.h>
#include <vsg/app/CompileTraversal.h>
#include <vsg/core/Exception.h>
#include <vsg/app/RecordTraversal.h>
#include <vsg/app/TransferTask.h>
#include <vsg/core/Array.h>
#include <vsg/io/Options.h>
#include <vsg/nodes/VertexDraw.h>
#include <vsg/state/PushConstants.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/DescriptorSet.h>
#include <vsg/state/DynamicState.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/VertexInputState.h>
#include <vsg/state/ViewportState.h>
#include <vsg/vk/CommandPool.h>
#include <vsg/vk/DescriptorPools.h>
#include <vsg/vk/Device.h>
#include <vsg/vk/RenderPass.h>

#include <components/vsgutil/readshader.hpp>
#include <components/vsgutil/setviewportstate.hpp>

#include "texture.hpp"

namespace
{
    const int viewID = 0;

    // VSG waits for the frame before the last two, so a command buffer that is four frames old is never in use
    constexpr uint64_t sFrameSlots = 4;

    vsg::GraphicsPipelineStates createPipelineStates(VkBlendFactor srcBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        VkBlendFactor dstBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA)
    {
        vsg::ColorBlendState::ColorBlendAttachments colorBlendAttachments{ { true, srcBlendFactor, dstBlendFactor,
            VK_BLEND_OP_ADD, srcBlendFactor, dstBlendFactor, VK_BLEND_OP_ADD,
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
                | VK_COLOR_COMPONENT_A_BIT } };

        auto depthStencilState = vsg::DepthStencilState::create();
        depthStencilState->depthTestEnable = false;
        depthStencilState->depthWriteEnable = false;

        auto rasterState = vsg::RasterizationState::create();
        rasterState->cullMode = VK_CULL_MODE_NONE;

        vsg::VertexInputState::Bindings vertexBindingsDescriptions
            = { VkVertexInputBindingDescription{ 0, sizeof(MyGUI::Vertex), VK_VERTEX_INPUT_RATE_VERTEX } };
        vsg::VertexInputState::Attributes vertexAttributeDescriptions
            = { { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MyGUI::Vertex, x) },
                  { 1, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(MyGUI::Vertex, colour) },
                  { 2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(MyGUI::Vertex, u) } };

        // The size of the viewport is dynamic, but the pipeline has to know that there is one
        return { vsg::VertexInputState::create(vertexBindingsDescriptions, vertexAttributeDescriptions),
            vsg::InputAssemblyState::create(), rasterState, vsg::MultisampleState::create(),
            vsg::ColorBlendState::create(colorBlendAttachments), depthStencilState,
            vsg::ViewportState::create(VkExtent2D{ 1, 1 }),
            vsg::DynamicState::create(VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR) };
    }

}

namespace vsgAdapters::mygui
{

    class VertexBuffer : public MyGUI::IVertexBuffer
    {
        const vsgUtil::CompileContext& mCompileContext;
        bool& mRecordingOutdated;

        void detach()
        {
            if (!mCompiled)
                return;
            mCompileContext.detach(mDraw);
            mRecordingOutdated = true;
        }

    public:
        VertexBuffer(const vsgUtil::CompileContext& compile, bool& recordingOutdated)
            : mCompileContext(compile)
            , mRecordingOutdated(recordingOutdated)
        {
        }
        ~VertexBuffer() { detach(); }
        size_t mNeedVertexCount = 0;
        vsg::ref_ptr<vsg::Data> mArray;
        vsg::ref_ptr<vsg::VertexDraw> mDraw;
        bool mCompiled = false;
        VkBuffer mBuffer = VK_NULL_HANDLE; // valid if compiled
        VkDeviceSize mOffset = 0;
        void setVertexCount(size_t count) override { mNeedVertexCount = count; }
        size_t getVertexCount() const override { return mNeedVertexCount; }
        MyGUI::Vertex* lock() override
        {
            if (!mArray || mArray->dataSize() < mNeedVertexCount * sizeof(MyGUI::Vertex))
            {
                detach();
                // Leave some room, or a growing widget would need a new buffer again and again
                size_t capacity = mNeedVertexCount;
                if (mArray)
                    capacity = std::max(capacity, mArray->dataSize() / sizeof(MyGUI::Vertex) * 2);
                capacity = (capacity + 31) / 32 * 32;
                mArray = vsg::ubyteArray::create(capacity * sizeof(MyGUI::Vertex));
                mArray->properties.dataVariance = vsg::DataVariance::DYNAMIC_DATA_TRANSFER_AFTER_RECORD;
                mDraw = vsg::VertexDraw::create();
                mDraw->assignArrays(vsg::DataList{ mArray });
                mDraw->instanceCount = 1;
                mCompiled = false;
            }
            return reinterpret_cast<MyGUI::Vertex*>(mArray->dataPointer());
        }
        void unlock() override
        {
            if (mCompiled)
                mArray->dirty();
        }
    };
    class Node : public vsg::Compilable
    {
    public:
        Node(Render& Render)
            : mRender(Render)
        {
        }

        void compile(vsg::Context& ctx) override { mRender.compilePipelines(ctx); }
        void accept(vsg::RecordTraversal& visitor) const override { mRender.render(visitor); }

    private:
        Render& mRender;
    };

    Render::Render(MyGUI::IntSize extent, vsg::ref_ptr<vsgUtil::CompileContext> compileContext,
        const vsg::Options* imageOptions, const vsg::Options* shaderOptions, float scalingFactor)
        : mImageOptions(imageOptions)
        , mShaderOptions(shaderOptions)
        , mCompileContext(compileContext)
    {
        mNode = vsg::ref_ptr{ new Node(*this) };

        mCompileTraversal = vsg::CompileTraversal::create(vsg::ref_ptr{mCompileContext->device});
        // To help reduce the number of vsg::DescriptorPool that need to be allocated we'll provide a minimum requirement via ResourceHints.
        for (auto& context : mCompileTraversal->contexts)
        {
            if (!context->descriptorPools)
                context->descriptorPools = vsg::DescriptorPools::create(context->device);
            context->descriptorPools->minimum_maxSets = 64u;
            context->descriptorPools->reserve_descriptorPoolSizes.push_back(
                { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64u });
        }

        if (scalingFactor != 0.f)
            mInvScalingFactor = 1.f / scalingFactor;
        setViewSize(extent.width, extent.height);

        vsg::DescriptorSetLayoutBindings textureBindings
            = { { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr } };
        // VSG pushes the camera matrices before the first draw of a view. The GUI shaders don't read them, but the range has
        // to exist.
        mPipelineLayout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ vsg::DescriptorSetLayout::create(textureBindings) },
            vsg::PushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0, 128 } });
    }

    Render::~Render() { }

    MyGUI::IVertexBuffer* Render::createVertexBuffer()
    {
        return new VertexBuffer(*mCompileContext, mRecordingOutdated);
    }

    void Render::destroyVertexBuffer(MyGUI::IVertexBuffer* buffer)
    {
        delete buffer;
    }

    void Render::doRender(MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count)
    {
        auto tex = static_cast<Texture*>(texture);
        if (!tex->mTexture.valid())
            return;

        auto vertexBuffer = static_cast<VertexBuffer*>(buffer);
        if (!vertexBuffer->mCompiled)
        {
            mCompileTraversal->apply(*(vertexBuffer->mDraw));
            const auto& vertices = vertexBuffer->mDraw->arrays[0];
            mNewDynamicBufferInfo.push_back(vertices);
            vertexBuffer->mBuffer = vertices->buffer->vk(mCompileContext->device->deviceID);
            vertexBuffer->mOffset = vertices->offset;
            vertexBuffer->mCompiled = true;
            mRecordingOutdated = true;
            mPendingCompile = mCompileTraversal;
        }
        if (!tex->mCompiled)
        {
            if (!tex->mShader.empty())
            {
                auto idx = std::distance(
                    mPipelineNames.begin(), std::find(mPipelineNames.begin(), mPipelineNames.end(), tex->mShader));
                tex->mPipeline = mPipelines[idx];
            }
            tex->createBindDescriptorSet(mPipelineLayout.get());
            mCompileTraversal->apply(*tex->mBindDescriptorSet);
            if (tex->getUsage() == MyGUI::TextureUsage::Dynamic)
                mNewDynamicImageInfo.push_back(tex->mTexture->imageInfoList[0]);
            tex->mDescriptorSet = tex->mBindDescriptorSet->descriptorSet->vk(mCompileContext->device->deviceID);
            tex->mCompiled = true;
            mRecordingOutdated = true;
            mPendingCompile = mCompileTraversal;
        }

        const vsg::BindGraphicsPipeline* pipeline = tex->mPipeline ? tex->mPipeline : mPipelines[0].get();
        if (!mInjectShader.empty())
        {
            auto found = std::find(mPipelineNames.begin(), mPipelineNames.end(), mInjectShader);
            if (found != mPipelineNames.end())
                pipeline = mPipelines[std::distance(mPipelineNames.begin(), found)].get();
        }

        mCommands.push_back({ pipeline->pipeline->vk(viewID), tex->mDescriptorSet, vertexBuffer->mBuffer,
            vertexBuffer->mOffset, static_cast<uint32_t>(count) });
    }

    void Render::recordCommands(vsg::CommandBuffer& commands) const
    {
        VkCommandBufferInheritanceInfo inheritance{};
        inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
        inheritance.renderPass = mRenderPass->vk();
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        // Several frames in a row can use it
        begin.flags
            = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        begin.pInheritanceInfo = &inheritance;
        commands.reset();
        if (VkResult result = vkBeginCommandBuffer(commands, &begin); result != VK_SUCCESS)
            throw vsg::Exception{ "Error: Failed to begin the command buffer of the GUI.", result };

        const vsg::ViewportState& viewport = *mSetViewport->viewportState;
        vkCmdSetViewport(commands, 0, 1, viewport.viewports.data());
        vkCmdSetScissor(commands, 0, 1, viewport.scissors.data());

        // Neighbouring widgets often share the pipeline and the texture. All pipelines have the same layout, so a change
        // keeps the descriptor set bound.
        const VkPipelineLayout layout = mPipelineLayout->vk(mCompileContext->device->deviceID);
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet texture = VK_NULL_HANDLE;
        for (const DrawCommand& draw : mCommands)
        {
            if (draw.pipeline != pipeline)
            {
                pipeline = draw.pipeline;
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            }
            if (draw.texture != texture)
            {
                texture = draw.texture;
                vkCmdBindDescriptorSets(
                    commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &texture, 0, nullptr);
            }
            vkCmdBindVertexBuffers(commands, 0, 1, &draw.vertices, &draw.offset);
            vkCmdDraw(commands, draw.count, 1, 0, 0);
        }
        vkEndCommandBuffer(commands);
    }

    void Render::render(vsg::RecordTraversal& record)
    {
        mCommands.clear();
        onRenderToTarget(this, mUpdate);
        mUpdate = false;
        if (mPendingCompile)
        {
            // The compile contexts were created before VSG had a transfer task. Hand over the new vertex buffers here, or they
            // would still be empty when this frame is drawn.
            if (auto transferTask = mCompileContext->device->transferTask.ref_ptr())
            {
                for (auto& context : mCompileTraversal->contexts)
                {
                    if (context->transferTask || context->bufferInfosToCopy.empty())
                        continue;
                    transferTask->assign(context->bufferInfosToCopy);
                    context->bufferInfosToCopy.clear();
                }
            }

            if (mCompileTraversal->record())
                mCompileTraversal->waitForCompletion();

            vsg::CompileResult res;
            res.dynamicData.bufferInfos.swap(mNewDynamicBufferInfo);
            res.dynamicData.imageInfos.swap(mNewDynamicImageInfo);
            mCompileContext->onCompiled(res);

            mPendingCompile = {};
        }

        if (mCommands.empty())
            return;
        const uint64_t frame = record.getFrameStamp()->frameCount;
        vsg::CommandBuffer& primary = *record.getCommandBuffer();
        if (mRecordingOutdated || mCommands != mRecordedCommands)
        {
            for (mRecording = 0; mRecording < mRecordings.size(); ++mRecording)
            {
                if (mRecordings[mRecording].lastFrame + sFrameSlots <= frame)
                    break;
            }
            if (mRecording == mRecordings.size())
            {
                auto pool = vsg::CommandPool::create(primary.getDevice(), primary.getCommandPool()->queueFamilyIndex,
                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
                mRecordings.push_back({ pool->allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY) });
            }
            recordCommands(*mRecordings[mRecording].commands);
            mRecordedCommands.swap(mCommands);
            mRecordingOutdated = false;
        }
        mRecordings[mRecording].lastFrame = frame;
        vkCmdExecuteCommands(primary, 1, mRecordings[mRecording].commands->data());
    }

    void Render::setScalingFactor(float factor)
    {
        mInvScalingFactor = (factor != 0.f) ? 1.f / factor : 1.f;
        setViewSize(mExtent.width, mExtent.height);
    }

    void Render::setFramebufferExtent(uint32_t width, uint32_t height)
    {
        if (!mSetViewport)
            mSetViewport = vsgUtil::SetViewportState::create(vsg::ViewportState::create());
        mSetViewport->viewportState->set(0, 0, std::max(1u, width), std::max(1u, height));
        mRecordingOutdated = true;
    }

    void Render::setViewSize(int width, int height)
    {
        width = std::max(1, width);
        height = std::max(1, height);
        mExtent.set(width, height);

        // Only the initial viewport, see setFramebufferExtent
        if (!mSetViewport)
        {
            mSetViewport = vsgUtil::SetViewportState::create(vsg::ViewportState::create());
            mSetViewport->viewportState->set(0, 0, width, height);
        }

        mViewSize.set(width * mInvScalingFactor, height * mInvScalingFactor);

        mInfo.maximumDepth = 1;
        mInfo.hOffset = 0;
        mInfo.vOffset = 0;
        mInfo.aspectCoef = float(mViewSize.height) / float(mViewSize.width);
        mInfo.pixScaleX = 1.0f / float(mViewSize.width);
        mInfo.pixScaleY = 1.0f / float(mViewSize.height);

        onResizeView(mViewSize);
        mUpdate = true;
    }

    MyGUI::ITexture* Render::createTexture(const std::string& name)
    {
        auto item = mTextures.find(name);
        if (item != mTextures.end())
            destroyTexture(item->second.get());
        const auto it = mTextures.emplace(name, std::make_unique<Texture>(name, mImageOptions)).first;
        return it->second.get();
    }

    void Render::destroyTexture(MyGUI::ITexture* texture)
    {
        auto tex = static_cast<Texture*>(texture);
        if (tex->mCompiled)
        {
            mCompileContext->detach(tex->mBindDescriptorSet);
            mRecordingOutdated = true;
        }

        mTextures.erase(texture->getName());
    }

    MyGUI::ITexture* Render::getTexture(const std::string& name)
    {
        auto item = mTextures.find(name);
        if (item == mTextures.end())
        {
            MyGUI::ITexture* tex = createTexture(name);
            tex->loadFromFile(name);
            return tex;
        }
        return item->second.get();
    }

    void Render::registerShader(
        const std::string& shaderName, const std::string& vertexProgramFile, const std::string& fragmentProgramFile)
    {
        auto shaders = vsg::ShaderStages{ vsgUtil::readShader(vertexProgramFile, mShaderOptions),
            vsgUtil::readShader(fragmentProgramFile, mShaderOptions) };

        auto pipeline = vsg::BindGraphicsPipeline::create(
            vsg::GraphicsPipeline::create(mPipelineLayout, shaders, createPipelineStates()));
        mPipelineNames.emplace_back(shaderName);
        mPipelines.emplace_back(pipeline);

        if (shaderName.empty())
        {
            mPipelineNames.emplace_back("premult_alpha");
            mPipelines.emplace_back(vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(mPipelineLayout,
                shaders, createPipelineStates(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA))));

            mPipelineNames.emplace_back("blend_add");
            mPipelines.emplace_back(vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(
                mPipelineLayout, shaders, createPipelineStates(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE))));
        }
    }

    void Render::compilePipelines(vsg::Context& ctx)
    {
        ctx.viewID = viewID;
        mRenderPass = ctx.renderPass;
        mRecordingOutdated = true;
        for (auto& p : mPipelines)
            p->compile(ctx);
    }

}
