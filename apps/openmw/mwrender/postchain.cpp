#include "postchain.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <iterator>
#include <sstream>

#include <vsg/app/Camera.h>
#include <vsg/app/RenderGraph.h>
#include <vsg/app/View.h>
#include <vsg/commands/BindVertexBuffers.h>
#include <vsg/commands/Commands.h>
#include <vsg/commands/Dispatch.h>
#include <vsg/commands/Draw.h>
#include <vsg/commands/PipelineBarrier.h>
#include <vsg/core/Array3D.h>
#include <vsg/maths/transform.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/DescriptorSet.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/ShaderModule.h>
#include <vsg/state/ShaderStage.h>
#include <vsg/state/VertexInputState.h>
#include <vsg/vk/CommandBuffer.h>
#include <vsg/vk/Framebuffer.h>
#include <vsg/vk/RenderPass.h>

#include <components/debug/debuglog.hpp>
#include <components/misc/stringops.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgutil/flip.hpp>
#include <components/vsgutil/image.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/sharedview.hpp>

#include "gputimer.hpp"
#include "postprocessor.hpp"

namespace MWRender
{
    namespace
    {
        PostWeather sWeather;

        // Compiled passes of the previous chain by the text of their shaders, see PostChain::load
        std::map<std::string, fx::CompiledPass> sCompiledPasses;

        VkFormat toVkFormat(fx::Format format)
        {
            switch (format)
            {
                case fx::Format::Red:
                    return VK_FORMAT_R8_UNORM;
                case fx::Format::R16F:
                    return VK_FORMAT_R16_SFLOAT;
                case fx::Format::R32F:
                    return VK_FORMAT_R32_SFLOAT;
                case fx::Format::RG:
                    return VK_FORMAT_R8G8_UNORM;
                case fx::Format::RG16F:
                    return VK_FORMAT_R16G16_SFLOAT;
                case fx::Format::RG32F:
                    return VK_FORMAT_R32G32_SFLOAT;
                // Three component formats can rarely be rendered to, so they get an alpha channel
                case fx::Format::RGB:
                case fx::Format::RGBA:
                    return VK_FORMAT_R8G8B8A8_UNORM;
                case fx::Format::RGB16F:
                case fx::Format::RGBA16F:
                    return VK_FORMAT_R16G16B16A16_SFLOAT;
                case fx::Format::RGB32F:
                case fx::Format::RGBA32F:
                    return VK_FORMAT_R32G32B32A32_SFLOAT;
                // Depth as a color image is a single float
                case fx::Format::Depth16:
                case fx::Format::Depth24:
                case fx::Format::Depth32:
                case fx::Format::Depth32F:
                    return VK_FORMAT_R32_SFLOAT;
            }
            return VK_FORMAT_R8G8B8A8_UNORM;
        }

        VkFilter toFilter(fx::Filter filter)
        {
            switch (filter)
            {
                case fx::Filter::Nearest:
                case fx::Filter::NearestMipmapLinear:
                case fx::Filter::NearestMipmapNearest:
                    return VK_FILTER_NEAREST;
                default:
                    return VK_FILTER_LINEAR;
            }
        }

        bool usesMipmaps(fx::Filter filter)
        {
            return filter != fx::Filter::Linear && filter != fx::Filter::Nearest;
        }

        // Reads the volumes of the effects, which are uncompressed DDS files. vsgXchange doesn't know some of these
        // formats (L8). Returns null if the file is missing or compressed. Only the first mip level is read.
        vsg::ref_ptr<vsg::Data> readUncompressedDds(
            const VFS::Manager& vfs, const std::string& path, VkComponentMapping& components)
        {
            if (!vfs.exists(path))
                return {};
            auto stream = vfs.get(path);
            const std::vector<char> bytes{ std::istreambuf_iterator<char>(*stream), std::istreambuf_iterator<char>() };
            if (bytes.size() < 128 || std::memcmp(bytes.data(), "DDS ", 4) != 0)
                return {};
            auto word = [&bytes](size_t offset) {
                uint32_t value;
                std::memcpy(&value, bytes.data() + offset, sizeof(value));
                return value;
            };
            constexpr uint32_t sDepthFlag = 0x800000; // DDSD_DEPTH
            constexpr uint32_t sAlphaPixels = 0x1, sAlphaOnly = 0x2, sFourCC = 0x4, sRgb = 0x40, sLuminance = 0x20000;
            const uint32_t height = word(12);
            const uint32_t width = word(16);
            const uint32_t depth = (word(8) & sDepthFlag) ? std::max(1u, word(24)) : 1u;
            const uint32_t pixelFlags = word(80);
            const uint32_t bits = word(88);
            const uint32_t masks[4] = { word(92), word(96), word(100), word(104) };
            if ((pixelFlags & sFourCC) || bits == 0 || bits % 8 != 0 || bits > 32 || width == 0 || height == 0)
                return {};
            const size_t bytesPerTexel = bits / 8;
            const size_t texels = size_t(width) * height * depth;
            if (bytes.size() < 128 + texels * bytesPerTexel)
                return {};

            // Most of them are noise with one channel. Effects read it many times for every pixel, and with one byte per
            // texel it fits into the cache of the graphics card.
            if (bits == 8 && (pixelFlags & sLuminance) && masks[0] == 0xff)
            {
                auto data = vsg::ubyteArray3D::create(width, height, depth, vsg::Data::Properties{ VK_FORMAT_R8_UNORM });
                data->properties.imageViewType = VK_IMAGE_VIEW_TYPE_3D;
                std::memcpy(data->dataPointer(), bytes.data() + 128, texels);
                components = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R,
                    VK_COMPONENT_SWIZZLE_ONE };
                return data;
            }

            auto channel = [](uint32_t value, uint32_t mask, uint8_t absent) -> uint8_t {
                if (mask == 0)
                    return absent;
                uint32_t shift = 0;
                while (!(mask & (1u << shift)))
                    ++shift;
                const uint32_t max = mask >> shift;
                return static_cast<uint8_t>(((value & mask) >> shift) * 255u / max);
            };
            auto data = vsg::ubvec4Array3D::create(width, height, depth, vsg::Data::Properties{ VK_FORMAT_R8G8B8A8_UNORM });
            data->properties.imageViewType = VK_IMAGE_VIEW_TYPE_3D;
            const auto* source = reinterpret_cast<const uint8_t*>(bytes.data()) + 128;
            auto* target = data->data();
            for (size_t i = 0; i < texels; ++i, source += bytesPerTexel)
            {
                uint32_t value = 0;
                for (size_t b = 0; b < bytesPerTexel; ++b)
                    value |= uint32_t(source[b]) << (8 * b);
                const uint8_t alpha = (pixelFlags & (sAlphaPixels | sAlphaOnly)) ? channel(value, masks[3], 255) : 255;
                if (pixelFlags & sLuminance)
                {
                    const uint8_t l = channel(value, masks[0], 0);
                    target[i] = vsg::ubvec4(l, l, l, alpha);
                }
                else if (pixelFlags & sRgb)
                    target[i] = vsg::ubvec4(
                        channel(value, masks[0], 0), channel(value, masks[1], 0), channel(value, masks[2], 0), alpha);
                else
                    target[i] = vsg::ubvec4(0, 0, 0, alpha);
            }
            return data;
        }

        VkSamplerMipmapMode toMipmapMode(fx::Filter filter)
        {
            return (filter == fx::Filter::LinearMipmapNearest || filter == fx::Filter::NearestMipmapNearest)
                ? VK_SAMPLER_MIPMAP_MODE_NEAREST
                : VK_SAMPLER_MIPMAP_MODE_LINEAR;
        }

        VkSamplerAddressMode toAddressMode(fx::Wrap wrap)
        {
            switch (wrap)
            {
                case fx::Wrap::ClampToBorder:
                    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
                case fx::Wrap::Repeat:
                    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
                case fx::Wrap::Mirror:
                    return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                default:
                    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            }
        }

