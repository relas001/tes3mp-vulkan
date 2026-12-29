#ifndef VSGOPENMW_MWRENDER_WATERVISIBILITY_H
#define VSGOPENMW_MWRENDER_WATERVISIBILITY_H

#include <cstdint>
#include <memory>

#include <vsg/nodes/Node.h>
#include <vsg/state/StateCommand.h>

#include <components/render/splitgraph.hpp>

namespace vsg
{
    class DescriptorSet;
    class Options;
    class PipelineLayout;
}

namespace MWRender
{
    // Finds the parts of the screen where the water can be seen. Hills and houses often hide most of it, and then the
    // reflection and the refraction only have to be drawn where the water shader reads them.
    //
    // For this the frame is cut in two, see Render::SplitRenderGraph:
    // 1. The first part draws everything opaque. At the end it draws the water without any output, only to mark the
    //    tiles of the screen where it's in front of everything else.
    // 2. A compute shader looks for the tiles that the water shader doesn't need. The waves move the coordinates, so it
    //    also needs those around the visible water.
    // 3. The water passes begin with covering these tiles with the nearest depth, so nothing else is drawn there. If no
    //    water can be seen at all, their draw calls are skipped, provided that there is VK_EXT_conditional_rendering.
    // 4. The second part draws the water and everything transparent.
    class WaterVisibility
    {
    public:
        // Set before the device is created
        struct Support
        {
            bool test = false; // fragment shaders may write to buffers
            bool conditionalRendering = false;
        };
        static Support sSupport;

        WaterVisibility(vsg::Device* device, vsg::ref_ptr<const vsg::Options> shaderOptions);
        ~WaterVisibility();

        // Belongs right before the water in the scene, under the same transform
        vsg::ref_ptr<vsg::Node> testNode() const;
        // The first thing in a water pass
        vsg::ref_ptr<vsg::Node> createCover(bool upsideDown) const;
        // Skips the draw calls and compute shaders of the child if there's no visible water. It has to be completely
        // inside or completely outside of a render pass.
        vsg::ref_ptr<vsg::Node> createCondition(vsg::ref_ptr<vsg::Node> child) const;

        // For the graph of the world
        std::shared_ptr<Render::SplitRenderGraph::Split> split() const { return mSplit; }

        // While nothing is being recorded. distortion: how far the waves move the coordinates, as a part of the screen.
        // imageSize: resolution of the water passes.
        void update(bool enabled, float distortion, uint32_t imageSize);

    private:
        struct Data;
        class Clear;
        class Condition;
        class Cover;
        class Test;

        std::shared_ptr<Render::SplitRenderGraph::Split> mSplit;
        vsg::ref_ptr<vsg::Buffer> mBuffer;
        vsg::ref_ptr<vsg::DescriptorSet> mSet;
        vsg::ref_ptr<vsg::PipelineLayout> mDrawLayout;
        vsg::ref_ptr<Clear> mClear;
        vsg::ref_ptr<vsg::Node> mTest;
        vsg::StateCommands mCoverState;
        PFN_vkCmdBeginConditionalRenderingEXT mBeginCondition = nullptr;
        PFN_vkCmdEndConditionalRenderingEXT mEndCondition = nullptr;
    };
}

#endif
