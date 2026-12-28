#ifndef VSGOPENMW_ANIMATION_PUBLISHPOSE_H
#define VSGOPENMW_ANIMATION_PUBLISHPOSE_H

#include <vsg/commands/Command.h>
#include <vsg/core/Visitor.h>
#include <vsg/nodes/Node.h>
#include <vsg/nodes/StateGroup.h>

#include "transform.hpp"

namespace Anim
{
    // Stores the current pose of all transforms below a node for the frame that will be recorded next. This is
    // necessary for everything that moves, because the world is updated while the previous frame is still being
    // recorded.
    class PublishRecordPose : public vsg::Visitor
    {
    public:
        uint64_t frame = 0;
        void apply(vsg::Node& node) override { node.traverse(*this); }
        void apply(vsg::Transform& transform) override
        {
            if (auto* node = transform.cast<Transform>())
                node->publishRecordMatrix(frame);
            transform.traverse(*this);
        }
        // There are no transforms below state and draw commands
        void apply(vsg::StateGroup& group) override
        {
            for (auto& child : group.children)
                child->accept(*this);
        }
        void apply(vsg::Command&) override {}
    };

    // The number of the next recorded frame, RenderManager::onFrame increases it
    inline uint64_t nextRecordFrame()
    {
        return sRecordFrame.load(std::memory_order_relaxed) + 1;
    }

    inline void publishRecordPose(vsg::Node& node, uint64_t frame)
    {
        PublishRecordPose visitor;
        visitor.frame = frame;
        node.accept(visitor);
    }
}

#endif
