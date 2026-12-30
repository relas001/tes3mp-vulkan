#include "engine.hpp"

#include <algorithm>
#include <sstream>
#include <vector>

#include <boost/filesystem/fstream.hpp>

#include <osg/Stats>
#include <osg/Version>
#include <osgDB/ReadFile>

#include <vsg/app/Viewer.h>
#include <vsg/io/Logger.h>
#include <vsg/nodes/Node.h>
#include <vsg/state/Sampler.h>

#include <SDL.h>

#include <components/debug/debuglog.hpp>

#include <components/misc/rng.hpp>

#include <components/vfs/manager.hpp>
#include <components/vfs/registerarchives.hpp>

#include <components/sdlutil/imagetosurface.hpp>

#include <components/render/attachmentformat.hpp>
#include <components/render/condition.hpp>
#include <components/render/engine.hpp>
#include <components/render/lowlatency.hpp>
#include <components/render/occlusion.hpp>

#include <components/resource/resourcesystem.hpp>
#include <components/resource/scenemanager.hpp>
#include <components/resource/shadersettings.hpp>

#include <components/vsgadapters/sdl/window.hpp>
#include <components/vsgutil/compilecontext.hpp>

#include <components/compiler/extensions0.hpp>

#include <components/sceneutil/workqueue.hpp>

#include <components/files/configurationmanager.hpp>

#include <components/version/version.hpp>

/*
    Start of tes3mp addition

    Include additional headers for multiplayer purposes
*/
#include <components/openmw-mp/TimedLog.hpp>
#include "mwmp/Main.hpp"
#include "mwmp/GUIController.hpp"
/*
    End of tes3mp addition
*/

#include <components/detournavigator/navigator.hpp>

#include "mwinput/inputmanagerimp.hpp"

#include "mwgui/windowmanagerimp.hpp"

#include "mwscript/scriptmanagerimp.hpp"
#include "mwscript/interpretercontext.hpp"

#include "mwsound/soundmanagerimp.hpp"

#include "mwworld/class.hpp"
#include "mwworld/player.hpp"
#include "mwworld/worldimp.hpp"

#include "mwrender/bin.hpp"
#include "mwrender/objectpaging.hpp"
#include "mwrender/postprocessor.hpp"
#include "mwrender/rendermanager.hpp"
#include "mwrender/staticbatches.hpp"
#include "mwrender/watervisibility.hpp"

#include "mwclass/classes.hpp"

#include "mwdialogue/dialoguemanagerimp.hpp"
#include "mwdialogue/journalimp.hpp"
#include "mwdialogue/scripttest.hpp"

#include "mwmechanics/mechanicsmanagerimp.hpp"

#include "mwstate/statemanagerimp.hpp"

#include "statsoverlay.hpp"

namespace
{
    vsg::ref_ptr<vsg::Sampler> createDefaultSampler(
        vsg::ref_ptr<vsg::PhysicalDevice> physicalDevice, bool supportsAnisotropy)
    {
        auto sampler = vsg::Sampler::create();
        // 0 and 1 mean "off" in the settings, Vulkan wants maxAnisotropy to be at least 1
        const int anisotropy = Settings::Manager::getInt("anisotropy", "General");
        const int maxAnisotropy = static_cast<int>(physicalDevice->getProperties().limits.maxSamplerAnisotropy);
        sampler->anisotropyEnable = supportsAnisotropy && anisotropy > 1;
        sampler->maxAnisotropy = static_cast<float>(std::max(1, std::min(anisotropy, maxAnisotropy)));

        auto getFilterMode = [](const std::string& s) -> VkFilter {
            if (s == "nearest")
                return VK_FILTER_NEAREST;
            else if (s != "linear")
                Log(Debug::Warning) << "Warning: Invalid texture filter: " << s;
            return VK_FILTER_LINEAR;
        };
        sampler->minFilter = getFilterMode(Settings::Manager::getString("texture min filter", "General"));
        sampler->magFilter = getFilterMode(Settings::Manager::getString("texture mag filter", "General"));

        const std::string mipstr = Settings::Manager::getString("texture mipmap", "General");
        if (mipstr == "nearest")
        {
            sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            sampler->maxLod = VK_LOD_CLAMP_NONE;
        }
        else if (mipstr == "linear")
        {
            sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            sampler->maxLod = VK_LOD_CLAMP_NONE;
        }
        else if (mipstr == "none")
        {
            sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            sampler->minLod = 0;
            sampler->maxLod = 0.25;
        }
        else
            Log(Debug::Warning) << "Warning: Invalid texture mipmap: " << mipstr;

        return sampler;
    }

    void checkSDLError(int ret)
    {
        if (ret != 0)
            Log(Debug::Error) << "SDL error: " << SDL_GetError();
    }

    struct UserStats
    {
        const std::string mLabel;
        const std::string mBegin;
        const std::string mEnd;
        const std::string mTaken;

        UserStats(const std::string& label, const std::string& prefix)
            : mLabel(label),
              mBegin(prefix + "_time_begin"),
              mEnd(prefix + "_time_end"),
              mTaken(prefix + "_time_taken")
        {}
    };

    enum class UserStatsType : std::size_t
    {
        Input,
        Sound,
        State,
        Script,
        Mechanics,
        Physics,
        PhysicsWorker,
        World,
        Gui,

        Number,
    };

    template <UserStatsType type>
    struct UserStatsValue
    {
        static const UserStats sValue;
    };

    template <>
    const UserStats UserStatsValue<UserStatsType::Input>::sValue {"Input", "input"};

    template <>
    const UserStats UserStatsValue<UserStatsType::Sound>::sValue {"Sound", "sound"};

    template <>
    const UserStats UserStatsValue<UserStatsType::State>::sValue {"State", "state"};

