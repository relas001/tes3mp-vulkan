#include "platform.hpp"

#include <vsg/nodes/Node.h>

#include <components/vsgadapters/mygui/render.hpp>

#include "myguidatamanager.hpp"
#include "myguiloglistener.hpp"

namespace osgMyGUI
{
    Platform::Platform(MyGUI::IntSize size, vsg::ref_ptr<vsgUtil::CompileContext> compile,
        const vsg::Options* imageOptions, const vsg::Options* shaderOptions, float uiScalingFactor)
    {
        mLogManager = std::make_unique<MyGUI::LogManager>();
        mRenderManager = std::make_unique<vsgAdapters::mygui::Render>(
            size, compile, imageOptions, shaderOptions, uiScalingFactor);
        mDataManager = std::make_unique<DataManager>();
    }

    Platform::~Platform() {}

    void Platform::initialise(const std::string& resourcePath, const std::string& logName)
    {
        if (!logName.empty() && !mLogFacility)
        {
            mLogFacility = std::make_unique<LogFacility>(logName, false);
            mLogManager->addLogSource(mLogFacility->getSource());
        }

        mDataManager->setResourcePath(resourcePath);
        mDataManager->initialise();

        mRenderManager->registerShader("", "gui/gui.vert", "gui/gui.frag");
    }

    void Platform::shutdown()
    {
        mDataManager->shutdown();
    }

    vsg::ref_ptr<vsg::Node> Platform::node()
    {
        return mRenderManager->node();
    }

    void Platform::update(float dt)
    {
        mRenderManager->update(dt);
    }

    void Platform::setScalingFactor(float factor)
    {
        mRenderManager->setScalingFactor(factor);
    }

    vsgAdapters::mygui::Render* Platform::getRenderManagerPtr()
    {
        return mRenderManager.get();
    }

    DataManager* Platform::getDataManagerPtr()
    {
        return mDataManager.get();
    }
}
