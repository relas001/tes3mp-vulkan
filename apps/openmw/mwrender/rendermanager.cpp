#include "rendermanager.hpp"

#include <algorithm>
#include <thread>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <typeinfo>

#include <boost/filesystem/operations.hpp>

#include <vsg/app/CommandGraph.h>
#include <vsg/app/CompileManager.h>
#include <vsg/app/RenderGraph.h>
#include <vsg/commands/Commands.h>
#include <vsg/commands/Draw.h>
#include <vsg/commands/DrawIndexed.h>
#include <vsg/core/ConstVisitor.h>
#include <vsg/core/Objects.h>
#include <vsg/io/write.h>
#include <vsg/lighting/Light.h>
#include <vsg/nodes/Switch.h>
#include <vsg/nodes/VertexDraw.h>
#include <vsg/nodes/VertexIndexDraw.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/threading/OperationThreads.h>
#include <vsg/utils/ComputeBounds.h>
#include <vsg/vk/Context.h>
#include <vsg/vk/PhysicalDevice.h>

#include <components/animation/controllermap.hpp>
#include <components/animation/publishpose.hpp>
#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/esm/loadacti.hpp>
#include <components/esm/loaddoor.hpp>
#include <components/esm/loadstat.hpp>
#include <components/esm/refid.hpp>
#include <components/esm3/loadcell.hpp>
#include <components/loadinglistener/loadinglistener.hpp>
#include <components/misc/debugswitch.hpp>
#include <components/mwanimation/color.hpp>
#include <components/mwanimation/object.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/sets.hpp>
#include <components/pipeline/transparentbin.hpp>
#include <components/render/condition.hpp>
#include <components/render/download.hpp>
#include <components/render/engine.hpp>
#include <components/render/lowlatency.hpp>
#include <components/render/occlusion.hpp>
#include <components/render/screen.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/settings/values.hpp>
#include <components/terrainvsg/paging.hpp>
#include <components/view/barriers.hpp>
#include <components/view/collectlights.hpp>
#include <components/view/defaultstate.hpp>
#include <components/view/descriptors.hpp>
#include <components/view/lightgrid.hpp>
#include <components/view/scene.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/bounds.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/compileop.hpp>
#include <components/vsgutil/computebin.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/nightdayswitch.hpp>
#include <components/vsgutil/nullbin.hpp>
#include <components/vsgutil/operation.hpp>
#include <components/vsgutil/projection.hpp>
#include <components/vsgutil/published.hpp>
#include <components/vsgutil/readnode.hpp>
#include <components/vsgutil/scenechange.hpp>
#include <components/vsgutil/setbin.hpp>
#include <components/vsgutil/sharedobjects.hpp>
#include <components/vsgutil/sharedview.hpp>
#include <components/vsgutil/updatethreads.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/windowmanager.hpp"
#include "../mwbase/world.hpp"

#include "../mwinput/latelatch.hpp"

#include "../mwmechanics/actorutil.hpp"
#include "../mwmechanics/creaturestats.hpp"

#include "../mwworld/cellstore.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/timestamp.hpp"

#include "animcontext.hpp"
#include "bin.hpp"
#include "bulletdebugdraw.hpp"
#include "camera.hpp"
#include "debugview.hpp"
#include "effects.hpp"
#include "env.hpp"
#include "fogmanager.hpp"
#include "groundcover.hpp"
#include "intersect.hpp"
#include "latelatch.hpp"
#include "map.hpp"
#include "mask.hpp"
#include "normalsview.hpp"
#include "objectpaging.hpp"
#include "panorama.hpp"
#include "player.hpp"
#include "postprocessor.hpp"
#include "preview.hpp"
#include "projectiles.hpp"
#include "renderpass.hpp"
#include "scene.hpp"
#include "shadow.hpp"
#include "simplewater.hpp"
#include "staticbatches.hpp"
#include "terrainstorage.hpp"
#include "viewovershoulder.hpp"
#include "water.hpp"
#include "waterview.hpp"
#include "watervisibility.hpp"
#include "weather.hpp"
#include "wireframe.hpp"
#include "worldmap.hpp"

namespace MWRender
{
    namespace
    {
        vsg::ref_ptr<vsg::Group> createCastShadowState()
        {
            vsg::Descriptors descriptors = View::createLightingDescriptors(View::createLightData(1), false);
            descriptors.emplace_back(View::dummyEnvMap());
            descriptors.emplace_back(View::dummyShadowMap());
            descriptors.emplace_back(View::dummyShadowSampler());

            View::Scene scene;
            descriptors.push_back(scene.descriptor());

            auto viewDescriptorSet = View::createViewDescriptorSet(descriptors);
            return View::createDefaultState(viewDescriptorSet);
        }

        // All ground textures are in memory at once, they may take a quarter of it
        vsgUtil::ArrayTextureLimits groundTextureLimits(const vsg::PhysicalDevice& physicalDevice)
        {
            const VkPhysicalDeviceLimits& device = physicalDevice.getProperties().limits;
            // The fragment shader needs up to 7 other textures
            const uint32_t textures
                = std::min(device.maxPerStageDescriptorSamplers, device.maxPerStageDescriptorSampledImages);
            vsgUtil::ArrayTextureLimits limits;
            limits.arrays = std::clamp((textures - std::min(textures, 8u)) / 2, 1u, 8u);
            limits.layers = device.maxImageArrayLayers;

            VkPhysicalDeviceMemoryProperties memory;
            vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memory);
            VkDeviceSize largest = 0;
            for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
                if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                    largest = std::max(largest, memory.memoryHeaps[i].size);
            if (largest > 0)
                limits.bytes = largest / 4;
            return limits;
        }

        // A loading screen draws frames without onFrame(). The new objects aren't compiled at that time and would be
        // missing on the map, so its pictures wait for the next regular frame.
        class MapPictures : public vsg::Inherit<vsg::Group, MapPictures>
        {
        public:
            mutable bool enabled = false; // for one frame

            using Inherit::accept;
            void accept(vsg::RecordTraversal& visitor) const override
            {
                if (!enabled)
                    return;
                enabled = false;
                traverse(visitor);
            }
        };

        // There is one render manager per game, so these don't have to be in the header, which half of the game
        // includes.
        vsg::ref_ptr<MapPictures> sMapPictures;
        std::unique_ptr<ObjectPaging> sObjectPaging;
        // Exists only with [Post Processing] enabled
        std::unique_ptr<PostProcessor> sPostProcessor;
        // Changed in the menu, applied at the start of the next frame
        bool sGammaContrastChanged = false;
        bool sTonemapChanged = true;

        void applyTonemapSettings(PostProcessor& postProcessor)
        {
            const std::string category = "Post Processing";
            postProcessor.setTonemap(Settings::Manager::getFloat("exposure", category),
                Settings::Manager::getInt("tonemapper", category), Settings::Manager::getBool("auto exposure", category),
                Settings::Manager::getFloat("auto exposure min", category),
                Settings::Manager::getFloat("auto exposure max", category));
            postProcessor.setBloom(Settings::Manager::getBool("bloom", category),
                Settings::Manager::getFloat("bloom intensity", category),
                Settings::Manager::getFloat("bloom threshold", category),
                Settings::Manager::getFloat("bloom radius", category));
        }

        // Subpixel offset of the projection for TAA, as a fraction of the screen
        vsg::vec2 sJitterUv;
        vsg::vec2 sPrevJitterUv;
        int sJitterIndex = 0;

        // The camera is turned with the mouse at the start of a frame, but the frame gets recorded much later. With
        // the late latch the recorded view is turned once more by the mouse motion that came in between. Only the
        // picture changes: the game does the same turn itself in the next frame.
        bool sLateLatch = true;

        // [Video] low latency switches all of it: NVIDIA Reflex, the short frame queue and the late latch
        void applyLowLatency(Render::Engine& engine)
        {
            const bool enabled = Settings::Manager::getBool("low latency", "Video");
            engine.setLowLatency(enabled && !Misc::isSwitchedOff("reflex"));
            engine.setFrameQueueLimit(enabled && !Misc::isSwitchedOff("framequeue"));
            sLateLatch = enabled && !Misc::isSwitchedOff("latelatch");
        }

        // The depth the short frame queue has settled on is kept in the settings, so the next game doesn't start by
        // dropping frames until it finds it again. A smaller depth is saved after it has worked for a minute. 3 is
        // almost no limit at all, one heavy scene must not make it permanent.
        constexpr int sMaxSavedQueueDepth = 2;
        int sSavedQueueDepth = 1;
        int sHeldQueueDepth = 0;
        std::chrono::steady_clock::time_point sHeldQueueSince;

        int readSavedQueueDepth()
        {
            return std::clamp(Settings::Manager::getInt("low latency queue depth", "Video"), 1, sMaxSavedQueueDepth);
        }

        void saveQueueDepth(int depth)
        {
            depth = std::clamp(depth, 1, sMaxSavedQueueDepth);
            if (depth == sSavedQueueDepth)
                return;
            sSavedQueueDepth = depth;
            Settings::Manager::setInt("low latency queue depth", "Video", depth);
            Log(Debug::Info) << "Short frame queue: depth " << depth << " remembered for the next games";
        }

        // depth is -1 when the queue isn't limited
        void trackQueueDepth(int depth)
        {
            if (depth <= 0)
            {
                sHeldQueueDepth = 0;
                return;
            }
            if (depth >= sSavedQueueDepth)
            {
                saveQueueDepth(depth);
                sHeldQueueDepth = 0;
                return;
            }
            const auto now = std::chrono::steady_clock::now();
            if (depth != sHeldQueueDepth)
            {
                sHeldQueueDepth = depth;
                sHeldQueueSince = now;
            }
            else if (now - sHeldQueueSince >= std::chrono::minutes(1))
                saveQueueDepth(depth);
        }

        // The turned view of this frame, restored after the second copyRecordCamera()
        struct LatchedView
        {
            bool active = false;
            vsg::dvec3 eye;
            vsg::dvec3 center;
            vsg::dvec3 up;
        };
        LatchedView sLatchedView;
        // For the statistics window
        double sLatchFreshnessSum = 0;
        int sLatchSamples = 0;
        int sLatchTurned = 0;

        // Keeps the first person model where the game has put it on the screen when the view gets turned by the
        // late latch. It only corrects the main view, water and shadows have their own.
        class LatchCorrection : public vsg::Inherit<vsg::Group, LatchCorrection>
        {
        public:
            bool active = false;
            vsg::dmat4 view;
            vsg::dmat4 correction;

            void accept(vsg::RecordTraversal& record) const override
            {
                auto state = record.getState();
                if (!active || !(state->modelviewMatrixStack.top() == view))
                {
                    traverse(record);
                    return;
                }
                state->modelviewMatrixStack.push(correction * view);
                traverse(record);
                state->modelviewMatrixStack.pop();
            }
        };
        vsg::ref_ptr<LatchCorrection> sLatchCorrection;

        // False when the mouse look won't turn the player in the next frame either: dead, knocked down, paralyzed
        // or exhausted
        bool playerCanTurn()
        {
            const MWWorld::Ptr player = MWMechanics::getPlayer();
            if (player.isEmpty() || !player.getClass().isActor())
                return false;
            const MWMechanics::CreatureStats& stats = player.getClass().getCreatureStats(player);
            return !stats.isDead() && !stats.getKnockedDown() && !stats.isParalyzed()
                && stats.getFatigue().getCurrent() >= 0.f;
        }

        // Turns the recorded view. Must be called after copyRecordCamera() and before anything uses that view.
        void applyLateLatch(const Camera& camera, const vsg::LookAt& game, vsg::LookAt& record, Scene& scene,
            const vsg::dmat4& projection, uint64_t recordFrame)
        {
            sLatchedView.active = false;
            if (sLatchCorrection)
                sLatchCorrection->active = false;
            bool turned = false;
            if (sLateLatch)
            {
                float x = 0.f;
                float y = 0.f;
                double sinceCapture = 0.0;
                const bool moved = MWInput::pendingMouseLook(x, y, sinceCapture);
                // Nobody turns that far within a part of a frame, it's the first mouse event after the start of the
                // game
                constexpr float maxTurn = 0.8f;
                vsg::LookAt latched;
                if (moved && std::abs(x) <= maxTurn && std::abs(y) <= maxTurn && playerCanTurn()
                    && camera.latchedView(x, y, latched))
                {
                    record.eye = latched.eye;
                    record.center = latched.center;
                    record.up = latched.up;
                    sLatchedView = { true, latched.eye, latched.center, latched.up };
                    if (sLatchCorrection && camera.isFirstPerson())
                    {
                        const vsg::dmat4 view = record.transform();
                        sLatchCorrection->view = view;
                        sLatchCorrection->correction = game.transform() * vsg::inverse_4x3(view);
                        sLatchCorrection->active = true;
                    }
                    turned = true;
                }
                if (sinceCapture > 0.0)
                {
                    sLatchFreshnessSum += sinceCapture;
                    ++sLatchSamples;
                    if (turned)
                        ++sLatchTurned;
                }
            }
            scene.catchUpLatchedSkins(projection * record.transform(), turned ? recordFrame : 0);
        }

        float halton(int index, int base)
        {
            float fraction = 1.f, result = 0.f;
            while (index > 0)
            {
                fraction /= static_cast<float>(base);
                result += fraction * static_cast<float>(index % base);
                index /= base;
            }
            return result;
        }

