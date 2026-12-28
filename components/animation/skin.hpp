#ifndef VSGOPENMW_ANIMATION_SKIN_H
#define VSGOPENMW_ANIMATION_SKIN_H

#include <optional>

#include <vsg/core/Array.h>

#include "updatedata.hpp"

namespace Anim
{
    struct BoneData
    {
        vsg::mat4 invBindMatrix;
        vsg::dsphere bounds;
        std::string name;
    };
    class Transform;

    /*
     * Controller class for accumulating bone matrices for use by skinning shaders.
     * The link(..) method will find the parent Cull/DepthSorted and StateGroup nodes, for updating the bounds automatically, and setting up a SoftwareSkin object for the StateGroup to use for intersections on the CPU.
     */
    class Skin : public MUpdateData<Skin, vsg::mat4Array>
    {
        void optimizePaths();
        /*
         * Automatically updates bounds of untransformed parent Cull/DepthSorted nodes.
         */
        void updateBounds();
        class PrivateBoneData;
        std::vector<PrivateBoneData> mBones;
        std::vector<const Transform*> mReferenceFrame;
        std::vector<vsg::dsphere*> mDynamicBounds;
        // Common beginnings of the bone paths, a parent always comes before its children
        struct ChainNode
        {
            const Transform* node = nullptr;
            int32_t parent = -1;
        };
        void buildChain();
        std::vector<ChainNode> mChain;
        std::vector<vsg::mat4> mChainMatrices;
    public:
        Skin();
        ~Skin();
        /*
         * Bone information set by users.
         */
        std::vector<BoneData> bones;
        vsg::ref_ptr<vsg::vec4Array> boneIndices;
        vsg::ref_ptr<vsg::vec4Array> boneWeights;
        std::optional<vsg::mat4> transform;

        void apply(vsg::mat4Array& array, float);
        // The transform of a bone, null if there is none
        const Transform* boneNode(size_t index) const;
        /*
         * Links to parent cull node and StateGroup.
         */
        void link(Context& context, vsg::Object&) override;
    };

    // While this is set, Skin::apply only records which skins it would have calculated. The result depends on
    // nothing but the bones, so it can be calculated later if necessary.
    struct SkinSkipSink
    {
        std::vector<std::pair<Skin*, vsg::mat4Array*>> skins;
    };
    inline thread_local SkinSkipSink* sSkinSkipSink = nullptr;
}

#endif
