#ifndef VSGOPENMW_RENDER_ENGINE_H
#define VSGOPENMW_RENDER_ENGINE_H

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <vsg/core/observer_ptr.h>
#include <vsg/core/ref_ptr.h>
#include <vsg/vk/vulkan.h>

namespace vsg
{
    class Device;
    class DeviceFeatures;
    class PhysicalDevice;
    class ImageView;
    class CommandGraph;
    class SecondaryCommandGraph;
    class Window;
    class WindowTraits;
    class Data;
    class Node;
    class RenderGraph;
    class RenderPass;
    class Swapchain;
    class TransferTask;
    class Viewer;
}
namespace vsgUtil
{
    class DeletionQueue;
    class CompileContext;
    class DebugMessenger;
}
namespace Render
{
    class Headless;
    class SplitRenderGraph;
    class FrameOverlap;
    class LowLatency;

    /*
     * Encapsulates vsg::Viewer.
     */
    class Engine
    {
    public:
        Engine(vsg::ref_ptr<vsg::Window> window);
        using Callback = std::function<void(vsg::ref_ptr<vsg::Data> pixels)>;
        Engine(Callback headlessCallback, vsg::ref_ptr<vsg::WindowTraits> traits);
        ~Engine();

        bool useFrameQueue = true; // If set to false, prevents queued frames in the swapchain by inserting a vkDeviceWaitIdle call in between frames.

        // Draws only the interface until the world exists, for the first video and the first loading screen.
        // stopInterface has to be called before the render passes and graphs of the world are created.
        void startInterface(vsg::ref_ptr<vsg::Node> gui);
        void stopInterface();

        void setup(std::vector<vsg::ref_ptr<vsg::CommandGraph>> graphs, bool threading);
        void compile();

        void updateExtents(const VkExtent2D& extent);

        // Called before a frame is recorded if the size of the framebuffer has changed, and right away if the size is
        // already known. An empty function removes the listener.
        using FramebufferListener = std::function<void(const VkExtent2D&)>;
        void setFramebufferListener(const void* owner, FramebufferListener listener);
        VkSampleCountFlagBits framebufferSamples();
        // Samples of the world. The window itself has only one if the world is drawn into an image first.
        VkSampleCountFlagBits sceneSamples();
        void setSceneSamples(VkSampleCountFlags samples) { mSceneSamples = samples; }
        void setRenderPass(vsg::ref_ptr<vsg::RenderPass> renderPass);

        using FrameCallback = std::function<void(double dt, bool& requiresRender, bool& quit)>;
        // Asks for the limit in every frame, 0 is unlimited
        using FramerateLimit = std::function<float()>;
        void loop(FrameCallback cb, FramerateLimit framerateLimit);

        // Draws a single frame from inside of the loop, for loading screens, message boxes and videos.
        // Returns false if the window was closed.
        bool frame();

        // What the window has shown a few frames ago. Empty if there is no picture yet.
        vsg::ref_ptr<vsg::Data> lastPicture();
        size_t numFrames() const;
        vsg::ref_ptr<vsg::ImageView> colorImageView(size_t relativeFrameIndex);
        vsg::ref_ptr<vsg::ImageView> depthImageView();

        // Size of the framebuffer. Not the size of the window, which changes before the swapchain is rebuilt.
        VkExtent2D extent2D() const;
        vsg::ref_ptr<vsg::PhysicalDevice> getOrCreatePhysicalDevice();
        vsg::ref_ptr<vsg::Device> getOrCreateDevice();
        vsg::ref_ptr<vsg::Device> getDevice();
        vsg::ref_ptr<vsgUtil::CompileContext> createCompileContext();
        vsg::ref_ptr<vsg::CommandGraph> createCommandGraph(int maxDescriptorSet);
        vsg::ref_ptr<vsg::SecondaryCommandGraph> createSecondaryCommandGraph(
            vsg::ref_ptr<vsg::RenderGraph> inherit_framebuffer, int maxDescriptorSet);
        vsg::ref_ptr<SplitRenderGraph> createRenderGraph();
        const VkPhysicalDeviceFeatures& getEnabledFeatures() const;
        VkImageLayout getPresentLayout() const;

