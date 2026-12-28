#include "optimize.hpp"

#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <typeinfo>

#include <vsg/core/Array.h>
#include <vsg/core/Auxiliary.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/nodes/VertexIndexDraw.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/InputAssemblyState.h>

#include <components/animation/transform.hpp>
#include <components/pipeline/mode.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/distancelod.hpp>
#include <components/vsgutil/id.hpp>
#include <components/vsgutil/name.hpp>

namespace
{
    // Nodes that are looked up by name, from the CanOptimizeCallback in resource/scenemanager.cpp
    const std::string_view sReservedNames[] = { "Head", "Neck", "Chest", "Groin", "Right Hand", "Left Hand",
        "Right Wrist", "Left Wrist", "Shield Bone", "Right Forearm", "Left Forearm", "Right Upper Arm",
        "Left Upper Arm", "Right Foot", "Left Foot", "Right Ankle", "Left Ankle", "Right Knee", "Left Knee",
        "Right Upper Leg", "Left Upper Leg", "Right Clavicle", "Left Clavicle", "Weapon Bone", "Tail", "Bip01",
        "Root Bone", "BoneOffset", "AttachLight", "Arrow", "Camera" };

    bool startsWith(std::string_view name, std::string_view prefix)
    {
        if (name.size() < prefix.size())
            return false;
        for (size_t i = 0; i < prefix.size(); ++i)
        {
            if (std::tolower(static_cast<unsigned char>(name[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
                return false;
        }
        return true;
    }

    // Checks the start of the name, also after "Tri "
    bool isReservedName(std::string_view name)
    {
        if (name.empty())
            return false;
        for (int pass = 0; pass < 2; ++pass)
        {
            for (auto reserved : sReservedNames)
            {
                if (startsWith(name, reserved))
                    return true;
            }
            if (!startsWith(name, "Tri "))
                break;
            name.remove_prefix(4);
        }
        return false;
    }

    // Something other than the name and the record index, like text keys
    bool hasExtraAuxiliary(const vsg::Object& object)
    {
        auto auxiliary = object.getAuxiliary();
        if (!auxiliary)
            return false;
        for (const auto& entry : auxiliary->userObjects)
        {
            if (entry.first != vsgUtil::sNameKey && entry.first != vsgUtil::ID::sAttachKey)
                return true;
        }
        return false;
    }

    bool canRemove(const vsg::Node& node)
    {
        return !isReservedName(vsgUtil::getName(node)) && !hasExtraAuxiliary(node);
    }

    bool isIdentity(const vsg::dmat4& m)
    {
        const vsg::dmat4 identity;
        for (int c = 0; c < 4; ++c)
        {
            for (int r = 0; r < 4; ++r)
            {
                if (m[c][r] != identity[c][r])
                    return false;
            }
        }
        return true;
    }

    const int sNormalId = static_cast<int>(Pipeline::Mode::NORMAL);

    int arrayId(const vsg::Data& data)
    {
        auto id = vsgUtil::ID::get(data);
        return id ? id->id : -1;
    }

    // Returns null if the arrays can't simply be taken over
    vsg::VertexIndexDraw* drawOf(const vsg::StateGroup& stateGroup)
    {
        if (stateGroup.children.size() != 1)
            return nullptr;
        auto draw = stateGroup.children[0].cast<vsg::VertexIndexDraw>();
        if (!draw || draw->instanceCount != 1 || draw->firstIndex != 0 || draw->vertexOffset != 0
            || draw->firstInstance != 0 || draw->arrays.empty() || !draw->indices || !draw->indices->data)
            return nullptr;
        for (const auto& info : draw->arrays)
        {
            if (!info || !info->data)
                return nullptr;
        }
        return draw.get();
    }

    VkPrimitiveTopology topology(const vsg::StateGroup& stateGroup)
    {
        for (const auto& command : stateGroup.stateCommands)
        {
            auto bind = command.cast<vsg::BindGraphicsPipeline>();
            if (!bind || !bind->pipeline)
                continue;
            for (const auto& state : bind->pipeline->pipelineStates)
            {
                if (auto inputAssembly = state.cast<vsg::InputAssemblyState>())
                    return inputAssembly->topology;
            }
        }
        return VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }

    // Applies the transform to the vertices and normals. Creates new arrays, because the old ones may be shared.
    // Returns false if the geometry has another format, the transform is still needed then.
    bool bake(vsg::StateGroup& stateGroup, const vsg::dmat4& m)
    {
        auto draw = drawOf(stateGroup);
        if (!draw)
            return false;
        vsg::DataList arrays;
        for (const auto& info : draw->arrays)
            arrays.push_back(info->data);
        auto positions = arrays[0].cast<vsg::vec3Array>();
        if (!positions || arrayId(*positions) != -1)
            return false;
        for (const auto& array : arrays)
        {
            if (arrayId(*array) == sNormalId && !array.cast<vsg::vec3Array>())
                return false;
        }

        auto bakedPositions = vsg::vec3Array::create(positions->size());
        for (size_t i = 0; i < positions->size(); ++i)
        {
            const vsg::dvec3 p((*positions)[i]);
            (*bakedPositions)[i] = vsg::vec3(m[0][0] * p.x + m[1][0] * p.y + m[2][0] * p.z + m[3][0],
                m[0][1] * p.x + m[1][1] * p.y + m[2][1] * p.z + m[3][1],
                m[0][2] * p.x + m[1][2] * p.y + m[2][2] * p.z + m[3][2]);
        }
        arrays[0] = bakedPositions;

        const vsg::dmat4 inverse = vsg::inverse(m);
        for (auto& array : arrays)
        {
            if (arrayId(*array) != sNormalId)
                continue;
            const auto& normals = static_cast<const vsg::vec3Array&>(*array);
            auto bakedNormals = vsg::vec3Array::create(normals.size());
            for (size_t i = 0; i < normals.size(); ++i)
            {
                const vsg::dvec3 n(normals[i]);
                // multiplies with the transposed inverse
                vsg::dvec3 baked(inverse[0][0] * n.x + inverse[0][1] * n.y + inverse[0][2] * n.z,
                    inverse[1][0] * n.x + inverse[1][1] * n.y + inverse[1][2] * n.z,
                    inverse[2][0] * n.x + inverse[2][1] * n.y + inverse[2][2] * n.z);
                const double length = vsg::length(baked);
                if (length > 0.0)
                    baked /= length;
                (*bakedNormals)[i] = vsg::vec3(baked);
            }
            vsgUtil::setID(*bakedNormals, sNormalId);
            array = bakedNormals;
        }
        draw->assignArrays(arrays);
        return true;
    }

    bool knownArrayType(const vsg::Data& data)
    {
        const auto& type = typeid(data);
        return type == typeid(vsg::vec2Array) || type == typeid(vsg::vec3Array) || type == typeid(vsg::vec4Array);
    }

    vsg::ref_ptr<vsg::Data> createLike(const vsg::Data& data, uint32_t count)
    {
        if (typeid(data) == typeid(vsg::vec2Array))
            return vsg::vec2Array::create(count);
        if (typeid(data) == typeid(vsg::vec3Array))
            return vsg::vec3Array::create(count);
        if (typeid(data) == typeid(vsg::vec4Array))
            return vsg::vec4Array::create(count);
        return {};
    }

    template <class ArrayType>
    void copyInto(const vsg::Data& from, vsg::Data& to, uint32_t offset)
    {
        const auto& source = static_cast<const ArrayType&>(from);
        auto& target = static_cast<ArrayType&>(to);
        for (size_t i = 0; i < source.size(); ++i)
            target[offset + i] = source[i];
    }

    void append(const vsg::Data& from, vsg::Data& to, uint32_t offset)
    {
        if (typeid(from) == typeid(vsg::vec2Array))
            copyInto<vsg::vec2Array>(from, to, offset);
        else if (typeid(from) == typeid(vsg::vec3Array))
            copyInto<vsg::vec3Array>(from, to, offset);
        else
            copyInto<vsg::vec4Array>(from, to, offset);
    }

    uint32_t indexAt(const vsg::Data& indices, uint32_t i)
    {
        if (typeid(indices) == typeid(vsg::ushortArray))
            return static_cast<const vsg::ushortArray&>(indices)[i];
        return static_cast<const vsg::uintArray&>(indices)[i];
    }

    bool mergeable(const vsg::Node& node)
    {
        if (typeid(node) != typeid(vsg::StateGroup))
            return false;
        const auto& stateGroup = static_cast<const vsg::StateGroup&>(node);
        auto draw = drawOf(stateGroup);
        if (!draw || topology(stateGroup) != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            return false;
        const auto& indices = *draw->indices->data;
        if ((typeid(indices) != typeid(vsg::ushortArray) && typeid(indices) != typeid(vsg::uintArray))
            || draw->indexCount > indices.valueCount())
            return false;
        const uint32_t vertexCount = draw->arrays[0]->data->valueCount();
        for (const auto& info : draw->arrays)
        {
            if (!knownArrayType(*info->data) || info->data->valueCount() != vertexCount)
                return false;
        }
        return true;
    }

    bool sameLayout(const vsg::StateGroup& a, const vsg::StateGroup& b)
    {
        if (a.stateCommands != b.stateCommands)
            return false;
        auto drawA = drawOf(a);
        auto drawB = drawOf(b);
        if (drawA->arrays.size() != drawB->arrays.size())
            return false;
        for (size_t i = 0; i < drawA->arrays.size(); ++i)
        {
            const auto& dataA = *drawA->arrays[i]->data;
            const auto& dataB = *drawB->arrays[i]->data;
            if (typeid(dataA) != typeid(dataB) || arrayId(dataA) != arrayId(dataB))
                return false;
        }
        return true;
    }

    vsg::ref_ptr<vsg::Node> mergeRun(const vsg::Group::Children& nodes, size_t begin, size_t end)
    {
        const auto& first = static_cast<const vsg::StateGroup&>(*nodes[begin]);
        const auto firstDraw = drawOf(first);
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        for (size_t k = begin; k < end; ++k)
        {
            auto draw = drawOf(static_cast<const vsg::StateGroup&>(*nodes[k]));
            vertexCount += draw->arrays[0]->data->valueCount();
            indexCount += draw->indexCount;
        }

        vsg::DataList arrays;
        for (size_t a = 0; a < firstDraw->arrays.size(); ++a)
        {
            const auto& prototype = *firstDraw->arrays[a]->data;
            auto merged = createLike(prototype, vertexCount);
            if (const int id = arrayId(prototype); id != -1)
                vsgUtil::setID(*merged, id);
            uint32_t offset = 0;
            for (size_t k = begin; k < end; ++k)
            {
                const auto& source = *drawOf(static_cast<const vsg::StateGroup&>(*nodes[k]))->arrays[a]->data;
                append(source, *merged, offset);
                offset += source.valueCount();
            }
            arrays.push_back(merged);
        }

        vsg::ref_ptr<vsg::Data> indices;
        vsg::ref_ptr<vsg::ushortArray> shortIndices;
        vsg::ref_ptr<vsg::uintArray> longIndices;
        if (vertexCount > 0xffff)
        {
            longIndices = vsg::uintArray::create(indexCount);
            indices = longIndices;
        }
        else
        {
            shortIndices = vsg::ushortArray::create(indexCount);
            indices = shortIndices;
        }
        uint32_t base = 0;
        uint32_t at = 0;
        for (size_t k = begin; k < end; ++k)
        {
            auto draw = drawOf(static_cast<const vsg::StateGroup&>(*nodes[k]));
            const auto& source = *draw->indices->data;
            for (uint32_t i = 0; i < draw->indexCount; ++i, ++at)
            {
                const uint32_t index = indexAt(source, i) + base;
                if (longIndices)
                    (*longIndices)[at] = index;
                else
                    (*shortIndices)[at] = static_cast<uint16_t>(index);
            }
            base += draw->arrays[0]->data->valueCount();
        }

        auto draw = vsg::VertexIndexDraw::create();
        draw->assignArrays(arrays);
        draw->assignIndices(indices);
        draw->indexCount = indexCount;
        draw->instanceCount = 1;
        auto stateGroup = vsg::StateGroup::create();
        stateGroup->stateCommands = first.stateCommands;
        stateGroup->children = { draw };
        return stateGroup;
    }

    // Only merges neighbours, so the order in which things are drawn stays the same
    void merge(vsg::Group::Children& nodes)
    {
        vsg::Group::Children result;
        result.reserve(nodes.size());
        for (size_t i = 0; i < nodes.size();)
        {
            size_t j = i + 1;
            if (mergeable(*nodes[i]))
            {
                const auto& first = static_cast<const vsg::StateGroup&>(*nodes[i]);
                while (j < nodes.size() && mergeable(*nodes[j])
                    && sameLayout(first, static_cast<const vsg::StateGroup&>(*nodes[j])))
                    ++j;
            }
            result.push_back(j - i > 1 ? mergeRun(nodes, i, j) : nodes[i]);
            i = j;
        }
        nodes = std::move(result);
    }

    // For nodes that can't be baked
    vsg::ref_ptr<vsg::Node> wrap(const vsg::ref_ptr<vsg::Node>& node, const vsg::dmat4& m)
    {
        auto transform = Anim::Transform::create();
        for (int i = 0; i < 3; ++i)
        {
            const vsg::dvec3 column(m[i][0], m[i][1], m[i][2]);
            const double length = vsg::length(column);
            transform->scale[i] = static_cast<float>(length);
            transform->rotation[i] = vsg::vec3(length > 0.0 ? column / length : vsg::dvec3());
        }
        transform->translation = vsg::vec3(m[3][0], m[3][1], m[3][2]);
        transform->subgraphRequiresLocalFrustum = false; // see addLeafCullNodes
        transform->children = { node };
        return transform;
    }

    void flatten(const vsg::ref_ptr<vsg::Node>& node, const vsg::dmat4& m, vsg::Group::Children& out);

    vsg::ref_ptr<vsg::Node> optimizeSubtree(const vsg::ref_ptr<vsg::Node>& node)
    {
        vsg::Group::Children nodes;
        flatten(node, vsg::dmat4(), nodes);
        merge(nodes);
        if (nodes.empty())
            return vsg::Node::create();
        if (nodes.size() == 1)
            return nodes[0];
        auto group = vsg::Group::create();
        group->children = std::move(nodes);
        return group;
    }

    // The node itself has to stay, only optimize its content
    void optimizeInside(const vsg::ref_ptr<vsg::Node>& node)
    {
        if (auto switchNode = node.cast<vsg::Switch>())
        {
            for (auto& child : switchNode->children)
                child.node = optimizeSubtree(child.node);
            return;
        }
        // Don't merge different levels
        if (typeid(*node) == typeid(vsgUtil::DistanceLOD))
        {
            for (auto& child : static_cast<vsgUtil::DistanceLOD&>(*node).children)
                child = optimizeSubtree(child);
            return;
        }
        const auto& type = typeid(*node);
        if (type != typeid(Anim::Transform) && type != typeid(vsg::Group))
            return; // for example billboards
        auto& group = static_cast<vsg::Group&>(*node);
        vsg::Group::Children nodes;
        for (const auto& child : group.children)
            flatten(child, vsg::dmat4(), nodes);
        merge(nodes);
        group.children = std::move(nodes);
    }

    void flatten(const vsg::ref_ptr<vsg::Node>& node, const vsg::dmat4& m, vsg::Group::Children& out)
    {
        const auto& type = typeid(*node);
        if (type == typeid(vsg::Node))
            return; // draws nothing, it's only needed below a switch
        const bool identity = isIdentity(m);
        if (type == typeid(Anim::Transform) && canRemove(*node))
        {
            const auto& transform = static_cast<const Anim::Transform&>(*node);
            const vsg::dmat4 composed = m * transform.t_transform(vsg::dmat4());
            for (const auto& child : transform.children)
                flatten(child, composed, out);
            return;
        }
        if (type == typeid(vsg::Group) && canRemove(*node))
        {
            for (const auto& child : static_cast<const vsg::Group&>(*node).children)
                flatten(child, m, out);
            return;
        }
        if (type == typeid(vsg::StateGroup))
        {
            if (identity || bake(static_cast<vsg::StateGroup&>(*node), m))
                out.push_back(node);
            else
                out.push_back(wrap(node, m));
            return;
        }
        if (type == typeid(vsg::DepthSorted))
        {
            auto& depthSorted = static_cast<vsg::DepthSorted&>(*node);
            auto child = depthSorted.child;
            if (!identity && child && typeid(*child) == typeid(vsg::StateGroup)
                && bake(static_cast<vsg::StateGroup&>(*child), m))
                depthSorted.bound = vsgUtil::getBounds(child);
            else if (!identity)
            {
                out.push_back(wrap(node, m));
                return;
            }
            out.push_back(node);
            return;
        }
        optimizeInside(node);
        out.push_back(identity ? node : wrap(node, m));
    }
}

namespace vsgAdapters
{
    void optimizeStatic(vsg::Group::Children& nodes)
    {
        vsg::Group::Children optimized;
        for (const auto& node : nodes)
            flatten(node, vsg::dmat4(), optimized);
        merge(optimized);
        nodes = std::move(optimized);
    }
}
