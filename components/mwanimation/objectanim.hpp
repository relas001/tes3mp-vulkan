#ifndef VSGOPENMW_MWANIMATION_OBJECTANIM_H
#define VSGOPENMW_MWANIMATION_OBJECTANIM_H

#include "object.hpp"

namespace MWAnim
{
    /*
     * Contains bone animation scene graph.
     */
    class ObjectAnimation : public Object
    {
    public:
        ObjectAnimation(const Context& ctx);
        void update(float dt) override;
        bool isControlled(const vsg::Object& node) const override;

        inline void addController(const Anim::Controller* ctrl, vsg::Object* target)
        {
            if (ctrl->hints.autoPlay)
                autoPlay.add(ctrl, target);
            else if (ctrl->hints.needsTime)
                mModelControllers.add(ctrl, target);
            else
                mUpdate.add(ctrl, target);
        }

    protected:
        Anim::Update mModelControllers; // only used if there is an animation file
        Anim::Update mUpdate;
    };
}

#endif
