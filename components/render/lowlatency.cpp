#include "lowlatency.hpp"

#include <algorithm>
#include <iostream>
#include <vector>

#include <vsg/vk/Device.h>

#include <components/misc/threadname.hpp>

namespace vsg
{
    // From the VSG patches, there is no header for these
    extern const void* tes3mpSwapchainCreateNext;
    extern void (*tes3mpSwapchainDestroyHook)(VkSwapchainKHR swapchain);
    extern thread_local uint64_t tes3mpPresentId;
    extern thread_local uint64_t tes3mpSubmitPresentId;
}

namespace Render
{
    namespace
    {
        LowLatency::Support sSupport;
        // Reflex only works with swapchains that were created with this
        const VkSwapchainLatencyCreateInfoNV sSwapchainLatency{ VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV,
            nullptr, VK_TRUE };
        std::atomic<LowLatency*> sInstance{ nullptr };
        std::atomic<int> sQueueStartDepth{ 1 };

        constexpr uint64_t sSleepTimeoutNs = 100'000'000;
        constexpr uint64_t sPresentWaitStepNs = 5'000'000; // the destruction of the swapchain may have to wait that long
        constexpr auto sGiveUp = std::chrono::seconds(1); // the frame never got to the screen, the window is minimized
        constexpr auto sAverageWindow = std::chrono::milliseconds(500);
        constexpr size_t sMaxPending = 16;
        constexpr auto sQueueTimeout = std::chrono::milliseconds(100); // nothing gets presented, the window is minimized
        constexpr int sMaxQueueDepth = 3;
        constexpr auto sMissWindow = std::chrono::seconds(3);
        constexpr size_t sMissesToDeepen = 3;
        constexpr float sPacedWait = 0.0002f; // the frame has waited for the queue

        // A frame that took long by itself is late without any queue, so it isn't a miss. Don't count misses for a
        // second after such a hitch and for the first seconds after switching on.
        constexpr auto sWarmup = std::chrono::seconds(5);
        constexpr auto sQuietAfterHitch = std::chrono::seconds(1);

        double median(const std::deque<double>& values)
        {
            std::vector<double> sorted(values.begin(), values.end());
            std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
            return sorted[sorted.size() / 2];
        }
    }

    void LowLatency::setSupport(const Support& support)
    {
        sSupport = support;
        vsg::tes3mpSwapchainCreateNext = support.reflex ? &sSwapchainLatency : nullptr;
    }

    const LowLatency::Support& LowLatency::support()
    {
        return sSupport;
    }

    LowLatency::LowLatency(vsg::ref_ptr<vsg::Device> device)
        : mDevice(device)
        , mVkDevice(device->vk())
    {
        if (sSupport.reflex)
        {
            device->getProcAddr(mSetLatencySleepMode, "vkSetLatencySleepModeNV");
            device->getProcAddr(mLatencySleep, "vkLatencySleepNV");
            device->getProcAddr(mSetLatencyMarker, "vkSetLatencyMarkerNV");
            device->getProcAddr(mWaitSemaphores, "vkWaitSemaphoresKHR", "vkWaitSemaphores");
            VkSemaphoreTypeCreateInfoKHR type{};
            type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO_KHR;
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE_KHR;
            type.initialValue = 0;
            VkSemaphoreCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            info.pNext = &type;
            if (!mSetLatencySleepMode || !mLatencySleep || !mSetLatencyMarker || !mWaitSemaphores
                || vkCreateSemaphore(mVkDevice, &info, nullptr, &mSleepSemaphore) != VK_SUCCESS)
            {
                std::cerr << "NVIDIA Reflex: driver functions or timeline semaphore unavailable -- off" << std::endl;
                mSleepSemaphore = VK_NULL_HANDLE;
                sSupport.reflex = false;
            }
        }
        if (sSupport.presentWait)
        {
            device->getProcAddr(mWaitForPresent, "vkWaitForPresentKHR");
            if (!mWaitForPresent)
                sSupport.presentWait = false;
        }
        std::cout << "NVIDIA Reflex: " << (sSupport.reflex ? "available" : "not available")
                  << "; latency to screen: " << (sSupport.presentWait ? "measurable" : "not measurable") << std::endl;

        sInstance = this;
        vsg::tes3mpSwapchainDestroyHook = &LowLatency::onSwapchainDestroy;
        if (sSupport.presentWait)
        {
            mWaiter = std::thread([this] { waitLoop(); });
            Misc::setThreadName(mWaiter, "present-wait");
        }
    }

