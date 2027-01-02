#ifndef VSGOPENMW_MWRENDER_RENDERMANAGER_H
#define VSGOPENMW_MWRENDER_RENDERMANAGER_H

#include <array>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <osg/BoundingBox>
#include <osg/Quat>
#include <osg/Vec3f>
#include <osg/Vec4f>
#include <osg/Vec4i>

#include <vsg/maths/box.h>
#include <vsg/maths/vec2.h>
#include <vsg/nodes/Group.h>

#include <components/esm/loadcell.hpp>
#include <components/esm/refid.hpp>
#include <components/esm3/cellref.hpp>
#include <components/files/conversion.hpp>
#include <components/settings/settings.hpp>

#include "renderinginterface.hpp"
#include "rendermode.hpp"

namespace MWWorld
{
    class Ptr;
    class ConstPtr;
    class CellStore;
    class Cell;
    class ESMStore;
}
namespace Resource
{
    class ResourceSystem;
}
namespace Render
{
    class Engine;
}
namespace vsg
{
    class Switch;
    class BindDescriptorSet;
    class Context;
    class Camera;
    class LookAt;
    class Perspective;
    class View;
    class RecordTraversal;
    class Data;
    class OperationThreads;
}
namespace vsgUtil
{
    class FieldOfView;
    class ProjectionBin;
    class SetProjection;
    class CompileOp;
    class CompileContext;
    class UpdateThreads;
    class PublishedSwitch;
    struct Operation;
}
namespace Pipeline
{
    class TransparentBin;
}
namespace View
{
    class CollectLights;
    class LightGrid;
    class Scene;
}
namespace ESM
{
    class Cell;
}
namespace TerrainVsg
{
    class Paging;
    class View;
}
namespace DetourNavigator
{
    struct Navigator;
    struct Settings;
}
namespace MWAnim
{
    class Object;
    class Context;
}
namespace MWRender
{
    class Scene;
    class WaterView;
    class WaterVisibility;
    struct ScreenArea;
    class Effects;
    class Projectiles;
    class FogManager;
    class Sky;
    class Player;
    class Camera;
    class ViewOverShoulderController;
    class Water;
    class SimpleWater;
    class TerrainStorage;
    class LandManager;
    class Groundcover;
    class DebugView;
    class DebugDrawer;
    class NormalsView;
    class Shadow;
    class Map;
    class WorldMap;
    class Preview;

    /*
     * Creates command graphs.
     */
    class RenderManager
    {
    public:
        RenderManager(Render::Engine& engine, vsg::ref_ptr<vsg::Node> guiRoot,
            Resource::ResourceSystem* resourceSystem, DetourNavigator::Navigator& navigator);
        ~RenderManager();

        /// \param cachePath the sizes of the models are kept in there
        void setStore(const MWWorld::ESMStore& store, const std::string& cachePath);

        RenderingInterface& getObjects();

        Resource::ResourceSystem* getResourceSystem();
        const MWAnim::Context& getAnimContext();
        TerrainVsg::Paging* getTerrain() { return mTerrain.get(); }
        vsg::ref_ptr<vsg::OperationThreads> getOperationThreads();
        vsg::ref_ptr<vsgUtil::UpdateThreads> getUpdateThreads();
        Map* getMap() { return mMap.get(); }
        WorldMap* getWorldMap() { return mWorldMap.get(); }
        Preview* getPreview() { return mPreview.get(); }
        LandManager* getLandManager() const;

        void setNightEyeFactor(float factor);
        void setAmbientColour(const vsg::vec4& colour);
        void skySetDate(int day, int month);
        int skyGetMasserPhase() const;
        int skyGetSecundaPhase() const;
        void skySetMoonColour(bool red);

        void setSunDirection(const osg::Vec3f& direction);
        void setSunColour(const osg::Vec4f& diffuse, const osg::Vec4f& specular);

        void configureAmbient(const ESM::Cell& cell);
        void configureFog(const ESM::Cell& cell);
        void configureFog(float fogDepth, float underwaterFog, float dlFactor, float dlOffset, const vsg::vec4& colour);

        void addCell(const MWWorld::CellStore* store);
        void removeCell(const MWWorld::CellStore* store);
        void changeCellGrid(const osg::Vec3f& pos);
        /// Releases everything nobody has used for a while (see "cache expiry delay") in the background
        void pruneCache();
        /// The same once per second, call it every frame
        void updateCache();

        void updatePtr(const MWWorld::Ptr& old, const MWWorld::Ptr& updated);

