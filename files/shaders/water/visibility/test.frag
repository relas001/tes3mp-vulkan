// Marks the tiles of the screen where the water is in front of everything else
#include "lib/sets.glsl"
#include "lib/view/scene.glsl"
#include "data.glsl"

layout(early_fragment_tests) in;

layout(std430, set=TEXTURE_SET, binding=0) buffer Visibility
{
    WaterVisibilityData data;
};

void main()
{
    uvec2 tile = min(uvec2(gl_FragCoord.xy / scene.resolution * float(waterTiles)), uvec2(waterTiles - 1));
    uint index = tile.y * uint(waterTiles) + tile.x;
    // The tiles are much bigger than a pixel, so most of the time there's nothing left to do. All pixels write the same
    // value, so this needs no atomic functions. They are very slow on some cards if many pixels use the same address.
    if (data.water[index] == 0u)
        data.water[index] = 1u;
}
