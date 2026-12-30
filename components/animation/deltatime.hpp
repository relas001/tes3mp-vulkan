#ifndef VSGOPENMW_ANIMATION_DELTATIME_H
#define VSGOPENMW_ANIMATION_DELTATIME_H

#include <optional>

namespace Anim
{
    struct DeltaTime
    {
        float last = 0;
        bool started = false;
        std::optional<float> step; // used instead of the time, see Controller::runStep
        float get(float current)
        {
            if (step)
                return *step;
            // Objects start with a random phase of up to an hour, so the first call must not return the whole time.
            // Otherwise a particle system would emit everything at once.
            if (!started)
            {
                started = true;
                last = current;
                return 0;
            }
            float delta = current - last;
            if (delta < 0)
                delta = 0;
            last = current;
            return delta;
        }
    };
}

#endif
