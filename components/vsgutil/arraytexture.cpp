#include "arraytexture.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <optional>

#include <vsg/core/Array3D.h>
#include <vsg/core/MipmapLayout.h>

#include "blockcompress.hpp"
#include "name.hpp"

namespace vsgUtil
{
    // The images are copied together with their mipmaps, because the GPU can't generate mipmaps for compressed formats.
    // An image that doesn't match its array is converted on the CPU: another block format is transcoded, another size is
    // resampled, missing small levels are made from the smallest one there is.
    namespace
    {
        template <class ArrayType>
        vsg::ref_ptr<vsg::Data> createArrayTexture(
            uint32_t width, uint32_t height, uint32_t depth, size_t valueCount, vsg::Data::Properties properties)
        {
            properties.allocatorType = vsg::ALLOCATOR_TYPE_NEW_DELETE;
            auto* buffer = new typename ArrayType::value_type[valueCount]();
            return ArrayType::create(width, height, depth, buffer, properties);
        }

        std::optional<BlockFormat> blockFormat(VkFormat format)
        {
            switch (format)
            {
                case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
                case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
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

        // Formats that decodeLevel can read
        bool canDecode(VkFormat format)
        {
            switch (format)
            {
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_SRGB:
                case VK_FORMAT_B8G8R8A8_UNORM:
                case VK_FORMAT_B8G8R8A8_SRGB:
                case VK_FORMAT_R8G8B8_UNORM:
                case VK_FORMAT_R8G8B8_SRGB:
                case VK_FORMAT_B8G8R8_UNORM:
                case VK_FORMAT_B8G8R8_SRGB:
                    return true;
                default:
                    return blockFormat(format).has_value();
            }
        }

        struct Level
        {
            uint32_t width = 0; // in pixels
            uint32_t height = 0;
            size_t offset = 0; // in bytes from the start of the data
            size_t size = 0;
        };

        // The layout VSG expects (Data::computeValueCountIncludingMipmaps): half the size per level, counted in
        // blocks
        std::vector<Level> defaultLevels(const vsg::Data::Properties& properties, uint32_t width, uint32_t height, uint32_t count)
        {
            const uint32_t bw = std::max<uint32_t>(1, properties.blockWidth);
            const uint32_t bh = std::max<uint32_t>(1, properties.blockHeight);
            std::vector<Level> levels;
            size_t offset = 0;
            for (uint32_t k = 0; k < count; ++k)
            {
                const size_t size = size_t((width + bw - 1) / bw) * ((height + bh - 1) / bh) * properties.stride;
                levels.push_back({ width, height, offset, size });
                offset += size;
                if (width > 1)
                    width /= 2;
                if (height > 1)
                    height /= 2;
            }
            return levels;
        }

        // Mipmap levels of an image. The vsgXchange DDS reader stores their layout in MipmapLayout. Levels missing
        // from the data are dropped.
        std::vector<Level> levelsOf(const vsg::Data& data)
        {
            const auto& properties = data.properties;
            const uint32_t count = std::max<uint32_t>(1, properties.mipLevels);
            std::vector<Level> levels;
            const auto* layout = data.getMipmapLayout();
            if (layout && layout->size() >= count)
            {
                const uint32_t bw = std::max<uint32_t>(1, properties.blockWidth);
                const uint32_t bh = std::max<uint32_t>(1, properties.blockHeight);
                for (uint32_t k = 0; k < count; ++k)
                {
                    const auto& mipmap = layout->at(k);
                    const size_t size = size_t((mipmap.x + bw - 1) / bw) * ((mipmap.y + bh - 1) / bh) * properties.stride;
                    levels.push_back({ mipmap.x, mipmap.y, mipmap.w, size });
                }
            }
            else
                levels = defaultLevels(properties, data.width() * std::max<uint32_t>(1, properties.blockWidth),
                    data.height() * std::max<uint32_t>(1, properties.blockHeight), count);
            const size_t total = data.dataSize();
            auto missing = std::find_if(levels.begin(), levels.end(),
                [&](const Level& level) { return level.width == 0 || level.height == 0 || level.offset + level.size > total; });
            levels.erase(missing, levels.end());
            return levels;
        }

        // Pixels of a level as RGBA8, empty if the format is not supported
        std::vector<uint8_t> decodeLevel(const vsg::Data& data, const Level& level)
        {
            const uint8_t* src = static_cast<const uint8_t*>(data.dataPointer()) + level.offset;
            std::vector<uint8_t> rgba(size_t(level.width) * level.height * 4);
            if (auto format = blockFormat(data.properties.format))
            {
                const uint32_t blocksX = (level.width + 3) / 4, blocksY = (level.height + 3) / 4;
                const auto decoded = decodeBlocks(*format, src, blocksX, blocksY);
                for (uint32_t y = 0; y < level.height; ++y)
                    std::memcpy(&rgba[size_t(y) * level.width * 4], &decoded[size_t(y) * blocksX * 4 * 4], size_t(level.width) * 4);
                return rgba;
            }
            uint32_t bytes = 4;
            int r = 0, b = 2, a = 3;
            switch (data.properties.format)
            {
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_SRGB:
                    break;
                case VK_FORMAT_B8G8R8A8_UNORM:
                case VK_FORMAT_B8G8R8A8_SRGB:
                    r = 2;
                    b = 0;
                    break;
                case VK_FORMAT_R8G8B8_UNORM:
                case VK_FORMAT_R8G8B8_SRGB:
                    bytes = 3;
                    a = -1;
                    break;
                case VK_FORMAT_B8G8R8_UNORM:
                case VK_FORMAT_B8G8R8_SRGB:
                    bytes = 3;
                    r = 2;
                    b = 0;
                    a = -1;
                    break;
                default:
                    return {};
            }
            if (data.properties.stride != bytes)
                return {};
            for (size_t i = 0; i < size_t(level.width) * level.height; ++i)
            {
                const uint8_t* p = src + i * bytes;
                uint8_t* out = &rgba[i * 4];
                out[0] = p[r];
                out[1] = p[1];
                out[2] = p[b];
                out[3] = a < 0 ? 255 : p[a];
            }
            return rgba;
        }

        struct Tap
        {
            uint32_t index;
            float weight;
        };

        // Filter weights to resize one axis from n to m: area average when shrinking, linear when growing. The
        // edges wrap, because terrain textures repeat.
        std::vector<std::vector<Tap>> axisTaps(uint32_t n, uint32_t m)
        {
            std::vector<std::vector<Tap>> taps(m);
            const double scale = double(n) / m;
            for (uint32_t i = 0; i < m; ++i)
            {
                if (m <= n)
                {
                    const double begin = i * scale, end = (i + 1) * scale;
                    for (uint32_t k = uint32_t(begin); k < n && double(k) < end; ++k)
                    {
                        const double weight = std::min(end, k + 1.0) - std::max(begin, double(k));
                        if (weight > 1e-9)
                            taps[i].push_back({ k, float(weight / scale) });
                    }
                }
                else
                {
                    const double center = (i + 0.5) * scale - 0.5;
                    const double base = std::floor(center);
                    const float t = float(center - base);
                    auto wrap = [n](int64_t v) { return uint32_t(((v % n) + n) % n); };
                    taps[i].push_back({ wrap(int64_t(base)), 1.f - t });
                    taps[i].push_back({ wrap(int64_t(base) + 1), t });
                }
            }
            return taps;
        }

        std::vector<uint8_t> resample(const std::vector<uint8_t>& rgba, uint32_t sw, uint32_t sh, uint32_t tw, uint32_t th)
        {
            if (sw == tw && sh == th)
                return rgba;
            const auto tapsX = axisTaps(sw, tw), tapsY = axisTaps(sh, th);
            std::vector<float> rows(size_t(tw) * sh * 4, 0.f);
            for (uint32_t y = 0; y < sh; ++y)
                for (uint32_t x = 0; x < tw; ++x)
                    for (const auto& tap : tapsX[x])
                        for (int c = 0; c < 4; ++c)
                            rows[(size_t(y) * tw + x) * 4 + c] += tap.weight * rgba[(size_t(y) * sw + tap.index) * 4 + c];
            std::vector<uint8_t> out(size_t(tw) * th * 4);
            for (uint32_t y = 0; y < th; ++y)
            {
                for (uint32_t x = 0; x < tw; ++x)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        float value = 0.f;
                        for (const auto& tap : tapsY[y])
                            value += tap.weight * rows[(size_t(tap.index) * tw + x) * 4 + c];
                        out[(size_t(y) * tw + x) * 4 + c] = uint8_t(std::clamp(value + 0.5f, 0.f, 255.f));
                    }
                }
            }
            return out;
        }

