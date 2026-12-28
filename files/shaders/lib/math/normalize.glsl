#ifndef LIB_MATH_NORMALIZE
#define LIB_MATH_NORMALIZE

// Some models have normals without a length. normalize() makes NaN out of them, which ends up as black spots.
vec3 safeNormalize(vec3 v)
{
    return v * inversesqrt(max(dot(v, v), 1e-20));
}

#endif
