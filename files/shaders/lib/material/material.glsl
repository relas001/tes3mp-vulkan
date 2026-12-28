#include "data.glsl"

#ifdef MATERIAL
layout(std140, set=TEXTURE_SET, binding=MATERIAL_BINDING) uniform MaterialData {
    Material material;
};
#endif
