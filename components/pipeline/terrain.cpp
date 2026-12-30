#include "terrain.hpp"

#include <string>

#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/VertexInputState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>

#include <components/vsgutil/readshader.hpp>

#include "layout.hpp"
#include "worldpipelines.hpp"

namespace Pipeline
{
    namespace Descriptors
    {
#include <files/shaders/terrain/bindings.glsl>
    }

    namespace
    {
        vsg::ref_ptr<vsg::ShaderStage> readShader(
            const std::string& path, const std::string& defines, vsg::ref_ptr<const vsg::Options> shaderOptions)
        {
            auto shaderStage = vsg::ShaderStage::create(*vsgUtil::readShader(path, shaderOptions));
            shaderStage->module = vsg::ShaderModule::create(*shaderStage->module);
            shaderStage->module->source = defines + shaderStage->module->source;
            return shaderStage;
        }
    }

    vsg::ref_ptr<vsg::BindGraphicsPipeline> terrain(
        const TerrainOptions& options, vsg::ref_ptr<const vsg::Options> shaderOptions)
    {
        std::string defines = "#define DIFFUSE_ARRAYS " + std::to_string(options.diffuseArrays) + "\n"
            + "#define NORMAL_ARRAYS " + std::to_string(options.normalArrays) + "\n";
        if (options.layerInfo)
            defines += "#define LAYER_INFO 1\n";
        vsg::ShaderStages shaders = { readShader("terrain/main.vert", defines, shaderOptions),
            readShader("terrain/main.frag", defines, shaderOptions) };
        shaders[1]->specializationConstants = { { sWriteNormalsConstant, vsg::Value<VkBool32>::create(VK_FALSE) } };

        vsg::DescriptorSetLayoutBindings descriptorBindings{
            { Pipeline::Descriptors::BLENDMAP_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Pipeline::Descriptors::LAYER_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, options.diffuseArrays, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Pipeline::Descriptors::BATCH_DATA_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Pipeline::Descriptors::HEIGHTMAP_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Pipeline::Descriptors::NORMALMAP_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Pipeline::Descriptors::COLORMAP_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }
        };
        if (options.layerInfo)
            descriptorBindings.push_back({ Pipeline::Descriptors::LAYER_INFO_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr });
        if (options.normalArrays > 0)
            descriptorBindings.push_back({ Pipeline::Descriptors::LAYER_NORMAL_BINDING,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, options.normalArrays, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr });

        vsg::DescriptorSetLayouts descriptorSetLayouts = getCompatibleDescriptorSetLayouts();
        descriptorSetLayouts.emplace_back(vsg::DescriptorSetLayout::create(descriptorBindings));

        vsg::PushConstantRanges pushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0,
            getCompatiblePushConstantSize() } };

        auto pipelineLayout = vsg::PipelineLayout::create(descriptorSetLayouts, pushConstantRanges);

        vsg::ColorBlendState::ColorBlendAttachments colorBlendAttachments;
        VkPipelineColorBlendAttachmentState colorBlendAttachment = {};
        colorBlendAttachment.blendEnable = false;
        colorBlendAttachment.colorWriteMask
            = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        colorBlendAttachments.push_back(colorBlendAttachment);

        vsg::GraphicsPipelineStates pipelineStates{
            vsg::VertexInputState::create(), vsg::InputAssemblyState::create(), vsg::RasterizationState::create(), vsg::MultisampleState::create(),
            vsg::ColorBlendState::create(colorBlendAttachments), vsg::DepthStencilState::create() };

        return vsg::BindGraphicsPipeline::create(createWorldPipeline(pipelineLayout, shaders, pipelineStates));
    }
}
