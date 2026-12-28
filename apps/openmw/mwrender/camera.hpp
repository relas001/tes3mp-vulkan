#ifndef GAME_MWRENDER_CAMERA_H
#define GAME_MWRENDER_CAMERA_H

#include <optional>
#include <string>

#include <osg/Matrix>
#include <osg/Vec3>
#include <osg/Vec3d>
#include <osg/ref_ptr>
#include <vsg/core/ref_ptr.h>

#include "../mwworld/ptr.hpp"

namespace vsg
{
    class LookAt;
}
namespace Anim
{
    class Transform;
}
namespace MWRender
{
    class Player;

    /// \brief Camera control
    class Camera
    {
    public:
        enum class Mode : int
        {
            Static = 0,
            FirstPerson = 1,
            ThirdPerson = 2,
            Vanity = 3,
            Preview = 4,
            // Preview mode while the player stands still, see "preview if stand still"
            StandingPreview = 5
        };

        Camera();
        ~Camera();

        /// Attach camera to object
        void attachTo(const MWWorld::Ptr& ptr) { mTrackingPtr = ptr; }
        MWWorld::Ptr getTrackingPtr() const { return mTrackingPtr; }

        void setFocalPointTransitionSpeed(float v) { mFocalPointTransitionSpeedCoef = v; }
        float getFocalPointTransitionSpeed() const { return mFocalPointTransitionSpeedCoef; }
        void setFocalPointTargetOffset(const osg::Vec2d& v);
        osg::Vec2d getFocalPointTargetOffset() const { return mFocalPointTargetOffset; }
        void instantTransition();
        void showCrosshair(bool v) { mShowCrosshair = v; }
        // Moves the camera farther away from a running player and if it looks up from below
        void enableDynamicCameraDistance(bool v) { mDynamicCameraDistanceEnabled = v; }

        void updateCamera(vsg::LookAt& lookAt);

        // The view after a mouse movement that the game has not processed yet. Used right before a frame is
        // recorded to reduce the input delay, the camera itself doesn't change. Returns false if the view would
        // stay the same.
        bool latchedView(float x, float y, vsg::LookAt& lookAt) const;

        /// Reset to defaults
        void reset() { setMode(Mode::FirstPerson); }

        void rotateCameraToTrackingPtr();

        float getPitch() const { return mPitch; }
        float getYaw() const { return mYaw; }
        float getRoll() const { return mRoll; }

        void setPitch(float angle, bool force = false);
        void setYaw(float angle, bool force = false);
        void setRoll(float angle) { mRoll = angle; }

        float getExtraPitch() const { return mExtraPitch; }
        float getExtraYaw() const { return mExtraYaw; }
        float getExtraRoll() const { return mExtraRoll; }
        void setExtraPitch(float angle) { mExtraPitch = angle; }
        void setExtraYaw(float angle) { mExtraYaw = angle; }
        void setExtraRoll(float angle) { mExtraRoll = angle; }

        bool isFirstPerson() const { return mMode == Mode::FirstPerson; }
        bool isNearest() const { return mIsNearest; }

        /// @param Force view mode switch, even if currently not allowed by the animation.
        void toggleViewMode(bool force = false);
        bool toggleVanityMode(bool enable);
        void togglePreviewMode(bool enable);
        void allowVanityMode(bool allow);

        void rotateCamera(float pitch, float yaw, bool adjust);

        // Zooming in further than the nearest position switches to first person
        void adjustCameraDistance(float delta);

        void applyDeferredPreviewRotationToPlayer(float dt);
        void disableDeferredPreviewRotation() { mDeferredRotationDisabled = true; }

        /// \brief Lowers the camera for sneak.
        void setSneakOffset(float offset);

        void processViewChange();

        void update(float duration, bool paused = false);

        float getCameraDistance() const { return isFirstPerson() ? 0.f : mCameraDistance; }
        void setPreferredCameraDistance(float v) { mPreferredCameraDistance = v; }

        void setAnimation(Player* anim);

        osg::Vec3d getTrackedPosition() const { return mTrackedPosition; }
        const osg::Vec3d& getPosition() const { return mPosition; }
        void setStaticPosition(const osg::Vec3d& pos);

