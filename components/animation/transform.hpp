#ifndef VSGOPENMW_ANIMATION_TRANSFORM_H
#define VSGOPENMW_ANIMATION_TRANSFORM_H

#include <atomic>
#include <cstdint>
#include <memory>

#include <vsg/nodes/Transform.h>

namespace Anim
{
    // The recording thread reads the pose of the frame it records, see recordPose
    inline thread_local bool sRecordThread = false;
    inline std::atomic<uint64_t> sRecordFrame{ 0 };

    /*
     * Implements single-precision decomposed transform.
     */
    class Transform : public vsg::Inherit<vsg::Transform, Transform>
    {
    public:
        // Next to the fields of vsg::Transform and on the same cache line, the recording thread needs it for every
        // node
        struct RecordPose;
        std::atomic<RecordPose*> recordPose{ nullptr };

        vsg::mat3 rotation;
        vsg::vec3 scale{ 1.f, 1.f, 1.f };
        vsg::vec3 translation;

        // The last keys found by TransformController
        uint32_t keyCursors[3] = { 0, 0, 0 };

        // Something moves this node: a controller, an animation or the world. The poses of all other nodes don't
        // have to be stored for the recording thread.
        bool mayMove = false;

        // A frame is recorded while game mechanics already set the poses of the next one, so the recording thread
        // needs its own copy. Frame F uses the slot F & 1: one of them is being read while the other one gets
        // written. Each slot has its own cache line, otherwise both threads would fight for it.
        struct RecordPose
        {
            // The bottom row of the matrix is always 0 0 0 1, without it everything fits into 64 bytes
            struct alignas(64) Slot
            {
                uint64_t frame = 0;
                float affine[12] = {}; // 4 columns with 3 elements

                void set(const vsg::mat4& m)
                {
                    for (int c = 0; c < 4; ++c)
                        for (int r = 0; r < 3; ++r)
                            affine[c * 3 + r] = m[c][r];
                }
                vsg::dmat4 dmatrix() const
                {
                    const float* a = affine;
                    return vsg::dmat4(a[0], a[1], a[2], 0.0, a[3], a[4], a[5], 0.0, a[6], a[7], a[8], 0.0, a[9],
                        a[10], a[11], 1.0);
                }
            };
            Slot slot[2];
        };

        void publishRecordMatrix(uint64_t frame)
        {
            RecordPose* pose = recordPose.load(std::memory_order_relaxed);
            if (!pose)
            {
                pose = new RecordPose;
                recordPose.store(pose, std::memory_order_release);
            }
            RecordPose::Slot& slot = pose->slot[frame & 1];
            slot.set(t_matrix<float>());
            slot.frame = frame;
        }

        ~Transform() override { delete recordPose.load(std::memory_order_relaxed); }

        // Without this vsg::CopyOp would turn the node into a vsg::Group, which made root bones disappear
        Transform() = default;
        Transform(const Transform& rhs, const vsg::CopyOp& copyop = {})
            : Inherit(rhs, copyop)
            , rotation(rhs.rotation)
            , scale(rhs.scale)
            , translation(rhs.translation)
            , mayMove(rhs.mayMove)
        {
        }
        vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& copyop = {}) const override
        {
            return Transform::create(*this, copyop);
        }

        void setAttitude(const vsg::quat& q);

        template <class Matrix>
        void setRotation(const Matrix& m)
        {
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    rotation(i, j) = m(i, j);
        }

        void setScale(float s) { scale = { s, s, s }; }

        vsg::dmat4 transform(const vsg::dmat4& in) const final override
        {
            if (sRecordThread)
            {
                if (const RecordPose* pose = recordPose.load(std::memory_order_acquire))
                {
                    const uint64_t frame = sRecordFrame.load(std::memory_order_relaxed);
                    const RecordPose::Slot& slot = pose->slot[frame & 1];
                    if (slot.frame == frame)
                        return in * slot.dmatrix();
                }
            }
            return t_transform(in);
        }

        template <typename T>
        inline vsg::t_mat4<T> t_matrix() const
        {
            return {
                rotation[0][0] * scale[0], rotation[0][1] * scale[0], rotation[0][2] * scale[0], 0,
                rotation[1][0] * scale[1], rotation[1][1] * scale[1], rotation[1][2] * scale[1], 0,
                rotation[2][0] * scale[2], rotation[2][1] * scale[2], rotation[2][2] * scale[2], 0,
                translation[0], translation[1], translation[2], 1
            };
        }

        template <typename T>
        inline vsg::t_mat4<T> t_transform(const vsg::t_mat4<T>& in) const
        {
            return in * t_matrix<T>();
        }

        void read(vsg::Input& input) override;
        void write(vsg::Output& output) const override;
    };
}
namespace vsg
{
    VSG_type_name(Anim::Transform)
}

#endif
