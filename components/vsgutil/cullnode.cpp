#include "cullnode.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

#include <vsg/app/RecordTraversal.h>
#include <vsg/io/stream.h>
#include <vsg/state/ViewportState.h>
#include <vsg/vk/State.h>
#include <vsg/core/visit.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/nodes/LOD.h>
#include <vsg/nodes/Transform.h>
#include <vsg/utils/ComputeBounds.h>

#include <components/vsgutil/nodepath.hpp>

#include "bounds.hpp"
#include "group.hpp"

//#define CHECK_CULL_NODES

namespace vsgUtil
{
    class ComputeAllBounds : public vsg::ComputeBounds
    {
    public:
        ComputeAllBounds() { overrideMask = vsg::MASK_ALL; }
    };

    vsg::dsphere getBounds(vsg::ref_ptr<vsg::Node> node)
    {
        return toSphere(vsg::visit<ComputeAllBounds>(node).bounds);
    }

    vsg::ref_ptr<vsg::Node> createCullNode(vsg::ref_ptr<vsg::Node> child)
    {
        auto bounds = getBounds(child);
        if (!bounds.valid())
            return child;
        return ScopedCullNode::create(bounds, child);
    }

    vsg::ref_ptr<vsg::Node> createCullNode(vsg::Group::Children& children)
    {
        if (children.size() == 1)
            return createCullNode(children[0]);
        auto bounds = vsg::visit<ComputeAllBounds>(children).bounds;
        if (!bounds.valid())
            return moveChildren<vsg::Group>(children);
        return moveChildren<ScopedCullGroup>(children, toSphere(bounds));
    }

    namespace
    {
        // The rules of the CullScope being recorded. A command graph is recorded by a single thread, so they are kept
        // per thread.
        thread_local CullRules sRules;

        // Size in pixels: State::lodDistance is |z| / (P11 * scale / sqrt(2)), so radius / lodDistance is the diameter
        // in pixels divided by sqrt(2) * viewport height. The width matters too, because water textures are square and
        // use the projection of the frame.
        double minimumRatio(double pixelSize, double width, double height, const vsg::dmat4& projection)
        {
            const double x = projection[0][0] * width;
            const double y = projection[1][1] * height;
            const double scale = std::sqrt(x * x + y * y);
            if (scale <= 0.0)
                return 0.0;
            return pixelSize * std::abs(projection[1][1]) / scale;
        }

        bool behindPlane(const CullRules& rules, const vsg::dmat4& mv, const vsg::dsphere& sphere)
        {
            if (rules.planeCount == 0)
                return false;
            const auto& c = sphere.center;
            const double x = mv[0][0] * c.x + mv[1][0] * c.y + mv[2][0] * c.z + mv[3][0];
            const double y = mv[0][1] * c.x + mv[1][1] * c.y + mv[2][1] * c.z + mv[3][1];
            const double z = mv[0][2] * c.x + mv[1][2] * c.y + mv[2][2] * c.z + mv[3][2];
            double scale2 = -1.0;
            for (size_t n = 0; n < rules.planeCount; ++n)
            {
                const auto& p = rules.planes[n];
                const double distance = p.x * x + p.y * y + p.z * z + p.w;
                if (distance >= 0.0)
                    continue;
                if (scale2 < 0.0)
                    for (int i = 0; i < 3; ++i)
                        scale2 = std::max(scale2, mv[i][0] * mv[i][0] + mv[i][1] * mv[i][1] + mv[i][2] * mv[i][2]);
                const double normal2 = p.x * p.x + p.y * p.y + p.z * p.z;
                if (distance * distance > sphere.radius * sphere.radius * scale2 * normal2)
                    return true;
            }
            return false;
        }

        bool scopeActive()
        {
            return sRules.minimumRatio > 0.0 || sRules.planeCount > 0;
        }
    }

    const CullRules& activeCullRules()
    {
        return sRules;
    }

    bool isCulled(
        const CullRules& rules, const vsg::Frustum& frustum, const vsg::dmat4& modelview, const vsg::dsphere& sphere)
    {
        if (!frustum.intersect(sphere))
            return true;
        if (rules.minimumRatio > 0.0)
        {
            // The same as State::lodDistance
            const auto& lod = frustum.lodScale;
            const auto& c = sphere.center;
            const double distance = std::abs(lod[0] * c.x + lod[1] * c.y + lod[2] * c.z + lod[3]);
            if (sphere.radius < distance * rules.minimumRatio)
                return true;
        }
        return behindPlane(rules, modelview, sphere);
    }

    bool isCulled(vsg::RecordTraversal& visitor, const vsg::dsphere& sphere)
    {
        auto state = visitor.getState();
        return isCulled(sRules, state->currentFrustum(), state->modelviewMatrixStack.top(), sphere);
    }

    CullRules CullScope::rules(const vsg::dmat4& projection) const
    {
        CullRules result;
        if (pixelSize > 0.f && camera && camera->viewportState && !camera->viewportState->viewports.empty())
        {
            const auto& viewport = camera->viewportState->viewports.front();
            result.minimumRatio = minimumRatio(pixelSize, viewport.width, viewport.height, projection);
        }
        for (const auto& plane : clipPlanes)
            if (result.planeCount < CullRules::maxPlanes)
                result.planes[result.planeCount++] = plane;
        return result;
    }

    void CullScope::accept(vsg::RecordTraversal& visitor) const
    {
        const CullRules saved = sRules;
        sRules = rules(visitor.getState()->projectionMatrixStack.top());
        traverse(visitor);
        sRules = saved;
    }

