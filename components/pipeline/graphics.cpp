#include "graphics.hpp"

#include <algorithm>
#include <bit>

#include <vsg/commands/Command.h>
#include <vsg/state/ColorBlendState.h>
#include <vsg/state/DepthStencilState.h>
#include <vsg/state/InputAssemblyState.h>
#include <vsg/state/MultisampleState.h>
#include <vsg/state/RasterizationState.h>
#include <vsg/state/VertexInputState.h>

#include <components/settings/settings.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/readshader.hpp>
#include <components/vsgutil/transparentrecording.hpp>

#include "bindings.hpp"
#include "layout.hpp"
#include "worldpipelines.hpp"

namespace Pipeline
{
    namespace
    {
        // constant_id in default/main.frag
        constexpr uint32_t sCoverageSamplesConstant = 20;
        constexpr uint32_t sAdjustCoverageConstant = 21;
        constexpr uint32_t sOpaqueAlphaConstant = 23;
        constexpr uint32_t sBlendedPartConstant = 24;

        bool defaultShader(const Options& key)
        {
            return key.shader.path.empty() || key.shader.path == "default";
        }

        bool coverageCandidate(const Options& key)
        {
            if (key.shader.path == "groundcover")
                return true;
            return defaultShader(key) && !key.blend && key.shader.hasMode(Mode::MATERIAL)
                && key.shader.hasMode(Mode::DIFFUSE_MAP);
        }

        // 1 without MSAA. It only changes with a restart.
        uint32_t msaaSamples()
        {
            static const uint32_t samples = [] {
                const int antialiasing = Settings::Manager::getInt("antialiasing", "Video");
                return antialiasing < 2 ? 1u : std::min(16u, std::bit_floor(static_cast<uint32_t>(antialiasing)));
            }();
            return samples;
        }

        // Whether the alpha test writes a coverage mask
        bool alphaToCoverage(const Options& key)
        {
            static const bool enabled = Settings::Manager::getBool("antialias alpha test", "Shaders") && msaaSamples() > 1;
            if (!enabled)
                return false;
            // Less, less or equal, greater, greater or equal: see lib/material/alphatest.glsl
            const uint32_t mode = key.alphaTestMode;
            const bool comparison = mode == 1 || mode == 3 || mode == 4 || mode == 6;
            return comparison && coverageCandidate(key);
        }

        // Only for the "greater" modes, where more alpha means more coverage
        bool adjustCoverage(const Options& key)
        {
            static const bool enabled = Settings::Manager::getBool("adjust coverage for alpha test", "Shaders");
            return enabled && (key.alphaTestMode == 4 || key.alphaTestMode == 6) && coverageCandidate(key);
        }

        // The normals for the effects belong to the surface that the depth belongs to. Without refraction the water has
        // no depth, but effects that draw water of their own need its waves, so it writes them as in OpenMW.
        bool writesNormals(const Options& key)
        {
            if (key.shader.path == "water")
                return key.shader.hasMode(Mode::BUMP_MAP);
            const bool surface = key.shader.path == "groundcover"
                || (defaultShader(key) && key.shader.hasMode(Mode::NORMAL) && !key.shader.hasMode(Mode::PARTICLE));
            return surface && key.depthWrite && key.colorWrite;
        }

        // The constant blendedPart of the shader
        int blendedPart(const Options& key)
        {
            if (!key.blend || !defaultShader(key))
                return 0;
            if (key.blendedPart != BlendedPart::Both)
                return 1 + static_cast<int>(key.blendedPart);
            // Nobody can see the parts with a low alpha, but only with this blend function
            return key.depthWrite && key.srcBlendFactor == VK_BLEND_FACTOR_SRC_ALPHA ? 1 : 0;
        }

        class CompileSoftParts : public vsg::Inherit<vsg::Command, CompileSoftParts>
        {
        public:
            explicit CompileSoftParts(const Graphics& graphics)
                : mGraphics(graphics)
            {
            }
            void compile(vsg::Context& context) override
            {
                std::vector<vsg::ref_ptr<vsg::BindGraphicsPipeline>> softParts;
                mGraphics.forEach([&softParts](const vsg::ref_ptr<vsg::BindGraphicsPipeline>& bind) {
                    if (const auto* own = dynamic_cast<const BindGraphicsPipeline*>(bind.get()); own && own->softPart)
                        softParts.push_back(own->softPart);
                });
                for (const auto& bind : softParts)
                    bind->compile(context);
            }
            void record(vsg::CommandBuffer&) const override {}

        private:
            const Graphics& mGraphics;
        };
    }

