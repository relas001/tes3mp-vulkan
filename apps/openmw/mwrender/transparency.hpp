#ifndef VSGOPENMW_MWRENDER_TRANSPARENCY_H
#define VSGOPENMW_MWRENDER_TRANSPARENCY_H

#include <vsg/state/BindDescriptorSet.h>
#include <vsg/nodes/StateGroup.h>

#include <components/mwanimation/object.hpp>
#include <components/pipeline/layout.hpp>
#include <components/pipeline/object.hpp>
#include <components/pipeline/sets.hpp>
#include <components/view/pointlight.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/traversestate.hpp>
#include <components/mwanimation/transparentstategroup.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/vsgutil/scenechange.hpp>

#include <algorithm>

#include "bin.hpp"

namespace MWRender
{
    class UpdateObjectData : public vsgUtil::TraverseState
    {
    public:
        float alpha = 1;
        UpdateObjectData()
        {
            // Some equipment pieces could be switched off temporarily, but we still want to update them.
            overrideMask = vsg::MASK_ALL;
        }
        using vsg::Visitor::apply;
        void apply(vsg::BindDescriptorSets& bds)
        {
        }
        void apply(vsg::BindDescriptorSet& bds)
        {
            if (bds.firstSet != Pipeline::OBJECT_SET || bds.pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS)
                return;
            for (auto& descriptor : bds.descriptorSet->descriptors)
                descriptor->accept(*this);
        }
        void apply(vsg::DescriptorBuffer& db)
        {
            if (db.dstBinding != 0)
                return;
            if (db.bufferInfoList.empty() || !db.bufferInfoList[0]->data)
                return;
            auto& value = static_cast<vsg::Value<Pipeline::Data::Object>&>(*db.bufferInfoList[0]->data);
            value.value().alpha = alpha;
            value.dirty();
        }
        void apply(vsg::PointLight& node)
        {
            auto& light = static_cast<View::PointLight&>(node);
            if (light.visibleSource) // not for spells and hidden lamps
                light.fade = alpha;
        }
    };

    class GetObjectData : public vsgUtil::TraverseState
    {
    public:
        vsg::ref_ptr<vsg::Value<Pipeline::Data::Object>> value;
        using vsg::Visitor::apply;
        void apply(vsg::BindDescriptorSets& bds)
        {
        }
        void apply(vsg::BindDescriptorSet& bds)
        {
            if (bds.firstSet != Pipeline::OBJECT_SET || bds.pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS)
                return;
            for (auto& descriptor : bds.descriptorSet->descriptors)
                descriptor->accept(*this);
        }
        void apply(vsg::DescriptorBuffer& db)
        {
            if (db.dstBinding != 0)
                return;
            if (db.bufferInfoList.empty() || !db.bufferInfoList[0]->data)
                return;
            value = db.bufferInfoList[0]->data->cast<vsg::Value<Pipeline::Data::Object>>();
        }
    };

    inline float getTransparency(MWAnim::Object& obj)
    {
        if (auto sg = obj.getStateGroup())
        {
            GetObjectData visitor;
            for (auto& sc : sg->stateCommands)
                sc->accept(visitor);
            if (visitor.value)
                return visitor.value->value().alpha;
        }
        return 1.f;
    }

    // Transparency works as in 0.47. Every opaque pipeline of the object gets a second one with blending, and the
    // object is drawn in Bin_DepthSorted, see MWAnim::TransparentStateGroup.
    // The second pipeline has to be compiled before it is set, because the next frame uses it at once.
    // Call this again when a transparent object gets new parts.
    class CollectOpaquePipelines : public vsg::Visitor
    {
    public:
        std::vector<Pipeline::BindGraphicsPipeline*> pipelines;
        CollectOpaquePipelines() { overrideMask = vsg::MASK_ALL; }
        using vsg::Visitor::apply;
        void apply(vsg::Node& node) override { node.traverse(*this); }
        void apply(vsg::StateGroup& sg) override
        {
            for (auto& sc : sg.stateCommands)
                if (auto bind = dynamic_cast<Pipeline::BindGraphicsPipeline*>(sc.get()); bind && !bind->transparentVariant)
                    pipelines.push_back(bind);
            sg.traverse(*this);
        }
    };

    inline void ensureTransparentPipelines(MWAnim::Object& obj)
    {
        CollectOpaquePipelines collect;
        obj.node()->accept(collect);
        auto& pipelines = collect.pipelines;
        std::sort(pipelines.begin(), pipelines.end());
        pipelines.erase(std::unique(pipelines.begin(), pipelines.end()), pipelines.end());
        if (pipelines.empty())
            return;
        auto compile = vsg::StateGroup::create();
        for (auto* bind : pipelines)
            compile->stateCommands.push_back(bind->createTransparentVariant());
        if (!obj.context().compileContext->compile(compile))
            return;
        vsgUtil::beforeSceneChange("transparent pipelines");
        for (size_t i = 0; i < pipelines.size(); ++i)
            pipelines[i]->transparentVariant = compile->stateCommands[i].cast<vsg::BindGraphicsPipeline>();
    }

    // middle: height of the middle of the object above the ground
    inline void setTransparency(MWAnim::Object& obj, float alpha, float middle)
    {
        if (alpha == 1 && !obj.getStateGroup())
            return;
        auto sg = obj.getOrCreateStateGroup();
        auto transparentGroup = dynamic_cast<MWAnim::TransparentStateGroup*>(sg);

        UpdateObjectData visitor;
        visitor.alpha = alpha;

        if (transparentGroup && transparentGroup->seeThrough != (alpha < 0.5f))
        {
            vsgUtil::beforeSceneChange("see-through object");
            transparentGroup->seeThrough = alpha < 0.5f;
        }

        if (alpha == 1)
        {
            if (transparentGroup && transparentGroup->bin >= 0)
            {
                vsgUtil::beforeSceneChange("opaque again");
                transparentGroup->bin = -1;
            }
            for (auto& sc : sg->stateCommands)
                obj.context().compileContext->detach(sc);
            sg->stateCommands.clear();
            sg->traverse(visitor);
        }
        else
        {
            auto current = getTransparency(obj);
            if (current == alpha)
                return;

            if (sg->stateCommands.empty())
            {
                vsgUtil::beforeSceneChange("object alpha");
                Pipeline::Object objectData;
                objectData.value().alpha = alpha;
                auto layout = Pipeline::getCompatiblePipelineLayout();
                sg->stateCommands = { vsg::BindDescriptorSet::create(
                    VK_PIPELINE_BIND_POINT_GRAPHICS, layout, Pipeline::OBJECT_SET, vsg::Descriptors{ objectData.descriptor() }) };
                obj.context().compileContext->compile(vsg::ref_ptr{sg});
                sg->traverse(visitor);
            }
            else
                sg->accept(visitor);
            if (transparentGroup && transparentGroup->bin < 0)
            {
                ensureTransparentPipelines(obj);
                vsgUtil::beforeSceneChange("transparent");
                transparentGroup->bin = Bin_DepthSorted;
                transparentGroup->middle = middle / std::max(obj.transform()->scale.z, 0.01f);
            }
        }
    }
}

#endif
