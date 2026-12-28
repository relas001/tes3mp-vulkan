#include "statsoverlay.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>

#include <osg/Stats>

#include <MyGUI_Gui.h>
#include <MyGUI_ImageBox.h>
#include <MyGUI_RenderManager.h>
#include <MyGUI_TextBox.h>

namespace OMW
{
    StatsOverlay* StatsOverlay::sInstance = nullptr;

    namespace
    {
        // Above the windows and not hidden together with the GUI (F11)
        const char* const sLayer = "Notification";
        constexpr int sMargin = 6;
        constexpr int sBarWidth = 160;
        constexpr double sRefreshInterval = 0.5;

        // The same list as in Resource::StatsHandler
        const std::vector<std::string> sResourceNames = {
            "FrameNumber",
            "",
            "Compiling",
            "UnrefQueue",
            "WorkQueue",
            "WorkThread",
            "",
            "Texture",
            "StateSet",
            "Node",
            "Node Instance",
            "Shape",
            "Shape Instance",
            "Image",
            "Nif",
            "Keyframe",
            "",
            "Groundcover Chunk",
            "Object Chunk",
            "Terrain Chunk",
            "Terrain Texture",
            "Land",
            "Composite",
            "",
            "NavMesh UpdateJobs",
            "NavMesh CacheSize",
            "NavMesh UsedTiles",
            "NavMesh CachedTiles",
            "NavMesh CacheHitRate",
            "",
            "Mechanics Actors",
            "Mechanics Objects",
            "",
            "Physics Actors",
            "Physics Objects",
            "Physics HeightFields",
        };

        std::string format(const char* fmt, ...)
        {
            char buffer[256];
            va_list args;
            va_start(args, fmt);
            std::vsnprintf(buffer, sizeof(buffer), fmt, args);
            va_end(args);
            return buffer;
        }
    }

    StatsOverlay::StatsOverlay(osg::Stats& stats, std::vector<Line> engineLines)
        : mStats(stats)
        , mEngineLines(std::move(engineLines))
        , mSums(Time_Engine + mEngineLines.size(), 0.0)
        , mAverages(mSums)
    {
        sInstance = this;
        applyCollectFlags();
    }

    StatsOverlay::~StatsOverlay()
    {
        if (sInstance == this)
            sInstance = nullptr;
        if (MyGUI::Gui* gui = MyGUI::Gui::getInstancePtr())
        {
            for (Panel* panel : { &mProfilerPanel, &mResourcesPanel })
                if (panel->background)
                    gui->destroyWidget(panel->background);
        }
    }

    void StatsOverlay::cycleProfiler()
    {
        if (!sInstance)
            return;
        sInstance->mProfiler = static_cast<Profiler>(
            (static_cast<int>(sInstance->mProfiler) + 1) % static_cast<int>(Profiler::Count));
        sInstance->mRefresh = true;
        sInstance->applyCollectFlags();
    }

    void StatsOverlay::toggleResources()
    {
        if (!sInstance)
            return;
        sInstance->mResources = !sInstance->mResources;
        sInstance->applyCollectFlags();
    }

    void StatsOverlay::applyCollectFlags()
    {
        // Nothing is measured unless somebody looks at it
        mStats.collectStats("engine", mProfiler == Profiler::Timings);
        mStats.collectStats("resource", mResources);
    }

    void StatsOverlay::ensurePanel(Panel& panel)
    {
        if (panel.background)
            return;
        MyGUI::Gui& gui = MyGUI::Gui::getInstance();
        auto* root = gui.createWidget<MyGUI::ImageBox>(
            "ImageBox", MyGUI::IntCoord(0, 0, 10, 10), MyGUI::Align::Default, sLayer);
        root->setNeedMouseFocus(false);
        auto* shade = root->createWidget<MyGUI::ImageBox>(
            "ImageBox", MyGUI::IntCoord(0, 0, 10, 10), MyGUI::Align::Stretch);
        shade->setImageTexture("black");
        shade->setAlpha(0.55f);
        shade->setNeedMouseFocus(false);
        auto* text = root->createWidget<MyGUI::TextBox>(
            "TextBox", MyGUI::IntCoord(sMargin, sMargin, 10, 10), MyGUI::Align::Default);
        text->setFontName("MonoFont");
        text->setTextColour(MyGUI::Colour::White);
        text->setNeedMouseFocus(false);
        panel.background = root;
        panel.text = text;
        panel.background->setVisible(false);
        mLineHeight = std::max(1, text->getFontHeight());
    }

