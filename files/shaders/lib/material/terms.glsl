#include "lib/light/limit.glsl"

vec4 getDiffuse(vec4 vertexColor)
{
    if (colorMode == 2)
        return vertexColor;
#ifdef MATERIAL
    return material.diffuse;
#else
    return vec4(1);
#endif
}
vec3 getAmbient(vec4 vertexColor)
{
    if (colorMode == 2)
        return vertexColor.xyz;
#ifdef MATERIAL
    return material.ambient.xyz;
#else
    return vec3(1);
#endif
}
vec3 getEmission(vec4 vertexColor)
{
    if (colorMode == 1)
        return vertexColor.xyz;
#ifdef MATERIAL
    return material.emissive.xyz;
#else
    return vec3(0);
#endif
}

// Without the sun
vec3 materialLight(vec3 pointLight, vec4 vertexColor, vec3 emissiveTex)
{
    return scene.ambient.xyz * getAmbient(vertexColor) + pointLight * getDiffuse(vertexColor).xyz
        + getEmission(vertexColor) * emissiveTex;
}
