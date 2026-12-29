#include "engine.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

#include <vsg/app/RenderGraph.h>
#include <vsg/app/SecondaryCommandGraph.h>
#include <vsg/app/TransferTask.h>
#include <vsg/app/View.h>
#include <vsg/app/Viewer.h>
#include <vsg/app/Window.h>
#include <vsg/app/WindowAdapter.h>
#include <vsg/commands/Commands.h>
#include <vsg/core/Exception.h>
#include <vsg/state/ViewDependentState.h>
#include <vsg/state/ViewportState.h>
#include <vsg/vk/Device.h>
#include <vsg/vk/Swapchain.h>

#include <components/misc/debugswitch.hpp>
#include <components/misc/frameratelimiter.hpp>
#include <components/view/collectlights.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/compilepriority.hpp>
#include <components/vsgutil/debugmessenger.hpp>
#include <components/vsgutil/deletionqueue.hpp>
#include <components/vsgutil/descriptorrecycle.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "attachmentformat.hpp"
#include "download.hpp"
#include "headless.hpp"
#include "lowlatency.hpp"
#include "multisample.hpp"
#include "overlap.hpp"
#include "renderpass.hpp"
#include "splitgraph.hpp"

namespace Render
{
    namespace
    {
        // For how many frames removed objects are kept. The graphics card can still be busy with the last three frames
        // (numBuffers in vsg::Viewer). One more is needed because the game goes on while a frame is being recorded, and
        // may remove something that this frame uses.
        size_t numKeptFrames(const vsg::Window& window)
        {
            return std::max<size_t>(window.numFrames(), 3) + 1;
        }
    }

    Engine::Engine(vsg::ref_ptr<vsg::Window> window)
        : mWindow(window)
    {
        mViewer = vsg::Viewer::create();
        mViewer->addWindow(mWindow);
        mTraits = mWindow->traits();
        mDeletionQueue = std::make_unique<vsgUtil::DeletionQueue>(numKeptFrames(*mWindow), true);
        if (mTraits->debugLayer) mDebugMessenger = std::make_unique<vsgUtil::DebugMessenger>(mWindow->getOrCreateInstance());
    }

    Engine::Engine(Callback headlessCallback, vsg::ref_ptr<vsg::WindowTraits> traits)
    {
        mHeadless = std::make_unique<Headless>(headlessCallback, traits);
        mViewer = vsg::Viewer::create();
        mTraits = traits;
        mDeletionQueue = std::make_unique<vsgUtil::DeletionQueue>(3, true);
        if (mTraits->debugLayer) mDebugMessenger = std::make_unique<vsgUtil::DebugMessenger>(mHeadless->getOrCreateInstance());
    }

    Engine::~Engine() {}

