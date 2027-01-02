project (Components)

# Version file
set (VERSION_IN_FILE "${OpenMW_SOURCE_DIR}/files/version.in")
set (VERSION_FILE_PATH_BASE "${OpenMW_BINARY_DIR}")
set (VERSION_FILE_PATH_RELATIVE resources/version)
configure_resource_file(${VERSION_IN_FILE} ${VERSION_FILE_PATH_BASE} ${VERSION_FILE_PATH_RELATIVE})

# source files

add_component_dir (settings
    settings parser
    )

# Start of tes3mp change
#
# Don't include certain components in server-only builds
IF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change
add_component_dir (bsa
    bsa_file compressedbsafile memorystream
    )

add_component_dir (vfs
    manager archive bsaarchive filesystemarchive registerarchives
    )

add_component_dir (resource
    scenemanager keyframemanager imagemanager bulletshapemanager bulletshape niffilemanager objectcache multiobjectcache resourcesystem
    resourcemanager stats animation fallback decompress shadersettings
    )

add_component_dir (shader
    shadermanager shadervisitor removedalphafunc
    )

add_component_dir (sceneutil
    clone attach visitor util statesetupdater controller skeleton riggeometry morphgeometry lightcontroller
    lightmanager lightutil positionattitudetransform workqueue unrefqueue pathgridutil waterutil writescene serialize optimizer
    actorutil detourdebugdraw navmesh agentpath shadow mwshadowtechnique recastmesh shadowsbin osgacontroller
    )

add_component_dir (nif
    controlled effect niftypes record controller extra node record_ptr data niffile property nifkey base nifstream
    )

add_component_dir (nifosg
    nifloader controller particle matrixtransform
    )

add_component_dir (nifbullet
    bulletnifloader
    )
# Start of tes3mp change
#
# Don't include certain components in server-only builds
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change

add_component_dir (to_utf8
    to_utf8
    )

add_component_dir (esm
    attr defs esmcommon esmreader esmwriter loadacti loadalch loadappa loadarmo loadbody loadbook loadbsgn loadcell
    loadclas loadclot loadcont loadcrea loaddial loaddoor loadench loadfact loadglob loadgmst
    loadinfo loadingr loadland loadlevlist loadligh loadlock loadprob loadrepa loadltex loadmgef loadmisc
    loadnpc loadpgrd loadrace loadregn loadscpt loadskil loadsndg loadsoun loadspel loadsscr loadstat
    loadweap records aipackage effectlist spelllist variant variantimp loadtes3 cellref filter
    savedgame journalentry queststate locals globalscript player objectstate cellid cellstate globalmap inventorystate containerstate npcstate creaturestate dialoguestate statstate
    npcstats creaturestats weatherstate quickkeys fogstate spellstate activespells creaturelevliststate doorstate projectilestate debugprofile
    aisequence magiceffects util custommarkerstate stolenitems transport animationstate controlsstate mappings
    )

# Start of tes3mp change
#
# Don't include certain components in server-only builds
IF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change
add_component_dir (esmterrain
    storage
    )
# Start of tes3mp change
#
# Don't include certain components in server-only builds
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change

add_component_dir (misc
    constants utf8stream stringops resourcehelpers rng messageformatparser weakcache thread threadname debugswitch prefetch
    frameratelimiter
    )

add_component_dir (debug
    debugging debuglog gldebug
    )

IF(NOT WIN32 AND NOT APPLE)
    add_definitions(-DGLOBAL_DATA_PATH="${GLOBAL_DATA_PATH}")
    add_definitions(-DGLOBAL_CONFIG_PATH="${GLOBAL_CONFIG_PATH}")
ENDIF()

add_component_dir (files
    linuxpath androidpath windowspath macospath fixedpath multidircollection collections configurationmanager escape
    lowlevelfile constrainedfilestream memorystream conversion
    )

add_component_dir (compiler
    context controlparser errorhandler exception exprparser extensions fileparser generator
    lineparser literals locals output parser scanner scriptparser skipparser streamerrorhandler
    stringparser tokenloc nullerrorhandler opcodes extensions0 declarationparser
    quickfileparser discardparser junkparser
    )

add_component_dir (interpreter
    context controlopcodes genericopcodes installopcodes interpreter localopcodes mathopcodes
    miscopcodes opcodes runtime types defines
    )

add_component_dir (translation
    translation
    )

