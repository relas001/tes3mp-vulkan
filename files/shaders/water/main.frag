#pragma import_defines(BUMP_MAP, DIFFUSE_MAP, MATERIAL)

#include "lib/material/descriptors_frag.glsl"
#include "lib/view/scene.glsl"
#include "lib/view/screencoord.glsl"
#include "lib/view/shadow.glsl"
#include "lib/view/fog.glsl"
#include "lib/view/normals.glsl"
#include "lib/light/pointdiffuse.glsl"
#include "lib/light/limit.glsl"

#include "fresnel.glsl"

layout(location=0) in Inputs
{
    vec3 viewPos;
} frag_in;

layout(location=0) out vec4 outColor;

#ifdef DIFFUSE_MAP
// The simple water ("[Water] shader = false"): one of the animated textures, repeated 900 times on 150 cells as in
// OpenMW 0.47
const float simpleWaterTile = 8192.0 * 150.0 / 900.0;

void main()
{
    vec3 worldPos = (scene.invView * vec4(frag_in.viewPos, 1)).xyz;
    vec4 color = texture(diffuseMap, worldPos.xy / simpleWaterTile, scene.lodBias);

    vec3 viewNormal = normalize((vec4(0, 0, 1, 0) * scene.invView).xyz);
    vec3 light = scene.ambient.xyz * material.ambient.xyz + material.emissive.xyz;
    // Per vertex the lamps have no effect, the corners of the water are too far away
#ifdef PER_PIXEL_LIGHTING
    light += pointLightDiffuse(gl_FragCoord.xy / scene.resolution, viewNormal, frag_in.viewPos) * material.diffuse.xyz;
#endif
    vec3 sunLight = scene.lightDiffuse.xyz * lambert(scene.lightViewPos.xyz, viewNormal) * material.diffuse.xyz
        * shadow(frag_in.viewPos, viewNormal);

    outColor = vec4(color.xyz * limitLight(light, sunLight), color.a * material.diffuse.a);
    outColor.xyz = applyFog(outColor.xyz, fogDepth(frag_in.viewPos));
}
#else
// The water shader of OpenMW 0.47 (water_fragment.glsl). MWRender::WaterView draws the reflection and refraction.
layout(set=VIEW_SET, binding=VIEW_REFLECT_MAP_BINDING) uniform sampler2D reflectionMap;
layout(set=VIEW_SET, binding=VIEW_REFRACT_MAP_BINDING) uniform sampler2D refractionMap;
layout(set=VIEW_SET, binding=VIEW_REFRACT_DEPTH_MAP_BINDING) uniform sampler2D refractionDepthMap;

// Inspired by Blender GLSL Water by martinsh ( https://devlog-martinsh.blogspot.de/2012/07/waterundewater-shader-wip.html )

// tweakables -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- --

const float VISIBILITY = 2500.0;

const float BIG_WAVES_X = 0.1; // strength of big waves
const float BIG_WAVES_Y = 0.1;

const float MID_WAVES_X = 0.1; // strength of middle sized waves
const float MID_WAVES_Y = 0.1;
const float MID_WAVES_RAIN_X = 0.2;
const float MID_WAVES_RAIN_Y = 0.2;

const float SMALL_WAVES_X = 0.1; // strength of small waves
const float SMALL_WAVES_Y = 0.1;
const float SMALL_WAVES_RAIN_X = 0.3;
const float SMALL_WAVES_RAIN_Y = 0.3;

const float WAVE_CHOPPYNESS = 0.05;                // wave choppyness
const float WAVE_SCALE = 75.0;                     // overall wave scale

const float BUMP = 0.5;                            // overall water surface bumpiness
const float BUMP_RAIN = 2.5;
const float REFL_BUMP = 0.10;                      // reflection distortion amount
const float REFR_BUMP = 0.07;                      // refraction distortion amount

