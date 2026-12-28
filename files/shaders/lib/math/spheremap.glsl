// Texture coordinates for a sphere map. View space points up, v points down.
vec2 sphereMapCoord(vec3 viewPos, vec3 viewNormal)
{
    vec3 r = reflect(normalize(viewPos), viewNormal);
    vec2 coord = r.xy / (2.0 * length(r + vec3(0, 0, 1)));
    return vec2(0.5 + coord.x, 0.5 - coord.y);
}