        VkBlendFactor toBlendFactor(fx::BlendFactor factor)
        {
            switch (factor)
            {
                case fx::BlendFactor::DstAlpha:
                    return VK_BLEND_FACTOR_DST_ALPHA;
                case fx::BlendFactor::DstColor:
                    return VK_BLEND_FACTOR_DST_COLOR;
                case fx::BlendFactor::One:
                    return VK_BLEND_FACTOR_ONE;
                case fx::BlendFactor::OneMinusDstAlpha:
                    return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
                case fx::BlendFactor::OneMinusDstColor:
                    return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
                case fx::BlendFactor::OneMinusSrcAlpha:
                    return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                case fx::BlendFactor::OneMinusSrcColor:
                    return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
                case fx::BlendFactor::SrcAlpha:
                    return VK_BLEND_FACTOR_SRC_ALPHA;
                case fx::BlendFactor::SrcAlphaSaturate:
                    return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
                case fx::BlendFactor::SrcColor:
                    return VK_BLEND_FACTOR_SRC_COLOR;
                case fx::BlendFactor::ConstantColor:
                    return VK_BLEND_FACTOR_CONSTANT_COLOR;
                case fx::BlendFactor::OneMinusConstantColor:
                    return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
                case fx::BlendFactor::ConstantAlpha:
                    return VK_BLEND_FACTOR_CONSTANT_ALPHA;
                case fx::BlendFactor::OneMinusConstantAlpha:
                    return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
                case fx::BlendFactor::Zero:
                    return VK_BLEND_FACTOR_ZERO;
            }
            return VK_BLEND_FACTOR_ONE;
        }

        VkBlendOp toBlendOp(fx::BlendOp op)
        {
            switch (op)
            {
                // There are no blend operations for alpha_min and alpha_max in Vulkan, take the nearest ones
                case fx::BlendOp::RgbaMin:
                case fx::BlendOp::AlphaMin:
                    return VK_BLEND_OP_MIN;
                case fx::BlendOp::RgbaMax:
                case fx::BlendOp::AlphaMax:
                    return VK_BLEND_OP_MAX;
                case fx::BlendOp::Subtract:
                    return VK_BLEND_OP_SUBTRACT;
                case fx::BlendOp::ReverseSubtract:
                    return VK_BLEND_OP_REVERSE_SUBTRACT;
                default:
                    return VK_BLEND_OP_ADD;
            }
        }

        // Clears the images once after they were created. After that they always stay in the layout for reading,
        // every pass starts and ends with it.
        class ClearImages : public vsg::Inherit<vsg::Command, ClearImages>
        {
        public:
            std::vector<std::pair<vsg::ref_ptr<vsg::Image>, VkClearColorValue>> images;
            mutable std::atomic_bool pending{ true };

            void record(vsg::CommandBuffer& commandBuffer) const override
            {
                if (images.empty() || !pending.exchange(false))
                    return;
                const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1 };
                std::vector<VkImageMemoryBarrier> toTransfer;
                std::vector<VkImageMemoryBarrier> toRead;
                for (const auto& [image, color] : images)
                {
                    VkImageMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = image->vk(commandBuffer.deviceID);
                    barrier.subresourceRange = range;
                    barrier.srcAccessMask = 0;
                    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    toTransfer.push_back(barrier);
                    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                        | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    toRead.push_back(barrier);
                }
                vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                    0, nullptr, 0, nullptr, static_cast<uint32_t>(toTransfer.size()), toTransfer.data());
                for (const auto& [image, color] : images)
                    vkCmdClearColorImage(commandBuffer, image->vk(commandBuffer.deviceID),
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
                vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                        | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(toRead.size()), toRead.data());
            }
        };

        // Fills the smaller mip levels of an image from the first one, right after a pass has drawn it. OpenMW does
        // this before the pass, so its smaller levels show the previous frame.
        class GenerateMipmaps : public vsg::Inherit<vsg::Command, GenerateMipmaps>
        {
        public:
            GenerateMipmaps(vsg::ref_ptr<vsg::Image> image, VkFilter filter)
                : mImage(image)
                , mFilter(filter)
            {
            }

            void record(vsg::CommandBuffer& commandBuffer) const override
            {
                constexpr VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
                constexpr VkPipelineStageFlags passes = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                    | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                const VkImage image = mImage->vk(commandBuffer.deviceID);
                const uint32_t levels = mImage->mipLevels;

                auto transition = [&](uint32_t level, uint32_t count, VkPipelineStageFlags before, VkAccessFlags written,
                                      VkImageLayout from, VkPipelineStageFlags after, VkAccessFlags used, VkImageLayout to) {
                    VkImageMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.srcAccessMask = written;
                    barrier.dstAccessMask = used;
                    barrier.oldLayout = from;
                    barrier.newLayout = to;
                    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = image;
                    barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1 };
                    vkCmdPipelineBarrier(commandBuffer, before, after, 0, 0, nullptr, 0, nullptr, 1, &barrier);
                };
                transition(0, 1, passes, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    transfer, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                // The old contents of the smaller levels aren't needed
                transition(1, levels - 1, passes, 0, VK_IMAGE_LAYOUT_UNDEFINED, transfer, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

                auto width = static_cast<int32_t>(mImage->extent.width);
                auto height = static_cast<int32_t>(mImage->extent.height);
                for (uint32_t level = 1; level < levels; ++level)
                {
                    VkImageBlit blit{};
                    blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1 };
                    blit.srcOffsets[1] = { width, height, 1 };
                    width = std::max(1, width / 2);
                    height = std::max(1, height / 2);
                    blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
                    blit.dstOffsets[1] = { width, height, 1 };
                    vkCmdBlitImage(commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, mFilter);
                    transition(level, 1, transfer, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        transfer, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                }
                transition(0, levels, transfer, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, passes,
                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }

        private:
            vsg::ref_ptr<vsg::Image> mImage;
            VkFilter mFilter;
        };

        // Average brightness of the frame for omw_EyeAdaptation. The points, formulas and constants are the same as
        // in OpenMW (LuminanceCalculator), but the sum is calculated by two compute shaders and not with mip
        // levels: the first one adds up tiles of 32x32 points, the second one adds up the tiles and adapts to the
        // result.
        const char* const sLuminanceReduceShader = R"glsl(#version 450

layout(local_size_x = 16, local_size_y = 16) in;

layout(set = 0, binding = 0) uniform sampler2D sceneTex;
layout(set = 0, binding = 1, r32f) uniform writeonly image2D partialSums;

const float minLog = -9.0;
const float maxLog = 4.0;
const float invLogLumRange = 1.0 / (maxLog - minLog);
const float epsilon = 0.004;

shared float sums[256];

float logLuminance(vec2 uv)
{
    float lum = dot(textureLod(sceneTex, uv, 0.0).rgb, vec3(0.2126, 0.7152, 0.0722));
    lum = max(lum, epsilon);
    return clamp((log2(lum) - minLog) * invLogLumRange, 0.0, 1.0);
}

void main()
{
    // a group covers 32x32 points of the grid, each of the 256 invocations takes 2x2
    vec2 gridSize = vec2(gl_NumWorkGroups.xy * 32u);
    vec2 cell = vec2(gl_WorkGroupID.xy * 32u + gl_LocalInvocationID.xy * 2u);
    float sum = logLuminance((cell + vec2(0.5, 0.5)) / gridSize) + logLuminance((cell + vec2(1.5, 0.5)) / gridSize)
        + logLuminance((cell + vec2(0.5, 1.5)) / gridSize) + logLuminance((cell + vec2(1.5, 1.5)) / gridSize);

    uint index = gl_LocalInvocationIndex;
    sums[index] = sum;
    memoryBarrierShared();
    barrier();
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (index < stride)
            sums[index] += sums[index + stride];
        memoryBarrierShared();
        barrier();
    }
    if (index == 0u)
        imageStore(partialSums, ivec2(gl_WorkGroupID.xy), vec4(sums[0], 0.0, 0.0, 0.0));
}
)glsl";

        const char* const sLuminanceAdaptShader = R"glsl(#version 450

layout(local_size_x = 256) in;

layout(set = 0, binding = 0, r32f) uniform readonly image2D partialSums;
layout(set = 0, binding = 1, r32f) uniform image2D eyeAdaptation;
layout(set = 0, binding = 2) uniform Params
{
    vec4 params; // frame time in seconds, speed of the adaptation
};

const float minLog = -9.0;
const float maxLog = 4.0;

shared float sums[256];

