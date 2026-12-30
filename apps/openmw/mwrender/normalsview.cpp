#include "normalsview.hpp"

#include <vsg/app/CompileManager.h>
#include <vsg/commands/Command.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/ViewDependentState.h>
#include <vsg/vk/Context.h>
#include <vsg/vk/Framebuffer.h>
#include <vsg/vk/ResourceRequirements.h>

#include <components/pipeline/worldpipelines.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/sharedview.hpp>

namespace MWRender
{
    namespace
    {
        class CompileWorldPipelines : public vsg::Inherit<vsg::Command, CompileWorldPipelines>
        {
        public:
            void compile(vsg::Context& context) override
            {
                for (const auto& pipeline : Pipeline::worldPipelines())
                    pipeline->compile(context);
            }
            void record(vsg::CommandBuffer&) const override {}
        };
    }

    NormalsView::NormalsView(vsg::ref_ptr<vsg::View> world, vsg::ref_ptr<vsgUtil::CompileContext> compileContext)
        : mWorld(world)
        , mView(vsg::View::create())
        , mCompileContext(compileContext)
    {
        mView->viewDependentState = {};
        mView->camera = world->camera;
        mView->overridePipelineStates = world->overridePipelineStates;
        mView->overridePipelineStates.push_back(Pipeline::createNormalsState());
        mView->mask = vsg::MASK_OFF;

        // Nothing is compiled for the second set as long as it isn't used
        mCompileContext->contextSelectionFunction = [view = mView](vsg::Context& context) {
            return context.view != view || view->mask != vsg::MASK_OFF;
        };
    }

    NormalsView::~NormalsView() {}

    bool NormalsView::enable(vsg::Framebuffer& framebuffer)
    {
        if (!mAdded)
            mCompileContext->compileManager->add(framebuffer, mView, vsg::ResourceRequirements());
        mAdded = true;

        auto context = mCompileContext->clone(vsg::MASK_ALL);
        context->contextSelectionFunction = [this](vsg::Context& compiling) { return compiling.view == mView; };
        if (!context->compile(CompileWorldPipelines::create()))
            return false;
        mView->mask = mWorld->mask;
        mWorld->share(*mView);
        return true;
    }

    void NormalsView::disable()
    {
        const vsg::Mask mask = mWorld->mask;
        mWorld->share(*vsgUtil::createSharedView());
        mWorld->mask = mask;
        mView->mask = vsg::MASK_OFF;
        // They would miss what changes in the meantime, the wireframe mode for example
        for (const auto& pipeline : Pipeline::worldPipelines())
            pipeline->release(mView->viewID);
    }
}