        // Where the time of the last frame went, in seconds
        struct FrameTimes
        {
            double acquire = 0; // waiting for the next swapchain image
            double game = 0;
            double record = 0; // recording and submitting the commands
            double present = 0;
            double reflexWait = 0; // sleeping for NVIDIA Reflex
            double latency = -1; // average time from input to screen, negative if not measured
            int reflex = -1; // 1 on, 0 off, -1 not available
            double queueWait = 0; // waiting for earlier frames to be shown
            int queueDepth = -1; // frames allowed in front of the screen, -1 for no limit
        };
        const FrameTimes& frameTimes() const { return mFrameTimes; }

        // Applied between two frames, because the swapchain has to be rebuilt
        void setVSync(bool enabled) { mPendingVSync = enabled; }

        // See lowlatency.hpp. The frame queue limit only has an effect with vsync.
        void setLowLatency(bool enabled);
        void setLatencyMeasuring(bool measuring);
        void setFrameQueueLimit(bool enabled);

        // Record frame N in other threads while the game works on frame N+1, see overlap.hpp. Applied between frames.
        void setMultithreaded(bool enabled) { mPendingMultithreaded = enabled; }

        // Only needed if multithreaded, they return immediately otherwise.
        // beginRender: before the scene is prepared for recording. Finishes the last frame and acquires the next one.
        // waitForEarlyTransfer: before the world update writes bones, materials and uniforms of the next frame.
        // waitForRecording: before anything else that the recording reads is changed.
        void beginRender();
        void waitForEarlyTransfer();
        void waitForRecording();

        // Runs in the main thread right before the threads begin to record a frame
        void setFrameStartListener(std::function<void()> listener);

        // Whether the world update runs while the last frame is still being recorded
        static bool lateWorldUpdate();

    private:
        void present();
        void applyExtent();
        void applyVSync(bool enabled);
        void applyMultithreaded();
        void applyQueueLimit();
        void applyDeferredUpdates();
        void drainOverlap();
        void submitOverlap();
        void onSceneChange(const char* site);
        bool acquireFrame();
        void noteSwapchain();

        // There is exactly one acquired image at a time, and whoever has acquired it must present it
        bool mFrameAcquired = false;
        // Whether the acquired image has been shown before, it still has the old picture then
        bool mHasPicture = false;
        vsg::observer_ptr<vsg::Swapchain> mSwapchain;
        std::vector<bool> mShownImages; // of this swapchain
        // Nothing can be presented without graphs, but the loading screen may already ask for frames
        bool mSetupDone = false;
        // From stopInterface to setup
        vsg::ref_ptr<vsg::TransferTask> mInterfaceTransferTask;
        VkExtent2D mAppliedExtent{}; // the size the listeners know about
        std::map<const void*, FramebufferListener> mFramebufferListeners;

        FrameTimes mFrameTimes;
        std::optional<bool> mPendingVSync;

        bool mMultithreaded = false;
        std::optional<bool> mPendingMultithreaded;
        bool mRenderBegun = false;
        double mBeginRenderSeconds = 0;

        std::atomic<std::thread::id> mMainThread{}; // the thread that runs loop()
        // Compile results of other threads, applied when no frame is being recorded
        std::mutex mDeferredMutex;
        std::vector<std::function<void()>> mDeferredUpdates;

        uint64_t mFrameId = 0; // see LowLatency::beginFrame
        bool mWantLowLatency = false;
        bool mWantQueueLimit = false;
        bool mLatencyMeasuring = false;

        VkSampleCountFlags mSceneSamples = VK_SAMPLE_COUNT_1_BIT;
        vsg::ref_ptr<vsg::WindowTraits> mTraits;
        vsg::ref_ptr<vsg::Viewer> mViewer;
        std::unique_ptr<FrameOverlap> mOverlap; // uses the viewer, so it has to be destroyed first
        std::function<void()> mFrameStartListener;
        vsg::ref_ptr<vsg::Window> mWindow;
        std::unique_ptr<Headless> mHeadless;
        std::unique_ptr<vsgUtil::DeletionQueue> mDeletionQueue;
        std::unique_ptr<vsgUtil::DebugMessenger> mDebugMessenger;
        std::unique_ptr<LowLatency> mLowLatency; // needs the swapchain and the device until the end
    };
}

#endif
