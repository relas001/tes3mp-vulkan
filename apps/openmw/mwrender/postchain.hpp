#ifndef OPENMW_MWRENDER_POSTCHAIN_H
#define OPENMW_MWRENDER_POSTCHAIN_H

#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <vsg/app/CompileTraversal.h>
#include <vsg/commands/Command.h>
#include <vsg/core/Array.h>
#include <vsg/core/Value.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/BufferInfo.h>
#include <vsg/state/ComputePipeline.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/ImageInfo.h>
#include <vsg/state/ImageView.h>
#include <vsg/state/Sampler.h>
#include <vsg/vk/Context.h>

#include <components/fx/shaderbuilder.hpp>
#include <components/fx/technique.hpp>

namespace VFS
{
    class Manager;
}

namespace MWRender
{
    class GpuTimer;
    struct PostFrameData;

    // The chain of .omwfx effects between the world and the screen, works like PingPongCanvas in OpenMW. The
    // effects run in the order of [Post Processing] chain. A pass without a target writes to one of the images of
    // the size of the screen, a pass with a target writes to an image of the effect, which keeps its contents
    // between frames.
    // Effects can be disabled inside, outside, under water or above it. So the chain is built in four variants, and
    // update() only switches between them: descriptor sets must not be rebuilt while a frame is being recorded.
    // Pipelines, images and buffers are shared by all variants.
    // The normals (pass_normals) are drawn together with the world, see NormalsView.
    // Not supported: distortion, compute passes, sampler_1d. Files for sampler_3d have to be uncompressed DDS. What
    // can't be loaded is reported in the log.
    class PostChain
    {
    public:
        // lights and shadowMap may be null. With hdr the scene has a floating point image. The effects get its colours
        // up to 1, see sOutputShader, and the average brightness is always measured.
        PostChain(vsg::ref_ptr<vsg::Context> context, const VFS::Manager& vfs,
            vsg::ref_ptr<const vsg::Options> imageOptions, const std::vector<std::string>& names,
            const fx::BuildOptions& options, vsg::ref_ptr<vsg::BufferInfo> lights,
            vsg::ref_ptr<vsg::ImageInfo> shadowMap, bool hdr);
        ~PostChain();

        // None of the effects could be loaded
        bool empty() const { return mTechniques.empty(); }

        // Goes between the pass of the world and the graph of the window
        vsg::ref_ptr<vsg::Node> node() const { return mNode; }

        // The images of the world were created anew, build everything that depends on them. normals may be null, then they
        // are calculated from the depth. That can't show the waves of the water and other things without a depth.
        void setInputs(vsg::ref_ptr<vsg::ImageView> color, vsg::ref_ptr<vsg::ImageView> depth,
            vsg::ref_ptr<vsg::ImageView> normals, const VkExtent2D& extent);
        // Motion vectors for omw_SamplerMotion, has to be set before setInputs()
        void setMotion(vsg::ref_ptr<vsg::ImageView> motion) { mMotion = motion; }

        // Compiles all variants, not only the active one
        void compile(vsg::CompileTraversal& traversal);

        // Every frame before it gets recorded. Returns the image that has to be shown.
        vsg::ref_ptr<vsg::ImageView> update(const PostFrameData& data);

        // The images of all variants that can be shown
        std::vector<vsg::ref_ptr<vsg::ImageView>> outputs() const;

        // False if all effects are disabled at the moment, for example under water
        bool active() const { return mVariant >= 0 && mVariants[static_cast<size_t>(mVariant)].output != mColor; }

        // An effect draws its own sun (disable_sunglare)
        bool sunglareDisabled() const { return mVariant >= 0 && mVariants[static_cast<size_t>(mVariant)].disablesSunglare; }

        // An effect needs the subpixel offset of the projection (jitter = true)
        bool jitterWanted() const { return mVariant >= 0 && mVariants[static_cast<size_t>(mVariant)].jitter; }
        // The same for the whole chain, the effects get motion vectors then
        bool usesJitter() const;

        // An effect reads the normals of the world, also about the whole chain
        bool usesNormals() const { return mUsesNormals; }

