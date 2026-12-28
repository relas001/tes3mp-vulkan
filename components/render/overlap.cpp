#include "overlap.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>

#include <vsg/app/CommandGraph.h>
#include <vsg/app/RecordAndSubmitTask.h>
#include <vsg/app/TransferTask.h>
#include <vsg/app/Viewer.h>
#include <vsg/core/Exception.h>
#include <vsg/vk/CommandBuffer.h>

#include <components/animation/transform.hpp>
#include <components/misc/threadname.hpp>

#include "lowlatency.hpp"

namespace Render
{
    namespace
    {
        bool isSynchronous(const vsg::CommandGraph& graph)
        {
            bool sync = false;
            graph.getValue("syncRecord", sync);
            return sync;
        }

        void report(const char* what, VkResult result)
        {
            static int reported = 0;
            if (reported < 10)
            {
                ++reported;
                std::cerr << "FrameOverlap: " << what << " VkResult " << result << std::endl;
            }
        }
    }

    void throwIfDeviceLost(vsg::Viewer& viewer)
    {
        for (auto& task : viewer.recordAndSubmitTasks)
        {
            if (vkDeviceWaitIdle(*task->device) == VK_ERROR_DEVICE_LOST)
                throw std::runtime_error("The graphics driver has stopped working (VK_ERROR_DEVICE_LOST). "
                                         "If this happens again, try a newer driver.");
        }
    }

    FrameOverlap::FrameOverlap(vsg::Viewer& viewer)
        : mViewer(viewer)
    {
    }

    FrameOverlap::~FrameOverlap()
    {
        {
            std::lock_guard lock(mMutex);
            mQuit = true;
        }
        mWake.notify_all();
        for (auto& thread : mThreads)
            thread.join();
    }

    bool FrameOverlap::supported() const
    {
        return mViewer.recordAndSubmitTasks.size() == 1;
    }

    void FrameOverlap::fail(const std::string& message)
    {
        std::lock_guard lock(mMutex);
        if (mError.empty())
            mError = message;
    }

    void FrameOverlap::run(size_t index)
    {
        // Use the copies of the poses, see Anim::Transform::recordPose
        Anim::sRecordThread = true;
        uint64_t seen = 0;
        while (true)
        {
            std::function<void()> job;
            {
                std::unique_lock lock(mMutex);
                mWake.wait(lock, [&] { return mQuit || mGeneration != seen; });
                if (mQuit)
                    return;
                seen = mGeneration;
                if (index < mJobs.size())
                    job = mJobs[index];
            }
            if (!job)
                continue;
            try
            {
                job();
            }
            catch (const vsg::Exception& e)
            {
                fail(e.message + " VkResult " + std::to_string(e.result));
            }
            catch (const std::exception& e)
            {
                fail(e.what());
            }
            bool submit = false;
            {
                std::lock_guard lock(mMutex);
                submit = --mRemaining == 0 && mWorkerSubmits;
                if (index == 0)
                    mTransferDone = true; // the transfer is always the first job
            }
            if (submit)
                submitFrame();
            mDone.notify_all();
        }
    }

    void FrameOverlap::submitFrame()
    {
        bool failed = false;
        {
            std::lock_guard lock(mMutex);
            failed = !mError.empty();
        }
        int32_t result = VK_SUCCESS;
        bool presented = false;
        if (!failed)
        {
            try
            {
                {
                    LowLatency::SubmitScope submit(mLowLatency, mPresentId);
                    result = mViewer.recordAndSubmitTasks.front()->finish(mRecorded);
                }
                // Safe here, the main thread doesn't touch the swapchain until this frame is finished
                if (result == VK_SUCCESS)
                {
                    LowLatency::PresentScope scope(mLowLatency, mPresentId);
                    mViewer.present();
                    presented = true;
                    scope.presented = true;
                }
            }
            catch (const vsg::Exception& e)
            {
                fail(e.message + " VkResult " + std::to_string(e.result));
            }
            catch (const std::exception& e)
            {
                fail(e.what());
            }
        }
        std::lock_guard lock(mMutex);
        mSubmitResult = result;
        mSubmitted = true;
        mPresented = presented;
    }

