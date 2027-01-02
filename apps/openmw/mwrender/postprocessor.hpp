#ifndef OPENMW_MWRENDER_POSTPROCESSOR_H
#define OPENMW_MWRENDER_POSTPROCESSOR_H

#include <vsg/app/CompileTraversal.h>
#include <vsg/app/RenderGraph.h>
#include <vsg/app/View.h>
#include <vsg/app/Window.h>
#include <vsg/commands/Commands.h>
#include <vsg/core/Value.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/ComputePipeline.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/DescriptorSetLayout.h>
#include <vsg/state/ImageInfo.h>
#include <vsg/state/ImageView.h>
#include <vsg/state/Sampler.h>
#include <vsg/vk/Context.h>

#include <cstddef>
#include <map>
#include <memory>
#include <vector>

#include <components/render/splitgraph.hpp>

#include "postweather.hpp"

namespace VFS
{
    class Manager;
}

namespace MWRender
{
    class PostChain;
    class GpuTimer;

    // An object that moved since the last frame, for the motion vectors of TAA. Without them the ghosts of walking
    // actors would trail behind. The matrices belong to the root of the object. Its parts are bones with their skin
    // or things attached to a bone, each with a bounding sphere. A pixel moves together with the nearest part, or
    // with the root when it's outside of all spheres.
    struct MovingPart
    {
        vsg::dmat4 current;
        vsg::dmat4 previous; // in the last frame
        vsg::vec4 sphere; // center and radius relative to the part
    };
    struct MovingObject
    {
        vsg::dmat4 current;
        vsg::dmat4 previous;
        vsg::vec3 boxMin;
        vsg::vec3 boxMax;
        std::vector<MovingPart> parts;
    };
    inline constexpr size_t sMaxMovingObjects = 64;
    inline constexpr size_t sMaxMovingParts = 1024; // for all objects of a frame together
    inline constexpr size_t sMotionObjectSize = 12; // number of vec4 per object in motionvectors.comp
    inline constexpr size_t sMotionPartSize = 9; // and per part

    // The data of a frame for the effects, filled in by RenderManager::onFrame
    struct PostFrameData
    {
        vsg::dmat4 projection; // y points down, reversed depth
        vsg::dmat4 view;
        vsg::vec3 eyePos;
        vsg::vec3 eyeVec;
        vsg::vec4 fogColor;
        vsg::vec4 ambientColor;
        vsg::vec4 skyColor;
        vsg::vec4 sunColor;
        vsg::vec3 sunPos; // direction to the sun
        float fogNear = 0.f;
        float fogFar = 0.f;
        float nearClip = 1.f;
        float farClip = 1.f;
        float fov = 60.f;
        float gameHour = 0.f;
        float waterHeight = 0.f;
        float simulationTime = 0.f;
        float deltaSimulationTime = 0.f;
        float windSpeed = 0.f;
        bool waterEnabled = false;
        bool underwater = false;
        bool interior = false;
        // Offset of the projection for TAA as a fraction of the screen, xy for this frame and zw for the last one
        vsg::vec4 jitter;
        std::vector<MovingObject> movingObjects;
        // Shadow cascades for omw_GetSunShadow. Without any the effect treats everything as lit.
        struct Shadow
        {
            vsg::mat4 viewToCascade[4];
            vsg::vec4 widths;
            vsg::vec4 lightView; // direction to the light in view space, w is the size of the sun
            int cascades = 0;
            float resolution = 0.f;
        } shadow;
    };

    // Runs the .omwfx effects of OpenMW 0.48 and newer. The world is rendered into an image instead of the window,
    // the effects are applied to it one after another, and the output pass draws the result to the window below the
    // GUI. Only the world is multisampled, the window doesn't need it.
    // [Post Processing] enabled turns it on after a restart, chain is the list of effects.
    class PostProcessor
    {
    public:
        // extent is the size of the window. sceneLights are the lights for the effects, the nearest ones first.
        // shadowMap may be null.
        PostProcessor(vsg::ref_ptr<vsg::Context> context, VkSampleCountFlagBits samples, const VkExtent2D& extent,
            vsg::ref_ptr<const vsg::Options> shaderOptions, const VFS::Manager& vfs,
            vsg::ref_ptr<const vsg::Options> imageOptions, vsg::ref_ptr<vsg::BufferInfo> sceneLights,
            vsg::ref_ptr<vsg::ImageInfo> shadowMap = {});
        ~PostProcessor();

