#ifndef OPENMW_MWRENDER_GROUNDCOVER_H
#define OPENMW_MWRENDER_GROUNDCOVER_H

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <vsg/maths/vec3.h>
#include <vsg/nodes/Group.h>

#include <components/mwanimation/context.hpp>
#include <components/to_utf8/to_utf8.hpp>
#include <components/vsgutil/composite.hpp>

#include "objectreader.hpp"

namespace vsg
{
    class OperationThreads;
}
namespace MWWorld
{
    class ESMStore;
}
namespace Resource
{
    class ResourceSystem;
}

namespace MWRender
{
    // The grass of the groundcover= files. The land around the camera is divided into square chunks with one instanced
    // draw per mesh. They are built in the loading thread.
    class Groundcover : public vsgUtil::Composite<vsg::Group>
    {
    public:
        Groundcover(Resource::ResourceSystem* resourceSystem, const MWAnim::Context& context,
            vsg::ref_ptr<vsg::OperationThreads> threads, const MWWorld::ESMStore& store, ToUTF8::FromType encoding);
        ~Groundcover();

        // Once per frame, while nothing is being recorded
        void update(const vsg::dvec3& eye, bool exterior);
        // Builds everything around a position at once, for loading screens
        void load(const vsg::dvec3& eye);

    private:
        using Key = std::pair<int, int>; // position in the grid of chunks
        struct Mesh;
        struct Chunk
        {
            vsg::ref_ptr<vsg::Node> node; // null if there is nothing in the chunk
            bool built = false;
            bool shown = false;
        };

        void request(const vsg::dvec3& eye);
        void collectBuilt();
        double distance(const Key& key, const vsg::dvec3& eye) const;

        // These run in the loading thread
        void build(const Key& key);
        vsg::ref_ptr<vsg::Node> createChunk(const Key& key);
        const std::vector<ObjectRef>& cellRefs(const Key& cell);
        const std::vector<Mesh>& meshes(uint32_t model);

        Resource::ResourceSystem* mResourceSystem;
        MWAnim::Context mContext;
        vsg::ref_ptr<vsg::OperationThreads> mThreads;
        std::map<Key, Chunk> mChunks;
        const double mDistance;
        const double mChunkSize; // in units
        const float mDensity;

        // Only used by the loading thread
        std::unique_ptr<ObjectReader> mReader;
        std::map<Key, ESM::Cell> mCells;
        std::map<Key, std::vector<ObjectRef>> mRefs;
        std::map<uint32_t, std::vector<Mesh>> mMeshes;

        std::mutex mMutex; // for everything below
        std::condition_variable mDone;
        std::vector<std::pair<Key, vsg::ref_ptr<vsg::Node>>> mBuilt;
        size_t mPending = 0;
        bool mQuit = false;
    };
}

#endif
