#include "lib/pushconstants.glsl"
#include "lib/sets.glsl"
#include "lib/material/bindings.glsl"
#include "lib/view/scene.glsl"
#include "lib/light/equations.glsl"
#include "lib/math/random.glsl"
#include "data.glsl"

layout(std430, set=TEXTURE_SET, binding=PARTICLE_BINDING) readonly buffer RainBuffer {
    RainData rain;
};

layout(location=0) out Outputs
{
    vec3 viewPos;
    vec2 texCoord;
    vec4 color;
} vert_out;

out gl_PerVertex{ vec4 gl_Position; };

const float pi = 3.14159265;

void main()
{
    // The drops start one after the other, and each one starts again at another place when its lifetime is over
    float age = rain.time.y - gl_InstanceIndex / rain.camera.w;
    float start = rain.time.x;
    if (age < 0.0)
    {
        age += 1.0;
        start -= 1.0;
    }

    float rand1 = random(vec2(gl_InstanceIndex, start));
    float rand2 = random(rand1);
    float rand3 = random(rand2);
    float yaw = random(rand3) * 2.0 * pi;

    // What leaves the box on one side comes back in on the other side
    vec3 pos = vec3(rand1, rand2, rand3) * rain.box.xyz + rain.velocity.xyz * age * rain.velocity.w;
    pos = mod(pos - rain.camera.xyz, rain.box.xyz) - 0.5 * rain.box.xyz;

    // The drops grow and are tilted by the wind. The size is half of the width, as in osgParticle.
    float size = start < 0.0 ? 0.0 : mix(5.0, 15.0, age);
    vec3 up = -normalize(rain.velocity.xyz);
    vec3 side = vec3(cos(yaw), sin(yaw) * up.z, -sin(yaw) * up.y);
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    vec2 offset = (corner * 2.0 - 1.0) * vec2(0.1 * size, size);
    pos += side * offset.x + up * offset.y;

    vec4 viewPos = pc.modelview * vec4(pos, 1.0);
    vert_out.viewPos = viewPos.xyz;
    vert_out.texCoord = vec2(corner.x, 1.0 - corner.y);
    gl_Position = pc.projection * viewPos;

    // The same normal as for other particles
    vec3 viewNormal = normalize(vec3(0.3) * mat3(scene.invView));
    vec3 light = scene.ambient.xyz + scene.lightDiffuse.xyz * lambert(scene.lightViewPos.xyz, viewNormal);
    vert_out.color = vec4(clamp(light, 0.0, 1.0), rain.box.w);
}