# Start of tes3mp addition
#
# Don't include certain components in server-only builds
IF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change
add_component_dir (terrain
    storage world buffercache defs terraingrid material terraindrawable texturemanager chunkmanager compositemaprenderer quadtreeworld quadtreenode viewdata cellborder
    )

add_component_dir (loadinglistener
    loadinglistener
    )

add_component_dir (l10n
    l10n
    )

add_component_dir (myguiplatform
    platform myguidatamanager myguiloglistener additivelayer scalinglayer
    )

add_component_dir (widgets
    box fontwrapper imagebutton tags list numericeditbox sharedstatebutton windowcaption widgets
    )

add_component_dir (fontloader
    fontloader
    )

add_component_dir (sdlutil
    gl4es_init sdlgraphicswindow imagetosurface sdlinputwrapper sdlvideowrapper events sdlcursormanager
    )
# Start of tes3mp change
#
# Don't include certain components in server-only builds
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change

add_component_dir (version
    version
    )

add_component_dir (openmw-mp
        TimedLog Utils ErrorMessages NetworkMessages Version
        )

add_component_dir (openmw-mp/Base
        BaseActor BaseObject BasePacketProcessor BasePlayer BaseStructs BaseSystem BaseWorldstate
        )

add_component_dir (openmw-mp/Controllers
        SystemPacketController PlayerPacketController ActorPacketController ObjectPacketController WorldstatePacketController
        )

add_component_dir(openmw-mp/Master
        MasterData PacketMasterQuery PacketMasterUpdate PacketMasterAnnounce BaseMasterPacket ProxyMasterPacket
        )

add_component_dir (openmw-mp/Packets
        BasePacket PacketPreInit
        )

add_component_dir (openmw-mp/Packets/Actor
        ActorPacket

        PacketActorList PacketActorAuthority PacketActorTest PacketActorAI PacketActorAnimFlags PacketActorAnimPlay
        PacketActorAttack PacketActorCast PacketActorCellChange PacketActorDeath PacketActorEquipment PacketActorPosition
        PacketActorSpeech PacketActorSpellsActive PacketActorStatsDynamic
        )

add_component_dir (openmw-mp/Packets/System
        SystemPacket

        PacketSystemHandshake
        )

add_component_dir (openmw-mp/Packets/Player
        PlayerPacket

        PacketChatMessage PacketGUIBoxes PacketGameSettings

        PacketPlayerBaseInfo PacketPlayerCharGen PacketPlayerAlly PacketPlayerAnimFlags PacketPlayerAnimPlay
        PacketPlayerAttack PacketPlayerAttribute PacketPlayerBehavior PacketPlayerBook PacketPlayerBounty
        PacketPlayerCast PacketPlayerCellChange PacketPlayerCellState PacketPlayerClass PacketPlayerCooldowns
        PacketPlayerDeath PacketPlayerEquipment PacketPlayerFaction PacketPlayerInput PacketPlayerInventory
        PacketPlayerItemUse PacketPlayerJail PacketPlayerJournal PacketPlayerLevel PacketPlayerMiscellaneous
        PacketPlayerMomentum PacketPlayerPosition PacketPlayerQuickKeys PacketPlayerReputation PacketPlayerRest
        PacketPlayerResurrect PacketPlayerShapeshift PacketPlayerSkill PacketPlayerSpeech PacketPlayerSpellbook
        PacketPlayerSpellsActive PacketPlayerStatsDynamic PacketPlayerTopic
        )

add_component_dir (openmw-mp/Packets/Object
        ObjectPacket

        PacketDoorDestination PacketDoorState

        PacketConsoleCommand PacketContainer PacketObjectActivate PacketObjectAnimPlay PacketObjectAttach
        PacketObjectDelete PacketObjectDialogueChoice PacketObjectHit PacketObjectLock PacketObjectMove PacketObjectPlace
        PacketObjectRestock PacketObjectRotate PacketObjectScale PacketObjectSound PacketObjectSpawn PacketObjectState
        PacketObjectTrap PacketMusicPlay PacketVideoPlay PacketClientScriptLocal PacketScriptMemberShort
        PacketObjectMiscellaneous
        )

add_component_dir (openmw-mp/Packets/Worldstate
        WorldstatePacket

        PacketCellCreate PacketCellReset PacketClientScriptGlobal PacketClientScriptSettings PacketRecordDynamic
        PacketWorldCollisionOverride PacketWorldDestinationOverride PacketWorldKillCount PacketWorldMap
        PacketWorldRegionAuthority PacketWorldTime PacketWorldWeather
        )

