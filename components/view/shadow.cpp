#include "shadow.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/ViewDependentState.h>
#include <vsg/vk/Context.h>

#include <components/pipeline/viewbindings.hpp>
#include <components/pipeline/viewdata.hpp>
#include <components/render/depth.hpp>
#include <components/vsgutil/image.hpp>
#include <components/vsgutil/setviewportstate.hpp>

namespace
{
#include <files/shaders/lib/view/cascades.glsl>

    // constant_id in the shaders
    constexpr uint32_t sAlphaTestModeConstant = 1;
    constexpr uint32_t sDepthPassConstant = 22;

    // Objects smaller than this many texels are left out
    constexpr float sSmallestCaster = 1.5f;

    // The nearest map is drawn in every frame, the next one in every second and the others in every fourth. Only one of
    // the far maps has its turn in a frame.
    constexpr uint32_t sPeriod[] = { 1, 2, 4, 4 };
    // At high frame rates they are drawn less often, and at low ones more often
    constexpr std::chrono::milliseconds sMinAge[] = { std::chrono::milliseconds(0), std::chrono::milliseconds(12),
        std::chrono::milliseconds(26), std::chrono::milliseconds(26) };
    constexpr auto sMaxAge = std::chrono::milliseconds(50);
    // How far the camera can turn, in degrees, and move, as a part of the radius, before a map has to be drawn again
    constexpr double sTurnMargin[] = { 0.0, 10.0, 20.0, 20.0 };
    constexpr double sMoveMargin = 0.05;
    // How far a map reaches towards the sun and away from it, as a multiple of the radius. The light comes at an angle, so
    // the square contains things that are farther away than its sides. The depth has 16 bits: one step is a fifth of a
    // texel if the map has 4096 of them.
    constexpr double sDepthRadius = 3.0;
    // The filters read a few texels around a position, and the first person hands have an angle of view of their own
    constexpr double sTexelMargin = 8.0;
    constexpr double sNearMargin = 128.0;

    // The sides of the view are planes through the eye with their normals pointing inwards. The edges point away from
    // the eye, edge i is between the sides i and i + 1.
    struct ViewShape
    {
        vsg::dvec3 forward;
        std::array<vsg::dvec3, 4> sides;
        std::array<vsg::dvec3, 4> edges;

        ViewShape(const vsg::LookAt& view, const vsg::dvec2& tangents, double margin)
        {
            const auto widen = [margin](double tangent) {
                return std::tan(std::min(std::atan(tangent) + vsg::radians(margin), vsg::radians(85.0)));
            };
            const double x = margin > 0.0 ? widen(tangents.x) : tangents.x;
            const double y = margin > 0.0 ? widen(tangents.y) : tangents.y;
            forward = vsg::normalize(view.center - view.eye);
            const vsg::dvec3 side = vsg::normalize(vsg::cross(forward, view.up));
            const vsg::dvec3 up = vsg::cross(side, forward);
            sides = { vsg::normalize(forward * x - side), vsg::normalize(forward * y - up),
                vsg::normalize(forward * x + side), vsg::normalize(forward * y + up) };
            edges = { forward + side * x + up * y, forward - side * x + up * y, forward - side * x - up * y,
                forward + side * x - up * y };
        }

        bool isInside(const std::array<vsg::dvec3, 4>& otherSides) const
        {
            for (const auto& side : otherSides)
                for (const auto& edge : edges)
                    if (vsg::dot(side, edge) < 0.0)
                        return false;
            return true;
        }

        // The planes around everything that can throw a shadow into the view: the view itself, stretched towards the
        // sun. Sides that face away from the sun are replaced by planes from the edges to the sun.
        void casterPlanes(
            const vsg::dvec3& eye, const vsg::dvec3& sun, double margin, std::vector<vsg::dvec4>& planes) const
        {
            const auto add = [&](const vsg::dvec3& normal) {
                planes.emplace_back(normal, margin - vsg::dot(normal, eye));
            };
            for (size_t i = 0; i < sides.size(); ++i)
            {
                const bool keep = vsg::dot(sides[i], sun) >= 0.0;
                if (keep)
                    add(sides[i]);
                if (keep == (vsg::dot(sides[(i + 1) % sides.size()], sun) >= 0.0))
                    continue;
                const vsg::dvec3 normal = vsg::cross(edges[i], sun);
                const double length = vsg::length(normal);
                if (length > 1e-6)
                    add(normal / (vsg::dot(normal, forward) < 0.0 ? -length : length));
            }
        }
    };

