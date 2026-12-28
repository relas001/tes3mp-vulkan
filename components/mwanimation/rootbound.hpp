#ifndef VSGOPENMW_MWANIMATION_ROOTBOUND_H
#define VSGOPENMW_MWANIMATION_ROOTBOUND_H

#include <atomic>
#include <cstdint>
#include <vector>

#include <vsg/maths/box.h>
#include <vsg/maths/sphere.h>
#include <vsg/nodes/Node.h>

namespace vsg
{
    class ConstVisitor;
    class Intersector;
    class RecordTraversal;
}

namespace MWAnim
{
    class Object;

    // Recalculates the bounds of the root node, has to be called after Object::update. Every object may only be
    // updated by one thread, recording and rays just read the result.
    void refreshRootBound(Object& object);

    // Stores the pose of the object for the recording thread, see Anim::Transform::recordPose
    void publishRootPose(Object& object, uint64_t frame);

    // New objects are compiled over several frames. Until then the root is not recorded. setRootCompiled() makes it
    // available from the given frame on.
    void setRootPendingCompile(vsg::Node& root);
    void setRootCompiled(vsg::Node& root, uint64_t recordFrame);
    bool rootPendingCompile(const vsg::Node& root);
    // The frame that is being recorded doesn't use this object, so its nodes can be changed without waiting
    bool rootOutsideRecord(const vsg::Node& root);

    // The last frame in which the object was not culled in at least one view, 0 if there was none. rootCullSphere()
    // returns the sphere that is used for culling, or false if the object is never culled.
    uint64_t rootRecordedFrame(const Object& object);
    bool rootCullSphere(const Object& object, vsg::dsphere& sphere);

    // False for objects with animations or controllers, they have to be updated in every frame
    bool isStatic(const Object& object);
    // True for static objects that have not moved since the last refreshRootBound(). There is no need to update
    // them.
    bool rootBoundUnchanged(const Object& object);
    // Prefetch the object, then its root, then the list of children. Each step needs the address from the previous
    // one.
    void prefetchObject(const Object& object);
    void prefetchRoot(const Object& object);
    void prefetchRootChildren(const Object& object);

    // A box around everything a ray can hit in a cell, see ObjectCellSwitch in scene.cpp. It becomes dirty when an
    // object is added, removed, or leaves the box. Rays run after the objects were updated, so the box is up to
    // date by then.
    struct RayCell
    {
        std::atomic<bool> dirty{ true };
        bool unbounded = false; // there are nodes other than objects, never skip the cell
        vsg::dbox box;

        // The spheres of all children side by side, so that a ray doesn't have to look at every object. The objects
        // write their own ones in refreshRootBound().
        struct Sphere
        {
            float x = 0.f, y = 0.f, z = 0.f; // relative to the origin
            float radius = -1.f; // negative if there is nothing to hit
        };
        vsg::dvec3 origin;
        std::vector<Sphere> spheres;

        void setSphere(size_t index, const vsg::dsphere& sphere)
        {
            const vsg::dvec3 center = sphere.center - origin;
            // Some room for rounding errors, the object itself is tested exactly
            spheres[index] = { static_cast<float>(center.x), static_cast<float>(center.y),
                static_cast<float>(center.z), static_cast<float>(sphere.radius * 1.0001 + 0.1) };
        }
    };
    // May be null
    void setRootRayCell(vsg::Node& root, RayCell* cell);
    void setRootRayIndex(vsg::Node& root, size_t index);
    // Returns false if there is nothing to hit
    bool rootRaySphere(const vsg::Node& root, vsg::dsphere& sphere, bool& isRoot);
    // All objects have been updated and nothing has moved since then, so the spheres of the cells can be used. Only
    // for the main thread.
    void setRaySpheresCurrent(bool current);
    bool raySpheresCurrent();
    bool isGameRay(const vsg::ConstVisitor& visitor);

    // MWRender::StaticBatches draws most objects from its own lists, so it has to know when one of them has moved or
    // changed. Only the main thread may change the link, and not while the objects are being updated.
    struct BatchLink
    {
        enum State : uint8_t
        {
            Waiting, // recorded as usual until it gets into a list
            Listed,
            Unsuitable // always recorded as usual
        };
        void* owner = nullptr;
        uint32_t chunk = 0;
        uint32_t index = 0;
        State state = Waiting;
    };
    // Null if the node is not the root of an object
    BatchLink* rootBatchLink(const vsg::Node& node);
    // The object is in a list and has moved or got other children since the last refreshRootBound()
    bool rootBatchOutdated(const Object& object);
    // The same as recording the root node would do. Expects a node with a batch link.
    bool rootRecordCulled(const vsg::Node& root, vsg::RecordTraversal& visitor);

    // Marks a ray of the game while it exists, so that the root nodes can recognize it without a dynamic_cast
    class RayScope
    {
    public:
        explicit RayScope(vsg::Intersector& intersector);
        ~RayScope();
        RayScope(const RayScope&) = delete;
        RayScope& operator=(const RayScope&) = delete;

    private:
        vsg::Intersector* mPrevious;
    };
}

#endif
