#ifndef VSGOPENMW_PIPELINE_GRAPHICS_H
#define VSGOPENMW_PIPELINE_GRAPHICS_H

#include <vsg/state/GraphicsPipeline.h>

#include <components/vsgutil/cache.hpp>

#include "options.hpp"

namespace Pipeline
{
    class Graphics;

    // Has variants for uses of the same model that need a different pipeline. Models are shared between all instances, so
    // the pipeline can't simply be replaced.
    class BindGraphicsPipeline : public vsg::Inherit<vsg::BindGraphicsPipeline, BindGraphicsPipeline>
    {
    public:
        BindGraphicsPipeline(vsg::ref_ptr<vsg::GraphicsPipeline> in_pipeline, const Options& in_options,
            const Graphics* in_graphics)
            : Inherit(in_pipeline)
            , options(in_options)
            , graphics(in_graphics)
        {
        }

        const Options options;
        const Graphics* const graphics;

        // Drawn instead of this one while a transparent actor is recorded, see vsgUtil::TransparentRecording. It has to be
        // compiled before, and it must not be set while a frame is being recorded.
        vsg::ref_ptr<vsg::BindGraphicsPipeline> transparentVariant;

        // For chameleon and invisibility: blended, without vertex colors. The variants come from the cache of Graphics and
        // are not compiled here.
        vsg::ref_ptr<vsg::BindGraphicsPipeline> createTransparentVariant() const;

        void record(vsg::CommandBuffer& commandBuffer) const override;

        // The variant changes later, so it must not be part of the key in vsg::SharedObjects
        int compare(const vsg::Object& rhs) const override { return vsg::BindGraphicsPipeline::compare(rhs); }
    };

    /*
     * Creates general purpose graphics pipelines.
     */
    class Graphics
    {
        vsg::ref_ptr<const vsg::Options> mShaderOptions;
        vsgUtil::RefCache<Options, vsg::BindGraphicsPipeline> mPipelineCache;
        class VertexStageOptions : public ShaderOptions{};
        class FragmentStageOptions : public ShaderOptions{};
        vsgUtil::RefCache<VertexStageOptions, vsg::ShaderStage> mVertexStageCache;
        vsgUtil::RefCache<FragmentStageOptions, vsg::ShaderStage> mFragmentStageCache;
        vsg::ref_ptr<vsg::PipelineLayout> mLayout;
    public:
        Graphics(vsg::ref_ptr<const vsg::Options> readShaderOptions);
        ~Graphics();

        vsg::ref_ptr<vsg::BindGraphicsPipeline> create(const Options& key) const;
        vsg::ref_ptr<vsg::ShaderStage> create(const VertexStageOptions& key) const;
        vsg::ref_ptr<vsg::ShaderStage> create(const FragmentStageOptions& key) const;
        vsg::ref_ptr<vsg::ShaderStage> createShaderStage(const ShaderOptions& key, const std::string& suffix) const;
        inline vsg::ref_ptr<vsg::BindGraphicsPipeline> getOrCreate(const Options& key) const
        {
            return mPipelineCache.getOrCreate(key, *this);
        }

        // All pipelines that were created so far
        template <class Function>
        void forEach(Function function) const
        {
            mPipelineCache.forEach(function);
        }
    };
}

#endif
