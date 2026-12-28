#include "objectanim.hpp"

#include "play.hpp"

namespace MWAnim
{
    ObjectAnimation::ObjectAnimation(const Context& mwctx)
        : Object(mwctx)
    {
    }

    void ObjectAnimation::update(float dt)
    {
        autoPlay.update(dt);
        mUpdate.update(animation->time());
    }

    bool ObjectAnimation::isControlled(const vsg::Object& node) const
    {
        for (const auto& [controller, target] : mUpdate.controllers)
            if (target == &node)
                return true;
        return Object::isControlled(node);
    }
}
