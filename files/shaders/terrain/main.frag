const int colorMode = 2;

#include "lib/view/scene.glsl"
#include "lib/view/fog.glsl"
#include "lib/view/shadow.glsl"
#include "lib/view/normals.glsl"
#include "lib/light/directional.glsl"
#include "lib/material/terms.glsl"
#include "bindings.glsl"
#include "data.glsl"
#include "terrain.settings"
// Like in default/main.frag, or a torch would light the ground and the objects on it differently
#include "lighting.settings"
#if defined(PER_PIXEL_LIGHTING) || NORMAL_ARRAYS > 0
#define FRAGMENT_LIGHTING 1
#include "lib/light/pointdiffuse.glsl"
#include "lib/view/screencoord.glsl"
#endif

// 16 bit layer numbers
layout(set=TEXTURE_SET, binding=BLENDMAP_BINDING) uniform usampler2D blendMap;

layout(set=TEXTURE_SET, binding=LAYER_BINDING) uniform sampler2DArray diffuseMaps[DIFFUSE_ARRAYS];

layout(set=TEXTURE_SET, binding=COLORMAP_BINDING) uniform sampler2D colorMap;

layout(location=0) in Inputs
{
#include "inout.glsl"
} frag_in;

layout(location=0) out vec4 outColor;

#ifdef LAYER_INFO
layout(std430, set=TEXTURE_SET, binding=LAYER_INFO_BINDING) readonly buffer Layers {
    Layer layers[];
};

// The index of the array texture must be a constant, not every GPU supports indices that differ between pixels
#define SAMPLE_CASE(maps, count, i) \
    if (i < count && index == i) \
        return textureGrad(maps[min(i, count - 1)], coord, dx, dy);
#define SAMPLE_ARRAYS(maps, count) \
    SAMPLE_CASE(maps, count, 1) \
    SAMPLE_CASE(maps, count, 2) \
    SAMPLE_CASE(maps, count, 3) \
    SAMPLE_CASE(maps, count, 4) \
    SAMPLE_CASE(maps, count, 5) \
    SAMPLE_CASE(maps, count, 6) \
    SAMPLE_CASE(maps, count, 7) \
    return textureGrad(maps[0], coord, dx, dy);

vec4 sampleDiffuse(int index, vec3 coord, vec2 dx, vec2 dy)
{
    SAMPLE_ARRAYS(diffuseMaps, DIFFUSE_ARRAYS)
}

#if NORMAL_ARRAYS > 0
#include "lib/material/normalmap.glsl"

layout(set=TEXTURE_SET, binding=LAYER_NORMAL_BINDING) uniform sampler2DArray normalMaps[NORMAL_ARRAYS];

vec4 sampleNormal(int index, vec3 coord, vec2 dx, vec2 dy)
{
    SAMPLE_ARRAYS(normalMaps, NORMAL_ARRAYS)
}
#endif
#endif

