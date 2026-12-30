#include "waterview.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include <vsg/app/Camera.h>
#include <vsg/app/View.h>
#include <vsg/commands/PipelineBarrier.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/Bin.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/ViewportState.h>
#include <vsg/vk/Context.h>

#include <components/pipeline/viewbindings.hpp>
#include <components/render/attachmentformat.hpp>
#include <components/render/depth.hpp>
#include <components/render/renderpass.hpp>
#include <components/render/splitgraph.hpp>
#include <components/view/barriers.hpp>
#include <components/view/collectlights.hpp>
#include <components/view/defaultstate.hpp>
#include <components/view/descriptors.hpp>
#include <components/view/lightgrid.hpp>
#include <components/view/scene.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/image.hpp>
#include <components/vsgutil/nullbin.hpp>
#include <components/vsgutil/sharedview.hpp>

#include "bin.hpp"
#include "watervisibility.hpp"

namespace MWRender
{
    vsg::dmat4 ObliqueProjection::transform() const
    {
        vsg::dmat4 p = base->transform();
        if (!clip)
            return p;

        // The corner of the far plane that is the farthest on the visible side of the water
        const vsg::dmat4 inv = vsg::inverse(p);
        double farthest = 0.0;
        for (double x : { -1.0, 1.0 })
        {
            for (double y : { -1.0, 1.0 })
            {
                vsg::dvec4 corner = inv * vsg::dvec4(x, y, Render::farDepth, 1.0);
                corner /= corner.w;
                const double w = p[0][3] * corner.x + p[1][3] * corner.y + p[2][3] * corner.z + p[3][3] * corner.w;
                const double side = clipPlane.x * corner.x + clipPlane.y * corner.y + clipPlane.z * corner.z
                    + clipPlane.w * corner.w;
                farthest = std::max(farthest, side / w);
            }
        }

        // Replace the depth row: the near plane becomes clipPlane, the far plane goes through that corner
        const double a = farthest > 0.0 ? 1.0 / farthest : 1.0;
        for (int column = 0; column < 4; ++column)
            p[column][2] = p[column][3] - a * clipPlane[column];
        return p;
    }

    void ScreenArea::add(const vsg::dmat4& m, const vsg::dvec2& min, const vsg::dvec2& max, double z)
    {
        struct Point
        {
            double x, y, w;
        };
        auto project = [&](double x, double y) {
            return Point{ m[0][0] * x + m[1][0] * y + m[2][0] * z + m[3][0],
                m[0][1] * x + m[1][1] * y + m[2][1] * z + m[3][1], m[0][3] * x + m[1][3] * y + m[2][3] * z + m[3][3] };
        };
        const std::array<Point, 4> points{ project(min.x, min.y), project(max.x, min.y), project(max.x, max.y),
            project(min.x, max.y) };
        // Everything is on the wrong side of one edge
        auto all = [&](auto&& test) { return std::all_of(points.begin(), points.end(), test); };
        if (all([](const Point& p) { return p.w <= 0.0; }) || all([](const Point& p) { return p.x < -p.w; })
            || all([](const Point& p) { return p.x > p.w; }) || all([](const Point& p) { return p.y < -p.w; })
            || all([](const Point& p) { return p.y > p.w; }))
            return;

        auto expand = [&](const Point& p) {
            const double x = std::clamp(p.x / p.w * 0.5 + 0.5, 0.0, 1.0);
            const double y = std::clamp(p.y / p.w * 0.5 + 0.5, 0.0, 1.0);
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        };
        // Cut off everything behind the camera
        constexpr double nearest = 1e-3;
        for (size_t i = 0; i < points.size(); ++i)
        {
            const Point& a = points[i];
            const Point& b = points[(i + 1) % points.size()];
            if (a.w >= nearest)
                expand(a);
            if ((a.w >= nearest) != (b.w >= nearest))
            {
                const double t = (nearest - a.w) / (b.w - a.w);
                expand({ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, nearest });
            }
        }
    }

