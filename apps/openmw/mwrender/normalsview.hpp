#ifndef OPENMW_MWRENDER_NORMALSVIEW_H
#define OPENMW_MWRENDER_NORMALSVIEW_H

#include <vsg/app/View.h>

namespace vsg
{
    class Framebuffer;
}

namespace vsgUtil
{
    class CompileContext;
}

namespace MWRender
{
    // Some effects read the normals of the world, which are drawn into a second image of the pass then. Pipelines only fit
    // the kind of pass they are compiled for, so the world needs a second set of them. VSG tells the sets apart by the ID of
    // the view: the view of the world gets another ID, while the water, the local map and the character preview go on with
    // the usual one.
    // Both functions need an idle device. Neither a frame may be recorded nor another thread may compile meanwhile.
    class NormalsView
    {
    public:
        NormalsView(vsg::ref_ptr<vsg::View> world, vsg::ref_ptr<vsgUtil::CompileContext> compileContext);
        ~NormalsView();

        // framebuffer already has the second image. Returns false if the pipelines can't be compiled, then nothing changes.
        bool enable(vsg::Framebuffer& framebuffer);
        void disable();

        // Stands for the second set in the compile context, it is never drawn
        const vsg::View& view() const { return *mView; }

    private:
        vsg::ref_ptr<vsg::View> mWorld;
        vsg::ref_ptr<vsg::View> mView;
        vsg::ref_ptr<vsgUtil::CompileContext> mCompileContext;
        bool mAdded = false;
    };
}

#endif
