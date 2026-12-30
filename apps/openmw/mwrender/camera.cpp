#include "camera.hpp"

#include <cmath>

#include <osg/Math>

#include <vsg/app/ViewMatrix.h>

#include <components/animation/transform.hpp>
#include <components/misc/mathutil.hpp>
#include <components/mwanimation/object.hpp>
#include <components/mwanimation/play.hpp>
#include <components/settings/settings.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/computetransform.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/windowmanager.hpp"
#include "../mwbase/world.hpp"

#include "../mwmechanics/character.hpp"
#include "../mwmechanics/creaturestats.hpp"
#include "../mwmechanics/drawstate.hpp"
#include "../mwmechanics/movement.hpp"

#include "../mwphysics/raycasting.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/ptr.hpp"
#include "../mwworld/refdata.hpp"

#include "player.hpp"

namespace MWRender
{

    Camera::Camera()
        : mHeightScale(1.f)
        // Only informative, castSphere always collides with these types in 0.47
        , mCollisionType(MWPhysics::CollisionType_World | MWPhysics::CollisionType_Door
              | MWPhysics::CollisionType_HeightMap)
        , mAnimation(nullptr)
        , mFirstPersonView(true)
        , mMode(Mode::FirstPerson)
        , mVanityAllowed(true)
        , mStandingPreviewAllowed(Settings::Manager::getBool("preview if stand still", "Camera"))
        , mDeferredRotationAllowed(Settings::Manager::getBool("deferred preview rotation", "Camera"))
        , mProcessViewChange(false)
        , mHeight(124.f)
        , mPitch(0.f)
        , mYaw(0.f)
        , mRoll(0.f)
        , mCameraDistance(Settings::Manager::getFloat("third person camera distance", "Camera"))
        , mPreferredCameraDistance(mCameraDistance)
        , mFocalPointCurrentOffset(osg::Vec2d())
        , mFocalPointTargetOffset(osg::Vec2d())
        , mFocalPointTransitionSpeedCoef(1.f)
        , mSkipFocalPointTransition(true)
        , mPreviousTransitionInfluence(0.f)
        , mZoomOutWhenMoveCoef(Settings::Manager::getFloat("zoom out when move coef", "Camera"))
        , mShowCrosshair(Settings::Manager::getBool("crosshair in third person", "Camera"))
        , mHeadBobbingEnabled(Settings::Manager::getBool("head bobbing", "Camera"))
        , mHeadBobbingStep(std::max(1.f, Settings::Manager::getFloat("head bobbing step", "Camera")))
        , mHeadBobbingHeight(Settings::Manager::getFloat("head bobbing height", "Camera"))
        , mHeadBobbingMaxRoll(osg::DegreesToRadians(Settings::Manager::getFloat("head bobbing roll", "Camera")))
        , mDeferredRotation(osg::Vec3f())
        , mDeferredRotationDisabled(false)
    {
    }

    Camera::~Camera() {}

    osg::Vec3d Camera::calculateTrackedPosition() const
    {
        if (mTrackingPtr.isEmpty())
            return osg::Vec3d();
        // if (usingDoubleTransformInMwrenderObject) vsg::computeTransform(
        auto res = vsgUtil::computePosition(mTrackingPath);
        if (mMode != Mode::FirstPerson)
            res.z += mHeight * mHeightScale;
        return { res.x, res.y, res.z };
    }

    osg::Vec3d Camera::getFocalPointOffset(float yaw) const
    {
        osg::Vec3d offset;
        offset.x() = mFocalPointCurrentOffset.x() * cos(yaw);
        offset.y() = mFocalPointCurrentOffset.x() * sin(yaw);
        offset.z() = mFocalPointCurrentOffset.y();
        return offset;
    }

    namespace
    {
        void setLookAt(vsg::LookAt& lookAt, const osg::Vec3d& position, float yaw, float pitch, float roll)
        {
            auto orient = vsg::quat(roll, vsg::vec3(0, 1, 0)) * vsg::quat(pitch, vsg::vec3(1, 0, 0))
                * vsg::quat(yaw, vsg::vec3(0, 0, 1));
            auto forward = orient * vsg::vec3(0, 1, 0);
            auto up = orient * vsg::vec3(0, 0, 1);
            lookAt.eye = toVsg(position);
            lookAt.center = toVsg(position) + vsg::dvec3(forward);
            lookAt.up = vsg::dvec3(up);
        }
    }

    void Camera::updateCamera(vsg::LookAt& lookAt)
    {
        setLookAt(lookAt, mPosition, mYaw + mExtraYaw, mPitch + mExtraPitch, mRoll + mExtraRoll);
        mViewMatrix = toOsg(vsg::mat4(lookAt.transform()));
    }

