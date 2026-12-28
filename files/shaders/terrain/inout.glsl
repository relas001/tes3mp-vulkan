vec2 texCoord;
vec3 viewPos;
vec3 viewNormal;
#ifndef FRAGMENT_LIGHTING
centroid vec3 pointLightDiffuse;
centroid vec3 sunLight;
#endif
#ifdef DEBUG_CHUNKS
vec2 localTexCoord;
#endif