    ScopedCullNode::ScopedCullNode(const vsg::dsphere& bound, vsg::Node* child)
        : Inherit(bound, child)
    {
    }

    ScopedCullNode::ScopedCullNode(const ScopedCullNode& rhs, const vsg::CopyOp& copyop)
        : Inherit(rhs, copyop)
    {
    }

    vsg::ref_ptr<vsg::Object> ScopedCullNode::clone(const vsg::CopyOp& copyop) const
    {
        return ScopedCullNode::create(*this, copyop);
    }

    void ScopedCullNode::accept(vsg::RecordTraversal& visitor) const
    {
        if (!scopeActive())
            visitor.apply(static_cast<const vsg::CullNode&>(*this));
        else if (!isCulled(visitor, bound))
            traverse(visitor);
    }

    ScopedCullGroup::ScopedCullGroup(const vsg::dsphere& bound)
        : Inherit(bound)
    {
    }

    ScopedCullGroup::ScopedCullGroup(const ScopedCullGroup& rhs, const vsg::CopyOp& copyop)
        : Inherit(rhs, copyop)
    {
    }

    vsg::ref_ptr<vsg::Object> ScopedCullGroup::clone(const vsg::CopyOp& copyop) const
    {
        return ScopedCullGroup::create(*this, copyop);
    }

    void ScopedCullGroup::accept(vsg::RecordTraversal& visitor) const
    {
        if (!scopeActive())
            visitor.apply(static_cast<const vsg::CullGroup&>(*this));
        else if (!isCulled(visitor, bound))
            traverse(visitor);
    }

#ifdef CHECK_CULL_NODES
    class CheckCullNodes : public vsg::Visitor
    {
    public:
        bool good = true;
        CheckCullNodes() { overrideMask = vsg::MASK_ALL; }
        void apply(vsg::Node& n) override { n.traverse(*this); }
        void apply(vsg::DepthSorted&) override {}
        void apply(vsg::CullNode&) override {}
        void apply(vsg::CullGroup&) override {}
        void apply(vsg::StateGroup& group) override
        {
            if (!group.prototypeArrayState)
            {
                auto bounds = vsg::visit<ComputeAllBounds>(&group).bounds;
                good = false;
                std::cerr << "!CheckCullNodes(" << bounds.min << " " << bounds.max << ")" << std::endl;
                group.traverse(*this);
            }
        }
        void apply(vsg::VertexIndexDraw& group) override
        {
            std::cerr << "(VertexIndexDraw)" << std::endl;
        }
    };
#endif

    class AddLeafCullNodes : public vsg::Visitor
    {
        vsgUtil::AccumulatePath<vsg::Transform*> mTransformPath;

    public:
        bool dryRun = false;
        int numCullNodes = 0;
        vsg::ref_ptr<vsg::Node> replaced;

        AddLeafCullNodes() { overrideMask = vsg::MASK_ALL; }
        // An empty node in place of a removed child
        void apply(vsg::Node&) override {}
        void setRequiresLocalFrustum()
        {
            if (!mTransformPath.path.empty())
                mTransformPath.path.back()->subgraphRequiresLocalFrustum = true;
        }
        void apply(vsg::DepthSorted& node) override
        {
            setRequiresLocalFrustum();
        }
        void apply(vsg::CullNode& node) override
        {
            setRequiresLocalFrustum();
            replaceChild(node.child);
        }
        void apply(vsg::CullGroup& node) override
        {
            setRequiresLocalFrustum();
            replaceChildren(node.children);
        }
        void apply(vsg::Transform& t) override
        {
            auto ppn = mTransformPath.pushPop(&t);
            applyGroup(t);
        }
        void apply(vsg::StateGroup& group) override
        {
            if (!group.prototypeArrayState)
            {
                if (dryRun)
                    ++numCullNodes;
                else
                {
                    auto created = createCullNode(vsg::ref_ptr{ &group });
                    if (created != &group)
                    {
                        setRequiresLocalFrustum();
                        replaced = created;
                    }
                }
            }
        }
        void apply(vsg::Group& group) override { applyGroup(group); }
        void apply(vsg::Switch& group) override { applyGroup(group); }
        void apply(vsg::LOD& group) override { applyGroup(group); }

        template <class Group>
        void applyGroup(Group& group)
        {
            replaceChildren(group.children);
        }

        template <class Children>
        void replaceChildren(Children& children)
        {
            for (auto& child : children)
                replaceChild(child);
        }

        void replaceChild(vsg::ref_ptr<vsg::Node>& n)
        {
            n->accept(*this);
            if (replaced)
            {
                n = replaced;
                replaced = {};
            }
        }
        void replaceChild(vsg::Switch::Child& c) { replaceChild(c.node); }
        void replaceChild(vsg::LOD::Child& c) { replaceChild(c.node); }
    };

    void addLeafCullNodes(vsg::ref_ptr<vsg::Node>& n, int minCount)
    {
        AddLeafCullNodes visitor;
        if (minCount > 1)
        {
            visitor.dryRun = true;
            n->accept(visitor);
            if (visitor.numCullNodes < minCount)
                return;
            visitor.dryRun = false;
        }
        n->accept(visitor);
        if (visitor.replaced)
            n = visitor.replaced;

#ifdef CHECK_CULL_NODES
        CheckCullNodes check;
        n->accept(check);
        if (!check.good)
            std::cerr << "(" << typeid(*n).name() << ")" << std::endl;
#endif
    }
}
