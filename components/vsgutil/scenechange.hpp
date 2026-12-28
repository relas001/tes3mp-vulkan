#ifndef VSGOPENMW_VSGUTIL_SCENECHANGE_H
#define VSGOPENMW_VSGUTIL_SCENECHANGE_H

#include <functional>

namespace vsgUtil
{
    // Call this before changing the structure of an object in the scene (body parts, attached effects and lights).
    // If a frame is being recorded, it will be finished first. Does nothing in other threads, their objects are not
    // in the scene yet.
    // site is the name of the caller, for debugging.
    void beforeSceneChange(const char* site);
    // The handler is only called in the thread that has set it
    void setSceneChangeHandler(std::function<void(const char* site)> handler);
}

#endif
