#include "images.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <istream>
#include <utility>
#include <vector>

#include <vsg/core/Array2D.h>
#include <vsg/core/MipmapLayout.h>
#include <vsg/io/Options.h>

namespace vsgAdapters
{
    namespace
    {
        struct DdsPixelFormat
        {
            uint32_t size;
            uint32_t flags;
            uint32_t fourCC;
            uint32_t bitCount;
            uint32_t red; // bit masks
            uint32_t green;
            uint32_t blue;
            uint32_t alpha;
        };

        struct DdsHeader
        {
            uint32_t magic;
            uint32_t size;
            uint32_t flags;
            uint32_t height;
            uint32_t width;
            uint32_t pitch;
            uint32_t depth;
            uint32_t mipLevels;
            uint32_t reserved[11];
            DdsPixelFormat format;
            uint32_t caps[4];
            uint32_t reserved2;
        };
        static_assert(sizeof(DdsHeader) == 128);

        constexpr uint32_t sHasDepth = 0x800000; // in the flags of the header
        constexpr uint32_t sCubemap = 0x200;
        constexpr uint32_t sCubemapOrVolume = 0x200200;

        enum DdsFormatFlags : uint32_t
        {
            Format_Alpha = 0x2,
            Format_FourCC = 0x4,
            Format_Palette = 0x20,
            Format_Rgb = 0x40,
            Format_Luminance = 0x20000,
        };

        constexpr uint32_t fourCC(const char (&code)[5])
        {
            return uint32_t(code[0]) | uint32_t(code[1]) << 8 | uint32_t(code[2]) << 16 | uint32_t(code[3]) << 24;
        }

        bool readHeader(const std::vector<uint8_t>& file, DdsHeader& header)
        {
            if (file.size() < sizeof(header))
                return false;
            std::memcpy(&header, file.data(), sizeof(header));
            return header.magic == fourCC("DDS ");
        }

        uint32_t maxMipLevels(const DdsHeader& header)
        {
            return std::bit_width(std::max(header.width, header.height));
        }

        // One channel of a pixel as 8 bits
        class Channel
        {
            uint32_t mMask;
            int mShift = 0;
            std::array<uint8_t, 256> mValues{};

        public:
            // Without a mask, all pixels have the same value
            Channel(uint32_t mask, uint8_t missing)
                : mMask(mask)
            {
                mValues[0] = missing;
                if (!mask)
                    return;
                mShift = std::max(std::countr_zero(mask), std::bit_width(mask) - 8);
                const uint32_t max = mask >> mShift;
                for (uint32_t i = 0; i <= max; ++i)
                    mValues[i] = static_cast<uint8_t>((i * 255 + max / 2) / max);
            }

            uint8_t get(uint32_t pixel) const { return mValues[(pixel & mMask) >> mShift]; }
        };