void main()
{
    ivec2 size = imageSize(partialSums);
    int count = size.x * size.y;
    uint index = gl_LocalInvocationIndex;
    float sum = 0.0;
    for (int i = int(index); i < count; i += 256)
        sum += imageLoad(partialSums, ivec2(i % size.x, i / size.x)).r;
    sums[index] = sum;
    memoryBarrierShared();
    barrier();
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (index < stride)
            sums[index] += sums[index + stride];
        memoryBarrierShared();
        barrier();
    }
    if (index != 0u)
        return;

    // 1024 points per group
    float currLum = sums[0] / (float(count) * 1024.0);
    float avgLum = exp2(currLum * (maxLog - minLog) + minLog);
    float prevLum = imageLoad(eyeAdaptation, ivec2(0, 0)).r;
    // negative right after the image was created, start with the brightness of this frame then
    float lum = prevLum >= 0.0 ? prevLum + (avgLum - prevLum) * (1.0 - exp(-params.x * params.y)) : avgLum;
    imageStore(eyeAdaptation, ivec2(0, 0), vec4(lum, 0.0, 0.0, 0.0));
}
)glsl";

        // Puts the images into the layout for compute shaders once after they were created. -1 means there is no
        // previous brightness yet.
        class InitStorageImages : public vsg::Inherit<vsg::Command, InitStorageImages>
        {
        public:
            std::vector<std::pair<vsg::ref_ptr<vsg::Image>, VkClearColorValue>> images;
            mutable std::atomic_bool pending{ true };

            void record(vsg::CommandBuffer& commandBuffer) const override
            {
                if (images.empty() || !pending.exchange(false))
                    return;
                const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                std::vector<VkImageMemoryBarrier> toTransfer;
                std::vector<VkImageMemoryBarrier> toGeneral;
                for (const auto& [image, color] : images)
                {
                    VkImageMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = image->vk(commandBuffer.deviceID);
                    barrier.subresourceRange = range;
                    barrier.srcAccessMask = 0;
                    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    toTransfer.push_back(barrier);
                    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    toGeneral.push_back(barrier);
                }
                vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                    0, nullptr, 0, nullptr, static_cast<uint32_t>(toTransfer.size()), toTransfer.data());
                for (const auto& [image, color] : images)
                    vkCmdClearColorImage(commandBuffer, image->vk(commandBuffer.deviceID),
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
                vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                        | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(toGeneral.size()), toGeneral.data());
            }
        };

        const char* const sTriangleShader = R"glsl(#version 450

void main()
{
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";

        // The images of OpenGL start at the bottom, and the effects are written for that. So they get the frame upside
        // down, and the last pass turns the result back.
        const char* const sInputShader = R"glsl(
layout(set = 0, binding = 0) uniform sampler2D colorImage;
layout(set = 0, binding = 1) uniform sampler2D depthImage;
layout(set = 0, binding = 2) uniform Params
{
    vec4 params; // xy = half of the visible area at the distance 1, z = near, w = far
};

layout(location = 0) out vec4 outColor;
layout(location = 1) out float outDepth;

float depthAt(ivec2 pixel)
{
    return texelFetch(depthImage, ivec2(pixel.x, textureSize(depthImage, 0).y - 1 - pixel.y), 0).r;
}

#ifdef DRAWN_NORMALS
layout(set = 0, binding = 3) uniform sampler2D normalImage;
#endif

#ifdef NORMALS
layout(location = 2) out vec4 outNormal;

// In view space, y goes up
vec3 positionAt(ivec2 pixel)
{
    float distance = params.z * params.w / (params.z + depthAt(pixel) * (params.w - params.z));
    vec2 ndc = (vec2(pixel) + 0.5) / vec2(textureSize(depthImage, 0)) * 2.0 - 1.0;
    return vec3(ndc * params.xy, -1.0) * distance;
}

// Only if the world is drawn without normals. At an edge, the neighbour that is nearer in depth belongs to the same
// surface.
vec3 normalAt(ivec2 pixel)
{
    ivec2 last = textureSize(depthImage, 0) - 1;
    vec3 center = positionAt(pixel);
    vec3 left = center - positionAt(pixel - ivec2(1, 0));
    vec3 right = positionAt(pixel + ivec2(1, 0)) - center;
    vec3 down = center - positionAt(pixel - ivec2(0, 1));
    vec3 up = positionAt(pixel + ivec2(0, 1)) - center;
    bool useLeft = pixel.x == last.x || (pixel.x > 0 && abs(left.z) < abs(right.z));
    bool useDown = pixel.y == last.y || (pixel.y > 0 && abs(down.z) < abs(up.z));
    return normalize(cross(useLeft ? left : right, useDown ? down : up));
}
#endif

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    outColor = vec4(texelFetch(colorImage, ivec2(pixel.x, textureSize(colorImage, 0).y - 1 - pixel.y), 0).rgb, 1.0);
    outDepth = depthAt(pixel);
#ifdef DRAWN_NORMALS
    outNormal = texelFetch(normalImage, ivec2(pixel.x, textureSize(normalImage, 0).y - 1 - pixel.y), 0);
#elif defined(NORMALS)
    outNormal = vec4((outDepth > 0.0 ? normalAt(pixel) : vec3(0.0, 0.0, 1.0)) * 0.5 + 0.5, 1.0);
#endif
}
)glsl";

        const char* const sOutputShader = R"glsl(
layout(set = 0, binding = 0) uniform sampler2D image;

layout(location = 0) out vec4 outColor;

#ifdef HDR
layout(set = 0, binding = 1) uniform sampler2D colorImage; // the frame before the effects
#endif

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    outColor = texelFetch(image, ivec2(pixel.x, textureSize(image, 0).y - 1 - pixel.y), 0);
#ifdef HDR
    // The effects have only seen the brightness up to 1, so the rest is added again. If an effect has made the place
    // darker, the rest gets darker too.
    vec3 rest = clamp(texelFetch(colorImage, pixel, 0).rgb - 1.0, 0.0, 1000.0);
    outColor.rgb += rest * outColor.rgb;