        void rotateObject(const MWWorld::Ptr& ptr, const osg::Quat& rot);
        void moveObject(const MWWorld::Ptr& ptr, const osg::Vec3f& pos);
        void scaleObject(const MWWorld::Ptr& ptr, const osg::Vec3f& scale);

        void removeObject(const MWWorld::Ptr& ptr);
        void setVisible(const MWWorld::Ptr& ptr, bool visible);

        /// The current frame, null if it couldn't be read back
        vsg::ref_ptr<vsg::Data> screenshot();

        /// Contents of the whole scene graph for the statistics window
        struct SceneStats
        {
            size_t groups = 0;
            size_t transforms = 0;
            size_t stateGroups = 0;
            size_t draws = 0;
            size_t triangles = 0;
            size_t lights = 0;
        };
        SceneStats collectSceneStats() const;

        void setWaterEnabled(bool enabled);
        void setWaterHeight(float level);

        struct RayResult
        {
            bool mHit = false;
            osg::Vec3f mHitNormalWorld;
            osg::Vec3f mHitPointWorld;
            MWWorld::Ptr mHitObject;
            ESM::RefNum mHitRefnum = { 0, -1 };
            float mRatio = 0.f;
        };

        RayResult castRay(
            const osg::Vec3f& origin, const osg::Vec3f& dest, bool ignorePlayer, bool ignoreActors = false);

        /// Return the object under the mouse cursor / crosshair position, given by nX and nY normalized screen
        /// coordinates, where (0,0) is the top left corner.
        /// \param faceNormals return the normal of the triangle that was hit instead of the smoothed one
        RayResult castCameraToViewportRay(float nX, float nY, float maxDistance, bool ignorePlayer,
            bool ignoreActors = false, bool faceNormals = false);

        /// Get the bounding box of the given object in screen coordinates as (minX, minY, maxX, maxY), with (0,0) being
        /// the top left corner.
        osg::Vec4f getScreenBounds(const osg::BoundingBox& worldbb);

        bool toggleRenderMode(RenderMode mode);
        void setRenderModeActive(RenderMode mode, bool enabled);
        void setViewMode(ViewMode mode, bool enable);
        void setSkyEnabled(bool enable);
        Sky* getSky();

        void spawnEffect(const std::string& model, std::string_view texture, const osg::Vec3f& worldPosition,
            float scale = 1.f, bool isMagicVFX = true);

        /// Clear all savegame-specific data
        void clear();

        /// Clear all worldspace-specific data
        void notifyWorldSpaceChanged();

        /// Build the terrain around a position at once. With wait = false only if no other thread is compiling.
        void buildTerrainView(const osg::Vec3f& pos, bool wait);

        void onFrame(float dt);
        // Starts to update the objects of the scene on other threads, update() waits for them. In between only things
        // that don't touch the objects may happen.
        void startUpdate(float dt, bool paused);
        void update(float dt, bool paused);
        /// An error has ended the frame early. Does what update() does, if it wasn't called in this frame yet.
        void updateAfterError(float dt);
        /// Prepare all new objects at once after a teleport or a load
        void compileAllPending();

        MWAnim::Object* getObject(const MWWorld::Ptr& ptr);
        const MWAnim::Object* getObject(const MWWorld::ConstPtr& ptr) const;
        vsg::box getBoundingBox(const MWWorld::ConstPtr& ptr, vsg::Mask traversalMask = vsg::MASK_ALL) const;

        void addWaterRippleEmitter(const MWWorld::Ptr& ptr);
        void removeWaterRippleEmitter(const MWWorld::Ptr& ptr);
        void emitWaterRipple(const osg::Vec3f& pos);

        void updatePlayerPtr(const MWWorld::Ptr& ptr);

        void setupPlayer(const MWWorld::Ptr& player);
        void renderPlayer(const MWWorld::Ptr& player);

        void rebuildPtr(const MWWorld::Ptr& ptr);

        void processChangedSettings(const Settings::CategorySettingVector& settings);

        /// Has to be called before the world changes things the frame in progress still reads: effects, sky, water,
        /// animated objects
        void waitForRecording();
        /// The world may be updated while the previous frame is being recorded, but the data that frame uploads to
        /// the GPU (bones, materials) has to be on its way first
        void waitForEarlyTransfer();

        float getTerrainHeightAt(const osg::Vec3f& pos, ESM::RefId worldspace);

        Camera* getCamera() { return mCamera.get(); }

