// Marks the group of a visible box
#include "lib/sets.glsl"

layout(early_fragment_tests) in;

layout(location=0) in flat uint vert_mark;

layout(std430, set=TEXTURE_SET, binding=0) buffer Marks
{
    uint marks[]; // see Render::OcclusionTest
};

void main()
{
    // All pixels write the same value, so this needs no atomic functions
    if (marks[vert_mark] == 0u)
        marks[vert_mark] = 1u;
}
