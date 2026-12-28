#include "attach.hpp"

#include <cassert>

#include <components/animation/attachbone.hpp>
#include <components/animation/bones.hpp>
#include <components/vsgutil/nodepath.hpp>
#include <components/vsgutil/scenechange.hpp>

namespace MWAnim
{
    std::vector<vsg::Node*> attachBonesAndNode(vsg::ref_ptr<vsg::Node> node, vsg::Group& skeleton,
        Anim::Bones& bones, const std::string& bonename)
    {
        assert(!bones.attached);
        vsgUtil::beforeSceneChange("attach part");
        auto bone = bones.search(bonename);
        if (!bone)
            return {};
        // Skins could also go to the root because they have a reference frame of their own. This way their bounds are
        // more accurate.
        auto attachGroup = Anim::getOrAttachBone(&skeleton, bone->path);
        attachGroup->addChild(node);
        auto path = vsgUtil::path<vsg::Node*>(bone->path);
        path.emplace_back(node);
        return path;
    }

    std::vector<vsg::Node*> attachNode(vsg::ref_ptr<vsg::Node> node,
        Anim::Bones& bones, const std::string& bonename)
    {
        assert(bones.attached);
        vsgUtil::beforeSceneChange("attach to bone");
        auto bone = bones.search(bonename);
        if (!bone)
            return {};
        bone->path.back()->subgraphRequiresLocalFrustum = true;
        bone->path.back()->addChild(node);
        auto path = vsgUtil::path<vsg::Node*>(bone->path);
        path.emplace_back(node);
        return path;
    }
}