#endif
}
)glsl";

        // For the first and the last pass
        vsg::ref_ptr<vsg::BindGraphicsPipeline> createTurnPipeline(
            vsg::ref_ptr<vsg::PipelineLayout> layout, const std::string& shader, size_t images)
        {
            auto rasterization = vsg::RasterizationState::create();
            rasterization->cullMode = VK_CULL_MODE_NONE;
            auto depthStencil = vsg::DepthStencilState::create();
            depthStencil->depthTestEnable = VK_FALSE;
            depthStencil->depthWriteEnable = VK_FALSE;
            VkPipelineColorBlendAttachmentState attachment = {};
            attachment.colorWriteMask
                = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            return vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(layout,
                vsg::ShaderStages{
                    vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", std::string(sTriangleShader)),
                    vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", shader) },
                vsg::GraphicsPipelineStates{ vsg::VertexInputState::create(), vsg::InputAssemblyState::create(),
                    rasterization, vsg::MultisampleState::create(),
                    vsg::ColorBlendState::create(vsg::ColorBlendState::ColorBlendAttachments(images, attachment)),
                    depthStencil }));
        }

        bool canDrawAndFilter(vsg::Context& context, VkFormat format)
        {
            VkFormatProperties properties;
            vkGetPhysicalDeviceFormatProperties(*context.device->getPhysicalDevice(), format, &properties);
            constexpr VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            return (properties.optimalTilingFeatures & needed) == needed;
        }

        // The dependencies are the same for all passes, so the passes are compatible and one pipeline fits all
        // variants
        vsg::RenderPass::Dependencies chainDependencies()
        {
            vsg::SubpassDependency before = { VK_SUBPASS_EXTERNAL, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                0 };
            vsg::SubpassDependency after = { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                // Some effects read the pictures in the vertex stage too
                VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                    | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                0 };
            return { before, after };
        }

        // Reads the value of a setting: true/false or 1/0, a number, or a vector separated by spaces or commas
        bool parseUniformValue(fx::Uniform& uniform, const std::string& text)
        {
            std::string cleaned = text;
            std::replace(cleaned.begin(), cleaned.end(), ',', ' ');
            std::istringstream stream(cleaned);
            return std::visit(
                [&](auto&& value) -> bool {
                    using T = typename std::decay_t<decltype(value)>::value_type;
                    if constexpr (std::is_same_v<T, bool>)
                    {
                        std::string word;
                        stream >> word;
                        if (word == "true" || word == "1")
                            value.defaultValue = true;
                        else if (word == "false" || word == "0")
                            value.defaultValue = false;
                        else
                            return false;
                        return true;
                    }
                    else if constexpr (std::is_same_v<T, int> || std::is_same_v<T, float>)
                    {
                        T parsed{};
                        if (!(stream >> parsed))
                            return false;
                        value.defaultValue = parsed;
                        return true;
                    }
                    else
                    {
                        T parsed{};
                        for (auto& component : parsed)
                            if (!(stream >> component))
                                return false;
                        value.defaultValue = parsed;
                        return true;
                    }
                },
                uniform.value);
        }

        template <class T>
        void putValue(std::vector<uint8_t>& out, uint32_t offset, const T& value)
        {
            if (offset + sizeof(T) <= out.size())
                std::memcpy(out.data() + offset, &value, sizeof(T));
        }
    }

    void setPostProcessWeather(const PostWeather& weather)
    {
        sWeather = weather;
    }

    float postProcessSunVisibility()
    {
        return sWeather.sunVisibility;
    }

    PostChain::PostChain(vsg::ref_ptr<vsg::Context> context, const VFS::Manager& vfs,
        vsg::ref_ptr<const vsg::Options> imageOptions, const std::vector<std::string>& names,
        const fx::BuildOptions& options, vsg::ref_ptr<vsg::BufferInfo> lights, vsg::ref_ptr<vsg::ImageInfo> shadowMap,
        bool hdr)
        : mContext(context)
        , mVFS(vfs)
        , mImageOptions(imageOptions)
        , mHdr(hdr)
        , mLights(lights)
        , mShadowMap(shadowMap)
    {
        // Without a shadow map everything is lit
        if (!mShadowMap)
        {
            auto depth = vsg::floatArray3D::create(1, 1, 1, 0.f, vsg::Data::Properties(VK_FORMAT_D32_SFLOAT));
            depth->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            auto sampler = vsg::Sampler::create();
            sampler->minFilter = sampler->magFilter = VK_FILTER_NEAREST;
            sampler->addressModeU = sampler->addressModeV = sampler->addressModeW
                = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sampler->compareEnable = VK_TRUE;
            sampler->compareOp = VK_COMPARE_OP_GREATER; // the depth is reversed
            mShadowMap = vsg::ImageInfo::create(sampler, depth);
        }
        mShadowData = vsg::Value<ShadowBlock>::create();
        mShadowData->value().info = vsg::vec4(0.f, 0.f, 0.f, 0.f);
        mShadowData->properties.dataVariance = vsg::DYNAMIC_DATA;
        mShadowInfo = vsg::BufferInfo::create(mShadowData);

        if (!mLights)
        {
            auto none = vsg::vec4Array::create(2); // one light of zeros, the number of lights is in there too
            for (auto& value : *none)
                value = vsg::vec4(0.f, 0.f, 0.f, 0.f);
            mLights = vsg::BufferInfo::create(none);
        }
        mLinearSampler = vsg::Sampler::create();
        mLinearSampler->minFilter = mLinearSampler->magFilter = VK_FILTER_LINEAR;
        mLinearSampler->addressModeU = mLinearSampler->addressModeV = mLinearSampler->addressModeW
            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        mLinearSampler->maxLod = 0.f;
        mNearestSampler = vsg::Sampler::create(*mLinearSampler);
        mNearestSampler->minFilter = mNearestSampler->magFilter = VK_FILTER_NEAREST;

        auto pixel = [this](uint8_t value) {
            auto data = vsg::ubvec4Array2D::create(1, 1, vsg::Data::Properties{ VK_FORMAT_R8G8B8A8_UNORM });
            data->set(0, 0, vsg::ubvec4(value, value, value, value));
            return vsg::ImageInfo::create(mLinearSampler, data);
        };
        mBlack = pixel(0);
        mWhite = pixel(255);

        mTriangle = vsg::vec2Array::create({ { -1.f, -1.f }, { -1.f, 3.f }, { 3.f, -1.f } });

        // Keep what this chain has compiled for the next one
        std::map<std::string, fx::CompiledPass> compiled;
        mCompiledPasses = &compiled;
        for (const auto& name : names)
            load(name, options);
        mCompiledPasses = nullptr;
        sCompiledPasses = std::move(compiled);

        // The images between the passes only take values from 0 to 1, as in OpenMW. Many effects rely on it: they add
        // up more than that or divide by zero, and floating point images would hand it on to the next pass. HDR gets
        // more bits, because the tonemapping can make dark places brighter.
        mPingPongFormat = hdr && canDrawAndFilter(*mContext, VK_FORMAT_R16G16B16A16_UNORM)
            ? VK_FORMAT_R16G16B16A16_UNORM
            : VK_FORMAT_R8G8B8A8_UNORM;

        // An effect with "hdr = true" only wants to know the average brightness
        mEyeAdaptationOn = hdr
            || std::any_of(mTechniques.begin(), mTechniques.end(),
                [](const auto& technique) { return technique->technique.hdr; });
        if (mEyeAdaptationOn)
            createLuminancePipelines();

        for (auto& technique : mTechniques)
            for (auto& pass : technique->passes)
                createPipeline(*technique, pass);

        for (const auto& technique : mTechniques)
            mUsesNormals = mUsesNormals || technique->technique.normals;
        createTurnPipelines();

        for (const auto& technique : mTechniques)
            for (const auto& pass : technique->passes)
                for (const auto& resource : pass.compiled.resources)
                    if (!resource.dead && (resource.name == "omw_SamplerShadow" || resource.name == "_omw_shadow"))
                        mUsesShadowMap = true;

        // The offsets of the omw.* fields are the same in all passes, take them from the first one that reads them
        uint32_t frameSize = 0;
        for (const auto& technique : mTechniques)
        {
            for (const auto& pass : technique->passes)
            {
                for (const auto& resource : pass.compiled.resources)
                    if (resource.kind == fx::ResourceBinding::Kind::UniformBlock && resource.name == "_data")
                        frameSize = std::max(frameSize, resource.size);
                if (mFrameOffsets.empty())
                    for (const auto& field : pass.compiled.fields)
                        if (field.block == "_data")
                            mFrameOffsets[field.name] = field.offset;
            }
        }
        mFrameData = vsg::ubyteArray::create(std::max(frameSize, 16u));
        std::memset(mFrameData->dataPointer(), 0, mFrameData->dataSize());
        mFrameData->properties.dataVariance = vsg::DYNAMIC_DATA;
        mFrameInfo = vsg::BufferInfo::create(mFrameData);

        mNode = vsg::Group::create();
        mSwitch = vsg::Switch::create();
    }

    PostChain::~PostChain() {}

    bool PostChain::usesJitter() const
    {
        return std::any_of(mTechniques.begin(), mTechniques.end(),
            [](const auto& technique) { return technique->technique.jitter; });
    }

    bool PostChain::load(const std::string& name, const fx::BuildOptions& options)
    {
        const std::string path = "shaders/" + name + ".omwfx";
        if (!mVFS.exists(path))
        {
            Log(Debug::Error) << "Post processing: effect '" << name << "' not found (" << path << ")";
            return false;
        }

        auto loaded = std::make_unique<LoadedTechnique>();
        try
        {
            auto stream = mVFS.get(path);
            const std::string text{ std::istreambuf_iterator<char>(*stream), std::istreambuf_iterator<char>() };
            loaded->technique = fx::parseTechnique(name, text);

            // Settings of the effects: "<effect>.<setting> = value" in [Post Processing] of settings.cfg. They are
            // applied before compiling, because static ones become constants in the shader.
            // The name of the effect is case insensitive, like the file
            const std::string prefix = name + ".";
            for (const auto& [key, value] : Settings::Manager::mUserSettings)
            {
                if (key.first != "Post Processing" || key.second.size() <= prefix.size()
                    || Misc::StringUtils::ciCompareLen(key.second, prefix, prefix.size()) != 0)
                    continue;
                const std::string uniformName = key.second.substr(prefix.size());
                auto uniform = std::find_if(loaded->technique.uniforms.begin(), loaded->technique.uniforms.end(),
                    [&](const fx::Uniform& u) { return u.name == uniformName; });
                if (uniform == loaded->technique.uniforms.end())
                    Log(Debug::Warning) << "Post processing: " << name << " has no setting '" << uniformName << "'";
                else if (!parseUniformValue(*uniform, value))
                    Log(Debug::Warning) << "Post processing: " << name << "." << uniformName << ": bad value '"
                                        << value << "'";
                else
                    Log(Debug::Info) << "Post processing: " << name << "." << uniformName << " = " << value;
            }

            for (const auto& sampler : loaded->technique.samplers)
            {
                if (sampler.dimensions != 2 && sampler.dimensions != 3)
                    throw fx::BuildError("sampler_" + std::to_string(sampler.dimensions) + "d '" + sampler.name
                        + "' is not supported yet");
            }

            for (const auto& pass : loaded->technique.passes)
            {
                LoadedPass loadedPass;
                loadedPass.pass = &pass;
                // Same text, same result. A change in the menu rebuilds the whole chain, but only the effect with
                // the changed setting has to be compiled again.
                const fx::PassSource source = fx::buildPassSource(loaded->technique, pass, options);
                std::string key = source.vertex;
                key += '\0';
                key += source.fragment;
                auto cached = sCompiledPasses.find(key);
                if (cached != sCompiledPasses.end())
                    loadedPass.compiled = cached->second;
                else
                    loadedPass.compiled = fx::compilePass(source, name + "/" + pass.name);
                if (mCompiledPasses)
                    (*mCompiledPasses)[std::move(key)] = loadedPass.compiled;
                if (!loadedPass.compiled.log.empty())
                    Log(Debug::Verbose) << "Post processing: " << name << "/" << pass.name << ": "
                                        << loadedPass.compiled.log;
                loaded->passes.push_back(std::move(loadedPass));
            }
        }
        catch (const std::exception& e)
        {
            Log(Debug::Error) << "Post processing: effect '" << name << "' is not loaded: " << e.what();
            return false;
        }

        for (const auto& target : loaded->technique.renderTargets)
        {
            LoadedTarget& loadedTarget = loaded->targets[target.name];
            loadedTarget.target = &target;
            loadedTarget.format = toVkFormat(target.format);
            loadedTarget.sampler = vsg::Sampler::create();
            loadedTarget.sampler->minFilter = toFilter(target.minFilter);
            loadedTarget.sampler->magFilter = toFilter(target.magFilter);
            loadedTarget.sampler->mipmapMode = toMipmapMode(target.minFilter);
            loadedTarget.sampler->addressModeU = toAddressMode(target.wrapS);
            loadedTarget.sampler->addressModeV = loadedTarget.sampler->addressModeW = toAddressMode(target.wrapT);
            loadedTarget.sampler->maxLod
                = target.mipmaps && usesMipmaps(target.minFilter) ? VK_LOD_CLAMP_NONE : 0.f;
        }

        // Images come from the VFS like all other textures. If one is missing, a placeholder is used.
        for (const auto& sampler : loaded->technique.samplers)
        {
            // The same file with the same sampler settings is shared
            const std::string shareKey = Misc::StringUtils::lowerCase(sampler.source) + "|"
                + std::to_string(sampler.dimensions) + "|" + std::to_string(static_cast<int>(sampler.minFilter)) + "|"
                + std::to_string(static_cast<int>(sampler.magFilter)) + "|"
                + std::to_string(static_cast<int>(sampler.wrapS)) + "|" + std::to_string(static_cast<int>(sampler.wrapT))
                + "|" + std::to_string(static_cast<int>(sampler.wrapR));
            if (const auto shared = mSharedImages.find(shareKey); shared != mSharedImages.end())
            {
                loaded->samplers[sampler.name] = shared->second;
                continue;
            }
            auto vsgSampler = vsg::Sampler::create();
            vsgSampler->minFilter = toFilter(sampler.minFilter);
            vsgSampler->magFilter = toFilter(sampler.magFilter);
            vsgSampler->mipmapMode = toMipmapMode(sampler.minFilter);
            vsgSampler->addressModeU = toAddressMode(sampler.wrapS);
            vsgSampler->addressModeV = toAddressMode(sampler.wrapT);
            vsgSampler->addressModeW = toAddressMode(sampler.wrapR);
            // VSG generates the mip levels on upload if the filter wants them
            vsgSampler->maxLod = usesMipmaps(sampler.minFilter) ? VK_LOD_CLAMP_NONE : 0.f;
            vsg::ref_ptr<vsg::Data> data;
            VkComponentMapping components{};
            if (sampler.dimensions == 3)
            {
                // Only the first level of a volume. If it's missing, the placeholder has to be a volume too.
                vsgSampler->maxLod = 0.f;
                data = readUncompressedDds(mVFS, sampler.source, components);
                if (!data)
                {
                    Log(Debug::Warning) << "Post processing: " << name << ": '" << sampler.source
                                        << "' not found or not an uncompressed DDS";
                    auto black
                        = vsg::ubvec4Array3D::create(1, 1, 1, vsg::Data::Properties{ VK_FORMAT_R8G8B8A8_UNORM });
                    black->at(0, 0, 0) = vsg::ubvec4(0, 0, 0, 255);
                    data = black;
                }
                data->properties.imageViewType = VK_IMAGE_VIEW_TYPE_3D;
            }
            else
            {
                // The path is complete, the effects can have their images in any folder
                data = vsgUtil::readOptionalImage(sampler.source, mImageOptions);
                if (!data)
                {
                    Log(Debug::Warning) << "Post processing: " << name << ": '" << sampler.source << "' not found";
                    data = vsg::ubvec4Array2D::create(
                        1, 1, vsg::ubvec4(0, 0, 0, 255), vsg::Data::Properties{ VK_FORMAT_R8G8B8A8_UNORM });
                }
                // OpenMW loads images from the bottom to the top
                else if (!vsgUtil::flipVertically(*data))
                    Log(Debug::Warning) << "Post processing: " << name << ": '" << sampler.source
                                        << "' has a format that can't be turned, it will be upside down";
            }
            auto image = vsg::ImageInfo::create(vsgSampler, data);
            image->imageView->components = components;
            loaded->samplers[sampler.name] = image;
            mSharedImages[shareKey] = image;
        }

        Log(Debug::Info) << "Post processing: loaded '" << name << "', " << loaded->passes.size() << " passes";
        mTechniques.push_back(std::move(loaded));
        return true;
    }

    void PostChain::createPipeline(LoadedTechnique& technique, LoadedPass& loaded)
    {
        const fx::Pass& pass = *loaded.pass;
        loaded.format
            = pass.target.empty() ? mPingPongFormat : technique.targets.at(pass.target).format;
        loaded.load = !pass.target.empty() || pass.blendSource.has_value();

        vsg::DescriptorSetLayoutBindings bindings;
        for (const auto& resource : loaded.compiled.resources)
        {
            VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            if (resource.kind == fx::ResourceBinding::Kind::UniformBlock)
                type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            // The functions of an effect end up in both shaders, and the reflection doesn't always notice the vertex shader
            bindings.push_back(
                { resource.binding, type, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr });
        }
        loaded.setLayout = vsg::DescriptorSetLayout::create(bindings);
        // VSG pushes the matrices of the view before drawing, so there has to be room for them
        loaded.pipelineLayout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ loaded.setLayout },
            vsg::PushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0, 128 } });

        vsg::ShaderStages stages{
            vsg::ShaderStage::create(
                VK_SHADER_STAGE_VERTEX_BIT, "main", vsg::ShaderModule::create(loaded.compiled.vertex)),
            vsg::ShaderStage::create(
                VK_SHADER_STAGE_FRAGMENT_BIT, "main", vsg::ShaderModule::create(loaded.compiled.fragment)),
        };

        auto vertexInput = vsg::VertexInputState::create();
        if (loaded.compiled.vertexLocation >= 0)
        {
            vertexInput->vertexBindingDescriptions
                = { VkVertexInputBindingDescription{ 0, sizeof(vsg::vec2), VK_VERTEX_INPUT_RATE_VERTEX } };
            vertexInput->vertexAttributeDescriptions = { VkVertexInputAttributeDescription{
                static_cast<uint32_t>(loaded.compiled.vertexLocation), 0, VK_FORMAT_R32G32_SFLOAT, 0 } };
        }
        auto rasterization = vsg::RasterizationState::create();
        rasterization->cullMode = VK_CULL_MODE_NONE;
        auto depthStencil = vsg::DepthStencilState::create();
        depthStencil->depthTestEnable = VK_FALSE;
        depthStencil->depthWriteEnable = VK_FALSE;
        VkPipelineColorBlendAttachmentState attachment = {};
        attachment.colorWriteMask
            = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (pass.blendSource && pass.blendDest)
        {
            attachment.blendEnable = VK_TRUE;
            attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = toBlendFactor(*pass.blendSource);
            attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = toBlendFactor(*pass.blendDest);
            attachment.colorBlendOp = attachment.alphaBlendOp
                = pass.blendOp ? toBlendOp(*pass.blendOp) : VK_BLEND_OP_ADD;
        }
        vsg::GraphicsPipelineStates states{ vertexInput, vsg::InputAssemblyState::create(), rasterization,
            vsg::MultisampleState::create(),
            vsg::ColorBlendState::create(vsg::ColorBlendState::ColorBlendAttachments{ attachment }), depthStencil };
        loaded.pipeline = vsg::BindGraphicsPipeline::create(
            vsg::GraphicsPipeline::create(loaded.pipelineLayout, stages, states));

        // Settings that aren't static get into a common block
        for (const auto& resource : loaded.compiled.resources)
        {
            if (resource.kind != fx::ResourceBinding::Kind::UniformBlock || resource.name != "_omw_globals")
                continue;
            std::vector<uint8_t> bytes(resource.size, 0);
            for (const auto& field : loaded.compiled.fields)
            {
                if (field.block != "_omw_globals")
                    continue;
                std::string name = field.name;
                if (const auto bracket = name.find('['); bracket != std::string::npos)
                    continue; // arrays are zero, the same as in OpenMW
                const fx::Uniform* uniform = technique.technique.findUniform(name);
                if (!uniform)
                    continue;
                std::visit(
                    [&](auto&& value) {
                        using T = typename std::decay_t<decltype(value)>::value_type;
                        if constexpr (std::is_same_v<T, bool>)
                            putValue(bytes, field.offset, static_cast<uint32_t>(value.defaultValue ? 1 : 0));
                        else
                            putValue(bytes, field.offset, value.defaultValue);
                    },
                    uniform->value);
            }
            auto data = vsg::ubyteArray::create(static_cast<uint32_t>(bytes.size()));
            std::memcpy(data->dataPointer(), bytes.data(), bytes.size());
            loaded.globals = vsg::BufferInfo::create(data);
        }
    }

    vsg::ref_ptr<vsg::ImageView> PostChain::pingPong(size_t index)
    {
        while (mPingPong.size() <= index)
        {
            auto image = vsgUtil::createImage(mPingPongFormat, mExtent,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            mPingPong.push_back(vsg::createImageView(*mContext, image, VK_IMAGE_ASPECT_COLOR_BIT));
        }
        return mPingPong[index];
    }

    void PostChain::setInputs(vsg::ref_ptr<vsg::ImageView> color, vsg::ref_ptr<vsg::ImageView> depth,
        vsg::ref_ptr<vsg::ImageView> normals, const VkExtent2D& extent)
    {
        if (!mInputPipeline || normals.valid() != mDrawnNormals.valid())
        {
            std::string shader = "#version 450\n";
            if (mUsesNormals)
                shader += normals ? "#define NORMALS\n#define DRAWN_NORMALS\n" : "#define NORMALS\n";
            mInputPipeline = createTurnPipeline(mInputLayout, shader + sInputShader, mUsesNormals ? 3 : 2);
        }
        mColor = color;
        mDepth = depth;
        mDrawnNormals = normals;
        mExtent = extent;
        mPingPong.clear();

        auto clear = ClearImages::create();
        for (auto& technique : mTechniques)
        {
            for (auto& [name, target] : technique->targets)
            {
                auto [width, height] = target.target->size.get(static_cast<int>(extent.width), static_cast<int>(extent.height));
                const VkExtent2D size{ static_cast<uint32_t>(std::max(width, 1)), static_cast<uint32_t>(std::max(height, 1)) };
                auto image = vsgUtil::createImage(target.format, size,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
                VkFormatProperties properties{};
                vkGetPhysicalDeviceFormatProperties(
                    *mContext->device->getPhysicalDevice(), target.format, &properties);
                const VkFormatFeatureFlags features = properties.optimalTilingFeatures;
                if (target.target->mipmaps && (features & VK_FORMAT_FEATURE_BLIT_SRC_BIT)
                    && (features & VK_FORMAT_FEATURE_BLIT_DST_BIT))
                {
                    image->usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                    image->mipLevels = static_cast<uint32_t>(std::bit_width(std::max(size.width, size.height)));
                }
                target.sampledView = vsg::createImageView(*mContext, image, VK_IMAGE_ASPECT_COLOR_BIT);
                target.view = target.sampledView;
                target.generateMipmaps = {};
                if (image->mipLevels > 1)
                {
                    target.view = vsg::ImageView::create(image, VK_IMAGE_ASPECT_COLOR_BIT);
                    target.view->subresourceRange.levelCount = 1;
                    target.view->compile(mContext->device);
                    target.generateMipmaps = GenerateMipmaps::create(image,
                        (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR
                                                                                       : VK_FILTER_NEAREST);
                }
                const auto& c = target.target->clearColor;
                clear->images.emplace_back(image, VkClearColorValue{ { c[0], c[1], c[2], c[3] } });
            }
        }

        // Before the variants, their sets use this image
        if (mEyeAdaptationOn)
            mEyeAdaptationNode = createEyeAdaptation(extent);
        if (!mTechniques.empty())
            createTurnedImages();

        for (int i = 0; i < static_cast<int>(mVariants.size()); ++i)
            mVariants[i] = buildVariant(i);

        for (auto& view : mPingPong)
            clear->images.emplace_back(view->image, VkClearColorValue{ { 0.f, 0.f, 0.f, 1.f } });

        mSwitch->children.clear();
        for (auto& variant : mVariants)
            mSwitch->addChild(false, variant.node);
        mVariant = -1;
        mNode->children = { clear };
        if (mEyeAdaptationNode)
            mNode->addChild(mEyeAdaptationNode);
        mNode->addChild(mSwitch);
    }

    void PostChain::createTurnPipelines()
    {
        auto createLayout = [](vsg::DescriptorSetLayoutBindings bindings) {
            // VSG pushes the matrices of the view before drawing, so there has to be room for them
            return vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{ vsg::DescriptorSetLayout::create(bindings) },
                vsg::PushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0, 128 } });
        };

        mInputLayout = createLayout({ { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr } });
        mInputParams = vsg::vec4Value::create(vsg::vec4(1.f, 1.f, 1.f, 2.f));
        mInputParams->properties.dataVariance = vsg::DYNAMIC_DATA;

        vsg::DescriptorSetLayoutBindings outputBindings{
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }
        };
        if (mHdr)
            outputBindings.push_back(
                { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr });
        mOutputLayout = createLayout(outputBindings);
        mOutputPipeline = createTurnPipeline(
            mOutputLayout, std::string("#version 450\n") + (mHdr ? "#define HDR\n" : "") + sOutputShader, 1);
    }

    void PostChain::createTurnedImages()
    {
        auto createView = [this](VkFormat format) {
            auto image = vsgUtil::createImage(
                format, mExtent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
            return vsg::createImageView(*mContext, image, VK_IMAGE_ASPECT_COLOR_BIT);
        };
        mTurnedColor = createView(mPingPongFormat);
        mTurnedDepth = createView(VK_FORMAT_R32_SFLOAT);
        vsg::ImageViews outputs{ mTurnedColor, mTurnedDepth };
        if (mUsesNormals)
        {
            mTurnedNormals = createView(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
            outputs.push_back(mTurnedNormals);
        }
        mResult = createView(mHdr ? mColor->image->format : mPingPongFormat);

        auto sampled = [this](vsg::ref_ptr<vsg::ImageView> view, uint32_t binding, VkImageLayout layout) {
            return vsg::DescriptorImage::create(vsg::ImageInfo::create(mNearestSampler, view, layout), binding, 0,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        };
        auto commands = vsg::Commands::create();
        commands->children = { mInputPipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, mInputLayout, 0,
                vsg::Descriptors{ sampled(mColor, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                    sampled(mDepth, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL),
                    vsg::DescriptorBuffer::create(mInputParams, 2, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
                    // Without normals any image will do, the shader doesn't read it
                    sampled(mDrawnNormals ? mDrawnNormals : mColor, 3, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) }),
            vsg::Draw::create(3, 1, 0, 0) };
        mInputNode = createGraph(outputs, commands, false);
    }

    // Turns the finished image back
    vsg::ref_ptr<vsg::Node> PostChain::createOutput(vsg::ref_ptr<vsg::ImageView> image)
    {
        auto sampled = [this](vsg::ref_ptr<vsg::ImageView> view, uint32_t binding) {
            return vsg::DescriptorImage::create(
                vsg::ImageInfo::create(mNearestSampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), binding, 0,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        };
        vsg::Descriptors descriptors{ sampled(image, 0) };
        if (mHdr)
            descriptors.push_back(sampled(mColor, 1));
        auto commands = vsg::Commands::create();
        commands->children = { mOutputPipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, mOutputLayout, 0, descriptors),
            vsg::Draw::create(3, 1, 0, 0) };
        return createGraph({ mResult }, commands, false);
    }

    void PostChain::createLuminancePipelines()
    {
        mExposureSpeed = std::max(Settings::Manager::getFloat("auto exposure speed", "Post Processing"), 0.0001f);

        // Not used by the shaders, in case VSG pushes the view matrices with this layout
        const vsg::PushConstantRanges pushConstants{ { VK_SHADER_STAGE_COMPUTE_BIT, 0, 128 } };
        mReduceLayout = vsg::PipelineLayout::create(
            vsg::DescriptorSetLayouts{ vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } }) },
            pushConstants);
        mReducePipeline = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(mReduceLayout,
            vsg::ShaderStage::create(VK_SHADER_STAGE_COMPUTE_BIT, "main", std::string(sLuminanceReduceShader))));
        mAdaptLayout = vsg::PipelineLayout::create(
            vsg::DescriptorSetLayouts{ vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
                { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } }) },
            pushConstants);
        mAdaptPipeline = vsg::BindComputePipeline::create(vsg::ComputePipeline::create(mAdaptLayout,
            vsg::ShaderStage::create(VK_SHADER_STAGE_COMPUTE_BIT, "main", std::string(sLuminanceAdaptShader))));

        // The frame time is set in update()
        mAdaptParams = vsg::vec4Value::create(vsg::vec4(0.f, mExposureSpeed, 0.f, 0.f));
        mAdaptParams->properties.dataVariance = vsg::DYNAMIC_DATA;
        mAdaptParamsDescriptor
            = vsg::DescriptorBuffer::create(mAdaptParams, 2, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
        Log(Debug::Info) << "Post processing: eye adaptation on, auto exposure speed " << mExposureSpeed;
    }

    // Goes right after the pass of the world. The images are new after every resize or reload, so the adaptation
    // starts from the beginning, just like in OpenMW.
    vsg::ref_ptr<vsg::Node> PostChain::createEyeAdaptation(const VkExtent2D& extent)
    {
        // The grid has the same size as in OpenMW
        auto gridSize = [](uint32_t size) {
            uint32_t power = 1;
            while (power < size)
                power <<= 1;
            return std::max(64u, power / 2);
        };
        const VkExtent2D tiles{ gridSize(extent.width) / 32, gridSize(extent.height) / 32 };

        auto partials = vsgUtil::createImage(
            VK_FORMAT_R32_SFLOAT, tiles, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        auto partialsView = vsg::createImageView(*mContext, partials, VK_IMAGE_ASPECT_COLOR_BIT);
        auto adapted = vsgUtil::createImage(VK_FORMAT_R32_SFLOAT, VkExtent2D{ 1, 1 },
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        auto adaptedView = vsg::createImageView(*mContext, adapted, VK_IMAGE_ASPECT_COLOR_BIT);
        // Linear filtering of R32F isn't guaranteed, and there is only one texel anyway
        mEyeAdaptation = vsg::ImageInfo::create(mNearestSampler, adaptedView, VK_IMAGE_LAYOUT_GENERAL);

        auto storage = [](vsg::ref_ptr<vsg::ImageView> view, uint32_t binding) {
            return vsg::DescriptorImage::create(
                vsg::ImageInfo::create(vsg::ref_ptr<vsg::Sampler>(), view, VK_IMAGE_LAYOUT_GENERAL), binding, 0,
                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        };
        auto reduceSet = vsg::DescriptorSet::create(mReduceLayout->setLayouts[0],
            vsg::Descriptors{ vsg::DescriptorImage::create(
                                  vsg::ImageInfo::create(mLinearSampler, mColor, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                                  0, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER),
                storage(partialsView, 1) });
        auto adaptSet = vsg::DescriptorSet::create(mAdaptLayout->setLayouts[0],
            vsg::Descriptors{ storage(partialsView, 0), storage(adaptedView, 1), mAdaptParamsDescriptor });

        auto init = InitStorageImages::create();
        init->images = { { partials, VkClearColorValue{ { 0.f, 0.f, 0.f, 0.f } } },
            { adapted, VkClearColorValue{ { -1.f, 0.f, 0.f, 0.f } } } };

        auto beforeReduce = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT));
        auto beforeAdapt = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT));
        // Some effects already read it in their vertex shader
        auto afterAdapt = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT));

        auto commands = vsg::Commands::create();
        commands->children = { init, beforeReduce, mReducePipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, mReduceLayout, 0, reduceSet),
            vsg::Dispatch::create(tiles.width, tiles.height, 1), beforeAdapt, mAdaptPipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, mAdaptLayout, 0, adaptSet),
            vsg::Dispatch::create(1, 1, 1), afterAdapt };
        return commands;
    }

    PostChain::Variant PostChain::buildVariant(int index)
    {
        // The same rules as in PingPongCanvas::setMask of OpenMW
        const bool exterior = (index & 1) != 0;
        const bool underwater = (index & 2) != 0;
        const fx::FlagsType mask = (underwater ? fx::Flag_Disable_Underwater : fx::Flag_Disable_Abovewater)
            | (exterior ? fx::Flag_Disable_Exteriors : fx::Flag_Disable_Interiors);

        Variant variant;
        variant.node = vsg::Group::create();
        variant.output = mColor;
        if (std::all_of(mTechniques.begin(), mTechniques.end(),
                [mask](const auto& technique) { return (technique->technique.flags & mask) != 0; }))
            return variant;
        variant.node->addChild(mInputNode);
        vsg::ref_ptr<vsg::ImageView> lastShader = mTurnedColor;
        vsg::ref_ptr<vsg::ImageView> lastPass = mTurnedColor;
        uint32_t timed = 0;
        for (auto& technique : mTechniques)
        {
            if (technique->technique.flags & mask)
                continue;
            if (technique->technique.flags & fx::Flag_Disable_SunGlare)
                variant.disablesSunglare = true;
            if (technique->technique.jitter)
                variant.jitter = true;
            const auto techniqueInput = lastShader;
            bool wrote = false;
            for (auto& pass : technique->passes)
            {
                vsg::ref_ptr<vsg::ImageView> output;
                if (!pass.pass->target.empty())
                    output = technique->targets.at(pass.pass->target).view;
                else
                {
                    // Take an image that is neither the input of this effect nor the output of the last pass
                    for (size_t i = 0; !output; ++i)
                    {
                        auto candidate = pingPong(i);
                        if (candidate != techniqueInput && candidate != lastPass)
                            output = candidate;
                    }
                }
                variant.node->addChild(buildPass(*technique, pass, techniqueInput, lastPass, output));
                if (!pass.pass->target.empty())
                    if (const auto& mipmaps = technique->targets.at(pass.pass->target).generateMipmaps)
                        variant.node->addChild(mipmaps);
                if (mTimer && timed < sMaxTimedPasses)
                {
                    if (auto mark = mTimer->mark(mFirstMark + static_cast<uint32_t>(index) * sMaxTimedPasses + timed++,
                            technique->technique.name + "/" + pass.pass->name))
                        variant.node->addChild(mark);
                }
                if (pass.pass->target.empty())
                {
                    lastPass = output;
                    wrote = true;
                }
            }
            if (wrote)
                lastShader = lastPass;
        }
        variant.node->addChild(createOutput(lastShader));
        variant.output = mResult;
        return variant;
    }

    vsg::ref_ptr<vsg::Node> PostChain::buildPass(LoadedTechnique& technique, LoadedPass& pass,
        vsg::ref_ptr<vsg::ImageView> lastShader, vsg::ref_ptr<vsg::ImageView> lastPass,
        vsg::ref_ptr<vsg::ImageView> output)
    {
        vsg::Descriptors descriptors;
        for (const auto& resource : pass.compiled.resources)
        {
            if (resource.kind == fx::ResourceBinding::Kind::UniformBlock)
            {
                vsg::ref_ptr<vsg::BufferInfo> info;
                if (resource.name == "_data")
                    info = mFrameInfo;
                else if (resource.name == "_omw_globals")
                    info = pass.globals;
                else if (resource.name == "_omw_shadow")
                    info = mShadowInfo;
                else if (resource.name == "_omw_lights")
                    info = mLights;
                if (!info)
                {
                    Log(Debug::Error) << "Post processing: " << technique.technique.name << "/" << pass.pass->name
                                      << ": unknown block '" << resource.name << "'";
                    // vsg::Array::create doesn't clear the memory
                    auto zeros = vsg::ubyteArray::create(std::max(resource.size, 16u));
                    std::memset(zeros->dataPointer(), 0, zeros->dataSize());
                    info = vsg::BufferInfo::create(zeros);
                }
                descriptors.push_back(vsg::DescriptorBuffer::create(
                    vsg::BufferInfoList{ info }, resource.binding, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));
                continue;
            }

            vsg::ref_ptr<vsg::ImageInfo> info;
            if (resource.name == "omw_SamplerLastShader")
                info = vsg::ImageInfo::create(mLinearSampler, lastShader, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            else if (resource.name == "omw_SamplerLastPass")
                info = vsg::ImageInfo::create(mLinearSampler, lastPass, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            else if (resource.name == "omw_SamplerDepth")
                info = vsg::ImageInfo::create(mNearestSampler, mTurnedDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            else if (resource.name == "omw_EyeAdaptation")
                info = mEyeAdaptation ? mEyeAdaptation : mWhite;
            // Without motion vectors the placeholder has zero alpha, see omw_HasMotion
            else if (resource.name == "omw_SamplerMotion")
                info = mMotion ? vsg::ImageInfo::create(mNearestSampler, mMotion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                               : mBlack;
            else if (resource.name == "omw_SamplerNormals" && mTurnedNormals)
                info = vsg::ImageInfo::create(mLinearSampler, mTurnedNormals, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            else if (resource.name == "omw_SamplerNormals" || resource.name == "omw_SamplerDistortion")
                info = mBlack;
            else if (resource.name == "omw_SamplerShadow")
                info = mShadowMap;
            else if (auto target = technique.targets.find(resource.name); target != technique.targets.end())
            {
                // The image that the pass draws into can't be read, but code that never runs may still name it
                if (resource.dead && target->second.view == output)
                    info = mBlack;
                else
                    info = vsg::ImageInfo::create(
                        target->second.sampler, target->second.sampledView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            else if (auto sampler = technique.samplers.find(resource.name); sampler != technique.samplers.end())
                info = sampler->second;
            else
            {
                Log(Debug::Error) << "Post processing: " << technique.technique.name << "/" << pass.pass->name
                                  << ": unknown sampler '" << resource.name << "'";
                info = mBlack;
            }
            descriptors.push_back(
                vsg::DescriptorImage::create(info, resource.binding, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER));
        }
        auto bindSet = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pass.pipelineLayout, 0,
            vsg::DescriptorSet::create(pass.setLayout, descriptors));

        auto commands = vsg::Commands::create();
        commands->children = { pass.pipeline, bindSet };
        if (pass.compiled.vertexLocation >= 0)
            commands->addChild(vsg::BindVertexBuffers::create(0, vsg::DataList{ mTriangle }));
        commands->addChild(vsg::Draw::create(3, 1, 0, 0));

        return createGraph({ output }, commands, pass.load);
    }

    vsg::ref_ptr<vsg::Node> PostChain::createGraph(
        const vsg::ImageViews& outputs, vsg::ref_ptr<vsg::Node> commands, bool load)
    {
        const VkExtent2D extent{ outputs[0]->image->extent.width, outputs[0]->image->extent.height };
        auto camera = vsg::Camera::create(
            vsg::Orthographic::create(), vsg::LookAt::create(), vsg::ViewportState::create(extent));
        auto view = vsgUtil::createSharedView(camera, commands);

        vsg::RenderPass::Attachments attachments;
        vsg::SubpassDescription subpass;
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        for (const auto& output : outputs)
        {
            vsg::AttachmentDescription attachment = {};
            attachment.format = output->image->format;
            attachment.samples = VK_SAMPLE_COUNT_1_BIT;
            attachment.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachment.initialLayout = load ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
            attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            subpass.colorAttachments.push_back(
                { static_cast<uint32_t>(attachments.size()), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL });
            attachments.push_back(attachment);
        }
        auto renderPass = vsg::RenderPass::create(
            mContext->device, attachments, vsg::RenderPass::Subpasses{ subpass }, chainDependencies());

        auto graph = vsg::RenderGraph::create();
        graph->framebuffer = vsg::Framebuffer::create(renderPass, outputs, extent.width, extent.height, 1);
        graph->renderArea = { { 0, 0 }, extent };
        graph->clearValues.assign(outputs.size(), VkClearValue{});
        // setInputs() creates the images with the right size, the handler of VSG would scale them once more
        graph->windowResizeHandler = nullptr;
        graph->children = { view };
        return graph;
    }

    void PostChain::compile(vsg::CompileTraversal& traversal)
    {
        if (mEyeAdaptationNode)
            mEyeAdaptationNode->accept(traversal);
        for (auto& variant : mVariants)
            if (variant.node)
                variant.node->accept(traversal);
    }

    std::vector<vsg::ref_ptr<vsg::ImageView>> PostChain::outputs() const
    {
        std::vector<vsg::ref_ptr<vsg::ImageView>> result;
        for (const auto& variant : mVariants)
            if (variant.output)
                result.push_back(variant.output);
        return result;
    }

    void PostChain::writeFrameData(const PostFrameData& data)
    {
        std::vector<uint8_t> bytes(mFrameData->dataSize(), 0);
        auto put = [&](const char* name, const auto& value) {
            if (auto it = mFrameOffsets.find(std::string("omw.") + name); it != mFrameOffsets.end())
                putValue(bytes, it->second, value);
        };
        auto vec4 = [](const vsg::vec3& v, float w) { return vsg::vec4(v.x, v.y, v.z, w); };
        auto flag = [](bool b) { return static_cast<uint32_t>(b ? 1 : 0); };

        // In the images of the effects y goes up
        vsg::dmat4 projection = data.projection;
        for (int column = 0; column < 4; ++column)
            projection[column][1] = -projection[column][1];
        const vsg::mat4 view(data.view);
        put("projectionMatrix", vsg::mat4(projection));
        put("invProjectionMatrix", vsg::mat4(vsg::inverse(projection)));
        put("viewMatrix", view);
        put("prevViewMatrix", mFrameNumber == 0 ? view : mPrevView);
        put("invViewMatrix", vsg::mat4(vsg::inverse(data.view)));
        mPrevView = view;

        put("eyePos", vec4(data.eyePos, 0.f));
        put("eyeVec", vec4(data.eyeVec, 0.f));
        put("fogColor", data.fogColor);
        put("ambientColor", data.ambientColor);
        put("skyColor", data.skyColor);
        put("sunColor", data.sunColor);

        // The same as StateUpdater in OpenMW: normalized directions, z of the sun position is flipped at night
        vsg::vec3 sunPos = data.interior ? vsg::vec3(-1.f, vsg::radians(45.f), vsg::radians(45.f)) : data.sunPos;
        if (vsg::length(sunPos) > 0.f)
            sunPos = vsg::normalize(sunPos);
        vsg::vec3 sunVec = -sunPos;
        if (sWeather.night && !data.interior)
            sunPos.z = -sunPos.z;
        put("sunPos", vec4(sunPos, 0.f));
        put("sunVec", vec4(sunVec, 0.f));

        const vsg::vec2 resolution(static_cast<float>(mExtent.width), static_cast<float>(mExtent.height));
        put("resolution", resolution);
        put("rcpResolution", vsg::vec2(1.f / std::max(resolution.x, 1.f), 1.f / std::max(resolution.y, 1.f)));
        put("fogNear", data.fogNear);
        put("fogFar", data.fogFar);
        put("near", data.nearClip);
        put("far", data.farClip);
        put("fov", data.fov);
        put("gameHour", data.gameHour);
        put("sunVis", sWeather.sunVisibility);
        put("waterHeight", data.waterHeight);
        put("isWaterEnabled", flag(data.waterEnabled));
        put("simulationTime", data.simulationTime);
        put("deltaSimulationTime", data.deltaSimulationTime);
        put("jitter", vsg::vec4(data.jitter.x, -data.jitter.y, data.jitter.z, -data.jitter.w));
        put("frameNumber", mFrameNumber);
        put("windSpeed", data.windSpeed);
        // 0 when the weather doesn't change
        put("weatherTransition", sWeather.transition > 0.f ? 1.f - sWeather.transition : 0.f);
        put("weatherID", sWeather.current);
        put("nextWeatherID", sWeather.next);
        put("isUnderwater", flag(data.underwater));
        put("isInterior", flag(data.interior));

        std::memcpy(mFrameData->dataPointer(), bytes.data(), bytes.size());
        mFrameData->dirty();
        mInputParams->value() = vsg::vec4(static_cast<float>(1.0 / projection[0][0]),
            static_cast<float>(1.0 / projection[1][1]), data.nearClip, data.farClip);
        mInputParams->dirty();
        ++mFrameNumber;
    }

    vsg::ref_ptr<vsg::ImageView> PostChain::update(const PostFrameData& data)
    {
        writeFrameData(data);

        if (mUsesShadowMap)
        {
            ShadowBlock& block = mShadowData->value();
            for (int i = 0; i < 4; ++i)
                block.viewToCascade[i] = data.shadow.viewToCascade[i];
            block.widths = data.shadow.widths;
            block.lightView = data.shadow.lightView;
            block.info = vsg::vec4(static_cast<float>(data.shadow.cascades), data.shadow.resolution, 0.f, 0.f);
            mShadowData->dirty();
        }

        // A hitch longer than a second counts as one second
        if (mAdaptParams)
        {
            mAdaptParams->value() = vsg::vec4(std::clamp(data.deltaSimulationTime, 0.f, 1.f), mExposureSpeed, 0.f, 0.f);
            mAdaptParams->dirty();
        }

        const int variant = (data.interior ? 0 : 1) | (data.underwater ? 2 : 0);
        if (variant != mVariant && !mSwitch->children.empty())
        {
            mSwitch->setSingleChildOn(static_cast<size_t>(variant));
            mVariant = variant;
        }
        return mVariants[static_cast<size_t>(std::max(mVariant, 0))].output;
    }
}
