#ifndef VSGOPENMW_VSGUTIL_UPLOADBUDGET_H
#define VSGOPENMW_VSGUTIL_UPLOADBUDGET_H

#include <atomic>
#include <cstdint>

namespace vsg
{
    // Bytes that wait for their first transfer. Added by our VSG patch, see TransferTask.cpp.
    extern std::atomic<uint64_t> tes3mpTransferPending;
}

namespace vsgUtil
{
    // Uploading a lot of new data in one frame makes it stutter, so whoever prepares objects while the game runs stops
    // at this much and goes on in the next frame
    constexpr uint64_t sUploadBudget = uint64_t(12) * 1024 * 1024;

    inline uint64_t pendingUploadBytes()
    {
        return vsg::tes3mpTransferPending.load(std::memory_order_relaxed);
    }
}

#endif
