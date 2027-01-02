#ifndef VSGOPENMW_MWANIMATION_TRANSPARENTSTATEGROUP_H
#define VSGOPENMW_MWANIMATION_TRANSPARENTSTATEGROUP_H

#include <optional>

#include <vsg/app/RecordTraversal.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/vk/State.h>

#include <components/pipeline/transparentbin.hpp>
#include <components/vsgutil/nestedbin.hpp>
#include <components/vsgutil/projection.hpp>
#include <components/vsgutil/transparentrecording.hpp>

namespace MWAnim
{
    // The state of an object that can become transparent. With a bin set, the object is not drawn in place but sorted into
    // that bin of the view, together with everything else that is transparent, and the pipelines switch to their blended
    // variants (see vsgUtil::TransparentRecording).
    // The first person view is drawn after the bins of the world, so there it is drawn in place.
    // The bin must not be changed while a frame is being recorded.
    class TransparentStateGroup : public vsg::Inherit<vsg::StateGroup, TransparentStateGroup>
    {
    public:
        TransparentStateGroup()
            : mRecorder(Recorder::create(this))
        {
        }

        int32_t bin = -1;

        // It is sorted by this height above its origin
        double middle = 0.0;

        // More than half transparent. The effects must not see it, or fog would draw the outline of somebody invisible.
        bool seeThrough = false;

        void accept(vsg::RecordTraversal& record) const override
        {
            if (bin < 0)
            {
                record.apply(static_cast<const vsg::StateGroup&>(*this));
                return;
            }
            if (!vsgUtil::insideProjectionBin())
            {
                const int32_t slot = bin - record.minimumBinNumber;
                if (slot >= 0 && slot < static_cast<int32_t>(record.bins.size()) && record.bins[slot])
                {
                    // A spell effect around the actor has the same middle. It has to be drawn first, or the actor hides
                    // the half that is behind.
                    constexpr double radius = 16.0;
                    const auto& modelview = record.getState()->modelviewMatrixStack.top();
                    record.addToBin(bin, -(modelview[2][2] * middle + modelview[3][2]) - radius, mRecorder.get());
                    return;
                }
            }
            recordTransparent(record);
        }

    private:
        void recordTransparent(vsg::RecordTraversal& record) const
        {
            auto state = record.getState();
            vsgUtil::TransparentRecording transparent(*state);
            state->push(stateCommands.begin(), stateCommands.end());
            traverse(record);
            state->pop(stateCommands.begin(), stateCommands.end());
        }

        // What is added to the bin
        class Recorder : public vsg::Inherit<vsg::Node, Recorder>
        {
        public:
            explicit Recorder(const TransparentStateGroup* in_group)
                : group(in_group)
            {
            }
            const TransparentStateGroup* const group;
            void accept(vsg::RecordTraversal& record) const override
            {
                const auto* outer = dynamic_cast<const Pipeline::TransparentBin*>(
                    record.bins[group->bin - record.minimumBinNumber].get());
                std::optional<vsgUtil::SoftPartRecording> withoutDepth;
                if (group->seeThrough && outer && outer->separateSoftParts)
                    withoutDepth.emplace(*record.getState());
                vsgUtil::NestedBin nested(record, group->bin);
                group->recordTransparent(record);
            }
        };
        vsg::ref_ptr<Recorder> mRecorder;
    };
}

#endif