        // Effects are reloaded once the slider has been left alone for a moment
        bool sPostChainReload = false;
        std::chrono::steady_clock::time_point sPostChainReloadAt;
        bool sRenderScaleChanged = false;
        std::chrono::steady_clock::time_point sRenderScaleChangedAt;
        // The player is outside
        bool sShadowExterior = true;
        // The shadow map is rendered for the post processing effects only, the world itself has no shadows
        bool sShadowForEffects = false;
        // The effects need the shadow map in this frame: there is direct sunlight and the camera isn't under water
        bool sShadowSunNeeded = true;
    }

    RenderManager::RenderManager(Render::Engine& engine, vsg::ref_ptr<vsg::Node> gui,
        Resource::ResourceSystem* resourceSystem, DetourNavigator::Navigator& navigator)
        : mEngine(engine)
        , mResourceSystem(resourceSystem)
        , mFog(new FogManager)
        , mMinimumAmbientLuminance(Settings::shaders().mMinimumInteriorBrightness)
        , mNearClip(Settings::camera().mNearClip)
        , mViewDistance(Settings::camera().mViewingDistance)
        , mFieldOfView(Settings::camera().mFieldOfView)
    {
        if (Settings::Manager::getBool("enabled", "Post Processing") && Settings::Manager::getBool("hdr", "Post Processing"))
            Render::sceneColorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

        mEngine.stopInterface(); // from now on it is drawn together with the world
        vsg::ref_ptr<vsg::Context> context = vsg::Context::create(mEngine.getOrCreateDevice());
        // The pipelines of shadows, previews and maps are compiled with this context. The viewport count has to be
        // set even though the viewport itself is dynamic.
        context->defaultPipelineStates.emplace_back(vsg::ViewportState::create(mEngine.extent2D()));
        mEngine.setRenderPass(createMainRenderPass(context->device, mEngine.framebufferSamples(), mEngine.getPresentLayout(),
            !Settings::Manager::getBool("enabled", "Post Processing")));

        mOperationThreads = vsg::OperationThreads::create(1);

        mRenderModes.resize(Render_Count);
        mCamera.reset(new Camera);
        if (Settings::Manager::getBool("view over shoulder", "Camera"))
            mViewOverShoulderController.reset(new ViewOverShoulderController(mCamera.get()));

        mShadow = std::make_unique<Shadow>(*context, mEngine.getEnabledFeatures().depthClamp);

        mSceneData = std::make_unique<View::Scene>();
        // Far lights add hundreds of them. If there are more, the farthest ones are dropped.
        auto collectLights = vsg::ref_ptr{ new View::CollectLights(1024) };
        mCollectLights = collectLights;
        vsg::Descriptors descriptors = View::createLightingDescriptors(collectLights->data(), true);
        auto env = readEnv(resourceSystem->textureOptions);
        descriptors.emplace_back(env);
        vsg::Descriptors shadowDescriptors;
        if (auto shadowMap = mShadow->shadowMap())
            shadowDescriptors = { vsg::ref_ptr<vsg::Descriptor>(shadowMap),
                vsg::ref_ptr<vsg::Descriptor>(mShadow->shadow->shadowSampler()) };
        else
            shadowDescriptors = { View::dummyShadowMap(), View::dummyShadowSampler() };
        descriptors.insert(descriptors.end(), shadowDescriptors.begin(), shadowDescriptors.end());

        mProjectionMatrix = vsgUtil::JitteredPerspective::create();
        mRecordProjectionMatrix = vsgUtil::JitteredPerspective::create();
        // Reflection and refraction of the water. Their textures are in the descriptor set of the view, so they
        // have to exist before it.
        mRttContext = context;
        const uint32_t waterImages = waterImageSize();
        if (Render::Condition::sSupported)
            Render::Condition::load(*context->device);
        if (WaterVisibility::sSupported && !Misc::isSwitchedOff("watertest"))
            mWaterVisibility = std::make_unique<WaterVisibility>(context->device, resourceSystem->shaderOptions);

        // The world and the two views of the water. The setting can be changed while playing.
        std::array<std::shared_ptr<Render::OcclusionTest>, 3> occlusionTests;
        Render::OcclusionTest::sEnabled = Settings::Manager::getBool("occlusion culling", "Camera");
        if (Render::OcclusionTest::sSupported && !Misc::isSwitchedOff("occlusion"))
        {
            const auto pipeline = Render::OcclusionTest::createPipeline(resourceSystem->shaderOptions);
            const auto waterVisible = mWaterVisibility ? mWaterVisibility->visible() : vsg::ref_ptr<vsg::BufferInfo>();
            for (size_t i = 0; i < occlusionTests.size(); ++i)
                occlusionTests[i] = std::make_shared<Render::OcclusionTest>(
                    context->device, pipeline, i == 0 ? vsg::ref_ptr<vsg::BufferInfo>() : waterVisible);
        }

        mReflection = std::make_unique<WaterView>(WaterView::Kind::Reflection, *context, mEngine.sceneSamples(),
            waterImages, mRecordProjectionMatrix, *resourceSystem->shaderOptions,
            vsg::Descriptors{ env, View::dummyShadowMap(), View::dummyShadowSampler() }, mWaterVisibility.get(),
            occlusionTests[1]);
        vsg::Descriptors refractionShared{ env };
        refractionShared.insert(refractionShared.end(), shadowDescriptors.begin(), shadowDescriptors.end());
        mRefraction = std::make_unique<WaterView>(WaterView::Kind::Refraction, *context, mEngine.sceneSamples(),
            waterImages, mRecordProjectionMatrix, *resourceSystem->shaderOptions, refractionShared, mWaterVisibility.get(),
            occlusionTests[2]);
        mWaterScene = vsg::Switch::create();
        // Small feature culling. The water passes have their own threshold.
        const bool smallFeatureCulling = Settings::Manager::getBool("small feature culling", "Camera");
        const float waterFeaturePixels = smallFeatureCulling
            ? std::max(0.f, Settings::Manager::getFloat("small feature culling pixel size", "Water"))
            : 0.f;
        for (WaterView* waterView : { mReflection.get(), mRefraction.get() })
        {
            waterView->setSmallFeaturePixels(waterFeaturePixels);
            waterView->setScene(mWaterScene);
        }
        descriptors.emplace_back(mReflection->colorDescriptor());
        descriptors.emplace_back(mRefraction->depthDescriptor());
        descriptors.emplace_back(mRefraction->colorDescriptor());
        descriptors.emplace_back(mSceneData->descriptor());

        auto viewDescriptorSet = View::createViewDescriptorSet(descriptors);
        mSceneRoot = View::createDefaultState(viewDescriptorSet);
        mViewBindDescriptorSet = mSceneRoot->stateCommands[0].cast<vsg::BindDescriptorSet>();

        mPlayerGroup = vsg::Switch::create();

        mViewMatrix = vsg::LookAt::create();
        // The frame is recorded with a copy of the camera, see copyRecordCamera()
        mRecordViewMatrix = vsg::LookAt::create();
        mSceneCamera = vsg::Camera::create(
            mRecordProjectionMatrix, mRecordViewMatrix, vsg::ViewportState::create(mEngine.extent2D()));
        mGameCamera = vsg::Camera::create(mProjectionMatrix, mViewMatrix, mSceneCamera->viewportState);

        auto resourceHints = vsg::ResourceHints::create();
        uint32_t setsPerPool = 64;
        resourceHints->numDescriptorSets = setsPerPool;
        resourceHints->descriptorPoolSizes = {
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
            { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1 },
            { VK_DESCRIPTOR_TYPE_SAMPLER, 1 },
            //, builder->graphics->descriptorSetLayout {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2*setsPerPool },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4*setsPerPool },
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 7*setsPerPool }
            // }
        };
        vsg::ResourceRequirements resourceRequirements(resourceHints);
        mCompileContext = mEngine.createCompileContext();

        // Not more threads than the processor can run next to the main thread
        const int processors = std::max(2, static_cast<int>(std::thread::hardware_concurrency()));
        mScene = std::make_unique<Scene>(std::clamp<int>(Settings::cells().mAnimationThreads, 1, processors - 1));
        mScene->context = animContext(resourceSystem, mCompileContext);
        mScene->noParticlesContext = mScene->context;
        mScene->noParticlesContext.mask.particle = vsg::MASK_OFF;

        mEffects = std::make_unique<Effects>(mScene->context);
        mProjectiles = std::make_unique<Projectiles>(mScene->context);
        mSky = std::make_unique<Sky>(*resourceSystem, mCompileContext->clone(Mask_Sky), mEngine.getEnabledFeatures().occlusionQueryPrecise);
        mSky->createPrecipitation(mScene->context, *resourceSystem->builder);
        const float maxAnisotropy = mEngine.getEnabledFeatures().samplerAnisotropy
            ? mEngine.getOrCreatePhysicalDevice()->getProperties().limits.maxSamplerAnisotropy
            : 0.f;
        mWater = std::make_unique<Water>(resourceSystem, maxAnisotropy);
        if (mWaterVisibility)
            mWater->addVisibilityTest(mWaterVisibility->testNode());
        // The sky isn't clipped at the water level in the water passes, otherwise the horizon in the reflection
        // turns black
        mWaterSky = vsg::ref_ptr{ new vsgUtil::SetProjection };
        mWaterSky->projection = mRecordProjectionMatrix;
        auto waterSkyScope = vsgUtil::CullScope::create();
        waterSkyScope->children = { mSky->node() };
        mWaterSky->children = { waterSkyScope };
        mSimpleWater = std::make_unique<SimpleWater>(Constants::CellSizeInUnits, *mResourceSystem->builder, mResourceSystem->textureOptions);

        mTerrainStorage = std::make_unique<TerrainStorage>(mResourceSystem);
        mTerrain = std::make_unique<TerrainVsg::Paging>(mCompileContext->clone(Mask_Terrain), mResourceSystem->textureOptions, mResourceSystem->shaderOptions, mResourceSystem->builder->createSampler());
        mTerrain->lodFactor = std::max<float>(0.1f, Settings::terrain().mLodFactor);
        mTerrain->vertexLodMod = Settings::terrain().mVertexLodMod;

        mTerrainView = mTerrain->createView();
        mDebugView = std::make_unique<DebugView>(resourceSystem, *mCompileContext, navigator,
            [this](const osg::Vec3f& pos) { return getTerrainHeightAt(pos); });
        mPreview = std::make_unique<Preview>(*context, mEngine.sceneSamples(), mScene->context, mResourceSystem);
        mWorldMap = std::make_unique<WorldMap>(mCompileContext, mResourceSystem->shaderOptions, mOperationThreads);
        mMap = std::make_unique<Map>(*context, mEngine.sceneSamples(), mCompileContext, createMapScene(), mTerrain.get(), mViewDistance,
            Settings::map().mLocalMapResolution, mResourceSystem->shaderOptions);
        mMap->prepareScene = [this] { mScene->applyPoses(); };
        mMap->sceneComplete = [this] { return mScene->completeInNextFrame(); };
        mMap->tileDropped = [this](const vsg::ImageView* picture) { mWorldMap->dropTile(picture); };
        sMapPictures = MapPictures::create();
        sMapPictures->children = { vsg::ref_ptr{ mMap->getNode() }, vsg::ref_ptr{ mWorldMap->node() } };
        auto guiRenderTextures = vsg::Group::create();
        guiRenderTextures->children.emplace_back(mPreview->node());
        guiRenderTextures->children.emplace_back(sMapPictures);
        guiRenderTextures->children.emplace_back(mMap->getFogNode());

        mLightGrid
            = std::make_unique<View::LightGrid>(*resourceSystem->shaderOptions, viewDescriptorSet);
        auto computeGroup = vsg::Group::create();
        computeGroup->children = { View::preComputeBarrier(), mLightGrid->node(), mSky->resetNode() };
        if (Misc::isSwitchedOff("lightgrid"))
            computeGroup->children = { View::preComputeBarrier(), mSky->resetNode() };
        auto computeBinContents = vsgUtil::createBinSetter(Bin_Compute, computeGroup);
        auto viewRoot = vsg::Group::create();
        auto sceneCulling = vsgUtil::CullScope::create();
        sceneCulling->camera = mSceneCamera;
        if (smallFeatureCulling)
            sceneCulling->pixelSize
                = std::max(0.f, Settings::Manager::getFloat("small feature culling pixel size", "Camera"));
        sceneCulling->children = { mSceneRoot };
        viewRoot->children = { computeBinContents, sceneCulling };
        mView = vsgUtil::createSharedView(mSceneCamera, viewRoot);
        mView->viewDependentState = collectLights;
        mView->mask = ~Mask_GUI;
        mTransparentBin = Pipeline::TransparentBin::create(Bin_DepthSorted, vsg::Bin::DESCENDING);
        mFirstPersonTransparentBin = Pipeline::TransparentBin::create(Bin_DepthSorted, vsg::Bin::DESCENDING);
        mView->bins.push_back(mTransparentBin);

        mScreenshotSwitch = vsgUtil::PublishedSwitch::create();

        auto windowGraph = mEngine.createRenderGraph();
        mRenderGraph = windowGraph;
        mRenderGraph->children = { mView };
        // With post processing the world is rendered into an image and the window only shows the result
        vsg::ref_ptr<vsg::RenderGraph> postSceneGraph;
        if (Settings::Manager::getBool("enabled", "Post Processing") && mRenderGraph->window)
        {
            sPostProcessor = std::make_unique<PostProcessor>(context, mEngine.sceneSamples(), mEngine.extent2D(),
                resourceSystem->shaderOptions, *resourceSystem->getVFS(), resourceSystem->imageOptions,
                vsg::BufferInfo::create(mCollectLights->createEffectData(
                    mEngine.getOrCreatePhysicalDevice()->getProperties().limits.maxUniformBufferRange,
                    mRecordViewMatrix)),
                mShadow->effectShadowMap());
            sShadowForEffects = mShadow->shadow && sPostProcessor->shadowWanted();
            postSceneGraph = sPostProcessor->sceneGraph();
            postSceneGraph->children = { mView };
            mRenderGraph->children = { sPostProcessor->output() };
            sPostProcessor->setWindowGraph(mRenderGraph, mEngine.getPresentLayout());
            mSceneCamera->viewportState->set(0, 0, sceneExtent().width, sceneExtent().height);
        }

        if (mWaterVisibility)
        {
            const auto split = mWaterVisibility->split();
            split->firstOrder = -2;
            split->viewport = mSceneCamera->viewportState;
            if (sPostProcessor)
                sPostProcessor->setSplit(split);
            else
                windowGraph->split = split;
        }
        if (sPostProcessor)
            sPostProcessor->setOcclusionTest(occlusionTests[0]);
        else
            windowGraph->occlusion = occlusionTests[0];

        // The graph has no window to take the viewport from
        mGuiRenderGraph = vsg::RenderGraph::create();
        mGuiRenderGraph->viewportStateHint = vsg::STATIC_VIEWPORTSTATE;
        mGuiRenderGraph->framebuffer = mRenderGraph->framebuffer;
        mGuiRenderGraph->window = mRenderGraph->window;
        mGuiRenderGraph->renderPass = createGuiRenderPass(context->device, mEngine.framebufferSamples(), mEngine.getPresentLayout());
        mGuiRenderGraph->renderArea = mRenderGraph->renderArea;
        // The default handler of VSG resizes the render area as soon as the window changes, but the current frame
        // still has the old framebuffer. applyExtents() sets the area once the framebuffer is replaced.
        mGuiRenderGraph->windowResizeHandler = nullptr;
        mGuiRenderGraph->children = { gui };
        mGuiRenderGraph->contents = VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS; // see vsgAdapters::mygui::Render

        vsg::CommandGraphs threads;

        auto guiCommandGraph = mEngine.createCommandGraph(Pipeline::COMPUTE_SET);
        guiCommandGraph->children = { guiRenderTextures, mGuiRenderGraph };
        guiCommandGraph->submitOrder = 1;
        // GPU time of the whole frame. The first mark needs its own graph that is submitted before all others.
        const bool gpuTiming = sPostProcessor && sPostProcessor->timing();
        if (gpuTiming)
        {
            guiCommandGraph->children.push_back(sPostProcessor->timerMark("gui"));
            auto timerGraph = mEngine.createCommandGraph(Pipeline::COMPUTE_SET);
            timerGraph->submitOrder = -4;
            timerGraph->children = { sPostProcessor->timerStart() };
            threads.push_back(timerGraph);
            if (mWaterVisibility)
            {
                const auto split = mWaterVisibility->split();
                auto between = vsg::Group::create();
                between->children = { split->between, sPostProcessor->timerMark("opaque") };
                split->between = between;
            }
        }
        // The GUI reads the state of the game windows, so it is recorded in the main thread
        guiCommandGraph->setValue("syncRecord", true);
        threads.push_back(guiCommandGraph);

        // VSG records the bins in the order of this list, not by their numbers. The compute bin must be the last
        // one: it has its own command buffer, which runs before the frame, and all other bins add particles to it.
        mView->bins.push_back(vsg::Bin::create(Bin_SunQuery, vsg::Bin::NO_SORT));
        mView->bins.push_back(vsg::Bin::create(Bin_SunGlare, vsg::Bin::NO_SORT));

        auto computeBin = vsgUtil::ComputeBin::create(); // VUID-vkCmdDispatch-renderpass
        computeBin->binNumber = Bin_Compute;
        computeBin->commandGraph = mEngine.createCommandGraph(Pipeline::COMPUTE_SET);
        computeBin->commandGraph->submitOrder = -3;
        mView->bins.push_back(computeBin);

        mCommandGraph = mEngine.createCommandGraph(Pipeline::COMPUTE_SET);
        mCommandGraph->children = { View::postComputeBarrier(), mRenderGraph, mScreenshotSwitch };
        if (postSceneGraph)
            mCommandGraph->children = { View::postComputeBarrier(), sPostProcessor->scenePass(),
                sPostProcessor->timerAfterScene(), sPostProcessor->chainPass(),
                sPostProcessor->outputPass(), sPostProcessor->timerAfterOutput(),
                mScreenshotSwitch };
        threads.push_back(mCommandGraph);

        vsg::ref_ptr<vsg::Framebuffer> firstCascadeFramebuffer;
        vsg::ref_ptr<vsg::View> firstCascadeView;
        // The shadow maps are recorded in parallel to the frame, all of them by one thread
        vsg::ref_ptr<vsg::CommandGraph> castShadowGraph;
        if (mShadow->shadow)
        {
            castShadowGraph = mEngine.createCommandGraph(Pipeline::COMPUTE_SET);
            castShadowGraph->submitOrder = -3;
            threads.push_back(castShadowGraph);
            mRecordShadow = castShadowGraph->recordTraversal;
        }
        for (int i = 0; mShadow->shadow && i < mShadow->shadow->numCascades; ++i)
        {
            auto rg = mShadow->shadow->renderGraph(i);
            auto view = mShadow->shadow->cascadeView(i);
            // Note, createCastShadowScene(..) will omit root nodes that are not required so the record traversal won't have to traverse them.
            // The View's mask is set to allow the vsg::CompileManager::compile(..)'s ContextSelectionFunction to skip shadow compile contexts when models/subgraphs are added to the scene that don't require shadow casting.
            view->mask = mShadow->casterMask();
            view->bins = {
                vsg::Bin::create(Bin_DepthSorted, vsg::Bin::NO_SORT),
                vsgUtil::NullBin::create(Bin_Compute)
            };
            auto root = createCastShadowState();
            root->children = { view };
            rg->children = { root };
            castShadowGraph->children.push_back(mShadow->shadow->pass(i));
            if (gpuTiming)
                castShadowGraph->children.push_back(sPostProcessor->timerMark("shadow " + std::to_string(i)));
            if (i == 0)
            {
                firstCascadeFramebuffer = rg->framebuffer;
                firstCascadeView = view;
            }
        }

        // Reflection and refraction have separate command graphs, so they are recorded in parallel. They come after
        // the shadow maps and the particles, which are visible in the water too, and after the opaque part of the
        // world, see WaterVisibility.
        for (size_t i = 0; i < mWaterPasses.size(); ++i)
        {
            auto waterCommandGraph = mEngine.createCommandGraph(Pipeline::COMPUTE_SET);
            waterCommandGraph->submitOrder = -1;
            auto pass = vsg::Group::create();
            pass->children = { View::postComputeBarrier(), i == 0 ? mReflection->node() : mRefraction->node() };
            mWaterPasses[i] = vsg::Switch::create();
            mWaterPasses[i]->addChild(false, pass);
            waterCommandGraph->children = { mWaterPasses[i] };
            if (gpuTiming)
                waterCommandGraph->children.push_back(sPostProcessor->timerMark(i == 0 ? "reflection" : "refraction"));
            threads.push_back(waterCommandGraph);
            mWaterRecord[i] = waterCommandGraph->recordTraversal;
        }

        mRecord = mCommandGraph->recordTraversal;

        StaticBatches::MainView mainView;
        mainView.device = context->device;
        mainView.queueFamily = mCommandGraph->queueFamily;
        mainView.view = mView;
        mainView.traversal = mRecord;
        mainView.culling = sceneCulling;
        mainView.state = mSceneRoot;
        mainView.cells = &mScene->objectCells();
        mainView.graph = postSceneGraph ? postSceneGraph.get() : mRenderGraph.get();
        StaticBatches::setMainView(mainView);
        mEngine.setFrameStartListener(&StaticBatches::start);

        mEngine.setup(threads, getenv("VSGOPENMW_NO_VIEWER_THREADING") == 0);
        mEngine.setMultithreaded(Settings::Manager::getBool("multithreaded rendering", "Video"));
        sSavedQueueDepth = readSavedQueueDepth();
        Render::LowLatency::setQueueStartDepth(sSavedQueueDepth);
        applyLowLatency(mEngine);
        mEngine.setFramebufferListener(
            this, [this](const VkExtent2D& extent) { applyExtents(extent.width, extent.height); });

        // The compile contexts have to be added after setup(). Only then the device has a transfer task, and
        // without it the vertex buffers and textures never get to the GPU.
        // The render pass of the world differs from the one of the window with post processing, so the pipelines have
        // to be compiled for it.
        if (sPostProcessor && sPostProcessor->sceneFramebuffer())
            mCompileContext->compileManager->add(*sPostProcessor->sceneFramebuffer(), mView, resourceRequirements);
        else if (mRenderGraph->window)
            mCompileContext->compileManager->add(*mRenderGraph->window, mView, resourceRequirements);
        else
            mCompileContext->compileManager->add(*mRenderGraph->framebuffer, mView, resourceRequirements);
        if (firstCascadeFramebuffer)
            mCompileContext->compileManager->add(*firstCascadeFramebuffer, firstCascadeView);
        if (sPostProcessor)
        {
            mNormalsView = std::make_unique<NormalsView>(mView, mCompileContext);
            updateNormals();
            compileSoftParts();
            sPostProcessor->compileOutput(*mRenderGraph->window);
        }

        // The context above has created its textures before there was a transfer task, hand them over now
        if (auto device = mEngine.getOrCreateDevice())
        {
            if (auto transferTask = device->transferTask.ref_ptr())
            {
                context->transferTask = transferTask;
                context->record();
            }
        }

        updateProjectionMatrix();

        // Compiling these takes a while, so another thread does it
        auto objectsToCompile = vsg::Objects::create();
        objectsToCompile->children = {
            mWater->node(),
            mSky->node()
        };
        if (mWaterVisibility)
        {
            objectsToCompile->addChild(mWaterVisibility->split()->between);
            objectsToCompile->addChild(mWaterVisibility->createCover(false));
        }
        for (const auto& test : occlusionTests)
            if (test)
                objectsToCompile->addChild(test->boxes());
        mCompileOp = new vsgUtil::CompileOp(objectsToCompile, mCompileContext->clone(Mask_Water|Mask_Sky));
        mOperationThreads->add(mCompileOp);
        createIntersectorScene();
        applyWaterSettings();
        applyLightSettings();
    }

    RenderManager::~RenderManager()
    {
        if (mCacheUpdate)
            mCacheUpdate->wait();
        mEngine.setFrameStartListener({});
        StaticBatches::release(); // These use the device and other parts of the renderer, so they go first
        sObjectPaging.reset();
        sPostProcessor.reset();
        sMapPictures = {};
        sLatchCorrection = nullptr;
        mEngine.setFramebufferListener(this, {});
        if (mCompileOp)
            mCompileOp->wait();
    }

    void RenderManager::setStore(const MWWorld::ESMStore& store, const std::string& cachePath)
    {
        mTerrainStorage->setStore(&store);
        mTerrain->setStorage(
            mTerrainStorage.get(), groundTextureLimits(*mEngine.getOrCreatePhysicalDevice()));
        // The sizes of the models are cached on disk
        sObjectPaging = std::make_unique<ObjectPaging>(mScene->noParticlesContext);
        const boost::filesystem::path pagingCache = boost::filesystem::path(cachePath) / "objectpaging";
        boost::system::error_code error;
        boost::filesystem::create_directories(pagingCache, error);
        sObjectPaging->setStore(store, *mResourceSystem->getVFS(), pagingCache, pluginEncoding());
        if (Settings::Manager::getBool("enabled", "Groundcover"))
            mGroundcover = std::make_unique<Groundcover>(
                mResourceSystem, mScene->noParticlesContext, mOperationThreads, store, pluginEncoding());
        applyLightSettings();
        updateSceneChildren();
        // setSkyEnabled only does it when something changes, and the game may start outside
        updateShadowScenes();
    }

    RenderingInterface& RenderManager::getObjects()
    {
        return *mScene;
    }

    vsg::ref_ptr<vsg::Node> RenderManager::createMapScene()
    {
        // The water has its own mask, the borders of an interior map are calculated without it
        auto group = vsg::Switch::create();
        group->addChild(vsg::MASK_ALL, mScene->getObjects());
        group->addChild(vsg::Mask(Mask_Water), mSimpleWater->node());
        return group;
    }

    vsg::Group::Children RenderManager::createCastShadowScene(bool exterior)
    {
        vsg::Group::Children children;
        // No shadows in the world, but an effect wants the shadow map. Terrain and objects are enough for light
        // shafts, and there is no sun inside.
        if (!mShadow->surfaceShadows())
        {
            if (sShadowForEffects && sShadowSunNeeded && exterior)
            {
                children.push_back(mTerrainView->node());
                children.push_back(mScene->getObjects());
            }
            return children;
        }
        if (!exterior && !Settings::shadows().mEnableIndoorShadows)
            return children;

        if (Settings::shadows().mTerrainShadows)
            children.push_back(mTerrainView->node());
        if (exterior && Settings::shadows().mObjectShadows)
        {
            children.push_back(mScene->getObjects());
            if (sObjectPaging)
                children.push_back(sObjectPaging->node());
        }
        if (Settings::shadows().mActorShadows)
            children.push_back(mScene->getActors());
        if (Settings::shadows().mPlayerShadows)
            children.push_back(mPlayerGroup);
        return children;
    }

    void RenderManager::updateShadowScenes()
    {
        if (mShadow->shadow)
            mShadow->shadow->setCasters(createCastShadowScene(sShadowExterior));
    }

    void RenderManager::ensureCompiled()
    {
        if (mCompileOp)
        {
            mCompileOp->ensure();
            mCompileOp = {};
        }
    }

    void RenderManager::updateSceneChildren()
    {
        ensureCompiled();
        mSceneRoot->children.clear();
        // The water passes render the same things as the frame, except the water itself and precipitation. The
        // masks of the children are for reflectionMask().
        mWaterScene->children.clear();
        updateWaterPasses();
        mSimpleWater->setEnabled(mRenderModes[Render_Water]);
        const bool sky = mRenderModes[Render_Sky] && !Misc::isSwitchedOff("sky");
        // The frame starts with the solid buildings, then come the ground, the distant objects and the sky, so less of
        // them has to be shaded. Everything that may be transparent has to come after these.
        if (mRenderModes[Render_Scene])
        {
            if (!Misc::isSwitchedOff("objects"))
                mSceneRoot->addChild(StaticBatches::Chunks::create());
            auto distant = Render::OcclusionScene::create();
            if (mRenderModes[Render_Terrain] && !Misc::isSwitchedOff("terrain"))
                distant->addChild(Mask_Terrain, mTerrainView->node());
            if (sObjectPaging)
                distant->addChild(Mask_Static, sObjectPaging->mergedObjects());
            mSceneRoot->addChild(distant);
            mWaterScene->addChild(Mask_Terrain | Mask_Static, distant);
        }
        if (sky)
        {
            mWaterScene->addChild(Mask_Sky, mWaterSky);
            mSceneRoot->addChild(mSky->node());
            if (auto precipitation = mSky->precipitationNode())
                mSceneRoot->addChild(precipitation);
        }
        if (!mRenderModes[Render_Scene])
        {
            mSceneRoot->addChild(mDebugView->node());
            return;
        }
        if (!Misc::isSwitchedOff("player"))
        {
            mSceneRoot->addChild(mPlayerGroup);
            mWaterScene->addChild(vsg::MASK_ALL, mPlayerGroup);
        }
        if (!Misc::isSwitchedOff("objects"))
        {
            mSceneRoot->addChild(mScene->getObjects());
            mWaterScene->addChild(vsg::MASK_ALL, mScene->getObjects());
        }
        if (sObjectPaging)
        {
            mSceneRoot->addChild(sObjectPaging->separateObjects());
            mWaterScene->addChild(Mask_Static, sObjectPaging->separateObjects());
        }
        if (!Misc::isSwitchedOff("actors"))
        {
            mSceneRoot->addChild(mScene->getActors());
            mWaterScene->addChild(vsg::MASK_ALL, mScene->getActors());
        }
        mSceneRoot->addChild(mProjectiles->node());
        mSceneRoot->addChild(mEffects->node());
        mWaterScene->addChild(Mask_Effect, mProjectiles->node());
        mWaterScene->addChild(Mask_Effect, mEffects->node());
        if (mGroundcover)
        {
            mSceneRoot->addChild(mGroundcover->node());
            mWaterScene->addChild(Mask_Groundcover, mGroundcover->node());
        }
        mSceneRoot->addChild(mDebugView->node());
        // Water comes after everything opaque: without refraction it is transparent and doesn't write depth
        if (mRenderModes[Render_Water] && !Misc::isSwitchedOff("water"))
            mSceneRoot->addChild(mWater->node());
    }

    void RenderManager::createIntersectorScene()
    {
        mIntersectorScene = vsg::Group::create();
        mIntersectorScene->children = { mTerrainView->node(), mPlayerGroup, mScene->getObjects(), mScene->getActors() };
    }

    void RenderManager::setViewMode(ViewMode mode, bool enable)
    {
        // The masks below belong to the traversals that may still be recording the previous frame
        vsgUtil::beforeSceneChange("setViewMode");
        vsg::Mask mask = vsg::MASK_OFF;
        if (mode == ViewMode::Scene)
            mask = ~Mask_GUI;

        auto& traversalMask = mRecord->traversalMask;
        if (enable)
            traversalMask |= mask;
        else
            traversalMask &= ~mask;
        if (mRecordShadow)
            mRecordShadow->traversalMask = enable ? mask : vsg::MASK_OFF;
        if (mode == ViewMode::Scene)
        {
            for (auto& waterRecord : mWaterRecord)
            {
                if (waterRecord)
                    waterRecord->traversalMask = enable ? vsg::MASK_ALL : vsg::MASK_OFF;
            }
        }
    }

    // The normals of the world are only drawn if an effect reads them. Has to be called in the main thread after the effects
    // have changed, and nothing else may be compiled meanwhile.
    void RenderManager::updateNormals()
    {
        const bool wanted = sPostProcessor->normalsWanted();
        if (wanted == sPostProcessor->drawsNormals())
            return;
        vsgUtil::beforeSceneChange("normals");
        // Compiles the pipelines again that it changes, so they have to exist
        const bool wireframe = mWireframe;
        if (wireframe)
            toggleRenderMode(Render_Wireframe);
        sPostProcessor->setDrawsNormals(wanted);
        if (!wanted)
            mNormalsView->disable();
        else if (!mNormalsView->enable(*sPostProcessor->sceneFramebuffer()))
        {
            Log(Debug::Error) << "Error: failed to compile the pipelines for the normals, the effects get calculated ones";
            PostProcessor::setNormalsSupported(false);
            sPostProcessor->setDrawsNormals(false);
        }
        if (wireframe)
            toggleRenderMode(Render_Wireframe);
    }

    // Only needed if there are effects, see Pipeline::TransparentBin. Nothing else may be compiled meanwhile.
    void RenderManager::compileSoftParts()
    {
        if (mSoftPartsCompiled || !sPostProcessor->hasEffects())
            return;
        mSoftPartsCompiled = mResourceSystem->builder->graphics->compileSoftParts(*mCompileContext);
        if (!mSoftPartsCompiled)
            Log(Debug::Error) << "Error: failed to compile the pipelines for soft edges, effects will draw outlines around leaves";
    }

    // Returns the alpha from which on blended objects are solid for the effects, 0 without effects
    float RenderManager::updateSoftParts()
    {
        const bool separate = mSoftPartsCompiled && sPostProcessor && sPostProcessor->effectsActive();
        if (separate != mTransparentBin->separateSoftParts)
        {
            vsgUtil::beforeSceneChange("soft edges");
            mTransparentBin->separateSoftParts = separate;
            mFirstPersonTransparentBin->separateSoftParts = separate;
        }
        return separate ? 0.499f : 0.f; // the same limit as in OpenMW
    }

    bool RenderManager::toggleRenderMode(RenderMode mode)
    {
        switch (mode)
        {
            case Render_Pathgrid:
            case Render_NavMesh:
            case Render_RecastMesh:
            case Render_ActorsPaths:
                return mDebugView->toggle(mode);
            case Render_Wireframe:
            {
                mWireframe = !mWireframe;
                vsgUtil::beforeSceneChange("wireframe");
                const Pipeline::Graphics& graphics = *mResourceSystem->builder->graphics;
                bool compiled = setWireframe(mWireframe, *mView, *mSceneRoot, graphics, *mCompileContext);
                if (mNormalsView)
                    compiled = setWireframe(mWireframe, mNormalsView->view(), *mSceneRoot, graphics, *mCompileContext)
                        && compiled;
                if (!compiled)
                    Log(Debug::Error) << "Error: failed to compile the pipelines of the wireframe mode";
                return mWireframe;
            }
            default:
                break;
        }
        vsgUtil::beforeSceneChange("toggleRenderMode");
        bool enabled = mRenderModes[mode].toggled = !mRenderModes[mode].toggled;
        updateSceneChildren();
        return enabled;
    }

    void RenderManager::setRenderModeActive(RenderMode mode, bool active)
    {
        vsgUtil::beforeSceneChange("setRenderModeActive");
        if (mRenderModes[mode].active != active || mSceneRoot->children.empty())
        {
            mRenderModes[mode].active = active;
            updateSceneChildren();
        }

        if (!active && mode == Render_Terrain)
            mTerrain->clearView(*mTerrainView);
    }

    Resource::ResourceSystem* RenderManager::getResourceSystem()
    {
        return mResourceSystem;
    }

    const MWAnim::Context& RenderManager::getAnimContext()
    {
        return mScene->context;
    }

    void RenderManager::setNightEyeFactor(float factor)
    {
        mNightEyeFactor = factor;
    }

    void RenderManager::setAmbientColour(const vsg::vec4& colour)
    {
        mAmbientColor = colour;
    }

    void RenderManager::skySetDate(int day, int month)
    {
        mSky->setDate(day, month);
    }

    int RenderManager::skyGetMasserPhase() const
    {
        return mSky->getMasserPhase();
    }

    int RenderManager::skyGetSecundaPhase() const
    {
        return mSky->getSecundaPhase();
    }

    void RenderManager::skySetMoonColour(bool red)
    {
        mSky->setMoonColour(red);
    }

    void RenderManager::configureAmbient(const ESM::Cell& cell)
    {
        auto ambient = vsg::vec4(MWAnim::rgbColor(cell.mAmbi.mAmbient), 1.f);
        if (!cell.isExterior() && !(cell.mData.mFlags & ESM::Cell::QuasiEx))
            MWAnim::brighten(ambient, mMinimumAmbientLuminance);
        setAmbientColour(ambient);

        auto diffuse = vsg::vec4(MWAnim::rgbColor(cell.mAmbi.mSunlight), 1.f);
        mLightDiffuse = diffuse;
        mLightSpecular = diffuse;
        mLightPosition = vsg::vec3(-0.15f, 0.15f, 1.f);
    }

    void RenderManager::setSunColour(const osg::Vec4f& diffuse, const osg::Vec4f& specular)
    {
        mLightDiffuse = toVsg(diffuse);
        mLightSpecular = toVsg(specular);
    }

    void RenderManager::setSunDirection(const osg::Vec3f& direction)
    {
        osg::Vec3 position = direction * -1;
        mLightPosition = toVsg(position);
        mSky->setSunDirection(position);
    }

    void RenderManager::addCell(const MWWorld::CellStore* store)
    {
        vsgUtil::beforeSceneChange("addCell");
        mDebugView->addCell(store);
        // The water ripples are calculated relative to this point. The reflection inside always includes statics.
        const ESM::Cell* cell = store->getCell();
        const bool interior = !cell->isExterior();
        if (interior)
            mWaterOrigin = vsg::vec2(0.f, 0.f);
        else
            mWaterOrigin = vsg::vec2((cell->mData.mX + 0.5f) * Constants::CellSizeInUnits,
                (cell->mData.mY + 0.5f) * Constants::CellSizeInUnits);
        if (interior != mWaterInterior)
        {
            mWaterInterior = interior;
            mReflection->setMask(mWaterShader ? reflectionMask() : vsg::MASK_OFF);
        }
    }

    void RenderManager::removeCell(const MWWorld::CellStore* store)
    {
        vsgUtil::beforeSceneChange("removeCell");
        mDebugView->removeCell(store);
        mWater->removeCell(store);
        mScene->removeCell(store);
    }

    void RenderManager::updateTerrain(const vsg::dvec3& pos)
    {
        if (auto compile = mTerrain->updateView(*mTerrainView, pos, mViewDistance, mTerrainGrid))
            compile->compile();
    }

    void RenderManager::changeCellGrid(const osg::Vec3f& pos)
    {
        vsgUtil::beforeSceneChange("changeCellGrid");
        updateTerrain(vsg::dvec3(toVsg(pos)));
    }

    void RenderManager::pruneCache()
    {
        static const auto sStart = std::chrono::steady_clock::now();
        const double time = std::chrono::duration<double>(std::chrono::steady_clock::now() - sStart).count();
        mCacheUpdate = new vsgUtil::OperationFunc([this, time]() {
            mResourceSystem->updateCache(time);
            if (!mScene->context.releaseUnused(time, mResourceSystem->getExpiryDelay()))
                return;
            vsgUtil::releaseUnused(mResourceSystem->modelTextureOptions);
            mTerrain->pruneCache();
            mTerrainStorage->pruneCache();
        });
        getOperationThreads()->add(mCacheUpdate);
    }

    void RenderManager::updateCache()
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - mLastCacheUpdate < std::chrono::seconds(1) || (mCacheUpdate && !mCacheUpdate->done))
            return;
        mLastCacheUpdate = now;
        pruneCache();
    }

    Sky* RenderManager::getSky()
    {
        ensureCompiled();
        return mSky.get();
    }

    void RenderManager::setSkyEnabled(bool enabled)
    {
        // The weather calls this every frame inside
        if (mRenderModes[Render_Sky].active == enabled && sShadowExterior == enabled && !mSceneRoot->children.empty())
            return;
        vsgUtil::beforeSceneChange("setSkyEnabled");
        setRenderModeActive(Render_Sky, enabled);
        sShadowExterior = enabled;

        updateShadowScenes();
    }

    bool RenderManager::toggleBorders()
    {
        return mDebugView->toggleBorders();
    }

    void RenderManager::showCollisionShapes(const DebugDrawer* shapes)
    {
        if (shapes)
            mDebugView->setCollisionShapes(shapes->vertices(), shapes->colors());
        else
            mDebugView->setCollisionShapes({}, {});
    }

    void RenderManager::updateSceneData()
    {
        bool isUnderwater
            = mRenderModes[Render_Water].active && mWater->isUnderwater(vsg::vec3(toVsg(mCamera->getPosition())));
        auto fogColor = mFog->getFogColor(isUnderwater);
        mRenderGraph->setClearValues(VkClearColorValue{ { fogColor.x, fogColor.y, fogColor.z, 1 } });
        if (sPostProcessor)
            sPostProcessor->setClearColor(VkClearColorValue{ { fogColor.x, fogColor.y, fogColor.z, 1 } });

        mSceneData->setFogRange(mFog->getFogStart(isUnderwater), mFog->getFogEnd(isUnderwater));

        auto& sceneData = mSceneData->value();
        sceneData.fogColor = vsg::vec4(fogColor[0], fogColor[1], fogColor[2], 1.f);
        if (mGroundcover && mPlayer)
        {
            const osg::Vec3f position = MWMechanics::getPlayer().getRefData().getPosition().asVec3();
            sceneData.playerPos = vsg::vec4(position.x(), position.y(), position.z(), mSky->getBaseWindSpeed());
        }

        auto ambient = mAmbientColor;
        ambient += vsg::vec4(0.7, 0.7, 0.7, 0.0) * mNightEyeFactor;
        sceneData.ambient = ambient;
        sceneData.skyColor
            = mRenderModes[Render_Sky] ? mSky->getSkyColor() : mFog->getFogColor(false) * vsg::vec4(1.3, 1.3, 1.3, 1);
        sceneData.rainIntensity = mRenderModes[Render_Sky] ? mSky->getRainIntensity() : 0;
        sceneData.lightDiffuse = mLightDiffuse;
        sceneData.lightSpecular = mLightSpecular;
        sceneData.invView = vsg::mat4(vsg::inverse_4x3(mRecordViewMatrix->transform()));
        mSceneData->setLightPosition(mLightPosition, sceneData.invView);
        sceneData.lightViewPos.a = mRenderModes[Render_Sky] ? mSky->getLightSize() : 8.f;
        // Tells the water shader which of the textures are rendered at all
        sceneData.reflections = mRenderModes[Render_Water] ? mWaterReflectionFlags : 0.f;

        const auto& vp = mSceneCamera->getViewport();
        sceneData.resolution = { vp.width, vp.height };
        // The textures keep the detail for the size of the window
        sceneData.lodBias = sPostProcessor ? std::log2(sPostProcessor->renderScale()) : 0.f;
        sceneData.solidAlpha = updateSoftParts();
        sceneData.sunDisc = mRenderModes[Render_Sky] ? mSky->getSunDisc() : 2.f;
        mShadow->update(*mRecordViewMatrix, sceneData, mLightPosition, !sShadowExterior);

        if (mWaterPasses[0]->children[0].mask != vsg::MASK_OFF)
        {
            const float level = mWater->getHeight();
            const vsg::dmat4 view = mRecordViewMatrix->transform();
            const ScreenArea area = visibleWater(view, level);
            const float distortion = mWater->getMaxDistortion(sceneData.rainIntensity);
            mReflection->update(view, level, area, distortion, sceneData, mLightPosition);
            mRefraction->update(view, level, area, distortion, sceneData, mLightPosition);
            if (mWaterVisibility)
                mWaterVisibility->update(!area.empty(), distortion, mReflection->resolution());
            mReflection->setClearColor(sceneData.fogColor);
            mRefraction->setClearColor(sceneData.fogColor);
            sceneData.refractionInvProjection = vsg::mat4(mRefraction->inverseProjection());
            sceneData.waterOrigin = vsg::vec4(mWaterOrigin.x, mWaterOrigin.y, level, 0.f);
        }
        else if (mWaterVisibility)
            mWaterVisibility->update(false, 0.f, mReflection->resolution());

        mSceneData->dirty();
        mLightGrid->update();
    }

    void RenderManager::configureFog(const ESM::Cell& cell)
    {
        mFog->configure(mViewDistance, cell);
    }

    void RenderManager::configureFog(
        float fogDepth, float underwaterFog, float dlFactor, float dlOffset, const vsg::vec4& color)
    {
        mFog->configure(mViewDistance, fogDepth, underwaterFog, dlFactor, dlOffset, color);
    }

    void RenderManager::compileAllPending()
    {
        mScene->compileAllPending();
    }

    void RenderManager::onFrame(float dt)
    {
        mUpdated = false;
        trackQueueDepth(mEngine.frameTimes().queueDepth);
        // The previous frame has been recorded by now, so its data may be changed
        if (sRenderScaleChanged && std::chrono::steady_clock::now() >= sRenderScaleChangedAt)
            applyRenderScale();
        copyRecordCamera();
        mScene->publish();
        mSky->publish();
        mWater->publish();
        // Set the projection offset for TAA before anything uses the projection. It goes through 8 points of the
        // Halton sequence within a pixel.
        {
            sPrevJitterUv = sJitterUv;
            sJitterUv = vsg::vec2();
            vsgUtil::projectionJitter() = vsg::dvec2();
            const auto extent = sceneExtent();
            if (sPostProcessor && sPostProcessor->jitterWanted() && extent.width > 0 && extent.height > 0)
            {
                constexpr int phases = 8;
                sJitterIndex = sJitterIndex % phases + 1;
                const vsg::dvec2 pixels(halton(sJitterIndex, 2) - 0.5, halton(sJitterIndex, 3) - 0.5);
                const vsg::dvec2 ndc(2.0 * pixels.x / extent.width, 2.0 * pixels.y / extent.height);
                vsgUtil::projectionJitter() = ndc;
                sJitterUv = vsg::vec2(static_cast<float>(ndc.x * 0.5), static_cast<float>(ndc.y * 0.5));
            }
        }
        // The game moves the bones while the frame is being recorded, so the renderer gets a copy of the pose
        const uint64_t recordFrame = Anim::sRecordFrame.fetch_add(1, std::memory_order_relaxed) + 1;
        if (mPlayer)
            mPlayer->publishRecordPose(recordFrame);
        if (const MWBase::World* world = MWBase::Environment::get().getWorld())
            vsgUtil::NightDaySwitch::sMode.store(world->getNightDayMode(), std::memory_order_relaxed);
        Npc::compileDeferred();
        mScene->compilePending();
        sMapPictures->enabled = true;
        mScene->updateStaticBatches();
        mScreenshotSwitch->publish();
        vsgUtil::publish(mEffects->node().get());
        vsgUtil::publish(mProjectiles->node().get());
        // From here on mRecordViewMatrix may be turned further than the camera of the game
        applyLateLatch(*mCamera, *mViewMatrix, *mRecordViewMatrix, *mScene, mRecordProjectionMatrix->transform(),
            recordFrame);
        updateSceneData();
        // The data of the frame for the effects, the same as in OpenMW
        if (sPostProcessor)
        {
            const bool underwater
                = mRenderModes[Render_Water].active && mWater->isUnderwater(vsg::vec3(toVsg(mCamera->getPosition())));
            PostFrameData data;
            data.projection = mProjectionMatrix->transform();
            data.view = mRecordViewMatrix->transform();
            data.eyePos = vsg::vec3(mRecordViewMatrix->eye);
            const vsg::dvec3 forward = mRecordViewMatrix->center - mRecordViewMatrix->eye;
            data.eyeVec = vsg::length(forward) > 0.0 ? vsg::vec3(vsg::normalize(forward)) : vsg::vec3(0.f, 1.f, 0.f);
            data.fogColor = mFog->getFogColor(underwater);
            data.fogNear = mFog->getFogStart(underwater);
            data.fogFar = mFog->getFogEnd(underwater);
            data.ambientColor = mAmbientColor;
            data.skyColor = mSceneData->value().skyColor;
            data.sunColor = mLightDiffuse;
            data.sunPos = mLightPosition;
            data.nearClip = mNearClip;
            data.farClip = mViewDistance;
            data.fov = getFieldOfView();
            data.waterHeight = mWater->getHeight();
            data.waterEnabled = mRenderModes[Render_Water].active;
            data.underwater = underwater;
            data.interior = !sShadowExterior;
            data.simulationTime = mSceneData->value().time;
            data.deltaSimulationTime = dt;
            data.jitter = vsg::vec4(sJitterUv.x, sJitterUv.y, sPrevJitterUv.x, sPrevJitterUv.y);
            // Without direct sunlight the shadow map isn't needed. That changes rarely, at dusk and dawn or in bad
            // weather.
            if (sShadowForEffects && mShadow->shadow && !mShadow->surfaceShadows())
            {
                const bool needed = postProcessSunVisibility() > 0.f && !underwater;
                if (needed != sShadowSunNeeded)
                {
                    sShadowSunNeeded = needed;
                    vsgUtil::beforeSceneChange("effect shadows sun");
                    updateShadowScenes();
                }
            }
            // Shadow cascades for omw_GetSunShadow
            if (mShadow->shadow && sShadowExterior
                && (mShadow->surfaceShadows() || (sShadowForEffects && sShadowSunNeeded)))
            {
                const auto& scene = mSceneData->value();
                const int cascades = std::min(mShadow->shadow->numCascades, 4);
                for (int i = 0; i < cascades; ++i)
                {
                    data.shadow.viewToCascade[i] = scene.viewToCascadeProj[i];
                    data.shadow.widths[i] = scene.cascadeWidths[i];
                }
                data.shadow.lightView = scene.lightViewPos;
                data.shadow.cascades = cascades;
                data.shadow.resolution = static_cast<float>(mShadow->shadow->resolution);
            }
            // Motion vectors for TAA also cover moving actors and the player in third person. If there are too
            // many, the nearest ones win.
            if (sPostProcessor->jitterWanted())
            {
                const bool thirdPerson = mPlayer && !mCamera->isFirstPerson();
                mScene->collectMovingActors(recordFrame, thirdPerson ? mPlayer.get() : nullptr,
                    MWMechanics::getPlayer(), data.projection * data.view, data.movingObjects);
                // The nearest ones come first, they share the limit on parts
                const vsg::dvec3 eye = mRecordViewMatrix->eye;
                auto distance = [&eye](const MovingObject& object) {
                    return vsg::length2(vsg::dvec3(object.current[3][0], object.current[3][1], object.current[3][2]) - eye);
                };
                auto nearer = [&](const MovingObject& a, const MovingObject& b) { return distance(a) < distance(b); };
                if (data.movingObjects.size() > sMaxMovingObjects)
                {
                    std::partial_sort(data.movingObjects.begin(), data.movingObjects.begin() + sMaxMovingObjects,
                        data.movingObjects.end(), nearer);
                    data.movingObjects.resize(sMaxMovingObjects);
                }
                else
                    std::sort(data.movingObjects.begin(), data.movingObjects.end(), nearer);
            }
            if (MWBase::World* world = MWBase::Environment::get().getWorld())
            {
                data.gameHour = world->getTimeStamp().getHour();
                data.windSpeed = world->getWindSpeed();
            }
            // Not while another thread is compiling, the GPU has to be idle
            const auto reload = sPostChainReload && std::chrono::steady_clock::now() >= sPostChainReloadAt
                ? mCompileContext->tryLock()
                : std::unique_lock<std::recursive_mutex>();
            if (reload)
            {
                sPostChainReload = false;
                sPostProcessor->reloadChain();
                updateNormals();
                compileSoftParts();
                sPostProcessor->compileOutput(*mRenderGraph->window);
                const bool effectShadows = mShadow->shadow && !mShadow->surfaceShadows() && sPostProcessor->shadowWanted();
                if (mShadow->shadow && !mShadow->surfaceShadows() && effectShadows != sShadowForEffects)
                {
                    sShadowForEffects = effectShadows;
                    vsgUtil::beforeSceneChange("effect shadows");
                    updateShadowScenes();
                    Log(Debug::Info) << "Shadows for effects: " << (effectShadows ? "on" : "off");
                }
            }
            sPostProcessor->update(data);
            // The effect draws its own sun
            mSky->setSunglare(!sPostProcessor->sunglareDisabled());
            if (sGammaContrastChanged)
            {
                sGammaContrastChanged = false;
                sPostProcessor->setGammaContrast(
                    Settings::Manager::getFloat("gamma", "Video"), Settings::Manager::getFloat("contrast", "Video"));
                sPostProcessor->setSharpness(Settings::Manager::getFloat("sharpness", "Video"));
            }
            if (sTonemapChanged)
            {
                sTonemapChanged = false;
                applyTonemapSettings(*sPostProcessor);
            }
        }
        if (mRenderModes[Render_Terrain]
            && mTerrain->isOutdated(*mTerrainView, mRecordViewMatrix->eye, mViewDistance, mTerrainGrid))
        {
            // The view reaches further than needed. If another thread is compiling, it can change in the next frame.
            if (const auto lock = mCompileContext->tryLock())
                updateTerrain(mRecordViewMatrix->eye);
        }
        if (mGroundcover)
        {
            const MWBase::World* world = MWBase::Environment::get().getWorld();
            mGroundcover->update(mRecordViewMatrix->eye, world && world->isCellExterior());
        }
        if (sObjectPaging)
        {
            // Radians per pixel, decides when a simplified copy is good enough
            const double height = std::max(1u, sceneExtent().height);
            const double pixelAngle = 2.0 * std::tan(vsg::radians(double(mFieldOfView)) * 0.5) / height;
            sObjectPaging->update(mRecordViewMatrix->eye, mViewDistance, pixelAngle, !mScene->hasPending());
        }
        // The projection may have changed above
        copyRecordCamera();
        if (sLatchedView.active)
        {
            mRecordViewMatrix->eye = sLatchedView.eye;
            mRecordViewMatrix->center = sLatchedView.center;
            mRecordViewMatrix->up = sLatchedView.up;
        }
    }

    // The copy may only be changed while no frame is being recorded, that is from onFrame()
    void RenderManager::copyRecordCamera()
    {
        mRecordViewMatrix->eye = mViewMatrix->eye;
        mRecordViewMatrix->center = mViewMatrix->center;
        mRecordViewMatrix->up = mViewMatrix->up;
        mRecordProjectionMatrix->fieldOfViewY = mProjectionMatrix->fieldOfViewY;
        mRecordProjectionMatrix->aspectRatio = mProjectionMatrix->aspectRatio;
        mRecordProjectionMatrix->nearDistance = mProjectionMatrix->nearDistance;
        mRecordProjectionMatrix->farDistance = mProjectionMatrix->farDistance;
    }

    vsg::ref_ptr<vsg::Data> RenderManager::screenshot360()
    {
        if (!mPlayer || mCamera->isVanityOrPreviewModeEnabled())
        {
            Log(Debug::Warning) << "Spherical screenshots are not allowed in preview mode.";
            return {};
        }
        const VkExtent2D window = mEngine.extent2D();
        const std::optional<Panorama> panorama
            = Panorama::parse(Settings::Manager::getString("screenshot type", "Video"), window.width, window.height);
        if (!panorama)
            return {};

        // The window keeps the last picture while the views are rendered
        Loading::Listener& loadingScreen = *MWBase::Environment::get().getWindowManager()->getLoadingScreen();
        loadingScreen.loadingOn(false);
        bool done = mEngine.frame();

        // No frame is being recorded now. Time stands still for all views, and every actor needs a skin.
        const auto playerNodes = mPlayerGroup->children;
        if (mCamera->isFirstPerson())
            mPlayerGroup->children.clear();
        const bool lateLatch = sLateLatch;
        sLateLatch = false;
        mSky->setSunglare(false); // it covers the whole view that faces the sun
        mSky->update(0.f);
        mEffects->update(0.f);
        mProjectiles->update(0.f);
        mWater->update(0.f, mSceneData->value().time);
        mPlayer->update(0.f);
        mScene->updateAll();

        // The views are squares in the middle of the window
        const uint32_t size = std::min(window.width, window.height);
        const VkRect2D area{ { static_cast<int32_t>((window.width - size) / 2),
                                 static_cast<int32_t>((window.height - size) / 2) },
            { size, size } };
        const std::optional<float> fieldOfView = mFieldOfViewOverride;
        overrideFieldOfView(
            static_cast<float>(vsg::degrees(2.0 * std::atan(Panorama::tangent(size) * window.height / size))));

        const vsg::LookAt view = *mViewMatrix;
        const vsg::dvec3 forward = vsg::normalize(view.center - view.eye);
        const vsg::dvec3 right = vsg::normalize(vsg::cross(forward, view.up));
        const vsg::dvec3 up = vsg::cross(right, forward);
        auto toWorld = [&](const vsg::dvec3& v) { return right * v.x + forward * v.y + up * v.z; };

        // TAA has to forget the last view, other effects may use the previous frame as well
        const int frames = !sPostProcessor ? 1 : sPostProcessor->jitterWanted() ? 8 : 2;
        vsg::ref_ptr<vsg::Device> device(mCompileContext->device);
        Panorama::Pictures pictures;
        for (size_t i = 0; i < pictures.size() && done; ++i)
        {
            mViewMatrix->center = view.eye + toWorld(Panorama::sSides[i].forward);
            mViewMatrix->up = toWorld(Panorama::sSides[i].up);
            vsg::ref_ptr<vsg::Image> image;
            for (int frame = 1; frame <= frames && done; ++frame)
            {
                if (frame == frames)
                {
                    auto [commands, target] = Render::createDownloadCommands(device, mEngine.colorImageView(0)->image,
                        area, Render::compatibleColorFormat, mEngine.getPresentLayout());
                    mScreenshotSwitch->children = { { true, commands } };
                    image = target;
                }
                onFrame(0.f);
                done = mEngine.frame();
            }
            mScreenshotSwitch->children.clear();
            const VkExtent2D current = mEngine.extent2D();
            done = done && current.width == window.width && current.height == window.height;
            if (!done)
                break;
            vkDeviceWaitIdle(*device);
            pictures[i] = vsg::ubvec4Array2D::create(size, size, vsg::Data::Properties(image->format));
            done = Render::mapAndCopy(device, image, pictures[i]);
        }

        sLateLatch = lateLatch;
        mSky->setSunglare(!sPostProcessor || !sPostProcessor->sunglareDisabled());
        mFieldOfViewOverride = fieldOfView;
        updateProjectionMatrix();
        mViewMatrix->center = view.center;
        mViewMatrix->up = view.up;
        copyRecordCamera();
        mPlayerGroup->children = playerNodes;
        mScreenshotSwitch->publish();
        loadingScreen.loadingOff();

        if (!done)
        {
            Log(Debug::Error) << "Error: Can't take screenshot, the window has changed";
            return {};
        }
        return panorama->combine(pictures);
    }

    void RenderManager::preloadCommonAssets()
    {
        auto model = [](const char* setting) { return Settings::Manager::getString(setting, "Models"); };
        mSky->preload(*mOperationThreads,
            { model("weatherashcloud"), model("weatherblightcloud"), model("weathersnow"), model("weatherblizzard") });

        // The player loads the other ones right after the start
        mOperationThreads->add(vsg::ref_ptr{ new vsgUtil::OperationFunc([context = mScene->context]() {
            for (const std::string* file :
                { &context.files.baseanimfemale, &context.files.baseanimkna, &context.xargonianswimkna })
            {
                try
                {
                    context.readAnimation(*file);
                }
                catch (const std::exception&)
                {
                    // The error is shown when an actor needs the file
                }
            }
        }) });
    }

    void RenderManager::waitForEarlyTransfer()
    {
        mEngine.waitForEarlyTransfer();
    }

    void RenderManager::waitForRecording()
    {
        mEngine.waitForRecording();
    }

    void RenderManager::startUpdate(float dt, bool paused)
    {
        mScene->startUpdate(paused ? 0.f : dt);
    }

    void RenderManager::updateAfterError(float dt)
    {
        if (mUpdated)
            return;
        waitForRecording();
        update(dt, false);
    }

    void RenderManager::update(float dt, bool paused)
    {
        mUpdated = true;
        if (paused)
            dt = 0;
        else
            mSceneData->value().time += dt;

        mEffects->update(dt);
        mProjectiles->update(dt);
        // The world is updated while the previous frame is still being recorded, so the next one gets a copy of the
        // poses
        const uint64_t recordFrame = Anim::nextRecordFrame();
        Anim::publishRecordPose(*mEffects->node(), recordFrame);
        Anim::publishRecordPose(*mProjectiles->node(), recordFrame);
        if (mRenderModes[Render_Sky])
        {
            mSky->setCamera(mViewMatrix->eye,
                mRenderModes[Render_Water].active && mWater->isUnderwater(vsg::vec3(toVsg(mCamera->getPosition()))));
            mSky->update(dt);
            Anim::publishRecordPose(*mSky->node(), recordFrame);
            if (auto precipitation = mSky->precipitationNode())
                Anim::publishRecordPose(*precipitation, recordFrame);
        }
        mWater->update(dt, mSceneData->value().time);

        mPlayer->update(dt);
        if (!mScene->isUpdating())
            mScene->startUpdate(dt);
        mScene->finishUpdate();
        mDebugView->updateNavMeshes();
        if (mViewOverShoulderController)
            mViewOverShoulderController->update();
        mCamera->update(dt, paused);
        setFirstPersonMode(mCamera->isFirstPerson());
        mCamera->updateCamera(*mViewMatrix);
        // Skins that weren't updated because the actor was out of view, but the camera can see them now
        mScene->catchUpSkins(mProjectionMatrix->transform() * mViewMatrix->transform(), sLateLatch);

    }

    void RenderManager::updatePlayerPtr(const MWWorld::Ptr& ptr)
    {
        if (mPlayer.get())
        {
            setupPlayer(ptr);
            mPlayer->updatePtr(ptr);
        }
        mCamera->attachTo(ptr);
    }

    void RenderManager::rotateObject(const MWWorld::Ptr& ptr, const osg::Quat& rot)
    {
        mScene->finishUpdate();
        if (ptr == mCamera->getTrackingPtr() && !mCamera->isVanityOrPreviewModeEnabled())
            mCamera->rotateCameraToTrackingPtr();
        MWAnim::setRaySpheresCurrent(false);
        if (auto obj = getObject(ptr))
            obj->transform()->setAttitude(toVsg(rot));
    }

    void RenderManager::moveObject(const MWWorld::Ptr& ptr, const osg::Vec3f& pos)
    {
        mScene->finishUpdate();
        MWAnim::setRaySpheresCurrent(false);
        if (auto obj = getObject(ptr))
            obj->transform()->translation = toVsg(pos);
    }

    void RenderManager::scaleObject(const MWWorld::Ptr& ptr, const osg::Vec3f& scale)
    {
        mScene->finishUpdate();
        MWAnim::setRaySpheresCurrent(false);
        if (auto obj = getObject(ptr))
            obj->transform()->scale = toVsg(scale);
        if (ptr == mCamera->getTrackingPtr()) // update height of camera
            mCamera->processViewChange();
    }

    void RenderManager::removeObject(const MWWorld::Ptr& ptr)
    {
        mDebugView->removeActorPath(ptr);
        mWater->removeEmitter(ptr);
        mScene->removeObject(ptr);
    }

    void RenderManager::setVisible(const MWWorld::Ptr& ptr, bool visible)
    {
        mScene->setVisible(ptr, visible);
    }

    RenderManager::SceneStats RenderManager::collectSceneStats() const
    {
        struct Count : public vsg::ConstVisitor
        {
            SceneStats stats;
            void apply(const vsg::Node& node) override { node.traverse(*this); }
            void apply(const vsg::Commands& commands) override { commands.traverse(*this); }
            void apply(const vsg::Group& group) override
            {
                ++stats.groups;
                group.traverse(*this);
            }
            void apply(const vsg::Transform& transform) override
            {
                ++stats.transforms;
                transform.traverse(*this);
            }
            void apply(const vsg::StateGroup& stateGroup) override
            {
                ++stats.stateGroups;
                stateGroup.traverse(*this);
            }
            void apply(const vsg::Switch& sw) override
            {
                for (auto& child : sw.children)
                    if (child.mask != vsg::MASK_OFF)
                        child.node->accept(*this);
            }
            void apply(const vsg::Draw& draw) override
            {
                ++stats.draws;
                stats.triangles += size_t(draw.vertexCount) * draw.instanceCount / 3;
            }
            void apply(const vsg::DrawIndexed& draw) override
            {
                ++stats.draws;
                stats.triangles += size_t(draw.indexCount) * draw.instanceCount / 3;
            }
            void apply(const vsg::VertexDraw& draw) override
            {
                ++stats.draws;
                stats.triangles += size_t(draw.vertexCount) * draw.instanceCount / 3;
            }
            void apply(const vsg::VertexIndexDraw& draw) override
            {
                ++stats.draws;
                stats.triangles += size_t(draw.indexCount) * draw.instanceCount / 3;
            }
            void apply(const vsg::Light&) override { ++stats.lights; }
        } count;
        mSceneRoot->accept(count);
        return count.stats;
    }

    vsg::ref_ptr<vsg::Data> RenderManager::screenshot()
    {
        return mEngine.lastPicture();
    }

    void RenderManager::setWaterEnabled(bool enabled)
    {
        vsgUtil::beforeSceneChange("setWaterEnabled");
        setRenderModeActive(Render_Water, enabled);
    }

    void RenderManager::setWaterHeight(float height)
    {
        mWater->setHeight(height);
        mSimpleWater->setHeight(height);
    }

    osg::Vec4f RenderManager::getScreenBounds(const osg::BoundingBox& worldbb)
    {
        if (!worldbb.valid())
            return {};
        // Without the TAA offset, otherwise the tooltip would jump up and down by a pixel
        auto viewProj = mProjectionMatrix->vsg::Perspective::transform() * mViewMatrix->transform();
        float min_x = 1.0f, max_x = 0.0f, min_y = 1.0f, max_y = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            auto screen = Render::worldToScreen(viewProj, vsg::dvec3(toVsg(worldbb.corner(i))));
            min_x = std::min(min_x, screen.x);
            max_x = std::max(max_x, screen.x);
            min_y = std::min(min_y, screen.y);
            max_y = std::max(max_y, screen.y);
        }
        return { min_x, min_y, max_x, max_y };
    }

    RenderManager::RayResult RenderManager::castRay(
        const osg::Vec3f& origin, const osg::Vec3f& dest, bool ignorePlayer, bool ignoreActors)
    {
        mScene->applyPoses();
        return MWRender::castRay(vsg::dvec3(toVsg(origin)), vsg::dvec3(toVsg(dest)), ignorePlayer, ignoreActors, *mScene, mIntersectorScene);
    }

    RenderManager::RayResult RenderManager::castCameraToViewportRay(
        float nX, float nY, float maxDistance, bool ignorePlayer, bool ignoreActors, bool faceNormals)
    {
        mScene->applyPoses();
        // Without the TAA offset, otherwise the crosshair would lose and find an object at its edge
        vsg::ref_ptr<vsg::Camera> plainCamera;
        if (vsgUtil::projectionJitter() != vsg::dvec2())
        {
            auto plain = vsg::Perspective::create(mProjectionMatrix->fieldOfViewY, mProjectionMatrix->aspectRatio,
                mProjectionMatrix->nearDistance, mProjectionMatrix->farDistance);
            plainCamera = vsg::Camera::create(plain, mViewMatrix, mSceneCamera->viewportState);
        }
        const vsg::Camera& camera = plainCamera ? *plainCamera : *mGameCamera;
        return MWRender::castCameraToViewportRay(
            nX, nY, maxDistance, ignorePlayer, ignoreActors, faceNormals, camera, *mScene, mIntersectorScene);
    }

    void RenderManager::updatePtr(const MWWorld::Ptr& old, const MWWorld::Ptr& updated)
    {
        mScene->updatePtr(old, updated);
        mWater->updateEmitterPtr(old, updated);
        mDebugView->updatePtr(old, updated);
    }

    void RenderManager::spawnEffect(const std::string& model, std::string_view texture, const osg::Vec3f& worldPosition,
        float scale, bool isMagicVFX)
    {
        mEffects->add(model, std::string(texture), toVsg(worldPosition), scale, isMagicVFX);
    }

    // Terrain is loaded in small portions to avoid stutter, which leaves holes in the ground after a teleport.
    // Behind the loading screen it can be built at once.
    void RenderManager::buildTerrainView(const osg::Vec3f& pos, bool wait)
    {
        // Only the switch of the player: Scene::changeCellGrid calls this before the terrain gets enabled for the
        // new cell
        if (!mRenderModes[Render_Terrain].toggled || !mTerrain || !mTerrainView)
            return;
        std::unique_lock<std::recursive_mutex> lock;
        if (!wait)
        {
            lock = mCompileContext->tryLock();
            if (!lock)
                return;
        }
        const int maxPasses = 64;
        for (int i = 0; i < maxPasses; ++i)
        {
            auto compile = mTerrain->updateView(
                *mTerrainView, vsg::dvec3(pos.x(), pos.y(), pos.z()), mViewDistance, mTerrainGrid);
            if (!compile)
                break;
            compile->compile();
        }
        // The grass is compiled by another thread, which needs the lock
        if (mGroundcover && wait)
            mGroundcover->load(vsg::dvec3(pos.x(), pos.y(), pos.z()));
    }

    void RenderManager::notifyWorldSpaceChanged()
    {
        mEffects->clear();
        mWater->clearRipples();
    }

    void RenderManager::clear()
    {
        mRenderModes.clear();
        mRenderModes.resize(Render_Count);
        updateSceneChildren();
        mSky->setMoonColour(false);

        notifyWorldSpaceChanged();
        if (sObjectPaging)
            sObjectPaging->clear();
    }

    MWAnim::Object* RenderManager::getObject(const MWWorld::Ptr& ptr)
    {
        if (mPlayer.get() && ptr == mPlayer->getPtr())
            return mPlayer.get();
        return mScene->getObject(ptr);
    }

    const MWAnim::Object* RenderManager::getObject(const MWWorld::ConstPtr& ptr) const
    {
        const auto p
            = MWWorld::Ptr(const_cast<MWWorld::LiveCellRefBase*>(ptr.mRef), const_cast<MWWorld::CellStore*>(ptr.mCell));
        return const_cast<RenderManager*>(this)->getObject(p);
    }

    // Respects the masks of switches, so particles and effects don't blow up the bounds of an object
    namespace
    {
        struct MaskedComputeBounds : public vsg::Inherit<vsg::ComputeBounds, MaskedComputeBounds>
        {
            vsg::Mask traversalMask = vsg::MASK_ALL;
            using vsg::ComputeBounds::apply;
            void apply(const vsg::Switch& sw) override
            {
                for (auto& child : sw.children)
                {
                    if ((traversalMask & child.mask) != vsg::MASK_OFF)
                        child.node->accept(*this);
                }
            }

            // VSG transforms a vertex for every index that uses it. Here every vertex is only transformed once, the
            // result is the same.
            void applyDrawIndexed(uint32_t firstIndex, uint32_t indexCount, uint32_t firstInstance, uint32_t vertexOffset,
                uint32_t instanceCount) override
            {
                auto& arrayState = *arrayStateStack.back();
                const uint32_t lastIndex = instanceCount > 1 ? (firstInstance + instanceCount) : firstInstance + 1;
                const uint32_t endIndex = firstIndex + indexCount;
                vsg::dmat4 matrix;
                if (!matrixStack.empty())
                    matrix = matrixStack.back();

                if (ushort_indices)
                {
                    for (uint32_t instanceIndex = firstInstance; instanceIndex < lastIndex; ++instanceIndex)
                        if (auto vertices = arrayState.vertexArray(instanceIndex))
                            addUnique(*vertices, *ushort_indices, firstIndex, endIndex, vertexOffset, matrix);
                }
                else if (uint_indices)
                {
                    for (uint32_t instanceIndex = firstInstance; instanceIndex < lastIndex; ++instanceIndex)
                        if (auto vertices = arrayState.vertexArray(instanceIndex))
                            addUnique(*vertices, *uint_indices, firstIndex, endIndex, vertexOffset, matrix);
                }
            }

            template <class IndexArray>
            void addUnique(const vsg::vec3Array& vertices, const IndexArray& indices, uint32_t firstIndex, uint32_t endIndex,
                uint32_t vertexOffset, const vsg::dmat4& matrix)
            {
                // Vertices with the number of the current pass have been added already
                static thread_local std::vector<uint32_t> stamps;
                static thread_local uint32_t pass = 0;
                const size_t count = vertices.size();
                if (stamps.size() < count)
                    stamps.resize(count, 0);
                if (++pass == 0)
                {
                    std::fill(stamps.begin(), stamps.end(), 0);
                    pass = 1;
                }
                for (uint32_t i = firstIndex; i < endIndex; ++i)
                {
                    const size_t v = size_t(indices.at(i)) + vertexOffset;
                    if (v < count)
                    {
                        if (stamps[v] == pass)
                            continue;
                        stamps[v] = pass;
                    }
                    bounds.add(matrix * vsg::dvec3(vertices.at(v)));
                }
            }
        };
    }

    vsg::box RenderManager::getBoundingBox(const MWWorld::ConstPtr& ptr, vsg::Mask traversalMask) const
    {
        auto obj = getObject(ptr);
        if (!obj)
            return {};
        const_cast<MWAnim::Object*>(obj)->applyPose();
        MaskedComputeBounds cb;
        cb.traversalMask = traversalMask;
        cb.useNodeBounds = false;
        obj->transform()->accept(cb);
        return vsg::box(cb.bounds);
    }

    void RenderManager::setupPlayer(const MWWorld::Ptr& player)
    {
        vsgUtil::beforeSceneChange("setupPlayer");
        mWater->removeEmitter(player);
        mWater->addEmitter(player);
    }

    void RenderManager::renderPlayer(const MWWorld::Ptr& player)
    {
        vsgUtil::beforeSceneChange("renderPlayer");
        mPlayer.reset(new Player(mScene->context, player, Npc::ViewMode::Normal));
        mPlayer->compile();
        mPlayerGroup->children = { { Mask_Player, mPlayer->node() } };
        if (sLatchCorrection)
            sLatchCorrection->children.clear();
        mCamera->setAnimation(mPlayer.get());
        mCamera->attachTo(player);
    }

    void RenderManager::rebuildPtr(const MWWorld::Ptr& ptr)
    {
        if (Npc* anim = dynamic_cast<Npc*>(getObject(ptr)))
        {
            anim->rebuild();
            if (anim == mPlayer.get() && mCamera->getTrackingPtr() == ptr)
            {
                mCamera->attachTo(ptr);
                mCamera->setAnimation(mPlayer.get());
            }
        }
    }

    void RenderManager::addWaterRippleEmitter(const MWWorld::Ptr& ptr)
    {
        mWater->addEmitter(ptr);
    }

    void RenderManager::removeWaterRippleEmitter(const MWWorld::Ptr& ptr)
    {
        mWater->removeEmitter(ptr);
    }

    void RenderManager::emitWaterRipple(const osg::Vec3f& pos)
    {
        mWater->emitRipple(pos);
    }

    void RenderManager::updateProjectionMatrix()
    {
        float fov = getFieldOfView();
        auto windowSize = mEngine.extent2D();
        *mProjectionMatrix = vsg::Perspective(fov,
            static_cast<double>(windowSize.width) / static_cast<double>(windowSize.height), mNearClip, mViewDistance);

        mSceneData->setDepthRange(mNearClip, mViewDistance);
        auto& sceneData = mSceneData->value();
        sceneData.projection = vsg::mat4(mProjectionMatrix->transform());
        sceneData.invProjection = vsg::inverse(sceneData.projection);
        // Used by the shaders only with [Shaders] radial fog
        sceneData.clipRadius = mViewDistance;
    }

    void RenderManager::processChangedSettings(const Settings::CategorySettingVector& changed)
    {
        bool waterChanged = false;
        bool lightsChanged = false;
        bool shadowScenesChanged = false;
        for (Settings::CategorySettingVector::const_iterator it = changed.begin(); it != changed.end(); ++it)
        {
            if (it->first == "Camera" && it->second == "field of view")
            {
                mFieldOfView = Settings::camera().mFieldOfView;
                updateProjectionMatrix();
            }
            else if (it->first == "Camera" && it->second == "viewing distance")
            {
                mViewDistance = Settings::camera().mViewingDistance;
                updateProjectionMatrix();
            }
            else if (it->first == "Camera" && it->second == "occlusion culling")
                Render::OcclusionTest::sEnabled = Settings::Manager::getBool("occlusion culling", "Camera");
            else if (it->first == "Water")
                waterChanged = true;
            else if (it->first == "Shaders" && it->second == "minimum interior brightness")
            {
                mMinimumAmbientLuminance
                    = std::clamp(Settings::Manager::getFloat("minimum interior brightness", "Shaders"), 0.f, 1.f);
                const MWWorld::Ptr player = MWMechanics::getPlayer();
                if (!player.isEmpty() && player.isInCell())
                    configureAmbient(*player.getCell()->getCell());
            }
            else if (it->first == "Shaders"
                && (it->second == "light bounds multiplier" || it->second == "maximum light distance"
                    || it->second == "light fade start" || it->second == "max lights" || it->second == "far lights"))
                lightsChanged = true;
            else if (it->first == "Video" && it->second == "multithreaded rendering")
                mEngine.setMultithreaded(Settings::Manager::getBool("multithreaded rendering", "Video"));
            else if (it->first == "Video" && it->second == "low latency")
            {
                Render::LowLatency::setQueueStartDepth(1); // Try the shortest queue again
                applyLowLatency(mEngine);
            }
            else if (it->first == "Video"
                && (it->second == "gamma" || it->second == "contrast" || it->second == "sharpness"))
                sGammaContrastChanged = true;
            else if (it->first == "Video" && it->second == "render scale")
            {
                // The images are created anew, so not for every step of the slider
                sRenderScaleChanged = true;
                sRenderScaleChangedAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
            }
            else if (it->first == "Post Processing"
                && (it->second == "tonemapper" || it->second == "exposure" || it->second == "auto exposure"
                    || it->second == "auto exposure min" || it->second == "auto exposure max" || it->second == "bloom"
                    || it->second == "bloom intensity" || it->second == "bloom threshold"
                    || it->second == "bloom radius"))
                sTonemapChanged = true;
            // The remaining ones are the list of effects and their settings
            else if (it->first == "Post Processing" && it->second != "enabled" && it->second != "hdr" && sPostProcessor)
            {
                sPostChainReload = true;
                sPostChainReloadAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
            }
            else if (it->first == "Shadows" && it->second == "maximum shadow map distance")
                mShadow->setMaxDistance(Settings::Manager::getFloat("maximum shadow map distance", "Shadows"));
            else if (it->first == "Shadows"
                && (it->second == "terrain shadows" || it->second == "object shadows" || it->second == "actor shadows"
                    || it->second == "player shadows" || it->second == "enable indoor shadows"))
                shadowScenesChanged = true;
        }
        if (shadowScenesChanged && mShadow->shadow)
        {
            vsgUtil::beforeSceneChange("shadow settings");
            updateShadowScenes();
        }
        if (waterChanged)
        {
            // The textures of the water passes are recreated, the frame that is being recorded may still use them
            vsgUtil::beforeSceneChange("water settings");
            applyWaterSettings();
        }
        if (lightsChanged)
            applyLightSettings();
    }

    void RenderManager::applyWaterSettings()
    {
        mWaterShader = Settings::Manager::getBool("shader", "Water");
        mWaterRefraction = mWaterShader && Settings::Manager::getBool("refraction", "Water");
        mReflectionDetail = Settings::Manager::getInt("reflection detail", "Water");
        mWater->setShaderEnabled(mWaterShader, mWaterRefraction);

        // Bits for the water shader: 1 is reflection, 2 is refraction
        int flags = 0;
        if (mWaterShader)
            flags |= 1;
        if (mWaterRefraction)
            flags |= 2;
        mWaterReflectionFlags = static_cast<float>(flags);

        // Refraction shows everything except the sun, which would need its own visibility query, and the first
        // person hands
        mReflection->setMask(mWaterShader ? reflectionMask() : vsg::MASK_OFF);
        mRefraction->setMask(mWaterRefraction ? vsg::Mask(Mask_Sky | Mask_Terrain | Mask_Static | Mask_Object
                                                    | Mask_Effect | Mask_Particle | Mask_Actor | Mask_Player | Mask_Groundcover)
                                              : vsg::MASK_OFF);
        mRefraction->refractionScale = std::clamp(Settings::Manager::getFloat("refraction scale", "Water"), 0.f, 1.f);
        updateWaterPasses();

        resizeWaterImages();
    }

    uint32_t RenderManager::waterImageSize() const
    {
        // More lines than the window has make hardly any difference, so the highest setting only counts on a large
        // screen. In steps, because each change replaces the images, and somebody may be dragging the edge of the window.
        const uint32_t lines = std::max(1024u, mEngine.extent2D().height / 128 * 128);
        const int setting = std::clamp(Settings::Manager::getInt("rtt size", "Water"), 128, 4096);
        return std::min(static_cast<uint32_t>(setting), lines);
    }

    void RenderManager::resizeWaterImages()
    {
        const uint32_t size = waterImageSize();
        if (size == mReflection->resolution())
            return;
        // Wait for the frames that still read the old images
        vkDeviceWaitIdle(*mCompileContext->device);
        mReflection->setResolution(*mRttContext, size);
        mRefraction->setResolution(*mRttContext, size);
        // The set of the view is bound twice, by the scene and by the light grid. A bind command remembers the Vulkan
        // handle forever, so both have to be replaced.
        vsg::ref_ptr<vsg::DescriptorSet> viewSet = mViewBindDescriptorSet->descriptorSet;
        viewSet->release();
        auto rebind = [&](const vsg::BindDescriptorSet& old) {
            auto rebound
                = vsg::BindDescriptorSet::create(old.pipelineBindPoint, old.layout.get(), old.firstSet, viewSet.get());
            if (!mCompileContext->compile(rebound))
                Log(Debug::Error) << "Error: failed to rebuild water reflection textures (" << size << ")";
            return rebound;
        };
        for (auto& stateCommand : mSceneRoot->stateCommands)
        {
            if (stateCommand == mViewBindDescriptorSet)
            {
                mViewBindDescriptorSet = rebind(*mViewBindDescriptorSet);
                stateCommand = mViewBindDescriptorSet;
            }
        }
        if (auto commands = mLightGrid->node().cast<vsg::Commands>())
        {
            for (auto& child : commands->children)
            {
                auto bind = child.cast<vsg::BindDescriptorSet>();
                if (bind && bind->descriptorSet == viewSet)
                    child = rebind(*bind);
            }
        }
    }

    ScreenArea RenderManager::visibleWater(const vsg::dmat4& view, float level) const
    {
        const vsg::dvec3& eye = mRecordViewMatrix->eye;
        // Close to the camera the surface is moved a bit, see water/main.vert
        if (std::abs(eye.z - level) < 2.0 * mNearClip)
            return { 0.0, 0.0, 1.0, 1.0 };
        ScreenArea area;
        const vsg::dmat4 viewProjection = mRecordProjectionMatrix->transform() * view;
        // The ground hides the water wherever it's higher
        if (mRenderModes[Render_Terrain] && eye.z > level)
            mTerrain->visitLowGround(*mTerrainView, level,
                [&](const vsg::dvec2& min, const vsg::dvec2& max) { area.add(viewProjection, min, max, level); });
        else
        {
            const double distance = 4.0 * mViewDistance;
            area.add(viewProjection, vsg::dvec2(eye.x - distance, eye.y - distance),
                vsg::dvec2(eye.x + distance, eye.y + distance), level);
        }
        return area;
    }

    void RenderManager::updateWaterPasses()
    {
        const bool visible = mWaterShader && mRenderModes[Render_Water] && mRenderModes[Render_Scene];
        for (auto& passes : mWaterPasses)
            passes->children[0].mask = vsg::boolToMask(visible);
    }

    vsg::Mask RenderManager::reflectionMask() const
    {
        const int detail = std::min(5, std::max(mWaterInterior ? 2 : 0, mReflectionDetail));
        vsg::Mask mask = Mask_Sky;
        if (detail >= 1)
            mask |= Mask_Terrain;
        if (detail >= 2)
            mask |= Mask_Static;
        if (detail >= 3)
            mask |= Mask_Effect | Mask_Particle | Mask_Object;
        if (detail >= 4)
            mask |= Mask_Player | Mask_Actor;
        if (detail >= 5)
            mask |= Mask_Groundcover;
        return mask;
    }

    void RenderManager::applyLightSettings()
    {
        auto& sceneData = mSceneData->value();
        sceneData.lightBoundsMultiplier
            = std::max(1e-3f, std::clamp(Settings::Manager::getFloat("light bounds multiplier", "Shaders"), 0.f, 5.f));
        sceneData.maxLights = static_cast<float>(std::clamp(Settings::Manager::getInt("max lights", "Shaders"), 2, 64));
        mSceneData->dirty();

        const float fadeEnd = std::max(0.f, Settings::Manager::getFloat("maximum light distance", "Shaders"));
        const float fadeStart = fadeEnd * std::clamp(Settings::Manager::getFloat("light fade start", "Shaders"), 0.f, 1.f);
        for (View::CollectLights* lights : { mCollectLights.get(), &mReflection->lights(), &mRefraction->lights() })
        {
            lights->fadeEnd = fadeEnd;
            lights->fadeStart = fadeStart;
        }
        if (sObjectPaging)
            sObjectPaging->setFarLights(Settings::Manager::getBool("far lights", "Shaders"), fadeEnd);
    }

    //TODO: if there is only ever one worldspace active at a time, isn't the worldspace parameter redundant
    float RenderManager::getTerrainHeightAt(const osg::Vec3f& pos, ESM::RefId worldspace)
    {
        return mTerrainStorage->getHeightAt(toVsg(pos), worldspace);
    }

    void RenderManager::overrideFieldOfView(float val)
    {
        if (!mFieldOfViewOverride || *mFieldOfViewOverride != val)
        {
            mFieldOfViewOverride = val;
            updateProjectionMatrix();
        }
    }

    float RenderManager::getFieldOfView() const
    {
        return mFieldOfViewOverride ? *mFieldOfViewOverride : mFieldOfView;
    }

    void RenderManager::resetFieldOfView()
    {
        if (mFieldOfViewOverride)
        {
            mFieldOfViewOverride = {};
            updateProjectionMatrix();
        }
    }

    void RenderManager::setViewDistance(float d, bool dummy)
    {
        if (mViewDistance != d)
        {
            mViewDistance = d;
            updateProjectionMatrix();
        }
    }

    osg::Vec3f RenderManager::getHalfExtents(const MWWorld::ConstPtr& object) const
    {
        std::string modelName = object.getClass().getModel(object);
        if (modelName.empty())
            return {};

        vsg::ref_ptr<const vsg::Node> node = vsgUtil::readNode(modelName, mResourceSystem->nodeOptions);
        // Use the geometry. By default VSG takes the bounding spheres of the cull nodes, and dropped items would
        // float above the ground.
        vsg::ComputeBounds computeBounds;
        computeBounds.useNodeBounds = false;
        node->accept(computeBounds);
        auto bounds = computeBounds.bounds;
        if (bounds.valid())
        {
            auto half = vsg::vec3(vsgUtil::extent(bounds) / 2.0);
            return { half.x, half.y, half.z };
        }
        return {};
    }

    void RenderManager::exportSceneGraph(const MWWorld::Ptr& ptr, const std::filesystem::path& dir)
    {
        vsg::ref_ptr<vsg::Node> node = mSceneRoot;
        if (auto obj = getObject(ptr))
            node = obj->node();
        auto path = Files::pathToUnicodeString(dir / "scene.vsgt");
        if (!vsg::write(node, path))
            std::cerr << "!vsg::write(" << path << ")" << std::endl;
    }

    LandManager* RenderManager::getLandManager() const
    {
        return mTerrainStorage->getLandManager();
    }

    void RenderManager::removeActorPath(const MWWorld::ConstPtr& actor)
    {
        mDebugView->removeActorPath(actor);
    }

    void RenderManager::updateActorPath(const MWWorld::ConstPtr& actor, const std::deque<osg::Vec3f>& path,
        const osg::Vec3f& halfExtents, const osg::Vec3f& start, const osg::Vec3f& end)
    {
        mDebugView->updateActorPath(actor, path, halfExtents, start, end);
    }

    void RenderManager::setNavMeshNumber(const std::size_t value)
    {
        mDebugView->setNavMeshNumber(value);
    }

    bool RenderManager::pagingEnableObject(int /*type*/, const MWWorld::ConstPtr& ptr, bool enabled)
    {
        // Distant objects are looked up by the cell they are placed in by the plugin
        if (sObjectPaging && ptr.getCellRef().getRefNum().hasContentFile())
        {
            const ESM::Position& position = ptr.getCellRef().getPosition();
            const int x = static_cast<int>(std::floor(position.pos[0] / Constants::CellSizeInUnits));
            const int y = static_cast<int>(std::floor(position.pos[1] / Constants::CellSizeInUnits));
            sObjectPaging->setDisabled(ptr.getCellRef().getRefNum(), x, y, !enabled);
        }
        return false;
    }

    void RenderManager::pagingBlacklistObject(int /*type*/, const MWWorld::ConstPtr& ptr)
    {
        // Moved objects aren't drawn from afar anymore, the copy would still be in the old place. This gets called
        // every frame for all actors, so they are sorted out first.
        if (!sObjectPaging || ptr.isEmpty() || ptr.getClass().isActor() || !ptr.isInCell()
            || !ptr.getCell()->isExterior() || !ptr.getCellRef().getRefNum().hasContentFile())
            return;
        const std::string& type = ptr.getTypeName();
        if (type != typeid(ESM::Static).name() && type != typeid(ESM::Activator).name()
            && type != typeid(ESM::Door).name())
            return;
        const ESM::Position& position = ptr.getCellRef().getPosition();
        const int x = static_cast<int>(std::floor(position.pos[0] / Constants::CellSizeInUnits));
        const int y = static_cast<int>(std::floor(position.pos[1] / Constants::CellSizeInUnits));
        sObjectPaging->blacklist(ptr.getCellRef().getRefNum(), x, y);
    }

    void RenderManager::getPagedRefnums(const osg::Vec4i& activeGrid, std::set<ESM::RefNum>& /*out*/)
    {
        // Loaded cells don't use paging, so the list stays empty. The distant objects have to know the grid though.
        if (sObjectPaging)
            sObjectPaging->setActiveGrid(activeGrid.x(), activeGrid.y(), activeGrid.z(), activeGrid.w());
        // The far plane is flat, so more ground is visible at the edges of the screen than within the viewing distance.
        // That's why loaded cells always show all of it. Radial fog hides everything behind the viewing distance.
        if (!Settings::Manager::getBool("radial fog", "Shaders"))
            mTerrainGrid.set(activeGrid.x(), activeGrid.y(), activeGrid.z(), activeGrid.w());
    }

    void RenderManager::updateExtents(uint32_t w, uint32_t h)
    {
        // Only a request, the engine calls applyExtents() once the framebuffer has been replaced
        mEngine.updateExtents({ w, h });
    }

    VkExtent2D RenderManager::sceneExtent() const
    {
        return sPostProcessor ? sPostProcessor->sceneExtent() : mEngine.extent2D();
    }

    void RenderManager::applyExtents(uint32_t w, uint32_t h)
    {
        mRenderGraph->renderArea = { { 0, 0 }, { w, h } };
        mGuiRenderGraph->renderArea = { { 0, 0 }, { w, h } };
        if (sPostProcessor && sPostProcessor->resize({ w, h }))
            sPostProcessor->compileOutput(*mRenderGraph->window);
        mSceneCamera->viewportState->set(0, 0, sceneExtent().width, sceneExtent().height);
        updateProjectionMatrix();
        resizeWaterImages();
    }

    void RenderManager::applyRenderScale()
    {
        // The GPU has to be idle, so not while another thread is compiling. The next frame tries again.
        const auto lock = mCompileContext->tryLock();
        if (!lock)
            return;
        sRenderScaleChanged = false;
        if (!sPostProcessor
            || !sPostProcessor->setRenderScale(Settings::Manager::getFloat("render scale", "Video")))
            return;
        sPostProcessor->compileOutput(*mRenderGraph->window);
        mSceneCamera->viewportState->set(0, 0, sceneExtent().width, sceneExtent().height);
    }

    vsg::ref_ptr<vsg::OperationThreads> RenderManager::getOperationThreads()
    {
        return mOperationThreads;
    }

    vsg::ref_ptr<vsgUtil::UpdateThreads> RenderManager::getUpdateThreads()
    {
        return mScene->getUpdateThreads();
    }

    void RenderManager::setFirstPersonMode(bool enabled)
    {
        auto firstPersonRoot = mPlayer->firstPersonRoot();
        if (!sLatchCorrection)
            sLatchCorrection = LatchCorrection::create();
        const vsg::Node* playerTop = enabled ? static_cast<const vsg::Node*>(sLatchCorrection.get()) : mPlayer->node().get();
        // Called every frame, but there is nothing to do unless the view or the model has changed
        {
            const vsg::Mask mask = enabled ? vsg::Mask(Mask_FirstPerson) : vsg::Mask(Mask_Player);
            const bool rootSame = enabled
                ? (mFirstPersonBin && firstPersonRoot->projection.get() == mFirstPersonFieldOfView.get()
                    && firstPersonRoot->deferBin.get() == mFirstPersonBin.get())
                : (!firstPersonRoot->projection && !firstPersonRoot->deferBin);
            const bool latchSame = !enabled
                || (sLatchCorrection->children.size() == 1 && sLatchCorrection->children[0] == mPlayer->node());
            if (rootSame && latchSame && mPlayerGroup->children.size() == 1 && mPlayerGroup->children[0].mask == mask
                && mPlayerGroup->children[0].node.get() == playerTop)
                return;
            vsgUtil::beforeSceneChange("first person mode");
        }
        if (enabled)
        {
            if (!mFirstPersonBin)
            {
                auto fov = vsg::ref_ptr{ new vsgUtil::FieldOfView };
                fov->perspective = mRecordProjectionMatrix;
                fov->fieldOfViewY = Settings::camera().mFirstPersonFieldOfView;
                // The hands have their own projection. Their depth is squeezed into a thin layer in front of
                // everything, so they don't go into walls and the depth of the scene stays intact for the effects.
                fov->depthScale = 0.01;
                mFirstPersonFieldOfView = fov;
                mFirstPersonBin = vsgUtil::ProjectionBin::create(Bin_FirstPerson, vsg::Bin::NO_SORT);
                mFirstPersonBin->projection = fov;
                mFirstPersonBin->transparentBin = mFirstPersonTransparentBin;
                mFirstPersonBin->transparentBinNumber = Bin_DepthSorted;
                // Before the sun glare, and before the compute bin, which has to be the last one
                auto sunGlare = std::find_if(mView->bins.begin(), mView->bins.end(),
                    [](const vsg::ref_ptr<vsg::Bin>& bin) { return bin->binNumber == Bin_SunGlare; });
                mView->bins.insert(sunGlare, mFirstPersonBin);
            }
            firstPersonRoot->projection = mFirstPersonFieldOfView;
            firstPersonRoot->deferBin = mFirstPersonBin;
            sLatchCorrection->children = { mPlayer->node() };
            mPlayerGroup->children = {{ Mask_FirstPerson, sLatchCorrection }};
        }
        else
        {
            firstPersonRoot->projection = nullptr;
            firstPersonRoot->deferBin = nullptr;
            mPlayerGroup->children = {{ Mask_Player, mPlayer->node() }};
            sLatchCorrection->children.clear();
        }
    }

    vsg::dmat4 RenderManager::getProjectionMatrix() const
    {
        return mProjectionMatrix->transform();
    }

    osg::Vec3f RenderManager::getCameraPosition() const
    {
        if (!mCamera)
            return osg::Vec3f();
        const osg::Vec3d& p = mCamera->getPosition();
        return osg::Vec3f(p.x(), p.y(), p.z());
    }

    LateLatchStats takeLateLatchStats()
    {
        LateLatchStats stats;
        stats.enabled = sLateLatch;
        stats.samples = sLatchSamples;
        if (sLatchSamples > 0)
        {
            stats.freshness = sLatchFreshnessSum / sLatchSamples;
            stats.turned = static_cast<double>(sLatchTurned) / sLatchSamples;
        }
        sLatchFreshnessSum = 0;
        sLatchSamples = 0;
        sLatchTurned = 0;
        return stats;
    }
}

