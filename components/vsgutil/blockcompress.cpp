#include "blockcompress.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace vsgUtil
{
    namespace
    {
        uint16_t u16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
        uint32_t u32(const uint8_t* p)
        {
            return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        }
        void put16(uint8_t* p, uint16_t value)
        {
            p[0] = uint8_t(value);
            p[1] = uint8_t(value >> 8);
        }
        void put32(uint8_t* p, uint32_t value)
        {
            for (int i = 0; i < 4; ++i)
                p[i] = uint8_t(value >> (8 * i));
        }

        int expand5(int v) { return (v << 3) | (v >> 2); }
        int expand6(int v) { return (v << 2) | (v >> 4); }

        void color565(uint16_t c, uint8_t out[3])
        {
            out[0] = uint8_t(expand5((c >> 11) & 31));
            out[1] = uint8_t(expand6((c >> 5) & 63));
            out[2] = uint8_t(expand5(c & 31));
        }

        // BC2 and BC3 have no three color mode
        void colorPalette(uint16_t c0, uint16_t c1, bool alwaysFour, uint8_t palette[4][4])
        {
            color565(c0, palette[0]);
            color565(c1, palette[1]);
            palette[0][3] = palette[1][3] = 255;
            if (alwaysFour || c0 > c1)
            {
                for (int i = 0; i < 3; ++i)
                {
                    palette[2][i] = uint8_t((2 * palette[0][i] + palette[1][i]) / 3);
                    palette[3][i] = uint8_t((palette[0][i] + 2 * palette[1][i]) / 3);
                }
                palette[2][3] = palette[3][3] = 255;
            }
            else
            {
                for (int i = 0; i < 3; ++i)
                {
                    palette[2][i] = uint8_t((palette[0][i] + palette[1][i]) / 2);
                    palette[3][i] = 0;
                }
                palette[2][3] = 255;
                palette[3][3] = 0;
            }
        }

        void decodeColor(const uint8_t* block, bool alwaysFour, uint8_t out[16][4])
        {
            uint8_t palette[4][4];
            colorPalette(u16(block), u16(block + 2), alwaysFour, palette);
            const uint32_t indices = u32(block + 4);
            for (int i = 0; i < 16; ++i)
                std::memcpy(out[i], palette[(indices >> (2 * i)) & 3], 4);
        }

        void decodeAlphaBC2(const uint8_t* block, uint8_t out[16][4])
        {
            for (int i = 0; i < 16; ++i)
            {
                const uint8_t a = (block[i / 2] >> ((i & 1) * 4)) & 15;
                out[i][3] = uint8_t(a | (a << 4));
            }
        }

        void alphaPalette(uint8_t a0, uint8_t a1, uint8_t palette[8])
        {
            palette[0] = a0;
            palette[1] = a1;
            if (a0 > a1)
            {
                for (int i = 1; i < 7; ++i)
                    palette[i + 1] = uint8_t(((7 - i) * a0 + i * a1) / 7);
            }
            else
            {
                for (int i = 1; i < 5; ++i)
                    palette[i + 1] = uint8_t(((5 - i) * a0 + i * a1) / 5);
                palette[6] = 0;
                palette[7] = 255;
            }
        }

        void decodeAlphaBC3(const uint8_t* block, uint8_t out[16][4])
        {
            uint8_t palette[8];
            alphaPalette(block[0], block[1], palette);
            uint64_t bits = 0;
            for (int i = 0; i < 6; ++i)
                bits |= uint64_t(block[2 + i]) << (8 * i);
            for (int i = 0; i < 16; ++i)
                out[i][3] = palette[(bits >> (3 * i)) & 7];
        }

        void encodeAlphaBC2(const uint8_t in[16][4], uint8_t* block)
        {
            std::memset(block, 0, 8);
            for (int i = 0; i < 16; ++i)
                block[i / 2] |= uint8_t(((in[i][3] * 15 + 127) / 255) << ((i & 1) * 4));
        }

        void encodeAlphaBC3(const uint8_t in[16][4], uint8_t* block)
        {
            uint8_t a0 = 0, a1 = 255;
            for (int i = 0; i < 16; ++i)
            {
                a0 = std::max(a0, in[i][3]);
                a1 = std::min(a1, in[i][3]);
            }
            block[0] = a0;
            block[1] = a1;
            uint64_t bits = 0;
            if (a0 != a1)
            {
                // a0 > a1 gives eight values
                uint8_t palette[8];
                alphaPalette(a0, a1, palette);
                for (int i = 0; i < 16; ++i)
                {
                    int best = 0;
                    for (int p = 1; p < 8; ++p)
                        if (std::abs(in[i][3] - palette[p]) < std::abs(in[i][3] - palette[best]))
                            best = p;
                    bits |= uint64_t(best) << (3 * i);
                }
            }
            for (int i = 0; i < 6; ++i)
                block[2 + i] = uint8_t(bits >> (8 * i));
        }

        void encodeAlpha(BlockFormat format, const uint8_t in[16][4], uint8_t* block)
        {
            if (format == BlockFormat::BC2)
                encodeAlphaBC2(in, block);
            else
                encodeAlphaBC3(in, block);
        }

        int quantize(float value, int max) { return std::clamp(int(value * max / 255.f + 0.5f), 0, max); }

        uint16_t pack565(const float c[3])
        {
            return uint16_t((quantize(c[0], 31) << 11) | (quantize(c[1], 63) << 5) | quantize(c[2], 31));
        }

        // Best indices in four color mode and their squared error
        uint32_t fitIndices(const uint8_t in[16][4], uint16_t c0, uint16_t c1, uint32_t& error)
        {
            uint8_t palette[4][4];
            colorPalette(c0, c1, true, palette);
            uint32_t indices = 0;
            error = 0;
            for (int i = 0; i < 16; ++i)
            {
                uint32_t best = ~0u;
                uint32_t bestIndex = 0;
                for (uint32_t p = 0; p < 4; ++p)
                {
                    const int dr = in[i][0] - palette[p][0], dg = in[i][1] - palette[p][1], db = in[i][2] - palette[p][2];
                    const uint32_t d = uint32_t(dr * dr + dg * dg + db * db);
                    if (d < best)
                    {
                        best = d;
                        bestIndex = p;
                    }
                }
                error += best;
                indices |= bestIndex << (2 * i);
            }
            return indices;
        }

        // Least squares fit of the end points for the given indices. A pixel is a*w + b*(1-w), where w is 1, 0,
        // 2/3, 1/3 for indices 0 to 3. Fails if all indices are the same.
        bool refineEndpoints(const uint8_t in[16][4], uint32_t indices, float a[3], float b[3])
        {
            static constexpr float weights[4] = { 1.f, 0.f, 2.f / 3.f, 1.f / 3.f };
            float aa = 0, bb = 0, ab = 0;
            float ax[3] = { 0, 0, 0 }, bx[3] = { 0, 0, 0 };
            for (int i = 0; i < 16; ++i)
            {
                const float wa = weights[(indices >> (2 * i)) & 3], wb = 1.f - wa;
                aa += wa * wa;
                bb += wb * wb;
                ab += wa * wb;
                for (int c = 0; c < 3; ++c)
                {
                    ax[c] += wa * in[i][c];
                    bx[c] += wb * in[i][c];
                }
            }
            const float det = aa * bb - ab * ab;
            if (std::abs(det) < 1e-4f)
                return false;
            for (int c = 0; c < 3; ++c)
            {
                a[c] = std::clamp((bb * ax[c] - ab * bx[c]) / det, 0.f, 255.f);
                b[c] = std::clamp((aa * bx[c] - ab * ax[c]) / det, 0.f, 255.f);
            }
            return true;
        }

        struct Match
        {
            uint8_t e0 = 0, e1 = 0;
        };

        // End points for which index 2, (2*e0 + e1)/3, comes closest to a value
        std::array<Match, 256> makeMatchTable(int bits)
        {
            std::array<Match, 256> table{};
            const int count = 1 << bits;
            auto expand = [bits](int e) { return bits == 5 ? expand5(e) : expand6(e); };
            for (int v = 0; v < 256; ++v)
            {
                int best = 1 << 30;
                for (int e0 = 0; e0 < count; ++e0)
                {
                    for (int e1 = 0; e1 < count; ++e1)
                    {
                        // Prefer end points that are close together: GPUs round the colors in between differently
                        const int error = std::abs((2 * expand(e0) + expand(e1)) / 3 - v) * 256 + std::abs(e0 - e1);
                        if (error < best)
                        {
                            best = error;
                            table[v] = { uint8_t(e0), uint8_t(e1) };
                        }
                    }
                }
            }
            return table;
        }

        // A block of one color. Two end points with index 2 get closer to it than a single 5:6:5 color.
        void encodeSolidColor(const uint8_t rgb[3], uint8_t* block)
        {
            static const std::array<Match, 256> match5 = makeMatchTable(5);
            static const std::array<Match, 256> match6 = makeMatchTable(6);
            uint16_t c0 = uint16_t((match5[rgb[0]].e0 << 11) | (match6[rgb[1]].e0 << 5) | match5[rgb[2]].e0);
            uint16_t c1 = uint16_t((match5[rgb[0]].e1 << 11) | (match6[rgb[1]].e1 << 5) | match5[rgb[2]].e1);
            uint32_t indices = 0xAAAAAAAA; // index 2 everywhere
            if (c0 < c1)
            {
                std::swap(c0, c1);
                indices = 0xFFFFFFFF; // the same color is index 3 after the swap
            }
            else if (c0 == c1)
                indices = 0;
            put16(block, c0);
            put16(block + 2, c1);
            put32(block + 4, indices);
        }

        // Color block in four color mode: color0 > color1, or both the same and all indices 0
        void encodeColor(const uint8_t in[16][4], uint8_t* block)
        {
            bool solid = true;
            for (int i = 1; i < 16 && solid; ++i)
                solid = in[i][0] == in[0][0] && in[i][1] == in[0][1] && in[i][2] == in[0][2];
            if (solid)
            {
                encodeSolidColor(in[0], block);
                return;
            }

            // Main axis of the colors, by power iteration over the covariance matrix
            float mean[3] = { 0, 0, 0 };
            uint8_t lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
            for (int i = 0; i < 16; ++i)
            {
                for (int c = 0; c < 3; ++c)
                {
                    mean[c] += in[i][c];
                    lo[c] = std::min(lo[c], in[i][c]);
                    hi[c] = std::max(hi[c], in[i][c]);
                }
            }
            for (float& m : mean)
                m /= 16.f;
            float cov[6] = { 0, 0, 0, 0, 0, 0 };
            for (int i = 0; i < 16; ++i)
            {
                const float r = in[i][0] - mean[0], g = in[i][1] - mean[1], b = in[i][2] - mean[2];
                cov[0] += r * r;
                cov[1] += r * g;
                cov[2] += r * b;
                cov[3] += g * g;
                cov[4] += g * b;
                cov[5] += b * b;
            }
            float axis[3] = { float(hi[0] - lo[0]), float(hi[1] - lo[1]), float(hi[2] - lo[2]) };
            for (int iteration = 0; iteration < 8; ++iteration)
            {
                const float x = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2];
                const float y = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2];
                const float z = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
                const float length = std::max({ std::abs(x), std::abs(y), std::abs(z) });
                if (length < 1e-6f)
                    break;
                axis[0] = x / length;
                axis[1] = y / length;
                axis[2] = z / length;
            }
            const float norm = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
            if (norm < 1e-6f)
            {
                axis[0] = axis[1] = axis[2] = 1.f / std::sqrt(3.f);
            }
            else
            {
                for (float& a : axis)
                    a /= norm;
            }
            float tMin = 1e9f, tMax = -1e9f;
            for (int i = 0; i < 16; ++i)
            {
                const float t = (in[i][0] - mean[0]) * axis[0] + (in[i][1] - mean[1]) * axis[1] + (in[i][2] - mean[2]) * axis[2];
                tMin = std::min(tMin, t);
                tMax = std::max(tMax, t);
            }
            float a[3], b[3];
            for (int c = 0; c < 3; ++c)
            {
                a[c] = std::clamp(mean[c] + axis[c] * tMax, 0.f, 255.f);
                b[c] = std::clamp(mean[c] + axis[c] * tMin, 0.f, 255.f);
            }

            uint16_t c0 = pack565(a), c1 = pack565(b);
            uint32_t error = 0;
            uint32_t indices = fitIndices(in, c0, c1, error);
            for (int iteration = 0; iteration < 2 && error > 0; ++iteration)
            {
                if (!refineEndpoints(in, indices, a, b))
                    break;
                const uint16_t n0 = pack565(a), n1 = pack565(b);
                if (n0 == c0 && n1 == c1)
                    break;
                uint32_t newError = 0;
                const uint32_t newIndices = fitIndices(in, n0, n1, newError);
                if (newError >= error)
                    break;
                c0 = n0;
                c1 = n1;
                indices = newIndices;
                error = newError;
            }

            if (c0 < c1)
            {
                std::swap(c0, c1);
                indices ^= 0x55555555; // 0 <-> 1, 2 <-> 3
            }
            else if (c0 == c1)
                indices = 0;
            put16(block, c0);
            put16(block + 2, c1);
            put32(block + 4, indices);
        }
    }

    void decodeBlock(BlockFormat format, const uint8_t* block, uint8_t out[16][4])
    {
        if (format == BlockFormat::BC1)
        {
            decodeColor(block, false, out);
            return;
        }
        decodeColor(block + 8, true, out);
        if (format == BlockFormat::BC2)
            decodeAlphaBC2(block, out);
        else
            decodeAlphaBC3(block, out);
    }

    void encodeBlock(BlockFormat format, const uint8_t in[16][4], uint8_t* block)
    {
        if (format == BlockFormat::BC1)
        {
            encodeColor(in, block);
            return;
        }
        encodeAlpha(format, in, block);
        encodeColor(in, block + 8);
    }

    void encodeBlockFast(BlockFormat format, const uint8_t in[16][4], uint8_t* block)
    {
        int minAlpha = 255, maxAlpha = 0;
        for (int i = 0; i < 16; ++i)
        {
            minAlpha = std::min<int>(minAlpha, in[i][3]);
            maxAlpha = std::max<int>(maxAlpha, in[i][3]);
        }
        if (format == BlockFormat::BC2)
            encodeAlphaBC2(in, block);
        else if (format == BlockFormat::BC3)
        {
            static constexpr uint8_t order[8] = { 1, 7, 6, 5, 4, 3, 2, 0 }; // from the lowest value to the highest
            uint64_t bits = 0;
            const int range = maxAlpha - minAlpha;
            for (int i = 0; i < 16 && range > 0; ++i)
                bits |= uint64_t(order[((in[i][3] - minAlpha) * 7 + range / 2) / range]) << (3 * i);
            block[0] = uint8_t(maxAlpha);
            block[1] = uint8_t(minAlpha);
            for (int i = 0; i < 6; ++i)
                block[2 + i] = uint8_t(bits >> (8 * i));
        }
        if (format != BlockFormat::BC1)
            block += 8;
        const bool cutout = format == BlockFormat::BC1 && minAlpha < 128;
        auto visible = [&](int i) { return !cutout || in[i][3] >= 128; };

        // The end points are opposite corners of the box around the colors
        int lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
        for (int i = 0; i < 16; ++i)
        {
            for (int c = 0; c < 3 && visible(i); ++c)
            {
                lo[c] = std::min<int>(lo[c], in[i][c]);
                hi[c] = std::max<int>(hi[c], in[i][c]);
            }
        }
        if (lo[0] > hi[0]) // nothing is visible
        {
            put32(block, 0);
            put32(block + 4, 0xffffffff);
            return;
        }
        // Red and blue may fall while green rises
        const int center[3] = { (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2 };
        int redGreen = 0, blueGreen = 0;
        for (int i = 0; i < 16; ++i)
        {
            if (!visible(i))
                continue;
            redGreen += (in[i][0] - center[0]) * (in[i][1] - center[1]);
            blueGreen += (in[i][2] - center[2]) * (in[i][1] - center[1]);
        }
        if (redGreen < 0)
            std::swap(lo[0], hi[0]);
        if (blueGreen < 0)
            std::swap(lo[2], hi[2]);
        auto pack = [&](const int from[3], const int to[3]) {
            int color[3];
            for (int c = 0; c < 3; ++c)
                color[c] = from[c] + (to[c] - from[c]) / 16;
            return uint16_t(((color[0] * 31 + 127) / 255) << 11 | ((color[1] * 63 + 127) / 255) << 5
                | ((color[2] * 31 + 127) / 255));
        };
        uint16_t c0 = pack(hi, lo), c1 = pack(lo, hi);
        // color0 > color1 gives four colors, otherwise there are three and index 3 is transparent
        if (cutout ? c0 > c1 : c0 < c1)
            std::swap(c0, c1);

        uint8_t end0[3], end1[3];
        color565(c0, end0);
        color565(c1, end1);
        const int axis[3] = { end0[0] - end1[0], end0[1] - end1[1], end0[2] - end1[2] };
        const int length = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
        uint32_t indices = 0;
        for (int i = 0; i < 16; ++i)
        {
            uint32_t index = 0;
            if (!visible(i))
                index = 3;
            else if (length > 0)
            {
                const int t = (in[i][0] - end1[0]) * axis[0] + (in[i][1] - end1[1]) * axis[1]
                    + (in[i][2] - end1[2]) * axis[2];
                if (cutout)
                    index = 4 * t < length ? 1 : 4 * t < 3 * length ? 2 : 0;
                else
                    index = 6 * t < length ? 1 : 2 * t < length ? 3 : 6 * t < 5 * length ? 2 : 0;
            }
            indices |= index << (2 * i);
        }
        put16(block, c0);
        put16(block + 2, c1);
        put32(block + 4, indices);
    }

    void transcodeBlock(BlockFormat from, BlockFormat to, const uint8_t* src, uint8_t* dst)
    {
        if (from == to)
        {
            std::memcpy(dst, src, blockBytes(from));
            return;
        }
        if (to == BlockFormat::BC1)
        {
            // BC2 and BC3 colors are always in four color mode, BC1 needs color0 > color1 for that
            const uint8_t* color = src + 8;
            uint16_t c0 = u16(color), c1 = u16(color + 2);
            uint32_t indices = u32(color + 4);
            if (c0 < c1)
            {
                std::swap(c0, c1);
                indices ^= 0x55555555; // 0 <-> 1, 2 <-> 3
            }
            else if (c0 == c1)
                indices = 0; // index 3 would be transparent black in BC1
            put16(dst, c0);
            put16(dst + 2, c1);
            put32(dst + 4, indices);
            return;
        }
        if (from != BlockFormat::BC1)
        {
            // BC2 <-> BC3: the color block is the same, only alpha changes
            uint8_t pixels[16][4];
            decodeBlock(from, src, pixels);
            encodeAlpha(to, pixels, dst);
            std::memcpy(dst + 8, src + 8, 8);
            return;
        }
        if (u16(src) > u16(src + 2))
        {
            // BC1 in four color mode: keep the color, make it opaque
            uint8_t opaque[16][4];
            std::memset(opaque, 255, sizeof(opaque));
            encodeAlpha(to, opaque, dst);
            std::memcpy(dst + 8, src, 8);
            return;
        }
        uint8_t pixels[16][4];
        decodeBlock(from, src, pixels);
        encodeBlock(to, pixels, dst);
    }

    std::vector<uint8_t> decodeBlocks(BlockFormat format, const uint8_t* data, uint32_t blocksX, uint32_t blocksY)
    {
        const size_t width = size_t(blocksX) * 4;
        std::vector<uint8_t> rgba(width * blocksY * 4 * 4);
        uint8_t pixels[16][4];
        for (uint32_t by = 0; by < blocksY; ++by)
        {
            for (uint32_t bx = 0; bx < blocksX; ++bx)
            {
                decodeBlock(format, data + (size_t(by) * blocksX + bx) * blockBytes(format), pixels);
                for (uint32_t row = 0; row < 4; ++row)
                    std::memcpy(&rgba[((size_t(by) * 4 + row) * width + size_t(bx) * 4) * 4], pixels[row * 4], 16);
            }
        }
        return rgba;
    }

    void encodeBlocks(BlockFormat format, const uint8_t* rgba, uint32_t width, uint32_t height, uint8_t* blocks)
    {
        const uint32_t blocksX = std::max(1u, (width + 3) / 4), blocksY = std::max(1u, (height + 3) / 4);
        uint8_t pixels[16][4];
        for (uint32_t by = 0; by < blocksY; ++by)
        {
            for (uint32_t bx = 0; bx < blocksX; ++bx)
            {
                for (uint32_t i = 0; i < 16; ++i)
                {
                    const uint32_t x = std::min(bx * 4 + (i & 3), width - 1);
                    const uint32_t y = std::min(by * 4 + (i >> 2), height - 1);
                    std::memcpy(pixels[i], rgba + (size_t(y) * width + x) * 4, 4);
                }
                encodeBlock(format, pixels, blocks + (size_t(by) * blocksX + bx) * blockBytes(format));
            }
        }
    }
}