        // An effect reads the shadow map. This is about the whole chain and not the active variant, otherwise the
        // shadow scene would be rebuilt every time the player dives.
        bool usesShadowMap() const { return mUsesShadowMap; }
        // Average brightness of the frame, null if the chain doesn't measure it
        vsg::ref_ptr<vsg::ImageInfo> eyeAdaptation() const { return mEyeAdaptation; }

        // Marks for the GPU timer after every pass. Has to be set before setInputs().
        static constexpr uint32_t sMaxTimedPasses = 32;
        void setTimer(GpuTimer* timer, uint32_t firstMark)
        {
            mTimer = timer;
            mFirstMark = firstMark;
        }

    private:
        struct LoadedPass
        {
            const fx::Pass* pass = nullptr;
            fx::CompiledPass compiled;
            vsg::ref_ptr<vsg::DescriptorSetLayout> setLayout;
            vsg::ref_ptr<vsg::PipelineLayout> pipelineLayout;
            vsg::ref_ptr<vsg::BindGraphicsPipeline> pipeline;
            vsg::ref_ptr<vsg::BufferInfo> globals; // settings that aren't static
            VkFormat format = VK_FORMAT_UNDEFINED;
            bool load = false; // keep the previous contents of the output
        };

        struct LoadedTarget
        {
            const fx::RenderTarget* target = nullptr;
            vsg::ref_ptr<vsg::ImageView> view; // for drawing, only the first mip level
            vsg::ref_ptr<vsg::ImageView> sampledView; // for reading, all mip levels
            vsg::ref_ptr<vsg::Command> generateMipmaps; // null if there is a single level
            vsg::ref_ptr<vsg::Sampler> sampler;
            VkFormat format = VK_FORMAT_UNDEFINED;
        };

        struct LoadedTechnique
        {
            fx::Technique technique;
            std::vector<LoadedPass> passes;
            std::map<std::string, LoadedTarget> targets;
            std::map<std::string, vsg::ref_ptr<vsg::ImageInfo>> samplers; // images from files
        };

        struct Variant
        {
            vsg::ref_ptr<vsg::Group> node;
            vsg::ref_ptr<vsg::ImageView> output;
            bool disablesSunglare = false;
            bool jitter = false;
        };

        bool load(const std::string& name, const fx::BuildOptions& options);
        void createPipeline(LoadedTechnique& technique, LoadedPass& pass);
        vsg::ref_ptr<vsg::ImageView> pingPong(size_t index);
        Variant buildVariant(int index);
        vsg::ref_ptr<vsg::Node> buildPass(LoadedTechnique& technique, LoadedPass& pass,
            vsg::ref_ptr<vsg::ImageView> lastShader, vsg::ref_ptr<vsg::ImageView> lastPass,
            vsg::ref_ptr<vsg::ImageView> output);
        // Draws to one or several images of the same size
        vsg::ref_ptr<vsg::Node> createGraph(
            const vsg::ImageViews& outputs, vsg::ref_ptr<vsg::Node> commands, bool load);
        void writeFrameData(const PostFrameData& data);

        // The first and the last pass, see sInputShader
        void createTurnPipelines();
        void createTurnedImages();
        vsg::ref_ptr<vsg::Node> createOutput(vsg::ref_ptr<vsg::ImageView> image);
        vsg::ref_ptr<vsg::PipelineLayout> mInputLayout;
        vsg::ref_ptr<vsg::BindGraphicsPipeline> mInputPipeline;
        vsg::ref_ptr<vsg::vec4Value> mInputParams;
        vsg::ref_ptr<vsg::Node> mInputNode;
        vsg::ref_ptr<vsg::PipelineLayout> mOutputLayout;
        vsg::ref_ptr<vsg::BindGraphicsPipeline> mOutputPipeline;
        vsg::ref_ptr<vsg::ImageView> mTurnedColor;
        vsg::ref_ptr<vsg::ImageView> mTurnedDepth;
        vsg::ref_ptr<vsg::ImageView> mTurnedNormals; // only if an effect reads them
        vsg::ref_ptr<vsg::ImageView> mResult;
        bool mUsesNormals = false;

