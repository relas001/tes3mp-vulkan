#ifndef VSGOPENMW_VSGUTIL_PUBLISHED_H
#define VSGOPENMW_VSGUTIL_PUBLISHED_H

#include <vsg/app/RecordTraversal.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/Switch.h>

namespace vsgUtil
{
    // While a frame is being recorded, the game may already change the scene for the next one. The recording uses a
    // copy of the children taken by publish(), everything else sees the live ones.
    class PublishedSwitch : public vsg::Inherit<vsg::Switch, PublishedSwitch>
    {
    public:
        // Call it from the main thread while nothing is being recorded
        void publish()
        {
            if (mPublished.size() == children.size())
            {
                bool same = true;
                for (size_t i = 0; same && i < children.size(); ++i)
                    same = mPublished[i].mask == children[i].mask && mPublished[i].node == children[i].node;
                if (same)
                    return;
            }
            mPublished = children;
            ++mPublishedVersion;
        }

        // What the recording sees
        const Children& published() const { return mPublished; }

        // Goes up when the published children change
        uint64_t publishedVersion() const { return mPublishedVersion; }

        // Has to override accept and not traverse, RecordTraversal visits the children of a vsg::Switch itself
        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override
        {
            for (const auto& child : mPublished)
            {
                if ((visitor.traversalMask & (visitor.overrideMask | child.mask)) != vsg::MASK_OFF)
                    child.node->accept(visitor);
            }
        }

    private:
        Children mPublished;
        uint64_t mPublishedVersion = 0;
    };

    // The same for a group
    class PublishedGroup : public vsg::Inherit<vsg::Group, PublishedGroup>
    {
    public:
        void publish()
        {
            if (mPublished != children)
                mPublished = children;
        }

        // What the recording sees
        const Children& published() const { return mPublished; }

        using Inherit::traverse;
        void traverse(vsg::RecordTraversal& visitor) const override
        {
            for (const auto& child : mPublished)
                child->accept(visitor);
        }

    private:
        Children mPublished;
    };

    inline void publish(vsg::Node* node)
    {
        if (auto group = dynamic_cast<PublishedGroup*>(node))
            group->publish();
        else if (auto sw = dynamic_cast<PublishedSwitch*>(node))
            sw->publish();
    }
}

#endif
