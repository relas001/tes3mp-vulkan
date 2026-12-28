#include "groundcover.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include <osg/Quat>

#include <vsg/maths/transform.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/VertexIndexDraw.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/StateSwitch.h>
#include <vsg/threading/OperationThreads.h>

#include <components/debug/debuglog.hpp>
#include <components/esm/loadcell.hpp>
#include <components/esm/loadstat.hpp>
#include <components/misc/constants.hpp>
#include <components/misc/stringops.hpp>
#include <components/pipeline/bindings.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/sets.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/distancelod.hpp>
#include <components/vsgutil/operation.hpp>

#include "../mwworld/esmstore.hpp"

#include "mask.hpp"

namespace MWRender
{
    struct Groundcover::Mesh
    {
        vsg::ref_ptr<vsg::BindGraphicsPipeline> pipeline;
        vsg::Descriptors textures;
        vsg::BufferInfoList arrays;
        vsg::ref_ptr<vsg::BufferInfo> indices;
        uint32_t indexCount = 0;
        float radius = 0.f; // around the origin of the model
    };

    namespace
    {
        constexpr double sCell = Constants::CellSizeInUnits;
        // Room for the wind and the feet of the player
        constexpr double sDisplacement = 70.0;
        // Cells whose references are remembered
        constexpr size_t sCachedCells = 32;

        // Finds the meshes of a model
        class MeshCollector : public vsg::ConstVisitor
        {
        public:
            struct Part
            {
                const Pipeline::Options* options = nullptr;
                const vsg::DescriptorSet* textures = nullptr;
                const vsg::VertexIndexDraw* draw = nullptr;
                vsg::dmat4 matrix;
            };
            std::vector<Part> parts;

            void apply(const vsg::Node& node) override { node.traverse(*this); }
            void apply(const vsg::Transform& transform) override
            {
                const vsg::dmat4 matrix = mMatrix;
                mMatrix = transform.transform(matrix);
                transform.traverse(*this);
                mMatrix = matrix;
            }
            void apply(const vsg::Group& group) override
            {
                const auto* lod = dynamic_cast<const vsgUtil::DistanceLOD*>(&group);
                if (lod && !lod->children.empty())
                    lod->children.front()->accept(*this);
                else
                    group.traverse(*this);
            }
            void apply(const vsg::StateGroup& stateGroup) override
            {
                const Part state = mState;
                for (const auto& command : stateGroup.stateCommands)
                {
                    const vsg::StateCommand* active = command.get();
                    if (const auto* alternatives = dynamic_cast<const vsg::StateSwitch*>(active))
                        active = alternatives->children.empty() ? nullptr : alternatives->children[0].stateCommand.get();
                    if (const auto* pipeline = dynamic_cast<const Pipeline::BindGraphicsPipeline*>(active))
                        mState.options = &pipeline->options;
                    else if (const auto* set = dynamic_cast<const vsg::BindDescriptorSet*>(active))
                    {
                        if (set->firstSet == Pipeline::TEXTURE_SET)
                            mState.textures = set->descriptorSet.get();
                    }
                }
                stateGroup.traverse(*this);
                mState = state;
            }
            void apply(const vsg::VertexIndexDraw& draw) override
            {
                mState.draw = &draw;
                mState.matrix = mMatrix;
                if (mState.options && mState.textures)
                    parts.push_back(mState);
            }

        private:
            Part mState;
            vsg::dmat4 mMatrix;
        };

        template <class Array>
        const Array* arrayAt(const vsg::VertexIndexDraw& draw, size_t index)
        {
            return index < draw.arrays.size() && draw.arrays[index] && draw.arrays[index]->data
                ? dynamic_cast<const Array*>(draw.arrays[index]->data.get())
                : nullptr;
        }

        double chunkSize()
        {
            // At least one chunk per cell
            const float size = Settings::Manager::getFloat("min chunk size", "Groundcover");
            const int perCell = std::clamp(static_cast<int>(std::lround(1.f / std::max(size, 0.125f))), 1, 8);
            return sCell / perCell;
        }

        int floorDiv(int value, int divisor)
        {
            return static_cast<int>(std::floor(double(value) / divisor));
        }
    }

