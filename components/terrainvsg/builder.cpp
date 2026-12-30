#include "builder.hpp"

#include <algorithm>
#include <iostream>

#include <vsg/utils/SharedObjects.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/commands/DrawIndexed.h>
#include <vsg/commands/Commands.h>

#include <components/pipeline/sets.hpp>
#include <components/pipeline/terrain.hpp>
#include <components/render/occlusion.hpp>
#include <components/vsgutil/arraystate.hpp>
#include <components/vsgutil/bounds.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/arraytexture.hpp>
#include <components/vsgutil/normalmap.hpp>

#include "indexbuffer.hpp"

namespace Pipeline::Descriptors
{
    #include <files/shaders/terrain/bindings.glsl>
}
namespace Pipeline::Data
{
    using vsg::vec2;
    #include <files/shaders/terrain/data.glsl>
}
namespace TerrainVsg
{
    /*
     * Reproduces vertex shader for intersection testing on the CPU.
     */
    class HeightArrayState : public vsgUtil::ArrayState<HeightArrayState>
    {
        const vsg::floatArray2D* mHeights = nullptr;
    public:
        vsg::Object* parent{};
        float vertexScale = 0;
        vsg::vec2 origin;
        using vsg::ConstVisitor::apply;

        void apply(const vsg::BindDescriptorSet& bds) override
        {
            apply(*bds.descriptorSet);
        }
        void apply(const vsg::BindVertexBuffers&) override {}
        void apply(const vsg::DescriptorSet& ds) override
        {
            for (auto& descriptor : ds.descriptors)
            {
                if (descriptor->dstBinding == Pipeline::Descriptors::HEIGHTMAP_BINDING)
                {
                    descriptor->accept(*this);
                    break;
                }
            }
        }
        void apply(const vsg::DescriptorImage& di) override
        {
            di.imageInfoList[0]->imageView->image->data->accept(*this);
        }
        void apply(const vsg::floatArray2D& in_heights) override
        {
            mHeights = &in_heights;
        }
        vsg::ref_ptr<const vsg::vec3Array> vertexArray(uint32_t instance) override
        {
            if (!mHeights)
                return {};
            uint8_t lod = instance & 0xff;
            uint32_t shiftSize = (instance >> 8) & 0xff;
            float chunkScale = 1.f / (1 << shiftSize);
            vsg::ivec2 gridPos = vsg::ivec2((instance >> 16) & 0xff, (instance >> 24) & 0xff);
            vsg::vec2 chunkOffset = vsg::vec2(gridPos) * chunkScale;

            auto w = mHeights->width();
            auto h = mHeights->height();
            uint32_t increment = 1 << lod;
            auto chunkW = (w-1) * chunkScale/ increment + 1;
            auto chunkH = (h-1) * chunkScale/ increment + 1;
            vsg::ref_ptr<vsg::vec3Array> proxy (getOrCreateProxyVertices(parent, chunkW * chunkH));
            uint32_t x0 = (w-1) * chunkOffset.x;
            uint32_t y0 = (h-1) * chunkOffset.y;
            for (uint32_t x = 0; x < chunkW; ++x)
            {
                for (uint32_t y = 0; y < chunkH; ++y)
                {
                    auto srcX = x0 + x * increment;
                    auto srcY = y0 + y * increment;
                    proxy->at(x * chunkH + y) = {
                        srcX / float(w-1) * vertexScale + origin.x,
                        srcY / float(h-1) * vertexScale + origin.y,
                        mHeights->at(srcX, srcY) };
                }
            }
            return proxy;
        }
    };

    Builder::Builder(vsg::ref_ptr<const vsg::Options> in_imageOptions, vsg::ref_ptr<const vsg::Options> in_shaderOptions, vsg::ref_ptr<vsg::Sampler> in_samplerOptions)
        : mImageOptions(in_imageOptions)
        , mSamplerOptions(in_samplerOptions)
        , mShaderOptions(in_shaderOptions)
    {
        // Heights, normals and colours must not repeat, or there would be gaps between the cells
        mDataSampler = vsg::Sampler::create(*in_samplerOptions);
        mDataSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        mDataSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        mDataSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }

    Builder::~Builder() {}

    void Builder::pruneCache() const
    {
        dataCache.removeObjects([](const Builder::BatchData& d) -> bool {
            for (auto& sc : d.stateCommands)
            {
                if (sc->referenceCount() <= 1)
                    return true;
            }
            return false;
        });
    }

