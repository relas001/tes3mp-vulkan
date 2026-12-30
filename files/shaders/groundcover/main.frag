#pragma import_defines(DIFFUSE_MAP, NORMAL_MAP, ALPHA_TO_COVERAGE)

#define GROUNDCOVER

#include "lib/material/descriptors_frag.glsl"

layout(constant_id=1) const int alphaTestMode=0;
// see lib/material/alphatest.glsl
layout(constant_id=20) const int coverageSamples=1;

#include "lib/view/scene.glsl"
#include "lib/view/fog.glsl"
#include "lib/view/shadow.glsl"
#include "lib/view/normals.glsl"
#include "lib/material/alphatest.glsl"
#ifdef NORMAL_MAP
#include "lib/material/normalmap.glsl"
#include "lib/light/pointdiffuse.glsl"
#include "lib/view/screencoord.glsl"
#endif
#include "groundcover.settings"
#include "lib/light/limit.glsl"
#include "lib/math/normalize.glsl"

layout(location=0) in Inputs
{
#include "inout.glsl"
} frag_in;

layout(location=0) out vec4 outColor;

// The same for all models, see MWRender::Groundcover
const float alphaCutoff = 128.0 / 255.0;

void main()
{
    vec3 viewNormal = safeNormalize(frag_in.viewNormal);
#ifdef NORMAL_MAP
    mat3 frame = tangentFrame(viewNormal, dFdx(frag_in.viewPos), dFdy(frag_in.viewPos), dFdx(frag_in.texCoord),
        dFdy(frag_in.texCoord));
    vec3 mapNormal = perturbNormal(frame, texture(normalMap, frag_in.texCoord, scene.lodBias).xyz);
#endif

    outColor = texture(diffuseMap, frag_in.texCoord, scene.lodBias);
    outColor.a *= 1.0 - smoothstep(cGroundcoverFadeStart, cGroundcoverFadeEnd, length(frag_in.viewPos));
#ifdef ALPHA_TO_COVERAGE
    int coverage = alphaCoverage(outColor.a, alphaCutoff);
    if (coverage == 0)
        discard;
    gl_SampleMask[0] = coverageMask(coverage);
#else
    if (!alphaTest(outColor.a, alphaCutoff))
        discard;
#endif

    float shadowing = shadow(frag_in.viewPos, dot(viewNormal, scene.lightViewPos.xyz) < 0.0 ? -viewNormal : viewNormal);
#ifdef NORMAL_MAP
    vec2 screenCoord = scene.resolution.x > 0.0 && scene.resolution.y > 0.0 ? gl_FragCoord.xy / scene.resolution
        : viewPosToScreenCoord(frag_in.viewPos, scene.projection);
    vec3 lighting = limitLight(scene.ambient.xyz + pointLightDiffuse(screenCoord, mapNormal, frag_in.viewPos)
        + scene.lightDiffuse.xyz * surfaceLambert(scene.lightViewPos.xyz, mapNormal, frag_in.viewPos) * shadowing);
    writeNormal(mapNormal);
#else
    vec3 lighting = frag_in.lighting + frag_in.sunLight * shadowing;
    writeNormal(viewNormal);
#endif
    outColor.xyz = applyFog(outColor.xyz * lighting, fogDepth(frag_in.viewPos));
    outColor.a = 1.0;

#ifdef DEBUG_SHADOW
    outColor = debugShadow(outColor);
#endif
}