    Groundcover::Groundcover(Resource::ResourceSystem* resourceSystem, const MWAnim::Context& context,
        vsg::ref_ptr<vsg::OperationThreads> threads, const MWWorld::ESMStore& store, ToUTF8::FromType encoding)
        : mResourceSystem(resourceSystem)
        , mContext(context)
        , mThreads(threads)
        , mDistance(std::max(0.f, Settings::Manager::getFloat("rendering distance", "Groundcover")))
        , mChunkSize(chunkSize())
        , mDensity(std::clamp(Settings::Manager::getFloat("density", "Groundcover"), 0.f, 1.f))
    {
        mNode = vsg::Group::create();
        mContext.compileContext = context.compileContext->clone(Mask_Groundcover);

        std::map<std::string, std::string> models;
        for (const ESM::Static& record : store.get<ESM::Static>())
        {
            if (!record.mModel.empty())
                models[Misc::StringUtils::lowerCase(record.mId)] = "meshes\\" + record.mModel;
        }
        mReader = std::make_unique<ObjectReader>(models, encoding, ObjectReader::Files::Groundcover);

        const auto& cells = store.get<ESM::Cell>();
        for (auto it = cells.extBegin(); it != cells.extEnd(); ++it)
            mCells[{ it->getGridX(), it->getGridY() }] = *it;
    }

    Groundcover::~Groundcover()
    {
        std::unique_lock lock(mMutex);
        mQuit = true;
        mDone.wait(lock, [this] { return mPending == 0; });
    }

    // From the camera to the nearest point of the chunk
    double Groundcover::distance(const Key& key, const vsg::dvec3& eye) const
    {
        const double x = key.first * mChunkSize, y = key.second * mChunkSize;
        return std::hypot(eye.x - std::clamp(eye.x, x, x + mChunkSize), eye.y - std::clamp(eye.y, y, y + mChunkSize));
    }

    void Groundcover::request(const vsg::dvec3& eye)
    {
        // Build the next row of chunks before it can be seen
        const double range = mDistance + mChunkSize * 0.5;
        std::vector<std::pair<double, Key>> missing;
        for (int x = static_cast<int>(std::floor((eye.x - range) / mChunkSize)); x * mChunkSize <= eye.x + range; ++x)
        {
            for (int y = static_cast<int>(std::floor((eye.y - range) / mChunkSize)); y * mChunkSize <= eye.y + range; ++y)
            {
                const Key key(x, y);
                const double d = distance(key, eye);
                if (d <= range && mChunks.try_emplace(key).second)
                    missing.emplace_back(d, key);
            }
        }
        if (missing.empty())
            return;
        std::sort(missing.begin(), missing.end());
        {
            std::lock_guard lock(mMutex);
            mPending += missing.size();
        }
        for (const auto& [d, key] : missing)
            mThreads->add(vsg::ref_ptr{ new vsgUtil::OperationFunc([this, key = key] { build(key); }) });
    }

    void Groundcover::collectBuilt()
    {
        std::vector<std::pair<Key, vsg::ref_ptr<vsg::Node>>> built;
        {
            std::lock_guard lock(mMutex);
            built.swap(mBuilt);
        }
        for (auto& [key, node] : built)
        {
            Chunk& chunk = mChunks[key];
            chunk.node = node;
            chunk.built = true;
        }
    }

    void Groundcover::update(const vsg::dvec3& eye, bool exterior)
    {
        auto& children = static_cast<vsg::Group&>(*mNode).children;
        collectBuilt();
        if (exterior)
            request(eye);
        bool changed = false;
        for (auto it = mChunks.begin(); it != mChunks.end();)
        {
            Chunk& chunk = it->second;
            const double d = distance(it->first, eye);
            const bool show = exterior && chunk.node && d < mDistance;
            changed = changed || show != chunk.shown;
            chunk.shown = show;
            if (chunk.built && d > mDistance + mChunkSize * 2.0)
            {
                if (chunk.node)
                    mContext.compileContext->detach(chunk.node);
                it = mChunks.erase(it);
            }
            else
                ++it;
        }
        if (!changed)
            return;
        children.clear();
        for (const auto& [key, chunk] : mChunks)
        {
            if (chunk.shown)
                children.push_back(chunk.node);
        }
    }

    void Groundcover::load(const vsg::dvec3& eye)
    {
        request(eye);
        std::unique_lock lock(mMutex);
        mDone.wait(lock, [this] { return mPending == 0; });
    }

    void Groundcover::build(const Key& key)
    {
        vsg::ref_ptr<vsg::Node> node;
        bool quit = false;
        {
            std::lock_guard lock(mMutex);
            quit = mQuit;
        }
        if (!quit)
        {
            try
            {
                node = createChunk(key);
                if (node && !mContext.compileContext->compile(node))
                    node = {};
            }
            catch (const std::exception& e)
            {
                node = {};
                Log(Debug::Error) << "Error: failed to create groundcover: " << e.what();
            }
        }
        std::lock_guard lock(mMutex);
        mBuilt.emplace_back(key, node);
        --mPending;
        mDone.notify_all();
    }

