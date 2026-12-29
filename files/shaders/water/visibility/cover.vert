// Covers a part of the reflection or the refraction with the nearest depth, so that nothing else is drawn there
#include "lib/sets.glsl"
#include "lib/view/depthrange.glsl"
#include "data.glsl"

layout(std430, set=TEXTURE_SET, binding=0) readonly buffer Visibility
{
    WaterVisibilityData data;
};

out gl_PerVertex{ vec4 gl_Position; };

void main()
{
    uint rectangle = data.rectangles[gl_InstanceIndex];
    uint x = (gl_VertexIndex & 1) == 0 ? rectangle & 0xffu : rectangle >> 8 & 0xffu;
    uint y = (rectangle >> 16) + uint(gl_VertexIndex >> 1 & 1);
    vec2 position = vec2(x, y) / float(waterTiles) * 2.0 - 1.0;
    if (gl_VertexIndex >= 4)
        position.y = -position.y; // The reflection is upside down
    gl_Position = vec4(position, nearDepth, 1.0);
}
