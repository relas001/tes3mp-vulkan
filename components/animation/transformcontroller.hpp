#ifndef VSGOPENMW_ANIMATION_TRANSFORMCONTROLLER_H
#define VSGOPENMW_ANIMATION_TRANSFORMCONTROLLER_H

#include <components/misc/prefetch.hpp>

#include "channel.hpp"
#include "tcontroller.hpp"
#include "transform.hpp"

namespace Anim
{
    class TransformController : public TController<TransformController, Transform>
    {
    public:
        channel_ptr<vsg::quat> rotate;
        channel_ptr<vsg::vec3> translate;
        channel_ptr<float> scale;
        // The bone keeps the cursors, because the controller is shared by all actors
        void apply(Transform& transform, float time) const
        {
            if (rotate)
                transform.setAttitude(rotate->valueAt(time, transform.keyCursors[0]));
            if (translate)
                transform.translation = translate->valueAt(time, transform.keyCursors[1]);
            if (scale)
                transform.setScale(scale->valueAt(time, transform.keyCursors[2]));
        }

        // See ExternalTransformUpdate::update
        void prefetchChannels() const
        {
            if (rotate)
                Misc::prefetch(rotate.get());
            if (translate)
                Misc::prefetch(translate.get());
            if (scale)
                Misc::prefetch(scale.get());
        }
        void prefetchKeys(const Transform& transform) const
        {
            if (rotate)
                rotate->prefetchKeys(transform.keyCursors[0]);
            if (translate)
                translate->prefetchKeys(transform.keyCursors[1]);
            if (scale)
                scale->prefetchKeys(transform.keyCursors[2]);
        }
    };
}

#endif
