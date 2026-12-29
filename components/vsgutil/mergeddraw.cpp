#include "mergeddraw.hpp"

#include <vsg/app/RecordTraversal.h>
#include <vsg/vk/CommandBuffer.h>
#include <vsg/vk/State.h>

#include "cullnode.hpp"

namespace vsgUtil
{
    namespace
    {
        // Up to this many hidden indices are drawn as well, that costs less than another draw call
        constexpr uint32_t sSmallGap = 300;
    }

    void MergedDraw::accept(vsg::RecordTraversal& visitor) const
    {
        auto* state = visitor.getState();
        const CullRules& rules = activeCullRules();
        const vsg::Frustum& frustum = state->currentFrustum();
        const vsg::dmat4& modelview = state->modelviewMatrixStack.top();

        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        uint32_t begin = 0;
        uint32_t end = 0;
        const auto draw = [&] {
            if (begin == end)
                return;
            if (!commandBuffer)
            {
                state->record();
                commandBuffer = *state->_commandBuffer;
                const uint32_t deviceID = state->_commandBuffer->deviceID;
                const auto& data = _vulkanData[deviceID];
                vkCmdBindVertexBuffers(commandBuffer, firstBinding, static_cast<uint32_t>(data.vkBuffers.size()),
                    data.vkBuffers.data(), data.offsets.data());
                vkCmdBindIndexBuffer(commandBuffer, indices->buffer->vk(deviceID), indices->offset, indexType);
            }
            vkCmdDrawIndexed(
                commandBuffer, end - begin, instanceCount, firstIndex + begin, vertexOffset, firstInstance);
        };

        uint32_t partBegin = 0;
        for (const Part& part : parts)
        {
            if (!isCulled(rules, frustum, modelview, part.bound))
            {
                if (begin == end || partBegin - end > sSmallGap)
                {
                    draw();
                    begin = partBegin;
                }
                end = part.indexEnd;
            }
            partBegin = part.indexEnd;
        }
        draw();
    }
}
