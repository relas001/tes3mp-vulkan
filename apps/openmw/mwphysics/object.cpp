#include "object.hpp"
#include "mtphysics.hpp"

#include <vsg/maths/transform.h>
#include <vsg/nodes/Transform.h>

#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/mwanimation/object.hpp>
#include <components/mwanimation/play.hpp>
#include <components/resource/bulletshape.hpp>
#include <components/misc/convert.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/id.hpp>
#include <components/vsgutil/nodepath.hpp>
#include <components/vsgutil/traverse.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include <BulletCollision/CollisionShapes/btCompoundShape.h>
#include <BulletCollision/CollisionDispatch/btCollisionObject.h>

#include <LinearMath/btTransform.h>

namespace
{
    // Finds a node by its NIF record index. The path starts below the root transform of the object because
    // the child shapes are relative to it.
    class GetNodePath : public vsgUtil::SearchPath<const vsg::Transform*>, public vsgUtil::TConstTraverse<vsg::Node>
    {
    public:
        int needle{};
        // RootCollisionNode is hidden behind a switch
        GetNodePath() { overrideMask = vsg::MASK_ALL; }
        using vsg::ConstVisitor::apply;
        void apply(const vsg::Transform& node) override
        {
            auto ppn = pushPop(&node);
            auto id = vsgUtil::ID::get(node);
            if (id && id->id == needle)
                foundPath = this->path;
            else
                traverseNode(node, *this);
        }
    };
}

namespace MWPhysics
{
    Object::Object(const MWWorld::Ptr& ptr, osg::ref_ptr<Resource::BulletShapeInstance> shapeInstance, int collisionType, PhysicsTaskScheduler* scheduler)
        : mShapeInstance(shapeInstance)
        , mSolid(true)
        , mTaskScheduler(scheduler)
    {
        mPtr = ptr;

        mCollisionObject = std::make_unique<btCollisionObject>();
        mCollisionObject->setCollisionShape(shapeInstance->getCollisionShape());

        mCollisionObject->setUserPointer(this);

        setScale(ptr.getCellRef().getScale());
        setRotation(ptr.getRefData().getNodeRotation());
        updatePosition();
        commitPositionChange();

        mTaskScheduler->addCollisionObject(mCollisionObject.get(), collisionType, CollisionType_Actor|CollisionType_HeightMap|CollisionType_Projectile);
    }

    Object::~Object()
    {
        mTaskScheduler->removeCollisionObject(mCollisionObject.get());
    }

    const Resource::BulletShapeInstance* Object::getShapeInstance() const
    {
        return mShapeInstance.get();
    }

    void Object::setScale(float scale)
    {
        std::unique_lock<std::mutex> lock(mPositionMutex);
        mScale = { scale,scale,scale };
        mScaleUpdatePending = true;
        ++mRevision;
    }

    void Object::setRotation(const osg::Quat& quat)
    {
        std::unique_lock<std::mutex> lock(mPositionMutex);
        mRotation = quat;
        mTransformUpdatePending = true;
        ++mRevision;
    }

    void Object::updatePosition()
    {
        std::unique_lock<std::mutex> lock(mPositionMutex);
        mPosition = mPtr.getRefData().getPosition().asVec3();
        mTransformUpdatePending = true;
        ++mRevision;
    }

    void Object::commitPositionChange()
    {
        std::unique_lock<std::mutex> lock(mPositionMutex);
        if (mScaleUpdatePending)
        {
            mShapeInstance->setLocalScaling(mScale);
            mScaleUpdatePending = false;
            mShapesOutdated = true;
            ++mRevision;
        }
        if (mTransformUpdatePending)
        {
            btTransform trans;
            trans.setOrigin(Misc::Convert::toBullet(mPosition));
            trans.setRotation(Misc::Convert::toBullet(mRotation));
            mCollisionObject->setWorldTransform(trans);
            mTransformUpdatePending = false;
        }
    }

