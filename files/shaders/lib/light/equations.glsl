#ifndef LIB_LIGHT_EQUATIONS
#define LIB_LIGHT_EQUATIONS

#include "light.settings"

float lambert(vec3 light, vec3 normal)
{
    return max(dot(normal, light),0.0);
}

// Grass is lit from both sides
float surfaceLambert(vec3 light, vec3 normal, vec3 viewPos)
{
#ifdef GROUNDCOVER
    float value = dot(normal, light);
    float eyeCosine = dot(normalize(viewPos), normal);
    if (value < 0.0)
    {
        value = -value;
        eyeCosine = -eyeCosine;
    }
    return value * clamp(1.0 - 5.6 * eyeCosine, 0.3, 1.0);
#else
    return lambert(light, normal);
#endif
}

// As in OpenMW 0.47 (lighting_util.glsl): the light has its full strength up to its radius and fades to nothing at
// twice the radius
float quickstep(float x)
{
    x = clamp(x, 0.0, 1.0);
    x = 1.0 - x*x;
    x = 1.0 - x*x;
    return x;
}

float lightRange(float radius)
{
    return 2.0 * radius;
}

float attenuate(float radius, float attenuationRadius, float distance)
{
    float value = 0;
    if (LightAttenuation_UseConstant)
        value += LightAttenuation_ConstantValue;
    if (LightAttenuation_UseLinear)
    {
        float r = attenuationRadius * LightAttenuation_LinearRadiusMult;
        float attenuation = LightAttenuation_LinearValue;
        if (LightAttenuation_LinearMethod == 1)
            attenuation /= r;
        if (LightAttenuation_LinearMethod == 2)
            attenuation /= r * r;
        value += attenuation * distance;
    }
    if (LightAttenuation_UseQuadratic)
    {
        float r = attenuationRadius * LightAttenuation_QuadraticRadiusMult;
        float attenuation = LightAttenuation_QuadraticValue;
        if (LightAttenuation_QuadraticMethod == 1)
            attenuation /= r;
        if (LightAttenuation_QuadraticMethod == 2)
            attenuation /= r * r;
        value += attenuation * distance * distance;
    }
    return clamp(1.0 / value, 0.0, 1.0) * (1.0 - quickstep(distance / max(radius, 1e-4) - 1.0));
}

#endif
