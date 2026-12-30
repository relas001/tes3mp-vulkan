#ifndef VSGOPENMW_PIPELINE_WORLDPIPELINES_H
#define VSGOPENMW_PIPELINE_WORLDPIPELINES_H

#include <cstdint>
#include <vector>

#include <vsg/state/GraphicsPipeline.h>

namespace Pipeline
{
    // Every pipeline that draws a part of the world is created here. They are compiled together with the objects that use
    // them, but some settings change all of them while the game is running, and none may be missed.
    vsg::ref_ptr<vsg::GraphicsPipeline> createWorldPipeline(vsg::ref_ptr<vsg::PipelineLayout> layout,
        const vsg::ShaderStages& shaders, const vsg::GraphicsPipelineStates& states);

    // The ones that are still in use. Can be called from any thread.
    std::vector<vsg::ref_ptr<vsg::GraphicsPipeline>> worldPipelines();

    // Makes the pipelines of a view fit a pass with a second image, which gets the normals of the world for the effects.
    // Only the pipelines with this constant write normals, see lib/view/normals.glsl. The others leave the image alone.
    // Needs the independentBlend feature.
    constexpr uint32_t sWriteNormalsConstant = 25;
    vsg::ref_ptr<vsg::GraphicsPipelineState> createNormalsState();
}

#endif
