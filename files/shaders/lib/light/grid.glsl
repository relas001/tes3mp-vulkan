struct LightGrid
{
    uint offset;
    uint count;
};

#include "gridsize.glsl"

// Stay inside of the grid, even for positions outside of the screen
uint gridCoordToIndex(uvec3 coord)
{
    uvec3 c = min(coord, uvec3(gridSize.x - 1, gridSize.y - 1, gridSize.z - 1));
    return c.x + gridSize.x * c.y + (gridSize.x * gridSize.y) * c.z;
}

vec3 screenToGridCoord(vec2 screenCoord, float viewZ, float near, float far)
{
    vec2 xy = clamp(screenCoord, vec2(0.f), vec2(1.f)) * vec2(gridSize.x, gridSize.y);
    xy = min(xy, vec2(float(gridSize.x - 1), float(gridSize.y - 1)));
    return vec3(xy, min(float(gridSize.z - 1), max(0.f, float(gridSize.z) * log((-viewZ - near) / (far - near) + 1.f))));
}
