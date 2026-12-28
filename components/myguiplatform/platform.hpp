#ifndef VSGOPENMW_MYGUI_PLATFORM_H
#define VSGOPENMW_MYGUI_PLATFORM_H

#include <memory>
#include <string>

#include <MyGUI_Types.h>
#include <vsg/core/ref_ptr.h>

#include <components/vsgutil/compilecontext.hpp>

namespace vsg
{
    class Node;
    class Options;
}
namespace vsgAdapters::mygui
{
    class Render;
}
namespace MyGUI
{
    class LogManager;
}

namespace osgMyGUI
{
    class DataManager;
    class LogFacility;

    class Platform
    {
    public:
        Platform(MyGUI::IntSize size, vsg::ref_ptr<vsgUtil::CompileContext> compile, const vsg::Options* imageOptions,
            const vsg::Options* shaderOptions, float uiScalingFactor);
        ~Platform();

        void initialise(const std::string& resourcePath, const std::string& logName);
        void shutdown();

        vsg::ref_ptr<vsg::Node> node();
        void update(float dt);
        void setScalingFactor(float factor);

        vsgAdapters::mygui::Render* getRenderManagerPtr();
        DataManager* getDataManagerPtr();

    private:
        std::unique_ptr<LogFacility> mLogFacility;
        std::unique_ptr<MyGUI::LogManager> mLogManager;
        std::unique_ptr<DataManager> mDataManager;
        std::unique_ptr<vsgAdapters::mygui::Render> mRenderManager;

        void operator=(const Platform&);
        Platform(const Platform&);
    };
}

#endif
