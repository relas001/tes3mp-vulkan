#include "object.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <typeinfo>
#include <vector>

#include <vsg/app/RecordTraversal.h>
#include <vsg/lighting/Light.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/utils/ComputeBounds.h>
#include <vsg/utils/Intersector.h>

#include <components/animation/bones.hpp>
#include <components/animation/transform.hpp>
#include <components/misc/prefetch.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/cullnode.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenechange.hpp>
#include <components/vsgutil/scenegeneration.hpp>

#include "context.hpp"
#include "play.hpp"
#include "rootbound.hpp"
#include "transparentstategroup.hpp"

namespace
{
    bool sphereInBox(const vsg::dbox& box, const vsg::dsphere& sphere)
    {
        if (!box.valid())
            return false;
        for (int i = 0; i < 3; ++i)
        {
            if (sphere.center[i] - sphere.radius < box.min[i] || sphere.center[i] + sphere.radius > box.max[i])
                return false;
        }
        return true;
    }

    // Includes hidden branches
    class FindLight : public vsg::Inherit<vsg::ConstVisitor, FindLight>
    {
    public:
        bool found = false;
        FindLight() { overrideMask = vsg::MASK_ALL; }
        void apply(const vsg::Node& node) override
        {
            if (!found)
                node.traverse(*this);
        }
        void apply(const vsg::Light&) override { found = true; }
    };

    void expand(vsg::dsphere& sphere, const vsg::dsphere& other)
    {
        if (!sphere.valid())
        {
            sphere = other;
            return;
        }
        const double distance = vsg::length(other.center - sphere.center);
        if (distance + other.radius <= sphere.radius)
            return;
        if (distance + sphere.radius <= other.radius)
        {
            sphere = other;
            return;
        }
        const double radius = (distance + sphere.radius + other.radius) * 0.5;
        sphere.center += (other.center - sphere.center) * ((radius - sphere.radius) / distance);
        sphere.radius = radius;
    }

    // The ray of the game that is active now, see RayScope
    thread_local vsg::Intersector* sRay = nullptr;
    bool sRaySpheresCurrent = false;
    uint64_t sRaySpheresGeneration = 0;

    // The nodes below a root that can move. The root is not in the list, a reference to itself would keep it alive
    // forever.
    struct MovingList
    {
        std::vector<vsg::ref_ptr<Anim::Transform>> nodes;
        uint64_t generation = 0;
        const void* childData = nullptr;
        size_t childCount = 0;
        static constexpr size_t sChildNodes = 4;
        std::array<const vsg::Node*, sChildNodes> childNodes{};
        bool built = false;
    };

    // Collects hidden nodes too, they can be shown at any time
    class CollectMoving : public vsg::Visitor
    {
    public:
        std::vector<vsg::ref_ptr<Anim::Transform>>& moving;

        explicit CollectMoving(std::vector<vsg::ref_ptr<Anim::Transform>>& m)
            : moving(m)
        {
            overrideMask = vsg::MASK_ALL;
        }

        void apply(vsg::Node& node) override { node.traverse(*this); }
        void apply(vsg::StateGroup& group) override
        {
            for (auto& child : group.children)
                child->accept(*this);
        }
        void apply(vsg::Command&) override {}
        void apply(vsg::Transform& transform) override
        {
            if (auto* node = transform.cast<Anim::Transform>())
            {
                if (node->mayMove)
                    moving.emplace_back(node);
            }
            transform.traverse(*this);
        }
    };

    // The root node of an object. It is tested against its bounding sphere before the transform gets calculated, both
    // while recording and for rays. Lights are collected during the traversal, so objects with a light are never
    // skipped.
    class ObjectRoot : public vsg::Inherit<Anim::Transform, ObjectRoot>
    {
    public:
        ObjectRoot() { mayMove = true; }
        ObjectRoot(const ObjectRoot& rhs, const vsg::CopyOp& copyop = {})
            : Inherit(rhs, copyop)
        {
        }
        vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& copyop = {}) const override
        {
            return ObjectRoot::create(*this, copyop);
        }

        using Inherit::accept;