    const std::vector<ObjectRef>& Groundcover::cellRefs(const Key& cell)
    {
        auto found = mRefs.find(cell);
        if (found != mRefs.end())
            return found->second;
        if (mRefs.size() >= sCachedCells)
            mRefs.clear();
        std::vector<ObjectRef>& refs = mRefs[cell];
        auto record = mCells.find(cell);
        if (record == mCells.end())
            return refs;
        mReader->read(record->second, refs);
        if (mDensity < 1.f)
        {
            float counter = 0.f;
            refs.erase(std::remove_if(refs.begin(), refs.end(),
                           [&](const ObjectRef&) {
                               counter += mDensity;
                               if (counter < 1.f)
                                   return true;
                               counter -= 1.f;
                               return false;
                           }),
                refs.end());
        }
        return refs;
    }

    // Materials, blending and the alpha settings of the models are ignored, as in 0.47: MGE does the same, so the mods
    // don't care about them.
    const std::vector<Groundcover::Mesh>& Groundcover::meshes(uint32_t model)
    {
        auto [it, inserted] = mMeshes.try_emplace(model);
        if (!inserted)
            return it->second;
        const auto node = mContext.readNode(mReader->modelPath(model));
        if (!node)
            return it->second;
        MeshCollector collector;
        node->accept(collector);
        for (const MeshCollector::Part& part : collector.parts)
        {
            const Pipeline::Options& source = *part.options;
            // The arrays are in the order of the modes
            const bool hasNormals = source.shader.hasMode(Pipeline::Mode::NORMAL);
            const auto* vertices = arrayAt<vsg::vec3Array>(*part.draw, 0);
            const auto* normals = hasNormals ? arrayAt<vsg::vec3Array>(*part.draw, 1) : nullptr;
            uint32_t uvSet = 0;
            if (auto found = source.nonStandardUvSets.find(Pipeline::Descriptors::DIFFUSE_UNIT);
                found != source.nonStandardUvSets.end())
                uvSet = found->second;
            const auto* texCoords = arrayAt<vsg::vec2Array>(
                *part.draw, 1 + hasNormals + source.shader.hasMode(Pipeline::Mode::COLOR) + uvSet);
            if (source.shader.hasMode(Pipeline::Mode::SKIN) || !vertices || !texCoords || !part.draw->indices)
                continue;

            Mesh mesh;
            Pipeline::Modes modes = Pipeline::modes({ Pipeline::Mode::VERTEX, Pipeline::Mode::NORMAL,
                Pipeline::Mode::TEXCOORD, Pipeline::Mode::DIFFUSE_MAP });
            for (const auto& descriptor : part.textures->descriptors)
            {
                if (descriptor->dstBinding == Pipeline::Descriptors::DIFFUSE_UNIT)
                    mesh.textures.insert(mesh.textures.begin(), descriptor);
                else if (descriptor->dstBinding == Pipeline::Descriptors::NORMAL_UNIT)
                {
                    mesh.textures.push_back(descriptor);
                    Pipeline::addMode(Pipeline::Mode::NORMAL_MAP, modes);
                }
            }
            if (mesh.textures.empty() || mesh.textures[0]->dstBinding != Pipeline::Descriptors::DIFFUSE_UNIT)
                continue;
            mesh.pipeline = mResourceSystem->builder->graphics->getOrCreate({ .shader = { "groundcover", modes },
                .numUvSets = 1,
                .primitiveTopology = source.primitiveTopology,
                .alphaTestMode = 6, // greater or equal
                .frontFace = source.frontFace,
                .cullMode = source.cullMode });

            const vsg::dmat4 inverse = vsg::inverse(part.matrix);
            auto newVertices = vsg::vec3Array::create(vertices->size());
            auto newNormals = vsg::vec3Array::create(vertices->size(), vsg::vec3(0.f, 0.f, 1.f));
            for (size_t i = 0; i < vertices->size(); ++i)
            {
                newVertices->at(i) = vsg::vec3(part.matrix * vsg::dvec3(vertices->at(i)));
                if (normals && i < normals->size())
                {
                    const vsg::dvec4 normal = vsg::dvec4(vsg::dvec3(normals->at(i)), 0.0) * inverse;
                    newNormals->at(i) = vsg::vec3(vsg::normalize(normal.xyz));
                }
                mesh.radius = std::max(mesh.radius, vsg::length(newVertices->at(i)));
            }
            for (vsg::ref_ptr<vsg::Data> data : { vsg::ref_ptr<vsg::Data>(newVertices), vsg::ref_ptr<vsg::Data>(newNormals),
                     vsg::ref_ptr<vsg::Data>(const_cast<vsg::vec2Array*>(texCoords)) })
                mesh.arrays.push_back(vsg::BufferInfo::create(data));
            mesh.indices = vsg::BufferInfo::create(part.draw->indices->data);
            mesh.indexCount = part.draw->indexCount;
            it->second.push_back(std::move(mesh));
        }
        return it->second;
    }

