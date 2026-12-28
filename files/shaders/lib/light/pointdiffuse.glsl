#include "equations.glsl"
#include "select.glsl"
#include "pointlights.glsl"

const float cNearLightDistance = 2048.0; // the same as in View::CollectLights

vec3 lightDiffuse(PointLight light, vec3 viewNormal, vec3 viewPos)
{
    vec3 lightVec = light.position - viewPos;
    float d = length(lightVec);
    if (d > lightRange(light.radius))
        return vec3(0);
    return (light.color * surfaceLambert(lightVec/d, viewNormal, viewPos) + light.ambient)
        * attenuate(light.radius, light.attenuationRadius, d);
}

vec3 pointLightDiffuse(vec2 screenCoord, vec3 viewNormal, vec3 viewPos)
{
    vec3 diffuse = vec3(0);
    uint tileIndex = min(selectTile(screenCoord, viewPos.z), uint(lightGrid.length() - 1));
    uint count = min(min(uint(lightCount), lightGrid[tileIndex].count), pointLights.length());
    uint offset = lightGrid[tileIndex].offset;
    for (uint l=0; l<count; ++l)
    {
        uint lightIndex = min(lightIndexList[min(offset+l, lightIndexList.length()-1)], pointLights.length()-1);
        diffuse += lightDiffuse(pointLights[lightIndex], viewNormal, viewPos);
    }
    return diffuse;
}

// The light grid only covers the screen. A large triangle can have corners far outside, for those go through all lights
// around the camera. Otherwise the light on walls would change when the camera turns.
vec3 vertexLightDiffuse(vec4 clipPos, vec3 viewNormal, vec3 viewPos)
{
    bool onScreen = clipPos.w > 0.0 && all(lessThanEqual(abs(clipPos.xy), vec2(clipPos.w)));
    if (onScreen || dot(viewPos, viewPos) > cNearLightDistance * cNearLightDistance)
        return pointLightDiffuse(clipPos.xy / clipPos.w * 0.5 + 0.5, viewNormal, viewPos);

    vec3 diffuse = vec3(0);
    uint count = min(uint(nearLightCount), pointLights.length());
    for (uint i=0; i<count; ++i)
        diffuse += lightDiffuse(pointLights[i], viewNormal, viewPos);
    return diffuse;
}
