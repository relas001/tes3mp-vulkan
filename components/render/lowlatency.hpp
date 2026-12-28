#ifndef VSGOPENMW_RENDER_LOWLATENCY_H
#define VSGOPENMW_RENDER_LOWLATENCY_H

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>

#include <vsg/core/ref_ptr.h>
#include <vsg/vk/vulkan.h>

namespace vsg
{
    class Device;
}

namespace Render
{
    // NVIDIA Reflex (VK_NV_low_latency2), the short frame queue and measuring the latency up to the screen
    // (VK_KHR_present_wait).
    // With vsync the game runs ahead and finished frames wait for the screen, so the input gets there one or two
    // refreshes later. Reflex holds back the main thread at the start of the frame, before the input is read. The
    // driver needs markers for the parts of each frame, and the submit and the present have to carry the same
    // number. VSG passes it on through thread_local variables, see the VSG patches.
    // Presented frames are waited for in a separate thread. The swapchain must not be destroyed meanwhile, there is
    // a hook in VSG for that.
    // The driver doesn't get the framerate limit, Engine::loop() keeps it.
    class LowLatency
    {
    public:
        struct Support
        {
            bool presentId = false; // VK_KHR_present_id
            bool presentWait = false; // VK_KHR_present_wait
            bool reflex = false; // VK_NV_low_latency2 (+ VK_KHR_timeline_semaphore)
        };
        // Before the device gets created
        static void setSupport(const Support& support);
        static const Support& support();

        explicit LowLatency(vsg::ref_ptr<vsg::Device> device);
        ~LowLatency();

        // Takes effect at the start of the next frame
        void setEnabled(bool enabled);
        bool enabled() const { return mEnabled; }
        // Latency for the statistics window
        void setMeasuring(bool measuring);

        // At the start of a frame, before the input is read, wait until the screen shows frame N - 1 - depth. The
        // waiting moves from after the input to before it. If the frames miss their refresh then, the depth grows
        // by one, up to 3, which is the same as no limit. Only works with vsync, there is no queue without it.
        void setQueueLimit(bool enabled);
        // The depth the queue starts with when the limit gets switched on
        static void setQueueStartDepth(int depth);
        // -1 if there is no limit
        int queueDepth() const;
        // Seconds the last frame has waited for the queue
        double lastQueueWait() const { return mQueueWait; }

        // Main thread, after the image was acquired
        void setSwapchain(VkSwapchainKHR swapchain);

        // Main thread, before the input is read. Returns the number of the frame.
        uint64_t beginFrame();
        // Any thread
        void marker(uint64_t id, VkLatencyMarkerNV marker);
        // The thread that submits the frame
        void beforeSubmit(uint64_t id);
        void afterSubmit(uint64_t id);
        // The thread that presents the frame
        void beforePresent(uint64_t id);
        void afterPresent(uint64_t id, bool presented);

        // Average time from input to screen over the last half a second, in seconds. Negative if nothing was
        // measured.
        double averageLatency();

        // Resets the numbers for VSG even if there is an exception
        struct SubmitScope
        {
            SubmitScope(LowLatency* lowLatency, uint64_t id)
                : mLowLatency(lowLatency)
                , mId(id)
            {
                if (mLowLatency)
                    mLowLatency->beforeSubmit(mId);
            }
            ~SubmitScope()
            {
                if (mLowLatency)
                    mLowLatency->afterSubmit(mId);
            }
            SubmitScope(const SubmitScope&) = delete;
            SubmitScope& operator=(const SubmitScope&) = delete;

        private:
            LowLatency* mLowLatency;
            uint64_t mId;
        };
        struct PresentScope
        {
            PresentScope(LowLatency* lowLatency, uint64_t id)
                : mLowLatency(lowLatency)
                , mId(id)
            {
                if (mLowLatency)
                    mLowLatency->beforePresent(mId);
            }
            ~PresentScope()
            {
                if (mLowLatency)
                    mLowLatency->afterPresent(mId, presented);
            }
            PresentScope(const PresentScope&) = delete;
            PresentScope& operator=(const PresentScope&) = delete;
            bool presented = false;

