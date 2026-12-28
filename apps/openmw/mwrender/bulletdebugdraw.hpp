#ifndef OPENMW_MWRENDER_BULLETDEBUGDRAW_H
#define OPENMW_MWRENDER_BULLETDEBUGDRAW_H

#include <chrono>
#include <mutex>
#include <vector>

#include <LinearMath/btIDebugDraw.h>

#include <vsg/maths/vec3.h>
#include <vsg/maths/vec4.h>

class btCollisionWorld;

namespace MWRender
{
    // Collects the lines of the collision shapes, DebugView draws them
    class DebugDrawer : public btIDebugDraw
    {
    public:
        explicit DebugDrawer(btCollisionWorld* world);

        void step();
        const std::vector<vsg::vec3>& vertices() const { return mVertices; }
        const std::vector<vsg::vec4>& colors() const { return mColors; }

        // Shown for two seconds. Projectiles call this from the physics threads.
        void addCollision(const btVector3& orig, const btVector3& normal);

        void drawLine(const btVector3& from, const btVector3& to, const btVector3& color) override;
        void drawContactPoint(const btVector3& pointOnB, const btVector3& normalOnB, btScalar distance, int lifeTime,
            const btVector3& color) override
        {
        }
        void draw3dText(const btVector3& location, const char* textString) override {}
        void reportErrorWarning(const char* warningString) override;

        // 0 for off, anything else for on
        void setDebugMode(int isOn) override;
        int getDebugMode() const override { return mDebugOn; }

    private:
        struct CollisionView
        {
            btVector3 mOrig;
            btVector3 mEnd;
            std::chrono::steady_clock::time_point mCreated;
        };

        void addLine(const btVector3& from, const btVector3& to, const vsg::vec4& color);

        btCollisionWorld* mWorld;
        std::mutex mCollisionMutex;
        std::vector<CollisionView> mCollisionViews;
        std::vector<vsg::vec3> mVertices;
        std::vector<vsg::vec4> mColors;
        bool mDebugOn = false;
    };
}

#endif
