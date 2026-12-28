#ifndef VSGOPENMW_VIEW_COLLECTLIGHTS_H
#define VSGOPENMW_VIEW_COLLECTLIGHTS_H

#include <cstdint>
#include <utility>
#include <vector>

#include <vsg/state/ViewDependentState.h>

namespace View
{
    class PointLight;

    class CollectLights : public vsg::ViewDependentState
    {
        struct EffectEntry
        {
            vsg::vec3 position;
            vsg::vec4 color;
            bool visibleSource;
        };

        const size_t mMaxLights;
        vsg::ref_ptr<vsg::vec4Array> mData;
        vsg::ref_ptr<vsg::vec4Array> mEffectData;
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
        // limited number of them. Call it before the first frame.
        vsg::ref_ptr<vsg::vec4Array> createEffectData();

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
        void addEffectEntries(const vsg::dmat4& modelview, const PointLight& light, const vsg::vec4& color);
    };
}

#endif
