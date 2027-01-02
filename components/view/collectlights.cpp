#include "collectlights.hpp"

#include <algorithm>

#include <vsg/app/RecordTraversal.h>
#include <vsg/lighting/PointLight.h>
#include <vsg/vk/State.h>

#include "descriptors.hpp"
#include "pointlight.hpp"

namespace
{
    // Surfaces are lit up to twice the radius, a glow in the fog can reach three times as far
    constexpr float sRangeScale = 2.f;
    constexpr float sCullRadiusScale = 3.f;

    // Up to this distance corners of triangles outside of the view get their light too, see lib/light/pointdiffuse.glsl
    constexpr float sNearDistance = 2048.f;

    struct ViewFrustum
    {
        vsg::vec4 planes[4]; // the sides, normals point inwards
        bool valid = false;

        explicit ViewFrustum(const vsg::dmat4* projection)
        {
            if (!projection)
                return;
            const vsg::dmat4& p = *projection;
            auto row = [&p](int i) { return vsg::dvec4(p[0][i], p[1][i], p[2][i], p[3][i]); };
            const vsg::dvec4 rows[4] = { row(3) + row(0), row(3) - row(0), row(3) + row(1), row(3) - row(1) };
            for (int i = 0; i < 4; ++i)
            {
                const double len = vsg::length(vsg::dvec3(rows[i].x, rows[i].y, rows[i].z));
                if (len <= 0.0)
                    return;
                planes[i] = vsg::vec4(rows[i] / len);
            }
            valid = true;
        }

        // In view space, where forward is -z
        bool outside(const vsg::vec3& center, float radius) const
        {
            if (!valid || radius <= 0.f)
                return false;
            if (center.z > radius)
                return true;
            for (const vsg::vec4& plane : planes)
                if (plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w < -radius)
                    return true;
            return false;
        }
    };

    vsg::ref_ptr<vsg::vec4Array> dynamic(vsg::ref_ptr<vsg::vec4Array> array)
    {
        array->properties.dataVariance = vsg::DataVariance::DYNAMIC_DATA_TRANSFER_AFTER_RECORD;
        return array;
    }

    const View::PointLight& toLight(const vsg::PointLight& light)
    {
        return static_cast<const View::PointLight&>(light);
    }
}

namespace View
{
    CollectLights::CollectLights(size_t maxLights)
        : vsg::ViewDependentState(0)
        , mMaxLights(maxLights)
        , mData(dynamic(createLightData(maxLights)))
    {
    }

    vsg::ref_ptr<vsg::vec4Array> CollectLights::createEffectData(
        size_t maxSize, vsg::ref_ptr<const vsg::ViewMatrix> viewMatrix)
    {
        mEffectViewMatrix = viewMatrix;
        if (!mEffectData)
        {
            // Two vec4 per light, see omw_PointLightData in components/fx/shaderbuilder.cpp
            const size_t lights = std::min(mMaxLights, maxSize / (2 * sizeof(vsg::vec4)));
            mEffectData = dynamic(
                vsg::vec4Array::create(static_cast<uint32_t>(lights * 2), vsg::vec4(0.f, 0.f, 0.f, 0.f)));
            mEffectOrder.reserve(mMaxLights);
        }
        return mEffectData;
    }

    void CollectLights::traverse(vsg::RecordTraversal& rt) const
    {
        // The projection of the view is still on the stack
        auto* state = rt.getState();
        const_cast<CollectLights*>(this)->pack(state ? &state->projectionMatrixStack.top() : nullptr);
    }

    void CollectLights::addEffectEntries(
        const vsg::dmat4& modelview, const vsg::dmat4& invView, const PointLight& light, const vsg::vec4& color)
    {
        auto add = [&](const vsg::dvec3& offset, const vsg::vec4& c) {
            const vsg::dvec3 position = modelview * (light.position + offset);
            mEffectOrder.emplace_back(
                static_cast<float>(vsg::length2(position)), static_cast<uint32_t>(mEffectEntries.size()));
            mEffectEntries.push_back({ vsg::vec3(invView * position), c });
        };

        if (light.effectOffsets.size() > 1)
        {
            // One entry per flame, they share the color
            const float share = 1.f / static_cast<float>(light.effectOffsets.size());
            const vsg::vec4 part(color.r * share, color.g * share, color.b * share, color.a);
            for (const auto& offset : light.effectOffsets)
                add(offset, part);
        }
        else
            add(light.effectOffset, color);
    }

