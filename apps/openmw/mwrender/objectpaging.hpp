#ifndef OPENMW_MWRENDER_OBJECTPAGING_H
#define OPENMW_MWRENDER_OBJECTPAGING_H

#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/filesystem/path.hpp>

#include <vsg/core/ref_ptr.h>
#include <vsg/maths/vec3.h>

#include <components/mwanimation/context.hpp>
#include <components/to_utf8/to_utf8.hpp>

namespace vsg
{
    class BufferInfo;
    class Group;
    class Node;
}
namespace MWWorld
{
    class ESMStore;
}
namespace ESM
{
    struct RefNum;
}
namespace VFS
{
    class Manager;
}

namespace MWRender
{
    /*
        Object paging of OpenMW 0.47 for this renderer: draws the statics, doors and activators of cells that aren't
        loaded. It is only a picture. There is no physics, AI or scripts behind it, and rays don't hit it.

        The chunks are squares of cells in a quadtree like the terrain's, larger ones further away. Objects that are
        too small for their distance are left out ([Terrain] object paging min size), distant models are simplified and
        objects with the same state are merged. A thread builds the chunks, the nearest first.

        A chunk stays until everything that replaces it is ready. Chunks for the next cell grid are built ahead when the
        player gets close to it.
    */
    class ObjectPaging
    {
    public:
        explicit ObjectPaging(const MWAnim::Context& context);
        ~ObjectPaging();

        // The sizes of the models are kept in cacheDirectory
        void setStore(const MWWorld::ESMStore& store, const VFS::Manager& vfs,
            const boost::filesystem::path& cacheDirectory, ToUTF8::FromType encoding);

        // Everything
        vsg::ref_ptr<vsg::Node> node() const;
        // The same in two parts: the merged objects are for a Render::OcclusionScene, the rest also has the lights
        vsg::ref_ptr<vsg::Node> mergedObjects() const;
        vsg::ref_ptr<vsg::Node> separateObjects() const;

        // The loaded cells, x1 and y1 not included
        void setActiveGrid(int x0, int y0, int x1, int y1);

        // Once per frame, while nothing is being recorded. pixelAngle: radians per pixel, for the simplified models.
        // cellsReady is false while objects of the loaded cells can't be drawn yet.
        void update(const vsg::dvec3& eye, float viewDistance, double pixelAngle, bool cellsReady);

        // Objects disabled or deleted by a script or the server. cellX and cellY: the cell in the content file.
        void setDisabled(const ESM::RefNum& refNum, int cellX, int cellY, bool disabled);

        // Objects that were moved, rotated or scaled. They are left out until a new game, because the chunk would show
        // them at their old place.
        void blacklist(const ESM::RefNum& refNum, int cellX, int cellY);

        // For a new game: hides everything and forgets the disabled and moved objects
        void clear();

        // Lamps of cells that aren't loaded light the distant land ([Shaders] far lights). distance 0 is the view
        // distance.
        void setFarLights(bool enabled, float distance);

    private:
        struct Worker;
        struct Key
        {
            int x = 0, y = 0, size = 1; // lower left cell, size in cells
            bool operator<(const Key& rhs) const { return std::tie(x, y, size) < std::tie(rhs.x, rhs.y, rhs.size); }
            bool overlaps(const Key& rhs) const
            {
                return x < rhs.x + rhs.size && x + size > rhs.x && y < rhs.y + rhs.size && y + size > rhs.y;
            }
        };
        struct ChunkNodes
        {
            // Null if there is nothing in the chunk
            vsg::ref_ptr<vsg::Node> merged;
            vsg::ref_ptr<vsg::Node> separate;

            bool empty() const { return !merged && !separate; }
        };
        struct Chunk
        {
            ChunkNodes nodes;
            bool built = false;
            bool requested = false;
            bool shown = false;
            bool wanted = false;
            double staleSince = -1.0; // shown but not wanted since this time
            uint64_t usedFrame = 0;
            // Merged arrays that still have a copy in memory, see releaseMergedData
            std::vector<vsg::ref_ptr<vsg::BufferInfo>> mergedData;
            size_t mergedVertices = 0;

            bool isIdle() const { return !shown && !wanted && !requested; }
        };
        struct FarLightCell
        {
            vsg::ref_ptr<vsg::Group> node; // null without lights
            bool requested = false;
            bool ready = false;
        };

        // The chunks around eye when grid (x0, y0, x1, y1) is loaded
        std::vector<Key> collect(const vsg::dvec3& eye, float viewDistance, const int* grid) const;
        void collect(int x, int y, int size, const vsg::dvec3& eye, double viewCells, double lodFactor, const int* grid,
            std::vector<Key>& out) const;
        bool overlapsGrid(const Key& key, const int* grid) const;
        void select(const vsg::dvec3& eye, float viewDistance);
        void preload(const vsg::dvec3& eye, float viewDistance);
        void request(const std::vector<Key>& keys, const vsg::dvec3& eye);
        void invalidateCell(int cellX, int cellY);

        void show(Chunk& chunk);
        void hide(Chunk& chunk);
        void hideAll();
        bool waitsForStale(const Key& key) const; // an old chunk is still shown there
        void showReplacements(const Key& key);
        void dropStale(const vsg::dvec3& eye, float viewDistance, bool cellsReady);
        void detach(const ChunkNodes& nodes) const;
        void trimCache();
        void releaseMergedData();
        void rebuildChildren();

        void updateFarLights(const vsg::dvec3& eye, float viewDistance);
        void dropFarLights();

        MWAnim::Context mContext;
        std::unique_ptr<Worker> mWorker;
        vsg::ref_ptr<vsg::Group> mRoot;
        vsg::ref_ptr<vsg::Group> mMerged;
        vsg::ref_ptr<vsg::Group> mSeparate;
        std::map<Key, Chunk> mChunks;
        int mGrid[4] = { 0, 0, 0, 0 }; // x0, y0, x1, y1
        bool mGridKnown = false;
        std::vector<std::pair<int, int>> mPreloadShifts; // directions the grid may move in next
        bool mPreloadDirty = true;
        bool mExterior = false;
        bool mDirty = true;
        vsg::dvec3 mSelectedEye;
        float mSelectedDistance = 0.f;
        int mCellMin[2] = { 0, 0 }, mCellMax[2] = { -1, -1 }; // of all exterior cells
        uint64_t mFrame = 0;
        double mTime = 0.0;
        double mPixelAngle = 0.0;
        bool mChildrenDirty = false;

        std::map<std::pair<int, int>, FarLightCell> mFarLightCells;
        vsg::ref_ptr<vsg::Group> mFarLights;
        bool mFarLightsEnabled = false;
        float mFarLightDistance = 0.f;
        bool mFarLightsDirty = true;
        std::pair<int, int> mFarLightEyeCell{ 0, 0 };
        float mFarLightViewDistance = -1.f;
    };

    // Encoding of the content files, set once at startup
    void setPluginEncoding(ToUTF8::FromType encoding);
    ToUTF8::FromType pluginEncoding();
}

#endif