    LowLatency::~LowLatency()
    {
        {
            std::lock_guard lock(mQueueMutex);
            mQuit = true;
            mQueue.clear();
        }
        mQueueWake.notify_all();
        if (mWaiter.joinable())
            mWaiter.join();
        vsg::tes3mpSwapchainDestroyHook = nullptr;
        sInstance = nullptr;
        vsg::tes3mpPresentId = 0;
        vsg::tes3mpSubmitPresentId = 0;
        if (mSleepSemaphore != VK_NULL_HANDLE)
        {
            // The last sleep may have timed out, the semaphore can't be destroyed before it's signaled
            if (mSleepValue != 0)
            {
                VkSemaphoreWaitInfoKHR wait{};
                wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO_KHR;
                wait.semaphoreCount = 1;
                wait.pSemaphores = &mSleepSemaphore;
                wait.pValues = &mSleepValue;
                mWaitSemaphores(mVkDevice, &wait, sSleepTimeoutNs);
            }
            vkDestroySemaphore(mVkDevice, mSleepSemaphore, nullptr);
        }
    }

    void LowLatency::setEnabled(bool enabled)
    {
        if (mEnabled.exchange(enabled) != enabled)
            mModeDirty = true;
    }

    void LowLatency::setMeasuring(bool measuring)
    {
        if (mMeasuring.exchange(measuring) == measuring)
            return;
        if (!measuring)
        {
            // The short queue still needs the presents
            if (!mQueueLimit)
            {
                std::lock_guard lock(mQueueMutex);
                mQueue.clear();
            }
            std::lock_guard lock(mSamplesMutex);
            mSamples.clear();
        }
    }

    void LowLatency::setQueueLimit(bool enabled)
    {
        if (mQueueLimit.load() == enabled)
            return;
        if (enabled)
        {
            mQueueDepth = std::clamp(sQueueStartDepth.load(), 1, sMaxQueueDepth);
            mQueueFrom = mFrameId; // their presents may have gone unnoticed
            mWarmupUntil = std::chrono::duration_cast<std::chrono::nanoseconds>(
                (std::chrono::steady_clock::now() + sWarmup).time_since_epoch())
                               .count();
            std::lock_guard lock(mPresentedMutex);
            mQueueStalled = ~uint64_t(0);
        }
        mQueueLimit = enabled;
        std::cout << "Short frame queue: " << (enabled ? "on" : "off") << std::endl;
    }

    void LowLatency::setQueueStartDepth(int depth)
    {
        sQueueStartDepth = depth;
    }

    int LowLatency::queueDepth() const
    {
        if (!mQueueLimit || !sSupport.presentWait || !sSupport.presentId)
            return -1;
        return mQueueDepth;
    }

