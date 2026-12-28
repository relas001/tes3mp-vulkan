#ifndef VSGOPENMW_MWRENDER_MAP_H
#define VSGOPENMW_MWRENDER_MAP_H

#include <vsg/core/ref_ptr.h>
#include <vsg/maths/box.h>
#include <vsg/maths/quat.h>
#include <vsg/maths/vec2.h>
#include <vsg/vk/vulkan.h>

#include <functional>
#include <map>
#include <set>
#include <memory>
#include <vector>

namespace MWWorld
{
    class CellStore;
}
namespace ESM
{
    struct FogTexture;
}
namespace TerrainVsg
{
    class Paging;
}
namespace vsg
{
    class Group;
    class Node;
    class Data;
    class Context;
    class ImageView;
    class Options;
}
namespace vsgUtil
{
    class CompileContext;
}
namespace MWRender
{
    /// \brief Local map rendering
    class Map
    {
    public:
        Map(vsg::Context& ctx, VkSampleCountFlagBits samples, vsg::ref_ptr<vsgUtil::CompileContext> compile, vsg::ref_ptr<vsg::Node> scene, TerrainVsg::Paging* terrain, float referenceViewDistance, uint32_t resolution, const vsg::Options* shaderOptions);
        ~Map();

        /**
         * Clear all savegame-specific data (i.e. fog of war textures)
         */
        void clear();

        /**
         * Request a map render for the given cell. Render textures can be retrieved with the getMapTexture function.
         * The tile of an exterior cell may be drawn in one of the next frames. With now = true there is at least an older
         * picture right away.
         */
        void requestExteriorMap(const MWWorld::CellStore* cell, bool now = false);
        void requestInteriorMap(const MWWorld::CellStore* cell);

        // Draws one of the outdated exterior tiles, once per frame. Returns true if there was one.
        bool update(int& x, int& y);
        // False while the tile waits for update()
        bool isUpToDate(int x, int y) const;

        void addCell(MWWorld::CellStore* cell);
        void removeCell(int x, int y);
        void removeCell(MWWorld::CellStore* cell);

        vsg::ImageView* getMapTexture(int x, int y);

        vsg::ImageView* getFogOfWarTexture(int x, int y);

        /**
         * Set the position & direction of the player, and returns the position in map space through the reference
         * parameters.
         * @remarks This is used to draw a "fog of war" effect
         * to hide areas on the map the player has not discovered yet.
         */
        void updatePlayer(const vsg::vec3& position, const vsg::quat& orientation, float& u, float& v, int& x, int& y,
            vsg::vec3& direction);

        /**
         * Save the fog of war for this cell to its CellStore.
         * @remarks This should be called when unloading a cell, and for all active cells prior to saving the game.
         */
        void saveFogOfWar(MWWorld::CellStore* cell);

        /**
         * Get the interior map texture index and normalized position on this texture, given a world position
         */
        void worldToInteriorMapPosition(vsg::dvec2 pos, float& nX, float& nY, int& x, int& y);

        vsg::dvec2 interiorMapToWorldPosition(float nX, float nY, int x, int y);

        /**
         * Check if a given position is explored by the player (i.e. not obscured by fog of war)
         */
        bool isPositionExplored(float nX, float nY, int x, int y) const;

        vsg::Node* getNode();
        vsg::Node* getFogNode();

        // Brings the objects up to date before their bounds are read
        std::function<void()> prepareScene;
        // False while the next frame can't show all objects yet, they would be missing in the picture
        std::function<bool()> sceneComplete;
        // The cell was left again before its picture was drawn, so there won't be one
        std::function<void(const vsg::ImageView*)> tileDropped;

    private:
        vsg::ref_ptr<vsg::Context> mContext;

        vsg::ref_ptr<vsg::Node> mSceneGraph;

        TerrainVsg::Paging* mTerrain;
        float mReferenceViewDistance;

        class Blit;
        vsg::ref_ptr<Blit> mBlit;
        class UpdateFog;
        vsg::ref_ptr<UpdateFog> mUpdateFog;

        class Texture;
        class FogTexture;
        std::vector<std::unique_ptr<Texture>> mTextures;
        std::vector<std::unique_ptr<FogTexture>> mFogTextures;
        std::vector<Texture*> mAvailableTextures;
        std::vector<FogTexture*> mAvailableFogTextures;

        struct ViewData;
        std::vector<std::unique_ptr<ViewData>> mViewData;

        struct Segment
        {
            void clearFogOfWar();
            bool loadFogOfWar(const ESM::FogTexture& fog);
            void saveFogOfWar(ESM::FogTexture& fog) const;

            Texture* mapTexture{};
            FogTexture* fogTexture{};
            const MWWorld::CellStore* cell{};
            std::set<std::pair<int, int>> renderedGrid;

            bool needUpdate = true;
            bool queued = false; // see mOutdated
            bool hasFogState = false;
        };

        using SegmentMap = std::map<std::pair<int, int>, Segment>;
        SegmentMap mSegments;

        // Exterior tiles that have to be drawn. It takes a while, so while the player walks there is only one per frame.
        std::vector<std::pair<int, int>> mOutdated;
        uint64_t mOutdatedFrame = 0; // when the first one was added
        uint64_t mAllTilesFrame = 0; // draw all tiles that are requested in this frame

        // size of a map segment (for exteriors, 1 cell)
        float mMapWorldSize;

        int mCellDistance;
        uint32_t mResolution;
        float mAngle{};

        bool mInterior{};
        vsg::dbox mBounds;

        vsg::ref_ptr<vsgUtil::CompileContext> mCompile;

        void renderExteriorMap(int x, int y, Segment& segment);
        void setupRenderToTexture(ViewData& viewData, int segment_x, int segment_y, float left, float top,
            const vsg::dvec3& upVector, float zmin, float zmax);
        Texture* getOrCreateTexture();
        FogTexture* getOrCreateFogTexture();
        ViewData* getOrCreateViewData(Blit& blit);

        void clearSegments();
        void recycle(Segment&);
        void loadFogOfWar(Segment& segment);
    };

}
#endif
