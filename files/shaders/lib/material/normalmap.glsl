// The models have no tangents, so they are made from the derivatives (cotangent frame by Christian Schüler). The sign
// of the determinant depends on the screen axes and the side of the face.
// Returns the directions of u, v and the normal. The first two are 0 without usable UVs.
mat3 tangentFrame(vec3 normal, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2)
{
    vec3 dp2perp = cross(dp2, normal);
    vec3 dp1perp = cross(normal, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 bitangent = dp2perp * duv1.y + dp1perp * duv2.y;
    float lengthSq = max(dot(tangent, tangent), dot(bitangent, bitangent));
    if (!(lengthSq > 1e-30))
        return mat3(vec3(0.0), vec3(0.0), normal);
    float scale = (dot(cross(dp1, dp2), normal) < 0.0 ? -1.0 : 1.0) * inversesqrt(lengthSq);
    return mat3(tangent * scale, bitangent * scale, normal);
}

// The green channel points down in the texture (DirectX convention), as in OpenMW 0.47
vec3 perturbNormal(mat3 frame, vec3 texel)
{
    vec3 normal = texel * 2.0 - 1.0;
    // Formats with two channels have no blue
    if (texel.z == 0.0)
        normal.z = sqrt(max(0.0, 1.0 - dot(normal.xy, normal.xy)));
    normal = frame * normal;
    float lengthSq = dot(normal, normal);
    return lengthSq > 1e-12 ? normal * inversesqrt(lengthSq) : frame[2];
}

// Parallax mapping, the height is in the alpha channel of the normal map
vec2 parallaxOffset(mat3 frame, vec3 viewPos, float height)
{
    return (normalize(-viewPos) * frame).xy * (height * 0.04 - 0.02);
}
