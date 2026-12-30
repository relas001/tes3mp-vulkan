// The sides of a box that face the eye, see Render::OcclusionTest
#include "lib/pushconstants.glsl"

// Relative to the eye
layout(location=0) in vec3 boxMin;
layout(location=1) in vec3 boxMax;
layout(location=2) in uint mark;

layout(location=0) out flat uint vert_mark;

out gl_PerVertex{ vec4 gl_Position; };

const ivec2 corners[6] = ivec2[](
    ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(0, 1), ivec2(1, 0), ivec2(1, 1));

void main()
{
    vert_mark = mark;
    int axis = gl_VertexIndex / 6;
    ivec2 corner = corners[gl_VertexIndex % 6];
    int u = (axis + 1) % 3;
    int v = (axis + 2) % 3;

    vec3 position;
    position[u] = corner.x == 0 ? boxMin[u] : boxMax[u];
    position[v] = corner.y == 0 ? boxMin[v] : boxMax[v];
    if (boxMin[axis] > 0.0)
        position[axis] = boxMin[axis];
    else if (boxMax[axis] < 0.0)
        position[axis] = boxMax[axis];
    else
        position = boxMin; // The eye is between these two sides, so neither of them faces it
    gl_Position = pc.projection * (pc.modelview * vec4(position, 1.0));
}