    namespace
    {
        // If the memory of the graphics card is too small for everything, the textures are the first to go to the memory
        // of the computer. Models and render targets would slow down the game much more there. The render targets
        // are created again when the settings change, so there is always some room left for them.
        void shareDeviceMemory(vsg::Device& device)
        {
            auto pools = device.deviceMemoryBufferPools.ref_ptr();
            if (!pools)
                return;
            VkPhysicalDeviceMemoryProperties properties;
            vkGetPhysicalDeviceMemoryProperties(*device.getPhysicalDevice(), &properties);
            VkDeviceSize size = 0;
            for (uint32_t i = 0; i < properties.memoryHeapCount; ++i)
            {
                if (properties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                    size = std::max(size, properties.memoryHeaps[i].size);
            }
            if (size == 0)
                return;
            auto allBut = [&](double megabytes) { return 1.0 - megabytes * 1024 * 1024 / static_cast<double>(size); };
            pools->allocatedMemoryLimit = std::clamp(allBut(128), 0.6, 0.95);
            pools->textureMemoryLimit = std::clamp(allBut(512), 0.4, 0.9);
        }

        // Removes VSG's own lighting, whose PBR shader set fails to compile here, and sets up viewports that are still
        // empty. Pipelines created without a valid viewport would write out of bounds and crash the driver.
        class PrepareViews : public vsg::Visitor
        {
            VkExtent2D mExtent{};

        public:
            // Include disabled switch children, VSG compiles them as well
            PrepareViews() { overrideMask = vsg::MASK_ALL; }

            void apply(vsg::Object& object) override { object.traverse(*this); }

            void apply(vsg::RenderGraph& rg) override
            {
                auto saved = mExtent;
                if (rg.renderArea.extent.width > 0 && rg.renderArea.extent.height > 0)
                    mExtent = rg.renderArea.extent;
                else if (rg.window)
                    mExtent = rg.window->extent2D();
                else if (rg.framebuffer)
                    mExtent = VkExtent2D{ rg.framebuffer->width(), rg.framebuffer->height() };
                rg.traverse(*this);
                mExtent = saved;
            }

            void apply(vsg::View& view) override
            {
                if (!dynamic_cast<const View::CollectLights*>(view.viewDependentState.get()))
                    view.viewDependentState = {};

                if (view.camera && view.camera->viewportState && view.camera->viewportState->viewports.empty()
                    && mExtent.width > 0 && mExtent.height > 0)
                    view.camera->viewportState->set(0, 0, mExtent.width, mExtent.height);

                view.traverse(*this);
            }
        };
    }

    void Engine::startInterface(vsg::ref_ptr<vsg::Node> gui)
    {
        if (!mWindow)
            return;

        // It has the same attachments as the render passes of the world, so the pipelines of the interface stay valid
        mWindow->setRenderPass(createMultisampledRenderPass(getOrCreateDevice(), compatibleColorFormat,
            compatibleDepthFormat, framebufferSamples(), false, false, getPresentLayout()));
        mWindow->getOrCreateSwapchain();
        if (mDeletionQueue)
            mDeletionQueue->resize(numKeptFrames(*mWindow));

        auto renderGraph = createRenderGraph();
        renderGraph->contents = VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS; // see vsgAdapters::mygui::Render
        renderGraph->setClearValues(VkClearColorValue{ { 0.f, 0.f, 0.f, 1.f } });
        renderGraph->children = { gui };
        setFramebufferListener(
            this, [renderGraph](const VkExtent2D& extent) { renderGraph->renderArea.extent = extent; });

        auto commandGraph = createCommandGraph(0);
        commandGraph->children = { renderGraph };
        mViewer->assignRecordAndSubmitTaskAndPresentation({ commandGraph });
        mSetupDone = true;
        compile();
    }

    void Engine::stopInterface()
    {
        if (!mSetupDone || mViewer->recordAndSubmitTasks.empty())
            return;

        mViewer->deviceWaitIdle();
        // The dynamic buffers and textures of the interface are registered in this task, setup() uses it again
        mInterfaceTransferTask = mViewer->recordAndSubmitTasks.front()->transferTask;
        // It still holds semaphores of the last frame, which go away together with the task that made them
        for (auto mask :
            { vsg::TransferTask::TRANSFER_BEFORE_RECORD_TRAVERSAL, vsg::TransferTask::TRANSFER_AFTER_RECORD_TRAVERSAL })
            mInterfaceTransferTask->takeTransferConsumerCompletedSemaphore(mask);
        mViewer->recordAndSubmitTasks.clear();
        mViewer->presentations.clear();
        mViewer->compileManager = {};
        getOrCreateDevice()->transferTask = {};

        setFramebufferListener(this, {});
        mAppliedExtent = {}; // for the listeners of the world
        mSetupDone = false;
    }

