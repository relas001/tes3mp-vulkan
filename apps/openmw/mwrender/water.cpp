#include "water.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

#include <vsg/commands/Draw.h>
#include <vsg/io/Options.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/StateSwitch.h>
#include <vsg/utils/SharedObjects.h>

#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/fallback/fallback.hpp>
#include <components/pipeline/bindings.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/material.hpp>
#include <components/pipeline/sets.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/share.hpp>

#include "ripples.hpp"

namespace MWRender
{
    namespace
    {
        // Returns 0 if the format isn't known
        float getMaxSlope(const vsg::Data& normalMap)
        {
            const auto* pixels = normalMap.cast<vsg::ubvec4Array2D>();
            if (!pixels)
                return 0.f;
            float result = 0.f;
            for (const vsg::ubvec4& pixel : *pixels)
            {
                const vsg::vec3 normal = vsg::vec3(pixel.r, pixel.g, pixel.b) * (2.f / 255.f) - vsg::vec3(1.f, 1.f, 1.f);
                if (normal.z <= 0.f)
                    return 0.f;
                result = std::max(result, vsg::length(vsg::vec2(normal.x, normal.y)) / normal.z);
            }
            return result;
        }
    }

    Water::Water(Resource::ResourceSystem* resourceSystem, float maxAnisotropy)
    {
        mTransform = new Anim::Transform;
        mNode = mTransform;

        mVariants = vsg::Switch::create();
        auto simple = createSimpleWater(resourceSystem);
        mVariants->addChild(false, simple ? simple : vsg::Node::create());
        auto shader = createShaderWater(resourceSystem, maxAnisotropy).cast<vsg::Switch>();
        for (auto& child : shader->children)
            mVariants->addChild(false, child.node);
        mTransform->addChild(mVariants);
        mRipples = std::make_unique<Ripples>(resourceSystem);
        mTransform->addChild(mRipples->node());
        setShaderEnabled(Settings::Manager::getBool("shader", "Water"), Settings::Manager::getBool("refraction", "Water"));
    }

    void Water::setShaderEnabled(bool shader, bool refraction)
    {
        mShaderEnabled = shader;
        mVariants->children[0].mask = shader ? vsg::MASK_OFF : vsg::MASK_ALL;
        mVariants->children[1].mask = shader && !refraction ? vsg::MASK_ALL : vsg::MASK_OFF;
        mVariants->children[2].mask = shader && refraction ? vsg::MASK_ALL : vsg::MASK_OFF;
    }

    void Water::addVisibilityTest(vsg::ref_ptr<vsg::Node> test)
    {
        mTransform->children.insert(mTransform->children.begin(), test);
    }

    float Water::getMaxDistortion(float rainIntensity) const
    {
        // The same numbers as in water/main.frag
        constexpr float strength = 0.1f;
        if (mMaxSlope <= 0.f || rainIntensity > 0.01f)
            return strength;
        // The shader adds up normals of the texture, so the sum can't be steeper than the steepest one. The margin is
        // for the precision of the texture filter.
        const float bump = 0.5f + (2.5f - 0.5f) * std::max(0.f, rainIntensity);
        const float slope = bump * mMaxSlope * 1.05f;
        return strength * slope / std::sqrt(1.f + slope * slope);
    }

    float Water::getHeight() const
    {
        return mTransform->translation.z;
    }