    vsg::ref_ptr<vsg::RenderPass> createDepthRenderPass(vsg::Device* device, VkFormat format)
    {
        auto attachment = vsg::defaultDepthAttachment(format);
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        vsg::RenderPass::Attachments attachments{ attachment };

        vsg::AttachmentReference depthReference = {};
        depthReference.attachment = 0;
        depthReference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        vsg::SubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.depthStencilAttachments = { depthReference };
        vsg::RenderPass::Subpasses subpasses = { subpass };

        // Use subpass dependencies for layout transitions
        auto dependencies = vsg::RenderPass::Dependencies{
            { VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_DEPENDENCY_BY_REGION_BIT },
            { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT }
        };
        return vsg::RenderPass::create(device, attachments, subpasses, dependencies);
    }

    int readConstant(const VkSpecializationInfo* info, uint32_t id, int defaultValue)
    {
        for (uint32_t i = 0; info && i < info->mapEntryCount; ++i)
        {
            const VkSpecializationMapEntry& entry = info->pMapEntries[i];
            if (entry.constantID != id || entry.size != sizeof(int))
                continue;
            int value = 0;
            std::memcpy(&value, static_cast<const uint8_t*>(info->pData) + entry.offset, sizeof(value));
            return value;
        }
        return defaultValue;
    }

    // Returns a copy of the constants with another one added
    const VkSpecializationInfo* addConstant(vsg::Context& context, const VkSpecializationInfo* info, uint32_t id, int value)
    {
        const uint32_t count = info ? info->mapEntryCount : 0;
        const size_t size = info ? info->dataSize : 0;
        auto entries = context.scratchMemory->allocate<VkSpecializationMapEntry>(count + 1);
        auto data = context.scratchMemory->allocate<uint8_t>(size + sizeof(value));
        if (info)
        {
            std::copy(info->pMapEntries, info->pMapEntries + count, entries);
            std::memcpy(data, info->pData, size);
        }
        entries[count] = { id, static_cast<uint32_t>(size), sizeof(value) };
        std::memcpy(data + size, &value, sizeof(value));
        auto result = context.scratchMemory->allocate<VkSpecializationInfo>(1);
        *result = { count + 1, entries, size + sizeof(value), data };
        return result;
    }

    /*
     * Turns the pipelines of the world into pipelines that only draw depth. The light isn't calculated, and solid
     * materials don't need a fragment shader at all.
     */
    class DepthPassState : public vsg::Inherit<vsg::GraphicsPipelineState, DepthPassState>
    {
    public:
        bool depthClampEnable = false;
        VkCullModeFlags cullMode = VK_CULL_MODE_NONE;

        void apply(vsg::Context& context, VkGraphicsPipelineCreateInfo& info) const override
        {
            auto& rasterState = const_cast<VkPipelineRasterizationStateCreateInfo&>(*info.pRasterizationState);
            rasterState.depthClampEnable = depthClampEnable;
            rasterState.cullMode = cullMode;
            // It keeps decals in front of the wall behind them, here it would put the wall in their shadow
            rasterState.depthBiasEnable = VK_FALSE;
            // Glows and the like don't write depth, so they have no shadow either
            const auto* depth = info.pDepthStencilState;
            const bool discard = depth && !(depth->depthTestEnable && depth->depthWriteEnable);
            if (discard)
                rasterState.rasterizerDiscardEnable = VK_TRUE;

            const auto* blendState = info.pColorBlendState;
            const bool blend
                = blendState && blendState->attachmentCount > 0 && blendState->pAttachments[0].blendEnable;
            info.pColorBlendState = nullptr; // there is no color attachment

            bool alphaTest = false;
            for (uint32_t i = 0; i < info.stageCount; ++i)
                if (info.pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT)
                    alphaTest = readConstant(info.pStages[i].pSpecializationInfo, sAlphaTestModeConstant, 0) != 0;

            auto stages = context.scratchMemory->allocate<VkPipelineShaderStageCreateInfo>(info.stageCount);
            uint32_t count = 0;
            for (uint32_t i = 0; i < info.stageCount; ++i)
            {
                if (info.pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT && (discard || (!alphaTest && !blend)))
                    continue;
                stages[count] = info.pStages[i];
                stages[count].pSpecializationInfo
                    = addConstant(context, stages[count].pSpecializationInfo, sDepthPassConstant, blend ? 2 : 1);
                ++count;
            }
            info.stageCount = count;
            info.pStages = stages;
        }
    };
}