    template <>
    const UserStats UserStatsValue<UserStatsType::Script>::sValue {"Script", "script"};

    template <>
    const UserStats UserStatsValue<UserStatsType::Mechanics>::sValue {"Mech", "mechanics"};

    template <>
    const UserStats UserStatsValue<UserStatsType::Physics>::sValue {"Phys", "physics"};

    template <>
    const UserStats UserStatsValue<UserStatsType::PhysicsWorker>::sValue {" -Async", "physicsworker"};

    template <>
    const UserStats UserStatsValue<UserStatsType::World>::sValue {"World", "world"};

    template <>
    const UserStats UserStatsValue<UserStatsType::Gui>::sValue {"Gui", "gui"};

    template <UserStatsType type>
    struct ForEachUserStatsValue
    {
        template <class F>
        static void apply(F&& f)
        {
            f(UserStatsValue<type>::sValue);
            using Next = ForEachUserStatsValue<static_cast<UserStatsType>(static_cast<std::size_t>(type) + 1)>;
            Next::apply(std::forward<F>(f));
        }
    };

    template <>
    struct ForEachUserStatsValue<UserStatsType::Number>
    {
        template <class F>
        static void apply(F&&) {}
    };

    template <class F>
    void forEachUserStatsValue(F&& f)
    {
        ForEachUserStatsValue<static_cast<UserStatsType>(0)>::apply(std::forward<F>(f));
    }

    template <UserStatsType sType>
    class ScopedProfile
    {
        public:
            ScopedProfile(osg::Timer_t frameStart, unsigned int frameNumber, const osg::Timer& timer, osg::Stats& stats)
                : mScopeStart(timer.tick()),
                  mFrameStart(frameStart),
                  mFrameNumber(frameNumber),
                  mTimer(timer),
                  mStats(stats)
            {
            }

            ScopedProfile(const ScopedProfile&) = delete;
            ScopedProfile& operator=(const ScopedProfile&) = delete;

            ~ScopedProfile()
            {
                if (!mStats.collectStats("engine"))
                    return;
                const osg::Timer_t end = mTimer.tick();
                const UserStats& stats = UserStatsValue<sType>::sValue;

                mStats.setAttribute(mFrameNumber, stats.mBegin, mTimer.delta_s(mFrameStart, mScopeStart));
                mStats.setAttribute(mFrameNumber, stats.mTaken, mTimer.delta_s(mScopeStart, end));
                mStats.setAttribute(mFrameNumber, stats.mEnd, mTimer.delta_s(mFrameStart, end));
            }

        private:
            const osg::Timer_t mScopeStart;
            const osg::Timer_t mFrameStart;
            const unsigned int mFrameNumber;
            const osg::Timer& mTimer;
            osg::Stats& mStats;
    };

    std::vector<OMW::StatsOverlay::Line> getStatsLines()
    {
        const bool asyncPhysics = Settings::Manager::getInt("async num threads", "Physics") != 0;
        std::vector<OMW::StatsOverlay::Line> lines;
        forEachUserStatsValue([&] (const UserStats& v)
        {
            if (asyncPhysics || v.mLabel != UserStatsValue<UserStatsType::PhysicsWorker>::sValue.mLabel)
                lines.push_back({ v.mLabel, v.mTaken });
        });
        return lines;
    }
}

void OMW::Engine::executeLocalScripts()
{
    MWWorld::LocalScripts& localScripts = mEnvironment.getWorld()->getLocalScripts();

    localScripts.startIteration();
    MWWorld::LocalScripts::Script* script = nullptr;
    MWWorld::Ptr ptr;
    while (localScripts.getNext(script, ptr))
    {
        auto& [name, lookup] = *script;
        MWScript::InterpreterContext interpreterContext (&ptr.getRefData().getLocals(), ptr);

        /*
            Start of tes3mp addition

            By comparing its name with a list of script names, check if this script
            is allowed to send packets about its value changes

            If it is, set a tes3mp-only boolean to true in its interpreterContext
        */
        if (lookup.mPacketRevision != mwmp::Main::getPacketScriptRevision())
        {
            lookup.mPacketRevision = mwmp::Main::getPacketScriptRevision();
            lookup.mSendsPackets = mwmp::Main::isValidPacketScript(name);
        }
        if (lookup.mSendsPackets)
        {
            interpreterContext.sendPackets = true;
        }
        /*
            End of tes3mp addition
        */

        /*
            Start of tes3mp addition

            Mark this InterpreterContext as having a SCRIPT_LOCAL context
            and as currently running the script with this name, so that
            packets sent by the Interpreter can have their
            origin determined by serverside scripts
        */
        interpreterContext.trackContextType(Interpreter::Context::SCRIPT_LOCAL);
        interpreterContext.trackCurrentScriptName(name);
        /*
            End of tes3mp addition
        */

        mEnvironment.getScriptManager()->run (name, lookup.mCompiled, interpreterContext);
    }
}