    void Engine::setup(vsg::CommandGraphs graphs, bool threading)
    {
        if (mDeletionQueue && mWindow)
        {
            mWindow->getOrCreateSwapchain();
            mDeletionQueue->resize(numKeptFrames(*mWindow));
            if (LowLatency::support().reflex || LowLatency::support().presentWait)
            {
                mLowLatency = std::make_unique<LowLatency>(mWindow->getOrCreateDevice());
                mLowLatency->setEnabled(mWantLowLatency);
                mLowLatency->setMeasuring(mLatencyMeasuring);
                applyQueueLimit();
                // Acquired by startInterface
                if (mFrameAcquired && mWindow->visible())
                    mLowLatency->setSwapchain(mWindow->getSwapchain()->vk());
            }
        }
        else if (mHeadless)
        {
            auto commandGraph = createCommandGraph(0);
            commandGraph->children = { mHeadless->commands };
            commandGraph->submitOrder = std::numeric_limits<int>::max();
            graphs.push_back(commandGraph);
        }

        {
            PrepareViews prepare;
            for (auto& graph : graphs)
                graph->accept(prepare);
        }

        mViewer->assignRecordAndSubmitTaskAndPresentation(graphs);
        if (mInterfaceTransferTask && !mViewer->recordAndSubmitTasks.empty())
        {
            auto& task = mViewer->recordAndSubmitTasks.front();
            mInterfaceTransferTask->transferQueue = task->transferTask->transferQueue;
            task->transferTask = mInterfaceTransferTask;
            task->device->transferTask = mInterfaceTransferTask;
            mInterfaceTransferTask = {};
        }
        mSetupDone = true;
        if (threading)
            mViewer->setupThreading();
    }

    void Engine::compile()
    {
        try
        {
            {
                PrepareViews prepare;
                for (auto& task : mViewer->recordAndSubmitTasks)
                    for (auto& cg : task->commandGraphs)
                        cg->accept(prepare);
            }

            auto start = std::chrono::steady_clock::now();
            mViewer->compile();
            for (auto& task : mViewer->recordAndSubmitTasks)
                shareDeviceMemory(*task->device);
            // The default of 16 MB takes several milliseconds to allocate
            for (auto& task : mViewer->recordAndSubmitTasks)
                if (task->transferTask)
                    task->transferTask->minimumStagingBufferSize = 1024 * 1024;
            auto end = std::chrono::steady_clock::now();
            auto dt = std::chrono::duration_cast<std::chrono::duration<double>>(end - start).count();
            std::cout <<"Engine::compile() = " << dt << "s" << std::endl;
        }
        catch (const vsg::Exception& e)
        {
            auto message = e.message + " VkResult " + std::to_string(e.result);
            std::cerr << message << std::endl;
            throw std::runtime_error(message);
        }
    }

    void Engine::applyExtent()
    {
        auto extent = extent2D();
        if (extent.width != mAppliedExtent.width || extent.height != mAppliedExtent.height)
        {
            mAppliedExtent = extent;
            for (auto& [owner, listener] : mFramebufferListeners)
                listener(extent);
        }
    }

    void Engine::present()
    {
        applyExtent();
        applyDeferredUpdates();
        auto start = std::chrono::steady_clock::now();
        mViewer->update();
        if (mLowLatency)
            mLowLatency->marker(mFrameId, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);
        {
            LowLatency::SubmitScope submit(mLowLatency.get(), mFrameId);
            mViewer->recordAndSubmit();
        }
        auto recorded = std::chrono::steady_clock::now();
        mFrameTimes.record = std::chrono::duration<double>(recorded - start).count();

        if (mHeadless)
        {
            uint64_t waitTimeout = 19999999999;
            mViewer->waitForFences(0, waitTimeout);
            mHeadless->copyOutput();
        }
        else
        {
            LowLatency::PresentScope scope(mLowLatency.get(), mFrameId);
            mViewer->present();
            scope.presented = true;
        }

        if (!useFrameQueue)
            mViewer->deviceWaitIdle();
        mFrameTimes.present = std::chrono::duration<double>(std::chrono::steady_clock::now() - recorded).count();

        if (mDeletionQueue)
            mDeletionQueue->advanceFrame();
        vsg::descriptorRecycleAdvanceFrame();
    }

