#ifndef VSGOPENMW_VIEW_COLLECTLIGHTS_H
#define VSGOPENMW_VIEW_COLLECTLIGHTS_H

#include <cstdint>
#include <utility>
#include <vector>

#include <vsg/app/ViewMatrix.h>
#include <vsg/state/ViewDependentState.h>

namespace View
{
    class PointLight;

    class CollectLights : public vsg::ViewDependentState
    {
        struct EffectEntry
        {
            vsg::vec3 position; // in the world
            vsg::vec4 color;
        };

        const size_t mMaxLights;
        vsg::ref_ptr<vsg::vec4Array> mData;
        vsg::ref_ptr<vsg::vec4Array> mEffectData;
        vsg::ref_ptr<const vsg::ViewMatrix> mEffectViewMatrix;
        std::vector<EffectEntry> mEffectEntries;
        // Squared distance to the eye and index, for sorting
        std::vector<std::pair<float, uint32_t>> mEffectOrder;

        struct Candidate
        {
            uint32_t index;
            vsg::vec3 position;
            float distance;
            bool visible;
            bool nearby;
        };
        std::vector<Candidate> mCandidates;

    public:
        CollectLights(size_t maxLights);

        vsg::ref_ptr<vsg::vec4Array> data() { return mData; }

        // A copy of the lights for post processing shaders. The nearest lights come first, because effects often look at a
        // limited number of them. The shaders read it as a uniform buffer, and maxSize is the limit of the graphics card
        // for one. viewMatrix is the one that the lights are recorded with. Call it before the first frame.
        vsg::ref_ptr<vsg::vec4Array> createEffectData(size_t maxSize, vsg::ref_ptr<const vsg::ViewMatrix> viewMatrix);

        // Lights fade out between these distances and are left out beyond fadeEnd, 0 for no limit
        float fadeStart = 0.f;
        float fadeEnd = 0.f;

        void traverse(vsg::Visitor& visitor) override {}
        void traverse(vsg::ConstVisitor& visitor) const override {}

        // Called when the view has been recorded and all of its lights are known
        void traverse(vsg::RecordTraversal& rt) const override;

        // The base class would set up VSG's own lighting and shadows here
        void init(vsg::ResourceRequirements&) override {}
        void update(vsg::ResourceRequirements&) override {}
        void bindDescriptorSets(vsg::CommandBuffer&, VkPipelineBindPoint, VkPipelineLayout, uint32_t) override {}
        void compile(vsg::Context&) override {}

    private:
        void pack(const vsg::dmat4* projection);
        void addEffectEntries(const vsg::dmat4& modelview, const vsg::dmat4& invView, const PointLight& light,
            const vsg::vec4& color);
    };
}

#endif
