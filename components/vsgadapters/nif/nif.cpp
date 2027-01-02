#include "nif.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <stack>
#include <unordered_map>
#include <vector>

#include <vsg/core/Array.h>
#include <vsg/core/Value.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/ArrayState.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/DescriptorImage.h>
// #include <vsg/nodes/LOD.h>
#include <vsg/commands/BindIndexBuffer.h>
#include <vsg/commands/Draw.h>
#include <vsg/commands/Commands.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/VertexIndexDraw.h>
#include <vsg/utils/SharedObjects.h>

#include <components/animation/billboard.hpp>
#include <components/animation/color.hpp>
#include <components/animation/cullparticles.hpp>
#include <components/animation/meta.hpp>
#include <components/animation/morph.hpp>
#include <components/animation/roll.hpp>
#include <components/animation/skin.hpp>
#include <components/animation/stateswitch.hpp>
#include <components/animation/switch.hpp>
#include <components/animation/tags.hpp>
#include <components/animation/texmat.hpp>
#include <components/animation/transformcontroller.hpp>
#include <components/misc/loadonce.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/misc/stringops.hpp>
#include <components/nifvsg/controller.hpp>
#include <components/nifvsg/effect.hpp>
#include <components/nifvsg/extra.hpp>
#include <components/nifvsg/niffile.hpp>
#include <components/nifvsg/node.hpp>
#include <components/nifvsg/property.hpp>
#include <components/nifvsg/particle.hpp>
#include <components/nifvsg/texture.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/material.hpp>
#include <components/pipeline/override.hpp>
#include <components/pipeline/particle.hpp>
#include <components/pipeline/sets.hpp>
#include <components/vsgutil/distancelod.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/group.hpp>
#include <components/vsgutil/id.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/nightdayswitch.hpp>
#include <components/vsgutil/normalmap.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/shareimage.hpp>
#include <components/vsgutil/triangleorder.hpp>

#include "anim.hpp"
#include "channel.hpp"
#include "optimize.hpp"
#include "particle.hpp"

namespace Pipeline::Descriptors
{
    #include <files/shaders/comp/particle/bindings.glsl>
}
namespace
{
    static const vsg::ref_ptr<vsg::ArrayState> sNullArrayState = vsg::NullArrayState::create();

    bool isTypeGeometry(int type)
    {
        switch (type)
        {
            case NifVsg::RC_NiTriShape:
            case NifVsg::RC_NiTriStrips:
            case NifVsg::RC_NiLines:
            case NifVsg::RC_BSLODTriShape:
                return true;
        }
        return false;
    }

    VkBlendFactor convertBlendFactor(int mode)
    {
        switch (mode)
        {
            case 0:
                return VK_BLEND_FACTOR_ONE;
            case 1:
                return VK_BLEND_FACTOR_ZERO;
            case 2:
                return VK_BLEND_FACTOR_SRC_COLOR;
            case 3:
                return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
            case 4:
                return VK_BLEND_FACTOR_DST_COLOR;
            case 5:
                return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
            case 6:
                return VK_BLEND_FACTOR_SRC_ALPHA;
            case 7:
                return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            case 8:
                return VK_BLEND_FACTOR_DST_ALPHA;
            case 9:
                return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
            case 10:
                return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
            default:
                return VK_BLEND_FACTOR_SRC_ALPHA;
        }
    }

    int convertTextureSlot(size_t nifSlot, Pipeline::Mode& mode)
    {
        switch (nifSlot)
        {
            case NifVsg::NiTexturingProperty::DarkTexture:
                mode = Pipeline::Mode::DARK_MAP;
                return Pipeline::Descriptors::DARK_UNIT;
            case NifVsg::NiTexturingProperty::BaseTexture:
                mode = Pipeline::Mode::DIFFUSE_MAP;
                return Pipeline::Descriptors::DIFFUSE_UNIT;
            case NifVsg::NiTexturingProperty::DetailTexture:
                mode = Pipeline::Mode::DETAIL_MAP;
                return Pipeline::Descriptors::DETAIL_UNIT;
            case NifVsg::NiTexturingProperty::DecalTexture:
                mode = Pipeline::Mode::DECAL_MAP;
                return Pipeline::Descriptors::DECAL_UNIT;
            case NifVsg::NiTexturingProperty::GlowTexture:
                mode = Pipeline::Mode::GLOW_MAP;
                return Pipeline::Descriptors::GLOW_UNIT;
            case NifVsg::NiTexturingProperty::BumpTexture:
                mode = Pipeline::Mode::BUMP_MAP;
                return Pipeline::Descriptors::BUMP_UNIT;
            default:
                return -1;
        }
    }

    template <class List, class Func>
    void handleList(const List& list, Func f)
    {
        for (size_t i = 0; i < list.size(); ++i)
            if (!list[i].empty())
                f(*list[i].getPtr());
    }

    bool hasAnimatedDescendant(const NifVsg::NiNode& node)
    {
        for (const auto& child : node.mChildren)
        {
            if (child.empty())
                continue;
            if (vsgAdapters::hasTransformController(*child.getPtr()))
                return true;
            if (auto ninode = dynamic_cast<const NifVsg::NiNode*>(child.getPtr()))
                if (hasAnimatedDescendant(*ninode))
                    return true;
        }
        return false;
    }

    bool canOptimize(const std::string& f)
    {
        std::string filename = Misc::StringUtils::lowerCase(f);
        size_t slashpos = filename.find_last_of("\\/");
        if (slashpos != std::string::npos && slashpos + 1 < filename.size())
        {
            std::string basename = filename.substr(slashpos + 1);
            // xmesh.nif can not be optimized because there are keyframes added in post
            if (!basename.empty() && basename[0] == 'x')
                return false;
            // NPC skeleton files can not be optimized because of keyframes added in post
            // (most of them are usually named like 'xbase_anim.nif' anyway, but not all of them :( )
            if (basename.compare(0, 9, "base_anim") == 0 || basename.compare(0, 4, "skin") == 0)
                return false;
            // For spell VFX, DummyXX nodes must remain intact. Not adding those to reservedNames to avoid being overly
            // cautious - instead, decide on filename
            if (basename.find("vfx_pattern") != std::string::npos)
                return false;
        }
        return true;
    }

    // Models of weapons in their sheath
    bool isSheathModel(const std::string& f)
    {
        const std::string suffix = "_sh.nif";
        return f.size() >= suffix.size() && Misc::StringUtils::ciEqual(f.substr(f.size() - suffix.size()), suffix);
    }

    // By file name, because the pixels may already have been released when a map is used again
    std::mutex sNormalMapVerdictsMutex;
    std::unordered_map<std::string, bool> sNormalMapVerdicts;

    // Models that are read at the same time often have the same textures
    Misc::LoadOnce sLoadingTextures;
}

namespace vsgAdapters
{
    class nifImpl
    {
        const vsg::Options& mOptions;
        const vsg::ref_ptr<const vsg::Options>& mImageOptions;
        bool mCanOptimize = true;
        bool mSheathModel = false;
        bool mShaderBillboard = false;
        bool mShowMarkers = false;
        int mComputeBin;
        int mDepthSortedBin;
        uint32_t mPhaseGroups = 0;
        unsigned int mFirstRootTextureIndex = ~0u; // see handleOverrideFx
        bool mFoundFirstRootTexturingProperty = false;
        std::string mFilename;
        std::unique_ptr<NifVsg::NIFFile> mNifFile;
        std::unique_ptr<NifVsg::FileView> mNif;
        std::string mSkinFilter;
        std::string mSkinFilter2;
        const Pipeline::Builder& mBuilder;
        const Pipeline::Override* mOverride;
        const nif::AutoMaps& mAutoMaps;

    public:
        nifImpl(std::istream& stream, const vsg::Options& options, const vsg::ref_ptr<const vsg::Options>& imageOptions,
            bool showMarkers, int computeBin, int depthSortedBin, const Pipeline::Builder& builder,
            const nif::AutoMaps& autoMaps)
            : mOptions(options)
            , mImageOptions(imageOptions)
            , mShowMarkers(showMarkers)
            , mComputeBin(computeBin)
            , mDepthSortedBin(depthSortedBin)
            , mBuilder(builder)
            , mAutoMaps(autoMaps)
        {
            options.getValue("filename", mFilename);
            options.getValue("skinfilter", mSkinFilter);
            mOverride = Pipeline::Override::get(options);
            if (!mSkinFilter.empty())
                mSkinFilter2 = std::string("tri ") + mSkinFilter;
            mCanOptimize = canOptimize(mFilename);
            mSheathModel = isSheathModel(mFilename);
            mNifFile.reset(new NifVsg::NIFFile({}));
            NifVsg::Reader reader(*mNifFile);
            // The reader wants a stream of its own
            reader.parse(Files::IStreamPtr(new std::istream(stream.rdbuf())));
            mNif.reset(new NifVsg::FileView(*mNifFile));
        }

        void warn(const std::string& msg)
        {
            std::cerr << msg << " (" << mFilename << ")" << std::endl;
        }

        template <class T>
        void share(vsg::ref_ptr<T>& obj)
        {
            vsgUtil::share_if(mOptions.sharedObjects, obj);
        }

        Anim::Contents mContents;

        using MaterialValue = vsg::Value<Pipeline::Data::Material>;
        struct NodeOptions : public Pipeline::Options
        {
            vsg::ref_ptr<vsg::StateSwitch> stateSwitch;
            vsg::Descriptors descriptors;
            std::vector<vsg::Descriptors> textureSets;
            vsg::ref_ptr<MaterialValue> material;
            vsg::ref_ptr<Anim::Color> materialController;
            float alphaTestCutoff = 1.f;
            // These come from the texture property, but the shader needs them in the material
            vsg::vec2 envMapLumaBias;
            vsg::vec4 bumpMapMatrix;
            bool specularEnabled = true;
            bool depthSorted = false;
            uint32_t animFlags = 0;
            uint32_t phaseGroup = 0;
            bool filterMatched = false;
            bool animatedTransform = false; // this node or one of its parents is moved by a controller
            bool vertexColorProperty = false; // there is a NiVertexColorProperty
            bool emissiveLightingMode = false; // only the emissive color is used, see createMaterialData
            bool overrideFx = false; // see handleOverrideFx
            // For the center of the glowing parts
            vsg::dmat4 modelMatrix;
            bool hidden = false;
            bool smokeTexture = false;
        };
        std::stack<NodeOptions> mNodeStack;
        struct ScopedPushPop
        {
            ScopedPushPop(std::stack<NodeOptions>& stack)
                : mStack(stack)
            {
                if (mStack.empty())
                    mStack.emplace();
                else
                    mStack.emplace(mStack.top());
            }
            ~ScopedPushPop() { mStack.pop(); }
            std::stack<NodeOptions>& mStack;
        };
        NodeOptions& getNodeOptions() { return mNodeStack.top(); }