        bool isVanityOrPreviewModeEnabled() const
        {
            return mMode == Mode::Vanity || mMode == Mode::Preview || mMode == Mode::StandingPreview;
        }
        Mode getMode() const { return mMode; }
        std::optional<Mode> getQueuedMode() const { return mQueuedMode; }
        void setMode(Mode mode, bool force = true);

        void allowCharacterDeferredRotation(bool v) { mDeferredRotationAllowed = v; }
        void calculateDeferredRotation();
        void setFirstPersonOffset(const osg::Vec3f& v) { mFirstPersonOffset = v; }
        osg::Vec3f getFirstPersonOffset() const { return mFirstPersonOffset; }

        int getCollisionType() const { return mCollisionType; }
        void setCollisionType(int collisionType) { mCollisionType = collisionType; }

        const osg::Matrixf& getViewMatrix() const { return mViewMatrix; }

    private:
        MWWorld::Ptr mTrackingPtr;
        std::vector<vsg::ref_ptr<const Anim::Transform>> mTrackingPath;
        osg::Vec3d mTrackedPosition;
        float mHeightScale;
        int mCollisionType;

        Player* mAnimation;

        // Always 'true' if mMode == `FirstPerson`. Also it is 'true' in `Vanity` or `Preview` modes if
        // the camera should return to `FirstPerson` view after it.
        bool mFirstPersonView;

        Mode mMode;
        std::optional<Mode> mQueuedMode;
        bool mVanityAllowed;
        bool mStandingPreviewAllowed;
        bool mDeferredRotationAllowed;

        bool mProcessViewChange;

        float mHeight;
        float mPitch, mYaw, mRoll;
        float mExtraPitch = 0, mExtraYaw = 0, mExtraRoll = 0;
        bool mLockPitch = false, mLockYaw = false;
        osg::Vec3d mPosition;
        osg::Matrixf mViewMatrix;

        float mCameraDistance, mPreferredCameraDistance;
        float mMaxNextCameraDistance = 800.f;
        float mNearest = 30.f;
        float mFurthest = 800.f;
        bool mIsNearest = false;

        osg::Vec3f mFirstPersonOffset{ 0, 0, 0 };

        osg::Vec2d mFocalPointCurrentOffset;
        osg::Vec2d mFocalPointTargetOffset;
        float mFocalPointTransitionSpeedCoef;
        bool mSkipFocalPointTransition;

        // This fields are used to make focal point transition smooth if previous transition was not finished.
        float mPreviousTransitionInfluence;
        osg::Vec2d mFocalPointTransitionSpeed;
        osg::Vec2d mPreviousTransitionSpeed;
        osg::Vec2d mPreviousExtraOffset;

        float mSmoothedSpeed = 0.f;
        float mZoomOutWhenMoveCoef;
        bool mDynamicCameraDistanceEnabled = false;
        bool mShowCrosshair;

        bool mHeadBobbingEnabled;
        float mHeadBobbingStep;
        float mHeadBobbingHeight;
        float mHeadBobbingMaxRoll;
        float mHeadBobbingOffset = 0.f;
        float mHeadBobbingWeight = 0.f; // Value from 0 to 1 for smooth enabling/disabling.
        float mTotalMovement = 0.f; // Needed for head bobbing.
        void updateHeadBobbing(float duration);

        // False while an attack or another important animation is playing
        bool upperBodyReady() const;
        void updateStandingPreviewMode();
        float getCameraDistanceCorrection(float pitch) const;

        osg::Vec3d calculateTrackedPosition() const;
        osg::Vec3d calculateFirstPersonPosition(const osg::Vec3d& trackedPosition, float yaw) const;
        osg::Vec3d getFocalPointOffset(float yaw) const;
        osg::Vec3d calculateThirdPersonPosition(float yaw, float pitch, float& distance) const;
        void updateFocalPointOffset(float duration);
        void updatePosition();

        // Used to rotate player to the direction of view after exiting preview or vanity mode.
        osg::Vec3f mDeferredRotation;
        bool mDeferredRotationDisabled;
    };
}

#endif