        // The names the game code uses
        osg::Vec3f getCameraPosition() const;
        void removePlayer(const MWWorld::Ptr& player) { removeObject(player); }
        /// Loads what is needed sooner or later in another thread, so the game doesn't have to wait for it
        void preloadCommonAssets();
        /// See [Video] screenshot type. Returns nothing if there is no picture, the reason is in the log.
        vsg::ref_ptr<vsg::Data> screenshot360();
        float getTerrainHeightAt(const osg::Vec3f& pos) { return getTerrainHeightAt(pos, ESM::RefId()); }
        void exportSceneGraph(const MWWorld::Ptr& ptr, const std::string& dir, const std::string&)
        {
            exportSceneGraph(ptr, Files::pathFromUnicodeString(dir));
        }
        Projectiles* getProjectiles() { return mProjectiles.get(); }

        /// temporarily override the field of view with given value.
        void overrideFieldOfView(float val);
        /// reset a previous overrideFieldOfView() call, i.e. revert to field of view specified in the settings file.
        void resetFieldOfView();
        float getFieldOfView() const;
        float getViewDistance() const { return mViewDistance; }
        void setViewDistance(float distance, bool dummy = true);

        osg::Vec3f getHalfExtents(const MWWorld::ConstPtr& object) const;

        void exportSceneGraph(const MWWorld::Ptr& ptr, const std::filesystem::path& dir);

        bool toggleBorders();
        /// The collision shapes of this frame, null to hide them
        void showCollisionShapes(const DebugDrawer* shapes);

        void updateActorPath(const MWWorld::ConstPtr& actor, const std::deque<osg::Vec3f>& path,
            const osg::Vec3f& halfExtents, const osg::Vec3f& start, const osg::Vec3f& end);

        void removeActorPath(const MWWorld::ConstPtr& actor);

        void setNavMeshNumber(const std::size_t value);

        bool pagingEnableObject(int type, const MWWorld::ConstPtr& ptr, bool enabled);
        void pagingBlacklistObject(int type, const MWWorld::ConstPtr& ptr);
        void getPagedRefnums(const osg::Vec4i& activeGrid, std::set<ESM::RefNum>& out);

        void updateExtents(uint32_t w, uint32_t h);

        vsg::dmat4 getProjectionMatrix() const;

    private:
        vsg::ref_ptr<vsg::Node> createMapScene();
        vsg::Group::Children createCastShadowScene(bool exterior);
        void updateShadowScenes();
        void ensureCompiled();
        void createIntersectorScene();
        void updateSceneChildren();
        void updateSceneData();
        void updateProjectionMatrix();
        // Size of the image of the world, see [Video] render scale
        VkExtent2D sceneExtent() const;
        void applyRenderScale();
        // The framebuffer has a new size
        void applyExtents(uint32_t w, uint32_t h);
        void setFirstPersonMode(bool enabled);
        void updateTerrain(const vsg::dvec3& pos);

        struct Mode
        {
            bool active = true;
            bool toggled = true;
            operator bool() const { return active && toggled; }
        };
        std::vector<Mode> mRenderModes;

        Render::Engine& mEngine;
        vsg::ref_ptr<vsg::StateGroup> mSceneRoot;
        vsg::ref_ptr<vsg::Group> mIntersectorScene;
        vsg::ref_ptr<vsg::Switch> mPlayerGroup;
        vsg::ref_ptr<vsg::View> mView;
        std::unique_ptr<NormalsView> mNormalsView; // with post processing
        void updateNormals();
        std::unique_ptr<Shadow> mShadow;
        std::unique_ptr<View::LightGrid> mLightGrid;
        std::unique_ptr<View::Scene> mSceneData;
        vsg::ref_ptr<vsg::Node> mGui;
        vsg::ref_ptr<vsg::Camera> mSceneCamera;
        vsg::ref_ptr<vsg::LookAt> mViewMatrix;
        vsg::ref_ptr<vsg::Perspective> mProjectionMatrix;
        // The frame is recorded with a copy of the camera, because the world moves the original while the previous
        // frame is still being recorded. Everything that draws uses the copy, the rays of the game use the
        // original.
        vsg::ref_ptr<vsg::LookAt> mRecordViewMatrix;
        vsg::ref_ptr<vsg::Perspective> mRecordProjectionMatrix;
        vsg::ref_ptr<vsg::Camera> mGameCamera;
        void copyRecordCamera();
        vsg::ref_ptr<vsgUtil::FieldOfView> mFirstPersonFieldOfView;
        vsg::ref_ptr<vsgUtil::ProjectionBin> mFirstPersonBin;