        void accept(vsg::RecordTraversal& visitor) const override
        {
            if (!compiledForRecord())
                return;
            if (culledFor(visitor))
                return;
            markRecorded();
            visitor.apply(static_cast<const vsg::Transform&>(*this));
        }

        // The first frame this object can be recorded in. New objects are compiled little by little and must not
        // show up before that. 0 means always.
        mutable std::atomic<uint64_t> compiledFrame{ 0 };
        bool compiledForRecord() const
        {
            return Anim::sRecordFrame.load(std::memory_order_relaxed) >= compiledFrame.load(std::memory_order_relaxed);
        }

        // The last frame in which this object was not culled in at least one view
        mutable std::atomic<uint64_t> recordedFrame{ 0 };
        void markRecorded() const
        {
            const uint64_t frame = Anim::sRecordFrame.load(std::memory_order_relaxed);
            if (recordedFrame.load(std::memory_order_relaxed) != frame)
                recordedFrame.store(frame, std::memory_order_relaxed);
        }

        // Actors have no exact bounds, a loose sphere is good enough for them
        bool culledFor(vsg::RecordTraversal& visitor) const
        {
            vsg::dsphere sphere;
            return cullSphere(sphere) && vsgUtil::isCulled(visitor, sphere);
        }

        void accept(vsg::ConstVisitor& visitor) const override
        {
            // Comparing the pointer is a lot cheaper than a dynamic_cast
            if (sRay && &visitor == static_cast<vsg::ConstVisitor*>(sRay))
            {
                if (!rayMayHit(*sRay))
                    return;
            }
            else if (auto intersector = dynamic_cast<vsg::Intersector*>(&visitor))
            {
                vsg::dsphere sphere;
                if (parentBound(sphere) && !intersector->intersects(sphere))
                    return;
            }
            visitor.apply(static_cast<const Anim::Transform&>(*this));
        }

        // Runs once per frame in the update phase. Recording and rays only read the result.
        void refreshBound()
        {
            // The previous frame is still being recorded and reads the sphere, so it must never see a half finished
            // one
            vsg::dsphere sphere;
            const bool bounded = computeParentBound(sphere);
            if (bounded)
                mCache.sphere = sphere;
            mCache.state = bounded ? Cache::Bounded : Cache::Unbounded;
            if (mCache.state == Cache::Unbounded)
                updateLoose();
            mCache.translation = translation;
            mCache.rotation = rotation;
            mCache.scale = scale;
            mCache.childData = children.data();
            mCache.childCount = children.size();
            const size_t stored = std::min(children.size(), Cache::sChildNodes);
            for (size_t i = 0; i < stored; ++i)
                mCache.childNodes[i] = children[i].get();

            if (rayCell && !rayCell->unbounded && !rayCell->dirty.load(std::memory_order_relaxed))
            {
                vsg::dsphere ray;
                if (!raySphere(ray))
                    rayCell->spheres[rayIndex] = {};
                else if (sphereInBox(rayCell->box, ray))
                    rayCell->setSphere(rayIndex, ray);
                else // the object has left the box of its cell
                    rayCell->dirty.store(true, std::memory_order_relaxed);
            }
        }

        // Not copied
        MWAnim::RayCell* rayCell = nullptr;
        size_t rayIndex = 0;
        mutable MWAnim::BatchLink batchLink;

        // Returns false if there is nothing to hit
        bool raySphere(vsg::dsphere& out) const { return parentBound(out) || rayBound(out); }

        // Nothing has changed since the last refreshBound(). Bounds of the children only change if there are
        // controllers, see rootBoundUnchanged().
        bool boundCurrent() const
        {
            if (mCache.state == Cache::Unknown || mCache.childData != children.data()
                || mCache.childCount != children.size() || mCache.childCount > Cache::sChildNodes)
                return false;
            for (size_t i = 0; i < mCache.childCount; ++i)
                if (mCache.childNodes[i] != children[i].get())
                    return false;
            return std::memcmp(&mCache.translation, &translation, sizeof(translation)) == 0
                && std::memcmp(&mCache.rotation, &rotation, sizeof(rotation)) == 0
                && std::memcmp(&mCache.scale, &scale, sizeof(scale)) == 0;
        }

