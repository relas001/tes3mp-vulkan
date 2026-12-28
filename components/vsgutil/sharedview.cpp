#include "sharedview.hpp"

#include <vsg/nodes/Bin.h>
#include <vsg/app/Camera.h>
#include <vsg/state/DynamicState.h>
#include <vsg/state/ViewportState.h>
#include <vsg/state/ViewDependentState.h>

#include "setviewportstate.hpp"

namespace vsgUtil
{
    vsg::ref_ptr<vsg::View> createSharedView()
    {
        // A copied view keeps the ID of the original, so all of them share the same pipelines
        static const auto baseView = vsg::View::create();
        auto view = vsg::View::create(*baseView);
        // We don't use VSG's own lighting, and its PBR shader set fails to compile here
        view->viewDependentState = {};
        view->overridePipelineStates
            = { vsg::DynamicState::create(VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR) };
        return view;
    }

    vsg::ref_ptr<vsg::View> createSharedView(vsg::ref_ptr<vsg::Camera> camera, vsg::ref_ptr<vsg::Node> child)
    {
        auto view = createSharedView();
        view->camera = camera;
        // The dynamic state only covers the values of the viewport. The pipeline still needs to know that there is
        // one.
        if (camera->viewportState)
            view->overridePipelineStates.push_back(camera->viewportState);
        view->children = { vsgUtil::SetViewportState::create(camera->viewportState), child };
        return view;
    }
}