        // The blended objects of the world and of the first person model
        vsg::ref_ptr<Pipeline::TransparentBin> mTransparentBin;
        vsg::ref_ptr<Pipeline::TransparentBin> mFirstPersonTransparentBin;
        bool mSoftPartsCompiled = false;
        void compileSoftParts();
        float updateSoftParts();

        vsg::ref_ptr<vsg::RenderGraph> mRenderGraph;
        vsg::ref_ptr<vsg::RenderGraph> mGuiRenderGraph;
        vsg::ref_ptr<vsg::CommandGraph> mCommandGraph;
        vsg::ref_ptr<vsg::RecordTraversal> mRecord;
        vsg::ref_ptr<vsg::RecordTraversal> mRecordShadow;
        vsg::ref_ptr<vsgUtil::CompileContext> mCompileContext;
        vsg::ref_ptr<vsg::OperationThreads> mOperationThreads;
        vsg::ref_ptr<vsgUtil::CompileOp> mCompileOp;
        vsg::ref_ptr<vsgUtil::Operation> mCacheUpdate;
        std::chrono::steady_clock::time_point mLastCacheUpdate;

        Resource::ResourceSystem* mResourceSystem;

        std::unique_ptr<Scene> mScene;
        std::unique_ptr<Water> mWater;
        std::unique_ptr<SimpleWater> mSimpleWater;
        std::unique_ptr<TerrainVsg::Paging> mTerrain;
        std::unique_ptr<TerrainStorage> mTerrainStorage;
        std::unique_ptr<TerrainVsg::View> mTerrainView;
        std::unique_ptr<Sky> mSky;
        std::unique_ptr<FogManager> mFog;
        std::unique_ptr<Effects> mEffects;
        std::unique_ptr<Projectiles> mProjectiles;
        std::unique_ptr<Player> mPlayer;
        std::unique_ptr<Camera> mCamera;
        std::unique_ptr<ViewOverShoulderController> mViewOverShoulderController;
        std::unique_ptr<Groundcover> mGroundcover;
        std::unique_ptr<DebugView> mDebugView;
        // Water and lights, their settings can be changed while playing. The shader water has two passes that are
        // rendered into textures before the frame, [0] is reflection and [1] is refraction. mWaterScene is what
        // they draw.
        std::unique_ptr<WaterVisibility> mWaterVisibility; // null if the device can't do it
        std::unique_ptr<WaterView> mReflection;
        std::unique_ptr<WaterView> mRefraction;
        vsg::ref_ptr<vsg::Switch> mWaterScene;
        vsg::ref_ptr<vsgUtil::SetProjection> mWaterSky;
        std::array<vsg::ref_ptr<vsg::Switch>, 2> mWaterPasses;
        std::array<vsg::ref_ptr<vsg::RecordTraversal>, 2> mWaterRecord;
        vsg::ref_ptr<vsg::Context> mRttContext;
        bool mWaterShader = false;
        bool mWaterRefraction = false;
        int mReflectionDetail = 0;
        bool mWaterInterior = false;
        vsg::vec2 mWaterOrigin;
        float mWaterReflectionFlags = 0.f;
        vsg::ref_ptr<vsg::BindDescriptorSet> mViewBindDescriptorSet;
        vsg::ref_ptr<View::CollectLights> mCollectLights;
        void applyWaterSettings();
        // The size of the images for the reflection and the refraction
        uint32_t waterImageSize() const;
        void resizeWaterImages();
        void applyLightSettings();
        void updateWaterPasses();
        ScreenArea visibleWater(const vsg::dmat4& view, float level) const;
        vsg::Mask reflectionMask() const;
        // Changed in the middle of the game logic, so the frame is recorded with a published copy
        vsg::ref_ptr<vsgUtil::PublishedSwitch> mScreenshotSwitch;
        std::unique_ptr<Preview> mPreview;
        std::unique_ptr<WorldMap> mWorldMap;
        std::unique_ptr<Map> mMap;

        vsg::vec4 mAmbientColor;
        vsg::vec4 mLightDiffuse;
        vsg::vec4 mLightSpecular;
        vsg::vec3 mLightPosition;
        float mMinimumAmbientLuminance;
        float mNightEyeFactor = 0;

        float mNearClip;
        float mViewDistance;
        vsg::ivec4 mTerrainGrid; // cells with ground at any distance
        std::optional<float> mFieldOfViewOverride;
        float mFieldOfView;
        bool mWireframe = false;
        bool mUpdated = false; // update() was called in this frame

        void operator=(const RenderManager&);
        RenderManager(const RenderManager&);
    };
}

#endif
