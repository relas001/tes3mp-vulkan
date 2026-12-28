// Draws the finished image of the world to the screen

#include "postprocess/tonemap.glsl"

layout(location = 0) out vec4 outColor;

vec3 fetchClamped(ivec2 pixel, ivec2 last)
{
    return texelFetch(scene, clamp(pixel, ivec2(0), last), 0).rgb;
}

// AMD FidelityFX Contrast Adaptive Sharpening without scaling. Adds less where the contrast is already high, so the
// edges get no halos.
vec3 casSharpen(ivec2 pixel, float sharpness)
{
    ivec2 last = textureSize(scene, 0) - 1;
    //  a b c
    //  d e f
    //  g h i
    vec3 a = fetchClamped(pixel + ivec2(-1, -1), last);
    vec3 b = fetchClamped(pixel + ivec2(0, -1), last);
    vec3 c = fetchClamped(pixel + ivec2(1, -1), last);
    vec3 d = fetchClamped(pixel + ivec2(-1, 0), last);
    vec3 e = texelFetch(scene, pixel, 0).rgb;
    vec3 f = fetchClamped(pixel + ivec2(1, 0), last);
    vec3 g = fetchClamped(pixel + ivec2(-1, 1), last);
    vec3 h = fetchClamped(pixel + ivec2(0, 1), last);
    vec3 i = fetchClamped(pixel + ivec2(1, 1), last);

    // Soft minimum and maximum: the cross plus the whole square
    vec3 mnRGB = min(min(min(d, e), min(f, b)), h);
    vec3 mnRGB2 = min(mnRGB, min(min(a, c), min(g, i)));
    mnRGB += mnRGB2;
    vec3 mxRGB = max(max(max(d, e), max(f, b)), h);
    vec3 mxRGB2 = max(mxRGB, max(max(a, c), max(g, i)));
    mxRGB += mxRGB2;

    // The distance to black or white limits how much can be added
    vec3 ampRGB = clamp(min(mnRGB, 2.0 - mxRGB) / max(mxRGB, vec3(1e-5)), 0.0, 1.0);
    ampRGB = sqrt(ampRGB);

    // The filter is 0 w 0 / w 1 w / 0 w 0. AMD uses -1/8 to -1/5 here, but starting at 0 makes it possible to
    // choose less.
    float peak = -0.2 * clamp(sharpness, 0.0, 1.0);
    vec3 wRGB = ampRGB * peak;
    vec3 rcpWeightRGB = 1.0 / (1.0 + 4.0 * wRGB);
    vec3 window = b + d + f + h;
    return clamp((window * wRGB + e) * rcpWeightRGB, 0.0, 1.0);
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec3 color;
    if (gammaContrast.z > 0.0)
        color = casSharpen(pixel, gammaContrast.z);
    else
    {
        color = texelFetch(scene, pixel, 0).rgb;
        if (gammaContrast.w < 0.5)
        {
            setUpColor(gl_FragCoord.xy / vec2(textureSize(scene, 0)));
            color = mapColor(color);
        }
    }
    // SDL3 has no gamma ramps, so these two settings are applied here. Same formula as
    // SDLUtil::VideoWrapper::setGammaContrast. Everything is 0 until the buffer is filled.
    float gamma = gammaContrast.x > 0.0 ? gammaContrast.x : 1.0;
    float contrast = gammaContrast.y > 0.0 ? gammaContrast.y : 1.0;
    if (gamma != 1.0 || contrast != 1.0)
        color = pow(clamp((color - 0.5) * contrast + 0.5, 0.0, 1.0), vec3(1.0 / gamma));
    outColor = vec4(color, 1.0);
}
