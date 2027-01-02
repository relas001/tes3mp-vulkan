How the code is organized
=========================

This file is for developers. It shows where the parts of the renderer are, how a frame is made and what to watch out for when you change something.

Overview
--------

The game itself is OpenMW 0.47 with the changes of TES3MP 0.8.1. Scripts, game mechanics, physics, sound, windows and the network are in the same files as there. New is how the world gets to the screen: OpenMW uses OpenGL and OpenSceneGraph (OSG), this client uses Vulkan and VulkanSceneGraph (VSG). The renderer started as the one of vsgopenmw, which is based on a newer OpenMW. That's why a few things exist twice, see "What is left of the old renderer" below.

| Folder | What is in it |
|--------|---------------|
| `apps/openmw/mwrender` | The renderer of the game: world, characters, water, sky, maps, post processing |
| `components/render` | The main loop, the threads that record the frames, low latency |
| `components/view` | What all objects in a view share: lights, shadows, fog |
| `components/pipeline` | Turns materials into Vulkan pipelines and descriptors |
| `components/vsgadapters` | Connects VSG with NIF files, MyGUI, SDL and the file system of OpenMW |
| `components/nifvsg` | Reads the records of NIF files |
| `components/animation` | Controllers, bones, skins, particles |
| `components/mwanimation` | Animated objects and characters of Morrowind |
| `components/terrainvsg`, `components/esm3terrain` | Terrain, and its data from the game files |
| `components/fx` | Reads .omwfx effects |
| `components/vsgutil` | Small helpers for VSG |
| `files/shaders` | The shaders, in GLSL |
| `vsg-port` | Build scripts and the patches for VSG, vsgXchange and MyGUI |

Where to look
-------------

Files without a folder are in `apps/openmw/mwrender`.

| Topic | Files |
|-------|-------|
| Passes of a frame, settings that change during the game | `rendermanager` |
| Objects and actors in the cells | `scene`, `staticbatches` |
| Characters | `npc`, `player`, `wieldingcreature`, `components/mwanimation` |
| Sheathed weapons | `sheath`, `bodyfit`, `custombones` |
| Light | `components/view/collectlights`, `components/view/lightgrid`, `files/shaders/lib/light` |
| Shadows | `shadow`, `components/view/shadow`, `files/shaders/lib/view/shadow.glsl` |
| Water | `water`, `waterview`, `watervisibility`, `ripples`, `files/shaders/water` |
| Sky and weather | `weather`, `rain`, `precipitation`, `files/shaders/sky` |
| Terrain | `terrainstorage`, `components/terrainvsg`, `files/shaders/terrain` |
| Distant buildings, grass | `objectpaging`, `groundcover` |
| Leaving out what is hidden | `components/render/occlusion`, `files/shaders/occlusion` |
| Post processing | `postprocessor`, `postchain`, `normalsview`, `components/fx`, `files/shaders/postprocess` |
| Local map, world map, the character in the inventory | `map`, `worldmap`, `preview` |
| Camera | `camera`, `viewovershoulder`, `latelatch` |
| Drawing of the windows | `components/vsgadapters/mygui` |
| F3 and F4 | `apps/openmw/statsoverlay`, `gputimer` |

How a frame is made
-------------------

1. `Render::Engine::loop()` in `components/render/engine.cpp` starts the frame and calls the game.
2. `OMW::Engine::frame()` in `apps/openmw/engine.cpp` does the same as in OpenMW: input, sound, network, scripts, mechanics, physics, world, windows.
3. `Render::Engine::beginRender()` waits until the last frame is completely recorded and gets the next image of the window.
4. `RenderManager::onFrame()` hands the scene over to the recording threads and updates everything that depends on the camera: lights, fog, shadows, reflections, terrain, effects.
5. The main thread records the windows of the game. The other threads record the rest, while the main thread already works on the next frame.

The constructor of `RenderManager` creates the passes. The graphics card gets them in this order:

