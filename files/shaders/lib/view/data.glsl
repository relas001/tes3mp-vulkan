struct Scene
{
    mat4 invProjection;
    mat4 projection;
    mat4 invView;
    // From view space to the texture coordinates and the depth in each shadow map
    mat4 viewToCascadeProj[4];
    // The size of the maps in units, 0 in views without shadows
    vec4 cascadeWidths;
    // .a: inside, how far the shadows reach in units. 0 = no limit.
    vec4 lightDiffuse;
    vec4 lightSpecular;
    vec4 lightViewPos;
    vec4 ambient;
    vec4 fogColor;
    vec4 skyColor; //.a=glareView;
    // For the water shader, see MWRender::WaterView. These are here and not at the end, because a mat4 must be
    // aligned to 16 bytes.
    mat4 refractionInvProjection;
    vec4 waterOrigin;
    // The grass gives way to the player. .w is the wind speed.
    vec4 playerPos;
    vec2 resolution;
    float fogStart;
    float fogScale;
    float time;
    float zNear;
    float zFar;
    float rainIntensity;
    // 1 = reflection, 2 = refraction
    float reflections;
    // The settings "light bounds multiplier" and "max lights", 0 in views like the inventory preview
    float lightBoundsMultiplier;
    float maxLights;
    // see lib/view/radialclip.glsl, 0 = off
    float clipRadius;
    // For the textures, below 0 if the image is enlarged afterwards
    float lodBias;
    // Where the shadows of the sun end, 0 = never
    float shadowDistance;
    // Blended objects count as solid from this alpha on. Only with post processing effects, 0 = off. See the end of
    // default/main.frag.
    float solidAlpha;
    // Cosine of the angle around the middle of the sun that its disc covers, above 1 without a sun
    float sunDisc;
};
