#ifndef OPENMW_MWRENDER_RIPPLES_H
#define OPENMW_MWRENDER_RIPPLES_H

#include <vector>

#include <osg/Vec3f>

#include <vsg/core/Array.h>

#include <components/vsgutil/composite.hpp>

#include "../mwworld/ptr.hpp"

namespace Resource
{
    class ResourceSystem;
}
namespace vsg
{
    class Draw;
    class StateSwitch;
}

namespace MWRender
{
    // Rings on the water around swimming and wading actors and where something hits it, as in OpenMW 0.47.
    // The buffer only changes when a new ring appears, the vertex shader does the rest.
    class Ripples : public vsgUtil::Composite<vsg::Node>
    {
    public:
        explicit Ripples(Resource::ResourceSystem* resourceSystem);

        // The position of the actor will be tracked
        void addEmitter(const MWWorld::ConstPtr& ptr);
        void removeEmitter(const MWWorld::ConstPtr& ptr);
        void updateEmitterPtr(const MWWorld::ConstPtr& old, const MWWorld::ConstPtr& ptr);
        void removeCell(const MWWorld::CellStore* store);

        void emit(const osg::Vec3f& pos);
        void clear();

        // time is the time of the shaders
        void update(float time);
        // Has to be called while nothing is being recorded
        void publish();

    private:
        struct Emitter
        {
            MWWorld::ConstPtr mPtr;
            osg::Vec3f mLastEmitPosition;
        };
        std::vector<Emitter> mEmitters;

        std::vector<vsg::vec4> mRipples; // a ring buffer, see water/ripples/main.vert
        size_t mNext = 0;
        float mTime = 0.f;
        float mLifetime;
        float mLastBirth = 0.f;
        bool mChanged = false;

        vsg::ref_ptr<vsg::vec4Array> mData;
        vsg::ref_ptr<vsg::Draw> mDraw;
        vsg::ref_ptr<vsg::StateSwitch> mFrames;
    };
}

#endif
