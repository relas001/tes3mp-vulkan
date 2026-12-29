#ifndef OPENMW_MWRENDER_GPUTIMER_H
#define OPENMW_MWRENDER_GPUTIMER_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include <vsg/commands/Command.h>
#include <vsg/state/QueryPool.h>
#include <vsg/vk/Device.h>

namespace MWRender
{
    // Measures how long the GPU takes for each pass of a frame. Set TES3MP_GPU_TIMING and the averages are written
    // to the log every 2 seconds. Results are read three frames later, so there is no waiting for the GPU. "gap" is
    // the time between two frames, that is uploads, presentation and idling.
    class GpuTimer
    {
    public:
        static bool enabled();

        // The last mark of the main graph. A frame only counts when it's there.
        static constexpr uint32_t sLastMark = 2;

        GpuTimer(vsg::ref_ptr<vsg::Device> device, uint32_t maxMarks);

        // Resets the marks of this frame and sets mark 0
        vsg::ref_ptr<vsg::Command> begin();
        // The time since the previous mark gets this label. If there was nothing to do between two marks, their
        // numbers decide which one comes first.
        vsg::ref_ptr<vsg::Command> mark(uint32_t index, const std::string& label);
        // For other command graphs, takes the next free index
        vsg::ref_ptr<vsg::Command> extraMark(const std::string& label);

        // Main thread, once per frame before it gets recorded, in this order
        void report();
        void newFrame();

    private:
        static constexpr uint32_t sRing = 5;
        static constexpr uint32_t sExtraMarks = 16;

        class Begin;
        class Mark;

        struct State : public vsg::Object
        {
            std::vector<vsg::ref_ptr<vsg::QueryPool>> pools;
            std::atomic<uint64_t> frame{ 0 };
        };

        vsg::ref_ptr<vsg::Device> mDevice;
        vsg::ref_ptr<State> mState;
        uint32_t mCount;
        uint32_t mExtraNext;
        double mPeriodMs;
        std::vector<std::string> mLabels;
        std::vector<double> mSums;
        std::vector<double> mOffsets; // sum of the times from the start of the frame, for the order in the report
        uint64_t mLastRead = 0;
        uint32_t mFrames = 0;
        uint64_t mPrevBegin = 0;
        uint64_t mPrevEnd = 0;
        uint64_t mPrevFrame = 0;
        double mGapSum = 0.0;
        double mPeriodSum = 0.0;
        uint32_t mGapCount = 0;
        std::chrono::steady_clock::time_point mLastLog;
    };
}

#endif