bool OMW::Engine::frame(float frametime)
{
    try
    {
        const osg::Timer_t frameStart = mStartTick;
        const unsigned int frameNumber = mFrameNumber++;
        const osg::Timer* const timer = osg::Timer::instance();
        osg::Stats* const stats = mFrameStats.get();

        mEnvironment.setFrameDuration(frametime);

        // update input
        {
            ScopedProfile<UserStatsType::Input> profile(frameStart, frameNumber, *timer, *stats);
            mEnvironment.getInputManager()->update(frametime, false);
        }

        // When the window is minimized, pause the game. Currently this *has* to be here to work around a MyGUI bug.
        // If we are not currently rendering, then RenderItems will not be reused resulting in a memory leak upon changing widget textures (fixed in MyGUI 3.3.2),
        // and destroyed widgets will not be deleted (not fixed yet, https://github.com/MyGUI/mygui/issues/21)
        {
            ScopedProfile<UserStatsType::Sound> profile(frameStart, frameNumber, *timer, *stats);

            if (!mEnvironment.getWindowManager()->isWindowVisible())
            {
                mEnvironment.getSoundManager()->pausePlayback();
                /*
                    Start of tes3mp change (major)

                    The game cannot be paused in multiplayer, so prevent that from happening even here
                */
                //return false;
                /*
                    End of tes3mp change (major)
                */
            }
            else
                mEnvironment.getSoundManager()->resumePlayback();

            // sound
            if (mUseSound)
                mEnvironment.getSoundManager()->update(frametime);
        }

        /*
            Start of tes3mp addition

            Update multiplayer processing for the current frame
        */
        mwmp::Main::frame(frametime);
        /*
            End of tes3mp addition
        */

        // Main menu opened? Then scripts are also paused.
        bool paused = mEnvironment.getWindowManager()->containsMode(MWGui::GM_MainMenu);
        
        /*
            Start of tes3mp change (major)

            Time should not be frozen in multiplayer, so the paused boolean is always set to
            false instead
        */
        paused = false;
        /*
            End of tes3mp change (major)
        */

        // update game state
        {
            ScopedProfile<UserStatsType::State> profile(frameStart, frameNumber, *timer, *stats);
            mEnvironment.getStateManager()->update (frametime);
        }

        /*
            Start of tes3mp change (major)

            Whether the GUI is active should have no relevance in multiplayer, so the guiActive
            boolean is always set to false instead
        */
        //bool guiActive = mEnvironment.getWindowManager()->isGuiMode();
        bool guiActive = false;
        /*
            End of tes3mp change (major)
        */

        {
            ScopedProfile<UserStatsType::Script> profile(frameStart, frameNumber, *timer, *stats);

            if (mEnvironment.getStateManager()->getState() != MWBase::StateManager::State_NoGame)
            {
                if (!paused)
                {
                    if (mEnvironment.getWorld()->getScriptsEnabled())
                    {
                        // local scripts
                        executeLocalScripts();

                        // global scripts
                        mEnvironment.getScriptManager()->getGlobalScripts().run();
                    }

                    mEnvironment.getWorld()->markCellAsUnchanged();
                }

                if (!guiActive)
                {
                    double hours = (frametime * mEnvironment.getWorld()->getTimeScaleFactor()) / 3600.0;
                    mEnvironment.getWorld()->advanceTime(hours, true);
                    mEnvironment.getWorld()->rechargeItems(frametime, true);
                }
            }
        }

        // update mechanics
        {
            ScopedProfile<UserStatsType::Mechanics> profile(frameStart, frameNumber, *timer, *stats);

            if (mEnvironment.getStateManager()->getState() != MWBase::StateManager::State_NoGame)
            {
                mEnvironment.getMechanicsManager()->update(frametime, guiActive);
            }

            if (mEnvironment.getStateManager()->getState() == MWBase::StateManager::State_Running)
            {
                MWWorld::Ptr player = mEnvironment.getWorld()->getPlayerPtr();
                /*
                    Start of tes3mp change (major)

                    In multiplayer, the game should not end when the player dies,
                    so the code here has been commented out
                */
                //if(!guiActive && player.getClass().getCreatureStats(player).isDead())
                //    mEnvironment.getStateManager()->endGame();
                /*
                    End of tes3mp change (major)
                */
            }
        }

        // update physics
        {
            ScopedProfile<UserStatsType::Physics> profile(frameStart, frameNumber, *timer, *stats);

            if (mEnvironment.getStateManager()->getState() != MWBase::StateManager::State_NoGame)
            {
                mEnvironment.getWorld()->updatePhysics(frametime, guiActive, frameStart, frameNumber, *stats);
            }
        }

        // update world
        {
            ScopedProfile<UserStatsType::World> profile(frameStart, frameNumber, *timer, *stats);

            if (mEnvironment.getStateManager()->getState() != MWBase::StateManager::State_NoGame)
            {
                mEnvironment.getWorld()->update(frametime, guiActive);
            }
        }

        // update GUI
        {
            ScopedProfile<UserStatsType::Gui> profile(frameStart, frameNumber, *timer, *stats);
            mEnvironment.getWindowManager()->update(frametime);
        }

        if (stats->collectStats("resource"))
        {
            stats->setAttribute(frameNumber, "FrameNumber", frameNumber);

            mResourceSystem->reportStats(frameNumber, stats);

            stats->setAttribute(frameNumber, "WorkQueue", mWorkQueue->getNumItems());
            stats->setAttribute(frameNumber, "WorkThread", mWorkQueue->getNumActiveThreads());

            mEnvironment.reportStats(frameNumber, *stats);
        }

        // F3 and F4
        if (mStatsOverlay)
            mStatsOverlay->update(frameNumber, frametime, mRenderEngine->frameTimes(),
                mEnvironment.getWorld() ? &mEnvironment.getWorld()->getRenderManager() : nullptr);
        mRenderEngine->setLatencyMeasuring(mStatsOverlay && mStatsOverlay->timingsShown());
    }
    catch (const std::exception& e)
    {
        Log(Debug::Error) << "Error in frame: " << e.what();
        try
        {
            // The world goes on moving on the screen, an error in every frame must not freeze the picture
            if (mEnvironment.getStateManager()->getState() != MWBase::StateManager::State_NoGame)
                mEnvironment.getWorld()->getRenderManager().updateAfterError(frametime);
        }
        catch (const std::exception& e)
        {
            Log(Debug::Error) << "Error in frame: " << e.what();
        }
    }
    return true;
}

