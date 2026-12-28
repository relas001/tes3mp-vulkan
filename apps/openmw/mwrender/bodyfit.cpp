#include "bodyfit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <string>

#include <vsg/maths/box.h>
#include <vsg/maths/quat.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/utils/Intersector.h>

#include <components/animation/skin.hpp>
#include <components/animation/softwareskin.hpp>

namespace MWRender
{
    // Triangles in the space of the actor
    struct BodyFit::Mesh
    {
        struct Vertex
        {
            vsg::vec3 position;
            std::array<int, 4> bones{ -1, -1, -1, -1 };
            std::array<float, 4> weights{};
        };
        std::vector<Vertex> vertices;
        std::vector<uint32_t> indices;
    };

    namespace
    {
        constexpr float sNothing = std::numeric_limits<float>::infinity();
        constexpr float sMaxAngle = 0.6f;
        // Places of the body count as almost touching the item within this distance, in cells
        constexpr float sSoftness = 0.5f;

        // So that a creature doesn't take its own shield for a part of the body
        class ItemTransform : public vsg::Inherit<Anim::Transform, ItemTransform>
        {
        };

        bool isLimb(const std::string& bone)
        {
            for (const char* part :
                { "upperarm", "forearm", "hand", "finger", "calf", "foot", "toe", "neck", "head", "tail" })
                if (bone.find(part) != std::string::npos)
                    return true;
            return false;
        }

        vsg::vec3 origin(const vsg::mat4& matrix)
        {
            return { matrix[3][0], matrix[3][1], matrix[3][2] };
        }

        vsg::vec3 direction(const vsg::mat4& m, const vsg::vec3& v)
        {
            return { m[0][0] * v.x + m[1][0] * v.y + m[2][0] * v.z, m[0][1] * v.x + m[1][1] * v.y + m[2][1] * v.z,
                m[0][2] * v.x + m[1][2] * v.y + m[2][2] * v.z };
        }

        // Without the division that VSG does
        vsg::vec3 position(const vsg::mat4& m, const vsg::vec3& v)
        {
            return direction(m, v) + origin(m);
        }

        class CollectTriangles : public vsg::Inherit<vsg::Intersector, CollectTriangles>
        {
        public:
            // Uses the pose of the skeleton instead of the current one. Without a skeleton skins are left out.
            CollectTriangles(BodyFit::Mesh& mesh, const BodyFit::Skeleton* skeleton, const vsg::mat4& matrix, int bone)
                : mMesh(mesh)
                , mSkeleton(skeleton)
                , mStack{ { matrix, bone } }
            {
            }

            using vsg::Intersector::apply;
            // These hold effects, arrows and the things in the hands
            void apply(const vsg::Switch&) override {}
            void apply(const vsg::Transform& transform) override
            {
                const BodyFit::Bone* bone = findBone(&transform);
                if (!(bone && bone->limb) && !dynamic_cast<const ItemTransform*>(&transform))
                    vsg::Intersector::apply(transform);
            }
            void apply(const vsg::StateGroup& group) override
            {
                auto skin = dynamic_cast<const Anim::SoftwareSkin*>(group.prototypeArrayState.get());
                if (!skin)
                {
                    vsg::Intersector::apply(group);
                    return;
                }
                if (!mSkeleton)
                    return;
                auto state = vsg::ArrayState::create();
                for (auto& command : group.stateCommands)
                    command->accept(*state);
                arrayStateStack.push_back(state);
                mSkin = skin->skin();
                group.traverse(*this);
                mSkin = {};
                arrayStateStack.pop_back();
            }

            void pushTransform(const vsg::Transform& transform) override
            {
                if (const BodyFit::Bone* bone = findBone(&transform))
                    mStack.push_back({ bone->matrix, static_cast<int>(bone - mSkeleton->bones.data()) });
                else
                    mStack.push_back({ mStack.back().matrix * vsg::mat4(transform.transform(vsg::dmat4())),
                        mStack.back().bone });
            }
            void popTransform() override { mStack.pop_back(); }
            bool intersects(const vsg::dsphere&) override { return true; }

            bool intersectDraw(uint32_t first, uint32_t count, uint32_t, uint32_t) override
            {
                add(first, count, [](uint32_t i) { return i; });
                return false;
            }
            bool intersectDrawIndexed(uint32_t first, uint32_t count, uint32_t, uint32_t) override
            {
                if (ushort_indices && first + count <= ushort_indices->size())
                    add(first, count, [this](uint32_t i) -> uint32_t { return (*ushort_indices)[i]; });
                else if (uint_indices && first + count <= uint_indices->size())
                    add(first, count, [this](uint32_t i) { return (*uint_indices)[i]; });
                return false;
            }

