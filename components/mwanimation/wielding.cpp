#include "wielding.hpp"

#include <vsg/nodes/Switch.h>

#include <components/animation/context.hpp>
#include <components/animation/transform.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/nodepath.hpp>
#include <components/vsgutil/scenechange.hpp>
#include <components/vsgutil/traverse.hpp>

#include "attach.hpp"
#include "context.hpp"
#include "play.hpp"

namespace
{
    class GetTransformPath : public vsgUtil::SearchPath<const Anim::Transform*>, public vsgUtil::TConstTraverse<vsg::Node>
    {
    public:
        vsg::Node* needle{};
        using vsg::ConstVisitor::apply;
        void apply(const vsg::Transform& transform) override
        {
            accumulateCastAndTraverse(transform, *this);
        }
        void apply(const vsg::Switch& sw) override
        {
            if (&sw == needle)
                foundPath = path;
            else
                traverseNode(sw, *this);
        }
    };
}

namespace MWAnim
{
    Wielding::Wielding(const Context& ctx)
        : Actor(ctx)
    {
        for (auto& sw : mSwitches)
        {
            sw = vsg::Switch::create();
            sw->children = { { vsg::MASK_OFF, vsg::Node::create() } };
        }
    }

    Wielding::~Wielding() {}

    void Wielding::show(Wield w, bool visible)
    {
        // Called in every frame, only wait for the recording if something changes
        if (isShown(w) == visible)
            return;
        vsgUtil::beforeSceneChange("weapon shown");
        mSwitches[static_cast<int>(w)]->setAllChildren(visible);
    }

    bool Wielding::isShown(Wield w) const
    {
        return mSwitches[static_cast<int>(w)]->children[0].mask != vsg::MASK_OFF;
    }

    std::vector<const Anim::Transform*> Wielding::getWieldWorldTransform(Wield w) const
    {
        const_cast<Wielding*>(this)->applyPose();
        GetTransformPath visitor;
        visitor.needle = mSwitches[static_cast<int>(w)];
        mTransform->accept(visitor);
        return visitor.foundPath;
    }

    void Wielding::addSwitch(vsg::ref_ptr<vsg::Node>& node, Wield w)
    {
        auto& sw = mSwitches[static_cast<int>(w)];
        vsgUtil::beforeSceneChange("weapon model");
        // Don't delete the old model at once, the GPU may still be drawing it
        if (auto old = sw->children[0].node)
            mContext.compileContext->detach(old);
        sw->children = { { sw->children[0].mask, node } };
        node = sw;
    }

    std::vector<vsg::Node*> Wielding::attachAmmo(
        vsg::ref_ptr<vsg::Node> node, Anim::Animation& controllers, const std::string& bonename)
    {
        auto& bones = animation->bones;
        addSwitch(node, Wield::Ammo);
        std::vector<vsg::Node*> path;
        if (bones.search(bonename))
            path = bones.attached ? attachNode(node, bones, bonename)
                                  : attachBonesAndNode(node, *skeletonParent(), bones, bonename);
        else if (mAttachAmmo)
        {
            mAttachAmmo->subgraphRequiresLocalFrustum = true;
            mAttachAmmo->addChild(node);
        }
        else
            return path;

        Anim::Context ctx{ { transform() }, {}, &bones, &mContext.mask };
        for (auto* transform : getWieldWorldTransform(Wield::Ammo))
            if (transform != mTransform.get())
                ctx.attachmentPath.push_back(const_cast<Anim::Transform*>(transform));
        ctx.attachmentPath.push_back(node);
        const int offset = autoPlay.maxPhaseGroup();
        controllers.link(ctx, [this, offset](const Anim::Controller* ctrl, vsg::Object* o) {
            if (ctrl->hints.autoPlay)
                autoPlay.add(ctrl, o, offset);
            else
                mStaticControllers.add(ctrl, o);
        });
        return path;
    }

    void Wielding::update(float dt)
    {
        mWeaponControllers.update(weaponAnimationTime, dt);
        mStaticControllers.update(0.f, dt);
        Actor::update(dt);
    }
}
