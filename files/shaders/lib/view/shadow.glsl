#include "cascades.glsl"
#include "lib/math/normalize.glsl"

#include "shadow.settings"

layout(set=VIEW_SET, binding=VIEW_SHADOW_MAP_BINDING) uniform texture2DArray shadowMap;
layout(set=VIEW_SET, binding=VIEW_SHADOW_SAMPLER_BINDING) uniform sampler shadowSampler;

float compareShadowMap(vec2 coord, float depth, int index)
{
    return texture(sampler2DArrayShadow(shadowMap, shadowSampler), vec4(coord, index, depth)).r;
}

// Tent filters of 3x3 and 5x5 texels. The sampler already compares and blends 2x2 texels at once, so the samples are
// placed between the texels according to their weights.
float shadowTent3(vec3 coord, float resolution, int index)
{
    vec2 texel = coord.xy * resolution;
    vec2 base = floor(texel + 0.5);
    vec2 s = texel + 0.5 - base;
    base = (base - 0.5) / resolution;

    vec2 w0 = 3.0 - 2.0 * s;
    vec2 w1 = 1.0 + 2.0 * s;
    vec2 p0 = base + ((2.0 - s) / w0 - 1.0) / resolution;
    vec2 p1 = base + (s / w1 + 1.0) / resolution;

    float sum = w0.x * w0.y * compareShadowMap(p0, coord.z, index)
        + w1.x * w0.y * compareShadowMap(vec2(p1.x, p0.y), coord.z, index)
        + w0.x * w1.y * compareShadowMap(vec2(p0.x, p1.y), coord.z, index)
        + w1.x * w1.y * compareShadowMap(p1, coord.z, index);
    return sum / 16.0;
}

float shadowTent5(vec3 coord, float resolution, int index)
{
    vec2 texel = coord.xy * resolution;
    vec2 base = floor(texel + 0.5);
    vec2 s = texel + 0.5 - base;
    base = (base - 0.5) / resolution;

    vec2 w0 = 4.0 - 3.0 * s;
    const float w1 = 7.0;
    vec2 w2 = 1.0 + 3.0 * s;
    vec2 p0 = base + ((3.0 - 2.0 * s) / w0 - 2.0) / resolution;
    vec2 p1 = base + ((3.0 + s) / w1) / resolution;
    vec2 p2 = base + (s / w2 + 2.0) / resolution;

    float sum = w0.y * (w0.x * compareShadowMap(p0, coord.z, index)
            + w1 * compareShadowMap(vec2(p1.x, p0.y), coord.z, index)
            + w2.x * compareShadowMap(vec2(p2.x, p0.y), coord.z, index))
        + w1 * (w0.x * compareShadowMap(vec2(p0.x, p1.y), coord.z, index)
            + w1 * compareShadowMap(p1, coord.z, index)
            + w2.x * compareShadowMap(vec2(p2.x, p1.y), coord.z, index))
        + w2.y * (w0.x * compareShadowMap(vec2(p0.x, p2.y), coord.z, index)
            + w1 * compareShadowMap(vec2(p1.x, p2.y), coord.z, index)
            + w2.x * compareShadowMap(p2, coord.z, index));
    return sum / 144.0;
}

const vec2 poissonDisk[16] = {
    vec2(-0.94201624, -0.39906216),
    vec2(0.94558609, -0.76890725),
    vec2(-0.094184101, -0.92938870),
    vec2(0.34495938, 0.29387760),
    vec2(-0.91588581, 0.45771432),
    vec2(-0.81544232, -0.87912464),
    vec2(-0.38277543, 0.27676845),
    vec2(0.97484398, 0.75648379),
    vec2(0.44323325, -0.97511554),
    vec2(0.53742981, -0.47373420),
    vec2(-0.26496911, -0.41893023),
    vec2(0.79197514, 0.19090188),
    vec2(-0.24188840, 0.99706507),
    vec2(-0.81409955, 0.91437590),
    vec2(0.19984126, 0.78641367),
    vec2(0.14383161, -0.14100790)
};

// How much the depth in a map changes within one unit
float shadowDepthScale(int index)
{
    mat4 matrix = scene.viewToCascadeProj[index];
    return length(vec3(matrix[0].z, matrix[1].z, matrix[2].z));
}

// Based on "Percentage-Closer Soft Shadows", Randima Fernando, NVIDIA Corporation
float shadowPCSS(vec3 coord, float resolution, int index)
{
    float mapWidth = scene.cascadeWidths[index];
    float lightSize = scene.lightViewPos.a;

    // Step 1 - blocker search
    float searchRadius = lightSize * 2.5 / mapWidth;
    int blockers = 0;
    float blockerDepth = 0;
    for (int i = 0; i < cBlockerSamples; ++i)
    {
        vec2 sampleCoord = clamp(coord.xy + poissonDisk[i] * searchRadius, 0.0, 0.9999);
        float depth = texelFetch(sampler2DArray(shadowMap, shadowSampler), ivec3(sampleCoord * resolution, index), 0).r;
        if (depth > coord.z) // closer to the light, the depth is reversed
        {
            blockers++;
            blockerDepth += depth;
        }
    }
    if (blockers == 0)
        return 1;

    // Step 2 - penumbra estimation. It grows with the distance to the blocker, by 1% for the usual size of the sun.
    float blockerDistance = (blockerDepth / blockers - coord.z) / shadowDepthScale(index);
    float radius = max(blockerDistance * lightSize / 800.0 / mapWidth, 1.5 / resolution);

    // Step 3 - percentage-closer filtering
    float shadow = 0.0;
    for (int i = 0; i < 16; ++i)
        shadow += compareShadowMap(coord.xy + radius * poissonDisk[i], coord.z, index);
    return shadow / 16.0;
}

