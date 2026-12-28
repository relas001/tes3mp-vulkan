#include "equations.glsl"

vec3 directionalDiffuse(vec3 viewNormal)
{
    return scene.lightDiffuse.xyz * lambert(scene.lightViewPos.xyz, viewNormal);
}

// Highlights (Blinn-Phong), only the sun makes them
vec3 directionalSpecular(vec3 viewNormal, vec3 viewDirection, float shininess)
{
    vec3 lightDir = scene.lightViewPos.xyz;
    if (dot(viewNormal, lightDir) <= 0.0)
        return vec3(0.0);
    vec3 halfVec = normalize(lightDir - viewDirection);
    return pow(max(dot(viewNormal, halfVec), 0.0), max(1e-4, shininess)) * scene.lightSpecular.xyz;
}