        void prefetch() const { Misc::prefetch(this, sizeof(ObjectRoot)); }
        void prefetchChildren() const { Misc::prefetch(children.data()); }

        bool cullSphere(vsg::dsphere& sphere) const { return parentBound(sphere) || looseBound(sphere); }

        // Stores the pose of the root and of everything that can move below it. Walking through the whole subtree
        // every frame is too slow, so the nodes are kept in a list until something in the scene changes.
        void publishMoving(uint64_t frame)
        {
            if (!mMoving)
                mMoving = std::make_unique<MovingList>();
            if (!movingCurrent())
                rebuildMoving();
            publishRecordMatrix(frame);
            const auto& nodes = mMoving->nodes;
            const size_t count = nodes.size();
            // Nodes and their slots are prefetched a few steps ahead
            auto prefetchNode = [](const Anim::Transform* transform) { Misc::prefetch(transform, 3 * Misc::sCacheLine); };
            for (size_t i = 0; i < std::min<size_t>(count, 8); ++i)
                prefetchNode(nodes[i].get());
            for (size_t i = 0; i < count; ++i)
            {
                if (i + 8 < count)
                    prefetchNode(nodes[i + 8].get());
                if (i + 4 < count)
                {
                    if (const auto* pose = nodes[i + 4]->recordPose.load(std::memory_order_relaxed))
                        Misc::prefetchWrite(&pose->slot[frame & 1]);
                }
                nodes[i]->publishRecordMatrix(frame);
            }
        }

    private:
        // Created with the first pose, static objects don't need it
        std::unique_ptr<MovingList> mMoving;

        bool movingCurrent() const
        {
            const MovingList& list = *mMoving;
            if (!list.built || list.generation != vsgUtil::sceneGeneration() || list.childData != children.data()
                || list.childCount != children.size())
                return false;
            const size_t stored = std::min(children.size(), MovingList::sChildNodes);
            for (size_t i = 0; i < stored; ++i)
                if (list.childNodes[i] != children[i].get())
                    return false;
            return true;
        }

        void rebuildMoving()
        {
            MovingList& list = *mMoving;
            list.generation = vsgUtil::sceneGeneration(); // read before the traversal, so a change in the meantime leads to another rebuild
            list.nodes.clear();
            CollectMoving collect(list.nodes);
            traverse(collect);
            list.childData = children.data();
            list.childCount = children.size();
            list.childNodes = {};
            const size_t stored = std::min(children.size(), MovingList::sChildNodes);
            for (size_t i = 0; i < stored; ++i)
                list.childNodes[i] = children[i].get();
            list.built = true;
        }

        // Objects without exact bounds: actors, lights, animations. Rays only need to know whether they can hit
        // anything at all.
        bool rayMayHit(vsg::Intersector& intersector) const
        {
            vsg::dsphere sphere;
            if (parentBound(sphere) || rayBound(sphere))
                return intersector.intersects(sphere);
            return true;
        }