    btCollisionObject* Object::getCollisionObject()
    {
        return mCollisionObject.get();
    }

    const btCollisionObject* Object::getCollisionObject() const
    {
        return mCollisionObject.get();
    }

    btTransform Object::getTransform() const
    {
        std::unique_lock<std::mutex> lock(mPositionMutex);
        btTransform trans;
        trans.setOrigin(Misc::Convert::toBullet(mPosition));
        trans.setRotation(Misc::Convert::toBullet(mRotation));
        return trans;
    }

    bool Object::isSolid() const
    {
        return mSolid;
    }

    void Object::setSolid(bool solid)
    {
        mSolid = solid;
    }

    bool Object::isAnimated() const
    {
        return !mShapeInstance->mAnimatedShapes.empty();
    }

    void Object::prefetchModel() const
    {
        if (mModel)
            Misc::prefetch(&mModel->poseRevision);
    }

    bool Object::isMovedByModel() const
    {
        if (!mModel || (mModel->animation && !mModel->animation->isPoseDeferred()))
            return true;
        for (const auto& [index, path] : mRecIndexToNodePath)
            for (const vsg::Transform* node : path)
                if (mModel->isControlled(*node))
                    return true;
        return false;
    }

    bool Object::animateCollisionShapes()
    {
        if (mShapeInstance->mAnimatedShapes.empty())
            return false;

        assert (mShapeInstance->getCollisionShape()->isCompound());

        if (!mModel)
            mModel = MWBase::Environment::get().getWorld()->getAnimation(mPtr);

        const bool outdated = mShapesOutdated.load(std::memory_order_acquire);
        if (outdated)
            mShapesOutdated = false;
        if (mModel)
        {
            // Nothing has moved since the last call
            if (!outdated && !mMovedByModel && mPoseRevision == mModel->poseRevision)
                return false;
            mPoseRevision = mModel->poseRevision;
            mModel->applyPose();
        }
        bool changed = outdated;

        btCompoundShape* compound = static_cast<btCompoundShape*>(mShapeInstance->getCollisionShape());
        for (const auto& [recIndex, shapeIndex] : mShapeInstance->mAnimatedShapes)
        {
            auto nodePathFound = mRecIndexToNodePath.find(recIndex);
            if (nodePathFound == mRecIndexToNodePath.end())
            {
                GetNodePath visitor;
                visitor.needle = static_cast<int>(recIndex);
                if (mModel)
                    mModel->transform()->traverse(visitor);
                if (visitor.foundPath.empty())
                {
                    Log(Debug::Warning) << "Warning: animateCollisionShapes can't find node " << recIndex << " for " << mPtr.getCellRef().getRefId();

                    // Remove nonexistent nodes from animated shapes map and early out
                    mShapeInstance->mAnimatedShapes.erase(recIndex);
                    mShapesOutdated = true;
                    return false;
                }
                nodePathFound = mRecIndexToNodePath.emplace(recIndex, visitor.foundPath).first;
            }

            const NodePath& nodePath = nodePathFound->second;
            osg::Matrixf matrix = toOsg(vsg::mat4(vsg::computeTransform(nodePath)));
            matrix.orthoNormalize(matrix);

            btTransform transform;
            transform.setOrigin(Misc::Convert::toBullet(matrix.getTrans()) * compound->getLocalScaling());
            for (int i=0; i<3; ++i)
                for (int j=0; j<3; ++j)
                    transform.getBasis()[i][j] = matrix(j,i); // NB column/row major difference

            // Note: we can not apply scaling here for now since we treat scaled shapes
            // as new shapes (btScaledBvhTriangleMeshShape) with 1.0 scale for now
            if (!(transform == compound->getChildTransform(shapeIndex)))
            {
                compound->updateChildTransform(shapeIndex, transform);
                changed = true;
            }
        }
        if (outdated)
            mMovedByModel = isMovedByModel();
        if (changed)
            ++mRevision;
        return changed;
    }
}