1. Compute shaders for particles and lights, and the shadow maps
2. With the water shader: everything solid in the world, and then the reflection and the refraction
3. The rest of the world, the effects, and the result of that in the window
4. The character in the inventory and the maps, and then the windows of the game

The passes of one step have the same `submitOrder`. Which of them comes first can change from frame to frame, so every pass has its own barriers.

The first video and the loading screen for the content files come before all this exists. `Render::Engine::startInterface()` draws only the windows of the game for them.

A few things keep the work of the graphics card small. Please don't undo them by accident:

* The world starts with the solid buildings. The ground, the distant buildings and the sky come after them, because the first ones hide a lot of the others. Everything that may be transparent has to come after all these, see `RenderManager::updateSceneChildren()`.
* Ground and distant buildings that are hidden behind something else aren't drawn. The graphics card tests it in the middle of the pass, so the picture is the same as without the test, see `components/render/occlusion`.
* A shadow map leaves out the objects whose shadow can't reach the picture, see `components/view/shadow`.
* The reflection and the refraction are only drawn where the water can be seen. That's why the pass of the world is cut in two and they come in between, see `watervisibility` and `components/render/splitgraph`.
* The triangles of models and terrain are sorted, so that the graphics card can use the result of a vertex for several triangles, see `components/vsgutil/triangleorder`.
* Distant buildings are merged into large meshes, but only their visible parts are drawn, see `components/vsgutil/mergeddraw`.
* If no effect or option changes the finished picture, the world is drawn straight into the window, see `PostProcessor::setWindowGraph()`.

Threads
-------

| Name | What it does |
|------|--------------|
| `mt-transfer` | Uploads what changes in every frame: bones, materials, uniforms |
| `mt-record-1`, `mt-record-2`, ... | Each one records a pass: the world, the shadows, the reflection, the refraction. The last one to finish submits the frame. |
| `mt-objects-1`, `mt-objects-2`, ... | Help with the static objects of the world, see `staticbatches.hpp` |
| `physics`, `nav-mesh` | The same as in OpenMW. `nav-mesh-load` only helps during a loading screen. |
| `release` | Destroys Vulkan objects that aren't used any more |
| `present-wait` | Waits until a frame is on the screen, for the low latency mode |

There are also threads without a name. Some update the animations together with the main thread, others load and compile models, terrain, distant objects and grass.

Changing the scene
------------------

While the game works on a frame, other threads still read the scene for the previous one. This is where most mistakes happen. What to do depends on what you change:

* **Objects in the cells, effects and projectiles** are children of a `PublishedSwitch` or a `PublishedGroup` (`components/vsgutil/published.hpp`). You can add and remove them at any time. The recording threads see the change after `publish()`, which `RenderManager::onFrame()` calls.
* **Positions and bones** are nodes of the type `Anim::Transform`. It keeps a copy of its matrix for the recording threads, which is made when the object is updated. If you move a node that didn't move before, set its `mayMove`, otherwise there is no copy of it.
* **Data that is uploaded in every frame** may only be written after `waitForEarlyTransfer()`. `World::update()` calls it, so everything that runs later is safe.
* **Before anything else** call `vsgUtil::beforeSceneChange()`. It finishes the frame that is being recorded. That takes time, so it isn't meant for things that happen in every frame.

New objects have to be compiled with `CompileContext::compile()` before they are drawn, `Scene` does that for the objects in the cells. Removed ones go to `CompileContext::detach()`, because the graphics card may need them for a few more frames.

From the model to the screen
----------------------------

