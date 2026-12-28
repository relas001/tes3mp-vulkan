#pragma import_defines(DIFFUSE_MAP, MATERIAL)

#include "lib/material/descriptors_frag.glsl"

layout(location=0) in Inputs
{
#include "lib/inout_texcoord.glsl"
} frag_in;

void main()
{
    // Only the disc counts, not the soft edge around it
    if (texture(diffuseMap, frag_in.texCoord).a <= 0.8)
        discard;
}