    vsg::ref_ptr<vsg::Node> Water::createShaderWater(Resource::ResourceSystem* resourceSystem, float maxAnisotropy)
    {
        // As in 0.47, the normal map always has trilinear filtering and up to 16x anisotropy, whatever the texture
        // settings are
        auto image = vsgUtil::readImage("water_nm.png", resourceSystem->textureOptions);
        // The build puts this file into the VFS. Without it we get a 1x1 dummy and the water is flat.
        if (image->width() <= 1 && image->height() <= 1)
            Log(Debug::Error) << "Error: textures/water_nm.png not found, shader water has no waves";
        mMaxSlope = getMaxSlope(*image);
        auto sampler = vsg::Sampler::create();
        sampler->minFilter = sampler->magFilter = VK_FILTER_LINEAR;
        sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler->addressModeU = sampler->addressModeV = sampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler->maxLod = VK_LOD_CLAMP_NONE;
        if (maxAnisotropy > 1.f)
        {
            sampler->anisotropyEnable = VK_TRUE;
            sampler->maxAnisotropy = std::min(16.f, maxAnisotropy);
        }
        auto bumpMap = vsg::DescriptorImage::create(sampler, image, Pipeline::Descriptors::BUMP_UNIT);
        // VSG only generates mipmaps if the number of levels is not set, but for a PNG it's already 1
        bumpMap->imageInfoList[0]->computeNumMipMapLevels();

        // Without refraction the water is transparent and doesn't write depth, as in 0.47
        auto variants = vsg::Switch::create();
        for (bool refraction : { false, true })
        {
            Pipeline::Options pipelineOptions{ .shader = { "water", { Pipeline::modes({ Pipeline::Mode::BUMP_MAP }) }},
                .primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                .depthWrite = refraction,
                .blend = !refraction,
                .cullMode = VK_CULL_MODE_NONE };

            auto pipeline = resourceSystem->builder->graphics->getOrCreate(pipelineOptions);
            auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline->layout,
                Pipeline::TEXTURE_SET, vsg::Descriptors{ bumpMap });

            auto sg = vsg::StateGroup::create();
            sg->stateCommands = { pipeline, bds };
            sg->children = { vsg::Draw::create(4, 1, 0, 0) };
            variants->addChild(false, sg);
        }
        return variants;
    }

    Water::~Water() {}

    // Port of Water::createSimpleWaterStateSet from 0.47
    vsg::ref_ptr<vsg::Node> Water::createSimpleWater(Resource::ResourceSystem* resourceSystem)
    {
        Pipeline::Options pipelineOptions{
            .shader = { "water", { Pipeline::modes({ Pipeline::Mode::DIFFUSE_MAP, Pipeline::Mode::MATERIAL }) } },
            .primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
            .depthWrite = false,
            .blend = true,
            .cullMode = VK_CULL_MODE_NONE };

        auto pipeline = resourceSystem->builder->graphics->getOrCreate(pipelineOptions);
        auto layout = pipeline->pipeline->layout;

        mMaterial = std::make_unique<Pipeline::Material>();
        mMaterial->setAlpha(Fallback::Map::getFloat("Water_World_Alpha"));

        // OpenMW 0.47 doesn't apply the filter settings to these textures
        auto sampler = resourceSystem->builder->createSampler();
        sampler->minFilter = sampler->magFilter = VK_FILTER_LINEAR;
        sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler->maxLod = VK_LOD_CLAMP_NONE;
        sampler->anisotropyEnable = VK_FALSE;
        sampler->maxAnisotropy = 1.f;
        vsgUtil::share_if(resourceSystem->textureOptions->sharedObjects, sampler);

        mFrames = vsg::StateSwitch::create();
        const int frameCount = std::clamp(Fallback::Map::getInt("Water_SurfaceFrameCount"), 0, 320);
        const std::string& texture = Fallback::Map::getString("Water_SurfaceTexture");
        for (int i = 0; i < frameCount; ++i)
        {
            std::ostringstream texname;
            texname << "textures/water/" << texture << std::setw(2) << std::setfill('0') << i << ".dds";
            auto image = vsgUtil::readImage(texname.str(), resourceSystem->textureOptions);
            if (!image)
                continue;
            auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, Pipeline::TEXTURE_SET,
                vsg::Descriptors{ vsg::DescriptorImage::create(sampler, image, Pipeline::Descriptors::DIFFUSE_UNIT),
                    mMaterial->descriptor() });
            mFrames->slot = bds->slot;
            mFrames->children.push_back({ mFrames->children.empty() ? vsg::MASK_ALL : vsg::MASK_OFF, bds });
        }
        mFps = Fallback::Map::getFloat("Water_SurfaceFPS");
        if (mFrames->children.empty())
            return {};

        auto sg = vsg::StateGroup::create();
        sg->stateCommands = { pipeline, mFrames };
        sg->children = { vsg::Draw::create(4, 1, 0, 0) };
        return sg;
    }

    void Water::update(float dt, float time)
    {
        mRipples->update(time);
        if (!mFrames || mFrames->children.empty() || mFps <= 0.f)
            return;
        mTime += dt;
        const size_t frame = static_cast<size_t>(mTime * mFps) % mFrames->children.size();
        for (size_t i = 0; i < mFrames->children.size(); ++i)
            mFrames->children[i].mask = (i == frame) ? vsg::MASK_ALL : vsg::MASK_OFF;
    }

    void Water::setHeight(float h)
    {
        mTransform->translation.z = h;
    }

    bool Water::isUnderwater(const vsg::vec3& pos) const
    {
        return pos.z < mTransform->translation.z;
    }

    void Water::publish()
    {
        mRipples->publish();
    }

    void Water::addEmitter(const MWWorld::ConstPtr& ptr)
    {
        mRipples->addEmitter(ptr);
    }

    void Water::removeEmitter(const MWWorld::ConstPtr& ptr)
    {
        mRipples->removeEmitter(ptr);
    }

    void Water::updateEmitterPtr(const MWWorld::ConstPtr& old, const MWWorld::ConstPtr& ptr)
    {
        mRipples->updateEmitterPtr(old, ptr);
    }

    void Water::removeCell(const MWWorld::CellStore* store)
    {
        mRipples->removeCell(store);
    }

    void Water::emitRipple(const osg::Vec3f& pos)
    {
        if (std::abs(pos.z() - getHeight()) < 20.f)
            mRipples->emit(pos);
    }

    void Water::clearRipples()
    {
        mRipples->clear();
    }
}
