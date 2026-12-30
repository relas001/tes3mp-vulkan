#ifndef VSGOPENMW_VIEW_SHADOW_H
#define VSGOPENMW_VIEW_SHADOW_H

#include <array>
#include <chrono>
#include <cstdint>
#include <vector>

#include <vsg/app/RenderGraph.h>
#include <vsg/app/View.h>
#include <vsg/app/ViewMatrix.h>
#include <vsg/maths/vec2.h>
#include <vsg/nodes/Switch.h>

#include <components/vsgutil/cullnode.hpp>

namespace Pipeline::Data
{
    struct Scene;
}

namespace View
{
    /*
     * The shadow maps of the sun. Each one is a square around the camera, larger than the one before. The nearest map
     * is drawn in every frame. The others take turns, far shadows don't change much within a few frames. A map keeps
     * the matrix it was drawn with, so the shadows stay where they are when the camera moves.
     *
     * Objects whose shadow can't reach the picture are left out. A map that stays for a few frames has some more of them
     * at the sides, and it is drawn earlier if the camera turns beyond that.
     */
    class Shadow
    {
        struct Cascade
        {
            vsg::ref_ptr<vsg::RenderGraph> renderGraph;
            vsg::ref_ptr<vsg::Switch> pass;
            vsg::ref_ptr<vsg::Orthographic> ortho;
            vsg::ref_ptr<vsg::LookAt> lookAt;
            vsg::ref_ptr<vsg::View> view;
            vsg::ref_ptr<vsgUtil::CullScope> casters;
            vsg::dmat4 worldToMap;
            vsg::dvec3 eye;
            vsg::dvec3 center;
            std::array<vsg::dvec3, 4> sides; // of the part of the world that has its shadows in the map
            double radius = 0.0;
            bool valid = false;
            bool cleared = false; // drawn at least once
            std::chrono::steady_clock::time_point drawn;
            uint32_t frame = 0; // when it was drawn
        };
        std::vector<Cascade> mCascades;
        vsg::ref_ptr<vsg::Descriptor> mShadowMap;
        vsg::ref_ptr<vsg::Descriptor> mShadowSampler;
        const bool mDepthClamp;
        bool mActive = false;
        uint32_t mFrame = 0;

    public:
        Shadow(vsg::Context& ctx, int in_numCascades, uint32_t res, bool filter, bool supportsDepthClamp, bool frontFaceCulling);
        ~Shadow();
        const uint32_t resolution;
        const int numCascades;

        vsg::Descriptor* shadowMap();
        vsg::Descriptor* shadowSampler();

        // Everything that casts shadows. If it's empty, there are none.
        void setCasters(const vsg::Group::Children& casters);

        // Selects the maps to draw in this frame. The tangents belong to half the angle of view, horizontal and
        // vertical. The distances say how far each map reaches.
        void update(const vsg::LookAt& camera, const vsg::dvec2& tangents, const vsg::dvec3& lightDirection,
            const std::vector<double>& distances);
        // Fills in the data the shaders need to read the maps. Shadows end after the maximum length, 0 = never.
        void apply(const vsg::dmat4& invView, float maxLength, Pipeline::Data::Scene& data) const;

        vsg::ref_ptr<vsg::View> cascadeView(int i);
        vsg::ref_ptr<vsg::RenderGraph> renderGraph(int i);
        // Contains the render graph, but only in frames that draw the map
        vsg::ref_ptr<vsg::Node> pass(int i);
    };
}

#endif
