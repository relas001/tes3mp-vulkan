#if defined(COLOR) || defined(PARTICLE)
centroid vec4 color;
#endif
#if defined(TEXCOORD) || defined(PARTICLE)
vec2 texCoord[numUvSets];
#endif
vec3 viewPos;
#ifdef NORMAL
vec3 viewNormal;
 //ifdef ENV_MAP
 vec2 envUV;
 //endif
#endif
#ifndef FRAGMENT_LIGHTING
// see default/main.vert
centroid vec3 lighting; // without the sun
centroid vec3 sunLight;
#endif
