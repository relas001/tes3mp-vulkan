#ifndef VSGOPENMW_RENDER_OCCLUSION_H
#define VSGOPENMW_RENDER_OCCLUSION_H

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

#include <vsg/maths/box.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/BufferInfo.h>
#include <vsg/state/GraphicsPipeline.h>

#include <components/vsgutil/cullnode.hpp>

namespace vsg
{
    class Options;
}

namespace Render
{
    // A part of the world that isn't drawn while something else hides it, see OcclusionTest. Without a test it is a cull
    // group like the others. What is in the bins of the view doesn't count, it is always drawn.
    class OcclusionGroup : public vsg::Inherit<vsgUtil::ScopedCullGroup, OcclusionGroup>
    {
    public:
        // boxes: they contain everything in the group, in world space. Without boxes it is always drawn.
        // indexCount: how much there is to draw
        OcclusionGroup(const vsg::dsphere& bound, std::vector<vsg::dbox> boxes, uint32_t indexCount);
        ~OcclusionGroup();

        // The state of the groups around this one. It is only used if the group is drawn later than the others.
        vsg::StateCommands stateCommands;

        const std::vector<vsg::dbox> boxes;
        const uint32_t indexCount;
        const uint32_t slot; // no other group has this number at the same time
        const uint32_t id; // never used again

        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    // The parts of a scene that can hide each other. All OcclusionGroups are somewhere below one of these.
    class OcclusionScene : public vsg::Inherit<vsg::Switch, OcclusionScene>
    {
    public:
        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    // Joins the boxes of many small things that are close to each other
    class BoxGrid
    {
    public:
        explicit BoxGrid(double cellSize)
            : mCellSize(cellSize)
        {
        }
        void add(const vsg::dbox& box);
        std::vector<vsg::dbox> boxes() const;

    private:
        double mCellSize;
        std::map<std::tuple<int, int, int>, vsg::dbox> mCells;
    };

    // Leaves out the parts of the world that are hidden by others. The graphics card decides it while it draws the frame,
    // so the picture is always the same as without the test:
    // 1. The groups that were visible in the last frames are drawn as usual.
    // 2. The boxes of all other groups are compared with the depth of the first ones. They don't change the picture, but
    //    a fragment shader marks the groups that have a visible box.
    // 3. The render pass is interrupted, see SplitRenderGraph::interrupt(). After that the graphics card may read the
    //    marks.
    // 4. The other groups are recorded, but the graphics card skips those without a mark.
    //
    // The processor also reads the marks, a few frames later. This only decides which groups come first. The boxes of the
    // visible groups are tested from time to time to find out when they are hidden.
    //
    // Each view has its own test, which belongs to the graph and to the thread that records it.
    class OcclusionTest
    {
    public:
        // Whether the graphics card has everything for it. Set before the device is created.
        static bool sSupported;
        // The setting
        static std::atomic<bool> sEnabled;

        static vsg::ref_ptr<vsg::BindGraphicsPipeline> createPipeline(vsg::ref_ptr<const vsg::Options> shaderOptions);

        // condition: may be null. A number that is 0 while the draw calls of the view are skipped, see Condition. Nothing
        // is tested then.
        OcclusionTest(vsg::Device* device, vsg::ref_ptr<vsg::BindGraphicsPipeline> pipeline,
            vsg::ref_ptr<const vsg::BufferInfo> condition = {});
        ~OcclusionTest();

        // Has to be compiled before the first frame
        vsg::ref_ptr<vsg::Node> boxes() const { return mBoxes; }

        // Called for each frame before the render pass begins. Returns true if the pass is going to be interrupted.
        bool prepare(vsg::CommandBuffer& commands);

        // For the scene
        void start(const vsg::State& state);
        bool postpone(const OcclusionGroup& group);
        void finish(vsg::RecordTraversal& visitor);

    private:
        class DrawBoxes;

        // VSG waits for the frame before the last two, so the fourth part of a buffer is never in use
        static constexpr uint32_t sFrames = 4;

        // The input of the vertex shader
        struct Box
        {
            vsg::vec3 min; // relative to the eye
            uint32_t mark;
            vsg::vec3 max;
            uint32_t unused;
        };

        struct Tested
        {
            uint32_t slot;
            uint32_t id;
        };

        // What is known about the group that has this slot
        struct Known
        {
            uint32_t id = 0;
            bool hidden = false;
        };

        struct Postponed
        {
            const OcclusionGroup* group;
            uint32_t mark;
        };

        bool isSkipped(uint32_t frame) const;
        void readMarks(uint32_t frame);
        bool addBoxes(const OcclusionGroup& group);

        vsg::ref_ptr<vsg::Buffer> mMarks; // one number per tested group, all of them are 0 before a test
        vsg::ref_ptr<const vsg::BufferInfo> mCondition;
        vsg::ref_ptr<vsg::Buffer> mReadBuffer; // copies of the marks and of the condition for the processor
        const uint32_t* mReadMemory = nullptr;
        vsg::ref_ptr<vsg::Buffer> mBoxBuffer;
        Box* mBoxMemory = nullptr;
        vsg::ref_ptr<vsg::StateGroup> mBoxes;
        vsg::ref_ptr<DrawBoxes> mDrawBoxes;

        uint32_t mFrame = 0;
        bool mCleared = false;
        bool mTesting = false; // in this frame
        bool mPostponing = false; // in this frame, the render pass is interrupted for it
        uint32_t mHiddenIndices = 0; // of the groups in the view
        std::vector<Known> mKnown; // for each slot
        std::vector<Tested> mTested; // for each mark
        std::array<std::vector<Tested>, sFrames> mCopied; // for each copy of the marks
        std::vector<Postponed> mPostponed;
        vsg::dmat4 mEyeMatrix; // from positions relative to the eye to view space
        vsg::dvec3 mEye;
    };
}

#endif