    void Builder::setStorage(Storage* in_storage, const vsgUtil::ArrayTextureLimits& limits)
    {
        mStorage = in_storage;

        const auto layers = mStorage->getLayers();
        auto layerData = vsg::Array<Pipeline::Data::Layer>::create(layers.size());
        // The images are only needed until they have been copied, so they must not stay in the cache
        auto imageOptions = vsg::Options::create(*mImageOptions);
        imageOptions->sharedObjects = nullptr;
        auto readLayer = [&](const std::string& path) {
            auto data = vsgUtil::readImage(path, imageOptions);
            vsgUtil::setName(*data, path);
            return data;
        };

        auto textureLimits = limits;
        if (std::any_of(layers.begin(), layers.end(), [](const LayerInfo& layer) { return !layer.normalMap.empty(); }))
            textureLimits.bytes /= 2;

        std::vector<vsgUtil::ArrayTextureImage> images;
        for (const LayerInfo& layer : layers)
            images.push_back({ readLayer(layer.diffuseMap), layer.specular });
        const auto diffuseMaps = vsgUtil::createArrayTextures(images, textureLimits);
        images.clear();

        Pipeline::TerrainOptions options;
        options.diffuseArrays = static_cast<uint32_t>(diffuseMaps.arrays.size());
        for (size_t i = 0; i < layers.size(); ++i)
        {
            const auto& slot = diffuseMaps.slots[i];
            layerData->at(i) = { .diffuseArray = slot.array,
                .diffuseLayer = slot.layer,
                .normalArray = -1,
                .parallax = layers[i].parallax,
                .specular = layers[i].specular };
            if (layers[i].specular || slot.array != 0 || static_cast<size_t>(slot.layer) != i)
                options.layerInfo = true;
        }

        std::vector<size_t> normalLayers;
        for (size_t i = 0; i < layers.size(); ++i)
        {
            if (layers[i].normalMap.empty())
                continue;
            auto normalMap = readLayer(layers[i].normalMap);
            if (!vsgUtil::plausibleNormalMap(*normalMap))
            {
                std::cerr << layers[i].normalMap << " is not a normal map, skipped" << std::endl;
                continue;
            }
            images.push_back({ normalMap, layers[i].parallax });
            normalLayers.push_back(i);
        }
        const auto normalMaps = vsgUtil::createArrayTextures(images, textureLimits);
        for (size_t i = 0; i < normalLayers.size(); ++i)
        {
            layerData->at(normalLayers[i]).normalArray = normalMaps.slots[i].array;
            layerData->at(normalLayers[i]).normalLayer = normalMaps.slots[i].layer;
        }
        options.normalArrays = static_cast<uint32_t>(normalMaps.arrays.size());
        if (options.normalArrays > 0)
            options.layerInfo = true;

        auto imageInfos = [this](const vsg::DataList& arrays) {
            vsg::ImageInfoList infos;
            for (const auto& data : arrays)
                infos.push_back(vsg::ImageInfo::create(mSamplerOptions, data));
            return infos;
        };
        mLayerDescriptors
            = { vsg::DescriptorImage::create(imageInfos(diffuseMaps.arrays), Pipeline::Descriptors::LAYER_BINDING) };

        if (options.layerInfo)
            mLayerDescriptors.push_back(vsg::DescriptorBuffer::create(
                layerData, Pipeline::Descriptors::LAYER_INFO_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER));
        if (options.normalArrays > 0)
            mLayerDescriptors.push_back(vsg::DescriptorImage::create(
                imageInfos(normalMaps.arrays), Pipeline::Descriptors::LAYER_NORMAL_BINDING));
        mPipeline = Pipeline::terrain(options, mShaderOptions);
    }