    bool Engine::frame()
    {
        if (!mSetupDone)
            return false;

        drainOverlap();

        if (mFrameAcquired)
        {
            present();
            mFrameAcquired = false;
        }
        if (!acquireFrame())
            return false;
        mViewer->handleEvents();
        return true;
    }

    void Engine::loop(FrameCallback frameCallback, FramerateLimit framerateLimit)
    {
        vsgUtil::setSceneChangeHandler([this](const char* site) { onSceneChange(site); });
        mMainThread = std::this_thread::get_id();
        vsgUtil::setCompileMainThread(std::this_thread::get_id());
        auto frameRateLimiter = Misc::makeFrameRateLimiter(framerateLimit());
        auto last = std::chrono::steady_clock::now();
        while (true)
        {
            applyMultithreaded();

            mFrameTimes.reflexWait = 0;
            mFrameTimes.queueWait = 0;
            mFrameTimes.queueDepth = -1;
            if (mLowLatency)
            {
                const auto beforeSleep = std::chrono::steady_clock::now();
                mFrameId = mLowLatency->beginFrame();
                const double waited
                    = std::chrono::duration<double>(std::chrono::steady_clock::now() - beforeSleep).count();
                mFrameTimes.queueWait = mLowLatency->lastQueueWait();
                mFrameTimes.queueDepth = mLowLatency->queueDepth();
                mFrameTimes.reflexWait = std::max(0.0, waited - mFrameTimes.queueWait);
            }

            // The frame may have been acquired by a loading screen already. When multithreaded, beginRender does it
            // after the game.
            auto beforeAcquire = std::chrono::steady_clock::now();
            if (!mMultithreaded && !acquireFrame())
                break;

            auto now = std::chrono::steady_clock::now();
            auto seconds = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
            if (mMultithreaded)
            {
                // Filled by beginRender, drainOverlap and submitOverlap
                mFrameTimes.record = 0;
                mFrameTimes.present = 0;
            }
            else
                mFrameTimes.acquire = seconds(beforeAcquire, now);
            mBeginRenderSeconds = 0;
            auto dt = std::chrono::duration_cast<std::chrono::duration<double>>(now - last).count();
            last = now;

            mViewer->handleEvents();

            bool requiresRender = true;
            bool quit = false;
            do
            {
                frameCallback(dt, requiresRender, quit);
                /*
                 * Discards time taken by non-rendering frames to prevent large values of dt.
                 */
                if (!requiresRender)
                    last = std::chrono::steady_clock::now();
            }
            while (!requiresRender && !quit);

            if (quit)
                break;

            auto afterCallback = std::chrono::steady_clock::now();
            // Without the time spent on finishing the previous frame
            mFrameTimes.game = seconds(now, afterCallback) - mBeginRenderSeconds;
            if (mLowLatency)
            {
                mLowLatency->marker(mFrameId, VK_LATENCY_MARKER_SIMULATION_END_NV);
                mFrameTimes.latency = mLowLatency->averageLatency();
                mFrameTimes.reflex = LowLatency::support().reflex ? (mLowLatency->enabled() ? 1 : 0) : -1;
            }

            if (mMultithreaded)
            {
                submitOverlap();
                if (!mFrameAcquired)
                    break; // the window was closed
            }
            else if (mFrameAcquired)
            {
                present();
                mFrameAcquired = false;
            }

            // When multithreaded, beginRender does this
            if (!mMultithreaded && mPendingVSync)
            {
                applyVSync(*mPendingVSync);
                mPendingVSync.reset();
            }

            // Reflex has a limiter of its own, but it always stays a few frames below the limit
            frameRateLimiter.setLimit(framerateLimit());
            frameRateLimiter.limit();
        }

        drainOverlap();
        vsgUtil::setSceneChangeHandler({});

        // Wait for GPU before attempting to delete any vulkan objects.
        mViewer->deviceWaitIdle();
    }

