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
        if (animation->hasSources())
            mModelControllers.update(animation->time(), dt);
        mUpdate.update(animation->time(), dt);
    }

    bool ObjectAnimation::isControlled(const vsg::Object& node) const
    {
        for (const auto* update : { &mModelControllers, &mUpdate })
            for (const auto& [controller, target] : update->controllers)
                if (target == &node)
                    return true;
        return Object::isControlled(node);
    }
}