        private:
            const BodyFit::Bone* findBone(const vsg::Node* node) const
            {
                return mSkeleton ? mSkeleton->find(node) : nullptr;
            }

            template <class Index>
            void add(uint32_t first, uint32_t count, const Index& index)
            {
                const auto& state = *arrayStateStack.back();
                if (!state.vertices || state.topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
                    return;
                const vsg::vec3Array& points = *state.vertices;
                const size_t size = points.size();
                const uint32_t start = static_cast<uint32_t>(mMesh.vertices.size());
                mMesh.vertices.resize(start + size);
                mLimb.assign(size, false);
                if (mSkin)
                {
                    if (!addSkin(points, &mMesh.vertices[start]))
                    {
                        mMesh.vertices.resize(start);
                        return;
                    }
                }
                else
                {
                    for (size_t i = 0; i < size; ++i)
                    {
                        auto& vertex = mMesh.vertices[start + i];
                        vertex.position = position(mStack.back().matrix, points[i]);
                        vertex.bones[0] = mStack.back().bone;
                        vertex.weights[0] = 1.f;
                    }
                }
                for (uint32_t i = first; i + 2 < first + count; i += 3)
                {
                    const uint32_t triangle[] = { index(i), index(i + 1), index(i + 2) };
                    if (std::all_of(std::begin(triangle), std::end(triangle),
                            [&](uint32_t v) { return v < size && !mLimb[v]; }))
                        for (uint32_t v : triangle)
                            mMesh.indices.push_back(start + v);
                }
            }

            bool addSkin(const vsg::vec3Array& points, BodyFit::Mesh::Vertex* out)
            {
                const size_t size = points.size();
                if (!mSkin->boneWeights || !mSkin->boneIndices || mSkin->boneWeights->size() < size
                    || mSkin->boneIndices->size() < size)
                    return false;
                struct SkinBone
                {
                    int index = -1;
                    bool limb = true;
                    vsg::mat4 matrix;
                };
                std::vector<SkinBone> bones(mSkin->bones.size());
                for (size_t i = 0; i < bones.size(); ++i)
                {
                    const BodyFit::Bone* bone = mSkeleton->find(mSkin->boneNode(i));
                    if (!bone)
                        continue;
                    bones[i] = { static_cast<int>(bone - mSkeleton->bones.data()), bone->limb,
                        bone->matrix * mSkin->bones[i].invBindMatrix };
                }
                for (size_t v = 0; v < size; ++v)
                {
                    const vsg::vec4& weights = (*mSkin->boneWeights)[v];
                    const vsg::vec4& indices = (*mSkin->boneIndices)[v];
                    float limb = 0.f;
                    for (int i = 0; i < 4; ++i)
                    {
                        const size_t bone = static_cast<size_t>(indices[i]);
                        if (weights[i] <= 0.f || bone >= bones.size())
                            continue;
                        out[v].bones[i] = bones[bone].index;
                        out[v].weights[i] = weights[i];
                        out[v].position += position(bones[bone].matrix, points[v]) * weights[i];
                        if (bones[bone].limb)
                            limb += weights[i];
                    }
                    mLimb[v] = limb > 0.5f;
                }
                return true;
            }

            struct Level
            {
                vsg::mat4 matrix;
                int bone;
            };
            BodyFit::Mesh& mMesh;
            const BodyFit::Skeleton* mSkeleton;
            std::vector<Level> mStack;
            vsg::ref_ptr<const Anim::Skin> mSkin;
            std::vector<bool> mLimb;
        };

        // The body seen from one side, one cell is about 1.4 cm wide
        struct View
        {
            static constexpr int sSize = 64;
            static constexpr float sBelowPelvis = 20.f;

            vsg::vec3 normal;
            vsg::vec3 up;
            vsg::vec3 right;
            vsg::vec3 origin;
            float unit;

            // Column, row and depth in cells. The middle of a cell is at whole numbers.
            vsg::vec3 project(const vsg::vec3& point) const
            {
                const vsg::vec3 p = (point - origin) / unit;
                return { vsg::dot(p, right) + sSize / 2, vsg::dot(p, up), vsg::dot(p, normal) };
            }
            vsg::vec3 position(const vsg::vec3& p) const
            {
                return origin + (right * (p.x - sSize / 2) + up * p.y + normal * p.z) * unit;
            }
        };

        std::array<float, 3> barycentric(
            const vsg::vec3& a, const vsg::vec3& b, const vsg::vec3& c, float x, float y)
        {
            const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (std::abs(area) < 1e-6f)
                return { 1.f, 0.f, 0.f };
            const float u = ((x - a.x) * (c.y - a.y) - (c.x - a.x) * (y - a.y)) / area;
            const float v = ((b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y)) / area;
            return { 1.f - u - v, u, v };
        }

