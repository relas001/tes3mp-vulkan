// See View::createLightData
struct PointLight
{
    vec3 color;
    float ambient; // light on surfaces in all directions
    vec3 position;
    float radius;
    float attenuationRadius; // only different from the radius for spells
};

layout(std430, set=VIEW_SET, binding=VIEW_LIGHTS_BINDING) readonly buffer Lights {
    float lightCount;
    float nearLightCount; // the first ones in the list, see vertexLightDiffuse
    PointLight pointLights[];
};