    Builder::BatchData Builder::create(const Key& key) const
    {
        const auto& bounds = key.first;
        auto lod = key.second;

        auto data = mStorage->getVertexData(lod, bounds);

        vsg::ref_ptr<vsg::Data> blendmap = mStorage->getBlendmap(bounds);

        auto layout = mPipeline->pipeline->layout;

        auto blendSampler = vsg::Sampler::create();
        // The blendmap has integers, they can't be filtered
        blendSampler->magFilter = VK_FILTER_NEAREST;
        blendSampler->minFilter = VK_FILTER_NEAREST;
        blendSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        blendSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        blendSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        blendSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (auto& sharedObjects = mImageOptions->sharedObjects)
            sharedObjects->share(blendSampler);
        auto blendDescriptor = vsg::DescriptorImage::create(blendSampler, blendmap, Pipeline::Descriptors::BLENDMAP_BINDING);

        auto heightsDescriptor = vsg::DescriptorImage::create(mDataSampler, data.heights, Pipeline::Descriptors::HEIGHTMAP_BINDING);
        auto normalsDescriptor = vsg::DescriptorImage::create(mDataSampler, data.normals, Pipeline::Descriptors::NORMALMAP_BINDING);
        auto colorDescriptor = vsg::DescriptorImage::create(mDataSampler, data.colors, Pipeline::Descriptors::COLORMAP_BINDING);

        auto batchData = vsg::Value<Pipeline::Data::Batch>::create(Pipeline::Data::Batch{
            .origin = bounds.min,
            .numVerts = static_cast<float>(mStorage->numVerts(bounds.size, lod)),
            .vertexScale = mStorage->cellWorldSize * bounds.size
        });
        auto batchDescriptor = vsg::DescriptorBuffer::create(batchData, Pipeline::Descriptors::BATCH_DATA_BINDING);

        vsg::Descriptors descriptors = { blendDescriptor, batchDescriptor, heightsDescriptor, normalsDescriptor, colorDescriptor };
        descriptors.insert(descriptors.end(), mLayerDescriptors.begin(), mLayerDescriptors.end());

        auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, Pipeline::TEXTURE_SET, descriptors);

        /*
         * Assigns grid of height ranges so we can quickly look up the bounds for a given chunk.
         */
        uint32_t gridSize = bounds.size/Bounds::minSize;
        auto ranges = vsg::vec2Array2D::create(gridSize, gridSize);
        {
            for (uint32_t gridX = 0; gridX < gridSize; ++gridX)
            {
                for (uint32_t gridY = 0; gridY < gridSize; ++gridY)
                {
                    float minH = std::numeric_limits<float>::max();
                    float maxH = -std::numeric_limits<float>::max();
                    uint32_t verts0 = mStorage->numVerts(bounds.size / gridSize, lod);
                    uint32_t startX = gridX * (verts0-1);
                    uint32_t startY = gridY * (verts0-1);
                    for (uint32_t x = startX; x < startX + verts0; ++x)
                    {
                        for (uint32_t y = startY; y < startY + verts0; ++y)
                        {
                            float h = data.heights->at(x, y);
                            maxH = std::max(maxH, h);
                            minH = std::min(minH, h);
                        }
                    }
                    ranges->at(gridX, gridY) = { minH, maxH };
                }
            }
        }