        int roundUp(float v)
        {
            const int i = static_cast<int>(v);
            return i < v ? i + 1 : i;
        }

        // Calls put(column, row, depth) for every cell of the grid that is covered by the triangle
        template <class Function>
        void fill(const std::array<vsg::vec3, 3>& p, int columns, int rows, const Function& put)
        {
            const auto [minX, maxX] = std::minmax({ p[0].x, p[1].x, p[2].x });
            const auto [minY, maxY] = std::minmax({ p[0].y, p[1].y, p[2].y });
            if (!(maxX >= 0.f && minX <= columns - 1 && maxY >= 0.f && minY <= rows - 1))
                return;
            const vsg::vec3 u = p[1] - p[0], v = p[2] - p[0];
            const float area = u.x * v.y - v.x * u.y;
            if (std::abs(area) < 1e-4f)
                return;
            const float slopeX = (u.z * v.y - v.z * u.y) / area, slopeY = (u.x * v.z - v.x * u.z) / area;
            const float depth = p[0].z - p[0].x * slopeX - p[0].y * slopeY;
            const int top = static_cast<int>(std::min(maxY, rows - 1.f));
            for (int row = roundUp(std::max(minY, 0.f)); row <= top; ++row)
            {
                float left = sNothing, right = -sNothing;
                for (int k = 0; k < 3; ++k)
                {
                    const vsg::vec3 &start = p[k], &end = p[k == 2 ? 0 : k + 1];
                    if ((start.y <= row) == (end.y <= row))
                        continue;
                    const float x = start.x + (end.x - start.x) * (row - start.y) / (end.y - start.y);
                    left = std::min(left, x);
                    right = std::max(right, x);
                }
                if (!(right >= 0.f && left <= columns - 1))
                    continue;
                const int last = static_cast<int>(std::min(right, columns - 1.f));
                for (int column = roundUp(std::max(left, 0.f)); column <= last; ++column)
                    put(column, row, depth + column * slopeX + row * slopeY);
            }
        }

        // Calls put(cell, depth, triangle). Thin things may miss the middle of the cells, so with edges the longest edge
        // of thin triangles is drawn as well.
        template <class Function>
        void rasterize(const BodyFit::Mesh& mesh, const View& view, bool edges, const Function& put)
        {
            constexpr int size = View::sSize;
            std::vector<vsg::vec3> points(mesh.vertices.size());
            for (size_t i = 0; i < points.size(); ++i)
                points[i] = view.project(mesh.vertices[i].position);
            for (size_t i = 0; i < mesh.indices.size(); i += 3)
            {
                const int triangle = static_cast<int>(i / 3);
                const std::array<vsg::vec3, 3> p{ points[mesh.indices[i]], points[mesh.indices[i + 1]],
                    points[mesh.indices[i + 2]] };
                fill(p, size, size, [&](int column, int row, float depth) { put(row * size + column, depth, triangle); });
                if (!edges)
                    continue;
                vsg::vec3 start, edge;
                float length = 0.f;
                for (int k = 0; k < 3; ++k)
                {
                    const vsg::vec3 e = p[(k + 1) % 3] - p[k];
                    const float l = std::sqrt(e.x * e.x + e.y * e.y);
                    if (l < length)
                        continue;
                    start = p[k];
                    edge = e;
                    length = l;
                }
                const vsg::vec3 u = p[1] - p[0], v = p[2] - p[0];
                if (std::abs(u.x * v.y - v.x * u.y) > 1.5f * length || length > 4 * size)
                    continue;
                const int steps = 1 + static_cast<int>(length);
                for (int j = 0; j <= steps; ++j)
                {
                    const vsg::vec3 point = start + edge * (static_cast<float>(j) / steps);
                    if (point.x >= 0.f && point.x <= size - 1 && point.y >= 0.f && point.y <= size - 1)
                        put(static_cast<int>(point.y + 0.5f) * size + static_cast<int>(point.x + 0.5f), point.z, triangle);
                }
            }
        }
    }

    const BodyFit::Bone* BodyFit::Skeleton::find(const vsg::Node* node) const
    {
        auto found = index.find(node);
        return found == index.end() ? nullptr : &bones[found->second];
    }

    BodyFit::Item::Item(vsg::ref_ptr<vsg::Node> model, Fit fit)
        : fit(fit)
        , transform(ItemTransform::create())
    {
        transform->mayMove = true;
        transform->children = { model };
    }

