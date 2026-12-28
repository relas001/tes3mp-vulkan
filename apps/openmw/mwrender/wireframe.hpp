#ifndef OPENMW_MWRENDER_WIREFRAME_H
#define OPENMW_MWRENDER_WIREFRAME_H

namespace vsg
{
    class Node;
    class View;
}
namespace vsgUtil
{
    class CompileContext;
}
namespace Pipeline
{
    class Graphics;
}

namespace MWRender
{
    // Compiles the pipelines of the view again, with lines instead of faces or without. Nothing may be recording.
    bool setWireframe(bool enabled, const vsg::View& view, vsg::Node& scene, const Pipeline::Graphics& graphics,
        const vsgUtil::CompileContext& compileContext);
}

#endif