        // Images that go into one array texture
        struct Group
        {
            vsg::Data::Properties properties;
            uint32_t width = 0; // in pixels
            uint32_t height = 0;
            uint32_t levels = 1;
            std::vector<size_t> images;

            // Images of another size or format can be converted
            bool converts() const
            {
                return blockFormat(properties.format) || properties.format == VK_FORMAT_R8G8B8A8_UNORM;
            }

            size_t bytes() const
            {
                size_t sum = 0;
                for (const auto& level : defaultLevels(properties, width, height, levels))
                    sum += level.size;
                return sum * images.size();
            }
        };

        vsg::Data::Properties arrayProperties(const ArrayTextureImage& image)
        {
            vsg::Data::Properties properties;
            properties.format = image.data->properties.format;
            if (const auto block = blockFormat(properties.format))
            {
                // Without the alpha channel, BC1 looks the same as BC2 and BC3 and takes half of the memory
                if (!image.alpha)
                    properties.format = VK_FORMAT_BC1_RGB_UNORM_BLOCK;
                properties.blockWidth = properties.blockHeight = 4;
                properties.stride = image.alpha ? static_cast<uint32_t>(blockBytes(*block)) : 8;
            }
            else if (canDecode(properties.format))
            {
                properties.format = VK_FORMAT_R8G8B8A8_UNORM;
                properties.stride = 4;
            }
            else
            {
                properties.blockWidth = image.data->properties.blockWidth;
                properties.blockHeight = image.data->properties.blockHeight;
                properties.stride = image.data->properties.stride;
            }
            return properties;
        }