    void BodyFit::setSkeleton(const Anim::Bones& bones)
    {
        clearBody();
        mSkeleton = {};
        mUnit = 0.f;
        int pelvis = -1, spine = -1;
        for (const auto& [name, bone] : bones.all())
        {
            int parent = -1;
            for (const auto& node : bone.path)
            {
                auto [it, inserted] = mSkeleton.index.try_emplace(node, static_cast<int>(mSkeleton.bones.size()));
                if (inserted)
                    mSkeleton.bones.push_back({ node,
                        node->t_transform(parent < 0 ? vsg::mat4() : mSkeleton.bones[parent].matrix), parent });
                parent = it->second;
            }
            mSkeleton.bones[parent].limb = isLimb(name);
            if (name == "bip01 pelvis")
                pelvis = parent;
            else if (name == "bip01 spine2")
                spine = parent;
        }
        if (pelvis < 0 || spine < 0)
            return;
        mPelvis = origin(mSkeleton.bones[pelvis].matrix);
        const float height = origin(mSkeleton.bones[spine].matrix).z - mPelvis.z;
        if (height > 5.f)
            mUnit = height / 27.5f; // as in xbase_anim.nif
    }

    void BodyFit::addPart(vsg::ref_ptr<vsg::Node> node, const std::vector<vsg::Node*>& path)
    {
        int bone = -1;
        for (auto parent = path.rbegin(); parent != path.rend() && bone < 0; ++parent)
        {
            auto found = mSkeleton.index.find(*parent);
            if (found != mSkeleton.index.end())
                bone = found->second;
        }
        mParts.push_back({ node, bone });
    }

    vsg::mat4 BodyFit::boneMatrix(const vsg::Node* node) const
    {
        const Bone* bone = mSkeleton.find(node);
        return bone ? bone->matrix : vsg::mat4();
    }

    std::vector<vsg::vec3> BodyFit::points(const vsg::Node& model)
    {
        Mesh mesh;
        CollectTriangles visitor(mesh, nullptr, {}, -1);
        model.accept(visitor);
        std::vector<vsg::vec3> points;
        for (uint32_t i : mesh.indices)
            points.push_back(mesh.vertices[i].position);
        return points;
    }

    void BodyFit::place(const std::vector<Item*>& items) const
    {
        if (items.empty() || !hasSkeleton() || !hasBody())
            return;
        Mesh body;
        for (const Part& part : mParts)
        {
            CollectTriangles visitor(
                body, &mSkeleton, part.bone < 0 ? vsg::mat4() : mSkeleton.bones[part.bone].matrix, part.bone);
            part.node->accept(visitor);
        }
        for (Item* item : items)
        {
            place(*item, body);
            update(*item, 0.f);
        }
    }

    namespace
    {
        // The direction away from the body where the item is close to it, without the vertical part
        vsg::vec3 contactNormal(const BodyFit::Mesh& body, const View& view, const std::vector<float>& surface,
            const std::vector<int>& triangles, const std::vector<float>& back)
        {
            float least = sNothing;
            for (size_t cell = 0; cell < back.size(); ++cell)
                if (triangles[cell] >= 0)
                    least = std::min(least, back[cell] - surface[cell]);
            vsg::vec3 sum;
            for (size_t cell = 0; cell < back.size(); ++cell)
            {
                const float weight = triangles[cell] < 0 ? 0.f : least + 3.f - (back[cell] - surface[cell]);
                if (!(weight > 0.f))
                    continue;
                const uint32_t* indices = &body.indices[triangles[cell] * 3];
                const vsg::vec3& p = body.vertices[indices[0]].position;
                const vsg::vec3 normal = vsg::cross(
                    body.vertices[indices[1]].position - p, body.vertices[indices[2]].position - p);
                const float length = vsg::length(normal);
                if (length > 0.f)
                    sum += normal * (vsg::dot(normal, view.normal) < 0.f ? -weight / length : weight / length);
            }
            sum.z = 0.f;
            const float length = vsg::length(sum);
            return length > 0.f ? sum / length : vsg::vec3();
        }

        // Takes narrow things off the back of an item
        void removeHandle(std::vector<float>& back)
        {
            constexpr int size = View::sSize, radius = 4;
            constexpr float least = 1.5f;
            std::vector<int> cells;
            for (int cell = 0; cell < size * size; ++cell)
                if (back[cell] != sNothing)
                    cells.push_back(cell);
            // Away from the body and then back again, this leaves everything that is wide enough
            std::vector<float> result = back, last;
            for (float sign : { -1.f, 1.f })
            {
                for (int step : { 1, size })
                {
                    last = result;
                    for (int cell : cells)
                    {
                        const int position = step == 1 ? cell % size : cell / size;
                        for (int i = std::max(-radius, -position); i <= std::min(radius, size - 1 - position); ++i)
                        {
                            const float value = last[cell + i * step];
                            if (value != sNothing && (value - result[cell]) * sign < 0.f)
                                result[cell] = value;
                        }
                    }
                }
            }
            for (int cell : cells)
                if (result[cell] - back[cell] > least)
                    back[cell] = result[cell];
        }
    }