        // Distance from the origin to the farthest corner of the bounds, negative if there is no geometry
        double childrenRadius() const
        {
            vsg::ComputeBounds bounds;
            bounds.overrideMask = vsg::MASK_ALL;
            for (const auto& child : children)
                child->accept(bounds);
            if (!bounds.bounds.valid())
                return -1.0;
            double radius = 0.0;
            const auto& b = bounds.bounds;
            for (int i = 0; i < 8; ++i)
            {
                const vsg::dvec3 corner(
                    (i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z);
                radius = std::max(radius, vsg::length(corner));
            }
            return radius;
        }

        double maxScale() const
        {
            double scale2 = 0.0;
            for (int i = 0; i < 3; ++i)
                scale2 = std::max(scale2, vsg::length2(vsg::dvec3(rotation[i])) * scale[i] * scale[i]);
            return std::sqrt(scale2);
        }

        // A sphere with enough room for all poses and for parts that get attached later
        vsg::dsphere looseSphere(double radius) const
        {
            return vsg::dsphere(vsg::dvec3(translation), radius * 2.0 * maxScale() + 256.0);
        }

        bool rayBound(vsg::dsphere& out) const
        {
            if (mRay.childData != children.data() || mRay.childCount != children.size())
            {
                mRay.radius = childrenRadius();
                mRay.childData = children.data();
                mRay.childCount = children.size();
            }
            if (mRay.radius < 0.0)
                return false;
            out = looseSphere(mRay.radius);
            return true;
        }

        struct RayCache
        {
            const void* childData = nullptr;
            size_t childCount = 0;
            double radius = -1.0;
        };
        mutable RayCache mRay;

        // The same for recording. The search for lights is repeated after every change of the scene, a torch can be
        // attached to a bone at any time.
        void updateLoose()
        {
            if (mLoose.childData != children.data() || mLoose.childCount != children.size())
            {
                mLoose.radius = childrenRadius();
                mLoose.childData = children.data();
                mLoose.childCount = children.size();
                mLoose.generation = 0;
            }
            const uint64_t generation = vsgUtil::sceneGeneration();
            if (mLoose.generation != generation)
            {
                FindLight findLight;
                for (const auto& child : children)
                    child->accept(findLight);
                mLoose.hasLight = findLight.found;
                mLoose.generation = generation;
            }
        }

        bool looseBound(vsg::dsphere& out) const
        {
            if (mLoose.hasLight || mLoose.radius < 0.0
                || mLoose.childData != children.data() || mLoose.childCount != children.size())
                return false;
            out = looseSphere(mLoose.radius);
            return true;
        }

        struct LooseCache
        {
            const void* childData = nullptr;
            size_t childCount = 0;
            double radius = -1.0;
            uint64_t generation = 0;
            bool hasLight = true; // don't cull before it was checked
        };
        LooseCache mLoose;

        struct Cache
        {
            enum State
            {
                Unknown,
                Bounded,
                Unbounded
            };
            State state = Unknown;
            vsg::dsphere sphere;
            vsg::vec3 translation;
            vsg::mat3 rotation;
            vsg::vec3 scale;
            const void* childData = nullptr;
            size_t childCount = 0;
            // A replaced child doesn't change the pointer to the data or the size
            static constexpr size_t sChildNodes = 4;
            std::array<const vsg::Node*, sChildNodes> childNodes{};
        };
        Cache mCache;

        // Bounds of all children in the space of the parent, false if one of them has none
        bool parentBound(vsg::dsphere& out) const
        {
            if (mCache.state != Cache::Unknown && mCache.childData == children.data()
                && mCache.childCount == children.size())
            {
                if (mCache.state == Cache::Unbounded)
                    return false;
                // The object has moved since then. Leave the cache alone, other threads may be reading it.
                if (std::memcmp(&mCache.translation, &translation, sizeof(translation)) == 0
                    && std::memcmp(&mCache.rotation, &rotation, sizeof(rotation)) == 0
                    && std::memcmp(&mCache.scale, &scale, sizeof(scale)) == 0)
                {
                    out = mCache.sphere;
                    return true;
                }
            }
            return computeParentBound(out);
        }

        bool computeParentBound(vsg::dsphere& out) const
        {
            if (children.empty())
                return false;
            vsg::dsphere local;
            for (const auto& child : children)
            {
                const vsg::dsphere* bound = nullptr;
                if (auto cullNode = child->cast<vsg::CullNode>())
                    bound = &cullNode->bound;
                else if (auto cullGroup = child->cast<vsg::CullGroup>())
                    bound = &cullGroup->bound;
                if (!bound || !bound->valid())
                    return false;
                expand(local, *bound);
            }
            // The same as Anim::Transform::t_transform
            const auto& c = local.center;
            out.center = vsg::dvec3(rotation[0]) * (scale[0] * c.x) + vsg::dvec3(rotation[1]) * (scale[1] * c.y)
                + vsg::dvec3(rotation[2]) * (scale[2] * c.z) + vsg::dvec3(translation);
            out.radius = local.radius * maxScale();
            return true;
        }
    };
}

