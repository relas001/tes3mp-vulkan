#include "objects.hpp"

#include <algorithm>

#include <components/mwanimation/effect.hpp>
#include <components/mwanimation/effects.hpp>
#include <components/mwanimation/object.hpp>
#include <components/mwanimation/play.hpp>

#include <components/debug/debuglog.hpp>
#include <components/esm/loadcont.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/windowmanager.hpp"
#include "../mwbase/world.hpp"

#include "character.hpp"
#include "movement.hpp"

namespace MWMechanics
{

Objects::Objects()
{
}

Objects::~Objects()
{
  for(auto& object : mObjects)
  {
    delete object.second;
    object.second = nullptr;
  }
}

void Objects::activate(PtrControllerMap::value_type& object)
{
    const auto position = std::lower_bound(mActive.begin(), mActive.end(), object.first,
        [](const PtrControllerMap::value_type* active, const MWWorld::Ptr& ptr) { return active->first < ptr; });
    if (position == mActive.end() || *position != &object)
        mActive.insert(position, &object);
}

void Objects::forget(const PtrControllerMap::value_type& object)
{
    const auto position = std::find(mActive.begin(), mActive.end(), &object);
    if (position != mActive.end())
        mActive.erase(position);
}

void Objects::addObject(const MWWorld::Ptr& ptr)
{
    removeObject(ptr);

    MWAnim::Object *anim = MWBase::Environment::get().getWorld()->getAnimation(ptr);
    // Models without animation have no player
    if (anim && anim->animation)
        activate(*mObjects.insert(std::make_pair(ptr, new CharacterController(ptr, anim))).first);
}

void Objects::removeObject(const MWWorld::Ptr& ptr)
{
    PtrControllerMap::iterator iter = mObjects.find(ptr);
    if(iter != mObjects.end())
    {
        forget(*iter);
        delete iter->second;
        mObjects.erase(iter);
    }
}

void Objects::updateObject(const MWWorld::Ptr &old, const MWWorld::Ptr &ptr)
{
    PtrControllerMap::iterator iter = mObjects.find(old);
    if(iter != mObjects.end())
    {
        CharacterController *ctrl = iter->second;
        forget(*iter);
        mObjects.erase(iter);

        ctrl->updatePtr(ptr);
        activate(*mObjects.insert(std::make_pair(ptr, ctrl)).first);
    }
}

void Objects::dropObjects (const MWWorld::CellStore *cellStore)
{
    PtrControllerMap::iterator iter = mObjects.begin();
    while(iter != mObjects.end())
    {
        if(iter->first.getCell()==cellStore)
        {
            forget(*iter);
            delete iter->second;
            mObjects.erase(iter++);
        }
        else
            ++iter;
    }
}

void Objects::update(float duration, bool paused)
{
    if(!paused)
    {
        // Effects are added to the model, so they have to be searched for
        if (mEffectsAdded != MWAnim::Effects::sAddedCount)
        {
            mEffectsAdded = MWAnim::Effects::sAddedCount;
            for (auto& object : mObjects)
            {
                if (!object.second->isIdle())
                    activate(object);
            }
        }

        std::vector<PtrControllerMap::value_type*> active;
        active.swap(mActive);
        for (auto* object : active)
        {
            object->second->update(duration);
            if (!object->second->isIdle())
                activate(*object);
        }
    }
    else
    {
        // We still should play container opening animation in the Container GUI mode.
        MWGui::GuiMode mode = MWBase::Environment::get().getWindowManager()->getMode();
        if(mode != MWGui::GM_Container)
            return;

        for(auto& object : mObjects)
        {
            if (object.first.getTypeName() != typeid(ESM::Container).name())
                continue;

            if (object.second->isAnimPlaying("containeropen"))
            {
                object.second->update(duration);
                MWBase::Environment::get().getWorld()->updateAnimatedCollisionShape(object.first);
            }
        }
    }
}

bool Objects::onOpen(const MWWorld::Ptr& ptr)
{
    PtrControllerMap::iterator iter = mObjects.find(ptr);
    if(iter != mObjects.end())
    {
        activate(*iter);
        return iter->second->onOpen();
    }
    return true;
}

void Objects::onClose(const MWWorld::Ptr& ptr)
{
    PtrControllerMap::iterator iter = mObjects.find(ptr);
    if(iter != mObjects.end())
    {
        activate(*iter);
        iter->second->onClose();
    }
}

bool Objects::playAnimationGroup(const MWWorld::Ptr& ptr, const std::string& groupName, int mode, int number, bool persist)
{
    PtrControllerMap::iterator iter = mObjects.find(ptr);
    if(iter != mObjects.end())
    {
        activate(*iter);
        return iter->second->playGroup(groupName, mode, number, persist);
    }
    else
    {
        Log(Debug::Warning) << "Warning: Objects::playAnimationGroup: Unable to find " << ptr.getCellRef().getRefId();
        return false;
    }
}
void Objects::skipAnimation(const MWWorld::Ptr& ptr)
{
    PtrControllerMap::iterator iter = mObjects.find(ptr);
    if(iter != mObjects.end())
    {
        activate(*iter);
        iter->second->skipAnim();
    }
}

void Objects::persistAnimationStates()
{
    for (PtrControllerMap::iterator iter = mObjects.begin(); iter != mObjects.end(); ++iter)
        iter->second->persistAnimationState();
}

void Objects::getObjectsInRange(const osg::Vec3f& position, float radius, std::vector<MWWorld::Ptr>& out)
{
    for (PtrControllerMap::iterator iter = mObjects.begin(); iter != mObjects.end(); ++iter)
    {
        if ((position - iter->first.getRefData().getPosition().asVec3()).length2() <= radius*radius)
            out.push_back(iter->first);
    }
}

}