        private:
            LowLatency* mLowLatency;
            uint64_t mId;
        };

    private:
        void applyMode(VkSwapchainKHR swapchain);
        void sleep(VkSwapchainKHR swapchain);
        void waitLoop();
        void waitForQueue(uint64_t next);
        void notePresented(uint64_t id, std::chrono::steady_clock::time_point at);
        void swapchainDestroyed(VkSwapchainKHR swapchain);
        static void onSwapchainDestroy(VkSwapchainKHR swapchain);

        struct Pending
        {
            uint64_t id = 0;
            VkSwapchainKHR swapchain = VK_NULL_HANDLE;
            uint64_t epoch = 0;
            std::chrono::steady_clock::time_point input;
        };
        struct Sample
        {
            std::chrono::steady_clock::time_point at;
            double latency = 0;
        };

        vsg::ref_ptr<vsg::Device> mDevice;
        VkDevice mVkDevice = VK_NULL_HANDLE;
        PFN_vkSetLatencySleepModeNV mSetLatencySleepMode = nullptr;
        PFN_vkLatencySleepNV mLatencySleep = nullptr;
        PFN_vkSetLatencyMarkerNV mSetLatencyMarker = nullptr;
        PFN_vkWaitSemaphoresKHR mWaitSemaphores = nullptr;
        PFN_vkWaitForPresentKHR mWaitForPresent = nullptr;
        VkSemaphore mSleepSemaphore = VK_NULL_HANDLE;
        uint64_t mSleepValue = 0;

        std::atomic<bool> mEnabled{ false };
        std::atomic<bool> mModeDirty{ true };
        VkSwapchainKHR mModeSwapchain = VK_NULL_HANDLE; // the swapchain that already has the mode
        std::atomic<VkSwapchainKHR> mSwapchain{ VK_NULL_HANDLE };
        // Locked while a frame is presented. Only vkWaitForPresentKHR may use the swapchain at the same time.
        std::mutex mSwapchainMutex;
        uint64_t mFrameId = 0; // the last frame that was started, main thread
        std::atomic<uint64_t> mLastPresentId{ 0 }; // has to grow, a repeated present (loading screen) gets no number
        bool mSleepFailed = false;

        // Start of the frame by its number
        static constexpr size_t sInputRing = 64;
        std::array<std::chrono::steady_clock::time_point, sInputRing> mInputTimes{};
        std::array<std::chrono::steady_clock::time_point, sInputRing> mPresentTimes{};
        std::array<float, sInputRing> mQueueWaits{};
        std::mutex mInputMutex;

        std::atomic<bool> mQueueLimit{ false };
        std::atomic<int> mQueueDepth{ 1 };
        uint64_t mQueueFrom = 0; // main thread, frames up to this one may have been presented unnoticed
        double mQueueWait = 0; // main thread
        std::atomic<int64_t> mWarmupUntil{ 0 }; // steady_clock in nanoseconds
        std::mutex mPresentedMutex;
        std::condition_variable mPresentedWake;
        uint64_t mPresentedId = 0; // guarded by mPresentedMutex
        // Guarded by mPresentedMutex, the wait has timed out with this mPresentedId
        uint64_t mQueueStalled = ~uint64_t(0);
        // Used by the waiting thread only
        uint64_t mShownId = 0;
        std::chrono::steady_clock::time_point mShownAt;
        std::deque<double> mShownIntervals;
        std::deque<double> mSpans; // from the start of a frame to its present, seconds
        std::chrono::steady_clock::time_point mQuietUntil; // misses don't count until then
        std::deque<std::chrono::steady_clock::time_point> mMisses;

        std::atomic<bool> mMeasuring{ false };
        std::thread mWaiter;
        std::mutex mQueueMutex;
        std::condition_variable mQueueWake;
        std::deque<Pending> mQueue;
        bool mQuit = false;
        std::mutex mUseMutex; // held inside of vkWaitForPresentKHR
        std::atomic<uint64_t> mEpoch{ 1 }; // grows with every destroyed swapchain
        std::mutex mSamplesMutex;
        std::deque<Sample> mSamples;
    };
}

#endif
