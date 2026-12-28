#ifndef OPENMW_COMPONENTS_SETTINGS_VALUES_H
#define OPENMW_COMPONENTS_SETTINGS_VALUES_H

#include <components/settings/settings.hpp>

// Newer OpenMW reads settings through typed objects. This gives the rendering code the same names on top of
// Settings::Manager. A value is read on every access, so changes made in the game are picked up at once.
namespace Settings
{
    template <class T>
    class SettingValue
    {
    public:
        SettingValue(const char* category, const char* name)
            : mCategory(category), mName(name) {}

        T get() const;
        operator T() const { return get(); }

    private:
        const char* mCategory;
        const char* mName;
    };

    template <> inline bool SettingValue<bool>::get() const
    { return Manager::getBool(mName, mCategory); }
    template <> inline int SettingValue<int>::get() const
    { return Manager::getInt(mName, mCategory); }
    template <> inline float SettingValue<float>::get() const
    { return Manager::getFloat(mName, mCategory); }

    struct ShadowsCategory
    {
        SettingValue<bool> mActorShadows{ "Shadows", "actor shadows" };
        SettingValue<bool> mEnableIndoorShadows{ "Shadows", "enable indoor shadows" };
        SettingValue<bool> mEnableShadows{ "Shadows", "enable shadows" };
        SettingValue<bool> mFilterShadowMaps{ "Shadows", "filter shadow maps" };
        SettingValue<float> mMaximumShadowMapDistance{ "Shadows", "maximum shadow map distance" };
        SettingValue<int> mNumberOfShadowMaps{ "Shadows", "number of shadow maps" };
        SettingValue<bool> mObjectShadows{ "Shadows", "object shadows" };
        SettingValue<bool> mPlayerShadows{ "Shadows", "player shadows" };
        SettingValue<int> mShadowMapResolution{ "Shadows", "shadow map resolution" };
        SettingValue<float> mSplitPointUniformLogarithmicRatio{ "Shadows", "split point uniform logarithmic ratio" };
        SettingValue<bool> mTerrainShadows{ "Shadows", "terrain shadows" };
        SettingValue<bool> mUseFrontFaceCulling{ "Shadows", "use front face culling" };
    };

    struct FogCategory
    {
        SettingValue<float> mDistantInteriorFogEnd{ "Fog", "distant interior fog end" };
        SettingValue<float> mDistantInteriorFogStart{ "Fog", "distant interior fog start" };
        SettingValue<float> mDistantLandFogEnd{ "Fog", "distant land fog end" };
        SettingValue<float> mDistantLandFogStart{ "Fog", "distant land fog start" };
        SettingValue<float> mDistantUnderwaterFogEnd{ "Fog", "distant underwater fog end" };
        SettingValue<float> mDistantUnderwaterFogStart{ "Fog", "distant underwater fog start" };
        SettingValue<bool> mUseDistantFog{ "Fog", "use distant fog" };
    };

    struct CameraCategory
    {
        SettingValue<float> mFieldOfView{ "Camera", "field of view" };
        SettingValue<float> mFirstPersonFieldOfView{ "Camera", "first person field of view" };
        SettingValue<float> mNearClip{ "Camera", "near clip" };
        SettingValue<float> mViewingDistance{ "Camera", "viewing distance" };
    };

    struct TerrainCategory
    {
        SettingValue<float> mLodFactor{ "Terrain", "lod factor" };
        SettingValue<int> mVertexLodMod{ "Terrain", "vertex lod mod" };
    };

    struct ShadersCategory
    {
        SettingValue<float> mMinimumInteriorBrightness{ "Shaders", "minimum interior brightness" };
    };

    struct MapCategory
    {
        SettingValue<int> mLocalMapResolution{ "Map", "local map resolution" };
    };

    struct CellsCategory
    {
        SettingValue<int> mAnimationThreads{ "Cells", "animation threads" };
    };

    inline const ShadowsCategory& shadows()
    {
        static const ShadowsCategory value;
        return value;
    }

    inline const FogCategory& fog()
    {
        static const FogCategory value;
        return value;
    }

    inline const CameraCategory& camera()
    {
        static const CameraCategory value;
        return value;
    }

    inline const TerrainCategory& terrain()
    {
        static const TerrainCategory value;
        return value;
    }

    inline const ShadersCategory& shaders()
    {
        static const ShadersCategory value;
        return value;
    }

    inline const MapCategory& map()
    {
        static const MapCategory value;
        return value;
    }

    inline const CellsCategory& cells()
    {
        static const CellsCategory value;
        return value;
    }
}

#endif