        // The glowing parts of the model, for MWAnim::setEffectCenter: meshes with a bright emissive color, a glow
        // map or additive blending. For particles the center of each system, except for smoke.
        vsg::dbox mGlowMesh;
        vsg::dbox mGlowParticles;
        // The flames of a chandelier or candlestick, which has one system per candle
        std::vector<vsg::dvec3> mGlowParticlePoints;
        static constexpr double sGlowMerge = 6.0; // closer ones are the same flame
        static constexpr size_t sMaxGlowCenters = 8; // if there are more, the nearest ones are merged

        // For MWAnim::addLight, the position of the node "AttachLight". Lamps without one have the light in the center of
        // the meshes, particles don't count.
        std::optional<vsg::dvec3> mLightPosition;
        vsg::dbox mMeshBounds;
        // For MWAnim::decorate, the place of the hand
        std::optional<vsg::vec3> mBoneOffset;

        static std::vector<vsg::dvec3> glowClusters(const std::vector<vsg::dvec3>& points)
        {
            struct Cluster
            {
                vsg::dvec3 sum;
                double count;
                vsg::dvec3 center() const { return sum / count; }
            };
            std::vector<Cluster> clusters;
            for (const auto& p : points)
                clusters.push_back({ p, 1.0 });
            while (clusters.size() > 1)
            {
                size_t a = 0, b = 1;
                double best = std::numeric_limits<double>::max();
                for (size_t i = 0; i < clusters.size(); ++i)
                    for (size_t j = i + 1; j < clusters.size(); ++j)
                    {
                        const double d = vsg::length(clusters[i].center() - clusters[j].center());
                        if (d < best)
                        {
                            best = d;
                            a = i;
                            b = j;
                        }
                    }
                if (best > sGlowMerge && clusters.size() <= sMaxGlowCenters)
                    break;
                clusters[a].sum += clusters[b].sum;
                clusters[a].count += clusters[b].count;
                clusters.erase(clusters.begin() + b);
            }
            std::vector<vsg::dvec3> centers;
            for (const auto& c : clusters)
                centers.push_back(c.center());
            return centers;
        }

        static vsg::dmat4 toMatrix(const NifVsg::NiTransform& trafo)
        {
            // The same as the matrix of an Anim::Transform after convertTrafo
            const auto& m = trafo.mRotation.mValues;
            const double s = trafo.mScale;
            return vsg::dmat4(m[0][0] * s, m[1][0] * s, m[2][0] * s, 0.0, m[0][1] * s, m[1][1] * s, m[2][1] * s, 0.0,
                m[0][2] * s, m[1][2] * s, m[2][2] * s, 0.0, trafo.mTranslation.x(), trafo.mTranslation.y(),
                trafo.mTranslation.z(), 1.0);
        }

        static bool glows(const NodeOptions& o)
        {
            if (o.hidden)
                return false;
            if (o.blend && o.dstBlendFactor == VK_BLEND_FACTOR_ONE)
                return true;
            if (o.shader.hasMode(Pipeline::Mode::GLOW_MAP))
                return true;
            if (o.material)
            {
                const auto& e = o.material->value().emissive;
                return std::max({ e.r, e.g, e.b }) >= 0.3f;
            }
            return false;
        }

        void addGlowMesh(const NodeOptions& o, const std::vector<osg::Vec3f>& vertices)
        {
            if (!glows(o))
                return;
            for (const auto& v : vertices)
                mGlowMesh.add(o.modelMatrix * vsg::dvec3(v.x(), v.y(), v.z()));
        }

        void addMeshBounds(const NodeOptions& o, const std::vector<osg::Vec3f>& vertices)
        {
            if (o.hidden)
                return;
            const vsg::dmat4& m = o.modelMatrix;
            for (const auto& v : vertices)
                mMeshBounds.add(m[0][0] * v.x() + m[1][0] * v.y() + m[2][0] * v.z() + m[3][0],
                    m[0][1] * v.x() + m[1][1] * v.y() + m[2][1] * v.z() + m[3][1],
                    m[0][2] * v.x() + m[1][2] * v.y() + m[2][2] * v.z() + m[3][2]);
        }

        void addGlowParticles(const NodeOptions& o, const NifVsg::NiGeometryData& data)
        {
            if (o.smokeTexture || !glows(o))
                return;
            const osg::Vec3f c = data.mBoundingSphere.center();
            mGlowParticles.add(o.modelMatrix * vsg::dvec3(c.x(), c.y(), c.z()));
            mGlowParticlePoints.push_back(o.modelMatrix * vsg::dvec3(c.x(), c.y(), c.z()));
        }

        vsg::ref_ptr<vsg::Object> load()
        {
            vsg::Group::Children nodes;
            for (size_t i = 0; i < mNif->numRoots(); ++i)
            {
                if (const NifVsg::NiAVObject* nifNode = dynamic_cast<const NifVsg::NiAVObject*>(mNif->getRoot(i)))
                {
                    if (auto node = handleNode(*nifNode))
                        nodes.emplace_back(node);
                }
            }
            vsgUtil::removeGroup(nodes);

            // The billboard shader rotates a mesh around its own origin, so its transform can't be merged into it
            if (mCanOptimize && mContents.empty() && !mShaderBillboard)
                optimizeStatic(nodes);

            vsg::ref_ptr<vsg::Node> ret;
            if (!mContents.contains(Anim::Contents::TransformControllers | Anim::Contents::DynamicBounds | Anim::Contents::Placeholders))
            {
                ret = vsgUtil::createCullNode(nodes);
                vsgUtil::addLeafCullNodes(ret, 2);
            }
            else
            {
                ret = vsgUtil::getNode(nodes);
                vsgUtil::addLeafCullNodes(ret);
            }
            if (ret)
            {
                if (!mLightPosition && mMeshBounds.valid())
                    mLightPosition = (mMeshBounds.min + mMeshBounds.max) * 0.5;
                if (mLightPosition)
                    ret->setValue("lightPosition", *mLightPosition);
                if (mBoneOffset)
                    ret->setValue("boneOffset", *mBoneOffset);
                const vsg::dbox& glow = mGlowMesh.valid() ? mGlowMesh : mGlowParticles;
                if (glow.valid())
                    ret->setValue("glowCenter", (glow.min + glow.max) * 0.5);
                if (!mGlowMesh.valid() && mGlowParticlePoints.size() > 1)
                {
                    const auto centers = glowClusters(mGlowParticlePoints);
                    if (centers.size() > 1)
                    {
                        auto array = vsg::dvec3Array::create(static_cast<uint32_t>(centers.size()));
                        std::copy(centers.begin(), centers.end(), array->begin());
                        ret->setObject("glowCenters", array);
                    }
                }
            }
            if (!mContents.empty())
            {
                auto meta = vsg::ref_ptr{ new Anim::Meta(mContents) };
                meta->attachTo(*ret);
            }
            return ret;
        }

        bool canSkipGeometry(bool isMarker, const NifVsg::NiAVObject& nifNode) const
        {
            static const std::string markerName = "tri editormarker";
            static const std::string shadowName = "shadow";
            static const std::string shadowName2 = "tri shadow";
            isMarker = isMarker && Misc::StringUtils::ciCompareLen(nifNode.mName, markerName, markerName.size()) == 0
                && !mShowMarkers;
            return isMarker || Misc::StringUtils::ciCompareLen(nifNode.mName, shadowName, shadowName.size()) == 0
                || Misc::StringUtils::ciCompareLen(nifNode.mName, shadowName2, shadowName2.size()) == 0;
        }

        static bool hasChildren(const NifVsg::NiAVObject& nifNode)
        {
            auto niNode = dynamic_cast<const NifVsg::NiNode*>(&nifNode);
            if (!niNode)
                return true;
            for (size_t i = 0; i < niNode->mChildren.size(); ++i)
                if (!niNode->mChildren[i].empty())
                    return true;
            return false;
        }

        bool canOptimizeTransform(const NifVsg::NiAVObject& nifNode)
        {
            // Arrows are attached to a copy of this node, so it's always needed
            if (Misc::StringUtils::ciEqual(nifNode.mName, "ArrowBone"))
            {
                addAnimContents(Anim::Contents::Placeholders);
                return false;
            }
            // The parts are found by their names, don't merge these nodes
            if (mSheathModel && Misc::StringUtils::ciCompareLen(nifNode.mName, "Bip01", 5) == 0)
                return false;
            // Only their positions are needed, see handleNode
            if (Misc::StringUtils::ciEqual(nifNode.mName, "BoneOffset") && !hasChildren(nifNode))
                return true;
            if (Misc::StringUtils::ciEqual(nifNode.mName, "AttachLight"))
            {
                if (mCanOptimize && !getNodeOptions().animatedTransform && !hasTransformController(nifNode)
                    && !hasChildren(nifNode))
                    return true;
                // The light moves together with a part of the model
                addAnimContents(Anim::Contents::Placeholders);
                return false;
            }
            return nifNode.mTransform.isIdentity() && this->mCanOptimize && !hasTransformController(nifNode)
                && !(nifNode.useFlags & NifVsg::NiAVObject::Bone);
        }

        bool canOptimizeBillboard(const NifVsg::NiAVObject& nifNode)
        {
            if (auto niNode = dynamic_cast<const NifVsg::NiNode*>(&nifNode))
            {
                const auto& children = niNode->mChildren;
                for (size_t i = 0; i < children.size(); ++i)
                {
                    if (children[i].empty())
                        continue;
                    auto& child = *children[i].getPtr();
                    if (!canOptimizeTransform(child) || !canOptimizeBillboard(child))
                        return false;
                }
            }
            return true;
        }

        template <class ArrayType, class SourceType>
        vsg::ref_ptr<ArrayType> copyModeArray(const SourceType& vec, Pipeline::Mode mode)
        {
            getNodeOptions().shader.addMode(mode);
            return copyArray<ArrayType>(vec);
        }

        template <class Mode>
        void addModeDescriptor(vsg::ref_ptr<vsg::Descriptor> descriptor, Mode mode)
        {
            auto& nodeOptions = getNodeOptions();
            nodeOptions.shader.addMode(mode);
            nodeOptions.descriptors.emplace_back(descriptor);
        }

