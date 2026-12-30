if (NOT DEFINED OPENMW_MYGUI_FILES_ROOT)
    return()
endif()

# Copy resource files into the build directory
set(SDIR ${CMAKE_CURRENT_SOURCE_DIR})
set(DDIRRELATIVE resources/vfs/textures)

set(TEXTURE_FILES
    textures/omw_menu_scroll_down.dds
    textures/omw_menu_scroll_up.dds
    textures/omw_menu_scroll_left.dds
    textures/omw_menu_scroll_right.dds
    textures/omw_menu_scroll_center_h.dds
    textures/omw_menu_scroll_center_v.dds
)

copy_all_resource_files(${CMAKE_CURRENT_SOURCE_DIR} ${OPENMW_MYGUI_FILES_ROOT} ${DDIRRELATIVE} "${TEXTURE_FILES}")

# The water shader reads its normal map through the VFS
copy_resource_file("${CMAKE_CURRENT_SOURCE_DIR}/../shaders/water_nm.png" "${OPENMW_MYGUI_FILES_ROOT}" "${DDIRRELATIVE}/water_nm.png")

# Captions of the settings that the game files don't have, a file per language
set(L10N_FILES
    l10n/TES3MP/en.yaml
    l10n/TES3MP/ru.yaml
)

copy_all_resource_files(${CMAKE_CURRENT_SOURCE_DIR} ${OPENMW_MYGUI_FILES_ROOT} resources/vfs/l10n/TES3MP "${L10N_FILES}")

# Names of the settings in the effects that come with OpenMW
set(EFFECT_L10N_FILES
    l10n/OMWShaders/en.yaml
    l10n/OMWShaders/ru.yaml
)

copy_all_resource_files(${CMAKE_CURRENT_SOURCE_DIR} ${OPENMW_MYGUI_FILES_ROOT} resources/vfs/l10n/OMWShaders "${EFFECT_L10N_FILES}")
