#include "itemlight.hpp"

#include <typeinfo>

#include <vsg/nodes/Group.h>

#include <components/animation/update.hpp>
#include <components/mwanimation/light.hpp>
#include <components/mwanimation/object.hpp>
#include <components/mwanimation/wielding.hpp>
#include <components/view/pointlight.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "../mwworld/containerstore.hpp"

namespace
{
    static const std::string sItemLights = "itemlights";
}
namespace MWRender
{
    struct ItemLight
    {
        vsg::ref_ptr<vsg::Node> node;
        Anim::AutoUpdate update;
    };

    using ItemLights = std::map<MWWorld::ConstPtr, ItemLight>;

    class UpdateItemLights : public MWWorld::ContainerStoreListener
    {
    public:
        UpdateItemLights(MWAnim::Object& obj)
            : object(obj)
        {
        }
        MWAnim::Object& object;
        void itemAdded(const MWWorld::ConstPtr& item, int count) override
        {
            addItemLightIfRequired(object, item);
            updateQuiver(item);
        }
        void itemRemoved(const MWWorld::ConstPtr& item, int count) override
        {
            if (!item.getRefData().getCount())
                removeItemLight(object, item);
            updateQuiver(item);
        }

    private:
        void updateQuiver(const MWWorld::ConstPtr& item)
        {
            if (item.getTypeName() == typeid(ESM::Weapon).name())
                if (auto wielding = dynamic_cast<MWAnim::Wielding*>(&object))
                    wielding->updateHolstered(MWAnim::Wielding::Wield::Ammo);
        }
    };

    void addItemLight(MWAnim::Object& obj, const MWWorld::ConstPtr& item, const ESM::Light& light)
    {
        ItemLights lights;
        obj.node()->getValue(sItemLights, lights);
        if (lights.find(item) != lights.end())
            return;
        ItemLight l;
        auto node = MWAnim::addLight(
            nullptr, obj.nodeToAddChildrenTo(), nullptr, light, obj.autoPlay.getOrCreateGroup().controllers);
        node->ambient = 1.f;
        l.node = node;
        lights[item] = l;
        obj.node()->setValue(sItemLights, lights);
    }

    void removeItemLight(MWAnim::Object& obj, const MWWorld::ConstPtr& item)
    {
        if (item.getTypeName() != typeid(ESM::Light).name())
            return;
        if (!obj.node()->getAuxiliary())
            return;
        ItemLights lights;
        obj.node()->getValue(sItemLights, lights);
        auto l = lights.find(item);
        if (l == lights.end())
            return;
        vsgUtil::beforeSceneChange("item light removed");
        vsgUtil::removeChild(obj.nodeToAddChildrenTo(), l->second.node);

        auto& ctrls = obj.autoPlay.getOrCreateGroup().controllers;
        auto citr = ctrls.begin();
        while (citr != ctrls.end())
        {
            if (citr->second == l->second.node.get())
                citr = ctrls.erase(citr);
            else
                ++citr;
        }

        lights.erase(l);
        obj.node()->setValue(sItemLights, lights);
    }

    void addItemLightsAndListener(MWAnim::Object& obj, MWWorld::ContainerStore& store)
    {
        for (auto iter = store.cbegin(MWWorld::ContainerStore::Type_Light); iter != store.cend(); ++iter)
        {
            auto light = iter->get<ESM::Light>()->mBase;
            if (!(light->mData.mFlags & ESM::Light::Carry))
                addItemLight(obj, *iter, *light);
        }
        store.setContListener(new UpdateItemLights(obj));
    }

    void removeListener(MWWorld::ContainerStore& store)
    {
        if (auto listener = store.getContListener())
        {
            delete listener;
            store.setContListener(nullptr);
        }
    }

    void addItemLightIfRequired(MWAnim::Object& obj, const MWWorld::ConstPtr& item)
    {
        if (item.getTypeName() != typeid(ESM::Light).name())
            return;
        auto light = item.get<ESM::Light>()->mBase;
        if (!(light->mData.mFlags & ESM::Light::Carry))
            addItemLight(obj, item, *light);
    }
}
