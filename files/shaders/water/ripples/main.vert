#include "lib/pushconstants.glsl"
#include "lib/sets.glsl"
#include "lib/material/bindings.glsl"
#include "lib/view/scene.glsl"

// See MWRender::Ripples. The first element: x = lifetime in seconds, y = rotation in radians per second.
// The others: xy = position, z = angle, w = time of birth.
layout(std430, set=TEXTURE_SET, binding=PARTICLE_BINDING) readonly buffer RippleBuffer {
    vec4 ripples[];
};

layout(location=0) out Outputs
{
    vec3 viewPos;
    vec2 texCoord;
    float alpha;
} vert_out;

out gl_PerVertex{ vec4 gl_Position; };

void main()
{
    vec4 ripple = ripples[1 + gl_InstanceIndex];
    float seconds = scene.time - ripple.w;
    float age = seconds / ripples[0].x;

    // The size is half of the width, as in osgParticle
    float size = age >= 0.0 && age < 1.0 ? mix(15.0, 180.0, age) : 0.0;
    float angle = ripple.z + ripples[0].y * seconds;
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    vec2 offset = (corner * 2.0 - 1.0) * size;
    offset = vec2(offset.x * cos(angle) - offset.y * sin(angle), offset.x * sin(angle) + offset.y * cos(angle));

    vec4 viewPos = pc.modelview * vec4(ripple.xy + offset, 0.0, 1.0);
    vert_out.viewPos = viewPos.xyz;
    vert_out.texCoord = corner;
    vert_out.alpha = 0.7 * (1.0 - age);
    gl_Position = pc.projection * viewPos;
}