    std::string getDefine(Mode mode)
    {
        switch (mode)
        {
            case Mode::MATERIAL:
                return "MATERIAL";
            case Mode::TEXMAT:
                return "TEXMAT";
            case Mode::DIFFUSE_MAP:
                return "DIFFUSE_MAP";
            case Mode::DARK_MAP:
                return "DARK_MAP";
            case Mode::DETAIL_MAP:
                return "DETAIL_MAP";
            case Mode::DECAL_MAP:
                return "DECAL_MAP";
            case Mode::GLOW_MAP:
                return "GLOW_MAP";
            case Mode::BUMP_MAP:
                return "BUMP_MAP";
            case Mode::ENV_MAP:
                return "ENV_MAP";
            case Mode::BILLBOARD:
                return "BILLBOARD";
            case Mode::PARTICLE:
                return "PARTICLE";
            case Mode::MORPH:
                return "MORPH";
            case Mode::VERTEX:
                return "VERTEX";
            case Mode::NORMAL:
                return "NORMAL";
            case Mode::COLOR:
                return "COLOR";
            case Mode::TEXCOORD:
                return "TEXCOORD";
            case Mode::SKIN:
                return "SKIN";
            case Mode::NORMAL_MAP:
                return "NORMAL_MAP";
            case Mode::PARALLAX:
                return "PARALLAX";
            case Mode::SPECULAR_MAP:
                return "SPECULAR_MAP";
            case Mode::ALPHA_TO_COVERAGE:
                return "ALPHA_TO_COVERAGE";
        }
        return {};
    }