        // Turns a DDS file without compression into R8G8B8A8. Only the first layer of a volume is used, the same as in
        // OpenMW.
        vsg::ref_ptr<vsg::Data> convertDds(const std::vector<uint8_t>& file)
        {
            constexpr uint32_t maxSize = 16384;
            constexpr size_t paletteSize = 256 * 4;

            DdsHeader header;
            if (!readHeader(file, header) || (header.format.flags & Format_FourCC) || (header.caps[1] & sCubemap))
                return {};
            if (header.width == 0 || header.width > maxSize || header.height == 0 || header.height > maxSize)
                return {};

            const DdsPixelFormat& format = header.format;
            const uint32_t bits = format.bitCount;
            if (bits != 8 && bits != 16 && bits != 24 && bits != 32)
                return {};

            uint32_t red = 0, green = 0, blue = 0;
            uint32_t alpha = format.alpha;
            const uint8_t* palette = nullptr;
            size_t source = sizeof(header);
            if (format.flags & Format_Rgb)
            {
                red = format.red;
                green = format.green;
                blue = format.blue;
                if (!red || !green || !blue)
                    return {};
                // DirectX has always written the masks of colors with 10 bits the wrong way round
                if (green == 0xffc00)
                    std::swap(red, blue);
            }
            else if (format.flags & Format_Luminance)
            {
                // Some programs leave the masks out
                red = green = blue = format.red ? format.red : bits == 16 && !alpha ? 0xffff : 0xff;
            }
            else if (format.flags & Format_Alpha)
            {
                if (!alpha)
                    alpha = 0xff;
            }
            else if ((format.flags & Format_Palette) && bits == 8 && file.size() > source + paletteSize)
            {
                palette = file.data() + source;
                source += paletteSize;
            }
            else
                return {};

            const uint32_t bytesPerPixel = bits / 8;
            const uint32_t levelCount = std::clamp(header.mipLevels, 1u, maxMipLevels(header));
            const uint32_t layers = (header.flags & sHasDepth) ? std::max(1u, header.depth) : 1;
            auto mipmapLayout = vsg::MipmapLayout::create();
            std::vector<std::pair<size_t, size_t>> levels; // the first byte in the file, the number of pixels
            size_t pixelCount = 0;
            for (uint32_t i = 0; i < levelCount; ++i)
            {
                const uint32_t width = std::max(1u, header.width >> i), height = std::max(1u, header.height >> i);
                const size_t count = size_t(width) * height;
                if (source + count * bytesPerPixel > file.size())
                    break;
                levels.emplace_back(source, count);
                mipmapLayout->mipmaps.emplace_back(width, height, 1, static_cast<uint32_t>(pixelCount * 4));
                pixelCount += count;
                source += count * bytesPerPixel * std::max(1u, layers >> i);
            }
            if (pixelCount == 0)
                return {};

            const Channel redChannel(red, 0), greenChannel(green, 0), blueChannel(blue, 0), alphaChannel(alpha, 255);
            auto* pixels = new vsg::ubvec4[pixelCount];
            auto* out = pixels;
            for (const auto& [begin, count] : levels)
            {
                const uint8_t* in = file.data() + begin;
                for (size_t i = 0; i < count; ++i, in += bytesPerPixel, ++out)
                {
                    uint32_t pixel = 0;
                    for (uint32_t byte = 0; byte < bytesPerPixel; ++byte)
                        pixel |= uint32_t(in[byte]) << (8 * byte);
                    if (palette)
                    {
                        const uint8_t* color = palette + pixel * 4;
                        out->set(color[0], color[1], color[2], color[3]);
                    }
                    else
                        out->set(redChannel.get(pixel), greenChannel.get(pixel), blueChannel.get(pixel),
                            alphaChannel.get(pixel));
                }
            }

            vsg::Data::Properties properties(VK_FORMAT_R8G8B8A8_UNORM);
            properties.mipLevels = static_cast<uint8_t>(mipmapLayout->size());
            properties.allocatorType = vsg::ALLOCATOR_TYPE_NEW_DELETE;
            return vsg::ubvec4Array2D::create(header.width, header.height, pixels, properties, mipmapLayout);
        }

        // vsgXchange refuses a DDS file if a size in the header is wrong or if mipmaps are missing at the end
        void repairDds(std::vector<uint8_t>& file)
        {
            DdsHeader header;
            if (!readHeader(file, header) || !(header.format.flags & Format_FourCC))
                return;
            header.size = sizeof(header) - sizeof(header.magic);
            header.format.size = sizeof(header.format);
            header.format.flags = Format_FourCC;

            size_t blockSize = 0;
            switch (header.format.fourCC)
            {
                case fourCC("DXT1"):
                case fourCC("ATI1"):
                case fourCC("BC4U"):
                case fourCC("BC4S"):
                    blockSize = 8;
                    break;
                case fourCC("DXT3"):
                case fourCC("DXT4"):
                case fourCC("DXT5"):
                case fourCC("ATI2"):
                case fourCC("BC5U"):
                case fourCC("BC5S"):
                    blockSize = 16;
                    break;
                default:
                    break;
            }
            if (blockSize && !(header.caps[1] & sCubemapOrVolume))
            {
                const uint32_t promised = std::min(header.mipLevels, maxMipLevels(header));
                uint32_t complete = 0;
                size_t end = sizeof(header);
                for (; complete < promised; ++complete)
                {
                    const size_t width = std::max(1u, header.width >> complete);
                    const size_t height = std::max(1u, header.height >> complete);
                    end += (width + 3) / 4 * ((height + 3) / 4) * blockSize;
                    if (end > file.size())
                        break;
                }
                header.mipLevels = complete;
            }
            std::memcpy(file.data(), &header, sizeof(header));
        }

        std::vector<uint8_t> readFile(std::istream& stream)
        {
            const auto begin = stream.tellg();
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(begin);
            std::vector<uint8_t> file(begin >= 0 && end > begin ? static_cast<size_t>(end - begin) : 0);
            stream.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
            file.resize(static_cast<size_t>(stream.gcount()));
            return file;
        }
    }

    vsg::ref_ptr<vsg::Object> images::read(std::istream& stream, vsg::ref_ptr<const vsg::Options> options) const
    {
        std::vector<uint8_t> file = readFile(stream);
        const bool dds = options && options->extensionHint == ".dds";
        if (dds)
        {
            if (auto image = convertDds(file))
                return image;
            repairDds(file);
        }
        auto object = CompositeReaderWriter::read(file.data(), file.size(), options);
        if (object && options && options->extensionHint == ".bmp")
        {
            if (auto* image = object->cast<vsg::ubvec4Array2D>())
                for (vsg::ubvec4& pixel : *image)
                    pixel.a = 255;
        }
        return object;
    }
}
