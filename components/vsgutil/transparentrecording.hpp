#ifndef VSGOPENMW_VSGUTIL_TRANSPARENTRECORDING_H
#define VSGOPENMW_VSGUTIL_TRANSPARENTRECORDING_H

#include <vsg/vk/State.h>

namespace vsgUtil
{
    // While this object exists, everything recorded by this thread is drawn transparent (chameleon, invisibility).
    // The state stacks are marked dirty, because the same pipeline may have been bound without blending just
    // before.
    class TransparentRecording
    {
    public:
        explicit TransparentRecording(vsg::State& state)
            : mState(state)
            , mPrevious(sActive)
        {
            sActive = true;
            mState.dirtyStateStacks();
        }
        ~TransparentRecording()
        {
            sActive = mPrevious;
            mState.dirtyStateStacks();
        }
        TransparentRecording(const TransparentRecording&) = delete;
        TransparentRecording& operator=(const TransparentRecording&) = delete;

        static bool active() { return sActive; }

    private:
        static inline thread_local bool sActive = false;
        vsg::State& mState;
        bool mPrevious;
    };
}

#endif
