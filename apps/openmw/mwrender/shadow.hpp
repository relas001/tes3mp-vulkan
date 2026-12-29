#ifndef VSGOPENMW_MWRENDER_SHADOW_H
#define VSGOPENMW_MWRENDER_SHADOW_H

#include <components/view/shadow.hpp>

#include <vsg/state/ImageInfo.h>

namespace MWRender
{
    /*
     * Optionally configures shadows.
     */
    class Shadow
    {
    public:
        Shadow(vsg::Context& ctx, bool supportsDepthClamp);
        ~Shadow();
        // Called before every frame, but after the camera, the projection and the depth range of the scene data are set
        void update(
            const vsg::LookAt& camera, Pipeline::Data::Scene& data, const vsg::vec3& lightPos, bool interior);
        // View mask of the cascades
        vsg::Mask casterMask() const;
        void setSunStep(float degrees);
        // 0 = as far as the view distance
        void setMaxDistance(float distance) { mMaxDistance = distance; }
        vsg::Descriptor* shadowMap();
        // False if the map is only drawn for post-processing effects. The world shaders don't read it then.
        bool surfaceShadows() const { return mSurfaceShadows; }
        // The map with a comparison sampler for post-processing effects, empty if there is no map
        vsg::ref_ptr<vsg::ImageInfo> effectShadowMap();
        std::unique_ptr<View::Shadow> shadow;

    private:
        // How far each map reaches, the nearest one first
        std::vector<double> mapDistances(double zNear, double zFar) const;

        float mMaxDistance = 0.f;
        float mSplitRatio = 0.f;
        // See update
        float mStepCos = 1.f;
        vsg::vec3 mLightDirection;
        bool mLightDirectionKnown = false;
        bool mSurfaceShadows = false;
    };
}

#endif
