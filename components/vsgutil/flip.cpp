#include "flip.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include <vsg/core/MipmapLayout.h>

namespace vsgUtil
{
    namespace
    {
        // The rows of pixels in a block. A level with less than four rows only uses the first ones.
        void flipColors(uint8_t* block, uint32_t rows)
        {
            std::reverse(block + 4, block + 4 + rows);
        }

        void flipExplicitAlpha(uint8_t* block, uint32_t rows)
        {
            for (uint32_t i = 0; i < rows / 2; ++i)
                std::swap_ranges(block + i * 2, block + i * 2 + 2, block + (rows - 1 - i) * 2);
        }

        // 3 bits per pixel, so a row has 12
        void flipInterpolatedAlpha(uint8_t* block, uint32_t rows)
        {
            uint64_t in = 0;
            for (int i = 0; i < 6; ++i)
                in |= uint64_t(block[2 + i]) << (8 * i);
            uint64_t out = 0;
            for (uint32_t i = 0; i < 4; ++i)
            {
                const uint32_t from = i < rows ? rows - 1 - i : i;
                out |= (in >> (12 * from) & 0xfff) << (12 * i);
            }
            for (int i = 0; i < 6; ++i)
                block[2 + i] = static_cast<uint8_t>(out >> (8 * i));
        }

        using FlipBlock = void (*)(uint8_t* block, uint32_t rows);

        FlipBlock flipBlockFunction(VkFormat format)
        {
            switch (format)
            {
                case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
                case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
                case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
                case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
                    return flipColors;
                case VK_FORMAT_BC2_UNORM_BLOCK:
                case VK_FORMAT_BC2_SRGB_BLOCK:
                    return [](uint8_t* block, uint32_t rows) {
                        flipExplicitAlpha(block, rows);
                        flipColors(block + 8, rows);
                    };
                case VK_FORMAT_BC3_UNORM_BLOCK:
                case VK_FORMAT_BC3_SRGB_BLOCK:
                    return [](uint8_t* block, uint32_t rows) {
                        flipInterpolatedAlpha(block, rows);
                        flipColors(block + 8, rows);
                    };
                case VK_FORMAT_BC4_UNORM_BLOCK:
                case VK_FORMAT_BC4_SNORM_BLOCK:
                    return flipInterpolatedAlpha;
                case VK_FORMAT_BC5_UNORM_BLOCK:
                case VK_FORMAT_BC5_SNORM_BLOCK:
                    return [](uint8_t* block, uint32_t rows) {
                        flipInterpolatedAlpha(block, rows);
                        flipInterpolatedAlpha(block + 8, rows);
                    };
                default:
                    return nullptr;
            }
        }
    }

    bool flipVertically(vsg::Data& image)
    {
        const auto& properties = image.properties;
        const uint32_t blockWidth = properties.blockWidth, blockHeight = properties.blockHeight;
        const FlipBlock flipBlock = flipBlockFunction(properties.format);
        if (!image.dataPointer() || image.depth() > 1 || !image.contiguous() || (blockHeight > 1 && !flipBlock))
            return false;

        const auto* layout = image.getMipmapLayout();
        const uint32_t levels
            = layout ? static_cast<uint32_t>(layout->size()) : std::max(1u, uint32_t(properties.mipLevels));
        auto* row = static_cast<uint8_t*>(image.dataPointer());
        for (uint32_t level = 0; level < levels; ++level)
        {
            // In pixels
            const uint32_t width = layout ? layout->at(level).x : std::max(1u, (image.width() * blockWidth) >> level);
            const uint32_t height = layout ? layout->at(level).y : std::max(1u, (image.height() * blockHeight) >> level);
            const size_t rowSize = size_t((width + blockWidth - 1) / blockWidth) * image.valueSize();
            const uint32_t rows = (height + blockHeight - 1) / blockHeight;
            for (uint32_t i = 0; i < rows / 2; ++i)
                std::swap_ranges(row + i * rowSize, row + (i + 1) * rowSize, row + (rows - 1 - i) * rowSize);
            const size_t size = rows * rowSize;
            if (flipBlock)
                for (size_t offset = 0; offset < size; offset += image.valueSize())
                    flipBlock(row + offset, std::min(height, 4u));
            row += size;
        }
        image.dirty();
        return true;
    }
}
