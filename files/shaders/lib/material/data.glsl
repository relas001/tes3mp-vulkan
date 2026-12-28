struct Material
{
    vec4 ambient;
    vec4 diffuse;
    vec4 emissive;
    vec4 specular;
    float shininess;
    float alphaTestCutoff;
    // How the bump map changes the environment map
    vec2 envMapLumaBias;
    vec4 bumpMapMatrix;
};
