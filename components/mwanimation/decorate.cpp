#include "decorate.hpp"

#include <vsg/maths/transform.h>

#include <components/animation/context.hpp>
#include <components/animation/transform.hpp>
#include <components/vsgutil/addchildren.hpp>

#include "light.hpp"

namespace MWAnim
{
    PlaceholderResult decorate(vsg::ref_ptr<vsg::Node>& node, const ESM::Light* light, bool mirror)
    {
        auto result = clonePlaceholdersIfRequired(node);
        vsg::ref_ptr<vsg::Node> model = node; // before it is wrapped
        vsg::vec3 boneOffset;
        const bool hasBoneOffset = node->getValue("boneOffset", boneOffset);
        if (!result.contents.contains(Anim::Contents::Skins) && (hasBoneOffset || mirror))
        {
            auto t = vsg::ref_ptr{ new Anim::Transform };
            t->translation = boneOffset;
            if (hasBoneOffset)
                t->setAttitude(vsg::quat(vsg::radians(-90.f), vsg::vec3(1, 0, 0)));
            if (mirror)
                t->scale = { -1, 1, 1 };
            vsgUtil::addChildren(*t, *node);
            node = t;
        }
        if (light)
        {
            vsg::ref_ptr<vsg::Group> fallback;
            auto attachLight = result.placeholders.attachLight;
            if (!attachLight)
            {
                if (auto group = dynamic_cast<vsg::Group*>(node.get()))
                    fallback = group;
                else
                {
                    fallback = vsg::Group::create();
                    vsgUtil::addChildren(*fallback, *node);
                    node = fallback;
                }
            }
            result.light = addLight(attachLight, fallback, model.get(), *light, result.controllers);
        }
        return result;
    }
}
