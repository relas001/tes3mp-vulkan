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

    // While this object exists, blended objects that write depth only draw their soft part, and everything that is more
    // than half transparent is drawn without depth. See Pipeline::TransparentBin.
    class SoftPartRecording
    {
    public:
        explicit SoftPartRecording(vsg::State& state)
            : mState(state)
            , mPrevious(sActive)
        {
            sActive = true;
            bindPipelineAgain();
        }
        ~SoftPartRecording()
        {
            sActive = mPrevious;
            bindPipelineAgain();
        }
        SoftPartRecording(const SoftPartRecording&) = delete;
        SoftPartRecording& operator=(const SoftPartRecording&) = delete;

        static bool active() { return sActive; }

    private:
        static inline thread_local bool sActive = false;
        vsg::State& mState;
        bool mPrevious;

        // The same command binds another pipeline now. The descriptor sets stay the same.
        void bindPipelineAgain()
        {
            constexpr size_t pipelineSlot = 0;
            mState.stateStacks[pipelineSlot].dirty();
            mState.dirty = true;
        }
    };
}

#endif
