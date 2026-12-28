#ifndef VSGOPENMW_VSGUTIL_NIGHTDAYSWITCH_H
#define VSGOPENMW_VSGUTIL_NIGHTDAYSWITCH_H

#include <atomic>
#include <cstdint>

#include <vsg/app/RecordTraversal.h>
#include <vsg/nodes/Switch.h>

namespace vsgUtil
{
    // NiSwitchNode named "NightDaySwitch", used for lit windows: child 0 is the default, 1 is for a night outside,
    // 2 for a day inside. The mode is set by the main thread before a frame is recorded.
    // This has to override accept, because RecordTraversal visits the children of a vsg::Switch itself.
    class NightDaySwitch : public vsg::Inherit<vsg::Switch, NightDaySwitch>
    {
    public:
        static inline std::atomic<uint32_t> sMode{ 0 };

        NightDaySwitch() = default;
        NightDaySwitch(const NightDaySwitch& rhs, const vsg::CopyOp& copyop = {})
            : Inherit(rhs, copyop)
        {
        }
        vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& copyop = {}) const override
        {
            return NightDaySwitch::create(*this, copyop);
        }

        size_t activeChild() const
        {
            const uint32_t mode = sMode.load(std::memory_order_relaxed);
            return mode < children.size() ? mode : 0;
        }

        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override
        {
            if (children.empty() || visitor.traversalMask == vsg::MASK_OFF)
                return;
            if (const auto& node = children[activeChild()].node)
                node->accept(visitor);
        }
    };
}

#endif
