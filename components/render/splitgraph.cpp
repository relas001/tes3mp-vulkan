#include "splitgraph.hpp"

#include <algorithm>
#include <cstdint>

#include <vsg/app/RecordTraversal.h>
#include <vsg/app/Window.h>
#include <vsg/state/ImageView.h>
#include <vsg/vk/CommandPool.h>
#include <vsg/vk/State.h>

#include "occlusion.hpp"

namespace Render
{
    namespace
    {
        // What the thread is recording
        struct Recording
        {
            const SplitRenderGraph* graph = nullptr;
            bool cut = false; // the second part is still missing
            bool interrupted = false; // interrupt() wasn't called yet
        };
        thread_local Recording sRecording;

        std::vector<vsg::AttachmentReference> resolvedAttachments(const vsg::SubpassDescription& subpass)
        {
            std::vector<vsg::AttachmentReference> result = subpass.resolveAttachments;
            result.insert(result.end(), subpass.depthStencilResolveAttachments.begin(),
                subpass.depthStencilResolveAttachments.end());
            return result;
        }

        // Each part keeps the images, and the next one goes on with them. Only the last one resolves the samples.
        vsg::ref_ptr<vsg::RenderPass> createPart(const vsg::RenderPass& whole, bool first, bool last)
        {
            vsg::RenderPass::Attachments attachments = whole.attachments;
            vsg::RenderPass::Subpasses subpasses = whole.subpasses;
            vsg::SubpassDescription& subpass = subpasses.front();

            std::vector<vsg::AttachmentReference> drawn = subpass.colorAttachments;
            drawn.insert(drawn.end(), subpass.depthStencilAttachments.begin(), subpass.depthStencilAttachments.end());
            for (const auto& reference : drawn)
            {
                vsg::AttachmentDescription& attachment = attachments[reference.attachment];
                if (!last)
                {
                    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                    attachment.finalLayout = reference.layout;
                }
                if (!first)
                {
                    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                    attachment.initialLayout = reference.layout;
                }
            }
            for (const auto& reference : resolvedAttachments(subpass))
            {
                // See prepareResolvedImages
                vsg::AttachmentDescription& attachment = attachments[reference.attachment];
                attachment.initialLayout = reference.layout;
                if (!last)
                {
                    attachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                    attachment.finalLayout = reference.layout;
                }
            }
            if (!last)
            {
                subpass.resolveAttachments.clear();
                subpass.depthStencilResolveAttachments.clear();
                subpass.depthResolveMode = VK_RESOLVE_MODE_NONE;
                subpass.stencilResolveMode = VK_RESOLVE_MODE_NONE;
            }
            return vsg::RenderPass::create(whole.device.get(), attachments, subpasses, whole.dependencies);
        }

        // Goes on with another command buffer, where nothing is bound yet
        void switchCommands(vsg::State& state, vsg::ref_ptr<vsg::CommandBuffer> next)
        {
            const vsg::CommandBuffer& last = *state._commandBuffer;
            next->viewID = last.viewID;
            next->traversalMask = last.traversalMask;
            next->overrideMask = last.overrideMask;
            next->viewDependentState = last.viewDependentState;
            state.connect(next);
            state.activeMaxStateSlot = state.maxSlots.max();
            state.projectionMatrixStack.dirty = true;
            state.modelviewMatrixStack.dirty = true;
        }
    }

    SplitRenderGraph::SplitRenderGraph() {}

    SplitRenderGraph::SplitRenderGraph(vsg::ref_ptr<vsg::Window> window)
        : Inherit(window)
    {
    }

    bool SplitRenderGraph::inFirstPart()
    {
        return sRecording.cut;
    }

    void SplitRenderGraph::startSecondPart(vsg::RecordTraversal& visitor)
    {
        sRecording.graph->cut(visitor);
    }

    OcclusionTest* SplitRenderGraph::occlusionTest()
    {
        return sRecording.graph ? sRecording.graph->occlusion.get() : nullptr;
    }

    void SplitRenderGraph::interrupt(vsg::RecordTraversal& visitor, const std::function<void()>& commands)
    {
        const Parts& parts = sRecording.graph->mParts;
        vsg::CommandBuffer& commandBuffer = *visitor.getCommandBuffer();
        vkCmdEndRenderPass(commandBuffer);
        if (commands)
            commands();
        // The state of the command buffer stays the same, including the viewport
        sRecording.graph->beginPart(commandBuffer, sRecording.cut ? *parts.middle : *parts.last);
        sRecording.interrupted = false;
    }