1. `MWAnim::Context` loads each model once and keeps it (`readNode()`, `readActor()` and so on). `components/vsgadapters/nif/nif.cpp` turns the records of the file into VSG nodes, `optimize.cpp` next to it merges the parts that don't move. `components/vsgadapters/images.cpp` reads the textures. vsgXchange can't read some of the files that work in the original client, they are converted there.
2. `Pipeline::Builder` creates the pipelines and descriptors. `Pipeline::Options` describes a pipeline, and parts with the same options share it. The modes in `components/pipeline/mode.hpp` become a `#define` in the shader.
3. `MWAnim::createObject()` and `createCreature()` make an object out of the model, `Npc` puts together a character. Objects with the same model share its nodes, only what is animated gets copied (`components/mwanimation/clone.hpp`).
4. `Scene` puts the object into its cell. `StaticBatches` draws the solid parts that don't move, the rest is recorded node by node.

Shaders
-------

Models are drawn with `default/main.vert` and `default/main.frag`. Terrain, water, sky, grass and the windows have their own folders, the compute shaders are in `comp`. The files in `lib` are included by the others.

* The shaders are compiled by the client itself. To try something quickly, change the copy in `build/resources/shaders` and start the client again.
* New files have to be added to `files/shaders/CMakeLists.txt`.
* The C++ code includes some of the files too, for example `lib/view/data.glsl` and `lib/sets.glsl`. That way both sides always have the same structs and numbers.
* The depth is reversed, 1 is near and 0 is far.
* Effects (`.omwfx`) are written for OpenGL, where images start at the bottom. `postchain` gives them the picture, the depth and the normals upside down and turns the result back. As in OpenMW, they only get colors from 0 to 1. What is brighter with HDR is added again at the end.
* Some effects need the normals of the surfaces (`pass_normals`). The world is then drawn into two images, see `lib/view/normals.glsl`. This takes a second version of every pipeline of the world. `NormalsView` compiles them when such an effect is turned on, so pipelines that draw into the pass of the world have to be created with `Pipeline::createWorldPipeline()`.
* While effects are active, blended objects that write depth, such as leaves, are drawn in two parts by `Pipeline::TransparentBin`. Only the solid part writes depth. Otherwise the effects would take the sky behind the soft edge of a leaf for a part of the tree.
* Like in Morrowind, light is calculated with the colors as they are in the textures. There is no conversion to linear colors.

What is left of the old renderer
--------------------------------

* `components/nifosg`, `components/terrain`, `components/shader`, most of `components/sceneutil` and the .glsl files directly in `files/shaders` are the OpenGL renderer. The client doesn't draw with it. The editor needs these files, and some classes of OpenMW depend on them.
* `components/nif` and `components/nifbullet` read the collision shapes from the models, as in OpenMW 0.47. `components/nifvsg` reads the same files for the picture.
* The headers in `components/esm3` only include the ones in `components/esm`, newer versions of OpenMW use that name.
* The game code still uses the vectors and matrices of OSG. `components/vsgadapters/osgcompat.hpp` converts between them and the ones of VSG.

Adding an option
----------------

1. Add it to `files/settings-default.cfg`, with its default value and a comment.
2. Read it with `Settings::Manager`. If it can change during the game, handle it in `RenderManager::processChangedSettings()`. Other parts of the game have a function with the same name.
3. If it should be in the settings window, add a control to `files/mygui/openmw_settings_window.layout`. `SettingCategory`, `SettingName` and `SettingType` connect it with the option, buttons and sliders need no code. The captions are in `files/vfs/l10n/TES3MP`, please add yours to all languages.

Testing
-------

* `TES3MP_VALIDATE=1` turns on the Vulkan validation layers. Their messages are in the log.
* Set `multithreaded rendering = false` in the section `[Video]`. If a problem is gone then, the scene was probably changed while it was being recorded.
* F3 shows where the time of a frame goes. The other environment variables in the [README](README.md) help to find the part of the picture that causes a problem.
* Compare the picture with the original client.
* Play together with somebody who uses the original client. Both have to see the same movements, so changes in the mechanics or the physics must not change any result, not even a little.

The game code has changes too, mostly fixes and things that take less time now. If you want to see all of them, compare this source with TES3MP 0.8.1.