        // The view of the world goes in here
        vsg::ref_ptr<vsg::RenderGraph> sceneGraph() const { return mSceneGraph; }

        // The render graph of the window with output() in it. The world is drawn straight into the window as long as
        // the output pass would only copy the image. Has to be called after the view of the world is set and before
        // scenePass() and outputPass() are used.
        void setWindowGraph(vsg::ref_ptr<vsg::RenderGraph> windowGraph, VkImageLayout presentLayout);
        // For the graphs that draw the world, after setWindowGraph()
        void setSplit(std::shared_ptr<const Render::SplitRenderGraph::Split> split);
        void setOcclusionTest(std::shared_ptr<Render::OcclusionTest> test);

        // sceneGraph() with the barriers around it, this is what the command graph gets
        vsg::ref_ptr<vsg::Node> scenePass() const;

        // The window graph for the command graph
        vsg::ref_ptr<vsg::Node> outputPass() const;

        // The effects, goes right after scenePass()
        vsg::ref_ptr<vsg::Node> chainPass() const { return mChainPass; }

        // Every frame before it gets recorded
        void update(const PostFrameData& data);

        // There are effects, but not every effect is active everywhere
        bool hasEffects() const;

        // At least one effect changes the image at the moment
        bool effectsActive() const;

        // An effect draws its own sun, so the sun glare has to be hidden
        bool sunglareDisabled() const;

        // An effect needs the subpixel offset of the projection (TAA)
        bool jitterWanted() const;

        // An effect reads the shadow map of the sun
        bool shadowWanted() const;

        // Contents of the window's render graph
        vsg::ref_ptr<vsg::View> output() const { return mOutput; }

        // Compile the output pass for the render pass of the window. It has its own traversal, the shared compile
        // context only knows the view of the world.
        void compileOutput(vsg::Window& window);

        // Returns true if the images were created anew, compileOutput() has to be called then
        bool resize(const VkExtent2D& extent);

        // Size of the image of the world, smaller than the window with [Video] render scale
        const VkExtent2D& sceneExtent() const { return mExtent; }

        float renderScale() const { return mRenderScale; }
        // Waits for the GPU, may only be called before the frame is recorded. Returns true if the images were created
        // anew, compileOutput() has to be called then.
        bool setRenderScale(float scale);

        // Load the effects and their settings again. Waits for the GPU, may only be called before the frame is
        // recorded. Needs compileOutput() afterwards.
        void reloadChain();

        // Some effects read the normals of the world (pass_normals). They are drawn together with the world then, into a
        // second image. The view of the world needs pipelines for that, see RenderManager::updateNormals().
        bool normalsWanted() const;
        bool drawsNormals() const { return mDrawsNormals; }
        // Waits for the GPU, may only be called before the frame is recorded. Needs compileOutput() afterwards.
        void setDrawsNormals(bool enabled);
        // It's an optional feature of the device. Without it the effects get normals calculated from the depth.
        static void setNormalsSupported(bool supported);

        void setClearColor(const VkClearColorValue& color);

        // These are applied in the output pass and may only be changed before the frame is recorded
        void setGammaContrast(float gamma, float contrast);
        // Contrast adaptive sharpening, 0 turns it off
        void setSharpness(float sharpness);

        // With [Post Processing] hdr the world is rendered into a RGBA16F image, so brightness above 1 doesn't get
        // lost. Exposure, eye adaptation and tonemapping are applied in the output pass.
        // exposureEv and the limits are in stops. Tonemappers: 0 none, 1 Reinhard, 2 ACES, 3 AgX, 4 Hable.
        bool hdr() const { return mHdr; }
        vsg::Framebuffer* sceneFramebuffer() const { return mSceneGraph ? mSceneGraph->framebuffer.get() : nullptr; }
        void setTonemap(float exposureEv, int tonemapper, bool autoExposure, float autoMinEv, float autoMaxEv);

        // Glow around bright things, only with HDR. The bright parts of the image are scaled down several times and
        // added up again. The threshold is in linear brightness.
        void setBloom(bool enabled, float intensity, float threshold, float radius);

