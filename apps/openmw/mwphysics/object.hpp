#ifndef OPENMW_MWPHYSICS_OBJECT_H
#define OPENMW_MWPHYSICS_OBJECT_H

#include "ptrholder.hpp"

#include <LinearMath/btTransform.h>
#include <osg/Node>

#include <components/misc/prefetch.hpp>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>
#include <mutex>
#include <utility>

namespace Resource
{
    class BulletShapeInstance;
}

namespace vsg
{
    class Transform;
}

namespace MWAnim
{
    class Object;
}

class btCollisionObject;
class btVector3;

namespace MWPhysics
{
    class PhysicsTaskScheduler;

    class Object final : public PtrHolder
    {
    public:
        Object(const MWWorld::Ptr& ptr, osg::ref_ptr<Resource::BulletShapeInstance> shapeInstance, int collisionType, PhysicsTaskScheduler* scheduler);
        ~Object() override;

        const Resource::BulletShapeInstance* getShapeInstance() const;
        void setScale(float scale);
        void setRotation(const osg::Quat& quat);
        void updatePosition();
        void commitPositionChange();
        btCollisionObject* getCollisionObject();
        const btCollisionObject* getCollisionObject() const;
        btTransform getTransform() const;
        /// Return solid flag. Not used by the object itself, true by default.
        bool isSolid() const;
        void setSolid(bool solid);
        bool isAnimated() const;
        /// @brief update object shape
        /// @return true if shape changed
        bool animateCollisionShapes();

        /// Returns true if the transform or the shape has changed since the last call
        bool hasChangedForNavigator() const
        {
            const std::uint32_t revision = mRevision.load(std::memory_order_acquire);
            return std::exchange(mNavigatorRevision, revision) != revision;
        }

        // Most animated objects don't move at all. These load the little data that is needed to find that out.
        void prefetch() const { Misc::prefetch(&mRevision); }
        void prefetchModel() const;

    private:
        std::atomic<std::uint32_t> mRevision {1};
        mutable std::uint32_t mNavigatorRevision = 0;
        std::uint32_t mPoseRevision = 0;
        // The model with the nodes of the animated shapes, it lives as long as this object
        MWAnim::Object* mModel = nullptr;
        bool mMovedByModel = true; // by a controller that always runs
        std::atomic<bool> mShapesOutdated {true};

        bool isMovedByModel() const;

        std::unique_ptr<btCollisionObject> mCollisionObject;
        osg::ref_ptr<Resource::BulletShapeInstance> mShapeInstance;
        using NodePath = std::vector<const vsg::Transform*>;
        std::map<int, NodePath> mRecIndexToNodePath;
        bool mSolid;
        btVector3 mScale;
        osg::Vec3f mPosition;
        osg::Quat mRotation;
        bool mScaleUpdatePending;
        bool mTransformUpdatePending;
        mutable std::mutex mPositionMutex;
        PhysicsTaskScheduler* mTaskScheduler;
    };
}

#endif
