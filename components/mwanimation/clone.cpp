#include "clone.hpp"

#include <sstream>

#include <vsg/core/Value.h>
#include <vsg/state/BindDescriptorSet.h>

#include <components/animation/clone.hpp>
#include <components/animation/meta.hpp>
#include <components/animation/transform.hpp>
#include <components/misc/stringops.hpp>
#include <components/vsgutil/name.hpp>

namespace
{
    inline vsg::ref_ptr<vsg::Node> getPlaceholders(const vsg::Node& n, MWAnim::Placeholders& placeholders)
    {
        if (!n.getAuxiliary())
            return {};

        const auto& name = vsgUtil::getName(n);
        if (Misc::StringUtils::ciEqual(name, "AttachLight"))
        {
            auto transform = static_cast<const Anim::Transform*>(&n);
            auto ret = vsg::ref_ptr{ new Anim::Transform(*transform) };
            placeholders.attachLight = ret.get();
            return ret;
        }
        return {};
    }

    // Called after the node was cloned and starts from the descriptors of the clone. The set may also contain a particle
    // buffer, which must not be the one of the original.
    // Without overrideAll only the sets marked by the NIF loader are changed.
    vsg::ref_ptr<vsg::Node> overrideTexture(
        const vsg::Node& n, const vsg::Node* clone, vsg::ref_ptr<vsg::Descriptor> texture, bool overrideAll)
    {
        if (auto* bds = dynamic_cast<const vsg::BindDescriptorSet*>(&n))
        {
            if (bds->pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS)
                return {};
            bool overrideFx = false;
            if (!overrideAll && !(bds->getValue("overrideFx", overrideFx) && overrideFx))
                return {};
            if (auto* clonedBds = dynamic_cast<const vsg::BindDescriptorSet*>(clone))
                bds = clonedBds;
            auto set = bds->descriptorSet;
            for (size_t i = 0; i < set->descriptors.size(); ++i)
            {
                auto& descriptor = set->descriptors[i];
                if (descriptor->dstBinding == texture->dstBinding)
                {
                    auto newDescriptors = set->descriptors;
                    newDescriptors[i] = texture;
                    return vsg::BindDescriptorSet::create(
                        bds->pipelineBindPoint, bds->layout, bds->firstSet, newDescriptors);
                }
            }
        }
        return {};
    }
}

namespace MWAnim
{
    PlaceholderResult clonePlaceholdersIfRequired(vsg::ref_ptr<vsg::Node>& node, bool always)
    {
        PlaceholderResult ret;
        ret.contents = Anim::Meta::getContents(*node);
        if (always || ret.contents.contains(Anim::Contents::Controllers | Anim::Contents::Placeholders))
        {
            Anim::CloneCallback callback = [&ret](auto& o) -> auto
            {
                return getPlaceholders(o, ret.placeholders);
            };
            // Look for the arrow bone among the clones, because it may be animated together with the bowstring
            Anim::PostCloneCallback postCallback
                = [&ret](const vsg::Node& original, const vsg::Node* clone) -> vsg::ref_ptr<vsg::Node>
            {
                if (clone && original.getAuxiliary()
                    && Misc::StringUtils::ciEqual(vsgUtil::getName(original), "ArrowBone"))
                {
                    if (auto transform = dynamic_cast<const Anim::Transform*>(clone))
                        ret.placeholders.attachAmmo = const_cast<Anim::Transform*>(transform);
                }
                return {};
            };
            static_cast<Anim::Animation&>(ret) = Anim::cloneIfRequired(node, callback, postCallback);
        }
        return ret;
    }

    CloneResult cloneIfRequired(vsg::ref_ptr<vsg::Node>& node)
    {
        CloneResult ret{ .contents = Anim::Meta::getContents(*node) };
        if (ret.contents.contains(Anim::Contents::Controllers))
            static_cast<Anim::Animation&>(ret) = Anim::cloneIfRequired(node);
        return ret;
    }

    CloneResult cloneAll(vsg::ref_ptr<vsg::Node>& node)
    {
        CloneResult ret{ .contents = Anim::Meta::getContents(*node) };
        static_cast<Anim::Animation&>(ret) = Anim::cloneIfRequired(node);
        return ret;
    }

    CloneResult cloneIfRequired(vsg::ref_ptr<vsg::Node>& node, const std::string& nodeToRemove)
    {
        auto callback = [&nodeToRemove](const vsg::Node& n) -> vsg::ref_ptr<vsg::Node> {
            if (Misc::StringUtils::ciCompareLen(vsgUtil::getName(n), nodeToRemove, nodeToRemove.size()) == 0)
                return vsg::Node::create();
            return {};
        };
        CloneResult ret{ .contents = Anim::Meta::getContents(*node) };
        static_cast<Anim::Animation&>(ret) = Anim::cloneIfRequired(node, callback);
        return ret;
    }

    CloneResult cloneAndReplace(vsg::ref_ptr<vsg::Node>& node, vsg::ref_ptr<vsg::Descriptor> texture, bool overrideAll,
        const std::vector<vsg::ref_ptr<vsg::Node>>& replaceDummyNodesWith)
    {
        CloneResult ret{ .contents = Anim::Meta::getContents(*node) };
        auto callback = [&](const vsg::Node& n) -> vsg::ref_ptr<vsg::Node> {
            auto& name = vsgUtil::getName(n);
            const std::string dummy = "Dummy";
            if (Misc::StringUtils::ciCompareLen(name, dummy, dummy.size()) == 0 && dynamic_cast<const vsg::Group*>(&n))
            {
                std::stringstream stream;
                int id = 0;
                stream << name.substr(dummy.size(), 2);
                stream >> id;
                if (id >= 0 && id < static_cast<int>(replaceDummyNodesWith.size()))
                {
                    auto& r = replaceDummyNodesWith[id];
                    ret.contents.contents |= Anim::Meta::getContents(*r).contents;
                    return r;
                }
            }
            return {};
        };
        Anim::PostCloneCallback postCallback;
        if (texture)
            postCallback = [&](const vsg::Node& n, const vsg::Node* clone) -> vsg::ref_ptr<vsg::Node> {
                return overrideTexture(n, clone, texture, overrideAll);
            };
        static_cast<Anim::Animation&>(ret) = Anim::cloneIfRequired(node, callback, postCallback);
        return ret;
    }
}
