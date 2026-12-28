#ifndef VSGOPENMW_PIPELINE_TERRAIN_H
#define VSGOPENMW_PIPELINE_TERRAIN_H

#include <vsg/io/Options.h>
#include <vsg/state/GraphicsPipeline.h>

namespace Pipeline
{
    struct TerrainOptions
    {
        // The number of array textures
        uint32_t diffuseArrays = 1;
        uint32_t normalArrays = 0;
        // The shader looks up where the textures of a layer are. Without it, layer N of the blendmap is layer N of the
        // only array texture.
        bool layerInfo = false;
    };

    vsg::ref_ptr<vsg::BindGraphicsPipeline> terrain(
        const TerrainOptions& options, vsg::ref_ptr<const vsg::Options> shaderOptions);
}

#endif
