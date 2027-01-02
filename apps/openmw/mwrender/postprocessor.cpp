#include "postprocessor.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <sstream>
#include <string>
#include <vector>

#include <vsg/app/Camera.h>
#include <vsg/commands/Dispatch.h>
#include <vsg/commands/Draw.h>
#include <vsg/commands/PipelineBarrier.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/DescriptorSet.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/VertexInputState.h>
#include <vsg/vk/DescriptorPools.h>
#include <vsg/vk/Framebuffer.h>
#include <vsg/vk/RenderPass.h>
#include <vsg/vk/State.h>

#include <components/debug/debuglog.hpp>
#include <components/fallback/fallback.hpp>
#include <components/misc/debugswitch.hpp>
#include <components/render/attachmentformat.hpp>
#include <components/render/depth.hpp>
#include <components/render/renderpass.hpp>
#include <components/settings/settings.hpp>
#include <components/vsgutil/image.hpp>
#include <components/vsgutil/readshader.hpp>
#include <components/vsgutil/sharedview.hpp>

#include "gputimer.hpp"
#include "postchain.hpp"

namespace MWRender
{
    namespace
    {
        // Windows ignores a gamma ramp if a value is further than half the range from the normal one. In the original
        // client such settings have no effect, and it uses the same file. Here a gamma of 0.1 would make the world black.
        bool isAcceptedByWindows(float gamma, float contrast)
        {
            if (!(gamma > 0.f))
                return false;
            for (int i = 0; i < 256; ++i)
            {
                const float normal = i / 256.f;
                const float value = std::clamp((normal - 0.5f) * contrast + 0.5f, 0.f, 1.f);
                if (std::abs(std::pow(value, 1.f / gamma) - normal) > 0.5f)
                    return false;
            }
            return true;
        }

        vsg::AttachmentDescription attachment(VkFormat format, VkSampleCountFlagBits samples, VkAttachmentLoadOp load,
            VkAttachmentStoreOp store, VkImageLayout finalLayout)
        {
            vsg::AttachmentDescription description = {};
            description.format = format;
            description.samples = samples;
            description.loadOp = load;
            description.storeOp = store;
            description.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            description.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            description.finalLayout = finalLayout;
            return description;
        }

        // Downsampling with 13 taps as in Call of Duty: Advanced Warfare (Jimenez, 2014). The first level only
        // takes what is brighter than the threshold.
        const char* const sBloomDownShader = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(constant_id = 0) const bool prefilter = false;
layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D target;
layout(set = 0, binding = 2) uniform Params
{
    vec4 params; // threshold, softness, radius
};
vec3 bright(vec3 c)
{
    if (!prefilter)
        return c;
    vec3 linear = pow(max(c, vec3(0.0)), vec3(2.2));
    float level = max(linear.r, max(linear.g, linear.b));
    float knee = max(params.y, 1e-4);
    float soft = clamp(level - params.x + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    return linear * (max(soft, level - params.x) / max(level, 1e-4));
}
vec3 tap(vec2 uv)
{
    return bright(textureLod(source, uv, 0.0).rgb);
}
void main()
{
    ivec2 size = imageSize(target);
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (pixel.x >= size.x || pixel.y >= size.y)
        return;
    vec2 uv = (vec2(pixel) + 0.5) / vec2(size);
    vec2 t = 1.0 / vec2(textureSize(source, 0));
    vec3 a = tap(uv + t * vec2(-2.0, -2.0));
    vec3 b = tap(uv + t * vec2(0.0, -2.0));
    vec3 c = tap(uv + t * vec2(2.0, -2.0));
    vec3 d = tap(uv + t * vec2(-2.0, 0.0));
    vec3 e = tap(uv);
    vec3 f = tap(uv + t * vec2(2.0, 0.0));
    vec3 g = tap(uv + t * vec2(-2.0, 2.0));
    vec3 h = tap(uv + t * vec2(0.0, 2.0));
    vec3 i = tap(uv + t * vec2(2.0, 2.0));
    vec3 j = tap(uv + t * vec2(-1.0, -1.0));
    vec3 k = tap(uv + t * vec2(1.0, -1.0));
    vec3 l = tap(uv + t * vec2(-1.0, 1.0));
    vec3 m = tap(uv + t * vec2(1.0, 1.0));
    vec3 result = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    imageStore(target, pixel, vec4(result, 1.0));
}
)glsl";
        // Upsampling with a 3x3 tent filter, the result is added to the bigger level
        const char* const sBloomUpShader = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D lower;
layout(set = 0, binding = 1, rgba16f) uniform image2D target;
layout(set = 0, binding = 2) uniform Params
{
    vec4 params; // z is the radius
};
vec3 tap(vec2 uv)
{
    return textureLod(lower, uv, 0.0).rgb;
}
void main()
{
    ivec2 size = imageSize(target);
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (pixel.x >= size.x || pixel.y >= size.y)
        return;
    vec2 uv = (vec2(pixel) + 0.5) / vec2(size);
    vec2 t = params.z / vec2(textureSize(lower, 0));
    vec3 sum = tap(uv + t * vec2(-1.0, -1.0)) + tap(uv + t * vec2(0.0, -1.0)) * 2.0 + tap(uv + t * vec2(1.0, -1.0))
        + tap(uv + t * vec2(-1.0, 0.0)) * 2.0 + tap(uv) * 4.0 + tap(uv + t * vec2(1.0, 0.0)) * 2.0
        + tap(uv + t * vec2(-1.0, 1.0)) + tap(uv + t * vec2(0.0, 1.0)) * 2.0 + tap(uv + t * vec2(1.0, 1.0));
    imageStore(target, pixel, vec4(imageLoad(target, pixel).rgb + sum / 16.0, 1.0));
}
)glsl";

        constexpr VkFormat sNormalsFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        bool sNormalsSupported = false;

