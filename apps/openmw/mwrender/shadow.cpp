#include "shadow.hpp"

#include <algorithm>
#include <cmath>

#include <vsg/maths/transform.h>
#include <vsg/state/DescriptorImage.h>

#include <components/pipeline/viewdata.hpp>
#include <components/settings/settings.hpp>
#include <components/settings/values.hpp>

#include "mask.hpp"

namespace MWRender
{
    Shadow::Shadow(vsg::Context& ctx, bool supportsDepthClamp)
    {
        mSurfaceShadows = Settings::shadows().mEnableShadows;
        // Post-processing effects can read the map too, even when nothing else uses it
        const bool effectShadows = Settings::Manager::getBool("effect shadows", "Shadows")
            && Settings::Manager::getBool("enabled", "Post Processing");
        if (mSurfaceShadows || effectShadows)
        {
            shadow = std::make_unique<View::Shadow>(ctx, Settings::shadows().mNumberOfShadowMaps,
                Settings::shadows().mShadowMapResolution,
                Settings::shadows().mFilterShadowMaps,
                supportsDepthClamp,
                Settings::shadows().mUseFrontFaceCulling
            );
        }
        setMaxDistance(Settings::shadows().mMaximumShadowMapDistance);
        mSplitRatio = std::clamp<float>(Settings::shadows().mSplitPointUniformLogarithmicRatio, 0.f, 1.f);
        setSunStep(Settings::Manager::getFloat("sun direction step", "Shadows"));
    }

    void Shadow::setSunStep(float degrees)
    {
        mStepCos = degrees > 0.f ? std::cos(vsg::radians(degrees)) : 1.f;
    }

    std::vector<double> Shadow::mapDistances(double zNear, double zFar) const
    {
        // Based on method presented in https://developer.nvidia.com/gpugems/GPUGems3/gpugems3_ch10.html
        const double maxDistance = mMaxDistance > 0.f ? std::min<double>(mMaxDistance, zFar) : zFar;
        std::vector<double> distances(shadow->numCascades);
        for (size_t i = 0; i < distances.size(); ++i)
        {
            const double p = (i + 1) / static_cast<double>(distances.size());
            const double logarithmic = zNear * std::pow(maxDistance / zNear, p);
            const double uniform = zNear + (maxDistance - zNear) * p;
            distances[i] = mSplitRatio * (logarithmic - uniform) + uniform;
        }
        // The shadows end at a distance straight ahead, and the sides of the screen are farther away than its middle.
        // This covers nearly all of it, an even larger map would only make the shadows coarser.
        distances.back() *= 1.2;
        return distances;
    }

    void Shadow::update(
        const vsg::LookAt& camera, Pipeline::Data::Scene& data, const vsg::vec3& lightPos, bool interior)
    {
        if (!shadow)
            return;
        // The sun moves all the time, and with a new angle in every frame the edges of the shadows would shimmer.
        // That's why the shadows only follow it in steps of a fraction of a degree. The lighting still uses the
        // real position.
        // Inside, the shadows come from straight above and stay under the feet.
        const vsg::vec3 direction = interior ? vsg::vec3(0.f, 0.f, 1.f) : vsg::normalize(lightPos);
        if (!mLightDirectionKnown || vsg::dot(direction, mLightDirection) < mStepCos)
        {
            mLightDirection = direction;
            mLightDirectionKnown = true;
        }
        const vsg::dvec2 tangents(1.0 / std::abs(data.projection[0][0]), 1.0 / std::abs(data.projection[1][1]));
        shadow->update(camera, tangents, vsg::dvec3(mLightDirection), mapDistances(data.zNear, data.zFar));
        data.shadowDistance = mMaxDistance;
        // Less than the height of a storey, see shadow.glsl
        shadow->apply(vsg::inverse_4x3(camera.transform()), interior ? 240.f : 0.f, data);
    }

    Shadow::~Shadow() {}

    vsg::Descriptor* Shadow::shadowMap()
    {
        if (shadow)
            return shadow->shadowMap();
        return {};
    }

    vsg::ref_ptr<vsg::ImageInfo> Shadow::effectShadowMap()
    {
        if (!shadow)
            return {};
        // The world uses the same image and sampler, but as two separate descriptors
        auto* map = dynamic_cast<vsg::DescriptorImage*>(shadow->shadowMap());
        auto* sampler = dynamic_cast<vsg::DescriptorImage*>(shadow->shadowSampler());
        if (!map || !sampler || map->imageInfoList.empty() || sampler->imageInfoList.empty())
            return {};
        return vsg::ImageInfo::create(sampler->imageInfoList[0]->sampler, map->imageInfoList[0]->imageView,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    }

    // Everything that can ever cast a shadow, whatever the settings say. CompileContext uses this mask to decide
    // what to compile for the shadow passes. RenderManager::createCastShadowScene decides what is really drawn.
    // The first person hands have their own projection, so they are never included.
    vsg::Mask Shadow::casterMask() const
    {
        return Mask_Terrain | Mask_Object | Mask_Actor | Mask_Player;
    }
}
