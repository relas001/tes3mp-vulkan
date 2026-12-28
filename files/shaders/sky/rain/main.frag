#pragma import_defines(DIFFUSE_MAP)

#include "lib/material/descriptors_frag.glsl"
#include "lib/view/scene.glsl"
#include "lib/view/fog.glsl"

layout(location=0) in Inputs
{
    vec3 viewPos;
    vec2 texCoord;
    vec4 color;
} frag_in;

layout(location=0) out vec4 outColor;

void main()
{
    outColor = texture(diffuseMap, frag_in.texCoord) * frag_in.color;
    outColor.xyz = applyFog(outColor.xyz, fogDepth(frag_in.viewPos));
}