    bool Camera::latchedView(float x, float y, vsg::LookAt& lookAt) const
    {
        if (mMode != Mode::FirstPerson && mMode != Mode::ThirdPerson && mMode != Mode::StandingPreview)
            return false;
        // Keep the view if the angles are forced or a mode change is pending
        if (mLockYaw || mLockPitch || mProcessViewChange || mQueuedMode)
            return false;
        // The same as setYaw and setPitch after the player has turned
        const float limit = static_cast<float>(osg::PI_2) - 0.000001f;
        const float yaw = Misc::normalizeAngle(mYaw - x);
        const float pitch = std::clamp(mPitch - y, -limit, limit);
        if (yaw == mYaw && pitch == mPitch)
            return false;
        osg::Vec3d position;
        if (mMode == Mode::FirstPerson)
            position = calculateFirstPersonPosition(mTrackedPosition, yaw);
        else
        {
            float distance = 0.f;
            position = calculateThirdPersonPosition(yaw, pitch, distance);
        }
        setLookAt(lookAt, position, yaw + mExtraYaw, pitch + mExtraPitch, mRoll + mExtraRoll);
        return true;
    }

    void Camera::update(float duration, bool paused)
    {
        mLockPitch = mLockYaw = false;
        if (mQueuedMode && upperBodyReady())
            setMode(*mQueuedMode);
        if (mProcessViewChange)
            processViewChange();

        // only show the crosshair in game mode
        MWBase::WindowManager* wm = MWBase::Environment::get().getWindowManager();
        // OpenMW 0.49 does this in a Lua script, here it works as in 0.47
        const bool vanityOrPreview = mMode == Mode::Vanity || mMode == Mode::Preview;
        wm->showCrosshair(!wm->isGuiMode() && !vanityOrPreview && (mFirstPersonView || mShowCrosshair));
        if (!paused)
        {
            // In vanity mode the camera slowly circles around the player
            if (mMode == Mode::Vanity)
                rotateCamera(0.f, osg::DegreesToRadians(3.f * duration), true);
            if (mMode == Mode::FirstPerson && mHeadBobbingEnabled)
                updateHeadBobbing(duration);
            else
                mRoll = mHeadBobbingOffset = 0.f;
            updateFocalPointOffset(duration);
            mMaxNextCameraDistance = mCameraDistance + duration * (100.f + mPreferredCameraDistance);
        }
        updatePosition();

        if (paused || mTrackingPtr.isEmpty())
            return;
        float speed = mTrackingPtr.getClass().getCurrentSpeed(mTrackingPtr);
        mTotalMovement = std::fmod(mTotalMovement + speed * duration, 2.f * mHeadBobbingStep);
        speed /= (1.f + speed / 500.f);
        const float maxDelta = 300.f * duration;
        mSmoothedSpeed += osg::clampBetween(speed - mSmoothedSpeed, -maxDelta, maxDelta);
        updateStandingPreviewMode();
    }

    void Camera::updateHeadBobbing(float duration)
    {
        if (MWBase::Environment::get().getWorld()->isOnGround(mTrackingPtr))
            mHeadBobbingWeight = std::min(mHeadBobbingWeight + duration * 5, 1.f);
        else
            mHeadBobbingWeight = std::max(mHeadBobbingWeight - duration * 5, 0.f);

        const float doubleStepState = mTotalMovement / (2.f * mHeadBobbingStep); // from 0 to 1 during 2 steps
        // from -1 to 1 on even steps and from 1 to -1 on odd steps
        const float stepState = std::abs(doubleStepState * 4 - 2) - 1;
        const float effect = (1 - std::cos(stepState * osg::DegreesToRadians(30.f))) * 7.5f; // range from 0 to 1
        const float coef = std::min(mSmoothedSpeed / 300.f, 1.f) * mHeadBobbingWeight;
        // range from -height/2 to height/2
        mHeadBobbingOffset = (0.5f - effect) * coef * mHeadBobbingHeight;
        mRoll = osg::sign(stepState) * effect * coef * mHeadBobbingMaxRoll;
    }

    bool Camera::upperBodyReady() const
    {
        return !mAnimation || !mAnimation->animation
            || mAnimation->animation->upperBodyReady({ MWMechanics::Priority_Hit, MWMechanics::Priority_Weapon,
                MWMechanics::Priority_Knockdown, MWMechanics::Priority_Death });
    }