float filterShadow(vec3 coord, float resolution, int index)
{
    if (cShadowSamples <= 1)
        return compareShadowMap(coord.xy, coord.z, index);
    // The texels of the far maps are larger, there the small filter is enough
    if (cShadowSamples > 4 && index == 0)
        return shadowTent5(coord, resolution, index);
    return shadowTent3(coord, resolution, index);
}

float cascadeShadow(vec3 viewPos, vec3 normal, float NdotL, float resolution, int index)
{
    // Against shadow acne: moves the position by one texel towards the light and along the normal, farther if the light
    // comes at a flat angle
    float texel = scene.cascadeWidths[index] / resolution;
    vec3 offset = scene.lightViewPos.xyz + normal * (0.5 + 1.5 * sqrt(1.0 - NdotL * NdotL));
    vec3 coord = (scene.viewToCascadeProj[index] * vec4(viewPos + offset * texel, 1.0)).xyz;

    // Inside, only people and creatures cast shadows. No floor stops these shadows, so without a limit they would
    // also lie on the storey below. Takes away what is cast from farther up, in two steps.
    float limit = scene.lightDiffuse.a;
    if (limit > 0)
    {
        limit *= shadowDepthScale(index);
        float lit = filterShadow(coord, resolution, index);
        if (lit < 1)
            lit += 1 - 0.5 * (filterShadow(coord + vec3(0, 0, 0.7 * limit), resolution, index)
                + filterShadow(coord + vec3(0, 0, limit), resolution, index));
        return lit;
    }

    return cPCSS ? shadowPCSS(coord, resolution, index) : filterShadow(coord, resolution, index);
}

// 1 in the sun and 0 in the shadow
float shadow(vec3 viewPos, vec3 viewNormal/*, Scene scene*/)
{
    if (!cEnableShadows || scene.cascadeWidths[0] == 0)
        return 1;
    vec3 normal = safeNormalize(viewNormal);
    float NdotL = min(dot(normal, scene.lightViewPos.xyz), 1.0);
    if (NdotL <= 0)
        return 0; // faces away from the sun
    float fade = 0;
    if (scene.shadowDistance > 0)
    {
        // Straight ahead, so shadows at the side of the screen reach as far as in its middle
        float fadeStart = cShadowFadeStart * scene.shadowDistance;
        fade = clamp((-viewPos.z - fadeStart) / max(scene.shadowDistance - fadeStart, 1.0), 0.0, 1.0);
        if (fade >= 1)
            return 1;
    }

    // The first map that contains the position. Its last part fades into the next one, and the last map into the light.
    float resolution = float(textureSize(sampler2DArrayShadow(shadowMap, shadowSampler), 0).x);
    float border = 1.0 - 8.0 / resolution;
    for (int i = 0; i < cShadowMapCount; ++i)
    {
        vec3 coord = (scene.viewToCascadeProj[i] * vec4(viewPos, 1.0)).xyz;
        vec3 center = abs(coord * 2.0 - 1.0);
        float edge = max(max(center.x, center.y), center.z);
        if (edge >= border)
            continue;
        float shadow = cascadeShadow(viewPos, normal, NdotL, resolution, i);
        float blend = clamp((edge - border) * 10.0 + 1.0, 0.0, 1.0);
        if (i + 1 == cShadowMapCount)
            fade = max(fade, blend);
        else if (blend > 0)
            shadow = mix(shadow, cascadeShadow(viewPos, normal, NdotL, resolution, i + 1), blend);
        return mix(shadow, 1, fade);
    }
    return 1;
}

#ifdef DEBUG_SHADOW
vec4 debugShadow(vec4 color)
{
    uint width = uint(scene.resolution.x)/4;
    for(int i=0; i<cShadowMapCount; ++i)
    {
        if (gl_FragCoord.x < width + width*i && gl_FragCoord.x > width*i && gl_FragCoord.y < width)
        {
            vec2 coord = (gl_FragCoord.xy-vec2(width*i,0))/width;
            ivec2 size = textureSize(sampler2DArray(shadowMap, shadowSampler), 0).xy;
            float depth = texelFetch(sampler2DArray(shadowMap, shadowSampler), ivec3(coord * size, i), 0).r;
            return vec4(vec3(depth),1);
        }
    }
    return color;
}
#endif
