#ifndef MWGUI_LOADINGSCREEN_H
#define MWGUI_LOADINGSCREEN_H

#include <memory>

#include <osg/Timer>

#include "windowbase.hpp"

#include <components/loadinglistener/loadinglistener.hpp>

namespace Render
{
    class Engine;
}

namespace Resource
{
    class ResourceSystem;
}

namespace MWGui
{
    class BackgroundImage;

    class LoadingScreen : public WindowBase, public Loading::Listener
    {
    public:
        LoadingScreen(Resource::ResourceSystem* resourceSystem, Render::Engine* engine);
        virtual ~LoadingScreen();

        /// Overridden from Loading::Listener, see the Loading::Listener documentation for usage details
        void setLabel (const std::string& label, bool important) override;
        void loadingOn(bool visible=true) override;
        void loadingOff() override;
        void setProgressRange (size_t range) override;
        void setProgress (size_t value) override;
        void increaseProgress (size_t increase=1) override;

        void setVisible(bool visible) override;

        double getTargetFrameRate() const;

    private:
        void findSplashScreens();
        bool needToDrawLoadingScreen();

        /// Shows the last frame as the background
        void captureScene();

        Resource::ResourceSystem* mResourceSystem;
        Render::Engine* mEngine;

        double mTargetFrameRate;

        double mLastWallpaperChangeTime;
        double mLastRenderTime;
        osg::Timer mTimer;
        double mLoadingOnTime;

        bool mImportantLabel;

        bool mVisible;
        int mNestedLoadingCount;

        size_t mProgress;

        bool mShowWallpaper;

        MyGUI::Widget* mLoadingBox;

        MyGUI::TextBox* mLoadingText;
        MyGUI::ScrollBar* mProgressBar;
        BackgroundImage* mBackgroundImage;
        BackgroundImage* mSceneImage;

        std::vector<std::string> mSplashScreens;

        MyGUI::ITexture* mSceneTexture{};

        void changeWallpaper();

        void draw();
    };

}


#endif
