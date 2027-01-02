#pragma import_defines (NORMAL, PARTICLE, COLOR, TEXCOORD, DIFFUSE_MAP, DARK_MAP, DETAIL_MAP, DECAL_MAP, GLOW_MAP, BUMP_MAP, ENV_MAP, MATERIAL, ALPHA_TO_COVERAGE, NORMAL_MAP, PARALLAX, SPECULAR_MAP)

#include "lib/material/descriptors_frag.glsl"

layout(constant_id=0) const int numUvSets=1;
layout(constant_id=1) const int alphaTestMode=0;
layout(constant_id=2) const int colorMode=0;
// 0: Morrowind, its materials have no highlights. 1: newer model files. 2 and 3: models with the lit and the unlit
// shader of Fallout 3.
layout(constant_id=3) const int materialMode=0;
// see lib/material/alphatest.glsl
layout(constant_id=20) const int coverageSamples=1;
layout(constant_id=21) const bool adjustCoverage=false;
// 1 if only the depth is drawn, for the shadow maps. 2 if the material is also transparent.
layout(constant_id=22) const int depthPass=0;
// see Pipeline::Options
layout(constant_id=23) const bool opaqueAlpha=false;
// The part of a blended object that is drawn, see Pipeline::BlendedPart. 0: has no parts, 1: both at once, 2: the solid
// one with depth, 3: the soft one without depth.
layout(constant_id=24) const int blendedPart=0;
layout(constant_id=START_UVSET_CONSTANTS+DIFFUSE_UNIT) const int diffuseUV=0;
layout(constant_id=START_UVSET_CONSTANTS+DARK_UNIT) const int darkUV=0;
layout(constant_id=START_UVSET_CONSTANTS+DETAIL_UNIT) const int detailUV=0;
layout(constant_id=START_UVSET_CONSTANTS+DECAL_UNIT) const int decalUV=0;
layout(constant_id=START_UVSET_CONSTANTS+GLOW_UNIT) const int glowUV=0;
layout(constant_id=START_UVSET_CONSTANTS+BUMP_UNIT) const int bumpUV=0;

#include "lib/view/scene.glsl"
#include "lib/view/env.glsl"
#include "lib/view/fog.glsl"
#include "lib/view/shadow.glsl"
#include "lib/view/dither.glsl"
#include "lib/view/normals.glsl"
#include "lib/object/object.glsl"
#include "lib/material/alphatest.glsl"
#include "lib/material/terms.glsl"
#include "lib/math/spheremap.glsl"
#include "lib/math/normalize.glsl"
#include "lib/light/directional.glsl"
#include "lib/light/stage.glsl"
#ifdef FRAGMENT_LIGHTING
#include "lib/light/pointdiffuse.glsl"
#include "lib/view/screencoord.glsl"
#endif

layout(location=0) in Inputs
{
#include "lib/inout.glsl"
} frag_in;

#ifdef FRAGMENT_LIGHTING
// For the light grid. Views without a resolution, like the inventory preview, use the projection instead.
vec2 fragmentScreenCoord()
{
    if (scene.resolution.x > 0.0 && scene.resolution.y > 0.0)
        return gl_FragCoord.xy / scene.resolution;
    return viewPosToScreenCoord(frag_in.viewPos, scene.projection);
}
#endif

// Normal and specular maps use the UVs of the diffuse map
#if defined(NORMAL) && defined(TEXCOORD) && !defined(PARTICLE)
#ifdef NORMAL_MAP
#define USE_NORMAL_MAP 1
#include "lib/material/normalmap.glsl"
#endif
#ifdef SPECULAR_MAP
#define USE_SPECULAR_MAP 1
#endif
#endif

layout(location=0) out vec4 outColor;

#ifndef PARTICLE
// Solid materials have no fragment shader in the depth pass, so this one is only used if there can be holes
void drawDepth()
{
#ifdef ALPHA_TO_COVERAGE
    gl_SampleMask[0] = -1;
#endif
    float alpha = 1.0;
#ifdef DIFFUSE_MAP
    // Without anisotropic filtering, it would take half of the time of the whole pass
    vec2 uv = frag_in.texCoord[diffuseUV].st;
    float level = mipLevel(diffuseMap, uv);
    alpha = textureLod(diffuseMap, uv, level).a;
    if (adjustCoverage)
        alpha *= coveragePreservingAlphaScale(level);
#endif
#ifdef DARK_MAP
    alpha *= texture(darkMap, frag_in.texCoord[darkUV]).a;
#endif
#ifdef COLOR
    float materialAlpha = getDiffuse(frag_in.color).a;
#else
    float materialAlpha = getDiffuse(vec4(1)).a;
#endif
    alpha *= object.alpha >= 0.0 && object.alpha < 1.0 ? object.alpha : materialAlpha;
#ifdef MATERIAL
    if (!alphaTest(alpha, material.alphaTestCutoff))
        discard;
#endif
    // Things that are more than half transparent have no shadow, that includes invisible people
    if (depthPass == 2 && alpha < 0.5)
        discard;
}
#endif