        void handleSkin(const NifVsg::NiSkinInstance& skin, vsg::ref_ptr<vsg::vec4Array> boneIndices,
            vsg::ref_ptr<vsg::vec4Array> weights)
        {
            const NifVsg::NiSkinData& data = *skin.mData.getPtr();
            size_t numVertices = boneIndices->size();
            constexpr size_t maxInfluenceCount = 4;
            using IndexWeightList = std::vector<std::pair<uint32_t, float>>;
            std::vector<IndexWeightList> vertexWeights(numVertices);
            auto ctrl = Anim::Skin::create();
            auto& bones = ctrl->bones;
            bones.reserve(skin.mBones.size());
            // As in OpenMW 0.47, the transform of the skin itself is ignored. Some models only fit without it.
            for (size_t i = 0; i < skin.mBones.size(); ++i)
            {
                const auto& boneData = data.mBones[i];
                size_t boneIndex = bones.size();
                Anim::Transform t;
                convertTrafo(t, boneData.mTransform);
                vsg::dsphere bounds(toVsg(boneData.mBoundSphere.center()), boneData.mBoundSphere.radius());
                bones.push_back({ t.t_transform(vsg::mat4()), bounds, skin.mBones[i].getPtr()->mName });
                for (const auto& [vertex, weight] : boneData.mWeights)
                {
                    if (vertex < numVertices)
                        vertexWeights[vertex].emplace_back(boneIndex, weight);
                }
            }
            for (size_t vertex = 0; vertex < numVertices; ++vertex)
            {
                auto& vertexWeight = vertexWeights[vertex];
                std::sort(
                    vertexWeight.begin(), vertexWeight.end(),
                    [](auto& left, auto& right) -> auto{ return left.second > right.second; });
                vsg::vec4& indices = (*boneIndices)[vertex];
                vsg::vec4& weight = (*weights)[vertex];
                size_t influenceCount = std::min(maxInfluenceCount, vertexWeight.size());
                for (size_t i = 0; i < influenceCount; ++i)
                {
                    indices[i] = vertexWeight[i].first;
                    weight[i] = vertexWeight[i].second;
                }
            }
            ctrl->boneIndices = boneIndices;
            ctrl->boneWeights = weights;

            auto boneMatrices = vsg::mat4Array::create(bones.size());
            ctrl->attachTo(*boneMatrices);
            auto descriptor = vsg::DescriptorBuffer::create(
                boneMatrices, Pipeline::Descriptors::BONE_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            addModeDescriptor(descriptor, Pipeline::Mode::SKIN);
            addAnimContents(Anim::Contents::Skins | Anim::Contents::Controllers | Anim::Contents::DynamicBounds);
        }

        static bool hasTextures(const NodeOptions& nodeOptions)
        {
            return std::any_of(nodeOptions.textureSets.begin(), nodeOptions.textureSets.end(),
                [](const vsg::Descriptors& textures) { return !textures.empty(); });
        }

        // As in OpenMW, a texture that asks for a missing set of coordinates uses the first one
        static void replaceMissingUvSets(NodeOptions& nodeOptions)
        {
            auto& uvSets = nodeOptions.nonStandardUvSets;
            const auto missing = [&](const auto& entry) { return entry.second >= nodeOptions.numUvSets; };
            const auto animated = uvSets.find(Pipeline::Descriptors::TEXMAT_BINDING);
            if (animated != uvSets.end() && missing(*animated)
                && std::none_of(uvSets.begin(), uvSets.end(), [&](const auto& entry) {
                       return entry.first != animated->first && entry.second == animated->second;
                   }))
                Pipeline::removeMode(Pipeline::Mode::TEXMAT, nodeOptions.shader.modes); // moves no texture
            std::erase_if(uvSets, missing);
        }

        vsg::ref_ptr<vsg::Node> handleGeometry(const NifVsg::NiGeometry& niGeometry)
        {
            if (niGeometry.mData.empty())
                return {};

            const NifVsg::NiGeometryData& data = *niGeometry.mData.getPtr();
            handleGeometryControllers(niGeometry.mController, data.mVertices.size());

            vsg::DataList dataList;
            dataList.reserve(!data.mVertices.empty() + !data.mNormals.empty() + !data.mColors.empty() + data.mUVList.size()
                + (!niGeometry.mSkin.empty()) * 2);

            static_assert(static_cast<int>(Pipeline::Mode::VERTEX) == 0);
            if (!data.mVertices.empty())
                dataList.emplace_back(copyModeArray<vsg::vec3Array>(data.mVertices, Pipeline::Mode::VERTEX));

            static_assert(static_cast<int>(Pipeline::Mode::NORMAL) == 1);
            if (!data.mNormals.empty())
            {
                dataList.emplace_back(copyModeArray<vsg::vec3Array>(data.mNormals, Pipeline::Mode::NORMAL));
                vsgUtil::setID(*dataList.back(), static_cast<int>(Pipeline::Mode::NORMAL));
            }

            static_assert(static_cast<int>(Pipeline::Mode::COLOR) == 2);
            if (!data.mColors.empty())
                dataList.emplace_back(copyModeArray<vsg::vec4Array>(data.mColors, Pipeline::Mode::COLOR));

            static_assert(static_cast<int>(Pipeline::Mode::SKIN) == 3);
            if (!niGeometry.mSkin.empty())
            {
                auto weights = vsg::vec4Array::create(data.mVertices.size());
                auto boneIndices = vsg::vec4Array::create(data.mVertices.size());
                handleSkin(*niGeometry.mSkin.getPtr(), boneIndices, weights);
                dataList.emplace_back(boneIndices);
                dataList.emplace_back(weights);
            }

            auto& nodeOptions = getNodeOptions();
            static_assert(static_cast<int>(Pipeline::Mode::TEXCOORD) == 4);
            for (size_t uvSet = 0; uvSet < data.mUVList.size(); ++uvSet)
                dataList.emplace_back(
                    copyModeArray<vsg::vec2Array>(data.mUVList[uvSet], Pipeline::Mode::TEXCOORD));
            nodeOptions.numUvSets = data.mUVList.size();
            if (data.mUVList.empty() && hasTextures(nodeOptions))
            {
                // The shaders can't draw a texture without coordinates
                nodeOptions.shader.addMode(Pipeline::Mode::TEXCOORD);
                nodeOptions.numUvSets = 1;
                dataList.emplace_back(vsg::vec2Array::create(data.mVertices.size()));
            }
            replaceMissingUvSets(nodeOptions);
            // Without the property, the vertex colors replace the ambient and diffuse color
            if (!data.mColors.empty() && !nodeOptions.vertexColorProperty)
                nodeOptions.colorMode = 2;
            addGlowMesh(nodeOptions, data.mVertices);
            addMeshBounds(nodeOptions, data.mVertices);

            auto& topology = nodeOptions.primitiveTopology;
            auto geom = vsg::VertexIndexDraw::create();
            geom->assignArrays(dataList);
            vsg::ref_ptr<vsg::ushortArray> indices;
            if ((niGeometry.recType == NifVsg::RC_NiTriShape || niGeometry.recType == NifVsg::RC_BSLODTriShape)
                && data.recType == NifVsg::RC_NiTriShapeData)
            {
                auto triangles = static_cast<const NifVsg::NiTriShapeData&>(data).mTriangles;
                if (triangles.empty())
                    return {};
                indices = copyArray<vsg::ushortArray>(triangles);
                // The parts of a transparent mesh are visible through each other, so they keep their order
                if (!nodeOptions.blend && niGeometry.mSkin.empty() && !data.mVertices.empty())
                    vsgUtil::sortTriangles(*indices, static_cast<const vsg::vec3Array&>(*dataList[0]));
            }
            else if (niGeometry.recType == NifVsg::RC_NiTriStrips && data.recType == NifVsg::RC_NiTriStripsData)
            {
                auto triStrips = static_cast<const NifVsg::NiTriStripsData&>(data);
                std::vector<unsigned short> mergedIndices;
                for (const auto& strip : triStrips.mStrips)
                {
                    if (strip.size() < 3)
                        continue;
                    mergedIndices.insert(mergedIndices.end(), strip.begin(), strip.end());
                }
                if (mergedIndices.empty())
                    return {};
                indices = copyArray<vsg::ushortArray>(mergedIndices);
                topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            }
            else if (niGeometry.recType == NifVsg::RC_NiLines && data.recType == NifVsg::RC_NiLinesData)
            {
                const auto& line = static_cast<const NifVsg::NiLinesData&>(data).mLines;
                if (line.empty())
                    return {};
                indices = copyArray<vsg::ushortArray>(line);
                topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            }
            else
                return {};

            geom->instanceCount = 1;
            geom->indexCount = indices->size();
            geom->assignIndices(indices);

            auto sg = createStateGroup(geom);
            if (nodeOptions.depthSorted)
            {
                // Alpha sorting uses the calculated bounding sphere centre.
                return vsg::DepthSorted::create(mDepthSortedBin, vsgUtil::getBounds(sg), sg);
            }
            return sg;
        }

        vsg::ref_ptr<vsg::Node> handleParticleSystemController(
            const NifVsg::NiParticles& particles, const NifVsg::NiParticleSystemController& partctrl)
        {
            if (particles.mData.empty() || particles.mData->recType != NifVsg::RC_NiParticlesData)
                return {};
            auto particledata = static_cast<const NifVsg::NiParticlesData&>(*particles.mData.getPtr());
            size_t maxParticles = particledata.mNumParticles;
            if (maxParticles == 0)
                return {};

            auto sw = vsg::Switch::create();
            auto particleArray = vsg::Array<Pipeline::Data::Particle>::create(maxParticles);
            particleArray->properties.dataVariance = vsg::DataVariance::DYNAMIC_DATA;

            handleInitialParticles(*particleArray, particledata, partctrl);

            auto particlesDescriptor = vsg::DescriptorBuffer::create(
                particleArray, Pipeline::Descriptors::PARTICLE_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            addModeDescriptor(particlesDescriptor, Pipeline::Mode::PARTICLE);

            auto maxLifetime = ParticleSystem::calculateMaxLifetime(partctrl);
            Pipeline::Data::SimulateArgs args{};
            args.emit = handleEmitterData(partctrl);
            args.size.defaultSize = partctrl.mInitialSize;
            vsg::ref_ptr<vsg::Data> colorCurve;
            auto affectors = partctrl.mModifier;
            Pipeline::ParticleModeFlags modes{};
            // There is only room for one force, but winds without decay can simply be added up
            vsg::vec3 windSum;
            int winds = 0;
            bool otherGravity = false;
            for (auto gravity = partctrl.mModifier; !gravity.empty(); gravity = gravity->mNext)
            {
                if (gravity->recType != NifVsg::RC_NiGravity)
                    continue;
                const auto& gr = static_cast<const NifVsg::NiGravity&>(*gravity.getPtr());
                if (gr.mType == NifVsg::ForceType::Wind && gr.mDecay == 0.f)
                {
                    windSum += vsg::normalize(toVsg(gr.mDirection)) * gr.mForce;
                    ++winds;
                }
                else
                    otherGravity = true;
            }
            const bool combineWinds = winds > 1 && !otherGravity;
            for (; !affectors.empty(); affectors = affectors->mNext)
            {
                if (affectors->recType == NifVsg::RC_NiParticleGrowFade)
                {
                    const auto& gf = static_cast<const NifVsg::NiParticleGrowFade&>(*affectors.getPtr());
                    args.size = { gf.mGrowTime, gf.mFadeTime, partctrl.mInitialSize, 0 };
                    modes |= Pipeline::ParticleMode_Size;
                }
                else if (affectors->recType == NifVsg::RC_NiGravity)
                {
                    const auto& gr = static_cast<const NifVsg::NiGravity&>(*affectors.getPtr());
                    if (combineWinds)
                    {
                        const float force = vsg::length(windSum);
                        const vsg::vec3 direction = force > 0.f ? windSum / force : vsg::vec3(0.f, 0.f, 1.f);
                        args.gravity = { .positionDecay={ toVsg(gr.mPosition), 0.f }, .directionForce={ direction, force*1.6f } };
                    }
                    else
                        args.gravity = { .positionDecay={ toVsg(gr.mPosition), -gr.mDecay }, .directionForce={ vsg::normalize(toVsg(gr.mDirection)), gr.mForce*1.6f } };
                    if (gr.mType == NifVsg::ForceType::Wind)
                        modes |= Pipeline::ParticleMode_GravityPlane;
                    else
                        modes |= Pipeline::ParticleMode_GravityPoint;
                }
                else if (affectors->recType == NifVsg::RC_NiParticleColorModifier)
                {
                    const auto& cl = static_cast<const NifVsg::NiParticleColorModifier&>(*affectors.getPtr());
                    if (!cl.mData.empty())
                    {
                        colorCurve = createColorCurve(*cl.mData.getPtr());
                        modes |= Pipeline::ParticleMode_Color;
                    }
                }
                else if (affectors->recType == NifVsg::RC_NiParticleRotation)
                    ; // unused
                else
                    warn("Unhandled particle modifier " + affectors->recName);
            }

            auto colliders = partctrl.mCollider;
            for (; !colliders.empty(); colliders = colliders->mNext)
            {
                if (colliders->recType == NifVsg::RC_NiPlanarCollider)
                {
                    const auto& cl = static_cast<const NifVsg::NiPlanarCollider&>(*colliders.getPtr());
                    args.collide = { .positionBounce={ toVsg(cl.mPosition), cl.mBounceFactor }, .xVectorRadius={ toVsg(cl.mXVector), cl.mExtents.x()/2 }, .yVectorRadius={ toVsg(cl.mYVector), cl.mExtents.y()/2 }, .plane={ toVsg(cl.mPlaneNormal), cl.mPlaneDistance } };
                    modes |= Pipeline::ParticleMode_CollidePlane;
                }
                else if (colliders->recType == NifVsg::RC_NiSphericalCollider)
                {
                    ;//const auto& cl = static_cast<const NifVsg::NiSphericalCollider&>(*colliders.getPtr());
                }
                else
                    warn("Unhandled particle collider " + colliders->recName);
            }

            auto frameArgsData = vsg::Value<Pipeline::Data::FrameArgs>::create();
            auto frameArgsDescriptor = vsg::DescriptorBuffer::create(
                frameArgsData, Pipeline::Descriptors::FRAME_ARGS_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            auto argsValue = vsg::Value<Pipeline::Data::SimulateArgs>::create(args);
            share(argsValue);
            auto argsDescriptor = vsg::DescriptorBuffer::create(
                argsValue, Pipeline::Descriptors::SIMULATE_ARGS_BINDING, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            share(argsDescriptor);
            vsg::Descriptors descriptors{ argsDescriptor, frameArgsDescriptor, particlesDescriptor };
            {
                if (!colorCurve)
                {
                    static const auto dummyColorCurve = vsg::vec4Array::create(1, vsg::Data::Properties(VK_FORMAT_R32G32B32A32_SFLOAT));
                    colorCurve = dummyColorCurve;
                }
                auto sampler = mBuilder.createSampler();
                sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                share(sampler);
                descriptors.emplace_back(vsg::DescriptorImage::create(sampler, colorCurve, Pipeline::Descriptors::COLOR_CURVE_BINDING));
            }

            auto& nodeOptions = getNodeOptions();
            nodeOptions.numUvSets = 1;
            nodeOptions.primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            nodeOptions.cullMode = VK_CULL_MODE_NONE;
            // The color of the particle is also its alpha, the one of the material has no effect
            if (!nodeOptions.vertexColorProperty)
                nodeOptions.colorMode = 2;
            bool worldSpace = !(nodeOptions.animFlags & NifVsg::NiNode::ParticleFlag_LocalSpace);
            if (worldSpace)
                modes |= Pipeline::ParticleMode_WorldSpace;

            auto bindComputePipeline = mBuilder.particle->getOrCreate(modes);
            auto computeBds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_COMPUTE, bindComputePipeline->pipeline->layout, Pipeline::TEXTURE_SET, descriptors);
            auto computeGroup = vsg::Commands::create(); // vsg::StateGroup::create();
            computeGroup->children = {
                bindComputePipeline,
                computeBds,
                createParticleDispatch(maxParticles)
            };

            auto draw = vsg::Draw::create(maxParticles * 6, 1, 0, 0);
            auto drawGroup = createStateGroup(draw);
            drawGroup->prototypeArrayState = sNullArrayState;
            double maxRadius = ParticleSystem::calculateRadius(partctrl);
            vsg::dsphere bound(vsg::dvec3(), maxRadius);

            sw->children = {
                { vsg::MASK_ALL, vsg::DepthSorted::create(mDepthSortedBin, bound, drawGroup) },
                { vsg::MASK_ALL, vsg::DepthSorted::create(mComputeBin, bound, computeGroup) }
            };

            auto ctrl = ParticleSystem::create(partctrl, particles.recIndex, worldSpace);
            setup(partctrl, *ctrl, *frameArgsData);

            auto cullCtrl = Anim::CullParticles::create();
            cullCtrl->active = ctrl->active;
            cullCtrl->maxLifetime = maxLifetime;
            cullCtrl->drawIndex = 0;
            cullCtrl->dispatchIndex = 1;
            setup(partctrl, *cullCtrl, *sw);

            addAnimContents(Anim::Contents::Particles | Anim::Contents::DynamicBounds);
            return vsg::CullNode::create(bound, sw);
        }

        vsg::ref_ptr<vsg::Node> handleParticles(const NifVsg::NiParticles& particles)
        {
            const NifVsg::NiParticleSystemController* partctrl = nullptr;
            callActiveControllers(particles.mController, [&partctrl](auto& ctrl) {
                if (ctrl.recType == NifVsg::RC_NiParticleSystemController || ctrl.recType == NifVsg::RC_NiBSPArrayController)
                    partctrl = &static_cast<const NifVsg::NiParticleSystemController&>(ctrl);
            });
            if (partctrl)
            {
                if (!particles.mData.empty())
                    addGlowParticles(getNodeOptions(), *particles.mData.getPtr());
                return handleParticleSystemController(particles, *partctrl);
            }
            return {};
        }

        void handleFlipController(const NifVsg::NiFlipController& flipctrl)
        {
            auto& stateSwitch = getNodeOptions().stateSwitch = vsg::StateSwitch::create();
            auto ctrl = Anim::StateSwitch::create();
            ctrl->index = Anim::make_channel<FlipChannel>(flipctrl.mDelta, flipctrl.mSources.size());
            setup(flipctrl, *ctrl, *stateSwitch);
        }

        // A texture that is inside the model. Mipmaps are generated.
        vsg::ref_ptr<vsg::Data> handleInternalTexture(const NifVsg::NiPixelData& pixelData)
        {
            using Format = NifVsg::NiPixelFormat::Format;
            const Format format = pixelData.mPixelFormat.mFormat;
            const bool palette = format == Format::Palette || format == Format::PaletteAlpha;
            if (!palette && format != Format::RGB && format != Format::RGBA)
            {
                warn("Unhandled internal pixel format " + std::to_string(static_cast<int>(format)));
                return {};
            }
            if (pixelData.mMipmaps.empty())
                return {};

            const auto& level = pixelData.mMipmaps.front();
            const size_t count = static_cast<size_t>(level.mWidth) * level.mHeight;
            const size_t bytes = palette ? 1 : format == Format::RGBA ? 4 : 3;
            if (count == 0 || level.mOffset + count * bytes > pixelData.mData.size()
                || (palette && pixelData.mPalette.empty()))
            {
                warn("Invalid internal texture");
                return {};
            }

            auto image = vsg::ubvec4Array2D::create(
                level.mWidth, level.mHeight, vsg::Data::Properties{ VK_FORMAT_R8G8B8A8_UNORM });
            const uint8_t* source = pixelData.mData.data() + level.mOffset;
            for (vsg::ubvec4& pixel : *image)
            {
                if (palette)
                {
                    const uint32_t color = pixelData.mPalette->mColors[*source];
                    pixel.set(color & 0xff, (color >> 8) & 0xff, (color >> 16) & 0xff,
                        format == Format::PaletteAlpha ? color >> 24 : 0xff);
                }
                else
                    pixel.set(source[0], source[1], source[2], format == Format::RGBA ? source[3] : 0xff);
                source += bytes;
            }
            return image;
        }

        vsg::ref_ptr<vsg::Sampler> createSampler(int clamp)
        {
            auto sampler = mBuilder.createSampler();
            sampler->addressModeU
                = (clamp >> 1) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sampler->addressModeV
                = clamp & 0x1 ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            return sampler;
        }

        vsg::ref_ptr<vsg::DescriptorImage> handleTextureFile(const std::string& file, int clamp, uint32_t binding)
        {
            auto sampler = createSampler(clamp);
            const Misc::LoadOnce::Lock lock(sLoadingTextures, Misc::StringUtils::lowerCase(file));
            // Look for a texture that is still in use first, because its pixels are released after the upload
            if (auto image = vsgUtil::findTextureImage(file))
                return vsgUtil::sharedDescriptorImage(mOptions.sharedObjects, sampler, image, binding);
            auto data = vsgUtil::readImage(file, mImageOptions);
            return vsgUtil::sharedTextureDescriptorImage(mOptions.sharedObjects, sampler, data, binding, file);
        }

        vsg::ref_ptr<vsg::DescriptorImage> handleTexture(const NifVsg::NiSourceTexture& st, int clamp, uint32_t binding)
        {
            if (st.mExternal || st.mData.empty())
                return handleTextureFile(st.mFile, clamp, binding);
            auto data = handleInternalTexture(*st.mData.getPtr());
            if (!data)
                return {};
            auto sampler = createSampler(clamp);
            return vsgUtil::sharedDescriptorImage(mOptions.sharedObjects, sampler, data, binding);
        }

        // Uses the sampler and the UV set of the diffuse texture
        vsg::ref_ptr<vsg::DescriptorImage> handleAutoMap(const std::string& path, int clamp, uint32_t binding, bool normalMap)
        {
            if (normalMap)
            {
                std::lock_guard lock(sNormalMapVerdictsMutex);
                const auto found = sNormalMapVerdicts.find(path);
                if (found != sNormalMapVerdicts.end() && !found->second)
                    return {};
            }
            auto sampler = createSampler(clamp);
            const Misc::LoadOnce::Lock lock(sLoadingTextures, Misc::StringUtils::lowerCase(path));
            if (auto image = vsgUtil::findTextureImage(path))
                return vsgUtil::sharedDescriptorImage(mOptions.sharedObjects, sampler, image, binding);
            auto data = vsgUtil::readOptionalImage(path, mImageOptions);
            if (!data)
                return {};
            if (normalMap)
            {
                const bool plausible = vsgUtil::plausibleNormalMap(*data);
                bool first = false;
                {
                    std::lock_guard lock(sNormalMapVerdictsMutex);
                    first = sNormalMapVerdicts.emplace(path, plausible).second;
                }
                if (!plausible)
                {
                    if (first)
                        warn(path + " is not a normal map, skipped");
                    return {};
                }
            }
            return vsgUtil::sharedTextureDescriptorImage(mOptions.sharedObjects, sampler, data, binding, path);
        }

        void addAutoMaps(const NifVsg::NiTexturingProperty& texprop, vsg::Descriptors& textures, NodeOptions& nodeOptions)
        {
            if (!mAutoMaps.vfs || !mAutoMaps.exists || (!mAutoMaps.normalMaps && !mAutoMaps.specularMaps))
                return;
            if (texprop.mTextures.size() <= NifVsg::NiTexturingProperty::BaseTexture)
                return;
            const auto& base = texprop.mTextures[NifVsg::NiTexturingProperty::BaseTexture];
            if (!base.mEnabled || base.mSourceTexture.empty() || !nodeOptions.shader.hasMode(Pipeline::Mode::DIFFUSE_MAP))
                return;
            const NifVsg::NiSourceTexture& source = *base.mSourceTexture.getPtr();
            if ((!source.mExternal && !source.mData.empty()) || source.mFile.empty())
                return; // inside the model, so there is no file name
            const std::string diffusePath
                = Misc::ResourceHelpers::correctResourcePath("textures", source.mFile, mAutoMaps.vfs);
            if (mAutoMaps.normalMaps)
            {
                std::string bumpPath;
                if (texprop.mTextures.size() > NifVsg::NiTexturingProperty::BumpTexture)
                {
                    const auto& bump = texprop.mTextures[NifVsg::NiTexturingProperty::BumpTexture];
                    if (bump.mEnabled && !bump.mSourceTexture.empty())
                        bumpPath = Misc::ResourceHelpers::correctResourcePath(
                            "textures", bump.mSourceTexture.getPtr()->mFile, mAutoMaps.vfs);
                }
                std::string path = Misc::ResourceHelpers::autoMapPath(diffusePath, mAutoMaps.normalHeightPattern);
                const bool height = !path.empty() && mAutoMaps.exists(path);
                if (!height)
                    path = Misc::ResourceHelpers::autoMapPath(diffusePath, mAutoMaps.normalPattern);
                if (!path.empty() && path != bumpPath && mAutoMaps.exists(path))
                {
                    if (auto descriptor = handleAutoMap(path, base.mClamp, Pipeline::Descriptors::NORMAL_UNIT, true))
                    {
                        nodeOptions.shader.addMode(Pipeline::Mode::NORMAL_MAP);
                        if (height)
                            nodeOptions.shader.addMode(Pipeline::Mode::PARALLAX);
                        textures.emplace_back(descriptor);
                    }
                }
            }
            if (mAutoMaps.specularMaps)
            {
                const std::string path = Misc::ResourceHelpers::autoMapPath(diffusePath, mAutoMaps.specularPattern);
                if (!path.empty() && mAutoMaps.exists(path))
                {
                    if (auto descriptor = handleAutoMap(path, base.mClamp, Pipeline::Descriptors::SPECULAR_UNIT, false))
                    {
                        nodeOptions.shader.addMode(Pipeline::Mode::SPECULAR_MAP);
                        textures.emplace_back(descriptor);
                    }
                }
            }
        }

        // A texture property replaces all textures of the parent node, even if it has fewer
        void clearTextures(NodeOptions& nodeOptions)
        {
            nodeOptions.textureSets.clear();
            nodeOptions.nonStandardUvSets.clear();
            nodeOptions.stateSwitch = {};
            using Pipeline::Mode;
            for (Mode mode : { Mode::DIFFUSE_MAP, Mode::DARK_MAP, Mode::DETAIL_MAP, Mode::DECAL_MAP, Mode::GLOW_MAP,
                     Mode::BUMP_MAP, Mode::NORMAL_MAP, Mode::PARALLAX, Mode::SPECULAR_MAP })
                Pipeline::removeMode(mode, nodeOptions.shader.modes);
        }

        void handleTextureProperty(const NifVsg::NiTexturingProperty& texprop)
        {
            auto& nodeOptions = getNodeOptions();
            clearTextures(nodeOptions);
            vsg::Descriptors textures;
            auto flipctrl = searchController<NifVsg::NiFlipController>(texprop.mController, NifVsg::RC_NiFlipController);
            // Smoke doesn't glow
            nodeOptions.smokeTexture = !texprop.mTextures.empty() && !texprop.mTextures[0].mSourceTexture.empty()
                && Misc::StringUtils::lowerCase(texprop.mTextures[0].mSourceTexture.getPtr()->mFile).find("smoke")
                    != std::string::npos;
            size_t i = 0;
            if (flipctrl)
            {
                handleFlipController(*flipctrl);
                i = 1;
            }
            for (; i < texprop.mTextures.size(); ++i)
            {
                if (texprop.mTextures[i].mEnabled && !texprop.mTextures[i].mSourceTexture.empty())
                {
                    Pipeline::Mode mode = Pipeline::Mode::DIFFUSE_MAP;
                    int binding = convertTextureSlot(i, mode);
                    if (binding == -1)
                    {
                        // Morrowind doesn't use gloss maps
                        if (i != NifVsg::NiTexturingProperty::GlossTexture)
                            warn("Unhandled texture stage " + std::to_string(i));
                        continue;
                    }
                    const auto& tex = texprop.mTextures[i];
                    if (tex.mUVSet != 0)
                        nodeOptions.nonStandardUvSets[binding] = tex.mUVSet;
                    if (mode == Pipeline::Mode::BUMP_MAP)
                    {
                        nodeOptions.envMapLumaBias = toVsg(texprop.mEnvMapLumaBias);
                        nodeOptions.bumpMapMatrix = toVsg(texprop.mBumpMapMatrix);
                    }
                    if (auto descriptor = handleTexture(*tex.mSourceTexture.getPtr(), tex.mClamp, binding))
                    {
                        nodeOptions.shader.addMode(mode);
                        textures.emplace_back(descriptor);
                    }
                }
            }
            if (flipctrl)
            {
                handleList(flipctrl->mSources, [this, &textures, &nodeOptions, texprop](auto& n) {
                    if (auto tex = handleTexture(n, texprop.mTextures[0].mClamp, 0))
                    {
                        nodeOptions.shader.addMode(Pipeline::Mode::DIFFUSE_MAP);
                        vsg::Descriptors textureSet{ tex };
                        std::copy(textures.begin(), textures.end(), std::back_inserter(textureSet));
                        nodeOptions.textureSets.emplace_back(textureSet);
                    }
                });
            }
            else
            {
                addAutoMaps(texprop, textures, nodeOptions);
                nodeOptions.textureSets.emplace_back(textures);
            }
        }

        // The textures of Fallout 3 models
        void handleTextureSet(const NifVsg::BSShaderTextureSet& textureSet, int clamp)
        {
            auto& nodeOptions = getNodeOptions();
            clearTextures(nodeOptions);
            vsg::Descriptors textures;
            using Type = NifVsg::BSShaderTextureSet::TextureType;
            auto addTexture = [&](Type type, uint32_t binding, Pipeline::Mode mode) {
                const auto index = static_cast<size_t>(type);
                if (index >= textureSet.mTextures.size() || textureSet.mTextures[index].empty())
                    return;
                nodeOptions.shader.addMode(mode);
                textures.emplace_back(handleTextureFile(textureSet.mTextures[index], clamp, binding));
            };
            addTexture(Type::Base, Pipeline::Descriptors::DIFFUSE_UNIT, Pipeline::Mode::DIFFUSE_MAP);
            addTexture(Type::Normal, Pipeline::Descriptors::NORMAL_UNIT, Pipeline::Mode::NORMAL_MAP);
            addTexture(Type::Glow, Pipeline::Descriptors::GLOW_UNIT, Pipeline::Mode::GLOW_MAP);
            nodeOptions.textureSets.emplace_back(textures);
        }

        void handleShaderProperty(const NifVsg::BSShaderPPLightingProperty& prop)
        {
            getNodeOptions().materialMode = Pipeline::MaterialMode::Fallout;
            if (!prop.mTextureSet.empty())
                handleTextureSet(*prop.mTextureSet.getPtr(), prop.mClamp);
        }

        void handleShaderProperty(const NifVsg::BSShaderNoLightingProperty& prop)
        {
            getNodeOptions().materialMode = Pipeline::MaterialMode::FalloutUnlit;
            if (prop.mFilename.empty())
                return;
            NifVsg::BSShaderTextureSet textureSet;
            textureSet.mTextures = { prop.mFilename };
            handleTextureSet(textureSet, prop.mClamp);
        }

        void handleMaterialProperty(const NifVsg::NiMaterialProperty& matprop)
        {
            auto& nodeOptions = getNodeOptions();
            nodeOptions.material = MaterialValue::create(Pipeline::Material::createDefault());
            auto& val = nodeOptions.material->value();
            val.diffuse = vsg::vec4(toVsg(matprop.mDiffuse), matprop.mAlpha);
            val.ambient = vsg::vec4(toVsg(matprop.mAmbient), 1.f);
            val.emissive = vsg::vec4(toVsg(matprop.mEmissive) * matprop.mEmissiveMult, 1.f);
            // Morrowind ignores the highlights of its models
            if (mNif->getVersion() > NifVsg::NIFFile::NIFVersion::VER_MW)
            {
                val.specular = vsg::vec4(toVsg(matprop.mSpecular), 1.f);
                val.shininess = matprop.mGlossiness;
            }
            if (!matprop.mController.empty())
                handleMaterialController(matprop.mController);
            else
                nodeOptions.materialController = nullptr;
        }

        void handleMaterialController(const NifVsg::NiTimeControllerPtr& ptr)
        {
            auto color = Anim::Color::create();
            callActiveControllers(ptr, [this, &color](auto& ctrl) {
                if (ctrl.recType == NifVsg::RC_NiMaterialColorController)
                {
                    auto matctrl = static_cast<const NifVsg::NiMaterialColorController&>(ctrl);
                    if (matctrl.mData.empty())
                        return;
                    auto targetColor = matctrl.mTargetColor;
                    if (targetColor == NifVsg::NiMaterialColorController::TargetColor::Specular && mNif->getVersion() <= NifVsg::NIFFile::NIFVersion::VER_MW)
                        return;
                    size_t offset = 0;
                    switch (targetColor)
                    {
                    case NifVsg::NiMaterialColorController::TargetColor::Ambient:
                    default:
                        offset = offsetof(Pipeline::Data::Material, ambient);
                        break;
                    case NifVsg::NiMaterialColorController::TargetColor::Diffuse:
                        offset = offsetof(Pipeline::Data::Material, diffuse);
                        break;
                    case NifVsg::NiMaterialColorController::TargetColor::Specular:
                        offset = offsetof(Pipeline::Data::Material, specular);
                        break;
                    case NifVsg::NiMaterialColorController::TargetColor::Emissive:
                        offset = offsetof(Pipeline::Data::Material, emissive);
                        break;
                    }
                    color->colorOffset = offset;
                    color->color = handleKeyframes<vsg::vec3>(matctrl, matctrl.mData->mKeyList);
                    setHints(matctrl, color->hints);
                }
                else if (ctrl.recType == NifVsg::RC_NiAlphaController)
                {
                    auto alphactrl = static_cast<const NifVsg::NiAlphaController&>(ctrl);
                    if (alphactrl.mData.empty())
                        return;
                    color->alphaOffset = offsetof(Pipeline::Data::Material, diffuse);
                    color->alpha = handleKeyframes<float>(alphactrl, alphactrl.mData->mKeyList);
                    setHints(alphactrl, color->hints);
                }
            });
            addAnimContents();
            getNodeOptions().materialController = color;
        }

        void handleAlphaProperty(const NifVsg::NiAlphaProperty& alpha)
        {
            auto& options = getNodeOptions();
            options.blend = alpha.useAlphaBlending();
            if (options.blend)
            {
                options.srcBlendFactor = options.srcAlphaBlendFactor = convertBlendFactor(alpha.sourceBlendMode());
                options.dstBlendFactor = options.dstAlphaBlendFactor = convertBlendFactor(alpha.destinationBlendMode());
                if (/* d3d_8_1_compat && */ options.dstBlendFactor == VK_BLEND_FACTOR_DST_ALPHA)
                    options.dstBlendFactor = options.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                options.depthSorted = !alpha.noSorter();
            }
            if (alpha.useAlphaTesting())
            {
                options.alphaTestMode = alpha.alphaTestMode();
                options.alphaTestCutoff = alpha.mThreshold / 255.f;
            }
            else
                options.alphaTestMode = 0;
        }

        void handleStencilProperty(const NifVsg::NiStencilProperty& stencilprop)
        {
            auto& nodeOptions = getNodeOptions();
            nodeOptions.frontFace
                = stencilprop.mDrawMode == NifVsg::NiStencilProperty::DrawMode::Clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
            nodeOptions.cullMode = stencilprop.mDrawMode == NifVsg::NiStencilProperty::DrawMode::Both ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
        }

        void handleWireframeProperty(const NifVsg::NiWireframeProperty& wireprop)
        {
            getNodeOptions().polygonMode = wireprop.mEnable ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        }

        void handleZBufferProperty(const NifVsg::NiZBufferProperty& zprop)
        {
            auto& nodeOptions = getNodeOptions();
            nodeOptions.depthTest = zprop.depthTest();
            nodeOptions.depthWrite = zprop.depthWrite();
            // if (!mw_compat) nodeOptions.depthFunc =
        }

        void handleVertexColorProperty(const NifVsg::NiVertexColorProperty& vertprop)
        {
            // Vertex mode 0: ignored, 1: emissive, 2: ambient and diffuse. The last one has no effect if the
            // lighting mode is emissive only.
            auto vertmode = static_cast<int>(vertprop.mVertexMode);
            const bool emissiveLighting = static_cast<int>(vertprop.mLightingMode) == 0;
            if (vertmode == 2 && emissiveLighting)
                vertmode = 0;
            auto& options = getNodeOptions();
            options.colorMode = vertmode;
            options.vertexColorProperty = true;
            options.emissiveLightingMode = emissiveLighting;
        }

        void handleSpecularProperty(const NifVsg::NiSpecularProperty& specprop)
        {
            getNodeOptions().specularEnabled = specprop.mEnable;
        }

        void handleProperty(const NifVsg::NiProperty& property)
        {
            switch (property.recType)
            {
                case NifVsg::RC_NiStencilProperty:
                    handleStencilProperty(static_cast<const NifVsg::NiStencilProperty&>(property));
                    break;
                case NifVsg::RC_NiWireframeProperty:
                    handleWireframeProperty(static_cast<const NifVsg::NiWireframeProperty&>(property));
                    break;
                case NifVsg::RC_NiZBufferProperty:
                    handleZBufferProperty(static_cast<const NifVsg::NiZBufferProperty&>(property));
                    break;
                case NifVsg::RC_NiAlphaProperty:
                    handleAlphaProperty(static_cast<const NifVsg::NiAlphaProperty&>(property));
                    break;
                case NifVsg::RC_NiMaterialProperty:
                    handleMaterialProperty(static_cast<const NifVsg::NiMaterialProperty&>(property));
                    break;
                case NifVsg::RC_NiVertexColorProperty:
                    handleVertexColorProperty(static_cast<const NifVsg::NiVertexColorProperty&>(property));
                    break;
                case NifVsg::RC_NiSpecularProperty:
                    handleSpecularProperty(static_cast<const NifVsg::NiSpecularProperty&>(property));
                    break;
                case NifVsg::RC_NiTexturingProperty:
                    handleTextureProperty(static_cast<const NifVsg::NiTexturingProperty&>(property));
                    break;
                case NifVsg::RC_BSShaderPPLightingProperty:
                    handleShaderProperty(static_cast<const NifVsg::BSShaderPPLightingProperty&>(property));
                    break;
                case NifVsg::RC_BSShaderNoLightingProperty:
                    handleShaderProperty(static_cast<const NifVsg::BSShaderNoLightingProperty&>(property));
                    break;
                default:
                    break;
            }
        }

        vsg::ref_ptr<vsg::Data> createMaterialData()
        {
            auto& options = getNodeOptions();
            vsg::ref_ptr<MaterialValue> data;
            if (options.material && !Pipeline::Material::isDefault(*options.material))
                data = MaterialValue::create(*options.material);
            else
                data = MaterialValue::create(Pipeline::Material::createDefault());
            auto& material = data->value();
            material.alphaTestCutoff = options.alphaTestCutoff;
            if (options.shader.hasMode(Pipeline::Mode::BUMP_MAP))
            {
                material.envMapLumaBias = options.envMapLumaBias;
                material.bumpMapMatrix = options.bumpMapMatrix;
            }
            if (!options.specularEnabled)
                material.specular = vsg::vec4(0.f, 0.f, 0.f, 0.f);
            if (options.emissiveLightingMode)
            {
                // Emissive only, but keep the alpha
                material.diffuse = vsg::vec4(0.f, 0.f, 0.f, material.diffuse.a);
                material.ambient = vsg::vec4(0.f, 0.f, 0.f, 0.f);
            }
            if (mOverride && mOverride->materialData)
                mOverride->materialData(data->value());
            // if (isDefault) return {}; // Increases shader variations.
            return data;
        }

        vsg::ref_ptr<vsg::DescriptorBuffer> getMaterialDescriptor()
        {
            if (mOverride && mOverride->material)
                return mOverride->material;
            vsg::ref_ptr<vsg::DescriptorBuffer> descriptor;
            auto matData = createMaterialData();
            if (matData)
            {
                auto& matCtrl = getNodeOptions().materialController;
                if (matCtrl)
                    matCtrl->attachTo(*matData);
                else
                    share(matData);

                descriptor = vsg::DescriptorBuffer::create(
                    matData, Pipeline::Descriptors::MATERIAL_BINDING, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
                if (!matCtrl)
                    share(descriptor);
            }
            return descriptor;
        }

        vsg::ref_ptr<vsg::BindDescriptorSet> createBindDescriptorSet(vsg::PipelineLayout* layout, size_t i)
        {
            vsg::Descriptors descriptors;
            auto& nodeOptions = getNodeOptions();
            for (auto& descriptor : nodeOptions.descriptors)
                descriptors.emplace_back(descriptor);
            if (nodeOptions.textureSets.size() > i)
            {
                for (auto& texture : nodeOptions.textureSets[i])
                    descriptors.emplace_back(texture);
            }

            auto isDynamic = [](vsg::Descriptors& descriptors) -> bool {
                for (auto& d : descriptors)
                {
                    auto db = d->cast<vsg::DescriptorBuffer>();
                    if (db && !db->bufferInfoList.empty() && db->bufferInfoList[0]->data && db->bufferInfoList[0]->data->dynamic())
                        return true;
                }
                return false;
            };
            bool dynamic = isDynamic(descriptors);

            auto descriptorSet = vsg::DescriptorSet::create(layout->setLayouts[Pipeline::TEXTURE_SET], descriptors);
            if (!dynamic)
                share(descriptorSet);

            auto bds = vsg::BindDescriptorSet::create(
                VK_PIPELINE_BIND_POINT_GRAPHICS, layout, Pipeline::TEXTURE_SET, descriptorSet);
            // Don't share it, the value only applies to this model
            if (nodeOptions.overrideFx)
                bds->setValue("overrideFx", true);
            else if (!dynamic)
                share(bds);

            return bds;
        }

        vsg::ref_ptr<vsg::StateGroup> createStateGroup(vsg::ref_ptr<vsg::Node> child)
        {
            auto stateGroup = vsg::StateGroup::create();
            auto& options = getNodeOptions();
            if (options.materialMode == Pipeline::MaterialMode::Morrowind
                && mNif->getVersion() > NifVsg::NIFFile::NIFVersion::VER_MW)
                options.materialMode = Pipeline::MaterialMode::Specular;
            if (mOverride && mOverride->pipelineOptions)
                mOverride->pipelineOptions(options);
            if (auto mat = getMaterialDescriptor())
                addModeDescriptor(mat, Pipeline::Mode::MATERIAL);
            // See Pipeline::TransparentBin
            options.blendedPart = options.blend && options.depthWrite && options.depthSorted ? Pipeline::BlendedPart::Solid
                                                                                            : Pipeline::BlendedPart::Both;
            auto bindGraphicsPipeline = mBuilder.graphics->getOrCreate(options);
            vsg::ref_ptr<vsg::PipelineLayout> layout = bindGraphicsPipeline->pipeline->layout;
            vsg::ref_ptr<vsg::StateCommand> descriptorState;
            if (options.stateSwitch)
            {
                auto stateSwitch = vsg::StateSwitch::create(*options.stateSwitch);
                for (size_t i = 0; i < options.textureSets.size(); ++i)
                {
                    auto bds = createBindDescriptorSet(layout, i);
                    stateSwitch->add(vsg::boolToMask(i == 0), bds);
                    stateSwitch->slot = bds->slot;
                }
                descriptorState = stateSwitch;
            }
            else
                descriptorState = createBindDescriptorSet(layout, 0);
            stateGroup->children = { child };
            stateGroup->stateCommands = { bindGraphicsPipeline, descriptorState };
            return stateGroup;
        }

        void setHints(const NifVsg::NiTimeController& nictrl, Anim::Controller::Hints& hints)
        {
            hints.duration = std::max(hints.duration, nictrl.mTimeStop);
            auto& nodeOptions = getNodeOptions();
            hints.autoPlay = nodeOptions.animFlags & NifVsg::NiNode::AnimFlag_AutoPlay;
            hints.phaseGroup = nodeOptions.phaseGroup;
            hints.needsTime = true;
        }

        void addAnimContents(int c = Anim::Contents::Controllers) { mContents.add(c); }

        template <class Ctrl, class Target>
        void setup(const NifVsg::NiTimeController& nictrl, Ctrl& controller, Target& target)
        {
            setHints(nictrl, controller.hints);
            controller.attachTo(target);
            addAnimContents();
        }

        // Marks the node as moving, see Anim::Transform::mayMove
        void handleTransformControllers(const NifVsg::NiTimeControllerPtr controller, Anim::Transform& transform)
        {
            callActiveControllers(controller, [this, &transform](auto& ctrl) {
                if (ctrl.recType == NifVsg::RC_NiKeyframeController)
                {
                    if (auto keyctrl = handleKeyframeController(static_cast<const NifVsg::NiKeyframeController&>(ctrl)))
                    {
                        setup(ctrl, *keyctrl, transform);
                        addAnimContents(Anim::Contents::TransformControllers);
                        transform.mayMove = true;
                    }
                }
                else if (ctrl.recType == NifVsg::RC_NiPathController)
                {
                    if (auto pathctrl = handlePathController(static_cast<const NifVsg::NiPathController&>(ctrl)))
                    {
                        setup(ctrl, *pathctrl, transform);
                        addAnimContents(Anim::Contents::TransformControllers);
                        transform.mayMove = true;
                    }
                }
                else if (ctrl.recType == NifVsg::RC_NiRollController)
                {
                    if (auto rollctrl = handleRollController(static_cast<const NifVsg::NiRollController&>(ctrl)))
                    {
                        setup(ctrl, *rollctrl, transform);
                        addAnimContents(Anim::Contents::TransformControllers);
                        transform.mayMove = true;
                    }
                }
            });
        }

        void handleUVController(const NifVsg::NiUVController& uvctrl)
        {
            if (uvctrl.mData.empty())
                return;
            auto ctrl = Anim::TexMat::create();
            for (int i = 0; i < 2; ++i)
            {
                ctrl->translate[i] = handleKeyframes<float>(uvctrl, uvctrl.mData->mKeyList[i], { 0.f });
                ctrl->scale[i] = handleKeyframes<float>(uvctrl, uvctrl.mData->mKeyList[i + 2], { 1.f });
            }

            if (uvctrl.mUvSet != 0)
                getNodeOptions().nonStandardUvSets[Pipeline::Descriptors::TEXMAT_BINDING] = uvctrl.mUvSet;
            auto matrix = vsg::mat4Value::create();
            setup(uvctrl, *ctrl, *matrix);
            auto descriptor = vsg::DescriptorBuffer::create(
                matrix, Pipeline::Descriptors::TEXMAT_BINDING, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            addModeDescriptor(descriptor, Pipeline::Mode::TEXMAT);
        }

        void handleGeomMorpherController(const NifVsg::NiGeomMorpherController& morpher, size_t numVertices)
        {
            if (morpher.mData.empty())
                return;
            const auto& morphs = morpher.mData->mMorphs;
            if (morphs.empty())
                return;
            size_t numMorphs = morphs.size();
            auto array = vsg::vec4Array::create(numMorphs * numVertices);
            for (size_t vertex = 0; vertex < numVertices; ++vertex)
            {
                for (size_t j = 0; j < numMorphs; ++j)
                {
                    if (vertex < std::min(numVertices, morphs[j].mVertices.size()))
                        (*array)[vertex * numMorphs + j]
                            = vsg::vec4(toVsg(morphs[j].mVertices[vertex]), static_cast<float>(numMorphs));
                }
            }

            getNodeOptions().descriptors.emplace_back(vsg::DescriptorBuffer::create(
                array, Pipeline::Descriptors::MORPH_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER));

            auto weights = vsg::floatArray::create(numMorphs, 0.f);
            auto ctrl = Anim::Morph::create();
            ctrl->weights.resize(numMorphs);
            for (size_t i = 0; i < numMorphs; ++i)
            {
                float defaultWeight = i == 0 ? 1.f : 0.f; // i<relativeTargets
                weights->at(i) = defaultWeight;
                ctrl->weights[i] = handleKeyframes<float>(morpher, morphs[i].mKeyFrames, defaultWeight);
            }
            auto weightsDescriptor = vsg::DescriptorBuffer::create(
                weights, Pipeline::Descriptors::MORPH_WEIGHTS_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            setup(morpher, *ctrl, *weights);
            addModeDescriptor(weightsDescriptor, Pipeline::Mode::MORPH);
        }

        void handleGeometryControllers(const NifVsg::NiTimeControllerPtr controller, size_t numVertices)
        {
            callActiveControllers(controller, [this, &numVertices](auto& ctrl) {
                if (ctrl.recType == NifVsg::RC_NiUVController)
                    handleUVController(static_cast<const NifVsg::NiUVController&>(ctrl));
                else if (ctrl.recType == NifVsg::RC_NiGeomMorpherController)
                    handleGeomMorpherController(static_cast<const NifVsg::NiGeomMorpherController&>(ctrl), numVertices);
            });
        }

        void handleVisController(const NifVsg::NiVisController& visctrl, vsg::Switch& sw)
        {
            auto ctrl = Anim::Switch::create(Anim::make_channel<VisChannel>(visctrl.mData->mKeys));
            setup(visctrl, *ctrl, sw);
        }

        bool filterMatches(const std::string& nodeName)
        {
            return Misc::StringUtils::ciCompareLen(nodeName, mSkinFilter, mSkinFilter.size()) == 0
                || Misc::StringUtils::ciCompareLen(nodeName, mSkinFilter2, mSkinFilter2.size()) == 0;
        }

        void handleEffect(const NifVsg::NiAVObject& nifNode)
        {
            if (nifNode.recType != NifVsg::RC_NiTextureEffect)
            {
                warn("Unhandled effect " + nifNode.recName);
                return;
            }

            auto& textureEffect = static_cast<const NifVsg::NiTextureEffect&>(nifNode);
            if (textureEffect.mTextureType != NifVsg::NiTextureEffect::TextureType::EnvironmentMap)
            {
                warn("Unhandled NiTextureEffect type " + std::to_string(static_cast<int>(textureEffect.mTextureType)));
                return;
            }
            if (textureEffect.mTexture.empty())
                return;
            // The shader only knows sphere maps
            if (textureEffect.mCoordGenType != NifVsg::NiTextureEffect::CoordGenType::SphereMap)
                warn("Unhandled NiTextureEffect coordinates "
                    + std::to_string(static_cast<int>(textureEffect.mCoordGenType)));

            if (auto descriptor = handleTexture(
                    *textureEffect.mTexture.getPtr(), textureEffect.mClampMode, Pipeline::Descriptors::ENV_UNIT))
                addModeDescriptor(descriptor, Pipeline::Mode::ENV_MAP);
        }

        void handleEffects(const NifVsg::NiAVObjectList& effects)
        {
            handleList(effects, [this](auto& n) { handleEffect(n); });
        }

        void handleProperties(const NifVsg::NiPropertyList& props)
        {
            handleList(props, [this](auto& n) { handleProperty(n); });
        }

        // The particle texture of a spell replaces the first texture of the root node, and only where the same
        // record is used
        void handleOverrideFx(const NifVsg::NiAVObject& nifNode)
        {
            handleList(nifNode.mProperties, [this, &nifNode](const NifVsg::NiProperty& prop) {
                if (prop.recType != NifVsg::RC_NiTexturingProperty)
                    return;
                if (nifNode.mParents.empty() && !mFoundFirstRootTexturingProperty)
                {
                    mFirstRootTextureIndex = prop.recIndex;
                    mFoundFirstRootTexturingProperty = true;
                }
                else if (prop.recIndex == mFirstRootTextureIndex)
                    getNodeOptions().overrideFx = true;
            });
        }

        vsg::ref_ptr<vsg::Node> handleNiNodeChildren(
            const NifVsg::NiAVObjectList& children, vsg::ref_ptr<vsg::Group> group, bool hasMarkers, bool skipMeshes)
        {
            vsg::Group::Children vsgchildren;
            for (size_t i = 0; i < children.size(); ++i)
            {
                if (children[i].empty() || Misc::StringUtils::ciEqual(children[i]->mName, "Bounding Box"))
                    continue;
                if (auto child = handleNode(*children[i].getPtr(), hasMarkers, skipMeshes))
                    vsgchildren.emplace_back(child);
            }
            if (group)
                std::copy(vsgchildren.begin(), vsgchildren.end(), std::back_inserter(group->children));
            else if (!vsgchildren.empty())
                return vsgUtil::getNode(vsgchildren);
            return {};
        }

        template <class T>
        vsg::ref_ptr<T> createGroup(const NifVsg::NiAVObject& nifNode) const
        {
            auto node = T::create();
            vsgUtil::setName(*node, std::string(nifNode.mName));
            vsgUtil::setID(*node, nifNode.recIndex);
            return node;
        }

        vsg::ref_ptr<Anim::Transform> handleTransform(const NifVsg::NiAVObject& nifNode)
        {
            auto trans = createGroup<Anim::Transform>(nifNode);
            convertTrafo(*trans, nifNode.mTransform);
            handleTransformControllers(nifNode.mController, *trans);
            return trans;
        }

        void handleAnimFlags(const NifVsg::NiAVObject& nifNode)
        {
            if (nifNode.recType == NifVsg::RC_NiBSAnimationNode || nifNode.recType == NifVsg::RC_NiBSParticleNode)
            {
                auto& nodeOptions = getNodeOptions();
                nodeOptions.animFlags = nifNode.mFlags;
                nodeOptions.phaseGroup = (nifNode.mFlags & NifVsg::NiNode::AnimFlag_NotRandom) ? 0u : ++mPhaseGroups;
            }
        }

        vsg::ref_ptr<vsg::Node> handleNode(const NifVsg::NiAVObject& nifNode, bool hasMarkers = false, bool skipMeshes = false)
        {
            ScopedPushPop spp(mNodeStack);

            handleAnimFlags(nifNode);

            auto& nodeOptions = getNodeOptions();
            nodeOptions.modelMatrix = nodeOptions.modelMatrix * toMatrix(nifNode.mTransform);
            if (!mLightPosition && Misc::StringUtils::ciEqual(nifNode.mName, "AttachLight"))
            {
                const auto& m = nodeOptions.modelMatrix;
                mLightPosition = vsg::dvec3(m[3][0], m[3][1], m[3][2]);
            }
            if (!mBoneOffset && Misc::StringUtils::ciEqual(nifNode.mName, "BoneOffset"))
                mBoneOffset = toVsg(nifNode.mTransform.mTranslation);
            if (nifNode.isHidden())
                nodeOptions.hidden = true;
            if (hasTransformController(nifNode))
                nodeOptions.animatedTransform = true;
            if (mNif->getUseSkinning() && !mSkinFilter.empty() && !nodeOptions.filterMatched)
            {
                nodeOptions.filterMatched = filterMatches(nifNode.mName);
                if (!nodeOptions.filterMatched)
                {
                    if (const NifVsg::NiNode* ninode = dynamic_cast<const NifVsg::NiNode*>(&nifNode))
                        return handleNiNodeChildren(ninode->mChildren, {}, false, false);
                    else
                        return {};
                }
            }

            handleOverrideFx(nifNode);
            handleProperties(nifNode.mProperties);

            vsg::ref_ptr<vsg::Group> group; // node_to_add_children_to
            vsg::ref_ptr<vsg::Node> retNode; // topmost_node
            if (!canOptimizeTransform(nifNode))
            {
                auto trans = handleTransform(nifNode);
                trans->subgraphRequiresLocalFrustum = false;//nodeOptions.depthSorted;
                retNode = group = trans;
            }
            // A mesh below an animated node gets a node of its own, or the physics system couldn't find its way to
            // the shape. The transform is empty.
            if (!group && nodeOptions.animatedTransform && isTypeGeometry(nifNode.recType))
                retNode = group = createGroup<Anim::Transform>(nifNode);
            if (nifNode.useFlags & NifVsg::NiAVObject::Emitter /* || animatedCollision*/)
            {
                if (!group)
                    retNode = group = createGroup<vsg::Group>(nifNode);
            }

            if (nifNode.recType == NifVsg::RC_NiBillboardNode)
            {
                if (!canOptimizeBillboard(nifNode))
                {
                    // Below the transform of the node: its rotation is dropped, but translation and scale still
                    // apply
                    auto billboard = Anim::Billboard::create();
                    billboard->subgraphRequiresLocalFrustum = false;
                    if (group)
                        group->addChild(billboard);
                    else
                        retNode = billboard;
                    group = billboard;
                }
                else
                {
                    nodeOptions.shader.addMode(Pipeline::Mode::BILLBOARD);
                    mShaderBillboard = true;
                }
            }

            for (NifVsg::ExtraPtr e = nifNode.mExtra; !e.empty(); e = e->mNext)
            {
                if (e->recType == NifVsg::RC_NiTextKeyExtraData)
                {
                    if (!group)
                        group = createGroup<vsg::Group>(nifNode);
                    handleTextKeys(static_cast<const NifVsg::NiTextKeyExtraData&>(*e.getPtr()))->attachTo(*group);
                }
                else if (e->recType == NifVsg::RC_NiStringExtraData)
                {
                    const NifVsg::NiStringExtraData* sd = static_cast<const NifVsg::NiStringExtraData*>(e.getPtr());
                    if (sd->mData == "MRK")
                    {
                        // Marker objects. These meshes are only visible in the editor.
                        hasMarkers = true;
                    }
                }
            }

            if (const NifVsg::NiNode* ninode = dynamic_cast<const NifVsg::NiNode*>(&nifNode))
            {
                handleEffects(ninode->mEffects);

                if (nifNode.recType == NifVsg::RC_NiSwitchNode)
                {
                    auto& niSwitchNode = static_cast<const NifVsg::NiSwitchNode&>(nifNode);
                    // Windows at night, the branch depends on the weather
                    vsg::ref_ptr<vsg::Switch> switchNode;
                    if (nifNode.mName == "NightDaySwitch")
                        switchNode = vsgUtil::NightDaySwitch::create();
                    else
                        switchNode = vsg::Switch::create();
                    switchNode->setValue("switch", std::string(nifNode.mName));
                    const NifVsg::NiAVObjectList& children = niSwitchNode.mChildren;
                    switchNode->children.reserve(children.size());
                    for (size_t i = 0; i < children.size(); ++i)
                    {
                        auto child = children[i].empty() ? vsg::Node::create()
                                                         : handleNode(*children[i].getPtr(), hasMarkers, skipMeshes);
                        if (!child)
                            child = vsg::Node::create();
                        switchNode->addChild(i == niSwitchNode.mInitialIndex ? true : false, child);
                    }
                    if (group)
                        group->addChild(switchNode);
                    else
                        retNode = switchNode;
                }
                else if (nifNode.recType == NifVsg::RC_RootCollisionNode)
                {
                    // Hide collision shapes, but don't skip the subgraph
                    // We still need to animate the hidden bones so the physics system can access them
                    // addOffSwitch(
                    skipMeshes = true;
                    // Only needed if the collision shapes can move
                    if (nodeOptions.animatedTransform || !mCanOptimize || hasAnimatedDescendant(*ninode))
                    {
                        if (auto createdNode = handleNiNodeChildren(ninode->mChildren, group, hasMarkers, skipMeshes))
                            retNode = createdNode;
                    }
                }
                else if (nifNode.recType == NifVsg::RC_NiLODNode)
                {
                    auto& niLodNode = static_cast<const NifVsg::NiLODNode&>(nifNode);
                    auto lodNode = vsgUtil::DistanceLOD::create();
                    lodNode->center = vsg::dvec3(niLodNode.mLODCenter.x(), niLodNode.mLODCenter.y(), niLodNode.mLODCenter.z());
                    const NifVsg::NiAVObjectList& children = niLodNode.mChildren;
                    lodNode->children.reserve(children.size());
                    for (size_t i = 0; i < children.size(); ++i)
                    {
                        auto child = children[i].empty() ? vsg::Node::create()
                                                         : handleNode(*children[i].getPtr(), hasMarkers, skipMeshes);
                        if (!child)
                            child = vsg::Node::create();
                        lodNode->children.push_back(child);
                        if (i < niLodNode.mLODLevels.size())
                            lodNode->ranges.emplace_back(niLodNode.mLODLevels[i].mMinRange, niLodNode.mLODLevels[i].mMaxRange);
                    }
                    if (group)
                        group->addChild(lodNode);
                    else
                        retNode = lodNode;
                }
                else if (auto createdNode = handleNiNodeChildren(ninode->mChildren, group, hasMarkers, skipMeshes))
                    retNode = createdNode;
            }
            else if (isTypeGeometry(nifNode.recType) && !skipMeshes && !canSkipGeometry(hasMarkers, nifNode))
            {
                auto child = handleGeometry(static_cast<const NifVsg::NiGeometry&>(nifNode));
                if (group && child)
                    group->addChild(child);
                else
                    retNode = child;
            }
            else if (nifNode.recType == NifVsg::RC_NiParticles)
            {
                auto child = handleParticles(static_cast<const NifVsg::NiParticles&>(nifNode));
                if (group && child)
                    group->addChild(child);
                else if (child)
                {
                    vsgUtil::setID(*child, nifNode.recIndex);
                    retNode = child;
                }
            }
            if (group && !retNode)
                retNode = group;
            if (!retNode)
                return {};

            bool hidden = nifNode.isHidden();
            auto visctrl = searchController<NifVsg::NiVisController>(nifNode.mController, NifVsg::RC_NiVisController);
            if (hidden || (visctrl && !visctrl->mData.empty()))
            {
                auto sw = vsg::Switch::create();
                sw->children = { { !hidden, retNode } };
                if (visctrl && !visctrl->mData.empty())
                    handleVisController(*visctrl, *sw);
                retNode = sw;
            }
            return retNode;
        }
    };

    vsg::ref_ptr<vsg::Object> nif::read(std::istream& stream, vsg::ref_ptr<const vsg::Options> options) const
    {
        if (!vsg::compatibleExtension(options.get(), ".nif"))
            return {};
        try
        {
            return nifImpl(stream, *options, mImageOptions, showMarkers, mComputeBin, mDepthSortedBin, mBuilder, mAutoMaps).load();
        }
        catch (std::exception& e)
        {
            std::string filename;
            options->getValue("filename", filename);
            std::cerr << "!nif::read(" << filename << "): " << e.what() << std::endl;
            return {};
        }
    }

    void nif::setLoadUnsupportedFiles(bool load)
    {
        NifVsg::Reader::setLoadUnsupportedFiles(load);
    }

    bool nif::getFeatures(Features& features) const
    {
        features.extensionFeatureMap[".nif"] = READ_ISTREAM;
        // features.supportedOptions = "skinfilter"
        return true;
    }
}
