#ifndef VSGOPENMW_MWRENDER_CUSTOMBONES_H
#define VSGOPENMW_MWRENDER_CUSTOMBONES_H

#include <string>
#include <vector>

#include <vsg/core/ref_ptr.h>

namespace vsg
{
    class Node;
}
namespace VFS
{
    class Manager;
}
namespace MWAnim
{
    struct Context;
}
namespace MWRender
{
    // The files in animations/<name of the model>/, for example animations/xbase_anim/. Mods put more animations
    // (.kf) and more bones (.nif) for a skeleton there.
    std::vector<std::string> findAnimationFiles(
        const std::string& model, const std::string& extension, const VFS::Manager& vfs);

    // True if "use additional anim sources" is on. Sheathed weapons and shields need the bones as well.
    bool useCustomBones();

    // Adds the bones for all these skeletons to a model, like Animation::setObjectRoot in OpenMW. Loaded models are
    // shared, so this returns a changed copy, or the same model if there is nothing to add.
    vsg::ref_ptr<vsg::Node> withCustomBones(vsg::ref_ptr<vsg::Node> model, const std::string& name,
        const std::vector<std::string>& skeletons, const MWAnim::Context& context);
}

#endif