        // Average brightness of the frame, the same as LuminanceCalculator in OpenMW. The images depend on the size
        // of the frame, so they are created in setInputs().
        void createLuminancePipelines();
        vsg::ref_ptr<vsg::Node> createEyeAdaptation(const VkExtent2D& extent);
        bool mEyeAdaptationOn = false;
        float mExposureSpeed = 0.9f;
        vsg::ref_ptr<vsg::PipelineLayout> mReduceLayout;
        vsg::ref_ptr<vsg::BindComputePipeline> mReducePipeline;
        vsg::ref_ptr<vsg::PipelineLayout> mAdaptLayout;
        vsg::ref_ptr<vsg::BindComputePipeline> mAdaptPipeline;
        vsg::ref_ptr<vsg::vec4Value> mAdaptParams; // frame time in seconds, speed of the adaptation
        vsg::ref_ptr<vsg::DescriptorBuffer> mAdaptParamsDescriptor;
        vsg::ref_ptr<vsg::ImageInfo> mEyeAdaptation;
        vsg::ref_ptr<vsg::Node> mEyeAdaptationNode;

        vsg::ref_ptr<vsg::Context> mContext;
        std::map<std::string, fx::CompiledPass>* mCompiledPasses = nullptr; // only while the effects are being loaded
        GpuTimer* mTimer = nullptr;
        uint32_t mFirstMark = 0;
        const VFS::Manager& mVFS;
        vsg::ref_ptr<const vsg::Options> mImageOptions;

        std::vector<std::unique_ptr<LoadedTechnique>> mTechniques;
        // Images from files are shared by all effects, a LUT can take 100 MB
        std::map<std::string, vsg::ref_ptr<vsg::ImageInfo>> mSharedImages;
        const bool mHdr;
        VkFormat mPingPongFormat = VK_FORMAT_R8G8B8A8_UNORM;

        vsg::ref_ptr<vsg::ImageView> mColor;
        vsg::ref_ptr<vsg::ImageView> mDepth;
        vsg::ref_ptr<vsg::ImageView> mDrawnNormals;
        vsg::ref_ptr<vsg::ImageView> mMotion;
        VkExtent2D mExtent{};
        std::vector<vsg::ref_ptr<vsg::ImageView>> mPingPong;

        vsg::ref_ptr<vsg::Sampler> mLinearSampler;
        vsg::ref_ptr<vsg::Sampler> mNearestSampler;
        vsg::ref_ptr<vsg::ImageInfo> mBlack; // placeholder for distortion
        vsg::ref_ptr<vsg::ImageInfo> mWhite; // placeholder for the average brightness
        vsg::ref_ptr<vsg::vec2Array> mTriangle; // covers the whole screen
        // A copy of the lights with the nearest ones first. It is filled while the world is being recorded and
        // uploaded before the frame is submitted, so the effects see the lights of the same frame.
        vsg::ref_ptr<vsg::BufferInfo> mLights;

        // Same layout as _omw_shadow_data in shaderbuilder.cpp (std140)
        struct ShadowBlock
        {
            vsg::mat4 viewToCascade[4];
            vsg::vec4 widths;
            vsg::vec4 lightView;
            vsg::vec4 info;
        };
        vsg::ref_ptr<vsg::ImageInfo> mShadowMap;
        vsg::ref_ptr<vsg::Value<ShadowBlock>> mShadowData;
        vsg::ref_ptr<vsg::BufferInfo> mShadowInfo;
        bool mUsesShadowMap = false;

        // omw.*, shared by all passes. The offsets of the fields come from the reflection of the shader.
        vsg::ref_ptr<vsg::ubyteArray> mFrameData;
        vsg::ref_ptr<vsg::BufferInfo> mFrameInfo;
        std::map<std::string, uint32_t> mFrameOffsets;
        vsg::mat4 mPrevView;
        int mFrameNumber = 0;

        vsg::ref_ptr<vsg::Group> mNode;
        vsg::ref_ptr<vsg::Switch> mSwitch;
        std::array<Variant, 4> mVariants;
        int mVariant = -1;
    };
}

#endif