    vsg::ref_ptr<vsg::Node> Groundcover::createChunk(const Key& key)
    {
        const int perCell = static_cast<int>(std::lround(sCell / mChunkSize));
        const Key cell(floorDiv(key.first, perCell), floorDiv(key.second, perCell));
        const int chunkX = key.first - cell.first * perCell, chunkY = key.second - cell.second * perCell;

        std::map<uint32_t, std::vector<const ObjectRef*>> instances;
        double low = std::numeric_limits<double>::max(), high = std::numeric_limits<double>::lowest();
        for (const ObjectRef& ref : cellRefs(cell))
        {
            // References can stick out of their cell, those are in the chunks at the edge
            const auto index = [&](float position, int cellPosition) {
                return std::clamp(
                    static_cast<int>(std::floor((position - cellPosition * sCell) / mChunkSize)), 0, perCell - 1);
            };
            if (index(ref.position[0], cell.first) != chunkX || index(ref.position[1], cell.second) != chunkY)
                continue;
            instances[ref.model].push_back(&ref);
            low = std::min<double>(low, ref.position[2]);
            high = std::max<double>(high, ref.position[2]);
        }
        if (instances.empty())
            return {};

        // The positions are relative to the middle of the chunk, floats aren't precise enough for the whole world
        const vsg::dvec3 origin((key.first + 0.5) * mChunkSize, (key.second + 0.5) * mChunkSize, (low + high) * 0.5);
        auto transform = vsg::MatrixTransform::create(vsg::translate(origin));
        double radius = 0.0;
        for (const auto& [model, refs] : instances)
        {
            const std::vector<Mesh>& modelMeshes = meshes(model);
            if (modelMeshes.empty())
                continue;
            // Three rows of a matrix per instance
            auto data = vsg::vec4Array::create(refs.size() * 3);
            float scale = 0.f;
            double distance = 0.0;
            for (size_t i = 0; i < refs.size(); ++i)
            {
                const ObjectRef& ref = *refs[i];
                // The same order as for other objects
                const osg::Quat rotation = osg::Quat(ref.rotation[2], osg::Vec3(0, 0, -1))
                    * osg::Quat(ref.rotation[1], osg::Vec3(0, -1, 0)) * osg::Quat(ref.rotation[0], osg::Vec3(-1, 0, 0));
                const vsg::dvec3 position
                    = vsg::dvec3(ref.position[0], ref.position[1], ref.position[2]) - origin;
                const vsg::dmat4 matrix
                    = vsg::translate(position) * vsg::dmat4(vsg::rotate(toVsg(rotation))) * vsg::scale(double(ref.scale));
                for (int row = 0; row < 3; ++row)
                    data->at(i * 3 + row)
                        = vsg::vec4(matrix[0][row], matrix[1][row], matrix[2][row], matrix[3][row]);
                scale = std::max(scale, ref.scale);
                distance = std::max(distance, vsg::length(position));
            }
            auto buffer = vsg::DescriptorBuffer::create(
                data, Pipeline::Descriptors::PARTICLE_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            for (const Mesh& mesh : modelMeshes)
            {
                auto draw = vsg::VertexIndexDraw::create();
                draw->arrays = mesh.arrays;
                draw->indices = mesh.indices;
                draw->indexCount = mesh.indexCount;
                draw->instanceCount = static_cast<uint32_t>(refs.size());
                vsg::Descriptors descriptors = mesh.textures;
                descriptors.push_back(buffer);
                auto stateGroup = vsg::StateGroup::create();
                stateGroup->stateCommands = { mesh.pipeline,
                    vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, mesh.pipeline->pipeline->layout,
                        Pipeline::TEXTURE_SET, descriptors) };
                stateGroup->addChild(draw);
                transform->addChild(stateGroup);
                radius = std::max(radius, distance + mesh.radius * scale + sDisplacement);
            }
        }
        if (transform->children.empty())
            return {};
        return vsgUtil::ScopedCullNode::create(vsg::dsphere(origin, radius), transform.get());
    }
}
