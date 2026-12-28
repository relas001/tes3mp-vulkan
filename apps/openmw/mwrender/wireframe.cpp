#include "wireframe.hpp"

#include <algorithm>
#include <set>

#include <vsg/app/View.h>
#include <vsg/commands/Command.h>
#include <vsg/core/Visitor.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/vk/Context.h>
#include <vsg/vk/Device.h>

#include <components/pipeline/graphics.hpp>
#include <components/vsgutil/compilecontext.hpp>


namespace MWRender
{
    namespace
    {
        // Comes after the states of the pipeline and changes what they have set
        class WireframeState : public vsg::Inherit<vsg::GraphicsPipelineState, WireframeState>
        {
        public:
            void apply(vsg::Context&, VkGraphicsPipelineCreateInfo& info) const override
            {
                if (info.pRasterizationState)
                    const_cast<VkPipelineRasterizationStateCreateInfo*>(info.pRasterizationState)->polygonMode
                        = VK_POLYGON_MODE_LINE;
            }
        };

        // Other threads can't compile anything while this is being compiled
        class CompileAgain : public vsg::Inherit<vsg::Command, CompileAgain>
        {
        public:
            std::set<vsg::ref_ptr<vsg::GraphicsPipeline>> pipelines;

            void compile(vsg::Context& context) override
            {
                vkDeviceWaitIdle(*context.device);
                for (const auto& pipeline : pipelines)
                {
                    if (pipeline->validated_vk(context.viewID) == VK_NULL_HANDLE)
                        continue; // this view doesn't use it
                    pipeline->release(context.viewID);
                    pipeline->compile(context);
                }
            }
            void record(vsg::CommandBuffer&) const override {}
        };

        class CollectPipelines : public vsg::Visitor
        {
        public:
            CollectPipelines(CompileAgain& to)
                : mTo(to)
            {
                overrideMask = vsg::MASK_ALL;
            }
            void apply(vsg::Object& object) override { object.traverse(*this); }
            void apply(vsg::BindGraphicsPipeline& bind) override
            {
                if (bind.pipeline)
                    mTo.pipelines.insert(bind.pipeline);
            }

        private:
            CompileAgain& mTo;
        };
    }

    bool setWireframe(bool enabled, const vsg::View& view, vsg::Node& scene, const Pipeline::Graphics& graphics,
        const vsgUtil::CompileContext& compileContext)
    {
        auto compile = CompileAgain::create();
        CollectPipelines collect(*compile);
        scene.accept(collect);
        graphics.forEach([&](const vsg::ref_ptr<vsg::BindGraphicsPipeline>& bind) { bind->accept(collect); });

        // The compile context keeps the state, so pipelines created later get it as well
        auto context = compileContext.clone(vsg::MASK_ALL);
        context->contextSelectionFunction = [enabled, &view](vsg::Context& compiling) {
            if (vsg::ref_ptr<vsg::View>(compiling.view).get() != &view)
                return false;
            auto& states = compiling.overridePipelineStates;
            states.erase(std::remove_if(states.begin(), states.end(),
                             [](const auto& state) { return state->type_info() == typeid(WireframeState); }),
                states.end());
            if (enabled)
                states.push_back(WireframeState::create());
            return true;
        };
        return context->compile(compile);
    }
}