    WaterView::WaterView(Kind kind, vsg::Context& context, VkSampleCountFlagBits samples, uint32_t size,
        vsg::ref_ptr<vsg::ProjectionMatrix> projection, const vsg::Options& shaderOptions,
        const vsg::Descriptors& shared, const WaterVisibility* visibility,
        std::shared_ptr<Render::OcclusionTest> occlusion)
        : mKind(kind)
        , mSamples(samples)
        , mSize(size)
    {
        mProjection = ObliqueProjection::create();
        mProjection->base = projection;
        mViewMatrix = WaterViewMatrix::create();
        mCamera = vsg::Camera::create(mProjection, mViewMatrix, vsg::ViewportState::create(VkExtent2D{ size, size }));

        // This view has its own lights and light grid
        mCollectLights = vsg::ref_ptr{ new View::CollectLights(256) };
        mSceneData = std::make_unique<View::Scene>();
        vsg::Descriptors descriptors = View::createLightingDescriptors(mCollectLights->data(), true);
        descriptors.insert(descriptors.end(), shared.begin(), shared.end());
        descriptors.emplace_back(mSceneData->descriptor());
        auto viewSet = View::createViewDescriptorSet(descriptors);
        mSceneState = View::createDefaultState(viewSet);
        mCullScope = vsgUtil::CullScope::create();
        mCullScope->camera = mCamera;
        if (visibility)
            mCover = visibility->createCover(mKind == Kind::Reflection);
        mSceneState->children = { mCullScope };
        mLightGrid = std::make_unique<View::LightGrid>(shaderOptions, viewSet);

        mView = vsgUtil::createSharedView(mCamera, mSceneState);
        mView->viewDependentState = mCollectLights;
        mView->mask = vsg::MASK_OFF;
        // RecordTraversal::addToBin doesn't check the index, so every bin used by the scene must exist here. The
        // contents of the null bins are only drawn by the main view.
        mView->bins = { vsg::Bin::create(Bin_TransparentActor, vsg::Bin::DESCENDING),
            vsg::Bin::create(Bin_DepthSorted, vsg::Bin::DESCENDING), vsgUtil::NullBin::create(Bin_Compute),
            vsgUtil::NullBin::create(Bin_FirstPerson), vsgUtil::NullBin::create(Bin_SunGlare),
            vsgUtil::NullBin::create(Bin_SunQuery) };

        // The viewport is set by createTargets
        mRenderGraph = Render::SplitRenderGraph::create();
        mRenderGraph->occlusion = std::move(occlusion);
        mRenderGraph->viewportStateHint = vsg::STATIC_VIEWPORTSTATE;
        // The default handler would scale the viewport and the render area once more when the size of the
        // framebuffer changes. The view would then draw outside of the texture, which can crash the driver.
        mRenderGraph->windowResizeHandler = nullptr;
        mRenderGraph->children = { mView };
        if (visibility)
            mRenderGraph->children = { visibility->createCondition(mView) };

        // After the pass the textures are read by the water shader. createTargets sets the images.
        mColorBarrier = vsg::ImageMemoryBarrier::create(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, vsg::ref_ptr<vsg::Image>(),
            VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });
        vsg::ref_ptr<vsg::PipelineBarrier> postBarrier;
        if (mKind == Kind::Refraction)
        {
            mDepthBarrier = vsg::ImageMemoryBarrier::create(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                vsg::ref_ptr<vsg::Image>(), VkImageSubresourceRange{ VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 });
            postBarrier = vsg::PipelineBarrier::create(
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, mColorBarrier, mDepthBarrier);
        }
        else
            postBarrier = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, mColorBarrier);

        createTargets(context);

        // The water shader of the previous frame may still read these textures
        auto preBarrier = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            0,
            vsg::MemoryBarrier::create(VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT));

        // The light grid is computed before the pass and is switched off together with the view
        auto compute = vsg::Group::create();
        compute->children = { View::preComputeBarrier(),
            visibility ? visibility->createCondition(mLightGrid->node()) : mLightGrid->node(), View::postComputeBarrier() };
        mCompute = vsg::Switch::create();
        mCompute->addChild(false, compute);

        auto group = vsg::Group::create();
        group->children = { mCompute, preBarrier, mRenderGraph, postBarrier };
        mNode = group;
    }

    WaterView::~WaterView() {}

    vsg::ref_ptr<vsg::Node> WaterView::node() const
    {
        return mNode;
    }

    void WaterView::setScene(vsg::ref_ptr<vsg::Node> scene)
    {
        mCullScope->children = { scene };
        if (mCover)
            mCullScope->children.insert(mCullScope->children.begin(), mCover);
    }

    void WaterView::setSmallFeaturePixels(float pixelSize)
    {
        mCullScope->pixelSize = pixelSize;
    }

    void WaterView::setMask(vsg::Mask mask)
    {
        mMask = mask;
        applyMask(mask);
    }

    void WaterView::applyMask(vsg::Mask mask)
    {
        mView->mask = mask;
        mCompute->children[0].mask = vsg::boolToMask(mask != vsg::MASK_OFF);
    }

    void WaterView::setClearColor(const vsg::vec4& color)
    {
        mRenderGraph->setClearValues(VkClearColorValue{ { color.r, color.g, color.b, 1.f } });
    }

    void WaterView::createTargets(vsg::Context& context)
    {
        const VkExtent2D extent{ mSize, mSize };
        const bool sampleDepth = mKind == Kind::Refraction;

        // Compatible with the main render pass, so that all views can share their pipelines
        auto renderPass = Render::createMultisampledRenderPass(context.device, Render::sceneColorFormat,
            Render::compatibleDepthFormat, mSamples, false, sampleDepth, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

        const VkImageUsageFlags depthUsage
            = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (sampleDepth ? VK_IMAGE_USAGE_SAMPLED_BIT : 0);
        mColorImage = vsgUtil::createImage(Render::sceneColorFormat, extent,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        mDepthImage = vsgUtil::createImage(Render::compatibleDepthFormat, extent, depthUsage);
        auto colorView = vsg::createImageView(context, mColorImage, VK_IMAGE_ASPECT_COLOR_BIT);
        auto depthView = vsg::createImageView(context, mDepthImage, VK_IMAGE_ASPECT_DEPTH_BIT);

        vsg::ImageViews attachments;
        if (mSamples == VK_SAMPLE_COUNT_1_BIT)
            attachments = { colorView, depthView };
        else
        {
            // With antialiasing the textures are the resolved images
            auto multisampleColor = vsgUtil::createImage(
                Render::sceneColorFormat, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, mSamples);
            auto multisampleDepth = vsgUtil::createImage(
                Render::compatibleDepthFormat, extent, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, mSamples);
            attachments = { vsg::createImageView(context, multisampleColor, VK_IMAGE_ASPECT_COLOR_BIT), colorView,
                vsg::createImageView(context, multisampleDepth, VK_IMAGE_ASPECT_DEPTH_BIT), depthView };
        }

        mRenderGraph->framebuffer = vsg::Framebuffer::create(renderPass, attachments, mSize, mSize, 1);
        mRenderGraph->renderArea = { { 0, 0 }, extent };
        mRenderGraph->setClearValues(VkClearColorValue{ { 0.f, 0.f, 0.f, 1.f } });
        mCamera->viewportState->set(0, 0, mSize, mSize);

        mColorBarrier->image = mColorImage;
        if (mDepthBarrier)
            mDepthBarrier->image = mDepthImage;

        if (!mColorDescriptor)
        {
            // As in 0.47: linear filtering without mipmaps, clamped to the edge
            auto sampler = vsg::Sampler::create();
            sampler->minFilter = sampler->magFilter = VK_FILTER_LINEAR;
            sampler->addressModeU = sampler->addressModeV = sampler->addressModeW
                = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            const uint32_t binding = mKind == Kind::Reflection ? Pipeline::Descriptors::VIEW_REFLECT_MAP_BINDING
                                                               : Pipeline::Descriptors::VIEW_REFRACT_MAP_BINDING;
            mColorDescriptor = vsg::DescriptorImage::create(
                vsg::ImageInfo::create(sampler, colorView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), binding, 0,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        }
        else
            mColorDescriptor->imageInfoList[0]->imageView = colorView;

        if (sampleDepth)
        {
            if (!mDepthDescriptor)
            {
                // Linear filtering is not guaranteed for D32_SFLOAT
                auto sampler = vsg::Sampler::create();
                sampler->minFilter = sampler->magFilter = VK_FILTER_NEAREST;
                sampler->addressModeU = sampler->addressModeV = sampler->addressModeW
                    = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                mDepthDescriptor = vsg::DescriptorImage::create(
                    vsg::ImageInfo::create(sampler, depthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                    Pipeline::Descriptors::VIEW_REFRACT_DEPTH_MAP_BINDING, 0,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
            }
            else
                mDepthDescriptor->imageInfoList[0]->imageView = depthView;
        }
    }

    void WaterView::setResolution(vsg::Context& context, uint32_t size)
    {
        mSize = size;
        createTargets(context);
    }

    void WaterView::setArea(const ScreenArea& visible, float distortion)
    {
        const double margin = distortion + 2.0 / mSize;
        auto texel = [&](double value) { return std::clamp(value, 0.0, 1.0) * mSize; };
        const bool flipped = mKind == Kind::Reflection;
        const double top = flipped ? 1.0 - visible.bottom : visible.top;
        const double bottom = flipped ? 1.0 - visible.top : visible.bottom;
        const double x0 = std::floor(texel(visible.left - margin));
        const double x1 = std::ceil(texel(visible.right + margin));
        const double y0 = std::floor(texel(top - margin));
        const double y1 = std::ceil(texel(bottom + margin));

        // The images still have to change their layout if there is no water, but one texel is enough for that
        VkRect2D area{ { 0, 0 }, { 1, 1 } };
        if (!visible.empty())
            area = { { static_cast<int32_t>(x0), static_cast<int32_t>(y0) },
                { static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0) } };
        mRenderGraph->renderArea = area;
        mCamera->viewportState->scissors.front() = area;
        applyMask(visible.empty() ? vsg::MASK_OFF : mMask);

        // Objects outside of the area are not needed either
        const vsg::dmat4 p = mProjection->transform();
        auto addEdge = [&](int axis, double position, double sign) {
            const double ndc = position / mSize * 2.0 - 1.0;
            vsg::dvec4 plane;
            for (int column = 0; column < 4; ++column)
                plane[column] = sign * (p[column][axis] - ndc * p[column][3]);
            mCullScope->clipPlanes.push_back(plane);
        };
        if (x0 > 0.0)
            addEdge(0, x0, 1.0);
        if (x1 < mSize)
            addEdge(0, x1, -1.0);
        if (y0 > 0.0)
            addEdge(1, y0, 1.0);
        if (y1 < mSize)
            addEdge(1, y1, -1.0);
    }

    void WaterView::update(const vsg::dmat4& mainView, float waterLevel, const ScreenArea& visible, float distortion,
        const Pipeline::Data::Scene& mainScene, const vsg::vec3& lightPosition)
    {
        const double level = waterLevel;
        const double height = vsg::inverse(mainView)[3][2] - level;
        const double side = height < 0.0 ? -1.0 : 1.0;
        // As in 0.47, the side of the water that is not visible in this pass is clipped. The plane is moved by 5
        // units towards the camera to avoid a gap at the shore. The camera has to stay on the clipped side, so the
        // offset gets smaller close to the water.
        const double fudge = std::min(5.0, std::abs(height) * 0.5);
        vsg::dmat4 view;
        vsg::dvec4 plane; // in world space, keeps the points with dot(plane, p) >= 0
        if (mKind == Kind::Reflection)
        {
            // Mirrored at the water level and flipped vertically, see waterview.hpp
            view = vsg::scale(1.0, -1.0, 1.0) * mainView * vsg::translate(0.0, 0.0, 2.0 * level)
                * vsg::scale(1.0, 1.0, -1.0);
            plane = vsg::dvec4(0.0, 0.0, side, -side * level + fudge);
        }
        else
        {
            // With a refraction scale of 1 this is the main view
            const double scale = std::clamp(static_cast<double>(refractionScale), 0.01, 1.0);
            view = mainView * vsg::translate(0.0, 0.0, (1.0 - scale) * level) * vsg::scale(1.0, 1.0, scale);
            plane = vsg::dvec4(0.0, 0.0, -side, side * level + fudge);
        }
        mViewMatrix->matrix = view;
        const vsg::dmat4 invView = vsg::inverse(view);
        mProjection->clipPlane = plane * invView;
        mProjection->clip = std::abs(height) > 0.01 && mProjection->clipPlane.w < 0.0;
        // Objects that would be clipped completely are not drawn at all
        mCullScope->clipPlanes.clear();
        if (mProjection->clip)
            mCullScope->clipPlanes.push_back(mProjection->clipPlane);
        setArea(visible, distortion);

        auto& data = mSceneData->value();
        data = mainScene;
        data.invView = vsg::mat4(invView);
        mSceneData->setLightPosition(lightPosition, data.invView);
        data.lightViewPos.a = mainScene.lightViewPos.a;
        data.resolution = vsg::vec2(static_cast<float>(mSize), static_cast<float>(mSize));
        data.lodBias = 0.f;
        data.reflections = 0.f;
        // There are no shadows in the reflection, as in 0.47. The refraction only has them if its scale is 1.
        if (mKind == Kind::Reflection || refractionScale != 1.f)
            data.cascadeWidths = vsg::vec4(0.f, 0.f, 0.f, 0.f);
        // The water shader applies the fog to the refraction itself
        if (mKind == Kind::Refraction)
            data.fogScale = 0.f;
        mSceneData->dirty();
        mLightGrid->update();
    }

    vsg::dmat4 WaterView::inverseProjection() const
    {
        return vsg::inverse(mProjection->transform());
    }
}
