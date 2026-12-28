#ifndef OPENMW_COMPONENTS_MISC_PREFETCH_H
#define OPENMW_COMPONENTS_MISC_PREFETCH_H

#include <cstddef>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace Misc
{
    constexpr std::size_t sCacheLine = 64;

    // Asks the CPU to load a cache line in advance. It's only a hint, a stale address does no harm.
    inline void prefetch(const void* address)
    {
#ifdef _MSC_VER
        _mm_prefetch(static_cast<const char*>(address), _MM_HINT_T0);
#else
        __builtin_prefetch(address);
#endif
    }

    // The same for memory that is going to be written
    inline void prefetchWrite(const void* address)
    {
#ifdef _MSC_VER
        _m_prefetchw(address);
#else
        __builtin_prefetch(address, 1);
#endif
    }

    // All cache lines of an object
    inline void prefetch(const void* address, std::size_t size)
    {
        const char* begin = static_cast<const char*>(address);
        for (std::size_t offset = 0; offset < size; offset += sCacheLine)
            prefetch(begin + offset);
    }
}

#endif
