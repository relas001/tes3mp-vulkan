#ifndef GAME_MWINPUT_LATELATCH_H
#define GAME_MWINPUT_LATELATCH_H

namespace MWInput
{
    /// See MouseManager::pendingLook. Main thread only.
    bool pendingMouseLook(float& x, float& y, double& sinceCapture);
}

#endif