    Graphics::Graphics(vsg::ref_ptr<const vsg::Options> readShaderOptions)
        : mShaderOptions(readShaderOptions)
    {
        /*
         * A fixed layout may allow the implementation to cheaply switch pipelines without reprogramming the bindings.
         */
        vsg::DescriptorSetLayoutBindings descriptorBindings = {
            { Descriptors::MATERIAL_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::PARTICLE_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Descriptors::MORPH_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Descriptors::MORPH_WEIGHTS_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Descriptors::BONE_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Descriptors::DIFFUSE_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::DARK_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::DETAIL_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::DECAL_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::GLOW_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::BUMP_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::ENV_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::TEXMAT_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
            { Descriptors::NORMAL_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { Descriptors::SPECULAR_UNIT, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }
        };

        vsg::DescriptorSetLayouts descriptorSetLayouts = getCompatibleDescriptorSetLayouts();
        descriptorSetLayouts.emplace_back(vsg::DescriptorSetLayout::create(descriptorBindings));

        vsg::PushConstantRanges pushConstantRanges{ { VK_SHADER_STAGE_VERTEX_BIT, 0,
            getCompatiblePushConstantSize() } };

        mLayout = vsg::PipelineLayout::create(descriptorSetLayouts, pushConstantRanges);
    }

    Graphics::~Graphics() {}

    vsg::ref_ptr<vsg::ShaderStage> Graphics::createShaderStage(const ShaderOptions& key, const std::string& suffix) const
    {
        auto compileSettings = vsg::ShaderCompileSettings::create();
        for (size_t i = 0; i < key.modes.size(); ++i)
        {
            if (key.modes[i])
                compileSettings->defines.insert(getDefine(static_cast<Mode>(i)));
        }
        auto path = key.path;
        if (path.empty())
            path = "default";
        auto shaderStage = vsg::ShaderStage::create(*vsgUtil::readShader(path + suffix, mShaderOptions));
        shaderStage->module = vsg::ShaderModule::create(*shaderStage->module);
        shaderStage->module->hints = compileSettings;
        return shaderStage;
    }

    vsg::ref_ptr<vsg::ShaderStage> Graphics::create(const FragmentStageOptions& key) const
    {
        return createShaderStage(key, "/main.frag");
    }

    vsg::ref_ptr<vsg::ShaderStage> Graphics::create(const VertexStageOptions& key) const
    {
        return createShaderStage(key, "/main.vert");
    }

    vsg::ref_ptr<vsg::BindGraphicsPipeline> Graphics::create(const Options& key) const
    {
        VertexStageOptions vertexStageOptions{ key.shader.path, {} };
        for (auto mode : vertexModes)
        {
            if (key.shader.hasMode(mode))
                vertexStageOptions.addMode(mode);
        }
        auto vertexStage = mVertexStageCache.getOrCreate(vertexStageOptions, *this);

        FragmentStageOptions fragmentStageOptions{ key.shader.path, {} };
        for (auto mode : fragmentModes)
        {
            if (key.shader.hasMode(mode))
                fragmentStageOptions.addMode(mode);
        }
        if (alphaToCoverage(key))
            fragmentStageOptions.addMode(Mode::ALPHA_TO_COVERAGE);
        auto fragmentStage = mFragmentStageCache.getOrCreate(fragmentStageOptions, *this);

        vsg::ShaderStages shaders = { vsg::ShaderStage::create(*vertexStage), vsg::ShaderStage::create(*fragmentStage) };

        auto numUvSets = key.numUvSets;
        vsg::ShaderStage::SpecializationConstants specConstants = { { 0, vsg::intValue::create(numUvSets) } };

        auto vertexSpecConstants = specConstants;
        vertexSpecConstants.emplace(2, vsg::intValue::create(key.colorMode));
        vertexSpecConstants.emplace(3, vsg::intValue::create(static_cast<int>(key.materialMode)));
        for (auto [binding, uvSet] : key.nonStandardUvSets)
            if (binding == Descriptors::TEXMAT_BINDING)
                vertexSpecConstants.emplace(Descriptors::START_UVSET_CONSTANTS + binding, vsg::intValue::create(uvSet));

        shaders[0]->specializationConstants = vertexSpecConstants;

        auto fragmentSpecConstants = specConstants;
        fragmentSpecConstants.emplace(1, vsg::intValue::create(key.alphaTestMode));
        fragmentSpecConstants.emplace(2, vsg::intValue::create(key.colorMode));
        fragmentSpecConstants.emplace(3, vsg::intValue::create(static_cast<int>(key.materialMode)));
        if (alphaToCoverage(key))
            fragmentSpecConstants.emplace(sCoverageSamplesConstant, vsg::intValue::create(static_cast<int>(msaaSamples())));
        if (adjustCoverage(key))
            fragmentSpecConstants.emplace(sAdjustCoverageConstant, vsg::Value<VkBool32>::create(VK_TRUE));
        if (key.opaqueAlpha && !key.blend)
            fragmentSpecConstants.emplace(sOpaqueAlphaConstant, vsg::Value<VkBool32>::create(VK_TRUE));
        if (const int part = blendedPart(key); part != 0)
            fragmentSpecConstants.emplace(sBlendedPartConstant, vsg::intValue::create(part));
        if (writesNormals(key))
            fragmentSpecConstants.emplace(sWriteNormalsConstant, vsg::Value<VkBool32>::create(VK_FALSE));
        for (auto [binding, uvSet] : key.nonStandardUvSets)
            if (binding != Descriptors::TEXMAT_BINDING && binding != Descriptors::ENV_UNIT)
                fragmentSpecConstants.emplace(
                    Descriptors::START_UVSET_CONSTANTS + binding, vsg::intValue::create(uvSet));
        shaders[1]->specializationConstants = fragmentSpecConstants;

        uint32_t vertexBindingIndex = 0;
        vsg::VertexInputState::Bindings vertexBindingsDescriptions;
        vsg::VertexInputState::Attributes vertexAttributeDescriptions;
        static_assert(static_cast<int>(Mode::VERTEX) == 0);
        if (key.shader.hasMode(Mode::VERTEX))
        {
            vertexBindingsDescriptions.push_back(
                { vertexBindingIndex, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX });
            vertexAttributeDescriptions.push_back(
                { vertexBindingIndex, vertexBindingIndex++, VK_FORMAT_R32G32B32_SFLOAT, 0 });
        }
        static_assert(static_cast<int>(Mode::NORMAL) == 1);
        if (key.shader.hasMode(Mode::NORMAL))
        {
            vertexBindingsDescriptions.push_back(
                { vertexBindingIndex, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX });
            vertexAttributeDescriptions.push_back(
                { vertexBindingIndex, vertexBindingIndex++, VK_FORMAT_R32G32B32_SFLOAT, 0 });
        }
        static_assert(static_cast<int>(Mode::COLOR) == 2);
        if (key.shader.hasMode(Mode::COLOR))
        {
            vertexBindingsDescriptions.push_back(
                { vertexBindingIndex, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX });
            vertexAttributeDescriptions.push_back(
                { vertexBindingIndex, vertexBindingIndex++, VK_FORMAT_R32G32B32A32_SFLOAT, 0 });
        }
        static_assert(static_cast<int>(Mode::SKIN) == 3);
        if (key.shader.hasMode(Mode::SKIN))
        {
            vertexBindingsDescriptions.push_back(
                { vertexBindingIndex, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX });
            vertexAttributeDescriptions.push_back(
                { vertexBindingIndex, vertexBindingIndex++, VK_FORMAT_R32G32B32A32_SFLOAT, 0 });

            vertexBindingsDescriptions.push_back(
                { vertexBindingIndex, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX });
            vertexAttributeDescriptions.push_back(
                { vertexBindingIndex, vertexBindingIndex++, VK_FORMAT_R32G32B32A32_SFLOAT, 0 });
        }
        static_assert(static_cast<int>(Mode::TEXCOORD) == 4);
        if (key.shader.hasMode(Mode::TEXCOORD))
        {
            for (uint32_t i = 0; i < numUvSets; ++i)
            {
                vertexBindingsDescriptions.push_back(
                    { vertexBindingIndex, uint32_t(sizeof(vsg::vec2)), VK_VERTEX_INPUT_RATE_VERTEX });
                vertexAttributeDescriptions.push_back(
                    { vertexBindingIndex, vertexBindingIndex, VK_FORMAT_R32G32_SFLOAT, 0 });
                ++vertexBindingIndex;
            }
        }

        VkPipelineColorBlendAttachmentState colorBlendAttachment = {};
        colorBlendAttachment.blendEnable = key.blend;
        if (key.colorWrite)
        {
            colorBlendAttachment.colorWriteMask
                = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        }
        if (key.blend)
        {
            colorBlendAttachment.srcColorBlendFactor = key.srcBlendFactor;
            colorBlendAttachment.dstColorBlendFactor = key.dstBlendFactor;
            colorBlendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            colorBlendAttachment.srcAlphaBlendFactor = key.srcAlphaBlendFactor;
            colorBlendAttachment.dstAlphaBlendFactor = key.dstAlphaBlendFactor;
            ;
            colorBlendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        vsg::ColorBlendState::ColorBlendAttachments colorBlendAttachments = { colorBlendAttachment };

        auto depthStencilState = vsg::DepthStencilState::create();
        depthStencilState->depthTestEnable = key.depthTest;
        depthStencilState->depthWriteEnable = key.depthWrite;

        auto rasterState = vsg::RasterizationState::create();
        rasterState->cullMode = key.cullMode;
        rasterState->frontFace = key.frontFace;
        rasterState->polygonMode = key.polygonMode;
        if (key.depthBias)
        {
            rasterState->depthBiasEnable = true;
            rasterState->depthBiasConstantFactor = 10000;
            // The slope factor is different for every triangle, which mixes up the order of the faces within a model
            rasterState->depthBiasSlopeFactor = 0;
        }


        vsg::GraphicsPipelineStates pipelineStates{ vsg::VertexInputState::create(
                                                        vertexBindingsDescriptions, vertexAttributeDescriptions),
            vsg::InputAssemblyState::create(key.primitiveTopology), rasterState,
            vsg::ColorBlendState::create(colorBlendAttachments), vsg::MultisampleState::create(), depthStencilState };

        auto bind = Pipeline::BindGraphicsPipeline::create(createWorldPipeline(mLayout, shaders, pipelineStates), key, this);
        if (key.blendedPart == BlendedPart::Solid)
        {
            Options softKey = key;
            softKey.blendedPart = BlendedPart::Soft;
            softKey.depthWrite = false;
            bind->softPart = getOrCreate(softKey);
        }
        return bind;
    }

    bool Graphics::compileSoftParts(const vsgUtil::CompileContext& compileContext) const
    {
        // Before the list of the existing ones is made, so that nothing is missed that another thread loads meanwhile
        mCompilesSoftParts = true;
        return compileContext.compile(CompileSoftParts::create(*this));
    }

    vsg::ref_ptr<vsg::BindGraphicsPipeline> BindGraphicsPipeline::createTransparentVariant() const
    {
        // The material itself is replaced in the shader
        Options key = options;
        key.blend = true;
        key.srcBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        key.dstBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        key.colorMode = 0;
        key.materialMode = MaterialMode::Morrowind;
        // The soft part is for actors that are more than half transparent, see MWAnim::TransparentStateGroup
        key.blendedPart = key.depthWrite ? BlendedPart::Solid : BlendedPart::Both;
        return graphics->getOrCreate(key);
    }

    void BindGraphicsPipeline::compile(vsg::Context& context)
    {
        vsg::BindGraphicsPipeline::compile(context);
        if (softPart && graphics->compilesSoftParts())
            softPart->compile(context);
    }

    void BindGraphicsPipeline::record(vsg::CommandBuffer& commandBuffer) const
    {
        if (transparentVariant && vsgUtil::TransparentRecording::active())
            transparentVariant->record(commandBuffer);
        else if (softPart && vsgUtil::SoftPartRecording::active())
            softPart->record(commandBuffer);
        else
            vsg::BindGraphicsPipeline::record(commandBuffer);
    }
}