    void BodyFit::place(Item& item, const Mesh& body) const
    {
        item.mBack.clear();
        item.mEnds.clear();
        item.mPoints.clear();
        item.mInfluences.clear();
        item.mMiddles.clear();
        item.mJoints.clear();
        item.mFixed.reset();
        item.mMoved = false;
        item.mAngle = 0.f;
        item.mShift = 0.f;
        item.mRestAngle = 0.f;
        item.mBalance = 0.f;
        const Bone* bone = mSkeleton.find(item.bone);
        if (!bone || item.transform->children.empty())
            return;

        const vsg::mat4 matrix = bone->matrix * item.base;
        Mesh mesh;
        CollectTriangles visitor(mesh, nullptr, matrix, -1);
        item.transform->children[0]->accept(visitor);
        vsg::box box;
        for (uint32_t i : mesh.indices)
            box.add(mesh.vertices[i].position);
        if (!box.valid())
            return;

        constexpr int size = View::sSize;
        std::vector<float> surface, back;
        std::vector<int> triangles;
        View view;
        auto look = [&](const vsg::vec3& side) {
            const vsg::vec3 up(0.f, 0.f, 1.f);
            view = { side, up, vsg::cross(up, side), mPelvis - up * (View::sBelowPelvis * mUnit), mUnit };
            surface.assign(size * size, -sNothing);
            triangles.assign(size * size, -1);
            rasterize(body, view, false, [&](int cell, float depth, int triangle) {
                if (depth <= surface[cell])
                    return;
                surface[cell] = depth;
                triangles[cell] = triangle;
            });
            // What is deep inside belongs there, a strap around the chest for example
            constexpr float inside = 8.f;
            back.assign(size * size, sNothing);
            rasterize(mesh, view, true, [&](int cell, float depth, int) {
                if (depth > surface[cell] - inside)
                    back[cell] = std::min(back[cell], depth);
            });
            if (item.handle)
                removeHandle(back);
        };

        if (vsg::length2(item.side) > 0.f)
            look(item.side);
        else
        {
            vsg::vec3 side = (box.min + box.max) * 0.5f - mPelvis;
            if (side.x * side.x + side.y * side.y < 4.f * mUnit * mUnit)
                side = origin(bone->matrix) - mPelvis;
            // The body is wider than deep
            side = vsg::vec3(side.x / 1.8f, side.y, 0.f);
            if (vsg::length2(side) == 0.f)
                return;
            look(vsg::normalize(side));
            // Now turn to the place where the item is next to the body
            side = contactNormal(body, view, surface, triangles, back);
            if (!item.handle && vsg::length2(side) > 0.f)
                look(side);
        }

        vsg::vec3 center;
        int covered = 0;
        int left = size, right = -1, bottom = size, top = -1;
        for (int cell = 0; cell < size * size; ++cell)
        {
            if (back[cell] == sNothing)
                continue;
            const int column = cell % size, row = cell / size;
            center += vsg::vec3(column, row, back[cell]);
            ++covered;
            left = std::min(left, column);
            right = std::max(right, column);
            bottom = std::min(bottom, row);
            top = std::max(top, row);
        }
        if (covered == 0)
            return;
        center /= static_cast<float>(covered);

        const vsg::mat4 toItem = vsg::inverse_4x3(matrix);
        item.mCenter = toItem * view.position(center);
        item.mRight = direction(toItem, view.right);
        item.mUp = direction(toItem, view.up);
        item.mNormal = direction(toItem, view.normal);

        constexpr int margin = 4;
        item.mCell = mUnit;
        item.mColumns = right - left + 1 + 2 * margin;
        item.mRows = top - bottom + 1 + 2 * margin;
        item.mLeft = (left - margin - center.x) * mUnit;
        item.mBottom = (bottom - margin - center.y) * mUnit;
        item.mBack.assign(item.mColumns * item.mRows, 1e6f);
        auto at = [&](int column, int row) -> float& { return item.mBack[row * item.mColumns + column]; };
        // The points of the body are not next to each other, so every cell of the item is a bit larger
        for (int row = bottom; row <= top; ++row)
        {
            for (int column = left; column <= right; ++column)
            {
                if (back[row * size + column] == sNothing)
                    continue;
                const float depth = (back[row * size + column] - center.z) * mUnit;
                for (int i = 0; i < 9; ++i)
                {
                    float& value = at(column - left + margin + i % 3 - 1, row - bottom + margin + i / 3 - 1);
                    value = std::min(value, depth);
                }
            }
        }
        auto slant = [&](int column, int row, int x, int y) {
            constexpr float steepness = 1.5f;
            if (column + x >= 0 && column + x < item.mColumns && row + y >= 0 && row + y < item.mRows)
                at(column, row) = std::min(at(column, row),
                    at(column + x, row + y) + steepness * mUnit * (x != 0 && y != 0 ? 1.414f : 1.f));
        };
        for (int row = 0; row < item.mRows; ++row)
        {
            for (int column = 0; column < item.mColumns; ++column)
                for (const auto& [x, y] : { std::pair{ -1, 0 }, { 0, -1 }, { -1, -1 }, { 1, -1 } })
                    slant(column, row, x, y);
            for (int column = item.mColumns - 1; column >= 0; --column)
                slant(column, row, 1, 0);
        }
        for (int row = item.mRows - 1; row >= 0; --row)
        {
            for (int column = item.mColumns - 1; column >= 0; --column)
                for (const auto& [x, y] : { std::pair{ 1, 0 }, { 0, 1 }, { 1, 1 }, { -1, 1 } })
                    slant(column, row, x, y);
            for (int column = 0; column < item.mColumns; ++column)
                slant(column, row, -1, 0);
        }
        // The end of the grid is far away from the body, so nothing jumps when a point gets there
        for (int row = 0; row < item.mRows; ++row)
        {
            for (int column = 0; column < item.mColumns; ++column)
            {
                const int x = std::max({ 0, margin - 1 - column, column - (item.mColumns - margin) });
                const int y = std::max({ 0, margin - 1 - row, row - (item.mRows - margin) });
                at(column, row) += 2.f * mUnit * (x * x + y * y);
            }
        }

        std::vector<int> joints(mSkeleton.bones.size(), -1);
        auto addJoint = [&](auto& self, int index) -> int {
            if (index < 0 || joints[index] >= 0)
                return index < 0 ? -1 : joints[index];
            const Bone& b = mSkeleton.bones[index];
            const int parent = self(self, b.parent);
            joints[index] = static_cast<int>(item.mJoints.size());
            item.mJoints.push_back({ b.node, parent });
            return joints[index];
        };
        item.mBone = addJoint(addJoint, static_cast<int>(bone - mSkeleton.bones.data()));

        // The body can turn under the item, so take some more of it on all sides
        constexpr int block = 3, blocks = (size + block - 1) / block, reach = 8;
        std::vector<int> points(blocks * blocks, -1);
        for (int y = 0; y < size; y += block)
        {
            for (int x = 0; x < size; x += block)
            {
                if (x + block <= left - reach || x > right + reach || y + block <= bottom - reach || y > top + reach)
                    continue;
                int cell = -1;
                for (int row = y; row < std::min(y + block, size); ++row)
                    for (int c = row * size + x; c < row * size + std::min(x + block, size); ++c)
                        if (triangles[c] >= 0 && (cell < 0 || surface[c] > surface[cell]))
                            cell = c;
                if (cell < 0)
                    continue;

                // The point moves with the same bones as the triangle
                const float column = cell % size, row = cell / size;
                const vsg::vec3 point = view.position({ column, row, surface[cell] });
                const uint32_t* triangle = &body.indices[triangles[cell] * 3];
                vsg::vec3 p[3];
                for (int k = 0; k < 3; ++k)
                    p[k] = view.project(body.vertices[triangle[k]].position);
                const auto corners = barycentric(p[0], p[1], p[2], column, row);
                const size_t start = item.mInfluences.size();
                float sum = 0.f;
                for (int k = 0; k < 3; ++k)
                {
                    const Mesh::Vertex& vertex = body.vertices[triangle[k]];
                    for (size_t i = 0; i < vertex.bones.size(); ++i)
                    {
                        const float weight = std::clamp(corners[k], 0.f, 1.f) * vertex.weights[i];
                        if (weight < 0.02f)
                            continue;
                        const int joint = vertex.bones[i] < 0 ? 0 : addJoint(addJoint, vertex.bones[i]);
                        auto same = std::find_if(item.mInfluences.begin() + start, item.mInfluences.end(),
                            [joint](const Item::Influence& influence) { return influence.joint == joint; });
                        if (same != item.mInfluences.end())
                            same->weight += weight;
                        else
                            item.mInfluences.push_back(
                                { joint, weight, vsg::inverse_4x3(boneMatrix(item.mJoints[joint].node)) * point });
                        sum += weight;
                    }
                }
                if (sum <= 0.f)
                    continue;
                for (size_t i = start; i < item.mInfluences.size(); ++i)
                    item.mInfluences[i].weight /= sum;
                points[y / block * blocks + x / block] = static_cast<int>(item.mEnds.size());
                item.mEnds.push_back(item.mInfluences.size());
            }
        }
        item.mPoints.resize(item.mEnds.size());
        for (int cell = 0; cell < blocks * (blocks - 1); ++cell)
        {
            if (cell % blocks == blocks - 1)
                continue;
            int a = points[cell], b = points[cell + blocks + 1];
            if (a < 0 || b < 0)
            {
                a = points[cell + 1];
                b = points[cell + blocks];
            }
            if (a >= 0 && b >= 0)
                item.mMiddles.emplace_back(a, b);
        }

        // Lean the item on the body, a few times because the rows move as well
        for (Item::Joint& joint : item.mJoints)
            joint.matrix = boneMatrix(joint.node);
        for (int pass = 0; pass < 3; ++pass)
        {
            item.computeGaps(matrix);
            item.mAngle = item.findAngle();
        }
        item.computeGaps(matrix);
        item.mRestAngle = item.mAngle;
        item.mBalance = item.contactPosition(item.mAngle);

        if (item.fit == Fit::Once)
        {
            item.mFixed = item.lean(0.f);
            item.mPoints.clear();
        }
    }