    void Camera::updateStandingPreviewMode()
    {
        if (!mStandingPreviewAllowed || (mMode != Mode::ThirdPerson && mMode != Mode::StandingPreview))
            return;
        const auto& cls = mTrackingPtr.getClass();
        const bool combat
            = cls.isActor() && cls.getCreatureStats(mTrackingPtr).getDrawState() != MWMechanics::DrawState_Nothing;
        const bool standingStill = !combat && cls.getCurrentSpeed(mTrackingPtr) == 0;
        if (standingStill)
            mMode = Mode::StandingPreview;
        else if (mMode == Mode::StandingPreview)
        {
            mMode = Mode::ThirdPerson;
            calculateDeferredRotation();
        }
    }

    osg::Vec3d Camera::calculateFirstPersonPosition(const osg::Vec3d& trackedPosition, float yaw) const
    {
        osg::Vec3d res = trackedPosition;
        osg::Vec2f horizontalOffset
            = Misc::rotateVec2f(osg::Vec2f(mFirstPersonOffset.x(), mFirstPersonOffset.y()), yaw);
        res.x() += horizontalOffset.x();
        res.y() += horizontalOffset.y();
        res.z() += mFirstPersonOffset.z() + mHeadBobbingOffset;
        return res;
    }

    void Camera::updatePosition()
    {
        mTrackedPosition = calculateTrackedPosition();
        if (mMode == Mode::Static)
            return;
        if (mMode == Mode::FirstPerson)
        {
            mPosition = calculateFirstPersonPosition(mTrackedPosition, mYaw);
            return;
        }

        mPosition = calculateThirdPersonPosition(mYaw, mPitch, mCameraDistance);
    }

    osg::Vec3d Camera::calculateThirdPersonPosition(float yaw, float pitch, float& distance) const
    {
        constexpr float cameraObstacleLimit = 5.0f;
        constexpr float focalObstacleLimit = 10.f;

        const auto* rayCasting = MWBase::Environment::get().getWorld()->getRayCasting();

        // Adjust focal point to prevent clipping.
        osg::Vec3d focalOffset = getFocalPointOffset(yaw);
        osg::Vec3d focal = mTrackedPosition + focalOffset;
        focalOffset.z() += 10.f; // Needed to avoid camera clipping through the ceiling because
                                 // character's head can be a bit higher than the collision area.
        float offsetLen = focalOffset.length();
        if (offsetLen > 0)
        {
            MWPhysics::RayCastingResult result
                = rayCasting->castSphere(focal - focalOffset, focal, focalObstacleLimit);
            if (result.mHit)
            {
                double adjustmentCoef
                    = -(result.mHitPos + result.mHitNormal * focalObstacleLimit - focal).length() / offsetLen;
                focal += focalOffset * std::max(-1.0, adjustmentCoef);
            }
        }

        // Adjust camera distance.
        distance = mPreferredCameraDistance + getCameraDistanceCorrection(pitch);
        if (mDynamicCameraDistanceEnabled)
            distance = std::min(distance, mMaxNextCameraDistance);
        osg::Quat orient
            = osg::Quat(pitch + mExtraPitch, osg::Vec3d(1, 0, 0)) * osg::Quat(yaw + mExtraYaw, osg::Vec3d(0, 0, 1));
        osg::Vec3d offset = orient * osg::Vec3d(0.f, -distance, 0.f);
        MWPhysics::RayCastingResult result
            = rayCasting->castSphere(focal, focal + offset, cameraObstacleLimit);
        if (result.mHit)
        {
            distance = (result.mHitPos + result.mHitNormal * cameraObstacleLimit - focal).length();
            offset = orient * osg::Vec3d(0.f, -distance, 0.f);
        }

        return focal + offset;
    }

    float Camera::getCameraDistanceCorrection(float pitch) const
    {
        if (!mDynamicCameraDistanceEnabled)
            return 0.f;
        const float pitchCorrection = std::max(-pitch, 0.f) * 50.f;
        const float smoothedSpeedSqr = mSmoothedSpeed * mSmoothedSpeed;
        const float speedCorrection = smoothedSpeedSqr / (smoothedSpeedSqr + 300.f * 300.f) * mZoomOutWhenMoveCoef;
        return pitchCorrection + speedCorrection;
    }

