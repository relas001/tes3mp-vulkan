#include "bulletdebugdraw.hpp"

#include <algorithm>

#include <BulletCollision/CollisionDispatch/btCollisionWorld.h>

#include <components/debug/debuglog.hpp>

namespace MWRender
{
    DebugDrawer::DebugDrawer(btCollisionWorld* world)
        : mWorld(world)
    {
    }

    void DebugDrawer::step()
    {
        if (!mDebugOn)
            return;
        mVertices.clear();
        mColors.clear();
        mWorld->debugDrawWorld();

        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(mCollisionMutex);
        mCollisionViews.erase(
            std::remove_if(mCollisionViews.begin(), mCollisionViews.end(),
                [&now](const CollisionView& view) { return now - view.mCreated >= std::chrono::seconds(2); }),
            mCollisionViews.end());
        for (const CollisionView& view : mCollisionViews)
            addLine(view.mOrig, view.mEnd, vsg::vec4(1.f, 0.f, 0.f, 1.f));
    }

    void DebugDrawer::addLine(const btVector3& from, const btVector3& to, const vsg::vec4& color)
    {
        for (const btVector3* point : { &from, &to })
        {
            mVertices.emplace_back(static_cast<float>(point->x()), static_cast<float>(point->y()),
                static_cast<float>(point->z()));
            mColors.push_back(color);
        }
    }

    void DebugDrawer::drawLine(const btVector3& from, const btVector3& to, const btVector3& color)
    {
        addLine(from, to, vsg::vec4(1.f, 1.f, 1.f, 1.f));
    }

    void DebugDrawer::addCollision(const btVector3& orig, const btVector3& normal)
    {
        std::lock_guard lock(mCollisionMutex);
        mCollisionViews.push_back({ orig, orig + normal * 20, std::chrono::steady_clock::now() });
    }

    void DebugDrawer::reportErrorWarning(const char* warningString)
    {
        Log(Debug::Warning) << warningString;
    }

    void DebugDrawer::setDebugMode(int isOn)
    {
        mDebugOn = isOn != 0;
        mVertices.clear();
        mColors.clear();
        std::lock_guard lock(mCollisionMutex);
        mCollisionViews.clear();
    }
}
