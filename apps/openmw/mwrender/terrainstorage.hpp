#ifndef MWRENDER_TERRAINSTORAGE_H
#define MWRENDER_TERRAINSTORAGE_H

#include <memory>

#include <components/esm3terrain/storage.hpp>

#include <components/resource/resourcesystem.hpp>

namespace MWWorld
{
    class ESMStore;
}
namespace MWRender
{

    class LandManager;

    /// @brief Connects the ESM Store used in OpenMW with the ESMTerrain storage.
    class TerrainStorage : public ESMTerrainVsg::Storage
    {
    public:
        TerrainStorage(Resource::ResourceSystem* resourceSystem);
        ~TerrainStorage();

        void pruneCache();

        // TODO: wouldn't it be more efficient to pass worldspaces elsewhere? create a Storage or View object per worldspace?
        vsg::ref_ptr<const ESMTerrainVsg::LandObject> getLand(ESM::ExteriorCellLocation cellLocation) override;
        void setStore(const MWWorld::ESMStore* store) { mEsmStore = store; }

        std::map<PluginTexture, std::string> enumerateLayers() const override;
        TerrainVsg::LayerInfo getLayerInfo(const std::string& texture) const override;

        LandManager* getLandManager() const;

    private:
        const MWWorld::ESMStore* mEsmStore{};
        std::unique_ptr<LandManager> mLandManager;

        Resource::ResourceSystem* mResourceSystem;
    };

}

#endif
