#include "terrainstorage.hpp"

#include <components/esm3/loadland.hpp>

#include "../mwworld/esmstore.hpp"

#include <components/misc/resourcehelpers.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>

#include "landmanager.hpp"

namespace MWRender
{
    TerrainStorage::TerrainStorage(Resource::ResourceSystem* resourceSystem)
        : mLandManager(new LandManager(
              ESM::Land::DATA_VCLR | ESM::Land::DATA_VHGT | ESM::Land::DATA_VNML | ESM::Land::DATA_VTEX))
        , mResourceSystem(resourceSystem)
    {
    }

    TerrainStorage::~TerrainStorage()
    {
    }

    LandManager* TerrainStorage::getLandManager() const
    {
        return mLandManager.get();
    }

    void TerrainStorage::pruneCache()
    {
        mLandManager->pruneCache();
    }

    vsg::ref_ptr<const ESMTerrainVsg::LandObject> TerrainStorage::getLand(ESM::ExteriorCellLocation cellLocation)
    {
        return mLandManager->getLand(cellLocation);
    }

    std::map<TerrainStorage::PluginTexture, std::string> TerrainStorage::enumerateLayers() const
    {
        std::map<PluginTexture, std::string> map;
        const auto& store = mEsmStore->get<ESM::LandTexture>();
        static constexpr char defaultTexture[] = "_land_default.dds";
        for (size_t plugin = 0; plugin < store.getSize(); ++plugin)
        {
            map[std::make_pair(0, plugin)] = defaultTexture; // Not sure if the default texture really is hardcoded?
            for (size_t texture = 0; texture < store.getSize(plugin); ++texture)
            {
                auto lt = store.search(texture, plugin);
                if (lt && mResourceSystem->getVFS()->exists(Misc::ResourceHelpers::correctTexturePath(lt->mTexture, mResourceSystem->getVFS())))
                {
                    // NB: All vtex ids are +1 compared to the ltex ids
                    map[std::make_pair(texture+1, plugin)] = lt->mTexture;
                }
            }
        }
        return map;
    }

    TerrainVsg::LayerInfo TerrainStorage::getLayerInfo(const std::string& texture) const
    {
        const VFS::Manager* vfs = mResourceSystem->getVFS();
        TerrainVsg::LayerInfo info;
        info.diffuseMap = Misc::ResourceHelpers::correctTexturePath(texture, vfs);
        auto findMap = [&](const std::string& setting) -> std::string {
            const std::string path = Misc::ResourceHelpers::autoMapPath(
                info.diffuseMap, Settings::Manager::getString(setting, "Shaders"));
            return !path.empty() && vfs->exists(path) ? path : std::string();
        };
        if (Settings::Manager::getBool("auto use terrain normal maps", "Shaders"))
        {
            info.normalMap = findMap("normal height map pattern");
            info.parallax = !info.normalMap.empty();
            if (info.normalMap.empty())
                info.normalMap = findMap("normal map pattern");
        }
        if (Settings::Manager::getBool("auto use terrain specular maps", "Shaders"))
        {
            const std::string path = findMap("terrain specular map pattern");
            info.specular = !path.empty();
            if (info.specular)
                info.diffuseMap = path;
        }
        return info;
    }
}
