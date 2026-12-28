//constexpr int alphaTestMode;
bool alphaTest(const float alpha, const float cutoff)
{
    if (alphaTestMode == 1 && alpha >= cutoff)
        return false;
    if (alphaTestMode == 2 && alpha != cutoff)
        return false;
    if (alphaTestMode == 3 && alpha > cutoff)
        return false;
    if (alphaTestMode == 4 && alpha <= cutoff)
        return false;
    if (alphaTestMode == 5 && alpha == cutoff)
        return false;
    if (alphaTestMode == 6 && alpha < cutoff)
        return false;
    if (alphaTestMode == 7)
        return false;
    return true;
}

// Smooth edges for the alpha test with MSAA (alpha to coverage). VSG replaces the multisample state of pipelines,
// so alphaToCoverageEnable can't be used and the shader writes the mask.
// Views without MSAA only use bit 0 of the mask. coverageMask sets it at half of the coverage, which is about the
// same as the normal test.
#ifdef ALPHA_TO_COVERAGE
// How much of the pixel is covered. The edge is one pixel wide.
float alphaCoverageFraction(const float alpha, const float cutoff)
{
    float coverage = (alpha - clamp(cutoff, 0.0001, 0.9999)) / max(fwidth(alpha), 0.0001) + 0.5;
    if (alphaTestMode == 1 || alphaTestMode == 3)
        coverage = 1.0 - coverage;
    return clamp(coverage, 0.0, 1.0);
}

int alphaCoverage(const float alpha, const float cutoff)
{
    return int(alphaCoverageFraction(alpha, cutoff) * float(coverageSamples) + 0.5);
}

// starts in the middle, see above
int coverageMask(const int count)
{
    int all = (1 << coverageSamples) - 1;
    int start = (coverageSamples / 2 + 1) % coverageSamples;
    int mask = (1 << count) - 1;
    return ((mask << start) | (mask >> (coverageSamples - start))) & all;
}
#endif

float mipLevel(const sampler2D map, const vec2 uv)
{
    vec2 texels = uv * vec2(textureSize(map, 0));
    vec2 dx = dFdx(texels);
    vec2 dy = dFdy(texels);
    return 0.5 * log2(max(dot(dx, dx), dot(dy, dy)));
}

// Smaller mip levels have less alpha, which makes distant leaves disappear. The same as in OpenMW 0.47.
//constexpr bool adjustCoverage;
float coveragePreservingAlphaScale(const float level)
{
    return 1.0 + max(level, 0.0) * 0.25;
}