    void StatsOverlay::showPanel(Panel& panel, bool visible)
    {
        if (panel.background)
            panel.background->setVisible(visible);
    }

    void StatsOverlay::setPanelText(Panel& panel, const std::string& text, int x, int y, bool alignRight)
    {
        panel.text->setCaption(text);
        const MyGUI::IntSize size = panel.text->getTextSize();
        panel.text->setSize(size.width + 2, size.height + 2);
        int width = size.width + 2 * sMargin + 2;
        if (panel.visibleBars > 0)
            width += sBarWidth + sMargin;
        const int height = size.height + 2 * sMargin;
        if (alignRight)
            x = MyGUI::RenderManager::getInstance().getViewSize().width - width - x;
        panel.background->setCoord(x, y, width, height);
    }

    void StatsOverlay::setBars(Panel& panel, const std::vector<Bar>& bars, int barLeft)
    {
        while (panel.bars.size() < bars.size())
        {
            auto* bar = panel.background->createWidget<MyGUI::ImageBox>(
                "ImageBox", MyGUI::IntCoord(0, 0, 1, 1), MyGUI::Align::Default);
            bar->setImageTexture("white");
            bar->setNeedMouseFocus(false);
            panel.bars.push_back(bar);
        }
        for (size_t i = 0; i < panel.bars.size(); ++i)
        {
            MyGUI::ImageBox* bar = panel.bars[i];
            if (i >= bars.size())
            {
                bar->setVisible(false);
                continue;
            }
            const Bar& b = bars[i];
            const int width = std::clamp(static_cast<int>(b.fraction * sBarWidth), 1, sBarWidth);
            const int height = std::max(2, mLineHeight * 2 / 3);
            bar->setCoord(barLeft, sMargin + b.line * mLineHeight + (mLineHeight - height) / 2, width, height);
            bar->setColour(MyGUI::Colour(b.r, b.g, b.b));
            bar->setVisible(true);
        }
        panel.visibleBars = bars.size();
    }

    void StatsOverlay::update(unsigned int frameNumber, double frameDuration, const Render::Engine::FrameTimes& render,
        MWRender::RenderManager* renderManager)
    {
        if (mProfiler == Profiler::Off && !mResources)
        {
            showPanel(mProfilerPanel, false);
            showPanel(mResourcesPanel, false);
            MWRender::takeLateLatchStats(); // don't let them pile up
            return;
        }

        // The engine lines belong to this frame, the render times to the previous one
        mRender = render;
        mSums[Time_Frame] += frameDuration;
        mSums[Time_Game] += render.game;
        mSums[Time_Record] += render.record;
        mSums[Time_Present] += render.present;
        mSums[Time_Acquire] += render.acquire;
        mSums[Time_ReflexWait] += render.reflexWait;
        mSums[Time_QueueWait] += render.queueWait;
        for (size_t i = 0; i < mEngineLines.size(); ++i)
        {
            double value = 0;
            if (mStats.getAttribute(frameNumber, mEngineLines[i].taken, value))
                mSums[Time_Engine + i] += value;
        }
        ++mFrames;

        if (mRefresh || mSums[Time_Frame] >= sRefreshInterval)
        {
            for (size_t i = 0; i < mSums.size(); ++i)
            {
                mAverages[i] = mSums[i] / mFrames;
                mSums[i] = 0;
            }
            mFrames = 0;
            mRefresh = false;
            mLateLatch = MWRender::takeLateLatchStats();
            if (mProfiler == Profiler::Scene && renderManager)
                mScene = renderManager->collectSceneStats();
            refreshProfiler();
        }

        if (mResources)
            refreshResources(frameNumber);
        showPanel(mResourcesPanel, mResources);
    }

