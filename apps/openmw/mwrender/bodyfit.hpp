#ifndef VSGOPENMW_MWRENDER_BODYFIT_H
#define VSGOPENMW_MWRENDER_BODYFIT_H

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <vsg/core/ref_ptr.h>
#include <vsg/maths/mat4.h>
#include <vsg/maths/vec3.h>

#include <components/animation/bones.hpp>
#include <components/animation/transform.hpp>

namespace vsg
{
    class Node;
}
namespace MWRender
{
    // Keeps sheathed weapons and shields on the body. The bones of the mods leave room for thick armor, so with
    // other clothes the items would float in the air, even more so when the actor bends.
    class BodyFit
    {
    public:
        enum class Fit
        {
            None, // the item stays where the mod puts it
            Once, // it gets a place on the body in the pose of the file and keeps that
            Always // it follows the body in every pose
        };
        class Item
        {
        public:
            Item(vsg::ref_ptr<vsg::Node> model, Fit fit);

            Fit fit;
            // Moves the model, child of the bone
            vsg::ref_ptr<Anim::Transform> transform;
            vsg::ref_ptr<Anim::Transform> bone;
            // The place relative to the bone before the item is moved to the body
            vsg::mat4 base;
            // The side of the body, by default the one where the item is
            vsg::vec3 side;
            // Shields have a handle on the back. It may be inside of the body, otherwise it would keep them away.
            bool handle = false;

        private:
            friend class BodyFit;
            // Bones that move the item and the body next to it, parents first
            struct Joint
            {
                const Anim::Transform* node;
                int parent;
                vsg::mat4 matrix; // in the current pose
                vsg::mat4 toCells;
            };
            struct Influence
            {
                int joint;
                float weight;
                vsg::vec3 position;
            };
            struct Contact
            {
                float position; // above the center of the item
                float gap;
                float weight; // more than 1 if other points are almost as close
            };
            // The place relative to the bone, when the joints are in the current pose
            vsg::mat4 lean(float dt);
            void computeGaps(const vsg::mat4& matrix);
            float findAngle() const;
            float followAngle() const;
            float contactPosition(float angle) const;

            std::vector<Joint> mJoints;
            int mBone = 0;
            // The surface of the body around the item, every point is moved by the influences up to its end
            std::vector<Influence> mInfluences;
            std::vector<size_t> mEnds;
            std::vector<vsg::vec3> mPoints; // column and row of the item, distance from its center
            std::vector<std::pair<uint16_t, uint16_t>> mMiddles; // of these points, to have more of them

            // Center and axes of the item, and the shape of its back. The edges are slanted, so that nothing jumps
            // when a part of the body gets behind the item.
            vsg::vec3 mCenter;
            vsg::vec3 mRight;
            vsg::vec3 mUp;
            vsg::vec3 mNormal;
            std::vector<float> mBack;
            int mColumns = 0;
            int mRows = 0;
            float mLeft = 0.f;
            float mBottom = 0.f;
            float mCell = 1.f;
            // Row of the item and distance to it, for every point that is behind the item
            std::vector<std::pair<float, float>> mGaps;
            // Where the body is next to the item, from the bottom to the top
            std::vector<Contact> mContacts;

            // In the pose of the file: the angle and the place where the item rests on the body with it
            float mRestAngle = 0.f;
            float mBalance = 0.f;

            float mAngle = 0.f;
            float mShift = 0.f;
            bool mMoved = false;
            // The final place of an item that doesn't follow the body
            std::optional<vsg::mat4> mFixed;
        };

        // The bones have to be in the pose of the file
        void setSkeleton(const Anim::Bones& bones);
        bool hasSkeleton() const { return mUnit > 0.f; }

        // The parts of the body and the clothes that items can lie on
        void clearBody() { mParts.clear(); }
        void addPart(vsg::ref_ptr<vsg::Node> node, const std::vector<vsg::Node*>& path = {});
        bool hasBody() const { return !mParts.empty(); }

        void place(const std::vector<Item*>& items) const;
        // Moves the item to the body in its current pose
        static void update(Item& item, float dt);

        // In the pose of the file
        vsg::mat4 boneMatrix(const vsg::Node* bone) const;
        const vsg::vec3& pelvis() const { return mPelvis; }
        // The size of the skeleton, 1 for humans
        float unit() const { return mUnit; }

        // All corners of a model
        static std::vector<vsg::vec3> points(const vsg::Node& model);

        struct Bone
        {
            const Anim::Transform* node;
            vsg::mat4 matrix;
            int parent = -1;
            bool limb = false; // arms, head and lower legs move too much, items ignore them
        };
        struct Skeleton
        {
            std::vector<Bone> bones;
            std::unordered_map<const vsg::Node*, int> index;

            const Bone* find(const vsg::Node* node) const;
        };
        struct Mesh;

    private:
        void place(Item& item, const Mesh& body) const;

        Skeleton mSkeleton;
        vsg::vec3 mPelvis;
        float mUnit = 0.f;

        struct Part
        {
            vsg::ref_ptr<vsg::Node> node;
            int bone;
        };
        std::vector<Part> mParts;
    };
}

#endif