const float SCATTER_AMOUNT = 0.3;                  // amount of sunlight scattering
const vec3 SCATTER_COLOUR = vec3(0.0,1.0,0.95);    // colour of sunlight scattering

const vec3 SUN_EXT = vec3(0.45, 0.55, 0.68);       //sunlight extinction

const float SPEC_HARDNESS = 256.0;                 // specular highlights hardness

const float BUMP_SUPPRESS_DEPTH = 300.0;           // at what water depth bumpmap will be suppressed for reflections and refractions (prevents artifacts at shores)

const vec2 WIND_DIR = vec2(0.5f, -0.8f);
const float WIND_SPEED = 0.2f;

const vec3 WATER_COLOR = vec3(0.090195, 0.115685, 0.12745);

// ---------------- rain ripples related stuff ---------------------

const float RAIN_RIPPLE_GAPS = 5.0;
const float RAIN_RIPPLE_RADIUS = 0.1;

vec2 randOffset(vec2 c)
{
  return fract(vec2(
          c.x * c.y / 8.0 + c.y * 0.3 + c.x * 0.2,
          c.x * c.y / 14.0 + c.y * 0.5 + c.x * 0.7));
}

float randPhase(vec2 c)
{
  return fract((c.x * c.y) /  (c.x + c.y + 0.1));
}

vec4 circle(vec2 coords, vec2 i_part, float phase)
{
  vec2 center = vec2(0.5,0.5) + (0.5 - RAIN_RIPPLE_RADIUS) * (2.0 * randOffset(i_part) - 1.0);
  vec2 toCenter = coords - center;
  float d = length(toCenter);

  float r = RAIN_RIPPLE_RADIUS * phase;

  if (d > r)
    return vec4(0.0,0.0,1.0,0.0);

  float sinValue = (sin(d / r * 1.2) + 0.7) / 2.0;

  float height = (1.0 - abs(phase)) * pow(sinValue,3.0);

  vec3 normal = normalize(mix(vec3(0.0,0.0,1.0),vec3(normalize(toCenter),0.0),height));

  return vec4(normal,height);
}

vec4 rain(vec2 uv, float time)
{
  vec2 i_part = floor(uv * RAIN_RIPPLE_GAPS);
  vec2 f_part = fract(uv * RAIN_RIPPLE_GAPS);
  return circle(f_part,i_part,fract(time * 1.2 + randPhase(i_part)));
}

vec4 rainCombined(vec2 uv, float time)     // returns ripple normal in xyz and ripple height in w
{
  return
    rain(uv,time) +
    rain(uv + vec2(10.5,5.7),time) +
    rain(uv * 0.75 + vec2(3.7,18.9),time) +
    rain(uv * 0.9 + vec2(5.7,30.1),time) +
    rain(uv * 0.8 + vec2(1.2,3.0),time);
}

// -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -

vec2 normalCoords(vec2 uv, float scale, float speed, float time, float timer1, float timer2, vec3 previousNormal)
  {
    return uv * (WAVE_SCALE * scale) + WIND_DIR * time * (WIND_SPEED * speed) -(previousNormal.xy/previousNormal.zz) * WAVE_CHOPPYNESS + vec2(time * timer1,time * timer2);
  }

// The coordinates below are the ones of OpenGL, with v going up. The reflection is drawn upside down, so it can use
// them directly.
vec2 refractionCoords(vec2 screenCoords)
{
    return vec2(screenCoords.x, 1.0 - screenCoords.y);
}

// Distance along the view direction. The projection of the refraction has an oblique near plane, so it needs the
// inverse matrix. A depth of 0 means that nothing was drawn there.
float refractionDepth(vec2 texCoord)
{
    float depth = texture(refractionDepthMap, texCoord).r;
    if (depth <= 0.0)
        return scene.zFar;
    vec4 viewPos = scene.refractionInvProjection * vec4(texCoord * 2.0 - 1.0, depth, 1.0);
    return -viewPos.z / viewPos.w;
}