        // Marks for the GPU timer. Empty groups unless TES3MP_GPU_TIMING is set.
        vsg::ref_ptr<vsg::Node> timerStart() const { return mTimerStart; }
        vsg::ref_ptr<vsg::Node> timerAfterScene() const { return mTimerAfterScene; }
        vsg::ref_ptr<vsg::Node> timerAfterOutput() const { return mTimerAfterOutput; }
        // For the other command graphs: shadows, water, GUI
        vsg::ref_ptr<vsg::Node> timerMark(const std::string& label);
        bool timing() const { return mTimer != nullptr; }

    private:
        void createTargets();
        void createChain();
        void assembleChainPass();
        // Motion vectors for TAA, a pass before the effects
        vsg::ref_ptr<vsg::DescriptorSet> createMotionSet();
        void createMotionPass();
        void updateMotion(const PostFrameData& data);
        void createOutputSets();
        void updateAutoExposureFlag();
        void createBloom();
        vsg::ref_ptr<vsg::Commands> createBloomCommands(vsg::ref_ptr<vsg::ImageView> source);
        void selectBloom();
        void setExtents(const VkExtent2D& window);
        bool upscaling() const { return mRenderScale < 1.f; }
        void createUpscalePipeline();
        vsg::ref_ptr<vsg::Commands> createUpscaleCommands(vsg::ref_ptr<vsg::ImageView> source);
        bool tonemapFirst() const { return mHdr && (upscaling() || (*mGammaContrast)[0].z > 0.f); }
        vsg::ref_ptr<vsg::Commands> createTonemapCommands(vsg::ref_ptr<vsg::ImageView> source);
        void selectOutput();
        void selectTarget();
        void applyClearValues();
        vsg::Descriptors outputDescriptors(vsg::ref_ptr<vsg::ImageView> image);
        vsg::ref_ptr<vsg::BindDescriptorSet> outputSet(vsg::ref_ptr<vsg::ImageView> image);

        vsg::ref_ptr<vsg::Context> mContext;
        const VFS::Manager& mVFS;
        vsg::ref_ptr<const vsg::Options> mShaderOptions;
        vsg::ref_ptr<const vsg::Options> mImageOptions;
        vsg::ref_ptr<vsg::BufferInfo> mSceneLights;
        vsg::ref_ptr<vsg::ImageInfo> mShadowMap;
        VkSampleCountFlagBits mSamples;
        VkExtent2D mWindowExtent{};
        VkExtent2D mExtent{};
        VkClearColorValue mClearColor{};

        vsg::ref_ptr<vsg::RenderPass> mRenderPass;
        vsg::ref_ptr<Render::SplitRenderGraph> mSceneGraph;
        vsg::ref_ptr<vsg::Group> mScenePass;
        class WindowSceneGraph;
        class SceneTarget;
        class OutputPass;
        vsg::ref_ptr<SceneTarget> mSceneTarget; // mScenePass or the pass that draws into the window
        vsg::ref_ptr<OutputPass> mOutputPass;
        vsg::ref_ptr<vsg::ImageView> mColor; // resolved color of the world
        vsg::ref_ptr<vsg::ImageView> mDepth; // resolved depth, reversed
        vsg::ref_ptr<vsg::ImageView> mNormals; // resolved normals, null if they aren't drawn
        bool mDrawsNormals = false;

        vsg::ref_ptr<vsg::Sampler> mSampler;
        // OutputParams in tonemap.glsl. [0]: gamma, contrast, sharpness, tonemapped. [1]: exposure, tonemapper, eye adaptation
        // on, HDR on. [2]: limits of the eye adaptation, strength of the bloom, bloom on.
        vsg::ref_ptr<vsg::vec4Array> mGammaContrast;
        bool mHdr = false;
        bool mAutoExposureWanted = false; // only works if the chain measures the average brightness

        static constexpr int sBloomLevels = 6;
        std::vector<vsg::ref_ptr<vsg::ImageView>> mBloomLevels; // half of the screen, a quarter and so on
        std::vector<vsg::ref_ptr<vsg::DescriptorSet>> mBloomDownSets; // level i-1 to i
        std::vector<vsg::ref_ptr<vsg::DescriptorSet>> mBloomUpSets; // level i+1 to i
        vsg::ref_ptr<vsg::Sampler> mBloomSampler;
        vsg::ref_ptr<vsg::PipelineLayout> mBloomLayout;
        vsg::ref_ptr<vsg::BindComputePipeline> mBloomPrefilter;
        vsg::ref_ptr<vsg::BindComputePipeline> mBloomDown;
        vsg::ref_ptr<vsg::BindComputePipeline> mBloomUp;
        vsg::ref_ptr<vsg::vec4Value> mBloomParams; // threshold, softness, radius
        vsg::ref_ptr<vsg::DescriptorBuffer> mBloomParamsDescriptor;
        vsg::ref_ptr<vsg::Group> mBloomPass;
        vsg::ref_ptr<vsg::Node> mBloomIdle; // only sets the image layouts when bloom is off
        std::map<const vsg::ImageView*, vsg::ref_ptr<vsg::Commands>> mBloomCommands; // one for every image that can be shown
        bool mBloomWanted = false;
        float mBloomIntensity = 0.f;

