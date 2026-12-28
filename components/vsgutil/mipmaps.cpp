#include "mipmaps.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <vector>

#include <vsg/core/Array2D.h>
#include <vsg/core/MipmapLayout.h>

#include "blockcompress.hpp"

namespace vsgUtil
{
    namespace
    {
        std::optional<BlockFormat> blockFormat(VkFormat format)
        {
            switch (format)
            {
                case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
                case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
                    return BlockFormat::BC1;
                case VK_FORMAT_BC2_UNORM_BLOCK:
                case VK_FORMAT_BC2_SRGB_BLOCK:
                    return BlockFormat::BC2;
                case VK_FORMAT_BC3_UNORM_BLOCK:
                case VK_FORMAT_BC3_SRGB_BLOCK:
                    return BlockFormat::BC3;
                default:
                    return {};
            }
        }

        struct Level
        {
            uint32_t width = 0;
            uint32_t height = 0;
            std::vector<uint8_t> rgba;

            Level(uint32_t w, uint32_t h)
                : width(w)
                , height(h)
                , rgba(size_t(w) * h * 4)
            {
            }
            uint8_t* row(uint32_t y) { return &rgba[size_t(y) * width * 4]; }
            const uint8_t* row(uint32_t y) const { return &rgba[size_t(y) * width * 4]; }
        };

        // Makes a row of half the width from two rows. Transparent pixels of BC1 are black, they must not darken the
        // others.
        void halveRows(const uint8_t* row0, const uint8_t* row1, uint32_t inWidth, uint8_t* out, uint32_t outWidth,
            bool weighted)
        {
            for (uint32_t x = 0; x < outWidth; ++x, out += 4)
            {
                const uint32_t x0 = std::min(x * 2, inWidth - 1) * 4, x1 = std::min(x * 2 + 1, inWidth - 1) * 4;
                const uint8_t* source[4] = { row0 + x0, row0 + x1, row1 + x0, row1 + x1 };
                const uint32_t alpha = source[0][3] + source[1][3] + source[2][3] + source[3][3];
                if (weighted && alpha != 4 * 255)
                {
                    for (int c = 0; c < 3; ++c)
                    {
                        uint32_t sum = 0;
                        for (const uint8_t* pixel : source)
                            sum += pixel[c] * pixel[3];
                        out[c] = static_cast<uint8_t>(alpha ? (sum + alpha / 2) / alpha : 0);
                    }
                }
                else
                {
                    for (int c = 0; c < 3; ++c)
                    {
                        const uint32_t sum = source[0][c] + source[1][c] + source[2][c] + source[3][c];
                        out[c] = static_cast<uint8_t>((sum + 2) / 4);
                    }
                }
                out[3] = static_cast<uint8_t>((alpha + 2) / 4);
            }
        }

        Level halve(const Level& in, bool weighted)
        {
            Level out(std::max(1u, in.width / 2), std::max(1u, in.height / 2));
            for (uint32_t y = 0; y < out.height; ++y)
                halveRows(in.row(std::min(y * 2, in.height - 1)), in.row(std::min(y * 2 + 1, in.height - 1)), in.width,
                    out.row(y), out.width, weighted);
            return out;
        }

        // The first mipmap. Only one row of blocks is unpacked at a time.
        Level halveBlocks(BlockFormat format, const uint8_t* blocks, uint32_t width, uint32_t height, bool weighted)
        {
            Level out(std::max(1u, width / 2), std::max(1u, height / 2));
            const uint32_t blocksX = (width + 3) / 4;
            const size_t rowSize = size_t(blocksX) * 4 * 4;
            std::vector<uint8_t> rows;
            for (uint32_t y = 0; y < out.height; ++y)
            {
                const uint32_t y0 = std::min(y * 2, height - 1), y1 = std::min(y * 2 + 1, height - 1);
                if (y0 % 4 == 0)
                    rows = decodeBlocks(format, blocks + y0 / 4 * blocksX * blockBytes(format), blocksX, 1);
                halveRows(&rows[y0 % 4 * rowSize], &rows[y1 % 4 * rowSize], width, out.row(y), out.width, weighted);
            }
            return out;
        }

        void encodeLevel(BlockFormat format, const Level& level, uint8_t* block)
        {
            uint8_t pixels[16][4];
            for (uint32_t y = 0; y < level.height; y += 4)
            {
                for (uint32_t x = 0; x < level.width; x += 4, block += blockBytes(format))
                {
                    for (uint32_t i = 0; i < 4; ++i)
                    {
                        const uint8_t* row = level.row(std::min(y + i, level.height - 1));
                        if (x + 4 <= level.width)
                            std::memcpy(pixels[i * 4], row + x * 4, 16);
                        else
                            for (uint32_t k = 0; k < 4; ++k)
                                std::memcpy(pixels[i * 4 + k], row + std::min(x + k, level.width - 1) * 4, 4);
                    }
                    encodeBlockFast(format, pixels, block);
                }
            }
        }

        size_t blockCount(uint32_t width, uint32_t height)
        {
            return size_t((width + 3) / 4) * ((height + 3) / 4);
        }

        template <class Array>
        vsg::ref_ptr<vsg::Data> addMipmaps(const vsg::Data& image, BlockFormat format, uint32_t width, uint32_t height)
        {
            const auto levelCount = static_cast<uint32_t>(std::bit_width(std::max(width, height)));
            auto layout = vsg::MipmapLayout::create();
            size_t blocks = 0;
            for (uint32_t i = 0; i < levelCount; ++i)
            {
                const uint32_t w = std::max(1u, width >> i), h = std::max(1u, height >> i);
                layout->mipmaps.emplace_back(w, h, 1, static_cast<uint32_t>(blocks * blockBytes(format)));
                blocks += blockCount(w, h);
            }

            auto* data = new typename Array::value_type[blocks];
            auto* bytes = reinterpret_cast<uint8_t*>(data);
            const auto* source = static_cast<const uint8_t*>(image.dataPointer());
            std::memcpy(bytes, source, blockCount(width, height) * blockBytes(format));

            const bool weighted = format == BlockFormat::BC1;
            Level level = halveBlocks(format, source, width, height, weighted);
            encodeLevel(format, level, bytes + layout->at(1).w);
            for (uint32_t i = 2; i < levelCount; ++i)
            {
                level = halve(level, weighted);
                encodeLevel(format, level, bytes + layout->at(i).w);
            }

            auto properties = image.properties;
            properties.mipLevels = static_cast<uint8_t>(levelCount);
            properties.allocatorType = vsg::ALLOCATOR_TYPE_NEW_DELETE;
            return Array::create(image.width(), image.height(), data, properties, layout);
        }
    }

    vsg::ref_ptr<vsg::Data> addMipmaps(const vsg::Data& image)
    {
        const auto format = blockFormat(image.properties.format);
        if (!format || image.properties.mipLevels > 1 || image.depth() > 1 || !image.dataPointer())
            return {};
        uint32_t width = image.width() * 4, height = image.height() * 4;
        if (const auto* layout = image.getMipmapLayout(); layout && layout->size() > 0)
        {
            width = layout->at(0).x;
            height = layout->at(0).y;
        }
        if (std::max(width, height) <= 4 || image.dataSize() < blockCount(width, height) * blockBytes(*format))
            return {};
        if (*format == BlockFormat::BC1)
            return addMipmaps<vsg::block64Array2D>(image, *format, width, height);
        return addMipmaps<vsg::block128Array2D>(image, *format, width, height);
    }
}