    void FrameOverlap::kick(uint64_t presentId, LowLatency* lowLatency)
    {
        auto& task = *mViewer.recordAndSubmitTasks.front();
        mPresentId = presentId;
        mLowLatency = lowLatency;

        // What vsg::Viewer::recordAndSubmit does
        for (auto& graph : task.commandGraphs)
            graph->reset();

        if (VkResult result = task.start(); result != VK_SUCCESS)
            report("RecordAndSubmitTask::start()", result);
        if (onStart)
            onStart();

        mRecorded = vsg::RecordedCommandBuffers::create();
        const auto recorded = mRecorded;
        const vsg::ref_ptr<vsg::FrameStamp> frameStamp(mViewer.getFrameStamp());
        const auto pager = task.databasePager;
        auto* taskPtr = &task;

        // The order never changes, so each thread always gets the same job
        std::vector<std::function<void()>> jobs;
        if (task.transferTask)
        {
            auto transferTask = task.transferTask;
            jobs.emplace_back([transferTask, taskPtr] {
                auto transfer = transferTask->transferData(vsg::TransferTask::TRANSFER_BEFORE_RECORD_TRAVERSAL);
                if (transfer.result != VK_SUCCESS)
                    report("early TransferTask::transferData()", transfer.result);
                else if (transfer.dataTransferredSemaphore)
                    taskPtr->earlyDataTransferredSemaphore = transfer.dataTransferredSemaphore;
            });
        }
        for (auto& graph : task.commandGraphs)
        {
            if (isSynchronous(*graph))
                continue;
            jobs.emplace_back([graph, recorded, frameStamp, pager] { graph->record(recorded, frameStamp, pager); });
        }

        while (mThreads.size() < jobs.size())
        {
            const size_t index = mThreads.size();
            mThreads.emplace_back([this, index] { run(index); });
            Misc::setThreadName(mThreads.back(),
                (index == 0 && task.transferTask) ? "mt-transfer" : "mt-record-" + std::to_string(index));
        }

        // The GUI comes first, while nothing else is running
        mInFlight = true;
        for (auto& graph : task.commandGraphs)
        {
            if (isSynchronous(*graph))
                graph->record(recorded, frameStamp, pager);
        }

        {
            std::lock_guard lock(mMutex);
            mJobs = std::move(jobs);
            mRemaining = mJobs.size();
            mWorkerSubmits = !mJobs.empty();
            mSubmitted = false;
            mPresented = false;
            mSubmitResult = VK_SUCCESS;
            mError.clear();
            mTransferDone = !task.transferTask;
            ++mGeneration;
        }
        mWake.notify_all();
    }

    bool FrameOverlap::finish()
    {
        if (!mInFlight)
            return false;
        const auto start = std::chrono::steady_clock::now();
        std::string error;
        bool submitted = false;
        bool presented = false;
        int32_t result = VK_SUCCESS;
        {
            std::unique_lock lock(mMutex);
            mDone.wait(lock, [&] { return mRemaining == 0 && (!mWorkerSubmits || mSubmitted); });
            error = mError;
            submitted = mSubmitted;
            presented = mPresented;
            result = mSubmitResult;
        }
        mLastWait = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        mInFlight = false;
        auto recorded = std::move(mRecorded);
        // There were no jobs, so nobody has submitted the frame
        if (error.empty() && !submitted)
        {
            LowLatency::SubmitScope submit(mLowLatency, mPresentId);
            result = mViewer.recordAndSubmitTasks.front()->finish(recorded);
        }
        if (!error.empty() || result != VK_SUCCESS)
            throwIfDeviceLost(mViewer);
        if (!error.empty())
            throw std::runtime_error("FrameOverlap: " + error);
        if (result != VK_SUCCESS)
            report("RecordAndSubmitTask::finish()", static_cast<VkResult>(result));
        return presented;
    }

    void FrameOverlap::waitForEarlyTransfer()
    {
        if (!mInFlight)
            return;
        std::unique_lock lock(mMutex);
        mDone.wait(lock, [&] { return mTransferDone || mRemaining == 0; });
    }

    void FrameOverlap::waitForRecording()
    {
        if (!mInFlight)
            return;
        std::unique_lock lock(mMutex);
        mDone.wait(lock, [&] { return mRemaining == 0; });
    }
}
