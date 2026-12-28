#ifndef VSGOPENMW_VSGUTIL_CULLNODE_H
#define VSGOPENMW_VSGUTIL_CULLNODE_H

#include <array>
#include <vector>

#include <vsg/app/Camera.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/Group.h>

namespace vsg
{
    struct Frustum;
}

namespace vsgUtil
{
    vsg::dsphere getBounds(vsg::ref_ptr<vsg::Node> node);

    vsg::ref_ptr<vsg::Node> createCullNode(vsg::ref_ptr<vsg::Node> node);

    // Moves children into CullNode or CullGroup.
    vsg::ref_ptr<vsg::Node> createCullNode(vsg::Group::Children& children);

    /*
     * Decorates StateGroups with a CullNode, if appropriate, and sets the subgraphRequiresLocalFrustum of any parent transforms to true.
     * The minCount parameter can be used to avoid adding a CullNode at the leaf level when there is only a single leaf.
     * In that case, it's more efficient to add a CullNode as the root node of the graph.
     */
    void addLeafCullNodes(vsg::ref_ptr<vsg::Node>& node, int minCount=0);

    // What a CullScope adds to the test against the view frustum
    struct CullRules
    {
        static constexpr size_t maxPlanes = 5;

        double minimumRatio = 0.0; // of the radius to State::lodDistance, 0 to disable
        size_t planeCount = 0;
        std::array<vsg::dvec4, maxPlanes> planes; // in view space
    };

    // Extra culling for everything below a CullScope: objects that are too small on screen or behind a clip plane
    // are skipped. Only for nodes made by createCullNode and for object roots, other nodes and views without a
    // scope use the view frustum alone.
    class CullScope : public vsg::Inherit<vsg::Group, CullScope>
    {
    public:
        // Smallest size on screen in pixels, 0 to disable
        float pixelSize = 0.f;
        // The size depends on its viewport and projection
        vsg::ref_ptr<vsg::Camera> camera;
        // In view space, everything with dot(plane, p) < 0 is culled. Not more than CullRules::maxPlanes.
        std::vector<vsg::dvec4> clipPlanes;

        CullRules rules(const vsg::dmat4& projection) const;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    // The rules of the CullScope this thread is recording
    const CullRules& activeCullRules();

    // Whether the sphere can be skipped, in the space being recorded
    bool isCulled(vsg::RecordTraversal& visitor, const vsg::dsphere& sphere);

    // The same without a traversal. The sphere, the frustum and the modelview matrix belong to the same space.
    bool isCulled(const CullRules& rules, const vsg::Frustum& frustum, const vsg::dmat4& modelview, const vsg::dsphere& sphere);

    // Cull nodes that follow the rules of the CullScope around them
    class ScopedCullNode : public vsg::Inherit<vsg::CullNode, ScopedCullNode>
    {
    public:
        ScopedCullNode(const vsg::dsphere& bound, vsg::Node* child);
        ScopedCullNode(const ScopedCullNode& rhs, const vsg::CopyOp& copyop = {});

        // vsg::CullNode::clone would create a plain vsg::CullNode
        vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& copyop = {}) const override;
        void accept(vsg::RecordTraversal& visitor) const override;
    };

    class ScopedCullGroup : public vsg::Inherit<vsg::CullGroup, ScopedCullGroup>
    {
    public:
        explicit ScopedCullGroup(const vsg::dsphere& bound);
        ScopedCullGroup(const ScopedCullGroup& rhs, const vsg::CopyOp& copyop = {});

        vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& copyop = {}) const override;
        void accept(vsg::RecordTraversal& visitor) const override;
    };
}

#endif
