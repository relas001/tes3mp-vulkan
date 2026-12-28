#ifndef LIB_LIGHT_LIMIT
#define LIB_LIGHT_LIMIT

#include "material.settings"
#include "lighting.settings"

vec3 limitLight(vec3 light)
{
    return cClampLighting ? clamp(light, 0.0, 1.0) : max(light, 0.0);
}

// OpenMW 0.47 limits the light per vertex before it adds the sun, and the light per pixel afterwards
vec3 limitLight(vec3 light, vec3 sunLight)
{
#ifdef PER_PIXEL_LIGHTING
    return limitLight(light + sunLight);
#else
    return limitLight(light) + sunLight;
#endif
}

#endif