namespace View
{
    Shadow::Shadow(vsg::Context& ctx, int in_numCascades, uint32_t res, bool filter, bool supportsDepthClamp, bool frontFaceCulling)
        : mDepthClamp(supportsDepthClamp)
        , resolution(res)
        , numCascades(std::max(1, std::min(in_numCascades, maxCascades)))
    {
        auto baseView = vsg::View::create();
        baseView->viewDependentState = {};
        auto depthPass = DepthPassState::create();
        if (supportsDepthClamp)
            depthPass->depthClampEnable = true; // Depth clamp to avoid near plane clipping
        depthPass->cullMode = frontFaceCulling ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
        baseView->overridePipelineStates = { depthPass };

        // Writing the depth takes most of the time, and 32 bits would take a lot longer
        const auto format = VK_FORMAT_D16_UNORM;

        auto image = vsgUtil::createImage(format, VkExtent2D{ res, res }, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        image->arrayLayers = numCascades;
        image->compile(ctx);

        auto imageView = vsg::ImageView::create(image, VK_IMAGE_ASPECT_DEPTH_BIT);
        imageView->viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;

        auto sampler = vsg::Sampler::create();
        sampler->addressModeU = sampler->addressModeV = sampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler->minFilter = filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler->magFilter = filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler->maxAnisotropy = 1.0f;
        sampler->minLod = 0.0f;
        sampler->maxLod = 1.0f;
        // The depth is reversed, black is the far plane
        sampler->borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        sampler->compareEnable = VK_TRUE;
        sampler->compareOp = VK_COMPARE_OP_GREATER;

        mShadowMap = vsg::DescriptorImage::create(
            vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), imageView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL),
            Pipeline::Descriptors::VIEW_SHADOW_MAP_BINDING, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
        mShadowSampler = vsg::DescriptorImage::create(
            vsg::ImageInfo::create(sampler, vsg::ref_ptr<vsg::ImageView>()),
            Pipeline::Descriptors::VIEW_SHADOW_SAMPLER_BINDING, 0, VK_DESCRIPTOR_TYPE_SAMPLER);

        auto renderPass = createDepthRenderPass(ctx.device, format);

        for (int i = 0; i < numCascades; ++i)
        {
            // Image view for this cascade's layer (inside the depth map)
            // This view is used to render to that specific depth image layer
            auto cascadeImageView = vsg::ImageView::create(image, VK_IMAGE_ASPECT_DEPTH_BIT);
            cascadeImageView->subresourceRange.layerCount = 1;
            cascadeImageView->subresourceRange.baseArrayLayer = i;
            cascadeImageView->viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            cascadeImageView->compile(ctx.device);

            Cascade cascade;
            cascade.renderGraph = vsg::RenderGraph::create();
            cascade.renderGraph->viewportStateHint = vsg::STATIC_VIEWPORTSTATE; // the default needs a window
            cascade.renderGraph->renderArea.offset = {};
            cascade.renderGraph->renderArea.extent = { res, res };
            cascade.renderGraph->framebuffer
                = vsg::Framebuffer::create(renderPass, vsg::ImageViews{ cascadeImageView }, res, res, 1);
            cascade.renderGraph->clearValues = { { .depthStencil = { Render::farDepth, 0 } } };

            cascade.ortho = vsg::Orthographic::create();
            cascade.lookAt = vsg::LookAt::create();
            cascade.view = vsg::View::create(*baseView); // with the same view ID
            // We don't use VSG's own lighting
            cascade.view->viewDependentState = {};
            cascade.view->overridePipelineStates = baseView->overridePipelineStates; // copies don't have them
            cascade.view->camera
                = vsg::Camera::create(cascade.ortho, cascade.lookAt, vsg::ViewportState::create(0, 0, res, res));

            cascade.casters = vsgUtil::CullScope::create();
            cascade.casters->camera = cascade.view->camera;
            cascade.casters->pixelSize = sSmallestCaster;
            cascade.view->children
                = { vsgUtil::SetViewportState::create(cascade.view->camera->viewportState), cascade.casters };

            cascade.pass = vsg::Switch::create();
            cascade.pass->addChild(true, cascade.renderGraph);
            mCascades.push_back(cascade);
        }
    }

    Shadow::~Shadow() {}

    vsg::Descriptor* Shadow::shadowMap()
    {
        return mShadowMap;
    }

    vsg::Descriptor* Shadow::shadowSampler()
    {
        return mShadowSampler;
    }

    vsg::ref_ptr<vsg::View> Shadow::cascadeView(int i)
    {
        return mCascades[i].view;
    }

    vsg::ref_ptr<vsg::RenderGraph> Shadow::renderGraph(int i)
    {
        return mCascades[i].renderGraph;
    }

    vsg::ref_ptr<vsg::Node> Shadow::pass(int i)
    {
        return mCascades[i].pass;
    }

    void Shadow::setCasters(const vsg::Group::Children& casters)
    {
        mActive = !casters.empty();
        for (Cascade& cascade : mCascades)
        {
            cascade.casters->children = casters;
            cascade.valid = false;
        }
    }

