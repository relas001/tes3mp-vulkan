#ifndef VSGOPENMW_RENDER_SPLITGRAPH_H
#define VSGOPENMW_RENDER_SPLITGRAPH_H

#include <functional>
#include <memory>
#include <vector>

#include <vsg/app/RenderGraph.h>
#include <vsg/app/View.h>
#include <vsg/state/ViewportState.h>
#include <vsg/vk/CommandBuffer.h>
#include <vsg/vk/Framebuffer.h>
#include <vsg/vk/RenderPass.h>

namespace Render
{
    class OcclusionTest;

    // A render graph whose pass can be divided, so that other commands run in between and make use of what is drawn
    // already.
    //
    // It can be cut in two. Then the first part gets a command buffer of its own, which takes its place in the frame by
    // its order. The second part goes where the whole graph would be. A node of the scene decides where the cut is, it
    // calls startSecondPart(). Everything after it, including the bins of the view, belongs to the second part.
    //
    // The first part, or the whole graph if there is no cut, can also be interrupted once for an OcclusionTest.
    class SplitRenderGraph : public vsg::Inherit<vsg::RenderGraph, SplitRenderGraph>
    {
    public:
        struct Split
        {
            bool enabled = false; // may change from frame to frame
            int firstOrder = 0; // like vsg::CommandGraph::submitOrder
            // These are recorded before and after the first part, outside of its render pass. The first part doesn't see
            // the barriers in front of the whole graph, so "before" needs them too.
            vsg::ref_ptr<vsg::Node> before;
            vsg::ref_ptr<vsg::Node> between;
            vsg::ref_ptr<vsg::ViewportState> viewport; // set again for the second part
        };
        std::shared_ptr<const Split> split;
        // Leaves out the hidden parts of the scene, may be null
        std::shared_ptr<OcclusionTest> occlusion;

        SplitRenderGraph();
        explicit SplitRenderGraph(vsg::ref_ptr<vsg::Window> window);

        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;

        // These are for the graph that the calling thread is recording:
        // Whether it is going to be cut
        static bool inFirstPart();
        static void startSecondPart(vsg::RecordTraversal& visitor);
        static OcclusionTest* occlusionTest();
        // Ends the render pass for these commands and goes on with it. Only if the test has asked for it, see
        // OcclusionTest::prepare().
        static void interrupt(vsg::RecordTraversal& visitor, const std::function<void()>& commands);

    private:
        void cut(vsg::RecordTraversal& visitor) const;
        vsg::ref_ptr<vsg::CommandBuffer> beginFirstCommands() const;
        void prepareResolvedImages(vsg::CommandBuffer& commands) const;
        void beginPart(vsg::CommandBuffer& commands, const vsg::RenderPass& part) const;

        // All of them are compatible with the whole render pass, so they share its framebuffers and pipelines
        struct Parts
        {
            vsg::ref_ptr<const vsg::RenderPass> whole;
            vsg::ref_ptr<vsg::RenderPass> first;
            vsg::ref_ptr<vsg::RenderPass> middle;
            vsg::ref_ptr<vsg::RenderPass> last;
        };
        mutable Parts mParts;
        mutable std::vector<vsg::ref_ptr<vsg::CommandBuffer>> mFirstCommands;
        // Only while the graph is being recorded
        mutable vsg::ref_ptr<vsg::CommandBuffer> mSecondCommands;
        mutable vsg::ref_ptr<const vsg::Framebuffer> mFramebuffer;
    };
}

#endif