OMW::Engine::Engine(Files::ConfigurationManager& configurationManager)
  : mWindow(nullptr)
  , mEncoding(ToUTF8::WINDOWS_1252)
  , mEncoder(nullptr)
  , mSkipMenu (false)
  , mUseSound (true)
  , mCompileAll (false)
  , mCompileAllDialogue (false)
  , mWarningsMode (1)
  , mScriptConsoleMode (false)
  , mActivationDistanceOverride(-1)
  , mGrab(true)
  , mExportFonts(false)
  , mRandomSeed(0)
  , mScriptContext (nullptr)
  , mFSStrict (false)
  , mScriptBlacklistUse (true)
  , mNewGame (false)
  , mCfgMgr(configurationManager)
{
    SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0"); // We use only gamepads

    Uint32 flags = SDL_INIT_VIDEO|SDL_INIT_NOPARACHUTE|SDL_INIT_GAMECONTROLLER|SDL_INIT_JOYSTICK|SDL_INIT_SENSOR;
    if(SDL_WasInit(flags) == 0)
    {
        SDL_SetMainReady();
        if(SDL_Init(flags) != 0)
        {
            throw std::runtime_error("Could not initialize SDL! " + std::string(SDL_GetError()));
        }
    }
}

OMW::Engine::~Engine()
{
    /*
        Start of tes3mp addition

        Free up memory allocated by multiplayer's GUIController, but make sure
        mwmp::Main has actually been initialized
    */
    if (mwmp::Main::isInitialized())
        mwmp::Main::get().getGUIController()->cleanUp();
    /*
        End of tes3mp addition
    */

    // Its MyGUI widgets have to go before the GUI does
    mStatsOverlay.reset();

    mEnvironment.cleanup();

    /*
        Start of tes3mp addition

        Free up memory allocated by multiplayer's Main class
    */
    mwmp::Main::destroy();
    /*
        End of tes3mp addition
    */

    delete mScriptContext;
    mScriptContext = nullptr;

    mWorkQueue = nullptr;

    mResourceSystem.reset();

    delete mEncoder;
    mEncoder = nullptr;

    // The swapchain has to be destroyed before the SDL window it was created for
    mRenderEngine.reset();

    if (mWindow)
    {
        SDL_DestroyWindow(mWindow);
        mWindow = nullptr;
    }

    SDL_Quit();

    /*
        Start of tes3mp addition

        Free up memory allocated by multiplayer's logger
    */
    LOG_QUIT();
    /*
        End of tes3mp addition
    */
}

void OMW::Engine::enableFSStrict(bool fsStrict)
{
    mFSStrict = fsStrict;
}

// Set data dir

void OMW::Engine::setDataDirs (const Files::PathContainer& dataDirs)
{
    mDataDirs = dataDirs;
    mDataDirs.insert(mDataDirs.begin(), (mResDir / "vfs"));
    mFileCollections = Files::Collections (mDataDirs, !mFSStrict);
}

// Add BSA archive
void OMW::Engine::addArchive (const std::string& archive) {
    mArchives.push_back(archive);
}

// Set resource dir
void OMW::Engine::setResourceDir (const boost::filesystem::path& parResDir)
{
    mResDir = parResDir;
}

// Set start cell name
void OMW::Engine::setCell (const std::string& cellName)
{
    mCellName = cellName;
}

void OMW::Engine::addContentFile(const std::string& file)
{
    mContentFiles.push_back(file);
}

void OMW::Engine::addGroundcoverFile(const std::string& file)
{
    mGroundcoverFiles.emplace_back(file);
}

void OMW::Engine::setSkipMenu (bool skipMenu, bool newGame)
{
    mSkipMenu = skipMenu;
    mNewGame = newGame;
}

std::string OMW::Engine::loadSettings (Settings::Manager & settings)
{
    // Create the settings manager and load default settings file
    const std::string localdefault = (mCfgMgr.getLocalPath() / "defaults.bin").string();
    const std::string globaldefault = (mCfgMgr.getGlobalPath() / "defaults.bin").string();

    // prefer local
    if (boost::filesystem::exists(localdefault))
        settings.loadDefault(localdefault);
    else if (boost::filesystem::exists(globaldefault))
        settings.loadDefault(globaldefault);
    else
        throw std::runtime_error ("No default settings file found! Make sure the file \"defaults.bin\" was properly installed.");

    // load user settings if they exist
    const std::string settingspath = (mCfgMgr.getUserConfigPath() / "settings.cfg").string();
    if (boost::filesystem::exists(settingspath))
        settings.loadUser(settingspath);

    return settingspath;
}

void OMW::Engine::createWindow(Settings::Manager& settings)
{
    int screen = settings.getInt("screen", "Video");
    int width = settings.getInt("resolution x", "Video");
    int height = settings.getInt("resolution y", "Video");
    bool fullscreen = settings.getBool("fullscreen", "Video");
    bool windowBorder = settings.getBool("window border", "Video");
    bool vsync = settings.getBool("vsync", "Video");
    unsigned int antialiasing = std::max(0, settings.getInt("antialiasing", "Video"));

    int pos_x = SDL_WINDOWPOS_CENTERED_DISPLAY(screen),
        pos_y = SDL_WINDOWPOS_CENTERED_DISPLAY(screen);

    if(fullscreen)
    {
        pos_x = SDL_WINDOWPOS_UNDEFINED_DISPLAY(screen);
        pos_y = SDL_WINDOWPOS_UNDEFINED_DISPLAY(screen);
    }

    Uint32 flags = SDL_WINDOW_VULKAN|SDL_WINDOW_SHOWN|SDL_WINDOW_RESIZABLE;
    if(fullscreen)
        flags |= SDL_WINDOW_FULLSCREEN;

    if (!windowBorder)
        flags |= SDL_WINDOW_BORDERLESS;

    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS,
                settings.getBool("minimize on focus loss", "Video") ? "1" : "0");

    const std::string vulkanHint = "\n\nTES3MP needs a graphics card with Vulkan support. If your card supports it, "
                                   "install its latest driver.";

