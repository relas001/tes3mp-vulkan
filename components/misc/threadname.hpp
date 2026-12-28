#ifndef OPENMW_COMPONENTS_MISC_THREADNAME_H
#define OPENMW_COMPONENTS_MISC_THREADNAME_H

#ifdef __linux__
#include <pthread.h>
#endif

#include <string>
#include <thread>

namespace Misc
{
    // The names show up in top -H, perf and debuggers. Longer than 15 characters is an error, so cut them.

    inline void setThreadName(std::thread& thread, const std::string& name)
    {
#ifdef __linux__
        pthread_setname_np(thread.native_handle(), name.substr(0, 15).c_str());
#endif
    }

    inline void setCurrentThreadName(const std::string& name)
    {
#ifdef __linux__
        pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
#endif
    }
}

#endif