        return { vsg::StateCommands{ mPipeline, bds }, ranges };
    }

    Builder::Batch Builder::createBatch(const Bounds& bounds, uint8_t lod) const
    {
        auto batchData = getBatchData(bounds, lod);
        auto sg = vsg::StateGroup::create();
        sg->stateCommands = batchData.stateCommands;

        vsg::vec2 origin = bounds.min * mStorage->cellWorldSize;

        auto arrayState = HeightArrayState::create();
        arrayState->vertexScale = bounds.size * mStorage->cellWorldSize;
        arrayState->origin = origin;
        sg->prototypeArrayState = arrayState;
        arrayState->parent = sg.get();

        const vsg::dbox box = worldBox(bounds, heightRange(bounds, batchData, bounds));
        return { bounds, lod, batchData, vsgUtil::ScopedCullNode::create(vsgUtil::toSphere(box), sg), sg };
    }

    Builder::BatchData Builder::getBatchData(const Bounds& bounds, uint8_t lod) const
    {
        return dataCache.getOrCreate(std::make_pair(bounds, lod), *this);
    }

    vsg::ref_ptr<vsg::Node> Builder::createDraw(const Builder::Batch& batch, const Bounds& bounds, uint8_t lod, uint32_t lodFlags) const
    {
        uint32_t numVerts = mStorage->numVerts(bounds.size, lod);
        auto bindIndexBuffer = indexCache.getOrCreate(std::make_pair(numVerts, lodFlags), CreateIndexBuffer());
        uint32_t instance = static_cast<uint32_t>(lod - batch.lod);
        uint32_t shiftSize = ilog2(batch.bounds.size/bounds.size);
        instance |= shiftSize << 8;
        vsg::vec2 gridPos = (bounds.min - batch.bounds.min) / bounds.size;
        instance |= static_cast<uint32_t>(gridPos.x) << 16;
        instance |= static_cast<uint32_t>(gridPos.y) << 24;
        const uint32_t indexCount = static_cast<uint32_t>(bindIndexBuffer->indices->data->valueCount());
        auto draw = vsg::DrawIndexed::create(indexCount, 1, 0, 0, instance);
        auto commands = vsg::Commands::create();
        commands->children = { bindIndexBuffer, draw };
        auto group = Render::OcclusionGroup::create(vsgUtil::toSphere(worldBox(bounds, heightRange(batch, bounds))),
            worldBoxes(batch, bounds, numVerts - 1, lodFlags), indexCount);
        group->stateCommands = batch.data.stateCommands;
        group->children = { commands };
        return group;
    }

    std::vector<vsg::dbox> Builder::worldBoxes(
        const Batch& batch, const Bounds& bounds, uint32_t quads, uint32_t lodFlags) const
    {
        // Powers of two like everything here, so each triangle is inside of one box
        const uint32_t count = std::min({ 4u, quads, static_cast<uint32_t>(bounds.size / Bounds::minSize) });
        const float size = bounds.size / count;
        std::vector<Bounds> parts;
        std::vector<vsg::vec2> heights;
        for (uint32_t x = 0; x < count; ++x)
            for (uint32_t y = 0; y < count; ++y)
            {
                parts.push_back({ size, bounds.min + vsg::vec2(x, y) * size });
                heights.push_back(heightRange(batch, parts.back()));
            }

        // The triangles next to a neighbour with less detail are longer. They can belong to all boxes of that edge.
        const std::vector<vsg::vec2> own = heights;
        auto joinEdge = [&](CreateIndexBuffer::Direction direction, uint32_t first, uint32_t step) {
            if ((lodFlags >> (4 * direction) & 0xf) == 0)
                return;
            vsg::vec2 range = own[first];
            for (uint32_t i = 1; i < count; ++i)
                range = { std::min(range.x, own[first + i * step].x), std::max(range.y, own[first + i * step].y) };
            for (uint32_t i = 0; i < count; ++i)
            {
                vsg::vec2& height = heights[first + i * step];
                height = { std::min(height.x, range.x), std::max(height.y, range.y) };
            }
        };
        joinEdge(CreateIndexBuffer::North, count - 1, count);
        joinEdge(CreateIndexBuffer::East, (count - 1) * count, 1);
        joinEdge(CreateIndexBuffer::South, 0, count);
        joinEdge(CreateIndexBuffer::West, 0, 1);

        std::vector<vsg::dbox> boxes;
        for (size_t i = 0; i < parts.size(); ++i)
            boxes.push_back(worldBox(parts[i], heights[i]));
        return boxes;
    }

    vsg::vec2 Builder::heightRange(const Bounds& batchBounds, const Builder::BatchData& data, const Bounds& bounds)
    {
        vsg::vec2 heightRangeGridPos = (bounds.min - batchBounds.min) / Bounds::minSize;
        uint32_t heightRangeWidth = static_cast<uint32_t>(bounds.size / Bounds::minSize);
        float minH = std::numeric_limits<float>::max();
        float maxH = -std::numeric_limits<float>::max();
        for (uint32_t x = 0; x < heightRangeWidth; ++x)
        {
            for (uint32_t y = 0; y < heightRangeWidth; ++y)
            {
                uint32_t hx = x + heightRangeGridPos.x;
                uint32_t hy = y + heightRangeGridPos.y;
                hx = std::max(0u, std::min(hx, data.heightRanges->width()-1));
                hy = std::max(0u, std::min(hy, data.heightRanges->height()-1));
                const auto& range = data.heightRanges->at(hx, hy);
                minH = std::min(range.x, minH);
                maxH = std::max(range.y, maxH);
            }
        }
        return { minH, maxH };
    }

    vsg::dbox Builder::worldBox(const Bounds& bounds, const vsg::vec2& heights) const
    {
        const double cell = mStorage->cellWorldSize;
        const vsg::vec2 max = bounds.max();
        return { vsg::dvec3(bounds.min.x * cell, bounds.min.y * cell, heights.x),
            vsg::dvec3(max.x * cell, max.y * cell, heights.y) };
    }
}