    void LowLatency::waitForQueue(uint64_t next)
    {
        mQueueWait = 0;
        if (!mQueueLimit || !sSupport.presentWait || !sSupport.presentId || mSwapchain.load() == VK_NULL_HANDLE)
            return;
        const uint64_t depth = static_cast<uint64_t>(std::clamp(mQueueDepth.load(), 1, sMaxQueueDepth));
        if (next <= depth + 1)
            return;
        const uint64_t target = next - 1 - depth;
        // Nothing to wait for: presented before the limit was switched on, or without a number
        if (target <= mQueueFrom || target > mLastPresentId)
            return;
        const auto start = std::chrono::steady_clock::now();
        {
            std::unique_lock lock(mPresentedMutex);
            if (mPresentedId < target && mPresentedId != mQueueStalled)
            {
                if (!mPresentedWake.wait_for(lock, sQueueTimeout, [&] { return mPresentedId >= target; }))
                {
                    // Don't time out every frame while the window is minimized
                    mQueueStalled = mPresentedId;
                }
            }
        }
        mQueueWait = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    void LowLatency::notePresented(uint64_t id, std::chrono::steady_clock::time_point at)
    {
        {
            std::lock_guard lock(mPresentedMutex);
            if (id > mPresentedId)
                mPresentedId = id;
        }
        mPresentedWake.notify_all();

        // A frame that has waited for the queue and still came 1.5 times later than usual has missed its refresh.
        // That computer needs one more frame in reserve.
        const bool consecutive = mShownId != 0 && id == mShownId + 1;
        const double interval = consecutive ? std::chrono::duration<double>(at - mShownAt).count() : 0.0;
        mShownId = id;
        mShownAt = at;
        if (!consecutive || !mQueueLimit)
            return;
        float waited = 0.f;
        double span = 0.0;
        {
            std::lock_guard lock(mInputMutex);
            waited = mQueueWaits[id % sInputRing];
            span = std::chrono::duration<double>(mPresentTimes[id % sInputRing] - mInputTimes[id % sInputRing]).count();
        }
        mShownIntervals.push_back(interval);
        while (mShownIntervals.size() > 33)
            mShownIntervals.pop_front();
        if (span > 0.0)
        {
            mSpans.push_back(span);
            while (mSpans.size() > 33)
                mSpans.pop_front();
        }
        if (mShownIntervals.size() < 9 || mSpans.size() < 9)
            return;
        const double usual = median(mShownIntervals);
        const double usualSpan = median(mSpans);
        // A hitch
        if (span > usualSpan * 1.5 + 0.002 || interval > usual * 4.0)
        {
            mQuietUntil = at + sQuietAfterHitch;
            return;
        }
        const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
        if (at < mQuietUntil || now < mWarmupUntil.load())
            return;
        if (waited < sPacedWait || interval < usual * 1.5)
            return;
        mMisses.push_back(at);
        while (!mMisses.empty() && at - mMisses.front() > sMissWindow)
            mMisses.pop_front();
        if (mMisses.size() < sMissesToDeepen)
            return;
        mMisses.clear();
        const int depth = mQueueDepth;
        if (depth >= sMaxQueueDepth)
            return;
        mQueueDepth = depth + 1;
        std::cout << "Short frame queue: frames missed their refresh after the wait -- depth " << depth << " -> "
                  << depth + 1 << " (shown " << interval * 1000.0 << " ms after the previous, usual " << usual * 1000.0
                  << " ms; frame to present " << span * 1000.0 << " ms, usual " << usualSpan * 1000.0 << " ms)"
                  << std::endl;
    }

    void LowLatency::setSwapchain(VkSwapchainKHR swapchain)
    {
        mSwapchain = swapchain;
    }

    void LowLatency::applyMode(VkSwapchainKHR swapchain)
    {
        VkLatencySleepModeInfoNV info{};
        info.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV;
        info.lowLatencyMode = mEnabled ? VK_TRUE : VK_FALSE;
        info.lowLatencyBoost = VK_FALSE; // keeps the GPU clock high, not worth the heat on a laptop
        VkResult result;
        {
            std::lock_guard lock(mSwapchainMutex);
            result = mSetLatencySleepMode(mVkDevice, swapchain, &info);
        }
        mModeSwapchain = swapchain;
        mModeDirty = false;
        if (result != VK_SUCCESS)
            std::cerr << "NVIDIA Reflex: vkSetLatencySleepModeNV VkResult " << result << std::endl;
        else
            std::cout << "NVIDIA Reflex: " << (mEnabled ? "on" : "off") << std::endl;
    }

    void LowLatency::sleep(VkSwapchainKHR swapchain)
    {
        const uint64_t value = mSleepValue + 1;
        VkLatencySleepInfoNV info{};
        info.sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV;
        info.signalSemaphore = mSleepSemaphore;
        info.value = value;
        VkResult result;
        {
            std::lock_guard lock(mSwapchainMutex);
            result = mLatencySleep(mVkDevice, swapchain, &info);
        }
        if (result == VK_SUCCESS)
        {
            mSleepValue = value;
            VkSemaphoreWaitInfoKHR wait{};
            wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO_KHR;
            wait.semaphoreCount = 1;
            wait.pSemaphores = &mSleepSemaphore;
            wait.pValues = &value;
            result = mWaitSemaphores(mVkDevice, &wait, sSleepTimeoutNs);
        }
        if (result != VK_SUCCESS && !mSleepFailed)
        {
            mSleepFailed = true; // one message is enough
            std::cerr << "NVIDIA Reflex: sleep VkResult " << result << std::endl;
        }
    }

    uint64_t LowLatency::beginFrame()
    {
        waitForQueue(mFrameId + 1);
        const VkSwapchainKHR swapchain = mSwapchain;
        if (sSupport.reflex && swapchain != VK_NULL_HANDLE)
        {
            if (mModeDirty || swapchain != mModeSwapchain)
                applyMode(swapchain);
            if (mEnabled)
                sleep(swapchain);
        }
        const uint64_t id = ++mFrameId;
        {
            std::lock_guard lock(mInputMutex);
            mInputTimes[id % sInputRing] = std::chrono::steady_clock::now();
            mQueueWaits[id % sInputRing] = static_cast<float>(mQueueWait);
        }
        marker(id, VK_LATENCY_MARKER_SIMULATION_START_NV);
        marker(id, VK_LATENCY_MARKER_INPUT_SAMPLE_NV);
        return id;
    }

    void LowLatency::marker(uint64_t id, VkLatencyMarkerNV marker)
    {
        // A frame that is presented again (loading screen) has no markers
        if (!sSupport.reflex || !mEnabled || id == 0 || id <= mLastPresentId)
            return;
        const VkSwapchainKHR swapchain = mSwapchain;
        if (swapchain == VK_NULL_HANDLE)
            return;
        VkSetLatencyMarkerInfoNV info{};
        info.sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV;
        info.presentID = id;
        info.marker = marker;
        std::lock_guard lock(mSwapchainMutex);
        mSetLatencyMarker(mVkDevice, swapchain, &info);
    }

    void LowLatency::beforeSubmit(uint64_t id)
    {
        if (sSupport.reflex && mEnabled && id != 0 && id > mLastPresentId)
            vsg::tes3mpSubmitPresentId = id;
    }

    void LowLatency::afterSubmit(uint64_t id)
    {
        vsg::tes3mpSubmitPresentId = 0;
        marker(id, VK_LATENCY_MARKER_RENDERSUBMIT_END_NV);
    }

    void LowLatency::beforePresent(uint64_t id)
    {
        // The numbers of a swapchain have to grow, so a frame that is presented again gets none
        const bool fresh = id != 0 && id > mLastPresentId;
        vsg::tes3mpPresentId = (sSupport.presentId && fresh) ? id : 0;
        if (fresh)
            marker(id, VK_LATENCY_MARKER_PRESENT_START_NV);
        mSwapchainMutex.lock();
    }

    void LowLatency::afterPresent(uint64_t id, bool presented)
    {
        mSwapchainMutex.unlock();
        const uint64_t used = vsg::tes3mpPresentId;
        vsg::tes3mpPresentId = 0;
        if (used == 0)
            return;
        marker(id, VK_LATENCY_MARKER_PRESENT_END_NV); // before mLastPresentId changes
        mLastPresentId = used;
        {
            std::lock_guard lock(mInputMutex);
            mPresentTimes[used % sInputRing] = std::chrono::steady_clock::now();
        }
        if (!presented || !sSupport.presentWait || (!mMeasuring && !mQueueLimit))
            return;
        Pending pending;
        pending.id = used;
        pending.swapchain = mSwapchain;
        pending.epoch = mEpoch;
        {
            std::lock_guard lock(mInputMutex);
            pending.input = mInputTimes[used % sInputRing];
        }
        if (pending.swapchain == VK_NULL_HANDLE)
            return;
        {
            std::lock_guard lock(mQueueMutex);
            if (mQueue.size() >= sMaxPending)
                return;
            mQueue.push_back(pending);
        }
        mQueueWake.notify_one();
    }

    void LowLatency::waitLoop()
    {
        while (true)
        {
            Pending pending;
            {
                std::unique_lock lock(mQueueMutex);
                mQueueWake.wait(lock, [&] { return mQuit || !mQueue.empty(); });
                if (mQuit)
                    return;
                pending = mQueue.front();
                mQueue.pop_front();
            }
            while (true)
            {
                VkResult result = VK_ERROR_UNKNOWN;
                {
                    // The swapchain can't be destroyed while this is locked
                    std::lock_guard use(mUseMutex);
                    if (pending.epoch != mEpoch)
                        break;
                    result = mWaitForPresent(mVkDevice, pending.swapchain, pending.id, sPresentWaitStepNs);
                }
                if (result == VK_SUCCESS)
                {
                    const auto now = std::chrono::steady_clock::now();
                    if (mMeasuring)
                    {
                        std::lock_guard lock(mSamplesMutex);
                        mSamples.push_back(Sample{ now, std::chrono::duration<double>(now - pending.input).count() });
                        while (mSamples.size() > 1024)
                            mSamples.pop_front();
                    }
                    notePresented(pending.id, now);
                    break;
                }
                if (result != VK_TIMEOUT)
                    break; // the swapchain is outdated or the window is gone
                {
                    std::lock_guard lock(mQueueMutex);
                    if (mQuit)
                        return;
                }
                if ((!mMeasuring && !mQueueLimit) || std::chrono::steady_clock::now() - pending.input > sGiveUp)
                    break;
            }
        }
    }

    void LowLatency::swapchainDestroyed(VkSwapchainKHR swapchain)
    {
        // The waiting thread has left vkWaitForPresentKHR by now
        std::lock_guard use(mUseMutex);
        ++mEpoch;
        {
            std::lock_guard lock(mQueueMutex);
            mQueue.clear();
        }
        // Nobody will see the presents of the old swapchain, count them as shown
        {
            std::lock_guard lock(mPresentedMutex);
            mPresentedId = std::max(mPresentedId, mLastPresentId.load());
        }
        mPresentedWake.notify_all();
        VkSwapchainKHR expected = swapchain;
        mSwapchain.compare_exchange_strong(expected, VK_NULL_HANDLE);
        // The new swapchain may get the same handle
        mModeDirty = true;
    }

    void LowLatency::onSwapchainDestroy(VkSwapchainKHR swapchain)
    {
        if (LowLatency* self = sInstance.load())
            self->swapchainDestroyed(swapchain);
    }

    double LowLatency::averageLatency()
    {
        if (!mMeasuring || !sSupport.presentWait)
            return -1;
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(mSamplesMutex);
        while (!mSamples.empty() && now - mSamples.front().at > sAverageWindow)
            mSamples.pop_front();
        if (mSamples.empty())
            return -1;
        double sum = 0;
        for (const Sample& sample : mSamples)
            sum += sample.latency;
        return sum / static_cast<double>(mSamples.size());
    }
}
