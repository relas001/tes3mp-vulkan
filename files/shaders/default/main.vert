#pragma import_defines (PARTICLE, BILLBOARD, MORPH, SKIN, TEXMAT, VERTEX, NORMAL, COLOR, TEXCOORD, ENV_MAP, NORMAL_MAP, MATERIAL)

layout(constant_id=0) const int numUvSets=1;
// see main.frag
layout(constant_id=2) const int colorMode=0;
layout(constant_id=3) const int materialMode=0;
// Not 0 while a shadow map is drawn, the light isn't needed then
layout(constant_id=22) const int depthPass=0;

#include "lib/pushconstants.glsl"
#include "lib/material/descriptors_vert.glsl"
#include "lib/object/object.glsl"
#include "lib/view/scene.glsl"
#include "lib/view/radialclip.glsl"
#include "lib/view/screencoord.glsl"
#include "lib/math/spheremap.glsl"
#include "lib/math/normalize.glsl"
#include "lib/light/pointdiffuse.glsl"
#include "lib/light/directional.glsl"
#include "lib/light/stage.glsl"
#include "lib/material/terms.glsl"

layout(constant_id=START_UVSET_CONSTANTS+TEXMAT_BINDING) const int texmatUv=0;

#include "lib/attributes.glsl"

#ifdef MORPH
layout(std430, set=TEXTURE_SET, binding=MORPH_BINDING) readonly buffer Morph {
    vec4 morphdata[];
};
layout(std430, set=TEXTURE_SET, binding=MORPH_WEIGHTS_BINDING) readonly buffer MorphWeights {
    float morphweights[];
};
#endif

#ifdef PARTICLE
#include "lib/particle/data.glsl"
#include "lib/particle/util.glsl"
layout(std430, set=TEXTURE_SET, binding=PARTICLE_BINDING) readonly buffer ParticleBuffer{
    Particle particles[];
};
#endif

#ifdef BILLBOARD
#include "lib/math/billboard.glsl"
#endif

layout(location=0) out Outputs
{
#include "lib/inout.glsl"
} vert_out;

#ifdef RADIAL_CLIP
out gl_PerVertex{ vec4 gl_Position; float gl_ClipDistance[1]; };
#else
out gl_PerVertex{ vec4 gl_Position; };
#endif

#ifndef FRAGMENT_LIGHTING
void lightVertex(vec3 pointLight, vec3 sunLight, vec4 vertexColor)
{
#ifndef PARTICLE
    if (materialMode == 2)
    {
        // Everything but the lamps is calculated per pixel
        vert_out.lighting = pointLight;
        vert_out.sunLight = vec3(0.0);
        return;
    }
    // A transparent object has a white material, see main.frag
    if (object.alpha >= 0.0 && object.alpha < 1.0)
    {
        vert_out.lighting = limitLight(scene.ambient.xyz + pointLight);
        vert_out.sunLight = sunLight;
        return;
    }
#endif
    vert_out.lighting = limitLight(materialLight(pointLight, vertexColor, vec3(1.0)));
    vert_out.sunLight = sunLight * getDiffuse(vertexColor).xyz;
}
#endif

void main()
{
#ifdef MORPH
    vec4 vertex = vec4(0,0,0,1);
    uint numMorphs = uint(morphdata[0].w);
    for (int i=0; i<numMorphs; ++i)
        vertex.xyz += morphweights[i] * morphdata[gl_VertexIndex*numMorphs+i].xyz;
#elif defined(PARTICLE)
    Particle particle = particles[gl_VertexIndex/6];
    /*bool*/ int secondTriangle = gl_VertexIndex/3;
    int vertexIndex = (secondTriangle*3) + ((gl_VertexIndex + secondTriangle) % 3) * (-secondTriangle*2+1);
    vec2 texCoord = vec2(vertexIndex & 1, (vertexIndex >> 1) & 1);
    vec4 vertex = vec4(particle.positionSize.xyz, 1.0);
    float deadFactor = isDead(particle) ? 0 : 1;
    vec3 xAxis = (vec4(1,0,0,0) * pc.modelview).xyz;
    vec3 yAxis = (vec4(0,1,0,0) * pc.modelview).xyz;
    // The size is half of the width, as in osgParticle
    vec2 offsetCoord = texCoord * 2.0 - 1.0;
    vertex.xyz += (offsetCoord.x * normalize(xAxis) + offsetCoord.y * normalize(yAxis)) * particle.positionSize.w * deadFactor;

    vert_out.texCoord[0] = texCoord;
    vert_out.color = particle.color * deadFactor;
#elif defined(VERTEX)
    vec4 vertex = vec4(inVertex, 1.0);
#endif

#ifdef SKIN
    mat4 skinMat =
        inBoneWeights.x * boneMatrices[int(inBoneIndices.x)] +
        inBoneWeights.y * boneMatrices[int(inBoneIndices.y)] +
        inBoneWeights.z * boneMatrices[int(inBoneIndices.z)] +
        inBoneWeights.w * boneMatrices[int(inBoneIndices.w)];
    vertex = skinMat * vertex;
#endif

    vec4 viewPos =
#ifdef BILLBOARD
    billboardModelView(pc.modelview)
#else
    pc.modelview
#endif
     * vertex;

    vert_out.viewPos = viewPos.xyz;
    gl_Position = pc.projection * viewPos;
#ifdef RADIAL_CLIP
    gl_ClipDistance[0] = radialClipDistance(pc.projection, viewPos.xyz);
#endif

#ifdef TEXCOORD
    for (int i=0; i<numUvSets;++i)
        vert_out.texCoord[i] = inTexCoord[i];
#endif
#ifdef TEXMAT
    vert_out.texCoord[texmatUv] = (texmat * vec4(vert_out.texCoord[texmatUv], 0.0, 1.0)).xy;
#endif
#ifdef COLOR
    vert_out.color = inColor;
#endif
    if (depthPass != 0)
        return;

#ifdef COLOR
    vec4 vertexColor = inColor;
#elif defined(PARTICLE)
    vec4 vertexColor = vert_out.color;
#else
    vec4 vertexColor = vec4(1.0);
#endif
    vec3 pointLight = vec3(0.0);
    vec3 sunLight = vec3(0.0);
#ifdef NORMAL
 #ifdef SKIN
    vec3 normal = (vec4(inNormal,0) * inverse(skinMat)).xyz;
 #else
    vec3 normal = inNormal;
 #endif
    vec3 viewNormal = safeNormalize((vec4(normal,0) * inverse(pc.modelview)).xyz);
    vert_out.viewNormal = viewNormal;
    vert_out.envUV = sphereMapCoord(viewPos.xyz, viewNormal);
#ifndef FRAGMENT_LIGHTING
    pointLight = vertexLightDiffuse(gl_Position, viewNormal, viewPos.xyz);
    sunLight = directionalDiffuse(viewNormal);
#endif
#elif defined(PARTICLE)
    // As in OpenMW 0.47, particles are lit with a constant normal. It's in world space for particles that don't
    // move with their emitter, simulate.comp sets maxAge.y for those.
    vec3 particleViewNormal = particle.maxAge.y != 0.0
        ? vec3(0.3) * mat3(scene.invView)
        : (vec4(0.3, 0.3, 0.3, 0.0) * inverse(pc.modelview)).xyz;
    particleViewNormal = normalize(particleViewNormal);
    pointLight = vertexLightDiffuse(gl_Position, particleViewNormal, viewPos.xyz);
    sunLight = directionalDiffuse(particleViewNormal);
#endif
#ifndef FRAGMENT_LIGHTING
    lightVertex(pointLight, sunLight, vertexColor);
#endif
}
