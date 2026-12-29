#ifndef OPENMW_MWRENDER_STATICBATCHES_H
#define OPENMW_MWRENDER_STATICBATCHES_H

#include <memory>

#include <components/vsgutil/published.hpp>

namespace vsg
{
    class Device;
    class RenderGraph;
    class StateGroup;
    class View;
}

namespace vsgUtil
{
    class CullScope;
}

namespace MWRender::StaticBatches
{
    // Draws the objects of the cells from flat lists instead of walking through their nodes every frame. Each mesh has
    // its matrix and bounding sphere in world space, and neighbouring objects form a chunk. The meshes of a chunk are
    // sorted by pipeline, textures and geometry, so there is less to bind.
    //
    // Culling and matrices are the same as with the nodes. Lights, particles, animated and transparent parts are not in
    // the lists, they are recorded as usual.
    //
    // The chunks of the main view are recorded by a few threads into secondary command buffers. That needs
    // VK_EXT_nested_command_buffer, without it these threads only do the culling.
    struct CellBatch;

    // The objects of a cell
    class Cell : public vsg::Inherit<vsgUtil::PublishedSwitch, Cell>
    {
    public:
        std::shared_ptr<CellBatch> batch;

        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    // All loaded cells, the children have to be of the type Cell
    class Cells : public vsg::Inherit<vsgUtil::PublishedSwitch, Cells>
    {
    public:
        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    // Only the chunks, for the main view. This way they can be drawn before the ground, which they hide a lot of. Cells
    // leaves them out then.
    class Chunks : public vsg::Inherit<vsg::Node, Chunks>
    {
    public:
        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    // These four belong to the main thread, and only while nothing is being recorded.
    // beginUpdate() comes first. The threads don't use the lists any more after that.
    void beginUpdate();
    // The object has moved, or something was attached to it
    void objectChanged(const vsg::Node& root);
    // Brings the lists up to date with the published children of the cell. New objects are recorded as usual until
    // everything is compiled.
    void update(Cell& cell, bool compiled);
    // The cell is gone. Its lists are cleared by the next beginUpdate(), because a frame may still be using them.
    void retire(const Cell& cell);

    struct MainView
    {
        vsg::Device* device = nullptr;
        int queueFamily = -1;
        const vsg::View* view = nullptr;
        const vsg::RecordTraversal* traversal = nullptr;
        const vsgUtil::CullScope* culling = nullptr;
        const vsg::StateGroup* state = nullptr; // binds the descriptor sets of the view and the object
        const Cells* cells = nullptr;
        vsg::RenderGraph* graph = nullptr;
    };
    void setMainView(const MainView& mainView);

    // Lets the threads begin with the chunks of the main view. Called by the main thread as soon as the command
    // buffers of the frame may be used.
    void start();

    // Whether nested command buffers are available. Has to be called before setMainView().
    void setNestedSupported(bool supported);

    // Has to be called before the device is destroyed
    void release();
}

#endif
