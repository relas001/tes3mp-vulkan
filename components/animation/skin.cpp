#include "skin.hpp"

#include <cmath>
#include <iostream>
#include <map>

#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/utils/ComputeBounds.h>

#include <components/debug/debuglog.hpp>
#include <components/vsgutil/computetransform.hpp>
#include <components/vsgutil/nodepath.hpp>
#include <components/vsgutil/bounds.hpp>

#include "bones.hpp"
#include "context.hpp"
#include "softwareskin.hpp"
#include "transform.hpp"
#include "visitor.hpp"

namespace Anim
{
    namespace
    {
        vsg::mat4 computeSkinMatrix(const std::vector<const Transform*>& path)
        {
            vsg::mat4 matrix;
            for (auto& node : path)
            {
                // The same as vsg::translate(-node->translation) * matrix
                for (unsigned i = 0; i < 3; ++i)
                {
                    float tmp = node->translation[i];
                    matrix[0][i] -= tmp*matrix[0][3];
                    matrix[1][i] -= tmp*matrix[1][3];
                    matrix[2][i] -= tmp*matrix[2][3];
                    matrix[3][i] -= tmp*matrix[3][3];
                }
                vsg::mat4 invRotation = {
                    node->rotation[0][0], node->rotation[1][0], node->rotation[2][0], 0,
                    node->rotation[0][1], node->rotation[1][1], node->rotation[2][1], 0,
                    node->rotation[0][2], node->rotation[1][2], node->rotation[2][2], 0,
                    0, 0, 0, 1
                };
                matrix = invRotation * matrix;
            }
            return matrix;
        }

        class GetSkinPath : public Anim::Visitor
        {
            vsg::Object* mTarget{};
            std::vector<vsg::dsphere*> mCurrentNodeBounds{};

        public:
            vsgUtil::SearchPath<const Anim::Transform*> transformPath;
            vsgUtil::SearchPath<vsg::StateGroup*> statePath;

            GetSkinPath(vsg::Object* target)
                : mTarget(target)
            {
                overrideMask = vsg::MASK_ALL;
            }
            std::vector<vsg::dsphere*> foundNodeBounds;
            using Visitor::apply;
            void apply(vsg::Transform& transform) override
            {
                transformPath.accumulateCastAndTraverse(transform, *this);
            }
            void apply(vsg::DepthSorted& node) override
            {
                mCurrentNodeBounds.push_back(&node.bound);
                transformPath.traverseNode(node, *this);
                mCurrentNodeBounds.pop_back();
            }
            void apply(vsg::CullNode& node) override
            {
                mCurrentNodeBounds.push_back(&node.bound);
                transformPath.traverseNode(node, *this);
                mCurrentNodeBounds.pop_back();
            }
            void apply(vsg::CullGroup& node) override
            {
                mCurrentNodeBounds.push_back(&node.bound);
                transformPath.traverseNode(node, *this);
                mCurrentNodeBounds.pop_back();
            }
            void apply(vsg::StateGroup& sg) override
            {
                auto ppn = statePath.pushPop(&sg);
                TraverseState::apply(sg);
            }
            void apply(Controller& ctrl, vsg::Object& target) override
            {
                if (&target == mTarget)
                {
                    transformPath.foundPath = transformPath.path;
                    statePath.foundPath = statePath.path;
                    foundNodeBounds = mCurrentNodeBounds;
                }
            }
        };
    }

    struct Skin::PrivateBoneData
    {
        std::vector<const Transform*> path;
        vsg::mat4 matrix;
        vsg::mat4 invBindMatrix;
        int32_t chain = -1; // last node of the path in mChain
    };

    namespace
    {
        // The bottom row is 0 0 0 1, so there is no need to divide by w
        bool affineCorners(const vsg::dmat4& matrix, const vsg::dsphere& sphere)
        {
            return matrix[0][3] == 0.0 && matrix[1][3] == 0.0 && matrix[2][3] == 0.0 && matrix[3][3] == 1.0
                && std::isfinite(sphere.center.x) && std::isfinite(sphere.center.y) && std::isfinite(sphere.center.z)
                && std::isfinite(sphere.radius);
        }

        inline vsg::dvec3 transformAffine(const vsg::dmat4& lhs, const vsg::dvec3& rhs)
        {
            return vsg::dvec3(lhs[0][0] * rhs[0] + lhs[1][0] * rhs[1] + lhs[2][0] * rhs[2] + lhs[3][0],
                lhs[0][1] * rhs[0] + lhs[1][1] * rhs[1] + lhs[2][1] * rhs[2] + lhs[3][1],
                lhs[0][2] * rhs[0] + lhs[1][2] * rhs[1] + lhs[2][2] * rhs[2] + lhs[3][2]);
        }
    }

    Skin::Skin() {}

    Skin::~Skin() {}

    const Transform* Skin::boneNode(size_t index) const
    {
        if (index >= mBones.size() || mBones[index].path.empty())
            return nullptr;
        return mBones[index].path.back();
    }