        // The image of the world is enlarged to the size of the window after the effects
        float mRenderScale = 1.f;
        vsg::ref_ptr<vsg::PipelineLayout> mUpscaleLayout;
        vsg::ref_ptr<vsg::BindComputePipeline> mUpscalePipeline;
        vsg::ref_ptr<vsg::ImageView> mEnlarged;
        vsg::ref_ptr<vsg::Group> mUpscalePass;
        std::map<const vsg::ImageView*, vsg::ref_ptr<vsg::Commands>> mUpscaleCommands; // one for every image that can be shown

        // Tonemapping is done in the output pass, but scaling and sharpening need the result before
        vsg::ref_ptr<vsg::PipelineLayout> mTonemapLayout;
        vsg::ref_ptr<vsg::BindComputePipeline> mTonemapPipeline;
        vsg::ref_ptr<vsg::ImageView> mMapped;
        vsg::ref_ptr<vsg::Group> mTonemapPass;
        std::map<const vsg::ImageView*, vsg::ref_ptr<vsg::Commands>> mTonemapCommands; // one for every image that can be shown
        vsg::ref_ptr<vsg::DescriptorBuffer> mGammaContrastDescriptor;
        vsg::ref_ptr<vsg::DescriptorSetLayout> mSetLayout;
        vsg::ref_ptr<vsg::PipelineLayout> mPipelineLayout;
        vsg::ref_ptr<vsg::Commands> mOutputCommands;
        vsg::ref_ptr<vsg::Camera> mOutputCamera;
        vsg::ref_ptr<vsg::View> mOutput;
        vsg::ref_ptr<vsg::CompileTraversal> mCompile;

        std::unique_ptr<PostChain> mChain;
        std::unique_ptr<GpuTimer> mTimer;
        vsg::ref_ptr<vsg::Node> mTimerStart;
        vsg::ref_ptr<vsg::Node> mTimerAfterScene;
        vsg::ref_ptr<vsg::Node> mTimerAfterOutput;
        vsg::ref_ptr<vsg::Node> mTimerUpscale;
        vsg::ref_ptr<vsg::Group> mChainPass;
        // One for every image that can be shown, so switching doesn't need a compile
        std::map<const vsg::ImageView*, vsg::ref_ptr<vsg::BindDescriptorSet>> mOutputSets;
        const vsg::ImageView* mOutputImage = nullptr;

        vsg::ref_ptr<vsg::BindComputePipeline> mMotionPipeline;
        vsg::ref_ptr<vsg::PipelineLayout> mMotionLayout;
        vsg::ref_ptr<vsg::vec4Array> mMotionParams; // reprojection matrix, offset, frame size
        vsg::ref_ptr<vsg::DescriptorBuffer> mMotionParamsDescriptor;
        // Same layout as Objects in motionvectors.comp. [0].x is their number, then for each object: frame to
        // object (4), frame to the place in the last frame (4), bounds (2), screen rectangle (1), its parts (1)
        vsg::ref_ptr<vsg::vec4Array> mMotionObjects;
        vsg::ref_ptr<vsg::DescriptorBuffer> mMotionObjectsDescriptor;
        // For each part: frame to part (4), frame to the place in the last frame (4), sphere (1)
        vsg::ref_ptr<vsg::vec4Array> mMotionParts;
        vsg::ref_ptr<vsg::DescriptorBuffer> mMotionPartsDescriptor;
        vsg::ref_ptr<vsg::Group> mMotionPass;
        bool mMotionActive = false;
        vsg::ref_ptr<vsg::ImageView> mMotion;
        vsg::dmat4 mPrevView;
        vsg::vec3 mPrevEye;
        bool mHavePrev = false;
    };
}

#endif