void main()
{
    vec3 worldPos = (scene.invView * vec4(frag_in.viewPos, 1)).xyz;
    // Relative to the center of the cell, like the vertices of the water in OpenMW 0.47
    vec3 position = vec3(worldPos.xy - scene.waterOrigin.xy, 0.0);
    vec2 UV = worldPos.xy / (8192.0*5.0) * 3.0;
    UV.y *= -1.0;

    vec3 viewUp = normalize((vec4(0, 0, 1, 0) * scene.invView).xyz);
    float shadowing = shadow(frag_in.viewPos, viewUp);

    vec2 screenCoords = vec2(gl_FragCoord.x / scene.resolution.x, 1.0 - gl_FragCoord.y / scene.resolution.y);

    float waterTimer = scene.time;

    // OpenMW 0.47 starts with a normal of zero and divides by its z, not every graphics card turns that into a usable number
    vec3 normal0 = 2.0 * texture(bumpMap,normalCoords(UV, 0.05, 0.04, waterTimer, -0.015, -0.005, vec3(0.0,0.0,1.0))).rgb - 1.0;
    vec3 normal1 = 2.0 * texture(bumpMap,normalCoords(UV, 0.1,  0.08, waterTimer,  0.02,   0.015, normal0)).rgb - 1.0;
    vec3 normal2 = 2.0 * texture(bumpMap,normalCoords(UV, 0.25, 0.07, waterTimer, -0.04,  -0.03,  normal1)).rgb - 1.0;
    vec3 normal3 = 2.0 * texture(bumpMap,normalCoords(UV, 0.5,  0.09, waterTimer,  0.03,   0.04,  normal2)).rgb - 1.0;
    vec3 normal4 = 2.0 * texture(bumpMap,normalCoords(UV, 1.0,  0.4,  waterTimer, -0.02,   0.1,   normal3)).rgb - 1.0;
    vec3 normal5 = 2.0 * texture(bumpMap,normalCoords(UV, 2.0,  0.7,  waterTimer,  0.1,   -0.06,  normal4)).rgb - 1.0;

    float rainIntensity = scene.rainIntensity;
    vec4 rainRipple;

    if (rainIntensity > 0.01)
      rainRipple = rainCombined(position.xy / 1000.0,waterTimer) * clamp(rainIntensity,0.0,1.0);
    else
      rainRipple = vec4(0.0);

    vec3 rippleAdd = rainRipple.xyz * rainRipple.w * 10.0;

    vec2 bigWaves = vec2(BIG_WAVES_X,BIG_WAVES_Y);
    vec2 midWaves = mix(vec2(MID_WAVES_X,MID_WAVES_Y),vec2(MID_WAVES_RAIN_X,MID_WAVES_RAIN_Y),rainIntensity);
    vec2 smallWaves = mix(vec2(SMALL_WAVES_X,SMALL_WAVES_Y),vec2(SMALL_WAVES_RAIN_X,SMALL_WAVES_RAIN_Y),rainIntensity);
    float bump = mix(BUMP,BUMP_RAIN,rainIntensity);

    vec3 normal = (normal0 * bigWaves.x + normal1 * bigWaves.y + normal2 * midWaves.x +
                   normal3 * midWaves.y + normal4 * smallWaves.x + normal5 * smallWaves.y + rippleAdd);
    normal = normalize(vec3(-normal.x * bump, -normal.y * bump, normal.z));
    writeNormal(normalize((vec4(normal, 0.0) * scene.invView).xyz));

    vec3 lVec = normalize((scene.invView * vec4(scene.lightViewPos.xyz, 0.0)).xyz);
    // also relative to the center of the cell
    vec3 cameraPos = scene.invView[3].xyz - vec3(scene.waterOrigin.xy, worldPos.z);
    vec3 vVec = normalize(position.xyz - cameraPos.xyz);

    float sunFade = length(scene.ambient.xyz);

    // fresnel
    float ior = (cameraPos.z>0.0)?(1.333/1.0):(1.0/1.333); // air to water; water to air
    float fresnel = clamp(fresnel_dielectric(vVec, normal, ior), 0.0, 1.0);

    float radialise = 1.0;

    // see lib/view/data.glsl
    bool refractionEnabled = (int(scene.reflections + 0.5) & 2) != 0;

    vec2 screenCoordsOffset = normal.xy * REFL_BUMP;
    float depthSampleDistorted = 0.0;
    if (refractionEnabled)
    {
        float depthSample = refractionDepth(refractionCoords(screenCoords)) * radialise;
        depthSampleDistorted = refractionDepth(refractionCoords(screenCoords-screenCoordsOffset)) * radialise;
        float surfaceDepth = -frag_in.viewPos.z * radialise;
        float realWaterDepth = depthSample - surfaceDepth;  // undistorted water depth in view direction, independent of frustum
        screenCoordsOffset *= clamp(realWaterDepth / BUMP_SUPPRESS_DEPTH,0,1);
    }
    // reflection
    vec3 reflection = texture(reflectionMap, screenCoords + screenCoordsOffset).rgb;

    // specular
    float specular = pow(max(dot(reflect(vVec, normal), lVec), 0.0),SPEC_HARDNESS) * shadowing;

    vec3 waterColor = WATER_COLOR * sunFade;

    vec4 sunSpec = scene.lightSpecular;

    if (refractionEnabled)
    {
        // refraction
        vec3 refraction = texture(refractionMap, refractionCoords(screenCoords - screenCoordsOffset)).rgb;

        // brighten up the refraction underwater
        if (cameraPos.z < 0.0)
            refraction = clamp(refraction * 1.5, 0.0, 1.0);
        else
            refraction = mix(refraction, waterColor, clamp(depthSampleDistorted/VISIBILITY, 0.0, 1.0));

        // sunlight scattering
        // normal for sunlight scattering
        vec3 lNormal = (normal0 * bigWaves.x * 0.5 + normal1 * bigWaves.y * 0.5 + normal2 * midWaves.x * 0.2 +
                        normal3 * midWaves.y * 0.2 + normal4 * smallWaves.x * 0.1 + normal5 * smallWaves.y * 0.1 + rippleAdd);
        lNormal = normalize(vec3(-lNormal.x * bump, -lNormal.y * bump, lNormal.z));
        float sunHeight = lVec.z;
        vec3 scatterColour = mix(SCATTER_COLOUR*vec3(1.0,0.4,0.0), SCATTER_COLOUR, clamp(1.0-exp(-sunHeight*SUN_EXT), 0.0, 1.0));
        vec3 lR = reflect(lVec, lNormal);
        float lightScatter = clamp(dot(lVec,lNormal)*0.7+0.3, 0.0, 1.0) * clamp(dot(lR, vVec)*2.0-1.2, 0.0, 1.0) * SCATTER_AMOUNT * sunFade * clamp(1.0-exp(-sunHeight), 0.0, 1.0);
        outColor.xyz = mix( mix(refraction,  scatterColour,  lightScatter),  reflection,  fresnel) + specular * sunSpec.xyz + vec3(rainRipple.w) * 0.2;
        outColor.w = 1.0;
    }
    else
    {
        outColor.xyz = mix(reflection,  waterColor,  (1.0-fresnel)*0.5) + specular * sunSpec.xyz + vec3(rainRipple.w) * 0.7;
        outColor.w = clamp(fresnel*6.0 + specular * sunSpec.w, 0.0, 1.0);     //clamp(fresnel*2.0 + specular * gl_LightSource[0].specular.w, 0.0, 1.0);
    }

    // fog
    outColor.xyz = applyFog(outColor.xyz, fogDepth(frag_in.viewPos));
}
#endif