    void Engine::applyMultithreaded()
    {
        if (!mPendingMultithreaded || !mSetupDone)
            return;
        const bool enabled = *mPendingMultithreaded;
        mPendingMultithreaded.reset();
        if (enabled == mMultithreaded)
            return;
        if (enabled)
        {
            if (!mWindow)
                return;
            if (!mOverlap)
            {
                mOverlap = std::make_unique<FrameOverlap>(*mViewer);
                mOverlap->onStart = mFrameStartListener;
            }
            if (!mOverlap->supported())
            {
                std::cerr << "Multithreaded rendering: not supported (more than one record task)" << std::endl;
                return;
            }
            // A frame acquired by a loading screen stays acquired, submitOverlap will use it
            mMultithreaded = true;
        }
        else
        {
            drainOverlap();
            mMultithreaded = false;
        }
        std::cout << "Multithreaded rendering: " << (mMultithreaded ? "on" : "off") << std::endl;
    }

    // Finishes the frame that is being recorded and presents it
    void Engine::drainOverlap()
    {
        if (!mOverlap || !mOverlap->inFlight())
            return;
        auto seconds = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
        auto t0 = std::chrono::steady_clock::now();
        // The recording thread that finishes last usually presents it
        const bool presented = mOverlap->finish();
        auto t1 = std::chrono::steady_clock::now();
        if (!presented)
        {
            LowLatency::PresentScope scope(mLowLatency.get(), mOverlap->presentId());
            mViewer->present();
            scope.presented = true;
        }
        if (!useFrameQueue)
            mViewer->deviceWaitIdle();
        if (mDeletionQueue)
            mDeletionQueue->advanceFrame();
        vsg::descriptorRecycleAdvanceFrame();
        mFrameAcquired = false;
        auto t2 = std::chrono::steady_clock::now();
        mFrameTimes.record += mOverlap->lastWait();
        mFrameTimes.present += seconds(t0, t1) - mOverlap->lastWait() + seconds(t1, t2);
        applyDeferredUpdates();
        mBeginRenderSeconds += seconds(t0, std::chrono::steady_clock::now());
    }

    void Engine::beginRender()
    {
        if (!mMultithreaded || mRenderBegun)
            return;
        auto seconds = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
        drainOverlap(); // adds its own time
        auto t0 = std::chrono::steady_clock::now();
        if (mPendingVSync && !mFrameAcquired)
        {
            applyVSync(*mPendingVSync);
            mPendingVSync.reset();
        }
        auto t1 = std::chrono::steady_clock::now();
        acquireFrame();
        auto t2 = std::chrono::steady_clock::now();
        mFrameTimes.acquire = seconds(t1, t2);
        mBeginRenderSeconds += seconds(t0, t2);
        mRenderBegun = true;
    }