    void Camera::setMode(Mode newMode, bool force)
    {
        mQueuedMode = std::nullopt;
        if (mMode == newMode)
            return;
        const Mode oldMode = mMode;
        if (!force && (newMode == Mode::FirstPerson || oldMode == Mode::FirstPerson) && !upperBodyReady())
        {
            // Changing the view will stop all playing animations, so if we are playing
            // anything important, queue the view change for later
            mQueuedMode = newMode;
            return;
        }
        mMode = newMode;
        if (newMode == Mode::FirstPerson)
            mFirstPersonView = true;
        else if (newMode == Mode::ThirdPerson)
            mFirstPersonView = false;
        // Either the player turns to the view after vanity and preview mode, or the view turns back to the player
        if (!mDeferredRotationAllowed && (oldMode == Mode::Vanity || oldMode == Mode::Preview))
            disableDeferredPreviewRotation();
        calculateDeferredRotation();
        if (oldMode == Mode::FirstPerson || newMode == Mode::FirstPerson)
        {
            instantTransition();
            mProcessViewChange = true;
        }
    }

    void Camera::setFocalPointTargetOffset(const osg::Vec2d& v)
    {
        mFocalPointTargetOffset = v;
        mPreviousTransitionSpeed = mFocalPointTransitionSpeed;
        mPreviousTransitionInfluence = 1.0f;
    }

    void Camera::updateFocalPointOffset(float duration)
    {
        if (duration <= 0)
            return;

        if (mSkipFocalPointTransition)
        {
            mSkipFocalPointTransition = false;
            mPreviousExtraOffset = osg::Vec2d();
            mPreviousTransitionInfluence = 0.f;
            mFocalPointCurrentOffset = mFocalPointTargetOffset;
        }

        osg::Vec2d oldOffset = mFocalPointCurrentOffset;

        if (mPreviousTransitionInfluence > 0)
        {
            mFocalPointCurrentOffset -= mPreviousExtraOffset;
            mPreviousExtraOffset
                = mPreviousExtraOffset / mPreviousTransitionInfluence + mPreviousTransitionSpeed * duration;
            mPreviousTransitionInfluence
                = std::max(0.f, mPreviousTransitionInfluence - duration * mFocalPointTransitionSpeedCoef);
            mPreviousExtraOffset *= mPreviousTransitionInfluence;
            mFocalPointCurrentOffset += mPreviousExtraOffset;
        }

        osg::Vec2d delta = mFocalPointTargetOffset - mFocalPointCurrentOffset;
        if (delta.length2() > 0)
        {
            float coef = duration * (1.0 + 5.0 / delta.length()) * mFocalPointTransitionSpeedCoef
                * (1.0f - mPreviousTransitionInfluence);
            mFocalPointCurrentOffset += delta * std::min(coef, 1.0f);
        }
        else
        {
            mPreviousExtraOffset = osg::Vec2d();
            mPreviousTransitionInfluence = 0.f;
        }

        mFocalPointTransitionSpeed = (mFocalPointCurrentOffset - oldOffset) / duration;
    }

    void Camera::toggleViewMode(bool force)
    {
        setMode(mFirstPersonView ? Mode::ThirdPerson : Mode::FirstPerson, force);
    }

    bool Camera::toggleVanityMode(bool enable)
    {
        if (enable && mVanityAllowed)
            setMode(Mode::Vanity, false);
        else if (!enable && mMode == Mode::Vanity)
            setMode(mFirstPersonView ? Mode::FirstPerson : Mode::ThirdPerson, false);
        else if (!enable && mQueuedMode == Mode::Vanity)
            mQueuedMode = std::nullopt;
        return (mMode == Mode::Vanity) == enable;
    }

    void Camera::setSneakOffset(float offset)
    {
        if (mAnimation)
            mAnimation->firstPersonOffset = { 0, 0, -offset };
    }

    void Camera::setYaw(float angle, bool force)
    {
        if (!mLockYaw || force)
            mYaw = Misc::normalizeAngle(angle);
        if (force)
            mLockYaw = true;
    }

    void Camera::setPitch(float angle, bool force)
    {
        const float epsilon = 0.000001f;
        float limit = static_cast<float>(osg::PI_2) - epsilon;
        if (!mLockPitch || force)
            mPitch = std::clamp(angle, -limit, limit);
        if (force)
            mLockPitch = true;
    }

    void Camera::setStaticPosition(const osg::Vec3d& pos)
    {
        if (mMode != Mode::Static)
            throw std::runtime_error("setStaticPosition can be used only if camera is in Static mode");
        mPosition = pos;
    }

    void Camera::setAnimation(Player* anim)
    {
        mAnimation = anim;
        mProcessViewChange = true;
    }