vec3 pixelLight(vec3 pointLight, vec3 sunLight, vec4 vertexColor, vec3 emissiveTex, bool transparentObject)
{
    if (transparentObject)
        return limitLight(scene.ambient.xyz + pointLight + sunLight);
    return limitLight(materialLight(pointLight, vertexColor, emissiveTex) + sunLight * getDiffuse(vertexColor).xyz);
}

void main()
{
#ifndef PARTICLE
    if (depthPass != 0)
    {
        drawDepth();
        return;
    }
    // Chameleon and invisibility, like TransparencyUpdater in OpenMW 0.47: a white material with the alpha of the
    // object. See also MWRender::setTransparency.
    bool transparentObject = object.alpha >= 0.0 && object.alpha < 1.0;
#else
    bool transparentObject = false;
#endif
// The vertex colour of particles is their own colour
#if defined(COLOR) || defined(PARTICLE)
    vec4 vertexColor = frag_in.color;
#else
    vec4 vertexColor = vec4(1);
#endif

#ifdef NORMAL
    vec3 geometryNormal = safeNormalize(frag_in.viewNormal);
    vec3 viewNormal = geometryNormal;
#endif
#if defined(USE_NORMAL_MAP) || defined(USE_SPECULAR_MAP)
    // Get the derivatives before the first discard, they are undefined after it
    vec2 mapUV = frag_in.texCoord[diffuseUV].st;
    vec2 mapDuv1 = dFdx(mapUV) * exp2(scene.lodBias);
    vec2 mapDuv2 = dFdy(mapUV) * exp2(scene.lodBias);
#endif
#ifdef USE_NORMAL_MAP
    mat3 frame = tangentFrame(geometryNormal, dFdx(frag_in.viewPos), dFdy(frag_in.viewPos), mapDuv1, mapDuv2);
    vec4 normalTex = texture(normalMap, mapUV, scene.lodBias);
#ifdef PARALLAX
    mapUV += parallaxOffset(frame, frag_in.viewPos, normalTex.a);
    normalTex = textureGrad(normalMap, mapUV, mapDuv1, mapDuv2);
#endif
    viewNormal = perturbNormal(frame, normalTex.xyz);
#endif
#ifdef NORMAL
    writeNormal(viewNormal);
#endif

#ifdef DIFFUSE_MAP
#if defined(USE_NORMAL_MAP) && defined(PARALLAX)
    outColor = textureGrad(diffuseMap, mapUV, mapDuv1, mapDuv2);
#else
    outColor = texture(diffuseMap, frag_in.texCoord[diffuseUV].st, scene.lodBias);
#endif
    if (adjustCoverage)
        outColor.a *= coveragePreservingAlphaScale(max(0.0, mipLevel(diffuseMap, frag_in.texCoord[diffuseUV].st) + scene.lodBias));
#else
    outColor = vec4(1);
#endif
#ifdef DARK_MAP
    outColor *= texture(darkMap, frag_in.texCoord[darkUV], scene.lodBias);
#endif
#ifdef DETAIL_MAP
    outColor.xyz *= texture(detailMap, frag_in.texCoord[detailUV], scene.lodBias).xyz * 2;
#endif

    // The alpha of the material counts as well
    float alpha = outColor.a * (transparentObject ? object.alpha : getDiffuse(vertexColor).a);
#ifdef MATERIAL
#if defined(ALPHA_TO_COVERAGE) && !defined(PARTICLE)
    int sampleMask = -1;
    if (transparentObject)
    {
        if (!alphaTest(alpha, material.alphaTestCutoff))
            discard;
    }
    else
    {
        int coverage = alphaCoverage(alpha, material.alphaTestCutoff);
        if (coverage == 0)
            discard;
        sampleMask = coverageMask(coverage);
    }
    gl_SampleMask[0] = sampleMask;
#else
    if (!alphaTest(alpha, material.alphaTestCutoff))
        discard;
#endif
#endif

    // The effects see the depth, and the sky behind the soft edge of a leaf must not belong to the tree
    if (blendedPart != 0 && !opaqueAlpha && scene.solidAlpha > 0.0)
    {
#ifdef PARTICLE
        alpha *= object.alpha;
#endif
        // Only in front of the sun everything has a depth, because its glow depends on how much of it is hidden
        bool hidesSun = dot(normalize(frag_in.viewPos), scene.lightViewPos.xyz) > scene.sunDisc;
        if (blendedPart == 3)
        {
            if (!transparentObject && (hidesSun || alpha >= scene.solidAlpha))
                discard;
        }
        else if (!hidesSun)
        {
            float limit = scene.solidAlpha;
            // These are drawn only once, so they just lose what is hard to see. Without an alpha test, the empty
            // corners of the leaves would have a depth too.
            if (blendedPart == 1 || transparentObject)
                limit *= 0.2 * (transparentObject ? object.alpha : 1.0);
            if (alpha < limit)
                discard;
        }
    }

#ifdef DECAL_MAP
    vec4 decalTex = texture(decalMap, frag_in.texCoord[decalUV], scene.lodBias);
    outColor.xyz = mix(outColor.xyz, decalTex.xyz, decalTex.a);
#endif

#ifdef NORMAL
#ifdef USE_NORMAL_MAP
    vec2 envUV = sphereMapCoord(frag_in.viewPos, viewNormal);
#else
    vec2 envUV = frag_in.envUV;
#endif
    float envLuma = 1.0;
#if defined(BUMP_MAP) && defined(TEXCOORD) && defined(MATERIAL)
    // Bump maps only change the reflections. The sign is for v, which points down.
    vec3 bumpTex = texture(bumpMap, frag_in.texCoord[bumpUV]).xyz;
    envUV += vec2(dot(bumpTex.xy, material.bumpMapMatrix.xy), -dot(bumpTex.xy, material.bumpMapMatrix.zw));
    envLuma = clamp(bumpTex.z * material.envMapLumaBias.x + material.envMapLumaBias.y, 0.0, 1.0);
#endif
    vec3 reflection = vec3(0);
    if (object.envColor.w != 0)
        reflection += texture(sceneEnv, vec3(envUV, envIndex(scene.time))).xyz * object.envColor.xyz;
#ifdef ENV_MAP
    reflection += texture(envMap, envUV).xyz;
#endif
    reflection *= envLuma;
    if (cLightEnvMaps)
        outColor.xyz += reflection;

    // The shadow only needs the normal of the model
    float shadowing = shadow(frag_in.viewPos, geometryNormal);
#else
    float shadowing = 1.0;
#endif

#ifdef GLOW_MAP
    vec3 glow = texture(glowMap, frag_in.texCoord[glowUV], scene.lodBias).xyz;
    vec3 emissiveTex = materialMode == 2 ? glow : vec3(1);
#else
    vec3 emissiveTex = vec3(1);
#endif

#ifdef FRAGMENT_LIGHTING
    vec3 light = pixelLight(pointLightDiffuse(fragmentScreenCoord(), viewNormal, frag_in.viewPos),
        directionalDiffuse(viewNormal) * shadowing, vertexColor, emissiveTex, transparentObject);
#else
    vec3 light = frag_in.lighting + frag_in.sunLight * shadowing;
#ifdef NORMAL
    if (materialMode == 2)
        light = pixelLight(
            frag_in.lighting, directionalDiffuse(viewNormal) * shadowing, vertexColor, emissiveTex, transparentObject);
#endif
#endif

    if (transparentObject)
        outColor *= vec4(light, object.alpha);
    else if (materialMode == 3)
        outColor *= getDiffuse(vertexColor);
    else
        outColor *= vec4(light, clamp(getDiffuse(vertexColor).a, 0.0, 1.0));
#ifdef PARTICLE
    outColor.a *= object.alpha;
#endif

#ifdef NORMAL
    if (!cLightEnvMaps)
        outColor.xyz += reflection;
#endif
#ifdef GLOW_MAP
    if (materialMode != 2)
        outColor.xyz += glow;
#endif

#if defined(NORMAL) && !defined(PARTICLE)
    // Transparent objects have a white material without highlights
    if (!transparentObject)
    {
        vec3 specularColor = vec3(0);
        float shininess = 0;
#ifdef USE_SPECULAR_MAP
        // The shininess is in the alpha channel
        vec4 specularTex = textureGrad(specularMap, mapUV, mapDuv1, mapDuv2);
        specularColor = specularTex.xyz;
        shininess = specularTex.a * 255.0;
#elif defined(MATERIAL)
        if (materialMode == 1 || materialMode == 2)
        {
            specularColor = material.specular.xyz;
            shininess = material.shininess;
#ifdef USE_NORMAL_MAP
            if (materialMode == 2)
                specularColor *= normalTex.a;
#endif
        }
#endif
        if (specularColor != vec3(0.0))
            outColor.xyz += directionalSpecular(viewNormal, normalize(frag_in.viewPos), shininess) * specularColor * shadowing;
    }
#endif
    outColor.xyz = applyFog(outColor.xyz, fogDepth(frag_in.viewPos));
    if (opaqueAlpha)
        outColor.a = 1.0;

#ifdef DEBUG_SHADOW
    outColor = debugShadow(outColor);
#endif
}