void main()
{
    float blendTexSize = textureSize(blendMap, 0).x;
    vec2 blendCoord = frag_in.texCoord * blendTexSize;
    ivec2 blendTexel = ivec2(blendCoord);
    //blendTexel = min(blendTexel, int(blendTexSize-1));
    vec2 blendPos = blendCoord - blendTexel;
    // Like in the original game, a transition is half a texel wide and not in the middle: it's moved to the north west
    blendPos = clamp(blendPos * 2.0 - vec2(0.0, 1.0), 0.0, 1.0);
    vec4 blendCoeffs = vec4(blendPos, 1-blendPos);
    blendCoeffs = blendCoeffs.zxzx * blendCoeffs.wwyy;
    ivec4 textures = ivec4(texelFetch(blendMap, blendTexel, 0));
    vec2 diffuseTexCoord = frag_in.texCoord * blendTexSize;
    vec3 viewNormal = normalize(frag_in.viewNormal);

    outColor = vec4(0,0,0,1);
#ifdef LAYER_INFO
    // Often several of the four textures are the same
    for (int i=3; i>0; --i)
    {
        for (int j=0; j<i; ++j)
        {
            if (textures[i] == textures[j])
            {
                blendCoeffs[j] += blendCoeffs[i];
                blendCoeffs[i] = 0.0;
                break;
            }
        }
    }

    vec2 dx = dFdx(diffuseTexCoord) * exp2(scene.lodBias);
    vec2 dy = dFdy(diffuseTexCoord) * exp2(scene.lodBias);
    float specular = 0.0;
#if NORMAL_ARRAYS > 0
    // u points east and v points north
    vec3 north = normalize(cross(viewNormal, vec3(1.0, 0.0, 0.0) * mat3(scene.invView)));
    mat3 frame = mat3(cross(north, viewNormal), north, viewNormal);
    vec3 blendedNormal = vec3(0.0);
    float normalMapped = 0.0;
#endif
    for (int i=0; i<4; ++i)
    {
        if (blendCoeffs[i] == 0.0)
            continue;
        Layer layer = layers[textures[i]];
        vec2 coord = diffuseTexCoord;
#if NORMAL_ARRAYS > 0
        vec3 layerNormal = viewNormal;
        if (layer.normalArray >= 0)
        {
            vec4 texel = sampleNormal(layer.normalArray, vec3(coord, layer.normalLayer), dx, dy);
            if (layer.parallax != 0)
            {
                coord += parallaxOffset(frame, frag_in.viewPos, texel.a);
                texel = sampleNormal(layer.normalArray, vec3(coord, layer.normalLayer), dx, dy);
            }
            layerNormal = perturbNormal(frame, texel.xyz);
            normalMapped += blendCoeffs[i];
        }
        blendedNormal += layerNormal * blendCoeffs[i];
#endif
        vec4 diffuse = sampleDiffuse(layer.diffuseArray, vec3(coord, layer.diffuseLayer), dx, dy);
        outColor.xyz += diffuse.xyz * blendCoeffs[i];
        if (layer.specular != 0)
            specular += diffuse.a * blendCoeffs[i];
    }
#if NORMAL_ARRAYS > 0
    viewNormal = normalize(blendedNormal);
#endif
#else
    for (int i=0; i<4; ++i)
        outColor.xyz += texture(diffuseMaps[0], vec3(diffuseTexCoord, textures[i]), scene.lodBias).xyz * blendCoeffs[i];
#endif

    writeNormal(viewNormal);

#ifdef FRAGMENT_LIGHTING
    vec2 lightScreenCoord = scene.resolution.x > 0.0 && scene.resolution.y > 0.0 ? gl_FragCoord.xy / scene.resolution
        : viewPosToScreenCoord(frag_in.viewPos, scene.projection);
    vec3 pointLight = pointLightDiffuse(lightScreenCoord, viewNormal, frag_in.viewPos);
    vec3 sunLight = directionalDiffuse(viewNormal);
#else
    vec3 pointLight = frag_in.pointLightDiffuse;
    vec3 sunLight = frag_in.sunLight;
#endif
    float shadowing = shadow(frag_in.viewPos, frag_in.viewNormal);

    vec2 colorTexSize = textureSize(colorMap, 0);
    vec2 colorCoord = (frag_in.texCoord - 0.5) * (colorTexSize - 1) / colorTexSize + 0.5; // texel centers
    vec4 vertexColor = texture(colorMap, colorCoord);
    sunLight *= vertexColor.xyz * shadowing;
    vec3 light = materialLight(pointLight, vertexColor, vec3(1.0));
#if NORMAL_ARRAYS > 0
    // Only the layers with a normal map have lighting per pixel in OpenMW 0.47
    outColor.xyz *= mix(limitLight(light, sunLight), limitLight(light + sunLight), normalMapped);
#else
    outColor.xyz *= limitLight(light, sunLight);
#endif
#ifdef LAYER_INFO
    if (specular > 0.0)
        outColor.xyz += directionalSpecular(viewNormal, normalize(frag_in.viewPos), 128.0) * specular * shadowing;
#endif
    outColor.xyz = applyFog(outColor.xyz, fogDepth(frag_in.viewPos));

#ifdef DEBUG_SHADOW
    outColor = debugShadow(outColor);
#endif

#ifdef DEBUG_CHUNKS
    float b = 0.005;
    if (frag_in.texCoord.x < b || frag_in.texCoord.y < b || frag_in.texCoord.x > 1-b ||  frag_in.texCoord.y > 1-b)
        outColor.xyz = vec3(1,0,0);
    if (frag_in.localTexCoord.x < b || frag_in.localTexCoord.y < b || frag_in.localTexCoord.x > 1-b ||  frag_in.localTexCoord.y > 1-b)
        outColor.xyz = vec3(0,0,1);
#endif
}
