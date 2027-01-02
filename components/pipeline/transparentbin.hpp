#ifndef VSGOPENMW_PIPELINE_TRANSPARENTBIN_H
#define VSGOPENMW_PIPELINE_TRANSPARENTBIN_H

#include <vsg/nodes/Bin.h>

namespace Pipeline
{
    // The blended objects of the world.
    //
    // Effects see the depth of the picture. If the soft edges of leaves had a depth, the sky that shines through them
    // would belong to the tree, and an effect that fogs or brightens the land would draw an outline around every leaf.
    // So while effects are active, an object is drawn in two parts. The solid part, which is less than half transparent,
    // writes depth. The soft part doesn't. OpenMW has the same limit, but it uses a second depth buffer.
    class TransparentBin : public vsg::Inherit<vsg::Bin, TransparentBin>
    {
    public:
        using Inherit::Inherit;

        // Needs the pipelines from Graphics::compileSoftParts. Must not be changed while a frame is being recorded.
        bool separateSoftParts = false;

        void traverse(vsg::RecordTraversal& record) const override;
    };
}

#endif
