#ifndef OPENMW_STATSOVERLAY_H
#define OPENMW_STATSOVERLAY_H

#include <string>
#include <vector>

#include <components/render/engine.hpp>

#include "mwrender/latelatch.hpp"
#include "mwrender/rendermanager.hpp"

namespace osg
{
    class Stats;
}
namespace MyGUI
{
    class ImageBox;
    class TextBox;
    class Widget;
}

namespace OMW
{
    // The statistics on F3 and F4. In 0.47 they were drawn by event handlers of the OSG viewer, here it's MyGUI.
    // F3 cycles through the frame rate, the times of the frame parts and the contents of the scene.
    // F4 shows the numbers reported by the resource system, mechanics and physics.
    class StatsOverlay
    {
    public:
        struct Line
        {
            std::string label;
            std::string taken; // name of the osg::Stats attribute with the time in seconds
        };

        StatsOverlay(osg::Stats& stats, std::vector<Line> engineLines);
        ~StatsOverlay();

        // Static, because the keyboard manager has no access to the engine
        static void cycleProfiler();
        static void toggleResources();

        void update(unsigned int frameNumber, double frameDuration, const Render::Engine::FrameTimes& render,
            MWRender::RenderManager* renderManager);

        bool timingsShown() const { return mProfiler == Profiler::Timings; }

    private:
        enum class Profiler
        {
            Off,
            FrameRate,
            Timings,
            Scene,
            Count
        };

        // Indices in mSums and mAverages, followed by the engine lines
        enum Time
        {
            Time_Frame,
            Time_Game,
            Time_Record,
            Time_Present,
            Time_Acquire,
            Time_ReflexWait,
            Time_QueueWait,
            Time_Engine
        };

        struct Panel
        {
            MyGUI::Widget* background = nullptr;
            MyGUI::TextBox* text = nullptr;
            std::vector<MyGUI::ImageBox*> bars;
            size_t visibleBars = 0;
        };

        struct Bar
        {
            int line;
            double fraction; // 1 is the full width
            float r, g, b;
        };

        void applyCollectFlags();
        void ensurePanel(Panel& panel);
        void showPanel(Panel& panel, bool visible);
        void setPanelText(Panel& panel, const std::string& text, int x, int y, bool alignRight);
        void setBars(Panel& panel, const std::vector<Bar>& bars, int barLeft);
        void refreshProfiler();
        void refreshResources(unsigned int frameNumber);

        static StatsOverlay* sInstance;

        osg::Stats& mStats;
        std::vector<Line> mEngineLines;
        Profiler mProfiler = Profiler::Off;
        bool mResources = false;

        // The times are averaged over half a second to be readable
        std::vector<double> mSums;
        std::vector<double> mAverages;
        unsigned int mFrames = 0;
        bool mRefresh = false;

        Render::Engine::FrameTimes mRender;
        MWRender::LateLatchStats mLateLatch;
        MWRender::RenderManager::SceneStats mScene;

        Panel mProfilerPanel;
        Panel mResourcesPanel;
        int mLineHeight = 16;
    };
}

#endif
