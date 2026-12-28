// Exposure, bloom and tonemapping of the finished image of the world. Used by output.frag and tonemap.comp.

layout(set = 0, binding = 0) uniform sampler2D scene;

layout(set = 0, binding = 1) uniform OutputParams
{
    vec4 gammaContrast; // x = gamma, y = contrast, z = sharpness (0..1), w = tonemap.comp has already run
    // x = exposure, y = curve (0 = none, 1 = Reinhard, 2 = ACES, 3 = AgX, 4 = Hable), z = auto exposure, w = HDR
    vec4 tonemap;
    vec4 autoRange; // x and y = limits of the auto exposure, z = bloom intensity per level, w = bloom
};
// average brightness of the frame, 1x1
layout(set = 0, binding = 2) uniform sampler2D eyeAdaptation;
// linear colour, all levels added up
layout(set = 0, binding = 3) uniform sampler2D bloomImage;

// The lighting of Morrowind is in gamma space, so the colour is converted to linear and back. ACES is the
// approximation by Krzysztof Narkowicz, AgX the one by Benjamin Wrensch and Hable the curve of Uncharted 2.
float gExposure = 1.0;
vec3 gBloom = vec3(0.0);

vec3 tonemapReinhard(vec3 x)
{
    float l = dot(x, vec3(0.2126, 0.7152, 0.0722));
    float mapped = l * (1.0 + l / 16.0) / (1.0 + l);
    return x * (mapped / max(l, 1e-5));
}

vec3 tonemapAces(vec3 x)
{
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

vec3 hablePartial(vec3 x)
{
    const float A = 0.15, B = 0.50, C = 0.10, D = 0.20, E = 0.02, F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

vec3 tonemapHable(vec3 x)
{
    return hablePartial(x * 2.0) / hablePartial(vec3(11.2));
}

vec3 agxContrast(vec3 x)
{
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

vec3 tonemapAgx(vec3 x)
{
    const mat3 inset = mat3(0.842479062253094, 0.0423282422610123, 0.0423756549057051, 0.0784335999999992,
        0.878468636469772, 0.0784336, 0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const mat3 outset = mat3(1.19687900512017, -0.0528968517574562, -0.0529716355144438, -0.0980208811401368,
        1.15190312990417, -0.0980434501171241, -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    const float minEv = -12.47393;
    const float maxEv = 4.026069;
    vec3 v = inset * max(x, vec3(1e-10));
    v = clamp(log2(v), minEv, maxEv);
    v = (v - minEv) / (maxEv - minEv);
    v = agxContrast(v);
    return clamp(outset * v, 0.0, 1.0);
}

vec3 mapColor(vec3 c)
{
    if (tonemap.w < 0.5)
        return c;
    vec3 linear = (pow(max(c, vec3(0.0)), vec3(2.2)) + gBloom) * gExposure;
    int curve = int(tonemap.y + 0.5);
    if (curve == 3)
        return tonemapAgx(linear);
    vec3 mapped;
    if (curve == 1)
        mapped = tonemapReinhard(linear);
    else if (curve == 2)
        mapped = tonemapAces(linear);
    else if (curve == 4)
        mapped = tonemapHable(linear);
    else
        mapped = clamp(linear, 0.0, 1.0);
    return pow(clamp(mapped, 0.0, 1.0), vec3(1.0 / 2.2));
}

// Everything mapColor() needs. uv is the place in the image.
void setUpColor(vec2 uv)
{
    gExposure = tonemap.x > 0.0 ? tonemap.x : 1.0;
    if (tonemap.w > 0.5 && tonemap.z > 0.5)
    {
        // The average is a geometric mean in gamma space. A normal day has about 0.06 here and keeps its brightness.
        // The cube root adapts only a part of the way, so dark places still look darker than bright ones.
        float average = pow(max(texelFetch(eyeAdaptation, ivec2(0), 0).r, 1e-4), 2.2);
        gExposure *= clamp(pow(0.06 / average, 1.0 / 3.0), autoRange.x, max(autoRange.x, autoRange.y));
    }
    if (tonemap.w > 0.5 && autoRange.w > 0.5)
        gBloom = textureLod(bloomImage, uv, 0.0).rgb * autoRange.z;
}