        uint32_t pixelWidth(const vsg::Data& data)
        {
            return data.width() * std::max<uint32_t>(1, data.properties.blockWidth);
        }

        uint32_t pixelHeight(const vsg::Data& data)
        {
            return data.height() * std::max<uint32_t>(1, data.properties.blockHeight);
        }

        // Levels that are missing in some images are made from the others, but only in formats that can be converted
        uint32_t countLevels(const Group& group, const std::vector<ArrayTextureImage>& images)
        {
            size_t most = 0;
            size_t fewest = std::numeric_limits<size_t>::max();
            for (size_t i : group.images)
            {
                const auto levels = levelsOf(*images[i].data);
                const size_t count = std::count_if(levels.begin(), levels.end(),
                    [&](const Level& level) { return level.width <= group.width && level.height <= group.height; });
                most = std::max(most, count);
                fewest = std::min(fewest, count);
            }
            if (!group.converts())
                return static_cast<uint32_t>(fewest);
            if (most > 1)
                return static_cast<uint32_t>(most);
            return 1 + static_cast<uint32_t>(std::log2(std::max(group.width, group.height)));
        }

        std::vector<Group> groupImages(const std::vector<ArrayTextureImage>& images, const ArrayTextureLimits& limits)
        {
            std::vector<Group> groups;
            for (size_t i = 0; i < images.size(); ++i)
            {
                const auto& data = *images[i].data;
                Group group;
                group.properties = arrayProperties(images[i]);
                group.width = pixelWidth(data);
                group.height = pixelHeight(data);
                auto found = std::find_if(groups.begin(), groups.end(), [&](const Group& other) {
                    return other.properties.format == group.properties.format && other.width == group.width
                        && other.height == group.height && other.images.size() < limits.layers;
                });
                if (found == groups.end())
                    found = groups.insert(groups.end(), group);
                found->images.push_back(i);
            }

            // Too many groups: the images of the smallest ones move to the group with the most similar size
            while (groups.size() > std::max<size_t>(1, limits.arrays))
            {
                auto smallest = std::min_element(groups.begin(), groups.end(),
                    [](const Group& lhs, const Group& rhs) { return lhs.images.size() < rhs.images.size(); });
                const Group moved = std::move(*smallest);
                groups.erase(smallest);
                for (size_t i : moved.images)
                {
                    Group* best = nullptr;
                    double bestCost = 0;
                    for (Group& group : groups)
                    {
                        if (!group.converts() || group.images.size() >= limits.layers
                            || !canDecode(images[i].data->properties.format)
                            || (images[i].alpha && blockFormat(group.properties.format) == BlockFormat::BC1))
                            continue;
                        // Losing details is worse than wasting memory
                        const double ratio
                            = std::log2(double(moved.width) * moved.height / (double(group.width) * group.height));
                        const double cost = ratio > 0 ? 2 * ratio : -ratio;
                        if (!best || cost < bestCost)
                        {
                            best = &group;
                            bestCost = cost;
                        }
                    }
                    // An image that fits nowhere keeps its place, createArrayTextures reports it
                    (best ? best : &groups.front())->images.push_back(i);
                }
            }
            for (Group& group : groups)
            {
                std::sort(group.images.begin(), group.images.end());
                group.levels = countLevels(group, images);
            }

            // Too much data: the largest images lose their largest level
            constexpr uint32_t minSize = 256;
            while (true)
            {
                size_t total = 0;
                Group* largest = nullptr;
                for (Group& group : groups)
                {
                    total += group.bytes();
                    if (std::min(group.width, group.height) > minSize && (group.converts() || group.levels > 1)
                        && (!largest || group.bytes() / group.images.size() > largest->bytes() / largest->images.size()))
                        largest = &group;
                }
                if (total <= limits.bytes || !largest)
                    return groups;
                largest->width /= 2;
                largest->height /= 2;
                largest->levels = countLevels(*largest, images);
            }
        }