    // The same as the original, except for the parts
    void SplitRenderGraph::accept(vsg::RecordTraversal& visitor) const
    {
        const size_t image = framebuffer ? 0 : window->imageIndex();
        if (!framebuffer && image >= window->numFrames())
            return;

        vsg::State& state = *visitor.getState();
        sRecording = { this, split && split->enabled, false };
        if (sRecording.cut)
        {
            mSecondCommands = state._commandBuffer;
            switchCommands(state, beginFirstCommands());
            if (split->before)
                split->before->accept(visitor);
        }
        if (occlusion)
            sRecording.interrupted = occlusion->prepare(*state._commandBuffer);
        if (!sRecording.cut && !sRecording.interrupted)
        {
            vsg::RenderGraph::accept(visitor);
            sRecording = {};
            return;
        }

        vsg::ref_ptr<const vsg::RenderPass> whole = renderPass;
        if (!whole)
            whole = framebuffer ? framebuffer->getRenderPass() : window->getRenderPass().get();
        if (mParts.whole != whole)
            mParts = { whole, createPart(*whole, true, false), createPart(*whole, false, false),
                createPart(*whole, false, true) };
        mFramebuffer = framebuffer ? framebuffer : window->framebuffer(image);
        prepareResolvedImages(*state._commandBuffer);
        beginPart(*state._commandBuffer, *mParts.first);

        state.viewportStateHint = viewportStateHint;
        viewportState->set(renderArea.offset.x, renderArea.offset.y, renderArea.extent.width, renderArea.extent.height);
        const bool dynamic = (viewportStateHint & vsg::DYNAMIC_VIEWPORTSTATE) != 0;
        if (dynamic)
            state.pushView(viewportState);
        traverse(visitor);
        // The nodes that do this may be missing in the scene, but the last part has to be there
        if (sRecording.cut)
            cut(visitor);
        else if (sRecording.interrupted)
            interrupt(visitor, {});
        if (dynamic)
            state.popView(viewportState);

        vkCmdEndRenderPass(*state._commandBuffer);
        sRecording = {};
        mSecondCommands = {};
        mFramebuffer = {};
    }

    void SplitRenderGraph::cut(vsg::RecordTraversal& visitor) const
    {
        sRecording.cut = false;
        sRecording.interrupted = false;
        vsg::State& state = *visitor.getState();
        const vsg::ref_ptr<vsg::CommandBuffer> firstCommands = state._commandBuffer;
        vkCmdEndRenderPass(*firstCommands);
        if (split->between)
            split->between->accept(visitor);
        vkEndCommandBuffer(*firstCommands);
        visitor.recordedCommandBuffers->add(split->firstOrder, firstCommands);

        switchCommands(state, mSecondCommands);
        beginPart(*mSecondCommands, *mParts.last);
        if (const auto& viewport = split->viewport)
        {
            vkCmdSetViewport(*mSecondCommands, 0, static_cast<uint32_t>(viewport->viewports.size()),
                viewport->viewports.data());
            vkCmdSetScissor(*mSecondCommands, 0, static_cast<uint32_t>(viewport->scissors.size()),
                viewport->scissors.data());
        }
    }

    // The same as in vsg::CommandGraph::record
    vsg::ref_ptr<vsg::CommandBuffer> SplitRenderGraph::beginFirstCommands() const
    {
        const auto unused = std::find_if(mFirstCommands.begin(), mFirstCommands.end(),
            [](const auto& commands) { return commands->numDependentSubmissions() == 0; });
        vsg::ref_ptr<vsg::CommandBuffer> commands;
        if (unused != mFirstCommands.end())
        {
            commands = *unused;
            commands->reset();
        }
        else
        {
            auto pool = vsg::CommandPool::create(mSecondCommands->getDevice(),
                mSecondCommands->getCommandPool()->queueFamilyIndex, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
            commands = pool->allocate(VK_COMMAND_BUFFER_LEVEL_PRIMARY);
            mFirstCommands.push_back(commands);
        }
        commands->frameStamp = mSecondCommands->frameStamp;
        commands->numDependentSubmissions().fetch_add(1);

        VkCommandBufferBeginInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(*commands, &info);
        return commands;
    }

    // The first part doesn't use these images. A render pass would still change their layout, but wouldn't wait until the
    // window is done with the last picture in them.
    void SplitRenderGraph::prepareResolvedImages(vsg::CommandBuffer& commands) const
    {
        const vsg::SubpassDependency& dependency = mParts.whole->dependencies.front();
        std::vector<VkImageMemoryBarrier> barriers;
        for (const auto& reference : resolvedAttachments(mParts.whole->subpasses.front()))
        {
            const vsg::ImageView& view = *mFramebuffer->getAttachments()[reference.attachment];
            VkImageMemoryBarrier barrier = {};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = dependency.srcAccessMask;
            barrier.dstAccessMask = dependency.dstAccessMask;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = reference.layout;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = view.image->vk(commands.deviceID);
            barrier.subresourceRange = view.subresourceRange;
            barrier.subresourceRange.aspectMask = vsg::computeAspectFlagsForFormat(view.format);
            barriers.push_back(barrier);
        }
        if (!barriers.empty())
            vkCmdPipelineBarrier(commands, dependency.srcStageMask, dependency.dstStageMask, 0, 0, nullptr, 0, nullptr,
                static_cast<uint32_t>(barriers.size()), barriers.data());
    }

    void SplitRenderGraph::beginPart(vsg::CommandBuffer& commands, const vsg::RenderPass& part) const
    {
        VkRenderPassBeginInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        info.renderPass = part.vk();
        info.framebuffer = mFramebuffer->vk();
        info.renderArea = renderArea;
        info.clearValueCount = static_cast<uint32_t>(clearValues.size());
        info.pClearValues = clearValues.data();
        vkCmdBeginRenderPass(commands, &info, contents);
    }
}