#ifdef _WIN32
    // This layer of the AMD driver can keep Vulkan from working in laptops that also have an NVIDIA card
    SDL_setenv("DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1", "1", 1);
#endif

    /*
        Start of tes3mp change (major)

        Rename the window into TES3MP
    */
    mWindow = SDL_CreateWindow("TES3MP", pos_x, pos_y, width, height, flags);
    /*
        End of tes3mp change (major)
    */
    if (!mWindow)
        throw std::runtime_error("Failed to create SDL window: " + std::string(SDL_GetError()) + vulkanHint);

    setWindowIcon();

    // Otherwise VSG writes a line for every copied shader
    vsg::Logger::instance()->level = vsg::Logger::LOGGER_WARN;

    auto traits = vsg::WindowTraits::create();
    traits->width = width;
    traits->height = height;
    traits->windowTitle = "TES3MP";
    // Vulkan validation layers
    if (getenv("TES3MP_VALIDATE"))
        traits->debugLayer = true;
    // Laptops usually list the integrated GPU first
    traits->deviceTypePreferences = { VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
                                      VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU };
    traits->queueFlags |= VK_QUEUE_COMPUTE_BIT;
    traits->depthFormat = Render::compatibleDepthFormat;
    traits->swapchainPreferences.presentMode
        = vsync != 0 ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    traits->swapchainPreferences.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // screenshots
    traits->depthImageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // reflections
    traits->swapchainPreferences.surfaceFormat.format = Render::compatibleColorFormat;

    // Vulkan 1.0 needs this to query the features below
    if (std::find(traits->instanceExtensionNames.begin(), traits->instanceExtensionNames.end(),
            std::string(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
        == traits->instanceExtensionNames.end())
        traits->instanceExtensionNames.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

    vsg::ref_ptr<vsg::WindowAdapter> adapter(new vsgAdapters::sdl::Window(mWindow, traits));
    mRenderEngine = std::make_unique<Render::Engine>(adapter);

    vsg::ref_ptr<vsg::PhysicalDevice> physicalDevice;
    try
    {
        physicalDevice = mRenderEngine->getOrCreatePhysicalDevice();
    }
    catch (const vsg::Exception& e)
    {
        throw std::runtime_error(e.message + vulkanHint);
    }

    // For reports about problems with the picture
    {
        const VkPhysicalDeviceProperties& card = physicalDevice->getProperties();
        std::string driver = std::to_string(card.driverVersion);
        if (physicalDevice->supportsDeviceExtension(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME))
        {
            const auto names = physicalDevice->getProperties<VkPhysicalDeviceDriverPropertiesKHR,
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES_KHR>();
            driver = std::string(names.driverName) + " " + names.driverInfo;
        }
        Log(Debug::Info) << "Graphics card: " << card.deviceName << ", driver: " << driver << ", Vulkan "
                         << VK_API_VERSION_MAJOR(card.apiVersion) << "." << VK_API_VERSION_MINOR(card.apiVersion) << "."
                         << VK_API_VERSION_PATCH(card.apiVersion);
    }

    if (antialiasing && physicalDevice->supportsDeviceExtension(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME))
    {
        // Needed to copy a multisampled depth buffer
        traits->deviceExtensionNames.push_back(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
        traits->deviceExtensionNames.push_back(VK_KHR_MULTIVIEW_EXTENSION_NAME);
        traits->deviceExtensionNames.push_back(VK_KHR_MAINTENANCE_2_EXTENSION_NAME);
        traits->deviceExtensionNames.push_back(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
        // With post processing only the image of the world is multisampled
        if (!Settings::Manager::getBool("enabled", "Post Processing"))
            traits->samples = antialiasing;
        mRenderEngine->setSceneSamples(antialiasing);
    }

    // Optional features have to be requested before the device is created
    {
        const VkPhysicalDeviceFeatures& supported = physicalDevice->getFeatures();
        VkPhysicalDeviceFeatures& requested = traits->deviceFeatures->get();
        requested.depthClamp = supported.depthClamp; // shadows and occlusion culling
        requested.fillModeNonSolid = supported.fillModeNonSolid; // NiWireframeProperty
        requested.shaderClipDistance = supported.shaderClipDistance; // round view distance
        // The glare of the sun. Without it AMD cards only return a rough number of visible pixels.
        requested.occlusionQueryPrecise = supported.occlusionQueryPrecise;
        requested.textureCompressionBC = supported.textureCompressionBC;
        requested.shaderStorageImageExtendedFormats = supported.shaderStorageImageExtendedFormats; // map fog
        // Occlusion culling and the visible parts of the water
        requested.fragmentStoresAndAtomics = supported.fragmentStoresAndAtomics;
        requested.independentBlend = supported.independentBlend; // normals of the world for the effects
        MWRender::PostProcessor::setNormalsSupported(supported.independentBlend);
        Resource::ShaderSettings::sClipDistance = supported.shaderClipDistance;

        // Lets several threads record the objects, see MWRender::StaticBatches
        auto& physical = *physicalDevice;
        const bool nested = physical.supportsDeviceExtension(VK_EXT_NESTED_COMMAND_BUFFER_EXTENSION_NAME)
            && physical
                   .getFeatures<VkPhysicalDeviceNestedCommandBufferFeaturesEXT,
                       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NESTED_COMMAND_BUFFER_FEATURES_EXT>()
                   .nestedCommandBuffer;
        if (nested)
        {
            traits->deviceExtensionNames.push_back(VK_EXT_NESTED_COMMAND_BUFFER_EXTENSION_NAME);
            traits->deviceFeatures
                ->get<VkPhysicalDeviceNestedCommandBufferFeaturesEXT,
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NESTED_COMMAND_BUFFER_FEATURES_EXT>()
                .nestedCommandBuffer
                = VK_TRUE;
        }
        MWRender::StaticBatches::setNestedSupported(nested);

        const bool conditional = physical.supportsDeviceExtension(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME)
            && physical
                   .getFeatures<VkPhysicalDeviceConditionalRenderingFeaturesEXT,
                       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT>()
                   .conditionalRendering;
        if (conditional)
        {
            traits->deviceExtensionNames.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
            traits->deviceFeatures
                ->get<VkPhysicalDeviceConditionalRenderingFeaturesEXT,
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT>()
                .conditionalRendering
                = VK_TRUE;
        }
        Render::Condition::sSupported = conditional;
        MWRender::WaterVisibility::sSupported = supported.fragmentStoresAndAtomics == VK_TRUE;
        Render::OcclusionTest::sSupported
            = conditional && supported.fragmentStoresAndAtomics == VK_TRUE && supported.depthClamp == VK_TRUE;

        // NVIDIA Reflex and latency measuring, see components/render/lowlatency.hpp
        {
            auto addExtension = [&](const char* name) {
                if (std::find(traits->deviceExtensionNames.begin(), traits->deviceExtensionNames.end(), std::string(name))
                    == traits->deviceExtensionNames.end())
                    traits->deviceExtensionNames.push_back(name);
            };
            Render::LowLatency::Support lowLatency;
            lowLatency.presentId = physical.supportsDeviceExtension(VK_KHR_PRESENT_ID_EXTENSION_NAME)
                && physical
                       .getFeatures<VkPhysicalDevicePresentIdFeaturesKHR,
                           VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR>()
                       .presentId;
            lowLatency.presentWait = lowLatency.presentId
                && physical.supportsDeviceExtension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME)
                && physical
                       .getFeatures<VkPhysicalDevicePresentWaitFeaturesKHR,
                           VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR>()
                       .presentWait;
            const bool timeline = physical.supportsDeviceExtension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)
                && physical
                       .getFeatures<VkPhysicalDeviceTimelineSemaphoreFeaturesKHR,
                           VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES_KHR>()
                       .timelineSemaphore;
            lowLatency.reflex = lowLatency.presentId && timeline
                && physical.supportsDeviceExtension(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
            if (lowLatency.presentId)
            {
                addExtension(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                traits->deviceFeatures
                    ->get<VkPhysicalDevicePresentIdFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR>()
                    .presentId
                    = VK_TRUE;
            }
            if (lowLatency.presentWait)
            {
                addExtension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                traits->deviceFeatures
                    ->get<VkPhysicalDevicePresentWaitFeaturesKHR,
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR>()
                    .presentWait
                    = VK_TRUE;
            }
            if (lowLatency.reflex)
            {
                addExtension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
                traits->deviceFeatures
                    ->get<VkPhysicalDeviceTimelineSemaphoreFeaturesKHR,
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES_KHR>()
                    .timelineSemaphore
                    = VK_TRUE;
                addExtension(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
            }
            Render::LowLatency::setSupport(lowLatency);
            Log(Debug::Info) << "NVIDIA Reflex: " << (lowLatency.reflex ? "supported" : "not supported")
                             << ", present wait: " << (lowLatency.presentWait ? "supported" : "not supported");
        }
    }
}

void OMW::Engine::setWindowIcon()
{
    boost::filesystem::ifstream windowIconStream;
    /*
        Start of tes3mp change (major)

        Use TES3MP's logo for the window icon
    */
    std::string windowIcon = (mResDir / "mygui" / "tes3mp_logo.png").string();
    /*
        End of tes3mp change (major)
    */
    windowIconStream.open(windowIcon, std::ios_base::in | std::ios_base::binary);
    if (windowIconStream.fail())
        Log(Debug::Error) << "Error: Failed to open " << windowIcon;
    osgDB::ReaderWriter* reader = osgDB::Registry::instance()->getReaderWriterForExtension("png");
    if (!reader)
    {
        Log(Debug::Error) << "Error: Failed to read window icon, no png readerwriter found";
        return;
    }
    osgDB::ReaderWriter::ReadResult result = reader->readImage(windowIconStream);
    if (!result.success())
        Log(Debug::Error) << "Error: Failed to read " << windowIcon << ": " << result.message() << " code " << result.status();
    else
    {
        osg::ref_ptr<osg::Image> image = result.getImage();
        auto surface = SDLUtil::imageToSurface(image, true);
        SDL_SetWindowIcon(mWindow, surface.get());
    }
}

void OMW::Engine::prepareEngine (Settings::Manager & settings)
{
    mEnvironment.setStateManager (
        new MWState::StateManager (mCfgMgr.getUserDataPath() / "saves", mContentFiles.at (0)));

    createWindow(settings);
    // All features and extensions are requested by now
    mRenderEngine->getOrCreateDevice();

    mVFS.reset(new VFS::Manager(mFSStrict));

    VFS::registerArchives(mVFS.get(), mFileCollections, mArchives, true);

    mResourceSystem.reset(new Resource::ResourceSystem(mVFS.get()));
    mResourceSystem->getSceneManager()->setUnRefImageDataAfterApply(false); // keep to Off for now to allow better state sharing
    mResourceSystem->getSceneManager()->setFilterSettings(
        Settings::Manager::getString("texture mag filter", "General"),
        Settings::Manager::getString("texture min filter", "General"),
        Settings::Manager::getString("texture mipmap", "General"),
        Settings::Manager::getInt("anisotropy", "General")
    );

    {
        auto physicalDevice = mRenderEngine->getOrCreatePhysicalDevice();
        bool supportsCompressedImages = physicalDevice->getFeatures().textureCompressionBC;
        if (auto overrideString = getenv("VSGOPENMW_DECOMPRESS_BC"))
            supportsCompressedImages = overrideString == std::string("0");
        mResourceSystem->initVulkan((mResDir / "shaders").string(),
            createDefaultSampler(physicalDevice, mRenderEngine->getEnabledFeatures().samplerAnisotropy),
            supportsCompressedImages, MWRender::Bin_Compute, MWRender::Bin_DepthSorted);
    }

    // The inventory doll is already created by WindowManager::initUI and needs the VFS
    mEnvironment.setResourceSystem(mResourceSystem.get());

    int numThreads = Settings::Manager::getInt("preload num threads", "Cells");
    if (numThreads <= 0)
        throw std::runtime_error("Invalid setting: 'preload num threads' must be >0");
    mWorkQueue = new SceneUtil::WorkQueue(numThreads);

    // Create input and UI first to set up a bootstrapping environment for
    // showing a loading screen and keeping the window responsive while doing so

    std::string keybinderUser = (mCfgMgr.getUserConfigPath() / "input_v3.xml").string();
    bool keybinderUserExists = boost::filesystem::exists(keybinderUser);
    if(!keybinderUserExists)
    {
        std::string input2 = (mCfgMgr.getUserConfigPath() / "input_v2.xml").string();
        if(boost::filesystem::exists(input2)) {
            boost::filesystem::copy_file(input2, keybinderUser);
            keybinderUserExists = boost::filesystem::exists(keybinderUser);
            Log(Debug::Info) << "Loading keybindings file: " << keybinderUser;
        }
    }
    else
        Log(Debug::Info) << "Loading keybindings file: " << keybinderUser;

    const std::string userdefault = mCfgMgr.getUserConfigPath().string() + "/gamecontrollerdb.txt";
    const std::string localdefault = mCfgMgr.getLocalPath().string() + "/gamecontrollerdb.txt";
    const std::string globaldefault = mCfgMgr.getGlobalPath().string() + "/gamecontrollerdb.txt";

    std::string userGameControllerdb;
    if (boost::filesystem::exists(userdefault)){
        userGameControllerdb = userdefault;
    }
    else
        userGameControllerdb = "";

    std::string gameControllerdb;
    if (boost::filesystem::exists(localdefault))
        gameControllerdb = localdefault;
    else if (boost::filesystem::exists(globaldefault))
        gameControllerdb = globaldefault;
    else
        gameControllerdb = ""; //if it doesn't exist, pass in an empty string

    std::string myguiResources = (mResDir / "mygui").string();
    MWGui::WindowManager* window = new MWGui::WindowManager(mWindow, mRenderEngine.get(),
                mRenderEngine->createCompileContext(), mResourceSystem.get(),
                mCfgMgr.getLogPath().string() + std::string("/"), myguiResources,
                mScriptConsoleMode, mTranslationDataStorage, mEncoding, mExportFonts,
                Version::getOpenmwVersionDescription(mResDir.string()), mCfgMgr.getUserConfigPath().string());
    mEnvironment.setWindowManager (window);

    MWInput::InputManager* input = new MWInput::InputManager (mWindow, mRenderEngine.get(),
        mCfgMgr.getScreenshotPath().string(), Settings::Manager::getString("screenshot format", "General"),
        keybinderUser, keybinderUserExists, userGameControllerdb, gameControllerdb, mGrab);
    mEnvironment.setInputManager (input);

    // Create sound system
    mEnvironment.setSoundManager (new MWSound::SoundManager(mVFS.get(), mUseSound));

    // The world doesn't exist yet, but the video and the loading screen want to be seen
    mRenderEngine->startInterface(window->node());

    if (!mSkipMenu)
    {
        const std::string& logo = Fallback::Map::getString("Movies_Company_Logo");
        if (!logo.empty())
            window->playVideo(logo, true);
    }

    // Object paging reads the plugins on its own
    MWRender::setPluginEncoding(mEncoding);

    // Create the world
    mEnvironment.setWorld( new MWWorld::World (*mRenderEngine, window->node(), mResourceSystem.get(), mWorkQueue.get(),
        mFileCollections, mContentFiles, mGroundcoverFiles, mEncoder, mActivationDistanceOverride, mCellName,
        mStartupScript, mResDir.string(), mCfgMgr.getUserDataPath().string(), mCfgMgr.getCachePath().string()));
    mEnvironment.getWorld()->setupPlayer();

    window->setStore(mEnvironment.getWorld()->getStore());
    window->initUI(mEnvironment.getWorld()->getRenderManager());

    //Load translation data
    mTranslationDataStorage.setEncoder(mEncoder);
    for (size_t i = 0; i < mContentFiles.size(); i++)
      mTranslationDataStorage.loadTranslationData(mFileCollections, mContentFiles[i]);

    Compiler::registerExtensions (mExtensions);

    // Create script system
    mScriptContext = new MWScript::CompilerContext (MWScript::CompilerContext::Type_Full);
    mScriptContext->setExtensions (&mExtensions);

    mEnvironment.setScriptManager (new MWScript::ScriptManager (mEnvironment.getWorld()->getStore(), *mScriptContext, mWarningsMode,
        mScriptBlacklistUse ? mScriptBlacklist : std::vector<std::string>()));

    // Create game mechanics system
    MWMechanics::MechanicsManager* mechanics = new MWMechanics::MechanicsManager;
    mEnvironment.setMechanicsManager (mechanics);

    // Create dialog system
    mEnvironment.setJournal (new MWDialogue::Journal);
    mEnvironment.setDialogueManager (new MWDialogue::DialogueManager (mExtensions, mTranslationDataStorage));

    // scripts
    if (mCompileAll)
    {
        std::pair<int, int> result = mEnvironment.getScriptManager()->compileAll();
        if (result.first)
            Log(Debug::Info)
                << "compiled " << result.second << " of " << result.first << " scripts ("
                << 100*static_cast<double> (result.second)/result.first
                << "%)";
    }
    if (mCompileAllDialogue)
    {
        std::pair<int, int> result = MWDialogue::ScriptTest::compileAll(&mExtensions, mWarningsMode);
        if (result.first)
            Log(Debug::Info)
                << "compiled " << result.second << " of " << result.first << " dialogue script/actor combinations a("
                << 100*static_cast<double> (result.second)/result.first
                << "%)";
    }
}

// Initialise and enter main loop.
void OMW::Engine::go()
{
    assert (!mContentFiles.empty());

    /*
        Start of tes3mp change (major)

        Attempt multiplayer initialization and proceed no further if it fails
    */
    if (!mwmp::Main::init(mContentFiles, mFileCollections))
        return;
    /*
        End of tes3mp change (major)
    */

    Log(Debug::Info) << "OSG version: " << osgGetVersion();
    SDL_version sdlVersion;
    SDL_GetVersion(&sdlVersion);
    Log(Debug::Info) << "SDL version: " << (int)sdlVersion.major << "." << (int)sdlVersion.minor << "." << (int)sdlVersion.patch;

    Misc::Rng::init(mRandomSeed);

    // Load settings
    Settings::Manager settings;
    std::string settingspath;
    settingspath = loadSettings (settings);

    MWClass::registerClasses();

    // Create encoder
    mEncoder = new ToUTF8::Utf8Encoder(mEncoding);

    mEnvironment.setFrameRateLimit(Settings::Manager::getFloat("framerate limit", "Video"),
        Settings::Manager::getFloat("background framerate limit", "Video"));

    prepareEngine (settings);

    mRenderEngine->compile();

    mFrameStats = new osg::Stats("frame");
    mStatsOverlay = std::make_unique<StatsOverlay>(*mFrameStats, getStatsLines());

    /*
        Start of tes3mp addition

        Handle post-initialization for multiplayer classes
    */
    mwmp::Main::postInit();
    /*
        End of tes3mp addition
    */

    /*
        Start of tes3mp change (major)

        Always skip the main menu in multiplayer
    */
    mSkipMenu = true;
    /*
        End of tes3mp change (major)
    */

    // Start the game
    if (!mSaveGameFile.empty())
    {
        mEnvironment.getStateManager()->loadGame(mSaveGameFile);
    }
    else if (!mSkipMenu)
    {
        // start in main menu
        mEnvironment.getWindowManager()->pushGuiMode (MWGui::GM_MainMenu);
        mEnvironment.getSoundManager()->playTitleMusic();
        const std::string& logo = Fallback::Map::getString("Movies_Morrowind_Logo");
        if (!logo.empty())
            mEnvironment.getWindowManager()->playVideo(logo, true);
    }
    else
    {
        mEnvironment.getStateManager()->newGame (!mNewGame);
    }

    if (!mStartupScript.empty() && mEnvironment.getStateManager()->getState() == MWState::StateManager::State_Running)
    {
        mEnvironment.getWindowManager()->executeInConsole(mStartupScript);
    }

    // Render::Engine drives the frames and calls back for everything else
    mStartTick = osg::Timer::instance()->tick();

    auto frameCallback = [this](double dt, bool& requiresRender, bool& quit)
    {
        if (mEnvironment.getStateManager()->hasQuitRequest())
        {
            quit = true;
            return;
        }

        requiresRender = frame(static_cast<float>(dt));
        if (!requiresRender)
            return;

        mEnvironment.getWorld()->updateWindowManager();

        mRenderEngine->beginRender();
        // View matrix, lights, fog, shadow cascades, reflections and terrain for this frame
        mEnvironment.getWorld()->getRenderManager().onFrame(static_cast<float>(dt));
    };

    mRenderEngine->loop(frameCallback, [this] { return mEnvironment.getFrameRateLimit(); });

    // Save user settings
    settings.saveUser(settingspath);

    Log(Debug::Info) << "Quitting peacefully.";
}

void OMW::Engine::setCompileAll (bool all)
{
    mCompileAll = all;
}

void OMW::Engine::setCompileAllDialogue (bool all)
{
    mCompileAllDialogue = all;
}

void OMW::Engine::setSoundUsage(bool soundUsage)
{
    mUseSound = soundUsage;
}

void OMW::Engine::setEncoding(const ToUTF8::FromType& encoding)
{
    mEncoding = encoding;
}

void OMW::Engine::setScriptConsoleMode (bool enabled)
{
    mScriptConsoleMode = enabled;
}

void OMW::Engine::setStartupScript (const std::string& path)
{
    mStartupScript = path;
}

void OMW::Engine::setActivationDistanceOverride (int distance)
{
    mActivationDistanceOverride = distance;
}

void OMW::Engine::setWarningsMode (int mode)
{
    mWarningsMode = mode;
}

void OMW::Engine::setScriptBlacklist (const std::vector<std::string>& list)
{
    mScriptBlacklist = list;
}

void OMW::Engine::setScriptBlacklistUse (bool use)
{
    mScriptBlacklistUse = use;
}

void OMW::Engine::enableFontExport(bool exportFonts)
{
    mExportFonts = exportFonts;
}

void OMW::Engine::setSaveGameFile(const std::string &savegame)
{
    mSaveGameFile = savegame;
}

void OMW::Engine::setRandomSeed(unsigned int seed)
{
    mRandomSeed = seed;
}