        // Fails if a format can't be converted
        bool copyImage(const vsg::Data& image, const Group& group, const std::vector<Level>& arrayLevels,
            const std::vector<size_t>& levelStart, size_t layer, uint8_t* array)
        {
            const auto arrayBlock = blockFormat(group.properties.format);
            const auto imageBlock = blockFormat(image.properties.format);
            const auto source = levelsOf(image);
            const auto* src = static_cast<const uint8_t*>(image.dataPointer());
            // BC1 RGB and RGBA, UNORM and SRGB all use the same blocks
            const bool sameLayout
                = image.properties.format == group.properties.format || (imageBlock && imageBlock == arrayBlock);
            std::map<size_t, std::vector<uint8_t>> decoded;
            for (size_t level = 0; level < arrayLevels.size(); ++level)
            {
                const auto& target = arrayLevels[level];
                uint8_t* dst = array + levelStart[level] + layer * target.size;
                auto exact = std::find_if(source.begin(), source.end(),
                    [&](const Level& l) { return l.width == target.width && l.height == target.height; });
                if (exact != source.end() && sameLayout && exact->size == target.size)
                {
                    std::memcpy(dst, src + exact->offset, target.size);
                    continue;
                }
                if (exact != source.end() && imageBlock && arrayBlock)
                {
                    const size_t stride = blockBytes(*arrayBlock);
                    const size_t blocks = target.size / stride;
                    for (size_t block = 0; block < blocks; ++block)
                        transcodeBlock(*imageBlock, *arrayBlock,
                            src + exact->offset + block * blockBytes(*imageBlock), dst + block * stride);
                    continue;
                }
                if (source.empty() || !group.converts())
                    return false;
                // The smallest level that is still large enough, or the largest one there is
                size_t from = 0;
                for (size_t k = 1; k < source.size() && source[k].width >= target.width && source[k].height >= target.height; ++k)
                    from = k;
                auto& rgba = decoded[from];
                if (rgba.empty())
                    rgba = decodeLevel(image, source[from]);
                if (rgba.empty())
                    return false;
                const auto pixels = resample(rgba, source[from].width, source[from].height, target.width, target.height);
                if (arrayBlock)
                    encodeBlocks(*arrayBlock, pixels.data(), target.width, target.height, dst);
                else
                    std::memcpy(dst, pixels.data(), std::min(pixels.size(), target.size));
            }
            return true;
        }
    }

    ArrayTextures createArrayTextures(const std::vector<ArrayTextureImage>& images, const ArrayTextureLimits& limits)
    {
        ArrayTextures result;
        result.slots.resize(images.size());
        for (const Group& group : groupImages(images, limits))
        {
            auto properties = group.properties;
            properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            properties.mipLevels = group.levels > 1 ? static_cast<uint8_t>(group.levels) : 0;
            // The pixels are not needed after the upload
            properties.dataVariance = vsg::STATIC_DATA_UNREF_AFTER_TRANSFER;

            const size_t depth = group.images.size();
            const auto levels = defaultLevels(properties, group.width, group.height, std::max(1u, group.levels));
            size_t valueCount = 0;
            std::vector<size_t> levelStart;
            for (const auto& level : levels)
            {
                levelStart.push_back(valueCount * properties.stride);
                valueCount += depth * level.size / properties.stride;
            }

            const uint32_t width = (group.width + properties.blockWidth - 1) / properties.blockWidth;
            const uint32_t height = (group.height + properties.blockHeight - 1) / properties.blockHeight;
            vsg::ref_ptr<vsg::Data> array;
            if (properties.stride == 8)
                array = createArrayTexture<vsg::block64Array3D>(width, height, depth, valueCount, properties);
            else if (properties.stride == 16)
                array = createArrayTexture<vsg::block128Array3D>(width, height, depth, valueCount, properties);
            else if (properties.stride == 4)
                array = createArrayTexture<vsg::ubvec4Array3D>(width, height, depth, valueCount, properties);
            if (!array)
                continue;

            auto* pixels = static_cast<uint8_t*>(array->dataPointer());
            for (size_t layer = 0; layer < depth; ++layer)
            {
                const size_t i = group.images[layer];
                if (copyImage(*images[i].data, group, levels, levelStart, layer, pixels))
                    result.slots[i] = { static_cast<int32_t>(result.arrays.size()), static_cast<int32_t>(layer) };
            }
            result.arrays.push_back(array);
        }
        for (size_t i = 0; i < images.size(); ++i)
            if (result.slots[i].array < 0)
                std::cerr << "Unsupported texture format " << images[i].data->properties.format << ": "
                          << getName(*images[i].data) << std::endl;
        return result;
    }
}
