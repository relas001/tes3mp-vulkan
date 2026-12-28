#ifndef VSGOPENMW_VIEW_DESCRIPTORS_H
#define VSGOPENMW_VIEW_DESCRIPTORS_H

#include <vsg/core/Array.h>
#include <vsg/state/DescriptorSet.h>

namespace View
{
    /*
     * Creates the buffer of the point lights without any lights in it. The first vec4 has the numbers of lights and is
     * followed by three for each of them, see lib/light/pointlights.glsl.
     */
    vsg::ref_ptr<vsg::vec4Array> createLightData(size_t maxLights);

    /*
     * Creates descriptors required for lighting calculations.
     * @param lightData See createLightData.
     * @param compute Optionally supports light grid assignment compute shader.
     */
    vsg::Descriptors createLightingDescriptors(vsg::ref_ptr<vsg::Data> lightData, bool compute);

    /*
     * Creates valid, but ineffective descriptors.
     */
    vsg::ref_ptr<vsg::Descriptor> dummyEnvMap();
    vsg::ref_ptr<vsg::Descriptor> dummyShadowMap();
    vsg::ref_ptr<vsg::Descriptor> dummyShadowSampler();

    /*
     * Creates VIEW_SET descriptor set.
     * @param descriptors All the descriptors statically used by associated pipelines.
     */
    vsg::ref_ptr<vsg::DescriptorSet> createViewDescriptorSet(const vsg::Descriptors& descriptors);
}

#endif