namespace MWAnim
{
    Object::Object(const Context& ctx)
        : mContext(ctx)
    {
        mTransform = new ObjectRoot;
    }

    // The root of every Object is an ObjectRoot, see the constructor
    void refreshRootBound(Object& object)
    {
        static_cast<ObjectRoot*>(object.transform())->refreshBound();
    }

    void setRootPendingCompile(vsg::Node& root)
    {
        if (auto* objectRoot = dynamic_cast<ObjectRoot*>(&root))
            objectRoot->compiledFrame.store(std::numeric_limits<uint64_t>::max(), std::memory_order_relaxed);
    }

    void setRootCompiled(vsg::Node& root, uint64_t recordFrame)
    {
        if (auto* objectRoot = dynamic_cast<ObjectRoot*>(&root))
            objectRoot->compiledFrame.store(recordFrame, std::memory_order_relaxed);
    }

    bool rootOutsideRecord(const vsg::Node& root)
    {
        auto* objectRoot = dynamic_cast<const ObjectRoot*>(&root);
        return objectRoot && !objectRoot->compiledForRecord();
    }

    bool rootPendingCompile(const vsg::Node& root)
    {
        auto* objectRoot = dynamic_cast<const ObjectRoot*>(&root);
        return objectRoot
            && objectRoot->compiledFrame.load(std::memory_order_relaxed) == std::numeric_limits<uint64_t>::max();
    }

    void publishRootPose(Object& object, uint64_t frame)
    {
        static_cast<ObjectRoot*>(object.transform())->publishMoving(frame);
    }

    uint64_t rootRecordedFrame(const Object& object)
    {
        return static_cast<const ObjectRoot*>(object.transform())->recordedFrame.load(std::memory_order_relaxed);
    }

    bool rootCullSphere(const Object& object, vsg::dsphere& sphere)
    {
        return static_cast<const ObjectRoot*>(object.transform())->cullSphere(sphere);
    }

    void prefetchObject(const Object& object)
    {
        Misc::prefetch(&object, 2 * Misc::sCacheLine);
    }

    void prefetchRoot(const Object& object)
    {
        static_cast<const ObjectRoot*>(object.transform())->prefetch();
    }

    void prefetchRootChildren(const Object& object)
    {
        static_cast<const ObjectRoot*>(object.transform())->prefetchChildren();
    }

    bool isStatic(const Object& object)
    {
        // Derived classes and controllers can change the bounds at any time
        return typeid(object) == typeid(Object) && object.autoPlay.groups.empty();
    }

    bool rootBoundUnchanged(const Object& object)
    {
        return isStatic(object) && static_cast<const ObjectRoot*>(object.transform())->boundCurrent();
    }

    void setRootRayCell(vsg::Node& root, RayCell* cell)
    {
        if (auto objectRoot = dynamic_cast<ObjectRoot*>(&root))
            objectRoot->rayCell = cell;
    }

    void setRootRayIndex(vsg::Node& root, size_t index)
    {
        if (auto objectRoot = dynamic_cast<ObjectRoot*>(&root))
            objectRoot->rayIndex = index;
    }

    void setRaySpheresCurrent(bool current)
    {
        sRaySpheresCurrent = current;
        sRaySpheresGeneration = vsgUtil::sceneGeneration();
    }

    bool raySpheresCurrent()
    {
        return sRaySpheresCurrent && sRaySpheresGeneration == vsgUtil::sceneGeneration();
    }

    bool rootRaySphere(const vsg::Node& root, vsg::dsphere& sphere, bool& isRoot)
    {
        auto objectRoot = dynamic_cast<const ObjectRoot*>(&root);
        isRoot = objectRoot != nullptr;
        return objectRoot && objectRoot->raySphere(sphere);
    }

    bool isGameRay(const vsg::ConstVisitor& visitor)
    {
        return sRay && &visitor == static_cast<const vsg::ConstVisitor*>(sRay);
    }

    BatchLink* rootBatchLink(const vsg::Node& node)
    {
        if (typeid(node) != typeid(ObjectRoot))
            return nullptr;
        return &static_cast<const ObjectRoot&>(node).batchLink;
    }

