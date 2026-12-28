#ifndef VSGOPENMW_MWRENDER_WATER_H
#define VSGOPENMW_MWRENDER_WATER_H

#include <memory>

#include <osg/Vec3f>

#include <components/vsgutil/composite.hpp>

#include "../mwworld/ptr.hpp"

namespace Resource
{
    class ResourceSystem;
}
namespace Anim
{
    class Transform;
}
namespace Pipeline
{
    class Material;
}
namespace vsg
{
    class StateSwitch;
    class Switch;
}
namespace MWRender
{
    class Ripples;

    class Water : public vsgUtil::Composite<vsg::Node>
    {
        vsg::ref_ptr<Anim::Transform> mTransform;

        // Water without the shader: an animated texture
        vsg::ref_ptr<vsg::StateSwitch> mFrames;
        std::unique_ptr<Pipeline::Material> mMaterial;
        float mFps = 0.f;
        float mTime = 0.f;
        vsg::ref_ptr<vsg::Node> createSimpleWater(Resource::ResourceSystem* resourceSystem);
        vsg::ref_ptr<vsg::Node> createShaderWater(Resource::ResourceSystem* resourceSystem, float maxAnisotropy);

        // All variants are created at once, so that [Water] shader and refraction can be changed in the menu.
        // 0: simple water, 1: shader without refraction, 2: shader with refraction
        vsg::ref_ptr<vsg::Switch> mVariants;
        bool mShaderEnabled = false;

        std::unique_ptr<Ripples> mRipples;

    public:
        // maxAnisotropy: limit of the device, 0 if anisotropic filtering is off
        Water(Resource::ResourceSystem* resourceSystem, float maxAnisotropy);
        ~Water();

        void setShaderEnabled(bool shader, bool refraction);
        bool isShaderEnabled() const { return mShaderEnabled; }
        float getHeight() const;

        // time is the time of the shaders
        void update(float dt, float time);
        // Has to be called while nothing is being recorded
        void publish();

        void setHeight(float height);
        bool isUnderwater(const vsg::vec3& pos) const;

        /// adds an emitter of ripples, its position will be tracked automatically
        void addEmitter(const MWWorld::ConstPtr& ptr);
        void removeEmitter(const MWWorld::ConstPtr& ptr);
        void updateEmitterPtr(const MWWorld::ConstPtr& old, const MWWorld::ConstPtr& ptr);
        void removeCell(const MWWorld::CellStore* store); ///< remove all emitters in this cell
        /// only if pos is at the surface
        void emitRipple(const osg::Vec3f& pos);
        void clearRipples();
    };
}

#endif
