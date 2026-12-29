if (NOT DEFINED OPENMW_SHADERS_ROOT)
    return()
endif()

# Copy resource files into the build directory
set(SDIR ${CMAKE_CURRENT_SOURCE_DIR})
set(DDIRRELATIVE resources/shaders)

set(SHADER_FILES
    lib/pushconstants.glsl
    lib/inout.glsl
    lib/inout_texcoord.glsl
    lib/sets.glsl
    lib/attributes.glsl
    lib/light/select.glsl
    lib/light/grid.glsl
    lib/light/gridsize.glsl
    lib/light/equations.glsl
    lib/light/maxlights.glsl
    lib/light/pointlights.glsl
    lib/light/pointdiffuse.glsl
    lib/light/directional.glsl
    lib/light/limit.glsl
    lib/light/stage.glsl
    lib/particle/util.glsl
    lib/particle/data.glsl
    lib/material/terms.glsl
    lib/material/bindings.glsl
    lib/material/data.glsl
    lib/material/material.glsl
    lib/material/descriptors_vert.glsl
    lib/material/descriptors_frag.glsl
    lib/material/alphatest.glsl
    lib/material/normalmap.glsl
    lib/object/object.glsl
    lib/object/data.glsl
    lib/view/bindings.glsl
    lib/view/data.glsl
    lib/view/shadow.glsl
    lib/view/env.glsl
    lib/view/depthbuffer.glsl
    lib/view/depthrange.glsl
    lib/view/screencoord.glsl
    lib/view/scene.glsl
    lib/view/cascades.glsl
    lib/view/fog.glsl
    lib/view/radialclip.glsl
    lib/view/dither.glsl
    lib/math/random.glsl
    lib/math/normalize.glsl
    lib/math/distance.glsl
    lib/math/plane.glsl
    lib/math/rotate.glsl
    lib/math/billboard.glsl
    lib/math/projection.glsl
    lib/math/spheremap.glsl
    default/main.vert
    default/main.frag
    debug/main.vert
    debug/main.frag
    groundcover/inout.glsl
    groundcover/main.vert
    groundcover/main.frag
    postprocess/output.vert
    postprocess/output.frag
    postprocess/motionvectors.comp
    postprocess/upscale.comp
    postprocess/tonemap.comp
    postprocess/tonemap.glsl
    terrain/inout.glsl
    terrain/bindings.glsl
    terrain/data.glsl
    terrain/main.vert
    terrain/main.frag
    water/main.vert
    water/main.frag
    water/fresnel.glsl
    water/ripples/main.vert
    water/ripples/main.frag
    gui/gui.vert
    gui/gui.frag
    sky/atmosphere/inout.glsl
    sky/atmosphere/main.frag
    sky/atmosphere/main.vert
    sky/clouds/inout.glsl
    sky/clouds/main.frag
    sky/clouds/main.vert
    sky/depth.glsl
    sky/moon/main.frag
    sky/moon/main.vert
    sky/night/inout.glsl
    sky/night/main.frag
    sky/night/main.vert
    sky/rain/data.glsl
    sky/rain/main.frag
    sky/rain/main.vert
    sky/sun/main.frag
    sky/sun/main.vert
    sky/sunglare/main.frag
    sky/sunglare/main.vert
    sky/sunquery/main.frag
    sky/sunquery/main.vert
    comp/bindings.glsl
    comp/worldoverlay/workgroupsize.glsl
    comp/worldoverlay/update.comp
    comp/light/workgroupsize.glsl
    comp/light/assign.comp
    comp/particle/data.glsl
    comp/particle/workgroupsize.glsl
    comp/particle/bindings.glsl
    comp/particle/simulate.comp
    comp/fogofwar/workgroupsize.glsl
    comp/fogofwar/constants.glsl
    comp/fogofwar/update.comp

    # OpenGL shaders of OpenMW, the Vulkan renderer doesn't use them
    groundcover_vertex.glsl
    groundcover_fragment.glsl
    water_vertex.glsl
    water_fragment.glsl
    water_nm.png
    alpha.glsl
    objects_vertex.glsl
    objects_fragment.glsl
    terrain_vertex.glsl
    terrain_fragment.glsl
    lighting.glsl
    lighting_util.glsl
    parallax.glsl
    s360_fragment.glsl
    s360_vertex.glsl
    shadows_vertex.glsl
    shadows_fragment.glsl
    shadowcasting_vertex.glsl
    shadowcasting_fragment.glsl
    vertexcolors.glsl
    nv_default_vertex.glsl
    nv_default_fragment.glsl
    nv_nolighting_vertex.glsl
    nv_nolighting_fragment.glsl
)

# Unlike copy_all_resource_files this keeps the folders: the shaders include each other
# by relative paths, and there is more than one main.vert
foreach (f ${SHADER_FILES})
    copy_resource_file("${CMAKE_CURRENT_SOURCE_DIR}/${f}" "${OPENMW_SHADERS_ROOT}" "${DDIRRELATIVE}/${f}")
endforeach (f)
