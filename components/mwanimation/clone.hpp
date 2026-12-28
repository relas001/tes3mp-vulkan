#ifndef VSGOPENMW_MWANIMATION_CLONE_H
#define VSGOPENMW_MWANIMATION_CLONE_H

#include <string>

#include <vsg/core/ref_ptr.h>

#include <components/animation/animation.hpp>
#include <components/animation/contents.hpp>

namespace vsg
{
    class Node;
    class Group;
    class Descriptor;
}
namespace Anim
{
    class Transform;
}
namespace View
{
    class PointLight;
}
namespace MWAnim
{
    struct Placeholders
    {
        vsg::Group* attachLight{};
        Anim::Transform* attachAmmo{};
    };

    struct CloneResult : public Anim::Animation
    {
        Anim::Contents contents;
    };
    struct PlaceholderResult : public CloneResult
    {
        Placeholders placeholders;
        View::PointLight* light{}; // see decorate
    };

    /*
     * Implements clone callbacks.
     */
    CloneResult cloneIfRequired(vsg::ref_ptr<vsg::Node>& node);
    // Clones all nodes even if the model has no controllers of its own, so that it can be animated from a .kf file.
    // "always" does the same for clonePlaceholdersIfRequired.
    CloneResult cloneAll(vsg::ref_ptr<vsg::Node>& node);
    PlaceholderResult clonePlaceholdersIfRequired(vsg::ref_ptr<vsg::Node>& node, bool always = false);
    CloneResult cloneIfRequired(vsg::ref_ptr<vsg::Node>& node, const std::string& removeNodesStartingWith);
    CloneResult cloneAndReplace(vsg::ref_ptr<vsg::Node>& node, vsg::ref_ptr<vsg::Descriptor> texture = {},
        bool overrideAllTextures = true, const std::vector<vsg::ref_ptr<vsg::Node>>& replaceDummyNodesWith = {});
}

#endif