    // Moves the points of the body into the space of the leaned item and gets the distance between them
    void BodyFit::Item::computeGaps(const vsg::mat4& matrix)
    {
        const float c = std::cos(mAngle), s = std::sin(mAngle);
        const vsg::vec3 center = position(matrix, mCenter);
        const vsg::vec3 x = direction(matrix, mRight) / mCell;
        const vsg::vec3 y = direction(matrix, mUp * c - mNormal * s) / mCell;
        const vsg::vec3 z = direction(matrix, mNormal * c + mUp * s);
        const vsg::mat4 toCells(x.x, y.x, z.x, 0.f, x.y, y.y, z.y, 0.f, x.z, y.z, z.z, 0.f,
            -vsg::dot(center, x) - mLeft / mCell, -vsg::dot(center, y) - mBottom / mCell, -vsg::dot(center, z), 1.f);
        for (Joint& joint : mJoints)
            joint.toCells = toCells * joint.matrix;
        const Influence* influence = mInfluences.data();
        for (size_t i = 0; i < mPoints.size(); ++i)
        {
            vsg::vec3 point;
            for (const Influence* end = mInfluences.data() + mEnds[i]; influence != end; ++influence)
                point += position(mJoints[influence->joint].toCells, influence->position) * influence->weight;
            mPoints[i] = point;
        }

        mGaps.clear();
        mContacts.assign(mRows / 2 + 1, { 0.f, sNothing, 0.f });
        auto check = [this](const vsg::vec3& p) {
            if (!(p.x >= 0.f && p.y >= 0.f && p.x < mColumns - 1 && p.y < mRows - 1))
                return;
            const int column = static_cast<int>(p.x), row = static_cast<int>(p.y);
            const float x = p.x - column, y = p.y - row;
            const float* back = &mBack[row * mColumns + column];
            const float gap = (back[0] * (1.f - x) + back[1] * x) * (1.f - y)
                + (back[mColumns] * (1.f - x) + back[mColumns + 1] * x) * y - p.z;
            mGaps.emplace_back(p.y, gap);
            Contact& contact = mContacts[row / 2];
            contact.gap = std::min(contact.gap, gap);
        };
        for (const vsg::vec3& point : mPoints)
            check(point);
        for (const auto& [a, b] : mMiddles)
            check((mPoints[a] + mPoints[b]) * 0.5f);
        // Every point has a weight, so nothing jumps when one of them gets into the next row
        for (const auto& [y, gap] : mGaps)
        {
            Contact& contact = mContacts[static_cast<int>(y) / 2];
            const float distance = (gap - contact.gap) / (sSoftness * mCell);
            if (distance > 8.f)
                continue;
            const float weight = std::exp(-distance);
            contact.weight += weight;
            contact.position += weight * y;
        }
        mContacts.erase(std::remove_if(mContacts.begin(), mContacts.end(),
                            [](const Contact& contact) { return contact.gap == sNothing; }),
            mContacts.end());
        for (Contact& contact : mContacts)
            contact.position = mBottom + contact.position / contact.weight * mCell;
    }