    void CollectLights::pack(const vsg::dmat4* projection)
    {
        const ViewFrustum frustum(projection);
        const vsg::dmat4 invView = mEffectData ? vsg::inverse(mEffectViewMatrix->transform()) : vsg::dmat4();
        mEffectOrder.clear();
        mEffectEntries.clear();

        mCandidates.clear();
        for (size_t i = 0; i < pointLights.size(); ++i)
        {
            const auto& [modelview, light] = pointLights[i];
            const auto position = vsg::vec3(modelview * light->position);
            const float distance = vsg::length(position);
            if (fadeEnd > 0.f && distance >= fadeEnd)
                continue;
            const float radius = light->intensity;
            const bool visible = !frustum.outside(position, radius * sCullRadiusScale);
            const bool nearby = distance < sNearDistance + radius * sRangeScale;
            if (visible || nearby)
                mCandidates.push_back({ static_cast<uint32_t>(i), position, distance, visible, nearby });
        }
        if (mCandidates.size() > mMaxLights)
        {
            std::nth_element(mCandidates.begin(), mCandidates.begin() + mMaxLights, mCandidates.end(),
                [](const Candidate& left, const Candidate& right) { return left.distance < right.distance; });
            mCandidates.resize(mMaxLights);
        }
        const auto distant = std::partition(
            mCandidates.begin(), mCandidates.end(), [](const Candidate& candidate) { return candidate.nearby; });

        auto light_itr = mData->begin();
        ++light_itr; // the numbers of lights
        for (const Candidate& candidate : mCandidates)
        {
            const auto& [modelview, node] = pointLights[candidate.index];
            const PointLight& light = toLight(*node);
            float fade = 1.f;
            if (fadeEnd > 0.f)
            {
                const float delta = std::max(fadeEnd - fadeStart, 1e-3f);
                fade = 1.f - std::clamp((candidate.distance - fadeStart) / delta, 0.f, 1.f);
            }
            const float radius = light.intensity;
            const vsg::vec3 color = light.color * (light.brightness * fade);
            const float attenuationRadius = light.attenuationRadius > 0.f ? light.attenuationRadius : radius;
            *light_itr++ = vsg::vec4(color, light.ambient * fade);
            *light_itr++ = vsg::vec4(candidate.position, radius);
            *light_itr++ = vsg::vec4(attenuationRadius, 0.f, 0.f, 0.f);
            // The effects draw a glow around every lamp. As in OpenMW, they don't get lights without a model and
            // negative ones.
            if (mEffectData && candidate.visible && light.visibleSource && color.r >= 0.f)
                addEffectEntries(modelview, invView, light, vsg::vec4(color, attenuationRadius));
        }
        mData->at(0).x = static_cast<float>(mCandidates.size());
        mData->at(0).y = static_cast<float>(distant - mCandidates.begin());
        mData->dirty();

        if (mEffectData)
        {
            // Flames count separately, so there may be more entries than lights
            const size_t capacity = mEffectData->size() / 2;
            std::sort(mEffectOrder.begin(), mEffectOrder.end());
            if (mEffectOrder.size() > capacity)
                mEffectOrder.resize(capacity);
            auto effect_itr = mEffectData->begin();
            for (const auto& [distance2, index] : mEffectOrder)
            {
                const auto& entry = mEffectEntries[index];
                *effect_itr++ = entry.color;
                *effect_itr++ = vsg::vec4(entry.position, 0.f);
            }
            // The first light also carries the number of lights
            mEffectData->at(1).w = static_cast<float>(mEffectOrder.size());
            mEffectData->dirty();
        }
    }
}
