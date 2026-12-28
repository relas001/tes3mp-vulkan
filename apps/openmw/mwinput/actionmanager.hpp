#ifndef MWINPUT_ACTIONMANAGER_H
#define MWINPUT_ACTIONMANAGER_H

#include <future>
#include <string>

namespace Render
{
    class Engine;
}

namespace MWInput
{
    class BindingsManager;

    class ActionManager
    {
    public:

        ActionManager(BindingsManager* bindingsManager,
            Render::Engine* renderEngine,
            const std::string& screenshotPath,
            const std::string& screenshotFormat);

        void update(float dt, bool triedToMove);

        void executeAction(int action);

        bool checkAllowedToUseItems() const;

        void toggleMainMenu();
        void toggleSpell();
        void toggleWeapon();
        void toggleInventory();
        void toggleConsole();
        void screenshot();
        void toggleJournal();
        void activate();
        void toggleWalking();
        void toggleSneaking();
        void toggleAutoMove();
        void rest();
        void quickLoad();
        void quickSave();

        void quickKey (int index);
        void showQuickKeysMenu();

        void resetIdleTime();

        bool isAlwaysRunActive() const { return mAlwaysRunActive; };
        bool isSneaking() const { return mSneaking; };

        void setAttemptJump(bool enabled) { mAttemptJump = enabled; }

        bool isPreviewModeEnabled();

    private:
        void handleGuiArrowKey(int action);

        void updateIdleTime(float dt);

        BindingsManager* mBindingsManager;
        Render::Engine* mRenderEngine;
        std::string mScreenshotPath;
        std::string mScreenshotFormat;

        bool mAlwaysRunActive;
        bool mSneaking;
        bool mAttemptJump;

        // Pictures are written by another thread
        std::future<void> mSavingScreenshot;

        float mOverencumberedMessageDelay;
        float mPreviewPOVDelay;
        float mTimeIdle;
    };
}
#endif
