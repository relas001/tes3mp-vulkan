#include "additivelayer.hpp"

#include <components/vsgadapters/mygui/render.hpp>

namespace osgMyGUI
{

    AdditiveLayer::AdditiveLayer() {}

    AdditiveLayer::~AdditiveLayer() {}

    void AdditiveLayer::renderToTarget(MyGUI::IRenderTarget* _target, bool _update)
    {
        auto& renderManager = static_cast<vsgAdapters::mygui::Render&>(MyGUI::RenderManager::getInstance());

        renderManager.setInjectShader("blend_add");

        MyGUI::OverlappedLayer::renderToTarget(_target, _update);

        renderManager.setInjectShader({});
    }

}