        // Must stay compatible with the render pass of the window, dependencies included, so that the pipelines of
        // the world fit both. That's why the images are synchronized with barriers around the pass. Nothing reads the
        // depth afterwards if the pass draws into the window. With normals it isn't compatible, and the world has
        // pipelines of its own.
        vsg::ref_ptr<vsg::RenderPass> createScenePass(vsg::Device* device, VkSampleCountFlagBits samples,
            VkFormat colorFormat, bool normals, VkImageLayout finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VkAttachmentStoreOp storeDepth = VK_ATTACHMENT_STORE_OP_STORE)
        {
            const VkFormat depthFormat = Render::compatibleDepthFormat;
            vsg::RenderPass::Attachments attachments;
            vsg::SubpassDescription subpass;
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            if (samples == VK_SAMPLE_COUNT_1_BIT)
            {
                attachments = { attachment(colorFormat, samples, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                                    finalLayout),
                    attachment(depthFormat, samples, VK_ATTACHMENT_LOAD_OP_CLEAR, storeDepth,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) };
                subpass.colorAttachments = { { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL } };
                subpass.depthStencilAttachments = { { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
                if (normals)
                {
                    attachments.push_back(attachment(sNormalsFormat, samples, VK_ATTACHMENT_LOAD_OP_CLEAR,
                        VK_ATTACHMENT_STORE_OP_STORE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
                    subpass.colorAttachments.push_back({ 2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL });
                }
            }
            else
            {
                attachments = { attachment(colorFormat, samples, VK_ATTACHMENT_LOAD_OP_CLEAR,
                                    VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL),
                    attachment(colorFormat, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                        VK_ATTACHMENT_STORE_OP_STORE, finalLayout),
                    attachment(depthFormat, samples, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL),
                    attachment(depthFormat, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, storeDepth,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) };
                subpass.colorAttachments = { { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL } };
                subpass.resolveAttachments = { { 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL } };
                subpass.depthStencilAttachments = { { 2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
                // Sample 0, the same as in the pass of the window
                subpass.depthStencilResolveAttachments = { { 3, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
                subpass.depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
                subpass.stencilResolveMode = VK_RESOLVE_MODE_NONE;
                if (normals)
                {
                    attachments.push_back(attachment(sNormalsFormat, samples, VK_ATTACHMENT_LOAD_OP_CLEAR,
                        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
                    attachments.push_back(attachment(sNormalsFormat, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                        VK_ATTACHMENT_STORE_OP_STORE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
                    subpass.colorAttachments.push_back({ 4, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL });
                    subpass.resolveAttachments.push_back({ 5, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL });
                }
            }

            return vsg::RenderPass::create(
                device, attachments, vsg::RenderPass::Subpasses{ subpass }, Render::standardDependencies());
        }
    }

    // Draws the world into the image of the window that is shown next
    class PostProcessor::WindowSceneGraph : public vsg::Inherit<Render::SplitRenderGraph, WindowSceneGraph>
    {
    public:
        vsg::ref_ptr<const vsg::RenderGraph> sceneGraph; // the usual one
        // For the framebuffer, the image of the window takes the place of the resolved color
        vsg::ImageViews attachments;
        size_t windowAttachment = 0;
        std::vector<vsg::ref_ptr<vsg::Framebuffer>> framebuffers; // for each image of the window

        // vsg::Inherit would only visit the children
        void accept(vsg::RecordTraversal& visitor) const override { Render::SplitRenderGraph::accept(visitor); }

        // Returns false if the world has another size than the window
        bool selectImage()
        {
            const VkExtent2D& extent = sceneGraph->renderArea.extent;
            const VkExtent2D& windowExtent = window->extent2D();
            const size_t index = window->imageIndex();
            if (index >= window->numFrames() || extent.width != windowExtent.width
                || extent.height != windowExtent.height)
                return false;
            framebuffers.resize(window->numFrames());
            auto& target = framebuffers[index];
            // The window replaces its images if vsync is changed, for example
            const auto image = window->imageView(index);
            if (!target || target->getAttachments()[windowAttachment] != image)
            {
                attachments[windowAttachment] = image;
                target = vsg::Framebuffer::create(renderPass, attachments, extent.width, extent.height, 1);
            }
            framebuffer = target;
            renderArea = sceneGraph->renderArea;
            clearValues = sceneGraph->clearValues;
            contents = sceneGraph->contents;
            return true;
        }
    };

    // The first child draws the world into its own image, the second one straight into the window
    class PostProcessor::SceneTarget : public vsg::Inherit<vsg::Group, SceneTarget>
    {
    public:
        vsg::ref_ptr<WindowSceneGraph> windowGraph;
        bool onlyCopied = false; // nothing changes the image after the world is drawn

        // Decided while the frame is recorded, because the size of the window may have changed since the last update
        void accept(vsg::RecordTraversal& visitor) const override
        {
            mIsWindow = onlyCopied && windowGraph && windowGraph->selectImage();
            children[mIsWindow ? 1 : 0]->accept(visitor);
        }

        bool isWindow() const { return mIsWindow; }

    private:
        mutable bool mIsWindow = false;
    };

    // Recorded by the same thread after the world
    class PostProcessor::OutputPass : public vsg::Inherit<vsg::Group, OutputPass>
    {
    public:
        vsg::ref_ptr<const SceneTarget> scene;

        void accept(vsg::RecordTraversal& visitor) const override
        {
            if (!scene->isWindow())
                traverse(visitor);
        }
    };

    PostProcessor::PostProcessor(vsg::ref_ptr<vsg::Context> context, VkSampleCountFlagBits samples,
        const VkExtent2D& extent, vsg::ref_ptr<const vsg::Options> shaderOptions, const VFS::Manager& vfs,
        vsg::ref_ptr<const vsg::Options> imageOptions, vsg::ref_ptr<vsg::BufferInfo> sceneLights,
        vsg::ref_ptr<vsg::ImageInfo> shadowMap)
        : mContext(context)
        , mVFS(vfs)
        , mShaderOptions(shaderOptions)
        , mImageOptions(imageOptions)
        , mSceneLights(sceneLights)
        , mShadowMap(shadowMap)
        , mSamples(samples)
    {
        mHdr = Settings::Manager::getBool("hdr", "Post Processing");
        if (mHdr)
            Log(Debug::Info) << "Post processing: HDR scene (RGBA16F), tonemapping in the output pass";
        mRenderPass = createScenePass(mContext->device, samples, Render::sceneColorFormat, false);
        mSceneGraph = Render::SplitRenderGraph::create();
        // The view of the world sets the viewport
        mSceneGraph->viewportStateHint = vsg::STATIC_VIEWPORTSTATE;
        // resize() sets the right area. The handler of VSG would scale it once more, and rendering past the edge of
        // the framebuffer hangs the GPU.
        mSceneGraph->windowResizeHandler = nullptr;
        // Before the pass: the last frame has finished reading the images. The barrier after it is added in
        // createTargets().
        mScenePass = vsg::Group::create();
        mScenePass->children = { vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                                         | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                                         | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                                     0),
            mSceneGraph, vsg::ref_ptr<vsg::Node>() };
        mSceneTarget = SceneTarget::create();
        mSceneTarget->children = { mScenePass };

        mSampler = vsg::Sampler::create();
        mSampler->minFilter = mSampler->magFilter = VK_FILTER_NEAREST;
        mSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        mSampler->addressModeU = mSampler->addressModeV = mSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        mSampler->anisotropyEnable = VK_FALSE;
        mSampler->maxLod = 0.f;

        mGammaContrast = vsg::vec4Array::create(3);
        (*mGammaContrast)[0] = vsg::vec4(1.f, 1.f, Settings::Manager::getFloat("sharpness", "Video"), 0.f);
        (*mGammaContrast)[1] = vsg::vec4(1.f, 0.f, 0.f, mHdr ? 1.f : 0.f);
        (*mGammaContrast)[2] = vsg::vec4(1.f, 1.f, 0.f, 0.f);
        mGammaContrast->properties.dataVariance = vsg::DYNAMIC_DATA;
        setGammaContrast(
            Settings::Manager::getFloat("gamma", "Video"), Settings::Manager::getFloat("contrast", "Video"));
        mGammaContrastDescriptor
            = vsg::DescriptorBuffer::create(mGammaContrast, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);

        mSetLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            // average brightness for the eye adaptation
            { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            // first level of the bloom
            { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr } });
        // VSG pushes the matrices of the view before drawing, so there has to be room for them
        mPipelineLayout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ mSetLayout },
            vsg::PushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0, 128 } });

        auto rasterization = vsg::RasterizationState::create();
        rasterization->cullMode = VK_CULL_MODE_NONE;
        auto depthStencil = vsg::DepthStencilState::create();
        depthStencil->depthTestEnable = VK_FALSE;
        depthStencil->depthWriteEnable = VK_FALSE;
        vsg::GraphicsPipelineStates states{ vsg::VertexInputState::create(), vsg::InputAssemblyState::create(),
            rasterization, vsg::MultisampleState::create(), vsg::ColorBlendState::create(), depthStencil };
        auto pipeline = vsg::GraphicsPipeline::create(mPipelineLayout,
            vsg::ShaderStages{ vsgUtil::readShader("postprocess/output.vert", shaderOptions),
                vsgUtil::readShader("postprocess/output.frag", shaderOptions) },
            states);

        // No state group, just commands in a row. The descriptor set is added in selectOutput().
        mOutputCommands = vsg::Commands::create();
        mOutputCommands->children
            = { vsg::BindGraphicsPipeline::create(pipeline), vsg::ref_ptr<vsg::Command>(), vsg::Draw::create(3, 1, 0, 0) };
        mOutputCamera = vsg::Camera::create(vsg::Orthographic::create(), vsg::LookAt::create(), vsg::ViewportState::create(extent));
        mOutput = vsgUtil::createSharedView(mOutputCamera, mOutputCommands);

        // Mark 0 is the start of the frame, 1 is after the output, 2 is after the world, the rest are the passes of
        // the effects
        if (GpuTimer::enabled())
        {
            mTimer = std::make_unique<GpuTimer>(mContext->device, 3 + 4 * PostChain::sMaxTimedPasses);
            mTimerStart = mTimer->begin();
            mTimerAfterScene = mTimer->mark(1, "scene");
            mTimerAfterOutput = mTimer->mark(GpuTimer::sLastMark, "output");
        }
        else
        {
            mTimerStart = vsg::Group::create();
            mTimerAfterOutput = vsg::Group::create();
            mTimerAfterScene = vsg::Group::create();
        }

        // The pipeline and the buffers of the motion vectors always exist, they are small
        {
            auto setLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } });
            // Not used by the shader, in case VSG pushes the view matrices with this layout
            mMotionLayout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ setLayout },
                vsg::PushConstantRanges{ { VK_SHADER_STAGE_COMPUTE_BIT, 0, 128 } });
            mMotionPipeline = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(
                mMotionLayout, vsgUtil::readShader("postprocess/motionvectors.comp", shaderOptions)));
            mMotionParams = vsg::vec4Array::create(5);
            for (auto& value : *mMotionParams)
                value = vsg::vec4(0.f, 0.f, 0.f, 0.f);
            mMotionParams->properties.dataVariance = vsg::DYNAMIC_DATA;
            mMotionParamsDescriptor
                = vsg::DescriptorBuffer::create(mMotionParams, 2, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            mMotionObjects = vsg::vec4Array::create(static_cast<uint32_t>(1 + sMaxMovingObjects * sMotionObjectSize));
            for (auto& value : *mMotionObjects)
                value = vsg::vec4(0.f, 0.f, 0.f, 0.f);
            mMotionObjects->properties.dataVariance = vsg::DYNAMIC_DATA;
            mMotionObjectsDescriptor
                = vsg::DescriptorBuffer::create(mMotionObjects, 3, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            mMotionParts = vsg::vec4Array::create(static_cast<uint32_t>(sMaxMovingParts * sMotionPartSize));
            for (auto& value : *mMotionParts)
                value = vsg::vec4(0.f, 0.f, 0.f, 0.f);
            mMotionParts->properties.dataVariance = vsg::DYNAMIC_DATA;
            mMotionPartsDescriptor
                = vsg::DescriptorBuffer::create(mMotionParts, 4, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            mMotionPass = vsg::Group::create();
        }

        mChainPass = vsg::Group::create();
        mBloomPass = vsg::Group::create();
        if (mHdr)
        {
            mBloomSampler = vsg::Sampler::create();
            mBloomSampler->minFilter = mBloomSampler->magFilter = VK_FILTER_LINEAR;
            mBloomSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            mBloomSampler->addressModeU = mBloomSampler->addressModeV = mBloomSampler->addressModeW
                = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            mBloomSampler->anisotropyEnable = VK_FALSE;
            mBloomSampler->maxLod = 0.f;
            mBloomLayout = vsg::PipelineLayout::create(
                vsg::DescriptorSetLayouts{ vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
                    { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                    { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                    { 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } }) },
                // Not used by the shaders, in case VSG pushes the view matrices with this layout
                vsg::PushConstantRanges{ { VK_SHADER_STAGE_COMPUTE_BIT, 0, 128 } });
            auto downStage = [](bool prefilter) {
                auto stage
                    = vsg::ShaderStage::create(VK_SHADER_STAGE_COMPUTE_BIT, "main", std::string(sBloomDownShader));
                stage->specializationConstants = { { 0, vsg::Value<VkBool32>::create(prefilter ? VK_TRUE : VK_FALSE) } };
                return stage;
            };
            mBloomPrefilter = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(mBloomLayout, downStage(true)));
            mBloomDown = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(mBloomLayout, downStage(false)));
            mBloomUp = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(mBloomLayout,
                vsg::ShaderStage::create(VK_SHADER_STAGE_COMPUTE_BIT, "main", std::string(sBloomUpShader))));
            mBloomParams = vsg::vec4Value::create(vsg::vec4(0.8f, 0.2f, 1.f, 0.f));
            mBloomParams->properties.dataVariance = vsg::DYNAMIC_DATA;
            mBloomParamsDescriptor
                = vsg::DescriptorBuffer::create(mBloomParams, 2, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);

            mTonemapLayout = vsg::PipelineLayout::create(
                vsg::DescriptorSetLayouts{ vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
                    { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                    { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                    { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                    { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                    { 4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } }) },
                vsg::PushConstantRanges{ { VK_SHADER_STAGE_COMPUTE_BIT, 0, 128 } });
            mTonemapPipeline = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(
                mTonemapLayout, vsgUtil::readShader("postprocess/tonemap.comp", shaderOptions)));
            mTonemapPass = vsg::Group::create();
        }
        mRenderScale = std::clamp(Settings::Manager::getFloat("render scale", "Video"), 0.5f, 1.f);
        if (upscaling())
            createUpscalePipeline();
        createChain();

        setExtents(extent);
        createTargets();
    }