    bool rootBatchOutdated(const Object& object)
    {
        const auto& root = *static_cast<const ObjectRoot*>(object.transform());
        return root.batchLink.state == BatchLink::Listed && !root.boundCurrent();
    }

    bool rootRecordCulled(const vsg::Node& root, vsg::RecordTraversal& visitor)
    {
        const auto& objectRoot = static_cast<const ObjectRoot&>(root);
        if (!objectRoot.compiledForRecord())
            return true;
        if (objectRoot.culledFor(visitor))
            return true;
        objectRoot.markRecorded();
        return false;
    }

    RayScope::RayScope(vsg::Intersector& intersector)
        : mPrevious(sRay)
    {
        sRay = &intersector;
    }

    RayScope::~RayScope()
    {
        sRay = mPrevious;
    }

    Object::~Object()
    {
        mContext.compileContext->detach(node());
    }

    vsg::ref_ptr<vsg::Node> Object::node()
    {
        return mTransform;
    }

    void Object::applyPose()
    {
        if (animation)
            animation->applyPose();
    }

    void Object::applyPoseTo(const Anim::Bone& bone)
    {
        applyPose();
    }

    bool Object::isControlled(const vsg::Object& node) const
    {
        for (const auto& group : autoPlay.groups)
            for (const auto& [controller, target] : group.controllers)
                if (target == &node)
                    return true;
        return false;
    }

    std::vector<const Anim::Transform*> Object::headTransform() const
    {
        if (!animation)
            return {};
        if (Anim::Bone* bone = animation->headBone())
            return worldTransform(*bone);
        return {};
    }

    Anim::Bone* Object::searchBone(const std::string& name)
    {
        if (animation)
            if (auto bone = animation->bones.search(name))
                return bone;
        return {};
    }

    std::vector<const Anim::Transform*> Object::worldTransform(const std::string& name) const
    {
        if (auto bone = const_cast<Object*>(this)->searchBone(name))
            return worldTransform(*bone);
        return {};
    }

    std::vector<const Anim::Transform*> Object::worldTransform(const Anim::Bone& bone) const
    {
        const_cast<Object*>(this)->applyPoseTo(bone);
        std::vector<const Anim::Transform*> path;
        path.reserve(bone.path.size() + 1);
        path.push_back(mTransform);
        std::copy(bone.path.begin(), bone.path.end(), std::back_inserter(path));
        return path;
    }

    vsg::StateGroup* Object::getOrCreateStateGroup()
    {
        if (!mStateGroup)
        {
            vsgUtil::beforeSceneChange("object state");
            mStateGroup = TransparentStateGroup::create();
            for (auto& child : mTransform->children)
                if (std::find(mEffectNodes.begin(), mEffectNodes.end(), child) == mEffectNodes.end())
                    mStateGroup->addChild(child);
            mTransform->children = { mStateGroup };
            for (auto& effect : mEffectNodes)
                mTransform->addChild(effect);
        }
        return mStateGroup.get();
    }

    void Object::addEffectNode(vsg::ref_ptr<vsg::Node> node)
    {
        mEffectNodes.push_back(node);
        mTransform->addChild(node);
    }

    void Object::removeEffectNode(const vsg::ref_ptr<vsg::Node>& node)
    {
        std::erase(mEffectNodes, node);
        vsgUtil::removeChild(mTransform.get(), node);
    }

    vsg::StateGroup* Object::getStateGroup()
    {
        return mStateGroup;
    }

    vsg::Group* Object::skeletonParent()
    {
        if (mObjectRoot)
            return mObjectRoot.get();
        return nodeToAddChildrenTo();
    }

    void Object::setObjectRoot(vsg::Group* root)
    {
        vsgUtil::beforeSceneChange("object root");
        mObjectRoot = root;
        nodeToAddChildrenTo()->addChild(mObjectRoot);
    }

    vsg::Group* Object::nodeToAddChildrenTo()
    {
        if (mStateGroup)
            return mStateGroup.get();
        return mTransform.get();
    }
}
