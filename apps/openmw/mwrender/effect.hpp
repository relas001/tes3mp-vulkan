#ifndef VSGOPENMW_MWRENDER_EFFECT_H
#define VSGOPENMW_MWRENDER_EFFECT_H

#include <components/esm/refid.hpp>
#include <optional>

#include "../mwworld/ptr.hpp"

namespace ESM
{
    class RefId;
}

namespace MWRender
{
    /// @param model path to the model, not a Static id
    void addEffect(const MWWorld::Ptr& ptr, const std::string& model, int magicEffectId = -1, bool loop = false, const std::string& bone = {}, const std::string& overrideTexture = {});
    void removeEffect(const MWWorld::Ptr& ptr, std::optional<int> effectId = {});
}

#endif