    // The item rests on two places of the body. Finds the way to lean it that leaves the smallest gap on average.
    float BodyFit::Item::findAngle() const
    {
        constexpr float farCells = 6.f, stiffness = 8.f;
        float best = mAngle, bestCost = sNothing;
        auto check = [&](float angle) {
            angle = std::clamp(angle, -sMaxAngle, sMaxAngle);
            const float slope = std::tan(angle - mAngle);
            float least = sNothing;
            for (const Contact& contact : mContacts)
                least = std::min(least, contact.gap - contact.position * slope);
            float cost = stiffness * mCell * angle * angle * mContacts.size();
            for (const Contact& contact : mContacts)
                cost += std::min(contact.gap - contact.position * slope - least, farCells * mCell);
            if (cost < bestCost)
            {
                best = angle;
                bestCost = cost;
            }
        };
        check(0.f);

        // Every edge of the lower convex hull of the gaps is a way to rest
        std::vector<Contact> hull;
        auto slope = [](const Contact& a, const Contact& b) { return (b.gap - a.gap) / (b.position - a.position); };
        for (const Contact& contact : mContacts)
        {
            while (hull.size() > 1 && slope(hull[hull.size() - 2], hull.back()) >= slope(hull.back(), contact))
                hull.pop_back();
            hull.push_back(contact);
        }
        for (size_t i = 1; i < hull.size(); ++i)
            check(mAngle + std::atan(slope(hull[i - 1], hull[i])));
        return best;
    }