add_component_dir (fallback
    fallback validate
    )

# Start of tes3mp change (major)
#
# Don't require the crashcatcher when building on platforms other than Windows or when building only the server,
# as it causes compilation problems
IF (BUILD_OPENMW OR BUILD_OPENCS)
    if(WIN32)
        add_component_dir (crashcatcher
            windows_crashcatcher
            windows_crashmonitor
            windows_crashshm
        )
    endif()
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change (major)

# Start of tes3mp change (major)
#
# Don't require the DetourNavigator when building the server
IF (BUILD_OPENMW OR BUILD_OPENCS)
    add_component_dir(detournavigator
            debug
            makenavmesh
            findsmoothpath
            recastmeshbuilder
            recastmeshmanager
            cachedrecastmeshmanager
            navmeshmanager
            navigatorimpl
            asyncnavmeshupdater
            recastmesh
            tilecachedrecastmeshmanager
            recastmeshobject
            navmeshtilescache
            navmeshdiskcache
            movingtiles
            settings
            navigator
            findrandompointaroundcircle
            raycast
            navmeshtileview
            oscillatingrecastmeshobject
            offmeshconnectionsmanager
            )
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change (major)

set (ESM_UI ${CMAKE_SOURCE_DIR}/files/ui/contentselector.ui
    )

# Start of tes3mp change (major)
#
# Don't require Qt when building the server
IF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change
if (USE_QT)
    add_component_qt_dir (contentselector
        model/modelitem model/esmfile
        model/naturalsort model/contentmodel
        model/loadordererror
        view/combobox view/contentselector
        )
    add_component_qt_dir (config
        gamesettings
        launchersettings
        settingsbase
        )

    add_component_qt_dir (process
        processinvoker
        )

    add_component_dir (misc
        helpviewer
        )

    QT5_WRAP_UI(ESM_UI_HDR ${ESM_UI})
    QT5_WRAP_CPP(MOC_SRCS ${COMPONENT_MOC_FILES})
endif()
# Start of tes3mp change (major)
#
# Don't require Qt when building the server
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change

