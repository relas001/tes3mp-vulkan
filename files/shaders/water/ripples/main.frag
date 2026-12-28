#pragma import_defines(DIFFUSE_MAP)

#include "lib/material/descriptors_frag.glsl"
#include "lib/view/scene.glsl"
#include "lib/view/screencoord.glsl"
#include "lib/view/shadow.glsl"
#include "lib/view/fog.glsl"
#include "lib/light/pointdiffuse.glsl"
#include "lib/light/directional.glsl"
#include "lib/light/limit.glsl"

layout(location=0) in Inputs
{
    vec3 viewPos;
    vec2 texCoord;
    float alpha;
} frag_in;

layout(location=0) out vec4 outColor;

void main()
{
    vec4 color = texture(diffuseMap, frag_in.texCoord);

    vec3 viewNormal = normalize((vec4(0, 0, 1, 0) * scene.invView).xyz);
    vec3 light = scene.ambient.xyz + pointLightDiffuse(gl_FragCoord.xy / scene.resolution, viewNormal, frag_in.viewPos);
    vec3 sunLight = directionalDiffuse(viewNormal) * shadow(frag_in.viewPos, viewNormal);

    outColor = vec4(color.xyz * limitLight(light, sunLight), color.a * frag_in.alpha);
    outColor.xyz = applyFog(outColor.xyz, fogDepth(frag_in.viewPos));
}
