#include "gputimer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <sstream>

#include <vsg/vk/CommandBuffer.h>

#include <components/debug/debuglog.hpp>

namespace MWRender
{
    class GpuTimer::Begin : public vsg::Inherit<vsg::Command, Begin>
    {
    public:
        vsg::ref_ptr<State> state;
        void record(vsg::CommandBuffer& commandBuffer) const override
        {
            const uint64_t frame = state->frame.load();
            if (frame == 0)
                return;
            const auto& pool = state->pools[frame % sRing];
            vkCmdResetQueryPool(commandBuffer, pool->vk(), 0, pool->queryCount);
            vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool->vk(), 0);
        }
    };

    class GpuTimer::Mark : public vsg::Inherit<vsg::Command, Mark>
    {
    public:
        vsg::ref_ptr<State> state;
        uint32_t index = 0;
        void record(vsg::CommandBuffer& commandBuffer) const override
        {
            const uint64_t frame = state->frame.load();
            if (frame == 0)
                return;
            const auto& pool = state->pools[frame % sRing];
            vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool->vk(), index);
        }
    };

    bool GpuTimer::enabled()
    {
        return std::getenv("TES3MP_GPU_TIMING") != nullptr;
    }

    GpuTimer::GpuTimer(vsg::ref_ptr<vsg::Device> device, uint32_t maxMarks)
        : mDevice(device)
        , mState(new State)
        , mCount(maxMarks + sExtraMarks)
        , mExtraNext(maxMarks)
        , mPeriodMs(device->getPhysicalDevice()->getProperties().limits.timestampPeriod * 1e-6)
        , mLabels(maxMarks + sExtraMarks)
        , mSums(maxMarks + sExtraMarks, 0.0)
        , mOffsets(maxMarks + sExtraMarks, 0.0)
    {
        for (uint32_t i = 0; i < sRing; ++i)
            mState->pools.push_back(vsg::QueryPool::create(device.get(), 0, VK_QUERY_TYPE_TIMESTAMP, mCount, 0));
        mLabels[0] = "start";
        Log(Debug::Info) << "GPU timing: on, " << mCount << " marks, timestamp period "
                         << device->getPhysicalDevice()->getProperties().limits.timestampPeriod << " ns";
    }

    vsg::ref_ptr<vsg::Command> GpuTimer::begin()
    {
        auto command = Begin::create();
        command->state = mState;
        return command;
    }

    vsg::ref_ptr<vsg::Command> GpuTimer::mark(uint32_t index, const std::string& label)
    {
        if (index >= mCount)
            return {};
        mLabels[index] = label;
        auto command = Mark::create();
        command->state = mState;
        command->index = index;
        return command;
    }

    vsg::ref_ptr<vsg::Command> GpuTimer::extraMark(const std::string& label)
    {
        if (mExtraNext >= mCount)
            return {};
        return mark(mExtraNext++, label);
    }

    void GpuTimer::newFrame()
    {
        mState->frame.fetch_add(1);
    }

    void GpuTimer::report()
    {
        const auto now = std::chrono::steady_clock::now();
        if (mLastLog == std::chrono::steady_clock::time_point{})
            mLastLog = now;
        // Called before newFrame(), so this is the frame that was recorded last
        const uint64_t recorded = mState->frame.load();
        if (recorded < sRing)
            return;
        // The next frame uses a different pool
        const uint64_t frame = recorded - 3;
        if (frame > mLastRead)
        {
            mLastRead = frame;
            std::vector<uint64_t> data(2 * mCount);
            const VkResult result = vkGetQueryPoolResults(*mDevice, mState->pools[frame % sRing]->vk(), 0, mCount,
                data.size() * sizeof(uint64_t), data.data(), 2 * sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            // Skip the frame if its first or last mark is missing
            if ((result == VK_SUCCESS || result == VK_NOT_READY) && data[1] != 0 && data[2 * sLastMark + 1] != 0)
            {
                // Sort by time, the graphs may be recorded in any order
                std::vector<std::pair<uint64_t, uint32_t>> marks;
                for (uint32_t i = 0; i < mCount; ++i)
                    if (data[2 * i + 1] != 0)
                        marks.emplace_back(data[2 * i], i);
                std::sort(marks.begin(), marks.end());
                const uint64_t begin = data[0];
                for (size_t m = 1; m < marks.size(); ++m)
                {
                    mSums[marks[m].second] += static_cast<double>(marks[m].first - marks[m - 1].first) * mPeriodMs;
                    mOffsets[marks[m].second] += static_cast<double>(marks[m].first - begin) * mPeriodMs;
                }
                if (mPrevFrame != 0 && frame == mPrevFrame + 1 && begin > mPrevEnd && begin > mPrevBegin)
                {
                    mGapSum += static_cast<double>(begin - mPrevEnd) * mPeriodMs;
                    mPeriodSum += static_cast<double>(begin - mPrevBegin) * mPeriodMs;
                    ++mGapCount;
                }
                mPrevFrame = frame;
                mPrevBegin = begin;
                mPrevEnd = marks.back().first;
                ++mFrames;
            }
        }
        if (now - mLastLog < std::chrono::seconds(2) || mFrames == 0)
            return;

        // In the order they appear in the frame
        std::vector<std::pair<double, uint32_t>> order;
        for (uint32_t i = 1; i < mCount; ++i)
            if (mSums[i] > 0.0)
                order.emplace_back(mOffsets[i] / mFrames, i);
        std::sort(order.begin(), order.end());

        std::ostringstream line;
        line << std::fixed << std::setprecision(2) << "GPU ms:";
        double total = 0.0;
        for (const auto& [offset, i] : order)
        {
            const double ms = mSums[i] / mFrames;
            total += ms;
            line << " " << mLabels[i] << " " << ms << ",";
        }
        line << " total " << total;
        if (mGapCount > 0)
            line << ", gap " << mGapSum / mGapCount << ", period " << mPeriodSum / mGapCount;
        line << " (" << mFrames << " frames)";
        Log(Debug::Info) << line.str();
        std::fill(mSums.begin(), mSums.end(), 0.0);
        std::fill(mOffsets.begin(), mOffsets.end(), 0.0);
        mFrames = 0;
        mGapSum = mPeriodSum = 0.0;
        mGapCount = 0;
        mLastLog = now;
    }
}
