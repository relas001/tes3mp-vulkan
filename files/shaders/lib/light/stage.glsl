// The light of an object is calculated in the vertex shader. Normal maps and "force per pixel lighting" move it to the
// fragment shader.
#include "lighting.settings"

#if defined(NORMAL) && !defined(PARTICLE) && (defined(PER_PIXEL_LIGHTING) || defined(NORMAL_MAP))
#define FRAGMENT_LIGHTING 1
#endif
