#ifndef VSGOPENMW_RENDER_OVERLAP_H
#define VSGOPENMW_RENDER_OVERLAP_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <vsg/core/ref_ptr.h>

namespace vsg
{
    class Viewer;
    class RecordedCommandBuffers;
}

namespace Render
{
    class LowLatency;

    // Nothing can be drawn without the graphics driver. An error message is better than a picture that stands still
    // while the game goes on.
    void throwIfDeviceLost(vsg::Viewer& viewer);

    // Records frame N in its own threads while the main thread works on frame N+1.
    //
    // - Graphs with the value "syncRecord" are recorded at once in the main thread. That's the GUI, whose widgets
    //   the main thread changes all the time.
    // - Data that is uploaded before the recording (bones, uniforms) is copied in a thread of its own.
    // - The thread that finishes last uploads the rest, submits and presents the frame.
    //
    // Only works with a single record task, which is always the case with a window.
    class FrameOverlap
    {
    public:
        explicit FrameOverlap(vsg::Viewer& viewer);
        ~FrameOverlap();

        bool supported() const;
        // Called in kick(), when the command buffers of the frame may be used
        std::function<void()> onStart;
        // Starts recording, call it after viewer->update(). The id is the one from LowLatency::beginFrame.
        void kick(uint64_t presentId = 0, LowLatency* lowLatency = nullptr);
        bool inFlight() const { return mInFlight; }
        uint64_t presentId() const { return mPresentId; }
        // Waits until the frame has been submitted. Returns false if it still has to be presented.
        bool finish();
        // Waits until nothing reads the scene any more
        void waitForRecording();
        // Waits until bones, materials and uniforms have been copied and may be written again
        void waitForEarlyTransfer();
        // Time spent waiting in the last finish(), in seconds
        double lastWait() const { return mLastWait; }

    private:
        void run(size_t index);
        void fail(const std::string& message);
        void submitFrame();

        vsg::Viewer& mViewer;
        std::vector<std::thread> mThreads;
        std::mutex mMutex;
        std::condition_variable mWake;
        std::condition_variable mDone;
        std::vector<std::function<void()>> mJobs; // one per thread
        uint64_t mGeneration = 0;
        size_t mRemaining = 0;
        bool mQuit = false;
        std::string mError;
        std::atomic<bool> mInFlight{ false };
        vsg::ref_ptr<vsg::RecordedCommandBuffers> mRecorded;
        double mLastWait = 0;
        bool mWorkerSubmits = false; // false if there are no jobs
        bool mTransferDone = true; // see waitForEarlyTransfer
        bool mSubmitted = false;
        bool mPresented = false;
        int32_t mSubmitResult = 0; // VkResult
        uint64_t mPresentId = 0;
        LowLatency* mLowLatency = nullptr;
    };
}

#endif
