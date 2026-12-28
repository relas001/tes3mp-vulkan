#ifndef OPENMW_COMPONENTS_MISC_HASH128_H
#define OPENMW_COMPONENTS_MISC_HASH128_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace Misc
{
    using Hash128 = std::array<std::uint64_t, 2>;

    // MurmurHash3_x64_128 by Austin Appleby, public domain. Start with the hash of other data to combine them.
    inline Hash128 hash128(const void* data, std::size_t size, const Hash128& start = {})
    {
        constexpr std::uint64_t c1 = 0x87c37b91114253d5ull;
        constexpr std::uint64_t c2 = 0x4cf5ad432745937full;
        const auto rotate = [](std::uint64_t v, int bits) { return (v << bits) | (v >> (64 - bits)); };
        const auto mix = [](std::uint64_t v) {
            v ^= v >> 33;
            v *= 0xff51afd7ed558ccdull;
            v ^= v >> 33;
            v *= 0xc4ceb9fe1a85ec53ull;
            v ^= v >> 33;
            return v;
        };

        auto bytes = static_cast<const unsigned char*>(data);
        std::uint64_t h1 = start[0];
        std::uint64_t h2 = start[1];
        std::uint64_t k[2];
        std::size_t left = size;
        for (; left >= sizeof(k); left -= sizeof(k), bytes += sizeof(k))
        {
            std::memcpy(k, bytes, sizeof(k));
            h1 ^= rotate(k[0] * c1, 31) * c2;
            h1 = (rotate(h1, 27) + h2) * 5 + 0x52dce729;
            h2 ^= rotate(k[1] * c2, 33) * c1;
            h2 = (rotate(h2, 31) + h1) * 5 + 0x38495ab5;
        }
        if (left > 0)
        {
            k[0] = k[1] = 0;
            std::memcpy(k, bytes, left);
            h2 ^= rotate(k[1] * c2, 33) * c1;
            h1 ^= rotate(k[0] * c1, 31) * c2;
        }

        h1 ^= size;
        h2 ^= size;
        h1 += h2;
        h2 += h1;
        h1 = mix(h1);
        h2 = mix(h2);
        h1 += h2;
        h2 += h1;
        return { h1, h2 };
    }
}

#endif
