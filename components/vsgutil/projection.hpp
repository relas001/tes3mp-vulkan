#ifndef VSGOPENMW_VSGUTIL_PROJECTION_H
#define VSGOPENMW_VSGUTIL_PROJECTION_H

#include <vsg/app/ProjectionMatrix.h>
#include <vsg/app/RecordTraversal.h>
#include <vsg/nodes/Bin.h>
#include <vsg/vk/State.h>

#include "transparentrecording.hpp"

namespace vsgUtil
{
    /*
     * Overrides projection for subgraph.
     */
    class SetProjection : public vsg::Group
    {
    public:
        SetProjection()
            : mTransparentChildren(TransparentChildren::create(this))
        {
        }

        vsg::ref_ptr<vsg::ProjectionMatrix> projection;

        // The first person model is drawn through this bin after the world, with a projection of its own. Views
        // that don't have the bin draw it right away.
        vsg::ref_ptr<vsg::Bin> deferBin;

        void accept(vsg::RecordTraversal& record) const
        {
            if (deferBin)
            {
                const auto count = static_cast<int32_t>(record.bins.size());
                const int32_t own = deferBin->binNumber - record.minimumBinNumber;
                if (own >= 0 && own < count && record.bins[own] == deferBin)
                {
                    // The bin is recorded later, so the transparent mode has to go with its content
                    if (TransparentRecording::active())
                    {
                        record.addToBin(deferBin->binNumber, 0.0, mTransparentChildren.get());
                        return;
                    }
                    for (auto& child : children)
                        record.addToBin(deferBin->binNumber, 0.0, child.get());
                    return;
                }
            }
            if (!projection)
            {
                traverse(record);
                return;
            }
            auto state = record.getState();
            auto prev_projection = state->projectionMatrixStack.top();
            auto modelviewMatrix = state->modelviewMatrixStack.top();
            state->setProjectionAndViewMatrix(projection->transform(), modelviewMatrix);
            traverse(record);
            state->setProjectionAndViewMatrix(prev_projection, modelviewMatrix);
        }

    private:
        // The children of this node, recorded in transparent mode
        class TransparentChildren : public vsg::Inherit<vsg::Node, TransparentChildren>
        {
        public:
            explicit TransparentChildren(const SetProjection* in_owner)
                : owner(in_owner)
            {
            }
            const SetProjection* const owner;
            void accept(vsg::RecordTraversal& record) const override
            {
                TransparentRecording transparent(*record.getState());
                for (auto& child : owner->children)
                    child->accept(record);
            }
        };
        vsg::ref_ptr<TransparentChildren> mTransparentChildren;
    };

    // Whether this thread is recording a ProjectionBin. The bins of the view are done by then, nothing can be added
    // to them any more.
    inline thread_local int sProjectionBinDepth = 0;
    inline bool insideProjectionBin()
    {
        return sProjectionBinDepth > 0;
    }

    // Draws its content with a projection of its own. Transparent parts are collected in transparentBin and drawn right
    // after it, instead of the view's bin number transparentBinNumber.
    class ProjectionBin : public vsg::Inherit<vsg::Bin, ProjectionBin>
    {
    public:
        using Inherit::Inherit;
        vsg::ref_ptr<vsg::ProjectionMatrix> projection;
        vsg::ref_ptr<vsg::Command> clearDepth;
        vsg::ref_ptr<vsg::Bin> transparentBin;
        int32_t transparentBinNumber = 0;

        void traverse(vsg::RecordTraversal& record) const override
        {
            if (_elements.empty() || !projection)
                return;
            auto state = record.getState();
            auto prev_projection = state->projectionMatrixStack.top();
            auto modelviewMatrix = state->modelviewMatrixStack.top();
            state->setProjectionAndViewMatrix(projection->transform(), modelviewMatrix);
            if (clearDepth)
                clearDepth->accept(record);

            vsg::ref_ptr<vsg::Bin>* slot = nullptr;
            vsg::ref_ptr<vsg::Bin> saved;
            if (transparentBin)
            {
                const auto count = static_cast<int32_t>(record.bins.size());
                const int32_t target = transparentBinNumber - record.minimumBinNumber;
                if (target >= 0 && target < count && record.bins[target])
                {
                    slot = &record.bins[target];
                    saved = *slot;
                    *slot = transparentBin;
                }
            }
            ++sProjectionBinDepth;
            vsg::Bin::traverse(record);
            --sProjectionBinDepth;
            if (slot)
            {
                *slot = saved;
                transparentBin->traverse(record);
                transparentBin->clear();
            }
            state->setProjectionAndViewMatrix(prev_projection, modelviewMatrix);
        }
    };

    // Shifts the frame by a fraction of a pixel (in NDC) for temporal effects. Set between frames, zero if no
    // effect needs it. Only the world and the first person hands use it.
    inline vsg::dvec2& projectionJitter()
    {
        static vsg::dvec2 jitter;
        return jitter;
    }

    inline void applyProjectionJitter(vsg::dmat4& m)
    {
        const vsg::dvec2 jitter = projectionJitter();
        if (jitter.x == 0.0 && jitter.y == 0.0)
            return;
        for (int column = 0; column < 4; ++column)
        {
            m[column][0] += jitter.x * m[column][3];
            m[column][1] += jitter.y * m[column][3];
        }
    }

    // Projection of the frame
    class JitteredPerspective : public vsg::Inherit<vsg::Perspective, JitteredPerspective>
    {
    public:
        vsg::dmat4 transform() const override
        {
            vsg::dmat4 m = vsg::Perspective::transform();
            applyProjectionJitter(m);
            return m;
        }
    };

    class FieldOfView : public vsg::ProjectionMatrix
    {
    public:
        vsg::ref_ptr<vsg::Perspective> perspective;
        float fieldOfViewY = 0;

        // Moves the depth range towards the near plane: depth * depthScale + 1 - depthScale (depth is reversed).
        // Keeps the hands in front of walls without clearing the depth buffer, which post processing still needs.
        double depthScale = 1.0;

        vsg::dmat4 transform() const
        {
            vsg::Perspective tmp_perspective(*perspective);
            tmp_perspective.fieldOfViewY = fieldOfViewY;
            vsg::dmat4 m = tmp_perspective.transform();
            if (depthScale != 1.0)
            {
                // z' = s * z + (1 - s) * w
                for (int column = 0; column < 4; ++column)
                    m[column][2] = depthScale * m[column][2] + (1.0 - depthScale) * m[column][3];
            }
            applyProjectionJitter(m);
            return m;
        }
    };
}

#endif
