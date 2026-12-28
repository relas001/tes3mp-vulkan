#pragma import_defines(GLOW_MAP, DIFFUSE_MAP, MATERIAL)

#include "lib/material/descriptors_frag.glsl"
#include "lib/view/scene.glsl"

layout(location=0) in Inputs
{
#include "lib/inout_texcoord.glsl"
} frag_in;

layout(location=0) out vec4 outColor;

void main()
{
    vec4 phase = texture(glowMap, frag_in.texCoord);
    vec4 mask = texture(diffuseMap, frag_in.texCoord);
    // As in OpenMW 0.47. The alpha of the emissive colour is the shadow blend.
    vec3 blendedLayer = phase.rgb * material.emissive.rgb * material.emissive.a;
    outColor = vec4(blendedLayer + scene.skyColor.xyz, scene.skyColor.a * material.diffuse.a * mask.a);
}

