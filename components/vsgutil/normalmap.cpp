#include "normalmap.hpp"

#include <algorithm>
#include <cmath>

namespace vsgUtil
{
    bool plausibleNormalMap(const vsg::Data& data)
    {
        const auto* bytes = static_cast<const uint8_t*>(data.dataPointer());
        const size_t valueSize = data.valueSize();
        if (!bytes || valueSize == 0)
            return true;
        const size_t count = std::min<size_t>(static_cast<size_t>(data.width()) * data.height(), data.dataSize() / valueSize);
        if (count == 0)
            return true;
        bool block = false;
        bool bgra = false;
        size_t colorOffset = 0;
        switch (data.properties.format)
        {
            case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
            case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
                block = true;
                break;
            case VK_FORMAT_BC2_UNORM_BLOCK:
            case VK_FORMAT_BC3_UNORM_BLOCK:
                block = true;
                colorOffset = 8; // 8 bytes of alpha come first
                break;
            case VK_FORMAT_R8G8B8A8_UNORM:
                break;
            case VK_FORMAT_B8G8R8A8_UNORM:
                bgra = true;
                break;
            default:
                return true;
        }
        if (valueSize < (block ? colorOffset + 4 : 4))
            return true;
        const size_t step = std::max<size_t>(1, count / 4096);
        double sum[3] = { 0.0, 0.0, 0.0 };
        size_t samples = 0;
        for (size_t i = 0; i < count; i += step)
        {
            const uint8_t* value = bytes + i * valueSize;
            if (block)
            {
                // the two end colors, RGB565
                for (size_t end = 0; end < 2; ++end)
                {
                    const uint16_t c = static_cast<uint16_t>(value[colorOffset + 2 * end] | (value[colorOffset + 2 * end + 1] << 8));
                    sum[0] += ((c >> 11) & 31) / 31.0;
                    sum[1] += ((c >> 5) & 63) / 63.0;
                    sum[2] += (c & 31) / 31.0;
                    ++samples;
                }
            }
            else
            {
                sum[0] += value[bgra ? 2 : 0] / 255.0;
                sum[1] += value[1] / 255.0;
                sum[2] += value[bgra ? 0 : 2] / 255.0;
                ++samples;
            }
        }
        const double r = sum[0] / samples;
        const double g = sum[1] / samples;
        const double b = sum[2] / samples;
        return b >= 0.6 && std::abs(r - 0.5) <= 0.2 && std::abs(g - 0.5) <= 0.2;
    }
}
