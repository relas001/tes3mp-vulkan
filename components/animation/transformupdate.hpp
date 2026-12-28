#ifndef VSGOPENMW_ANIMATION_TRANSFORMUPDATE_H
#define VSGOPENMW_ANIMATION_TRANSFORMUPDATE_H

#include <algorithm>

#include <components/misc/prefetch.hpp>

#include "transformcontroller.hpp"

namespace Anim
{
    using TransformControllers = std::vector<std::pair<const TransformController*, Transform*>>;

    /*
     * Uses external data.
     */
    struct ExternalTransformUpdate
    {
        ExternalTransformUpdate(const TransformControllers* l, const float* t)
            : list(l)
            , time(t)
        {
        }
        ExternalTransformUpdate()
            : list(&sEmpty)
            , time(&sNullTime)
        {
        }
        // Most of the time is spent waiting for memory, so the next bones are prefetched step by step: first the
        // controller and the bone, then the channels, then the keys. The address of each one comes from the
        // previous one.
        static constexpr size_t sFar = 6;
        static constexpr size_t sMid = 4;
        static constexpr size_t sNear = 2;

        static void prefetchObjects(const std::pair<const TransformController*, Transform*>& entry)
        {
            Misc::prefetch(entry.first);
            Misc::prefetch(&entry.first->rotate);
            Misc::prefetch(&entry.second->rotation);
            Misc::prefetch(&entry.second->keyCursors);
        }

        inline void update()
        {
            const TransformControllers& controllers = *list;
            const size_t count = controllers.size();
            for (size_t i = 0; i < std::min(count, sFar); ++i)
                prefetchObjects(controllers[i]);
            for (size_t i = 0; i < count; ++i)
            {
                if (i + sFar < count)
                    prefetchObjects(controllers[i + sFar]);
                if (i + sMid < count)
                    controllers[i + sMid].first->prefetchChannels();
                if (i + sNear < count)
                    controllers[i + sNear].first->prefetchKeys(*controllers[i + sNear].second);
                const auto& [ctrl, target] = controllers[i];
                ctrl->run(*target, *time);
            }
        }
        static const float sNullTime;
        static const TransformControllers sEmpty;
        const TransformControllers* list;
        const float* time;
    };
}

#endif