    void Skin::apply(vsg::mat4Array& array, float)
    {
        // Nobody sees this actor, Scene::catchUpSkins calculates the skin if that changes
        if (SkinSkipSink* sink = sSkinSkipSink)
        {
            sink->skins.emplace_back(this, &array);
            return;
        }
        vsg::mat4 skinMatrix = computeSkinMatrix(mReferenceFrame);
        if (transform)
            skinMatrix = (*transform) * skinMatrix;

        for (size_t c = 0; c < mChain.size(); ++c)
        {
            const ChainNode& link = mChain[c];
            mChainMatrices[c] = link.parent < 0 ? link.node->t_transform(vsg::mat4())
                                                : link.node->t_transform(mChainMatrices[link.parent]);
        }

        for (size_t i = 0; i < mBones.size(); ++i)
        {
            const int32_t chain = mBones[i].chain;
            mBones[i].matrix = skinMatrix * (chain < 0 ? vsg::mat4() : mChainMatrices[chain]);
            array.at(i) = mBones[i].matrix * mBones[i].invBindMatrix;
        }

        if (!mDynamicBounds.empty())
            updateBounds();
    }

    // The paths of the bones mostly share the same beginning, the spine for example. Every node gets into the chain
    // only once and is calculated only once.
    void Skin::buildChain()
    {
        mChain.clear();
        std::map<std::pair<int32_t, const Transform*>, int32_t> index;
        for (auto& bone : mBones)
        {
            int32_t parent = -1;
            for (const Transform* node : bone.path)
            {
                auto [found, inserted] = index.try_emplace({ parent, node }, static_cast<int32_t>(mChain.size()));
                if (inserted)
                    mChain.push_back({ node, parent });
                parent = found->second;
            }
            bone.chain = parent;
        }
        mChainMatrices.assign(mChain.size(), vsg::mat4());
    }

    void Skin::link(Context& context, vsg::Object& target)
    {
        if (!context.bones)
        {
            std::cerr << "!context.bones" << std::endl;
            return;
        }

        mReferenceFrame = vsgUtil::extract<const Transform>(context.attachmentPath);
        GetSkinPath visitor(&target);
        context.attachmentPath.back()->accept(visitor);
        auto& addPath = visitor.transformPath.foundPath;
        if (!addPath.empty())
        {
            // The root of the model isn't always a transform, the loader removes it if it does nothing
            if (!mReferenceFrame.empty() && mReferenceFrame.back() == addPath.front())
                mReferenceFrame.pop_back();
            vsgUtil::addPath(mReferenceFrame, addPath);
        }

        if (!visitor.statePath.foundPath.empty())
            visitor.statePath.foundPath.back()->prototypeArrayState = SoftwareSkin::create(vsg::ref_ptr{ target.cast<const vsg::mat4Array>() }, vsg::ref_ptr{this});
        else
            std::cerr << "!GetSkinPath(" << this << ")" << std::endl;

        mBones.clear();
        mBones.reserve(bones.size());
        for (auto& bone : bones)
        {
            auto& inserted = mBones.emplace_back();
            if (auto b = context.bones->search(bone.name))
                inserted.path = vsgUtil::path<const Transform*>(b->path);
            else
                std::cerr << bone.name << " bone.path.empty()" << std::endl;
            inserted.invBindMatrix = bone.invBindMatrix;
        }

        optimizePaths();
        buildChain();

        mDynamicBounds = visitor.foundNodeBounds;
        if (mDynamicBounds.empty())
            std::cerr << "!GetSkinPath::foundNodeBounds" << std::endl;
    }

    void Skin::optimizePaths()
    {
        /*
         * Trims paths to their lowest common ancestor.
         */
        size_t trimCount = 0;
        for (auto& node : mReferenceFrame)
        {
            auto itr = mBones.begin();
            for (; itr != mBones.end(); ++itr)
            {
                if (itr->path.size() <= trimCount || itr->path[trimCount] != node)
                    break;
            }
            if (itr != mBones.end())
                break;
            ++trimCount;
        }
        if (trimCount > 0)
        {
            vsgUtil::trim(mReferenceFrame, trimCount);
            for (auto& bone : mBones)
                vsgUtil::trim(bone.path, trimCount);
        }
    }

    void Skin::updateBounds()
    {
        // Same result as vsg::ComputeBounds, but its constructor allocates memory
        vsg::dbox bounds;
        for (size_t i = 0; i < mBones.size(); ++i)
        {
            const vsg::dmat4 matrix(mBones[i].matrix);
            const vsg::dsphere& bs = bones[i].bounds;
            const vsg::dvec3 corners[8] = {
                vsg::dvec3(bs.center.x - bs.radius, bs.center.y - bs.radius, bs.center.z - bs.radius),
                vsg::dvec3(bs.center.x + bs.radius, bs.center.y - bs.radius, bs.center.z - bs.radius),
                vsg::dvec3(bs.center.x - bs.radius, bs.center.y + bs.radius, bs.center.z - bs.radius),
                vsg::dvec3(bs.center.x + bs.radius, bs.center.y + bs.radius, bs.center.z - bs.radius),
                vsg::dvec3(bs.center.x - bs.radius, bs.center.y - bs.radius, bs.center.z + bs.radius),
                vsg::dvec3(bs.center.x + bs.radius, bs.center.y - bs.radius, bs.center.z + bs.radius),
                vsg::dvec3(bs.center.x - bs.radius, bs.center.y + bs.radius, bs.center.z + bs.radius),
                vsg::dvec3(bs.center.x + bs.radius, bs.center.y + bs.radius, bs.center.z + bs.radius),
            };
            if (affineCorners(matrix, bs))
            {
                for (const auto& corner : corners)
                    bounds.add(transformAffine(matrix, corner));
            }
            else
            {
                for (const auto& corner : corners)
                    bounds.add(matrix * corner);
            }
        }
        auto sphere = vsgUtil::toSphere(bounds);
        for (auto& bound : mDynamicBounds)
            bound->set(sphere.center, sphere.radius);
    }
}