    void Engine::submitOverlap()
    {
        beginRender(); // in case the game hasn't called it
        mRenderBegun = false;
        if (!mFrameAcquired)
            return; // the window was closed
        auto t0 = std::chrono::steady_clock::now();
        applyExtent();
        mViewer->update();
        applyDeferredUpdates();
        if (mLowLatency)
            mLowLatency->marker(mFrameId, VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);
        mOverlap->kick(mFrameId, mLowLatency.get());
        mFrameTimes.record += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    void Engine::setFrameStartListener(std::function<void()> listener)
    {
        drainOverlap();
        mFrameStartListener = std::move(listener);
        if (mOverlap)
            mOverlap->onStart = mFrameStartListener;
    }

    void Engine::waitForRecording()
    {
        // Only wait until the scene isn't read any more. The last recording thread submits and presents the frame.
        if (!mOverlap || !mOverlap->inFlight())
            return;
        const auto start = std::chrono::steady_clock::now();
        mOverlap->waitForRecording();
        const double wait = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        mFrameTimes.record += wait;
        mBeginRenderSeconds += wait;
    }

    void Engine::onSceneChange(const char* /*site*/)
    {
        if (!mOverlap || !mOverlap->inFlight())
            return;
        drainOverlap();
    }

    bool Engine::lateWorldUpdate()
    {
        static const bool sLate = !Misc::isSwitchedOff("lateworld");
        return sLate;
    }

    void Engine::waitForEarlyTransfer()
    {
        if (!mOverlap || !mOverlap->inFlight())
            return;
        const auto start = std::chrono::steady_clock::now();
        mOverlap->waitForEarlyTransfer();
        const double wait = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        mFrameTimes.record += wait;
        mBeginRenderSeconds += wait;
    }

    void Engine::applyDeferredUpdates()
    {
        std::vector<std::function<void()>> updates;
        {
            std::lock_guard lock(mDeferredMutex);
            updates.swap(mDeferredUpdates);
        }
        for (auto& update : updates)
            update();
    }

    void Engine::setLowLatency(bool enabled)
    {
        mWantLowLatency = enabled;
        if (mLowLatency)
            mLowLatency->setEnabled(enabled);
    }

    void Engine::setLatencyMeasuring(bool measuring)
    {
        if (mLatencyMeasuring == measuring)
            return;
        mLatencyMeasuring = measuring;
        if (mLowLatency)
            mLowLatency->setMeasuring(measuring);
        if (!measuring)
            mFrameTimes.latency = -1;
    }

    void Engine::setFrameQueueLimit(bool enabled)
    {
        mWantQueueLimit = enabled;
        applyQueueLimit();
    }

    void Engine::applyQueueLimit()
    {
        if (!mLowLatency)
            return;
        // There is no queue without vsync, and waiting would hold the frames at the refresh rate
        const bool vsync = mWindow && mWindow->traits()->swapchainPreferences.presentMode == VK_PRESENT_MODE_FIFO_KHR;
        mLowLatency->setQueueLimit(mWantQueueLimit && vsync);
    }

    bool Engine::acquireFrame()
    {
        if (mFrameAcquired)
            return true;
        if (mWindow && !mWindow->visible())
            mWindow->resize(); // it was minimized, maybe it's back
        if (!mViewer->advanceToNextFrame())
        {
            throwIfDeviceLost(*mViewer);
            return false;
        }
        mFrameAcquired = true;
        noteSwapchain();
        return true;
    }

    // The current swapchain is only known after an image was acquired
    void Engine::noteSwapchain()
    {
        vsg::ref_ptr<vsg::Swapchain> swapchain;
        if (mWindow && mWindow->visible())
            swapchain = mWindow->getSwapchain();
        if (mLowLatency)
            mLowLatency->setSwapchain(swapchain ? swapchain->vk() : VK_NULL_HANDLE);
        if (!swapchain)
        {
            mHasPicture = false;
            return;
        }
        if (mSwapchain.ref_ptr() != swapchain)
        {
            mSwapchain = swapchain;
            mShownImages.assign(mWindow->numFrames(), false);
        }
        const size_t image = mWindow->imageIndex();
        mHasPicture = mShownImages[image];
        mShownImages[image] = true;
    }

    void Engine::applyVSync(bool enabled)
    {
        if (!mWindow)
            return;
        const auto mode = enabled ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
        if (mWindow->traits()->swapchainPreferences.presentMode == mode)
            return;
        mViewer->deviceWaitIdle();
        mWindow->traits()->swapchainPreferences.presentMode = mode;
        mTraits->swapchainPreferences.presentMode = mode;
        mWindow->resize(); // rebuilds the swapchain
        if (mDeletionQueue)
            mDeletionQueue->resize(numKeptFrames(*mWindow)); // the number of images may have changed
        applyQueueLimit();
    }

    void Engine::setFramebufferListener(const void* owner, FramebufferListener listener)
    {
        if (!listener)
        {
            mFramebufferListeners.erase(owner);
            return;
        }
        if (mAppliedExtent.width > 0 && mAppliedExtent.height > 0)
            listener(mAppliedExtent);
        mFramebufferListeners[owner] = std::move(listener);
    }

    VkExtent2D Engine::extent2D() const
    {
        if (mWindow)
        {
            if (auto swapchain = mWindow->getSwapchain())
                return swapchain->getExtent();
            return mWindow->extent2D();
        }
        else
            return mHeadless->extent2D();
    }

    vsg::ref_ptr<vsg::PhysicalDevice> Engine::getOrCreatePhysicalDevice()
    {
        if (mWindow)
            return mWindow->getOrCreatePhysicalDevice();
        else
            return mHeadless->getOrCreatePhysicalDevice();
    }

    vsg::ref_ptr<vsg::Device> Engine::getDevice()
    {
        if (mWindow)
            return mWindow->getDevice();
        else
            return mHeadless->getDevice();
    }

    vsg::ref_ptr<vsg::Device> Engine::getOrCreateDevice()
    {
        if (mWindow)
            return mWindow->getOrCreateDevice();
        else
            return mHeadless->getOrCreateDevice();
    }

    vsg::ref_ptr<vsg::CommandGraph> Engine::createCommandGraph(int maxDescriptorSet)
    {
        vsg::ref_ptr<vsg::CommandGraph> graph;
        if (mWindow)
            graph = vsg::CommandGraph::create(mWindow);
        else
            graph = vsg::CommandGraph::create(mHeadless->getOrCreateDevice(), mHeadless->getQueueFamily());
        // vsg::updateViewer sets the same number for all command graphs anyway
        int maxSlot = 4;
        // VSG 1.1 has separate slots for state and view. They have to be known when the traversal is created.
        const vsg::Slots slots{static_cast<uint32_t>(maxSlot), static_cast<uint32_t>(maxSlot)};
        graph->recordTraversal = vsg::RecordTraversal::create(slots);
        graph->maxSlots = slots;
        return graph;
    }

    vsg::ref_ptr<vsg::SecondaryCommandGraph> Engine::createSecondaryCommandGraph(
        vsg::ref_ptr<vsg::RenderGraph> inherit_framebuffer, int maxDescriptorSet)
    {
        inherit_framebuffer->contents = VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
        vsg::ref_ptr<vsg::SecondaryCommandGraph> graph;
        if (mWindow)
            graph = vsg::SecondaryCommandGraph::create(mWindow);
        else
        {
            graph = vsg::SecondaryCommandGraph::create(mHeadless->getOrCreateDevice(), mHeadless->getQueueFamily());
            graph->framebuffer = inherit_framebuffer->framebuffer;
        }
        const vsg::Slots slots{static_cast<uint32_t>(maxDescriptorSet + 1),
                               static_cast<uint32_t>(maxDescriptorSet + 1)};
        graph->recordTraversal = vsg::RecordTraversal::create(slots);
        graph->maxSlots = slots;
        return graph;
    }

    vsg::ref_ptr<SplitRenderGraph> Engine::createRenderGraph()
    {
        vsg::ref_ptr<SplitRenderGraph> renderGraph;
        if (mWindow)
            renderGraph = SplitRenderGraph::create(mWindow);
        else
            renderGraph = mHeadless->createRenderGraph();
        // The viewport is set by a command in every frame. Its size comes from the framebuffer listeners. VSG's own
        // handler would use the size of the window, which changes before the swapchain is rebuilt.
        renderGraph->viewportStateHint = vsg::DYNAMIC_VIEWPORTSTATE;
        renderGraph->windowResizeHandler = nullptr;
        return renderGraph;
    }

    vsg::ref_ptr<vsgUtil::CompileContext> Engine::createCompileContext()
    {
        // we don't have any views / renderGraphs assigned to the viewer yet so assigning a ref_ptr<ResourceHints> will not be effective.
        // instead we'll pass resourceRequirements to CompileManager::add(..).
        auto compile = vsg::CompileManager::create(*mViewer, vsg::ref_ptr<vsg::ResourceHints>());
        auto ret = vsg::ref_ptr{ new vsgUtil::CompileContext };
        ret->device = getOrCreateDevice();
        ret->compileManager = compile;
        ret->onCompiled = [this](const vsg::CompileResult& r) {
            // Upload lists must not change while a frame is being recorded or when called from another thread,
            // apply it later
            const std::thread::id mainThread = mMainThread;
            const bool offMainThread = mainThread != std::thread::id() && std::this_thread::get_id() != mainThread;
            if (mOverlap && (offMainThread || mOverlap->inFlight()))
            {
                std::lock_guard lock(mDeferredMutex);
                mDeferredUpdates.emplace_back([this, r] { vsg::updateViewer(*mViewer, r); });
            }
            else
                vsg::updateViewer(*mViewer, r);
        };
        if (mDeletionQueue)
            ret->onDetached = [this](vsg::ref_ptr<vsg::Object> object) { mDeletionQueue->add(object); };
        else
            ret->onDetached = [](vsg::ref_ptr<vsg::Object>){};
        return ret;
    }

    vsg::ref_ptr<vsg::Data> Engine::lastPicture()
    {
        auto device = getOrCreateDevice();
        const VkRect2D area{ { 0, 0 }, extent2D() };
        if (!mWindow)
        {
            const auto& image = mHeadless->colorImageView->image;
            return download(device, image, area, image->format, mHeadless->presentLayout);
        }
        if (!mSetupDone)
            return {};
        // The images belong to the screen until they are acquired. The next one still has the picture of the last time.
        drainOverlap();
        if (!acquireFrame() || !mHasPicture)
            return {};
        const auto& frame = mWindow->frame(mWindow->imageIndex());
        return download(device, frame.imageView->image, area, mWindow->getSwapchain()->getImageFormat(),
            getPresentLayout(), frame.imageAvailableSemaphore);
    }

    size_t Engine::numFrames() const
    {
        if (mWindow)
            return mWindow->numFrames();
        else
            return 1;
    }

    vsg::ref_ptr<vsg::ImageView> Engine::colorImageView(size_t relativeFrameIndex)
    {
        if (mWindow)
            return mWindow->imageView(mWindow->imageIndex(relativeFrameIndex));
        else
            return mHeadless->colorImageView;
    }

    vsg::ref_ptr<vsg::ImageView> Engine::depthImageView()
    {
        if (mWindow)
            return mWindow->getOrCreateDepthImageView();
        else
            return mHeadless->depthImageView;
    }

    void Engine::updateExtents(const VkExtent2D& extent)
    {
        if (mWindow)
        {
            if (auto adapter = mWindow->cast<vsg::WindowAdapter>())
                adapter->updateExtents(extent.width, extent.height);
        }
        else
        {
            auto old_framebuffer = mHeadless->mRenderGraph->framebuffer;
            mHeadless->updateExtents(extent);

            for (auto& task : mViewer->recordAndSubmitTasks)
            {
                for (auto& cg : task->commandGraphs)
                {
                    if (cg->framebuffer == old_framebuffer)
                        cg->framebuffer = mHeadless->mRenderGraph->framebuffer;
                }
            }
        }
    }

    const VkPhysicalDeviceFeatures& Engine::getEnabledFeatures() const
    {
        return mTraits->deviceFeatures->get();
    }

    VkSampleCountFlagBits Engine::framebufferSamples()
    {
        return supportedSamples(mTraits->samples, getOrCreatePhysicalDevice());
    }

    VkSampleCountFlagBits Engine::sceneSamples()
    {
        return supportedSamples(mSceneSamples, getOrCreatePhysicalDevice());
    }

    void Engine::setRenderPass(vsg::ref_ptr<vsg::RenderPass> renderPass)
    {
        if (mWindow)
            mWindow->setRenderPass(renderPass);
        else
            mHeadless->setRenderPass(renderPass);
    }

    VkImageLayout Engine::getPresentLayout() const
    {
        // we can't use VK_IMAGE_LAYOUT_PRESENT_SRC_KHR unless the associated extension has been enabled in vsg::Device creation.
        if (mWindow)
            return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        else
            return mHeadless->presentLayout;
    }
}