    // The place where the item touches the body when it leans like this. It is the average of all places that are close
    // enough and changes smoothly.
    float BodyFit::Item::contactPosition(float angle) const
    {
        const float slope = std::tan(angle - mAngle);
        float least = sNothing;
        for (const Contact& contact : mContacts)
            least = std::min(least, contact.gap - contact.position * slope);
        float sum = 0.f, positions = 0.f;
        for (const Contact& contact : mContacts)
        {
            const float distance = (contact.gap - contact.position * slope - least) / (sSoftness * mCell);
            if (distance > 8.f)
                continue;
            const float weight = contact.weight * std::exp(-distance);
            sum += weight;
            positions += weight * contact.position;
        }
        return sum > 0.f ? positions / sum : 0.f;
    }

    // While the body moves, the item keeps the balance that it has in the pose of the file. findAngle() can't do this:
    // two angles may be equally good, and the item would tremble between them. Here only one angle fits, because the
    // contact moves up when the upper end of the item leans to the body.
    float BodyFit::Item::followAngle() const
    {
        constexpr float stiffness = 16.f;
        if (mContacts.empty())
            return mRestAngle;
        float low = -sMaxAngle, high = sMaxAngle;
        for (int i = 0; i < 10; ++i)
        {
            const float angle = 0.5f * (low + high);
            if (contactPosition(angle) + stiffness * mCell * (angle - mRestAngle) > mBalance)
                high = angle;
            else
                low = angle;
        }
        return 0.5f * (low + high);
    }

    vsg::mat4 BodyFit::Item::lean(float dt)
    {
        const vsg::mat4& bone = mJoints[mBone].matrix;
        const vsg::mat4 matrix = bone * base;

        // The item moves softly. The first time and while the game is paused it gets there at once, in a few steps
        // because the rows move as well.
        const bool soft = mMoved && dt > 0.f;
        float turned = 0.f;
        for (int pass = 0; pass < (soft ? 1 : 3); ++pass)
        {
            computeGaps(matrix);
            turned = (followAngle() - mAngle) * (soft ? 1.f - std::exp(-12.f * dt) : 1.f);
            mAngle += turned;
        }
        float gap = sNothing;
        const float slope = std::tan(turned);
        for (const Contact& contact : mContacts)
            gap = std::min(gap, contact.gap - contact.position * slope);
        // A little bit inside of the clothes, so that no gap is left
        const float shift = gap == sNothing ? mShift : gap + 0.4f * mCell;
        mShift += (shift - mShift) * (soft ? 1.f - std::exp(-60.f * dt) : 1.f);
        mMoved = true;

        const vsg::vec3 center = position(matrix, mCenter);
        const vsg::vec3 up = direction(matrix, mUp), normal = direction(matrix, mNormal);
        const vsg::quat rotation(mAngle, vsg::cross(normal, up));
        const vsg::mat4 moved = vsg::translate(center - (rotation * normal) * mShift) * vsg::rotate(rotation)
            * vsg::translate(-center) * matrix;
        return vsg::inverse_4x3(bone) * moved;
    }

    void BodyFit::update(Item& item, float dt)
    {
        vsg::mat4 place = item.mFixed.value_or(item.base);
        if (!item.mPoints.empty())
        {
            for (Item::Joint& joint : item.mJoints)
                joint.matrix
                    = joint.node->t_transform(joint.parent < 0 ? vsg::mat4() : item.mJoints[joint.parent].matrix);
            place = item.lean(dt);
        }
        item.transform->setRotation(place);
        item.transform->translation = origin(place);
    }
}
