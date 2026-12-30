#ifndef VSGOPENMW_MWRENDER_WATERVIEW_H
#define VSGOPENMW_MWRENDER_WATERVIEW_H

#include <memory>

#include <vsg/app/ProjectionMatrix.h>
#include <vsg/app/ViewMatrix.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/Descriptor.h>

#include <components/pipeline/viewdata.hpp>

namespace vsg
{
    class Camera;
    class Context;
    class DescriptorImage;
    class Image;
    class ImageMemoryBarrier;
    class Options;
    class StateGroup;
    class View;
}
namespace Render
{
    class OcclusionTest;
    class SplitRenderGraph;
}
namespace View
{
    class CollectLights;
    class LightGrid;
    struct Scene;
}
namespace vsgUtil
{
    class CullScope;
}

namespace MWRender
{
    class WaterVisibility;

    // Projection with the near plane moved to clipPlane, which is in view space and keeps the points with
    // dot(clipPlane, v) >= 0. The water passes use it to cut off everything on the other side of the water. x and y
    // don't change.
    class ObliqueProjection : public vsg::Inherit<vsg::ProjectionMatrix, ObliqueProjection>
    {
    public:
        vsg::ref_ptr<vsg::ProjectionMatrix> base;
        vsg::dvec4 clipPlane;
        bool clip = false;
        vsg::dmat4 transform() const override;
    };

    // View matrix set by WaterView::update. The offset works as in vsg::TrackingViewMatrix.
    class WaterViewMatrix : public vsg::Inherit<vsg::ViewMatrix, WaterViewMatrix>
    {
    public:
        vsg::dmat4 matrix;
        vsg::dmat4 transform(const vsg::dvec3& offset = {}) const override
        {
            return matrix * vsg::translate(vsg::dvec3(offset - origin));
        }
    };

    // A part of the screen, (0, 0) is the upper left corner and (1, 1) the lower right one
    struct ScreenArea
    {
        double left = 1.0;
        double top = 1.0;
        double right = 0.0;
        double bottom = 0.0;
        bool empty() const { return left > right || top > bottom; }
        // Adds the visible part of a horizontal rectangle in the world
        void add(const vsg::dmat4& viewProjection, const vsg::dvec2& min, const vsg::dvec2& max, double z);
    };

    // Draws the scene once more for the reflection or the refraction of the water, like the Reflection and
    // Refraction cameras of 0.47.
    // The reflection uses a camera mirrored at the water level. Its image is also flipped vertically: this restores
    // the winding of the triangles, so back face culling works as usual.
    // The images are cleared with the fog colour, because the sky has no geometry close to the horizon.
    class WaterView
    {
    public:
        enum class Kind
        {
            Reflection,
            Refraction
        };

        // shared: view descriptors that are the same as in the main view (environment map, shadow map and its
        // sampler)
        // visibility: may be null, then the visible parts of the water are only known roughly
        // occlusion: leaves out the hidden parts of the scene, may be null
        WaterView(Kind kind, vsg::Context& context, VkSampleCountFlagBits samples, uint32_t size,
            vsg::ref_ptr<vsg::ProjectionMatrix> projection, const vsg::Options& shaderOptions,
            const vsg::Descriptors& shared, const WaterVisibility* visibility,
            std::shared_ptr<Render::OcclusionTest> occlusion);
        ~WaterView();

        // The light grid and the render pass of this view
        vsg::ref_ptr<vsg::Node> node() const;
        // The parts of the scene with their masks, see setMask
        void setScene(vsg::ref_ptr<vsg::Node> scene);
        // MASK_OFF draws nothing, but the textures are still cleared so that they can be read
        void setMask(vsg::Mask mask);
        // The fog colour of this frame
        void setClearColor(const vsg::vec4& color);

        // Call every frame after the scene data of the main view has been updated. visible is the part of the screen
        // where the water is, the rest isn't drawn. distortion: see Water::getMaxDistortion
        void update(const vsg::dmat4& mainView, float waterLevel, const ScreenArea& visible, float distortion,
            const Pipeline::Data::Scene& mainScene, const vsg::vec3& lightPosition);

        uint32_t resolution() const { return mSize; }
        // Smaller objects are not drawn, 0 to draw everything
        void setSmallFeaturePixels(float pixelSize);
        // Recreates the textures. No frame may be in flight, and the descriptor sets that use them have to be
        // rebuilt.
        void setResolution(vsg::Context& context, uint32_t size);

        // For the view descriptor set of the main view
        vsg::ref_ptr<vsg::DescriptorImage> colorDescriptor() const { return mColorDescriptor; }
        vsg::ref_ptr<vsg::DescriptorImage> depthDescriptor() const { return mDepthDescriptor; }
        vsg::dmat4 inverseProjection() const;

        View::CollectLights& lights() { return *mCollectLights; }

        float refractionScale = 1.f;

    private:
        void createTargets(vsg::Context& context);
        void applyMask(vsg::Mask mask);
        void setArea(const ScreenArea& visible, float distortion);

        Kind mKind;
        vsg::Mask mMask = vsg::MASK_OFF;
        VkSampleCountFlagBits mSamples;
        uint32_t mSize;
        vsg::ref_ptr<ObliqueProjection> mProjection;
        vsg::ref_ptr<WaterViewMatrix> mViewMatrix;
        vsg::ref_ptr<vsg::Camera> mCamera;
        vsg::ref_ptr<vsg::View> mView;
        vsg::ref_ptr<Render::SplitRenderGraph> mRenderGraph;
        vsg::ref_ptr<vsg::StateGroup> mSceneState;
        // Skips small objects and everything behind the clip plane
        vsg::ref_ptr<vsgUtil::CullScope> mCullScope;
        vsg::ref_ptr<vsg::Node> mCover; // see WaterVisibility
        vsg::ref_ptr<vsg::Switch> mCompute;
        vsg::ref_ptr<vsg::Node> mNode;
        vsg::ref_ptr<View::CollectLights> mCollectLights;
        std::unique_ptr<View::LightGrid> mLightGrid;
        std::unique_ptr<View::Scene> mSceneData;

        vsg::ref_ptr<vsg::Image> mColorImage;
        vsg::ref_ptr<vsg::Image> mDepthImage;
        vsg::ref_ptr<vsg::DescriptorImage> mColorDescriptor;
        vsg::ref_ptr<vsg::DescriptorImage> mDepthDescriptor;
        vsg::ref_ptr<vsg::ImageMemoryBarrier> mColorBarrier;
        vsg::ref_ptr<vsg::ImageMemoryBarrier> mDepthBarrier;
    };
}

#endif