    void Camera::processViewChange()
    {
        mTrackingPath = {};
        if (mTrackingPtr.isEmpty() || !mAnimation)
            return;
        if (mMode == Mode::FirstPerson)
        {
            mAnimation->setViewMode(Npc::ViewMode::FirstPerson);
            // A new mode also changes the size of the player, which calls this function for the old skeleton
            mTrackingPath = {};
            auto path = mAnimation->worldTransform("Camera");
            if (path.empty())
                path = mAnimation->worldTransform("Head");
            for (auto& n : path)
                mTrackingPath.emplace_back(n);
            mHeightScale = 1.f;
        }
        else
        {
            mAnimation->setViewMode(Npc::ViewMode::Normal);
            mHeightScale = mAnimation->transform()->scale.z;
        }
        if (mTrackingPath.empty())
            mTrackingPath = { vsg::ref_ptr{ mAnimation->transform() } };
        mProcessViewChange = false;
    }

    void Camera::applyDeferredPreviewRotationToPlayer(float dt)
    {
        if (mMode != Mode::ThirdPerson || mTrackingPtr.isEmpty())
            return;

        osg::Vec3f rot = mDeferredRotation;
        float delta = rot.normalize();
        delta = std::min(delta, (delta + 1.f) * 3 * dt);
        rot *= delta;
        mDeferredRotation -= rot;

        if (mDeferredRotationDisabled)
        {
            mDeferredRotationDisabled = delta > 0.0001;
            rotateCameraToTrackingPtr();
            return;
        }

        auto& movement = mTrackingPtr.getClass().getMovementSettings(mTrackingPtr);
        movement.mRotation[0] += rot.x();
        movement.mRotation[1] += rot.y();
        movement.mRotation[2] += rot.z();
        if (std::abs(mDeferredRotation.z()) > 0.0001)
        {
            float s = std::sin(mDeferredRotation.z());
            float c = std::cos(mDeferredRotation.z());
            float x = movement.mPosition[0];
            float y = movement.mPosition[1];
            movement.mPosition[0] = x * c + y * s;
            movement.mPosition[1] = x * -s + y * c;
        }
    }

    void Camera::rotateCameraToTrackingPtr()
    {
        if (mMode == Mode::Static || mTrackingPtr.isEmpty())
            return;
        setPitch(-mTrackingPtr.getRefData().getPosition().rot[0] - mDeferredRotation.x());
        setYaw(-mTrackingPtr.getRefData().getPosition().rot[2] - mDeferredRotation.z());
    }

    void Camera::instantTransition()
    {
        mSkipFocalPointTransition = true;
        mDeferredRotationDisabled = false;
        mDeferredRotation = osg::Vec3f();
        rotateCameraToTrackingPtr();
    }

    void Camera::calculateDeferredRotation()
    {
        if (mMode == Mode::Static)
        {
            mDeferredRotation = osg::Vec3f();
            return;
        }
        MWWorld::Ptr ptr = mTrackingPtr;
        if (isVanityOrPreviewModeEnabled() || ptr.isEmpty())
            return;
        if (mFirstPersonView)
        {
            instantTransition();
            return;
        }

        mDeferredRotation.x() = Misc::normalizeAngle(-ptr.getRefData().getPosition().rot[0] - mPitch);
        mDeferredRotation.z() = Misc::normalizeAngle(-ptr.getRefData().getPosition().rot[2] - mYaw);
    }

    void Camera::togglePreviewMode(bool enable)
    {
        if (mFirstPersonView && !upperBodyReady())
            return;
        if ((mMode == Mode::Preview) == enable)
            return;
        if (enable)
            setMode(Mode::Preview);
        else
            setMode(mFirstPersonView ? Mode::FirstPerson : Mode::ThirdPerson);
    }

    void Camera::allowVanityMode(bool allow)
    {
        if (!allow && mMode == Mode::Vanity)
        {
            disableDeferredPreviewRotation();
            toggleVanityMode(false);
        }
        mVanityAllowed = allow;
    }

    void Camera::rotateCamera(float pitch, float yaw, bool adjust)
    {
        if (adjust)
        {
            pitch += getPitch();
            yaw += getYaw();
        }
        setYaw(yaw);
        setPitch(pitch);
    }

    void Camera::adjustCameraDistance(float delta)
    {
        float distance = mPreferredCameraDistance;
        if (!isFirstPerson())
        {
            if (isNearest() && delta < 0.f && getMode() != Mode::Preview && getMode() != Mode::Vanity)
                toggleViewMode();
            else
                distance = std::min(mCameraDistance - getCameraDistanceCorrection(mPitch), distance) + delta;
        }
        else if (delta > 0.f)
        {
            toggleViewMode();
            distance = 0;
        }

        mIsNearest = distance <= mNearest;
        distance = osg::clampBetween(distance, mNearest, mFurthest);
        setPreferredCameraDistance(distance);
        Settings::Manager::setFloat("third person camera distance", "Camera", distance);
    }
}
