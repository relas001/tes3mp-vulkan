#include "rain.hpp"

#include <algorithm>
#include <cmath>

#include <vsg/nodes/StateGroup.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/utils/SharedObjects.h>

#include <components/pipeline/bindings.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/sets.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/setbin.hpp>
#include <components/vsgutil/share.hpp>

#include "bin.hpp"

namespace MWRender
{
    namespace
    {
        // As in 0.47, rain drops are more transparent than other precipitation
        constexpr float sAlpha = 0.6f;
        // In seconds
        constexpr float sLifetime = 1.f;
        constexpr float sMaxDrops = 100000.f;
    }

    Rain::Rain(const Pipeline::Builder& builder, vsg::ref_ptr<const vsg::Options> textureOptions)
        : mData(Pipeline::Descriptors::PARTICLE_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
    {
        Pipeline::Options pipelineOptions{ .shader = { "sky/rain", { Pipeline::modes({ Pipeline::Mode::DIFFUSE_MAP }) } },
            .primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
            .depthWrite = false,
            .blend = true,
            .cullMode = VK_CULL_MODE_NONE };
        auto pipeline = builder.graphics->getOrCreate(pipelineOptions);

        auto sampler = builder.createSampler();
        sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vsgUtil::share_if(textureOptions->sharedObjects, sampler);
        auto texture = vsg::DescriptorImage::create(sampler,
            vsgUtil::readImage("textures/tx_raindrop_01.dds", textureOptions), Pipeline::Descriptors::DIFFUSE_UNIT);

        mDraw = vsg::Draw::create(4, 0, 0, 0);
        auto stateGroup = vsg::StateGroup::create();
        stateGroup->stateCommands = { pipeline,
            vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline->layout,
                Pipeline::TEXTURE_SET, vsg::Descriptors{ texture, mData.descriptor() }) };
        stateGroup->children = { mDraw };

        mTransform = Anim::Transform::create();
        mTransform->children = { vsgUtil::createBinSetter(Bin_DepthSorted, stateGroup) };
        mNode = vsg::Switch::create();
        mNode->addChild(false, mTransform);
    }

    void Rain::start()
    {
        mRunning = true;
        mTime = 0.0;
    }

    void Rain::stop()
    {
        mRunning = false;
    }

    void Rain::update(float dt, const vsg::dvec3& cameraPos)
    {
        mTime += std::min(dt, 0.2f);
        mCameraPos = cameraPos;
        mTransform->translation = vsg::vec3(cameraPos);
    }

    void Rain::publish()
    {
        const vsg::vec3 box(
            mParameters.diameter, mParameters.diameter, (mParameters.minHeight + mParameters.maxHeight) / 2.f);
        const float drops = mParameters.entranceSpeed > 0.f
            ? std::clamp(mParameters.maxRaindrops / mParameters.entranceSpeed * 20.f * sLifetime, 0.f, sMaxDrops)
            : 0.f;
        const bool visible = mRunning && drops >= 1.f && box.x > 0.f && box.z > 0.f;
        mNode->setAllChildren(visible);
        if (!visible)
            return;

        const float angle = -std::atan(mParameters.windSpeed / 50.f);
        const double lifetimes = mTime / sLifetime;
        Data::RainData& data = mData.value();
        data.box = vsg::vec4(box, mAlpha * sAlpha);
        data.velocity = vsg::vec4(
            0.f, mParameters.speed * std::sin(angle), -mParameters.speed / std::cos(angle), sLifetime);
        for (int i = 0; i < 3; ++i)
            data.camera[i] = static_cast<float>(mCameraPos[i] - std::floor(mCameraPos[i] / box[i]) * box[i]);
        data.camera.w = std::floor(drops);
        data.time.x = static_cast<float>(std::floor(lifetimes));
        data.time.y = static_cast<float>(lifetimes - std::floor(lifetimes));
        mData.dirty();
        mDraw->instanceCount = static_cast<uint32_t>(drops);
    }
}