    PostProcessor::~PostProcessor() {}

    void PostProcessor::setExtents(const VkExtent2D& window)
    {
        mWindowExtent = window;
        auto scaled = [this](uint32_t size) {
            return std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(size) * mRenderScale)));
        };
        mExtent = { scaled(window.width), scaled(window.height) };
    }

    void PostProcessor::createChain()
    {
        mChainPass->children.clear();
        mChain.reset();

        // Names of shaders/<name>.omwfx separated by commas, the same as in OpenMW
        std::vector<std::string> names;
        {
            std::stringstream chain(Settings::Manager::getString("chain", "Post Processing"));
            for (std::string name; std::getline(chain, name, ',');)
            {
                const auto first = name.find_first_not_of(" \t");
                const auto last = name.find_last_not_of(" \t");
                if (first != std::string::npos)
                    names.push_back(name.substr(first, last - first + 1));
            }
        }
        // With HDR the chain is needed even without effects, it measures the average brightness
        if (names.empty() && !mHdr)
        {
            assembleChainPass();
            return;
        }

        fx::BuildOptions options;
        options.radialFog = Settings::Manager::getBool("radial fog", "Shaders");
        // Light attenuation for omw_GetPointLightAttenuation, the same as in the world
        auto& attenuation = options.lightAttenuation;
        attenuation.useConstant = Fallback::Map::getBool("LightAttenuation_UseConstant");
        attenuation.constantValue = Fallback::Map::getFloat("LightAttenuation_ConstantValue");
        attenuation.useLinear = Fallback::Map::getBool("LightAttenuation_UseLinear");
        attenuation.linearMethod = Fallback::Map::getInt("LightAttenuation_LinearMethod");
        attenuation.linearValue = Fallback::Map::getFloat("LightAttenuation_LinearValue");
        attenuation.linearRadiusMult = Fallback::Map::getFloat("LightAttenuation_LinearRadiusMult");
        attenuation.useQuadratic = Fallback::Map::getBool("LightAttenuation_UseQuadratic");
        attenuation.quadraticMethod = Fallback::Map::getInt("LightAttenuation_QuadraticMethod");
        attenuation.quadraticValue = Fallback::Map::getFloat("LightAttenuation_QuadraticValue");
        attenuation.quadraticRadiusMult = Fallback::Map::getFloat("LightAttenuation_QuadraticRadiusMult");
        // Two vec4 per light
        if (mSceneLights && mSceneLights->data)
            options.maxPointLights = static_cast<uint32_t>(mSceneLights->data->valueCount() / 2);
        mChain = std::make_unique<PostChain>(
            mContext, mVFS, mImageOptions, names, options, mSceneLights, mShadowMap, mHdr);
        if (mChain->empty() && !mHdr)
            mChain.reset();
        else
            mChain->setTimer(mTimer.get(), 3);
        assembleChainPass();
    }

    void PostProcessor::assembleChainPass()
    {
        mChainPass->children.clear();
        // Only needed by effects that jitter the frame (TAA)
        mMotionActive = mChain && mChain->usesJitter();
        if (mMotionActive && mMotionPass)
            mChainPass->children.push_back(mMotionPass);
        if (mChain)
            mChainPass->children.push_back(mChain->node());
        if (mHdr)
        {
            mChainPass->children.push_back(mBloomPass);
            mChainPass->children.push_back(mTonemapPass);
        }
        if (upscaling())
        {
            mChainPass->children.push_back(mUpscalePass);
            mChainPass->children.push_back(mTimerUpscale);
        }
    }

    // Calculates where every point of the frame was in the last one: by the last camera for things that stand
    // still, by the last matrix of the object or of its part for those that move. The matrices are multiplied here
    // in double precision, so the big world coordinates cancel out before the shader gets them.
    void PostProcessor::updateMotion(const PostFrameData& data)
    {
        const double jitterX = 2.0 * data.jitter.x;
        const double jitterY = 2.0 * data.jitter.y;

        // The projection has the TAA offset, the place in the last frame is calculated without it
        const vsg::dmat4 jittered = data.projection;
        vsg::dmat4 plain = jittered;
        for (int column = 0; column < 4; ++column)
        {
            plain[column][0] -= jitterX * plain[column][3];
            plain[column][1] -= jitterY * plain[column][3];
        }
        if (!mHavePrev || vsg::length(data.eyePos - mPrevEye) > 1000.f)
            mPrevView = data.view;
        const vsg::dmat4 toWorld = vsg::inverse(jittered * data.view); // from a point of the frame to the world
        const vsg::dmat4 reproject = plain * mPrevView * toWorld;
        auto& params = *mMotionParams;
        for (int column = 0; column < 4; ++column)
            params[column] = vsg::vec4(reproject[column]);
        params[4] = vsg::vec4(static_cast<float>(jitterX), static_cast<float>(jitterY),
            static_cast<float>(mExtent.width), static_cast<float>(mExtent.height));
        mMotionParams->dirty();

        {
            auto& objects = *mMotionObjects;
            auto& parts = *mMotionParts;
            const vsg::dmat4 viewProjection = jittered * data.view;
            const double width = static_cast<double>(mExtent.width);
            const double height = static_cast<double>(mExtent.height);
            uint32_t count = 0;
            size_t partCount = 0;
            for (const MovingObject& object : data.movingObjects)
            {
                if (count >= sMaxMovingObjects)
                    break;
                double minX = width, minY = height, maxX = 0.0, maxY = 0.0;
                bool behind = false;
                for (int corner = 0; corner < 8 && !behind; ++corner)
                {
                    const vsg::dvec4 local((corner & 1) ? object.boxMax.x : object.boxMin.x,
                        (corner & 2) ? object.boxMax.y : object.boxMin.y, (corner & 4) ? object.boxMax.z : object.boxMin.z,
                        1.0);
                    const vsg::dvec4 clip = viewProjection * object.current * local;
                    if (clip.w <= 1e-6)
                    {
                        behind = true; // a corner is behind the camera, use the whole screen
                        break;
                    }
                    const double x = (clip.x / clip.w * 0.5 + 0.5) * width;
                    const double y = (clip.y / clip.w * 0.5 + 0.5) * height;
                    minX = std::min(minX, x);
                    minY = std::min(minY, y);
                    maxX = std::max(maxX, x);
                    maxY = std::max(maxY, y);
                }
                if (behind)
                {
                    minX = minY = 0.0;
                    maxX = width;
                    maxY = height;
                }
                if (maxX < 0.0 || maxY < 0.0 || minX > width || minY > height)
                    continue;

                const vsg::dmat4 inverseCurrent = vsg::inverse(object.current);
                const vsg::dmat4 toLocal = inverseCurrent * toWorld;
                const vsg::dmat4 objectReproject = plain * mPrevView * object.previous * inverseCurrent * toWorld;
                const size_t base = 1 + static_cast<size_t>(count) * sMotionObjectSize;
                for (int column = 0; column < 4; ++column)
                {
                    objects[base + column] = vsg::vec4(toLocal[column]);
                    objects[base + 4 + column] = vsg::vec4(objectReproject[column]);
                }
                objects[base + 8] = vsg::vec4(object.boxMin.x, object.boxMin.y, object.boxMin.z, 0.f);
                objects[base + 9] = vsg::vec4(object.boxMax.x, object.boxMax.y, object.boxMax.z, 0.f);
                objects[base + 10] = vsg::vec4(static_cast<float>(minX - 1.0), static_cast<float>(minY - 1.0),
                    static_cast<float>(maxX + 1.0), static_cast<float>(maxY + 1.0));

                const size_t firstPart = partCount;
                for (const MovingPart& part : object.parts)
                {
                    if (partCount >= sMaxMovingParts)
                        break;
                    const vsg::dmat4 inversePart = vsg::inverse(part.current);
                    const vsg::dmat4 partToLocal = inversePart * toWorld;
                    const vsg::dmat4 partReproject = plain * mPrevView * part.previous * inversePart * toWorld;
                    const size_t partBase = partCount * sMotionPartSize;
                    for (int column = 0; column < 4; ++column)
                    {
                        parts[partBase + column] = vsg::vec4(partToLocal[column]);
                        parts[partBase + 4 + column] = vsg::vec4(partReproject[column]);
                    }
                    parts[partBase + 8] = part.sphere;
                    ++partCount;
                }
                objects[base + 11] = vsg::vec4(
                    static_cast<float>(firstPart), static_cast<float>(partCount - firstPart), 0.f, 0.f);
                ++count;
            }
            objects[0] = vsg::vec4(static_cast<float>(count), 0.f, 0.f, 0.f);
            mMotionObjects->dirty();
            if (partCount > 0)
                mMotionParts->dirty(); // the shader doesn't read them if there are none
        }

        mPrevView = data.view;
        mPrevEye = data.eyePos;
        mHavePrev = true;
    }

    void PostProcessor::reloadChain()
    {
        // The frames in flight still use the old chain
        vkDeviceWaitIdle(mContext->device->vk());
        createChain();
        createOutputSets();
    }

    void PostProcessor::setNormalsSupported(bool supported)
    {
        sNormalsSupported = supported && !Misc::isSwitchedOff("normals");
    }

    bool PostProcessor::normalsWanted() const
    {
        return sNormalsSupported && mChain && mChain->usesNormals();
    }

    void PostProcessor::setDrawsNormals(bool enabled)
    {
        if (enabled == mDrawsNormals)
            return;
        // The frames in flight still use the old images
        vkDeviceWaitIdle(mContext->device->vk());
        mDrawsNormals = enabled;
        mRenderPass = createScenePass(mContext->device, mSamples, Render::sceneColorFormat, enabled);
        createTargets();
    }

    void PostProcessor::createTargets()
    {
        const VkExtent2D extent = mExtent;
        const VkFormat colorFormat = Render::sceneColorFormat;
        const VkFormat depthFormat = Render::compatibleDepthFormat;
        auto view = [this](vsg::ref_ptr<vsg::Image> image) {
            return vsg::createImageView(*mContext, image, vsg::computeAspectFlagsForFormat(image->format));
        };
        vsg::ImageViews attachments;
        if (mSamples == VK_SAMPLE_COUNT_1_BIT)
        {
            mColor = view(vsgUtil::createImage(
                colorFormat, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
            mDepth = view(vsgUtil::createImage(
                depthFormat, extent, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
            attachments = { mColor, mDepth };
        }
        else
        {
            auto multisampleColor
                = view(vsgUtil::createImage(colorFormat, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, mSamples));
            mColor = view(vsgUtil::createImage(
                colorFormat, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
            auto multisampleDepth
                = view(vsgUtil::createImage(depthFormat, extent, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, mSamples));
            mDepth = view(vsgUtil::createImage(
                depthFormat, extent, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
            attachments = { multisampleColor, mColor, multisampleDepth, mDepth };
        }
        if (const auto& windowGraph = mSceneTarget->windowGraph)
        {
            windowGraph->attachments = attachments;
            windowGraph->framebuffers.clear();
        }
        // See createScenePass
        mNormals = {};
        if (mDrawsNormals)
        {
            if (mSamples != VK_SAMPLE_COUNT_1_BIT)
                attachments.push_back(view(
                    vsgUtil::createImage(sNormalsFormat, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, mSamples)));
            mNormals = view(vsgUtil::createImage(
                sNormalsFormat, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
            attachments.push_back(mNormals);
        }
        mSceneGraph->framebuffer = vsg::Framebuffer::create(mRenderPass, attachments, extent.width, extent.height, 1);
        mSceneGraph->renderArea = { { 0, 0 }, extent };
        applyClearValues();

        // Make the resolved images readable for the shaders
        const VkImageSubresourceRange colorRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        const VkImageSubresourceRange depthRange{ VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        auto colorToRead = [&colorRange](vsg::ref_ptr<vsg::ImageView> color) {
            return vsg::ImageMemoryBarrier::create(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, color->image, colorRange);
        };
        // The resolve writes depth in the color output stage, without MSAA it's written in the depth test stages
        auto depthToRead = vsg::ImageMemoryBarrier::create(
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, mDepth->image, depthRange);
        auto afterScene = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, colorToRead(mColor), depthToRead);
        if (mNormals)
            afterScene->add(colorToRead(mNormals));
        mScenePass->children[2] = afterScene;

        createMotionPass();
        createBloom();
        if (mHdr)
            mMapped = vsg::createImageView(*mContext,
                vsgUtil::createImage(VK_FORMAT_R16G16B16A16_SFLOAT, extent,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT),
                VK_IMAGE_ASPECT_COLOR_BIT);
        mEnlarged = {};
        if (upscaling())
            mEnlarged = vsg::createImageView(*mContext,
                vsgUtil::createImage(mHdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM, mWindowExtent,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT),
                VK_IMAGE_ASPECT_COLOR_BIT);
        createOutputSets();
    }

    vsg::ref_ptr<vsg::DescriptorSet> PostProcessor::createMotionSet()
    {
        return vsg::DescriptorSet::create(mMotionLayout->setLayouts[0],
            vsg::Descriptors{ vsg::DescriptorImage::create(vsg::ImageInfo::create(mSampler, mDepth,
                                                               VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL),
                                  0, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER),
                vsg::DescriptorImage::create(
                    vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), mMotion, VK_IMAGE_LAYOUT_GENERAL), 1, 0,
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                mMotionParamsDescriptor, mMotionObjectsDescriptor, mMotionPartsDescriptor });
    }

    // Order: barrier, motionvectors.comp, barrier. The depth stays in the layout the effects read it with.
    void PostProcessor::createMotionPass()
    {
        mMotion = vsg::createImageView(*mContext,
            vsgUtil::createImage(VK_FORMAT_R32G32_SFLOAT, mExtent, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT),
            VK_IMAGE_ASPECT_COLOR_BIT);
        auto set = createMotionSet();

        const VkImageSubresourceRange colorRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        auto beforeMotion = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT),
            vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                mMotion->image, colorRange));
        auto afterMotion = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, mMotion->image, colorRange));

        auto commands = vsg::Commands::create();
        commands->children = { beforeMotion, mMotionPipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, mMotionLayout, 0, set),
            vsg::Dispatch::create((mExtent.width + 7) / 8, (mExtent.height + 7) / 8, 1), afterMotion };
        // one timer mark for the lifetime of the pass
        auto mark = mMotionPass->children.size() == 2 ? mMotionPass->children[1] : timerMark("motion");
        mMotionPass->children = { commands, mark };
    }

    void PostProcessor::createOutputSets()
    {
        // All sets are made in advance, update() only switches them
        mOutputSets.clear();
        mUpscaleCommands.clear();
        mTonemapCommands.clear();
        if (mChain)
        {
            mChain->setMotion(mMotionActive ? mMotion : vsg::ref_ptr<vsg::ImageView>());
            // Before the output sets, because it creates the image with the average brightness anew
            mChain->setInputs(mColor, mDepth, mNormals, mExtent);
        }
        std::vector<vsg::ref_ptr<vsg::ImageView>> images{ mColor };
        if (mChain)
            for (const auto& image : mChain->outputs())
                images.push_back(image);
        for (const auto& image : images)
        {
            if (mOutputSets.count(image.get()))
                continue;
            mOutputSets[image.get()] = outputSet(image);
            if (mHdr)
                mTonemapCommands[image.get()] = createTonemapCommands(image);
            else if (upscaling())
                mUpscaleCommands[image.get()] = createUpscaleCommands(image);
        }
        if (mHdr)
        {
            mOutputSets[mMapped.get()] = outputSet(mMapped);
            if (upscaling())
                mUpscaleCommands[mMapped.get()] = createUpscaleCommands(mMapped);
        }
        if (upscaling())
            mOutputSets[mEnlarged.get()] = outputSet(mEnlarged);
        mOutputImage = mColor.get();
        selectOutput();
        selectTarget();
        updateAutoExposureFlag();
        // One for every image that can be shown
        mBloomCommands.clear();
        if (!mBloomLevels.empty())
        {
            mBloomCommands[mColor.get()] = createBloomCommands(mColor);
            if (mChain)
                for (const auto& image : mChain->outputs())
                    if (!mBloomCommands.count(image.get()))
                        mBloomCommands[image.get()] = createBloomCommands(image);
        }
        selectBloom();
    }

    void PostProcessor::createBloom()
    {
        mBloomCommands.clear();
        mBloomLevels.clear();
        mBloomDownSets.clear();
        mBloomUpSets.clear();
        mBloomIdle = nullptr;
        if (!mHdr || !mBloomLayout)
            return;
        // Half of the screen, a quarter and so on
        VkExtent2D size{ std::max(1u, mExtent.width / 2), std::max(1u, mExtent.height / 2) };
        for (int i = 0; i < sBloomLevels; ++i)
        {
            mBloomLevels.push_back(vsg::createImageView(*mContext,
                vsgUtil::createImage(
                    VK_FORMAT_R16G16B16A16_SFLOAT, size, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT),
                VK_IMAGE_ASPECT_COLOR_BIT));
            size = { std::max(1u, size.width / 2), std::max(1u, size.height / 2) };
        }
        auto sampled = [this](vsg::ref_ptr<vsg::ImageView> view) {
            return vsg::DescriptorImage::create(vsg::ImageInfo::create(mBloomSampler, view, VK_IMAGE_LAYOUT_GENERAL), 0,
                0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        };
        auto storage = [](vsg::ref_ptr<vsg::ImageView> view) {
            return vsg::DescriptorImage::create(
                vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), view, VK_IMAGE_LAYOUT_GENERAL), 1, 0,
                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        };
        for (int i = 1; i < sBloomLevels; ++i)
            mBloomDownSets.push_back(vsg::DescriptorSet::create(mBloomLayout->setLayouts[0],
                vsg::Descriptors{ sampled(mBloomLevels[i - 1]), storage(mBloomLevels[i]), mBloomParamsDescriptor }));
        for (int i = 0; i + 1 < sBloomLevels; ++i)
            mBloomUpSets.push_back(vsg::DescriptorSet::create(mBloomLayout->setLayouts[0],
                vsg::Descriptors{ sampled(mBloomLevels[i + 1]), storage(mBloomLevels[i]), mBloomParamsDescriptor }));
        // Bloom is off. The output doesn't read the first level then, but its set still expects this layout.
        auto idle = vsg::PipelineBarrier::create(
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0);
        const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        for (const auto& level : mBloomLevels)
            idle->imageMemoryBarriers.push_back(vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, level->image, range));
        mBloomIdle = idle;
    }

    // Bright parts into the first level, down to the last one, then back up
    vsg::ref_ptr<vsg::Commands> PostProcessor::createBloomCommands(vsg::ref_ptr<vsg::ImageView> source)
    {
        auto first = vsg::DescriptorSet::create(mBloomLayout->setLayouts[0],
            vsg::Descriptors{ vsg::DescriptorImage::create(
                                  vsg::ImageInfo::create(mBloomSampler, source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                                  0, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER),
                vsg::DescriptorImage::create(
                    vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), mBloomLevels[0], VK_IMAGE_LAYOUT_GENERAL), 1, 0,
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                mBloomParamsDescriptor });

        const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        auto begin = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0);
        begin->memoryBarriers.push_back(vsg::MemoryBarrier::create(
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT));
        for (const auto& level : mBloomLevels)
            begin->imageMemoryBarriers.push_back(vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, level->image, range));
        auto between = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT));
        auto end = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT));

        auto dispatch = [this](int level) {
            const VkExtent3D& size = mBloomLevels[static_cast<size_t>(level)]->image->extent;
            return vsg::Dispatch::create((size.width + 7) / 8, (size.height + 7) / 8, 1);
        };
        auto bind = [this](vsg::ref_ptr<vsg::DescriptorSet> set) {
            return vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, mBloomLayout, 0, set);
        };

        auto commands = vsg::Commands::create();
        commands->children = { begin, mBloomPrefilter, bind(first), dispatch(0) };
        for (int i = 1; i < sBloomLevels; ++i)
        {
            commands->children.push_back(between);
            commands->children.push_back(mBloomDown);
            commands->children.push_back(bind(mBloomDownSets[static_cast<size_t>(i - 1)]));
            commands->children.push_back(dispatch(i));
        }
        for (int i = sBloomLevels - 2; i >= 0; --i)
        {
            commands->children.push_back(between);
            commands->children.push_back(mBloomUp);
            commands->children.push_back(bind(mBloomUpSets[static_cast<size_t>(i)]));
            commands->children.push_back(dispatch(i));
        }
        commands->children.push_back(end);
        return commands;
    }

    void PostProcessor::createUpscalePipeline()
    {
        auto setLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } });
        // Not used by the shader, in case VSG pushes the view matrices with this layout
        mUpscaleLayout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ setLayout },
            vsg::PushConstantRanges{ { VK_SHADER_STAGE_COMPUTE_BIT, 0, 128 } });
        auto stage = vsgUtil::readShader("postprocess/upscale.comp", mShaderOptions);
        if (mHdr)
        {
            stage->module->hints = vsg::ShaderCompileSettings::create();
            stage->module->hints->defines.insert("HDR");
        }
        mUpscalePipeline = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(mUpscaleLayout, stage));
        mUpscalePass = vsg::Group::create();
        mTimerUpscale = timerMark("upscale");
    }

    vsg::ref_ptr<vsg::Commands> PostProcessor::createUpscaleCommands(vsg::ref_ptr<vsg::ImageView> source)
    {
        const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        auto before = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                mEnlarged->image, range));
        auto after = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, mEnlarged->image, range));
        auto set = vsg::DescriptorSet::create(mUpscaleLayout->setLayouts[0],
            vsg::Descriptors{ vsg::DescriptorImage::create(
                                  vsg::ImageInfo::create(mSampler, source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), 0,
                                  0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER),
                vsg::DescriptorImage::create(
                    vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), mEnlarged, VK_IMAGE_LAYOUT_GENERAL), 1, 0,
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) });

        auto commands = vsg::Commands::create();
        commands->children = { before, mUpscalePipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, mUpscaleLayout, 0, set),
            vsg::Dispatch::create((mWindowExtent.width + 7) / 8, (mWindowExtent.height + 7) / 8, 1), after };
        return commands;
    }

    vsg::ref_ptr<vsg::Commands> PostProcessor::createTonemapCommands(vsg::ref_ptr<vsg::ImageView> source)
    {
        const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        auto before = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                mMapped->image, range));
        auto after = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::ImageMemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, mMapped->image, range));
        auto descriptors = outputDescriptors(source);
        descriptors.push_back(vsg::DescriptorImage::create(
            vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), mMapped, VK_IMAGE_LAYOUT_GENERAL), 4, 0,
            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE));

        auto commands = vsg::Commands::create();
        commands->children = { before, mTonemapPipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, mTonemapLayout, 0, descriptors),
            vsg::Dispatch::create((mExtent.width + 7) / 8, (mExtent.height + 7) / 8, 1), after };
        return commands;
    }

    void PostProcessor::setWindowGraph(vsg::ref_ptr<vsg::RenderGraph> windowGraph, VkImageLayout presentLayout)
    {
        mOutputPass = OutputPass::create();
        mOutputPass->scene = mSceneTarget;
        mOutputPass->children = { windowGraph };
        if (mHdr || !windowGraph->window || windowGraph->window->surfaceFormat().format != Render::sceneColorFormat)
            return;

        auto graph = WindowSceneGraph::create();
        graph->window = windowGraph->window;
        graph->renderPass = createScenePass(mContext->device, mSamples, Render::sceneColorFormat, false, presentLayout,
            VK_ATTACHMENT_STORE_OP_DONT_CARE);
        graph->windowResizeHandler = nullptr;
        graph->viewportStateHint = mSceneGraph->viewportStateHint;
        graph->children = mSceneGraph->children;
        graph->sceneGraph = mSceneGraph;
        graph->attachments = mSceneGraph->framebuffer->getAttachments();
        graph->windowAttachment = mSamples == VK_SAMPLE_COUNT_1_BIT ? 0 : 1;
        auto pass = vsg::Group::create();
        pass->children = { mScenePass->children[0], graph };
        mSceneTarget->windowGraph = graph;
        mSceneTarget->addChild(pass);
        selectTarget();
    }

    void PostProcessor::setSplit(std::shared_ptr<const Render::SplitRenderGraph::Split> split)
    {
        mSceneGraph->split = split;
        if (mSceneTarget->windowGraph)
            mSceneTarget->windowGraph->split = split;
    }

    void PostProcessor::setOcclusionTest(std::shared_ptr<Render::OcclusionTest> test)
    {
        mSceneGraph->occlusion = test;
        if (mSceneTarget->windowGraph)
            mSceneTarget->windowGraph->occlusion = test;
    }

    vsg::ref_ptr<vsg::Node> PostProcessor::scenePass() const
    {
        return mSceneTarget;
    }

    vsg::ref_ptr<vsg::Node> PostProcessor::outputPass() const
    {
        return mOutputPass;
    }

    void PostProcessor::selectTarget()
    {
        const auto& params = (*mGammaContrast)[0];
        mSceneTarget->onlyCopied
            = !mHdr && !mChain && !upscaling() && params.x == 1.f && params.y == 1.f && params.z <= 0.f;
    }

    // What has to be done to the image before the output pass, and which one the window shows then
    void PostProcessor::selectOutput()
    {
        const bool mapped = tonemapFirst();
        const vsg::ImageView* image = mOutputImage;
        if (mapped)
        {
            mTonemapPass->children = { mTonemapCommands[image] };
            image = mMapped.get();
        }
        else if (mTonemapPass)
            mTonemapPass->children.clear();
        if (upscaling())
        {
            mUpscalePass->children = { mUpscaleCommands[image] };
            image = mEnlarged.get();
        }
        mOutputCommands->children[1] = mOutputSets[image];
        auto& params = (*mGammaContrast)[0];
        const float flag = mapped ? 1.f : 0.f;
        if (params.w == flag)
            return;
        params.w = flag;
        mGammaContrast->dirty();
    }

    void PostProcessor::selectBloom()
    {
        if (!mBloomPass)
            return;
        vsg::ref_ptr<vsg::Commands> commands;
        if (mHdr && mBloomWanted && mBloomIntensity > 0.f)
            if (auto found = mBloomCommands.find(mOutputImage); found != mBloomCommands.end())
                commands = found->second;
        if (commands)
            mBloomPass->children = { commands };
        else if (mBloomIdle && !mBloomLevels.empty())
            mBloomPass->children = { mBloomIdle };
        else
            mBloomPass->children.clear();
        // z is the strength per level, w turns the bloom on
        auto& range = (*mGammaContrast)[2];
        const float strength = commands ? mBloomIntensity / static_cast<float>(sBloomLevels) : 0.f;
        const float on = commands ? 1.f : 0.f;
        if (range.z == strength && range.w == on)
            return;
        range.z = strength;
        range.w = on;
        mGammaContrast->dirty();
    }

    void PostProcessor::setBloom(bool enabled, float intensity, float threshold, float radius)
    {
        mBloomWanted = enabled;
        mBloomIntensity = std::clamp(intensity, 0.f, 4.f);
        if (mBloomParams)
        {
            const float limit = std::max(threshold, 0.f);
            mBloomParams->value() = vsg::vec4(limit, std::max(0.05f, limit * 0.5f), std::clamp(radius, 0.25f, 4.f), 0.f);
            mBloomParams->dirty();
        }
        selectBloom();
    }

    // Only works if the chain measures the average brightness
    void PostProcessor::updateAutoExposureFlag()
    {
        const float on = (mHdr && mAutoExposureWanted && mChain && mChain->eyeAdaptation()) ? 1.f : 0.f;
        auto& params = (*mGammaContrast)[1];
        if (params.z == on)
            return;
        params.z = on;
        mGammaContrast->dirty();
    }

    void PostProcessor::setTonemap(float exposureEv, int tonemapper, bool autoExposure, float autoMinEv, float autoMaxEv)
    {
        mAutoExposureWanted = autoExposure;
        auto& params = (*mGammaContrast)[1];
        params.x = std::exp2(std::clamp(exposureEv, -8.f, 8.f));
        params.y = static_cast<float>(std::clamp(tonemapper, 0, 4));
        params.z = (mHdr && autoExposure && mChain && mChain->eyeAdaptation()) ? 1.f : 0.f;
        params.w = mHdr ? 1.f : 0.f;
        auto& range = (*mGammaContrast)[2];
        const float low = std::clamp(std::min(autoMinEv, autoMaxEv), -8.f, 8.f);
        const float high = std::clamp(std::max(autoMinEv, autoMaxEv), -8.f, 8.f);
        range.x = std::exp2(low);
        range.y = std::exp2(high);
        mGammaContrast->dirty();
    }

    // See tonemap.glsl
    vsg::Descriptors PostProcessor::outputDescriptors(vsg::ref_ptr<vsg::ImageView> image)
    {
        auto descriptor = vsg::DescriptorImage::create(
            vsg::ImageInfo::create(mSampler, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), 0, 0,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        // Without it any image will do, the shader doesn't read it
        vsg::ref_ptr<vsg::ImageInfo> adaptation = mChain ? mChain->eyeAdaptation() : vsg::ref_ptr<vsg::ImageInfo>();
        if (!adaptation)
            adaptation = vsg::ImageInfo::create(mSampler, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        auto adaptationDescriptor
            = vsg::DescriptorImage::create(adaptation, 2, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        // The same for the bloom
        auto bloom = !mBloomLevels.empty()
            ? vsg::ImageInfo::create(mBloomSampler, mBloomLevels[0], VK_IMAGE_LAYOUT_GENERAL)
            : vsg::ImageInfo::create(mSampler, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        auto bloomDescriptor = vsg::DescriptorImage::create(bloom, 3, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        return { descriptor, mGammaContrastDescriptor, adaptationDescriptor, bloomDescriptor };
    }

    vsg::ref_ptr<vsg::BindDescriptorSet> PostProcessor::outputSet(vsg::ref_ptr<vsg::ImageView> image)
    {
        return vsg::BindDescriptorSet::create(
            VK_PIPELINE_BIND_POINT_GRAPHICS, mPipelineLayout, 0, outputDescriptors(image));
    }

    void PostProcessor::setGammaContrast(float gamma, float contrast)
    {
        auto& value = (*mGammaContrast)[0];
        if ((value.x == gamma && value.y == contrast) || !isAcceptedByWindows(gamma, contrast))
            return;
        value.x = gamma;
        value.y = contrast;
        mGammaContrast->dirty();
    }

    void PostProcessor::setSharpness(float sharpness)
    {
        auto& value = (*mGammaContrast)[0];
        if (value.z == sharpness)
            return;
        value.z = sharpness;
        mGammaContrast->dirty();
        selectOutput();
    }

    void PostProcessor::update(const PostFrameData& data)
    {
        if (mTimer)
        {
            // The previous frame has been recorded by now
            mTimer->report();
            mTimer->newFrame();
        }
        selectTarget();
        if (mMotionActive)
            updateMotion(data);
        if (!mChain)
            return;
        auto image = mChain->update(data);
        if (!image || image.get() == mOutputImage)
            return;
        if (!mOutputSets.count(image.get()))
            return;
        mOutputImage = image.get();
        selectOutput();
        selectBloom();
    }

    vsg::ref_ptr<vsg::Node> PostProcessor::timerMark(const std::string& label)
    {
        if (mTimer)
        {
            if (auto mark = mTimer->extraMark(label))
                return mark;
        }
        return vsg::Group::create();
    }

    bool PostProcessor::hasEffects() const
    {
        return mChain && !mChain->empty();
    }

    bool PostProcessor::effectsActive() const
    {
        return mChain && mChain->active();
    }

    bool PostProcessor::sunglareDisabled() const
    {
        return mChain && mChain->sunglareDisabled();
    }

    bool PostProcessor::jitterWanted() const
    {
        return mChain && mChain->jitterWanted();
    }

    bool PostProcessor::shadowWanted() const
    {
        return mChain && mChain->usesShadowMap();
    }

    void PostProcessor::compileOutput(vsg::Window& window)
    {
        if (!mCompile)
        {
            mCompile = vsg::CompileTraversal::create(window);
            for (auto& context : mCompile->contexts)
            {
                if (!context->descriptorPools)
                    context->descriptorPools = vsg::DescriptorPools::create(context->device);
            }
        }
        mOutput->accept(*mCompile);
        for (auto& [image, set] : mOutputSets)
            set->accept(*mCompile);
        if (mChain)
            mChain->compile(*mCompile);
        if (mMotionPass)
            mMotionPass->accept(*mCompile);
        for (auto& [image, commands] : mBloomCommands)
            commands->accept(*mCompile);
        if (mBloomIdle)
            mBloomIdle->accept(*mCompile);
        for (auto& [image, commands] : mTonemapCommands)
            commands->accept(*mCompile);
        for (auto& [image, commands] : mUpscaleCommands)
            commands->accept(*mCompile);
        // The buffers with the data of the effects change every frame, so they go to the transfer task of the
        // device. Images are copied below.
        if (auto transferTask = mContext->device->transferTask.ref_ptr())
        {
            for (auto& context : mCompile->contexts)
            {
                if (context->transferTask || context->bufferInfosToCopy.empty())
                    continue;
                transferTask->assign(context->bufferInfosToCopy);
                context->bufferInfosToCopy.clear();
            }
        }
        if (mCompile->record())
            mCompile->waitForCompletion();
    }

    bool PostProcessor::resize(const VkExtent2D& extent)
    {
        if (extent.width == mWindowExtent.width && extent.height == mWindowExtent.height)
            return false;
        // The frames in flight still use the old images
        vkDeviceWaitIdle(mContext->device->vk());
        setExtents(extent);
        mOutputCamera->viewportState->set(0, 0, extent.width, extent.height);
        createTargets();
        return true;
    }

    bool PostProcessor::setRenderScale(float scale)
    {
        scale = std::clamp(scale, 0.5f, 1.f);
        if (scale == mRenderScale)
            return false;
        vkDeviceWaitIdle(mContext->device->vk());
        mRenderScale = scale;
        if (upscaling() && !mUpscalePipeline)
            createUpscalePipeline();
        assembleChainPass();
        setExtents(mWindowExtent);
        createTargets();
        return true;
    }

    void PostProcessor::setClearColor(const VkClearColorValue& color)
    {
        mClearColor = color;
        applyClearValues();
    }

    // RenderGraph::setClearValues recognizes depth by the final layout, which depends on how the pass ends. The
    // format is safer.
    void PostProcessor::applyClearValues()
    {
        const auto& attachments = mRenderPass->attachments;
        mSceneGraph->clearValues.resize(attachments.size());
        for (size_t i = 0; i < attachments.size(); ++i)
        {
            if (attachments[i].format == Render::compatibleDepthFormat)
                mSceneGraph->clearValues[i].depthStencil = { Render::farDepth, 0 };
            else if (attachments[i].format == sNormalsFormat)
                mSceneGraph->clearValues[i].color = { { 0.5f, 0.5f, 1.f, 1.f } }; // the sky faces the camera
            else
                mSceneGraph->clearValues[i].color = mClearColor;
        }
    }
}
