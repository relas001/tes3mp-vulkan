#ifndef VSGOPENMW_MWRENDER_WORLDMAP_H
#define VSGOPENMW_MWRENDER_WORLDMAP_H

#include <map>
#include <string>
#include <vector>
#include <limits>

#include <vsg/core/Array2D.h>

namespace vsg
{
    class BindDescriptorSet;
    class ImageView;
    class Node;
    class OperationThreads;
}
namespace vsgUtil
{
    class CompileContext;
}
namespace ESM
{
    struct GlobalMap;
}
namespace MWWorld
{
    class ESMStore;
}
namespace MWRender
{
    class WorldMap
    {
    public:
        WorldMap(vsg::ref_ptr<vsgUtil::CompileContext> compile, const vsg::Options* shaderOptions, vsg::ref_ptr<vsg::OperationThreads> threads);
        ~WorldMap();

        void load(const MWWorld::ESMStore& esmStore, int cellSize);

        int getWidth() const { return mWidth; }
        int getHeight() const { return mHeight; }

        void worldPosToImageSpace(float x, float y, float& imageX, float& imageY) const;

        int getCellSize() const { return mCellSize; }

        void cellTopLeftCornerToImageSpace(int x, int y, float& imageX, float& imageY) const;

        void setImage(int cellX, int cellY, const std::vector<char>& imageData);

        /// @param send The server gets the picture if it doesn't have one of this cell yet
        void exploreCell(int cellX, int cellY, vsg::ImageView* localMapTexture, bool send);

        /// The local map won't draw this picture any more, so it can't be copied
        void dropTile(const vsg::ImageView* localMapTexture);

        /// Sends the pictures of explored cells as soon as they have been drawn, once per frame
        void sendExploredCells();

        /// Clears the overlay
        void clear();

        void write(ESM::GlobalMap& map);
        void read(ESM::GlobalMap& map);

        // Only the first call returns the image
        vsg::ref_ptr<vsg::Data> takeBaseTexture();
        vsg::ImageView* getOverlayTexture();

        void ensureLoaded();

        void asyncSave();

        vsg::Node* node();

    private:
        class UpdateOverlay;
        vsg::ref_ptr<UpdateOverlay> mUpdate;

        int mCellSize{};

        vsg::ref_ptr<vsg::ubvec4Array2D> mBaseData;
        vsg::ref_ptr<vsg::ImageView> mAlphaTexture;

        // GPU copy of overlay
        vsg::ref_ptr<vsg::ImageView> mOverlayTexture;

        vsg::ref_ptr<vsg::OperationThreads> mOperationThreads;

        class CreateMap;
        vsg::ref_ptr<CreateMap> mCreateMap;
        class Save;
        vsg::ref_ptr<Save> mSave;

        struct ExploredCell
        {
            int x, y;
            uint64_t request; // see UpdateOverlay
            uint64_t drawnFrame = 0;
            vsg::ref_ptr<Save> image;
        };
        std::vector<ExploredCell> mSending;
        uint64_t mRequestNumber = 0;

        // The local map uses the same few textures over and over
        std::map<const vsg::ImageView*, vsg::ref_ptr<vsg::BindDescriptorSet>> mTileDescriptors;

        vsg::ref_ptr<vsgUtil::CompileContext> mCompile;
        vsg::ref_ptr<const vsg::Options> mShaderOptions;

        uint32_t mWidth{};
        uint32_t mHeight{};

        struct Bounds
        {
            int minX = std::numeric_limits<int>::max();
            int maxX = std::numeric_limits<int>::min();
            int minY = std::numeric_limits<int>::max();
            int maxY = std::numeric_limits<int>::min();
            bool valid() const;
            void addCellArea(int cellX, int cellY);
            static Bounds intersect(const Bounds& lhs, const Bounds& rhs);
            static Bounds read(const ESM::GlobalMap& esm);
            void write(ESM::GlobalMap& esm) const;
        };
        Bounds mBounds;
        Bounds mExploredBounds;

        vsg::ivec4 cropImageRect(const Bounds& srcBounds, const Bounds& dstBounds, int cellWidth, int cellHeight, int imageWidth, int imageHeight) const;
    };
}

#endif
