#define GROUNDCOVER

#include "lib/pushconstants.glsl"
#include "lib/sets.glsl"
#include "lib/material/bindings.glsl"
#include "lib/view/scene.glsl"
#include "lib/view/radialclip.glsl"
#include "lib/view/screencoord.glsl"
#include "lib/light/pointdiffuse.glsl"
#include "lib/light/limit.glsl"
#include "lib/math/normalize.glsl"
#include "groundcover.settings"

layout(location=0) in vec3 inVertex;
layout(location=1) in vec3 inNormal;
layout(location=2) in vec2 inTexCoord;

// Three rows of a matrix for every plant, see MWRender::Groundcover
layout(std430, set=TEXTURE_SET, binding=PARTICLE_BINDING) readonly buffer InstanceBuffer {
    vec4 instances[];
};

layout(location=0) out Outputs
{
#include "inout.glsl"
} vert_out;

#ifdef RADIAL_CLIP
out gl_PerVertex{ vec4 gl_Position; float gl_ClipDistance[1]; };
#else
out gl_PerVertex{ vec4 gl_Position; };
#endif

// From OpenMW 0.47
vec2 groundcoverDisplacement(vec3 worldPos, float h)
{
    float windSpeed = scene.playerPos.w;
    vec3 windVec = vec3(windSpeed, windSpeed, 1.0);

    float v = length(windVec);
    vec2 displace = 2.0 * windVec.xy + 0.1;
    vec2 harmonics = vec2(0.0);

    harmonics += (1.0 - 0.10 * v) * sin(1.0 * scene.time + worldPos.xy / 1100.0);
    harmonics += (1.0 - 0.04 * v) * cos(2.0 * scene.time + worldPos.xy / 750.0);
    harmonics += (1.0 + 0.14 * v) * sin(3.0 * scene.time + worldPos.xy / 500.0);
    harmonics += (1.0 + 0.28 * v) * sin(5.0 * scene.time + worldPos.xy / 200.0);

    vec2 stomp = vec2(0.0);
    if (cStompMode != 0)
    {
        vec2 fromPlayer = worldPos.xy - scene.playerPos.xy;
        float d = length(fromPlayer);
        if (d < cStompRange && d > 0.0)
            stomp = (cStompDistance / d - cStompDistance / cStompRange) * fromPlayer;
        // Grass below the feet isn't touched
        if (cStompMode == 2)
            stomp *= clamp((worldPos.z - scene.playerPos.z) / max(h, 0.001), 0.0, 1.0);
    }

    return clamp(0.02 * h, 0.0, 1.0) * (harmonics * displace + stomp);
}

void main()
{
    vec4 rows[3] = { instances[gl_InstanceIndex * 3], instances[gl_InstanceIndex * 3 + 1], instances[gl_InstanceIndex * 3 + 2] };
    vec3 origin = vec3(rows[0].w, rows[1].w, rows[2].w);

    // Plants beyond the distance are dropped as a whole
    if (length((pc.modelview * vec4(origin, 1.0)).xyz) > cGroundcoverFadeEnd)
    {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
#ifdef RADIAL_CLIP
        gl_ClipDistance[0] = 1.0;
#endif
        return;
    }

    vec4 vertex = vec4(inVertex, 1.0);
    vertex.xyz = vec3(dot(rows[0], vertex), dot(rows[1], vertex), dot(rows[2], vertex));
    vec3 worldPos = (scene.invView * (pc.modelview * vertex)).xyz;
    // The chunks are only moved, not rotated
    vertex.xy += groundcoverDisplacement(worldPos, inVertex.z);

    vec4 viewPos = pc.modelview * vertex;
    gl_Position = pc.projection * viewPos;
#ifdef RADIAL_CLIP
    gl_ClipDistance[0] = radialClipDistance(pc.projection, viewPos.xyz);
#endif

    vec3 normal = vec3(dot(rows[0].xyz, inNormal), dot(rows[1].xyz, inNormal), dot(rows[2].xyz, inNormal));
    vec3 viewNormal = safeNormalize((pc.modelview * vec4(normal, 0.0)).xyz);

    vert_out.viewPos = viewPos.xyz;
    vert_out.viewNormal = viewNormal;
    vert_out.texCoord = inTexCoord;
    // Always lit per vertex, the mods are made for that. Only normal maps need more, see main.frag.
    vert_out.sunLight = scene.lightDiffuse.xyz * surfaceLambert(scene.lightViewPos.xyz, viewNormal, viewPos.xyz);
    vert_out.lighting = limitLight(scene.ambient.xyz
        + vertexLightDiffuse(gl_Position, viewNormal, viewPos.xyz));
}