    void Shadow::update(const vsg::LookAt& camera, const vsg::dvec2& tangents, const vsg::dvec3& lightDirection,
        const std::vector<double>& distances)
    {
        ++mFrame;
        const auto now = std::chrono::steady_clock::now();
        const vsg::dvec3& eye = camera.eye;
        const ViewShape visible(camera, tangents, 0.0);

        // The far map that has waited the longest, compared to its period
        int turn = 0;
        double longest = 0.0;
        for (int i = 1; i < numCascades; ++i)
        {
            const Cascade& cascade = mCascades[i];
            const uint32_t frames = mFrame - cascade.frame;
            if (frames < sPeriod[i] || now - cascade.drawn < sMinAge[i])
                continue;
            const double waited = static_cast<double>(frames) / sPeriod[i];
            if (waited > longest)
            {
                longest = waited;
                turn = i;
            }
        }

        for (int i = 0; i < numCascades; ++i)
        {
            Cascade& cascade = mCascades[i];
            const double radius = distances[i] * 1.02;
            // Shaders can read the maps even if nothing casts a shadow, so each of them is cleared once
            const bool draw = !cascade.cleared
                || (mActive
                    && (i == 0 || i == turn || !cascade.valid || cascade.radius != radius
                        || now - cascade.drawn > sMaxAge || vsg::length(eye - cascade.eye) > radius * sMoveMargin
                        || !visible.isInside(cascade.sides)));
            cascade.pass->children[0].mask = draw ? vsg::MASK_ALL : vsg::MASK_OFF;
            if (!draw)
                continue;

            const vsg::dvec3 forward = lightDirection * -1.0;
            const vsg::dvec3 reference
                = std::abs(forward.y) < 0.99 ? vsg::dvec3(0.0, 1.0, 0.0) : vsg::dvec3(1.0, 0.0, 0.0);
            const vsg::dvec3 side = vsg::normalize(vsg::cross(forward, reference));
            const vsg::dvec3 up = vsg::cross(side, forward);

            // Move the center in whole texels, or the edges of the shadows would shimmer whenever the camera moves. The
            // texels are counted from the last center: the map turns with the sun, and texels far from the point it
            // turns around would jump.
            const double texel = 2.0 * radius / resolution;
            const vsg::dvec3 moved = eye - cascade.center;
            const double x = vsg::dot(moved, side);
            const double y = vsg::dot(moved, up);
            const vsg::dvec3 center
                = eye + side * (std::round(x / texel) * texel - x) + up * (std::round(y / texel) * texel - y);

            // With depth clamp everything between the sun and the map casts a shadow. Without it there has to be some
            // extra space.
            const double depthRadius = radius * sDepthRadius;
            const double zNear = mDepthClamp ? 0.0 : -2.0 * depthRadius;
            const double zFar = 2.0 * depthRadius;
            *cascade.lookAt = vsg::LookAt(center - forward * depthRadius, center, up);
            *cascade.ortho = vsg::Orthographic(-radius, radius, -radius, radius, zNear, zFar);
            const vsg::dmat4 clipSpaceToUv(0.5, 0.0, 0.0, 0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.5, 0.5, 0.0, 1.0);
            const vsg::dmat4 lightView = cascade.lookAt->transform();
            cascade.worldToMap = clipSpaceToUv * cascade.ortho->transform() * lightView;

            const ViewShape shape(camera, tangents, sTurnMargin[i]);
            const double margin
                = sNearMargin + sTexelMargin * texel + (sTurnMargin[i] > 0.0 ? sMoveMargin * radius : 0.0);
            auto& planes = cascade.casters->clipPlanes;
            planes.clear();
            shape.casterPlanes(eye, lightDirection, margin, planes);
            const vsg::dmat4 lightToWorld = vsg::inverse(lightView);
            for (auto& plane : planes)
                plane = plane * lightToWorld;

            cascade.sides = shape.sides;
            cascade.eye = eye;
            cascade.center = center;
            cascade.radius = radius;
            cascade.valid = mActive;
            cascade.cleared = true;
            cascade.drawn = now;
            cascade.frame = mFrame;
        }
    }

    void Shadow::apply(const vsg::dmat4& invView, float maxLength, Pipeline::Data::Scene& data) const
    {
        data.lightDiffuse.a = maxLength;
        for (int i = 0; i < maxCascades; ++i)
        {
            const bool active = mActive && i < numCascades;
            data.cascadeWidths[i] = active ? static_cast<float>(2.0 * mCascades[i].radius) : 0.f;
            if (active)
                data.viewToCascadeProj[i] = vsg::mat4(mCascades[i].worldToMap * invView);
        }
    }
}
