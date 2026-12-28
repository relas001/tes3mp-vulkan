#include "clip.settings"

// The far plane is flat, but the radial fog ends at a distance to the camera. Without this the ground at the edges
// of the screen would be drawn far behind the end of the fog, and would vanish when the camera turns to it. Only
// for perspective views with a clipRadius.
#ifdef RADIAL_CLIP
float radialClipDistance(mat4 projection, vec3 viewPos)
{
    if (scene.clipRadius <= 0.0 || projection[3][3] != 0.0)
        return 1.0;
    return scene.clipRadius - length(viewPos);
}
#endif
