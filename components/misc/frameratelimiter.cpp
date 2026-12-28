#include "frameratelimiter.hpp"

#ifdef _WIN32
#include <windows.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

namespace Misc
{
    void sleepFor(std::chrono::steady_clock::duration duration)
    {
#ifdef _WIN32
        static thread_local const HANDLE sTimer = CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
        // In steps of 100 ns, a negative number counts from now
        LARGE_INTEGER time;
        time.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count() / 100;
        if (sTimer && SetWaitableTimer(sTimer, &time, 0, nullptr, nullptr, FALSE)
            && WaitForSingleObject(sTimer, INFINITE) == WAIT_OBJECT_0)
            return;
#endif
        std::this_thread::sleep_for(duration);
    }
}