if (CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if("${CMAKE_SYSTEM_PROCESSOR}" STREQUAL "x86_64" AND NOT APPLE)
        add_definitions(-fPIC)
    endif()
endif ()

include_directories(${BULLET_INCLUDE_DIRS} ${CMAKE_CURRENT_BINARY_DIR})

# Vulkan renderer
IF (BUILD_OPENMW OR BUILD_OPENCS)

add_component_dir (vsgutil
    # Object extensions.
    attachable name id operation image debugmessenger
    # Nodes.
    setviewportstate projection viewrelative computebin nullbin nestedbin distancelod mergeddraw
    # Algorithms.
    convert bounds transform computetransform intersectnormal toggle group compilecontext compileop updatethreads arraytexture normalmap scenechange triangleorder
    # Visitors.
    traverse traversestate nodepath cullnode searchbyname searchbytype cameradistanceintersector arraystate
    # I/O.
    cache virtualfile imageio readimage decompress blockcompress mipmaps flip resourcepath readnode readshader share shareimage sharedobjects deletionqueue
    # Temporary workarounds.
    setbin sharedview
    )

add_component_dir (pipeline
    builder options override graphics particle particledata terrain descriptorvalue layout sets bindings computebindings viewbindings viewdata material descriptorimagecache descriptorbuffercache lightgrid fogofwar worldoverlay worldpipelines
    transparentbin
    )

add_component_dir (render
    engine download headless rendertexture computeimage overlap
    screen depth attachmentformat renderpass multisample lowlatency splitgraph condition occlusion
    )

add_component_dir (view
    scene descriptors collectlights defaultstate lightgrid shadow
    )

add_component_dir (animation
    # Channels map time to value.
    channel interpolate extrapolate path range reset
    # Controllers modify objects.
    controller tcontroller tmutable updatedata rotate roll skin morph transformcontroller texmat switch stateswitch color cullparticles
    # Nodes may be placed in the scene graph.
    transform billboard
    # Tools support nodes.
    softwareskin clone attachbone
    # Logic plays animations.
    animation visitor context update autoplay transformupdate tags bones controllermap contents meta
    )

# NIF, VFS, SDL and MyGUI on top of VulkanSceneGraph
add_component_dir (vsgadapters/nif
    nif anim channel particle kf optimize
    )

add_component_dir (vsgadapters
    vfs images osgcompat
    )

add_component_dir (vsgadapters/sdl
    window surface
    )

add_component_dir (vsgadapters/mygui
    render texture manualtexture
    )

# NIF reader of the renderer, collision shapes are still made from components/nif
add_component_dir (nifvsg
    base controller data effect extra niffile nifkey nifstream niftypes node particle physics property record recordptr texture
    )

# Skeletons, body parts and effects, based on components/animation
add_component_dir (mwanimation
    context play groups clone decorate attach
    color position light lighteffect effect effects
    create object objectanim actor wielding face
    )

# Terrain of the renderer, the cell preloader still needs components/terrain
add_component_dir (terrainvsg
    bounds storage indexbuffer builder
    lod view viewdata paging preload
    )

add_component_dir (esm3terrain
    storage
    )

# Post-processing effects (.omwfx files)
add_component_dir (fx
    lexer technique shaderbuilder
    )

ENDIF (BUILD_OPENMW OR BUILD_OPENCS)

add_library(components STATIC ${COMPONENT_FILES} ${MOC_SRCS} ${ESM_UI_HDR})

# Start of tes3mp change (major)
#
# Don't require graphics related libs when building the server
IF (BUILD_OPENMW OR BUILD_OPENCS)
target_link_libraries(components
    # CMake's built-in OSG finder does not use pkgconfig, so we have to
    # manually ensure the order is correct for inter-library dependencies.
    # This only makes a difference with `-DOPENMW_USE_SYSTEM_OSG=ON -DOSG_STATIC=ON`.
    # https://gitlab.kitware.com/cmake/cmake/-/issues/21701
    ${OSGPARTICLE_LIBRARIES}
    ${OSGVIEWER_LIBRARIES}
    ${OSGSHADOW_LIBRARIES}
    ${OSGANIMATION_LIBRARIES}
    ${OSGGA_LIBRARIES}
    ${OSGTEXT_LIBRARIES}
    ${OSGDB_LIBRARIES}
    ${OSGUTIL_LIBRARIES}
    ${OSG_LIBRARIES}
    ${OPENTHREADS_LIBRARIES}

    ${SDL2_LIBRARIES}
    ${OPENGL_gl_LIBRARY}
    ${MyGUI_LIBRARIES}
    vsg::vsg
    vsgXchange::vsgXchange
    LZ4::LZ4
    glslang::glslang
    glslang::SPIRV
    glslang::glslang-default-resource-limits
    )
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
target_link_libraries(components
    ${Boost_SYSTEM_LIBRARY}
    ${Boost_FILESYSTEM_LIBRARY}
    ${Boost_PROGRAM_OPTIONS_LIBRARY}
    ${Boost_IOSTREAMS_LIBRARY}
    )
# End of tes3mp change (major)

# Start of tes3mp change (major)
#
# Don't require RecastNavigation nor Bullet when building the server
IF (BUILD_OPENMW OR BUILD_OPENCS)
    target_link_libraries(components
            RecastNavigation::DebugUtils
            RecastNavigation::Detour
            RecastNavigation::Recast

            ${BULLET_LIBRARIES}
            )
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
target_link_libraries(components Base64)
# End of tes3mp change (major)

if (MINGW)
    # Boost and FFmpeg are static, so these are needed here too
    find_package(ZLIB REQUIRED)
    target_link_libraries(components ZLIB::ZLIB bcrypt)
elseif (WIN32)
    target_link_libraries(components ${Boost_ZLIB_LIBRARY})
endif()

# Start of tes3mp change (major)
#
# Don't require Qt when building the server
IF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change
if (USE_QT)
    target_link_libraries(components Qt5::Widgets Qt5::Core)
endif()
# Start of tes3mp change (major)
#
# Don't require Qt when building the server
ENDIF (BUILD_OPENMW OR BUILD_OPENCS)
# End of tes3mp change

if (WIN32)
    target_link_libraries(components shlwapi)
endif()

# Fix for not visible pthreads functions for linker with glibc 2.15
if (UNIX AND NOT APPLE)
target_link_libraries(components ${CMAKE_THREAD_LIBS_INIT})
endif()

if (BUILD_WITH_CODE_COVERAGE)
    add_definitions(--coverage)
    target_link_libraries(components gcov)
endif()


# Make the variable accessible for other subdirectories
set(COMPONENT_FILES ${COMPONENT_FILES} PARENT_SCOPE)

target_compile_definitions(components PUBLIC BT_USE_DOUBLE_PRECISION)
