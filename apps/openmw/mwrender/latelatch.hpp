#ifndef GAME_MWRENDER_LATELATCH_H
#define GAME_MWRENDER_LATELATCH_H

namespace MWRender
{
    // Averages of the late latch since the last call, for the statistics window. freshness: seconds between reading
    // the input and turning the view. turned: share of frames where the view was turned. No samples means there was
    // no mouse look.
    struct LateLatchStats
    {
        bool enabled = false;
        int samples = 0;
        double freshness = 0;
        double turned = 0;
    };
    LateLatchStats takeLateLatchStats();
}

#endif
