#include "worldpipelines.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

#include <vsg/core/observer_ptr.h>
#include <vsg/vk/Context.h>

namespace Pipeline
{
    namespace
    {
        std::mutex sMutex;
        std::vector<vsg::observer_ptr<vsg::GraphicsPipeline>> sPipelines;

        // Returns a copy of the constants with writeNormals turned on, or null if the shader doesn't have it
        const VkSpecializationInfo* enableNormals(vsg::Context& context, const VkSpecializationInfo* info)
        {
            for (uint32_t i = 0; info && i < info->mapEntryCount; ++i)
            {
                const VkSpecializationMapEntry& entry = info->pMapEntries[i];
                if (entry.constantID != sWriteNormalsConstant)
                    continue;
                const VkBool32 value = VK_TRUE;
                auto data = context.scratchMemory->allocate<uint8_t>(info->dataSize);
                std::memcpy(data, info->pData, info->dataSize);
                std::memcpy(data + entry.offset, &value, sizeof(value));
                auto result = context.scratchMemory->allocate<VkSpecializationInfo>(1);
                *result = *info;
                result->pData = data;
                return result;
            }
            return nullptr;
        }

        class NormalsState : public vsg::Inherit<vsg::GraphicsPipelineState, NormalsState>
        {
        public:
            // Comes after the states of the pipeline and changes what they have set
            void apply(vsg::Context& context, VkGraphicsPipelineCreateInfo& info) const override
            {
                bool writes = false;
                auto stages = context.scratchMemory->allocate<VkPipelineShaderStageCreateInfo>(info.stageCount);
                for (uint32_t i = 0; i < info.stageCount; ++i)
                {
                    stages[i] = info.pStages[i];
                    if (stages[i].stage != VK_SHADER_STAGE_FRAGMENT_BIT)
                        continue;
                    if (const auto* constants = enableNormals(context, stages[i].pSpecializationInfo))
                    {
                        stages[i].pSpecializationInfo = constants;
                        writes = true;
                    }
                }
                info.pStages = stages;

                // Normals can't be mixed like colors, so there is no blending
                auto attachments = context.scratchMemory->allocate<VkPipelineColorBlendAttachmentState>(2);
                attachments[0] = info.pColorBlendState->pAttachments[0];
                attachments[1] = {};
                if (writes)
                    attachments[1].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                        | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
                auto blend = context.scratchMemory->allocate<VkPipelineColorBlendStateCreateInfo>(1);
                *blend = *info.pColorBlendState;
                blend->attachmentCount = 2;
                blend->pAttachments = attachments;
                info.pColorBlendState = blend;
            }
        };
    }

    vsg::ref_ptr<vsg::GraphicsPipeline> createWorldPipeline(vsg::ref_ptr<vsg::PipelineLayout> layout,
        const vsg::ShaderStages& shaders, const vsg::GraphicsPipelineStates& states)
    {
        auto pipeline = vsg::GraphicsPipeline::create(layout, shaders, states);
        std::lock_guard lock(sMutex);
        sPipelines.erase(std::remove_if(sPipelines.begin(), sPipelines.end(),
                             [](const auto& other) { return !other.valid(); }),
            sPipelines.end());
        sPipelines.emplace_back(pipeline);
        return pipeline;
    }

    std::vector<vsg::ref_ptr<vsg::GraphicsPipeline>> worldPipelines()
    {
        std::vector<vsg::ref_ptr<vsg::GraphicsPipeline>> result;
        std::lock_guard lock(sMutex);
        result.reserve(sPipelines.size());
        for (const auto& observed : sPipelines)
            if (vsg::ref_ptr<vsg::GraphicsPipeline> pipeline = observed)
                result.push_back(pipeline);
        return result;
    }

    vsg::ref_ptr<vsg::GraphicsPipelineState> createNormalsState()
    {
        return NormalsState::create();
    }
}