    void StatsOverlay::refreshProfiler()
    {
        if (mProfiler == Profiler::Off)
        {
            showPanel(mProfilerPanel, false);
            return;
        }
        ensurePanel(mProfilerPanel);

        const double frame = mAverages[Time_Frame];
        std::string text = format("Frame Rate: %.2f", frame > 0 ? 1.0 / frame : 0.0);
        std::vector<Bar> bars;

        if (mProfiler == Profiler::Timings)
        {
            int line = 1;
            auto addText = [&](const std::string& label, const std::string& value) {
                text += format("\n%-13s", label.c_str()) + value;
                ++line;
            };
            // A bar shows the share of the frame time
            auto addTime = [&](const std::string& label, double seconds, float r, float g, float b) {
                bars.push_back(Bar{ line, seconds / std::max(frame, 1e-6), r, g, b });
                addText(label, format("%7.2f ms", seconds * 1000.0));
            };

            addText("Frame", format("%7.2f ms", frame * 1000.0));
            addTime("Game", mAverages[Time_Game], 0.9f, 0.9f, 0.9f);
            for (size_t i = 0; i < mEngineLines.size(); ++i)
                addTime("  " + mEngineLines[i].label, mAverages[Time_Engine + i], 0.75f, 0.75f, 0.75f);
            addTime("Record", mAverages[Time_Record], 0.4f, 0.9f, 1.f);
            addTime("Present", mAverages[Time_Present], 0.4f, 0.9f, 1.f);
            addTime("Wait GPU", mAverages[Time_Acquire], 1.f, 0.6f, 0.2f);

            // The parts of [Video] low latency, see components/render/lowlatency.hpp
            if (mRender.reflex >= 0)
            {
                addTime("Reflex wait", mAverages[Time_ReflexWait], 0.6f, 1.f, 0.4f);
                addText("Reflex", mRender.reflex ? "     on" : "    off");
            }
            if (mRender.queueDepth >= 0)
            {
                addTime("Queue wait", mAverages[Time_QueueWait], 0.6f, 1.f, 0.4f);
                addText("Frame queue", format("%7d", mRender.queueDepth));
            }
            // From the start of a frame to its appearance on the screen
            if (mRender.latency >= 0)
                addText("Latency", format("%7.2f ms", mRender.latency * 1000.0));
            else if (mRender.reflex >= 0)
                addText("Latency", "    ...");
            // How much newer the view is than the input the game has used, and the share of frames with mouse movement
            if (!mLateLatch.enabled)
                addText("Late latch", "    off");
            else if (mLateLatch.samples > 0)
                addText("Late latch",
                    format("%7.2f ms %3.0f%%", mLateLatch.freshness * 1000.0, mLateLatch.turned * 100.0));
            else
                addText("Late latch", "    ...");
        }
        else if (mProfiler == Profiler::Scene)
        {
            text += "\nScene (VSG)";
            text += format("\n  %-12s%10zu", "Groups", mScene.groups);
            text += format("\n  %-12s%10zu", "Transforms", mScene.transforms);
            text += format("\n  %-12s%10zu", "StateGroups", mScene.stateGroups);
            text += format("\n  %-12s%10zu", "Draws", mScene.draws);
            text += format("\n  %-12s%10zu", "Triangles", mScene.triangles);
            text += format("\n  %-12s%10zu", "Lights", mScene.lights);
        }

        // The width of the panel depends on the bars, and their position on the width of the text
        mProfilerPanel.visibleBars = bars.size();
        setPanelText(mProfilerPanel, text, 0, 0, false);
        setBars(mProfilerPanel, bars, mProfilerPanel.text->getTextSize().width + 2 * sMargin);
        showPanel(mProfilerPanel, true);
    }

    void StatsOverlay::refreshResources(unsigned int frameNumber)
    {
        ensurePanel(mResourcesPanel);
        std::string text;
        for (const auto& name : sResourceNames)
        {
            if (!text.empty())
                text += "\n";
            if (name.empty())
                continue;
            double value = 0;
            if (mStats.getAttribute(frameNumber, name, value))
                text += format("%-21s%8.0f", name.c_str(), value);
            else
                text += format("%-21s%8s", name.c_str(), ".");
        }
        setPanelText(mResourcesPanel, text, 10, 10, true);
    }
}
