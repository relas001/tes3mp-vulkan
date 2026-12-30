#ifndef VSGOPENMW_VSGUTIL_NESTEDBIN_H
#define VSGOPENMW_VSGUTIL_NESTEDBIN_H

#include <cstdint>

#include <vsg/app/RecordTraversal.h>
#include <vsg/nodes/Bin.h>
#include <vsg/vk/State.h>

namespace vsgUtil
{
    // Nothing can be added to a bin while its content is being drawn. For something that is drawn by a bin and has
    // transparent parts itself, this puts another bin in its place. The parts are drawn when this object goes away.
    class NestedBin
    {
    public:
        NestedBin(vsg::RecordTraversal& record, int32_t binNumber)
            : mRecord(record)
            , mSlot(record.bins[binNumber - record.minimumBinNumber])
            , mOuter(mSlot)
            , mInner(vsg::Bin::create(binNumber, vsg::Bin::DESCENDING))
        {
            mSlot = mInner;
        }
        ~NestedBin()
        {
            mSlot = mOuter;
            // A bin leaves its matrices on the stack
            auto& modelview = mRecord.getState()->modelviewMatrixStack;
            const size_t depth = modelview.matrixStack.size();
            mInner->traverse(mRecord);
            while (modelview.matrixStack.size() > depth)
                modelview.pop();
        }
        NestedBin(const NestedBin&) = delete;
        NestedBin& operator=(const NestedBin&) = delete;

    private:
        vsg::RecordTraversal& mRecord;
        vsg::ref_ptr<vsg::Bin>& mSlot;
        vsg::ref_ptr<vsg::Bin> mOuter;
        vsg::ref_ptr<vsg::Bin> mInner;
    };
}

#endif
