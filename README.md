TES3MP on Vulkan
================

Copyright (c) 2008-2015, OpenMW Team  
Copyright (c) 2016-2022, David Cernat & Stanislav Zhukov

This is [TES3MP](https://github.com/TES3MP/TES3MP) 0.8.1, the multiplayer version of [OpenMW](https://github.com/OpenMW/openmw), with a new renderer. The original client draws Morrowind with OpenGL and OpenSceneGraph. This one uses Vulkan. The renderer is based on [vsgopenmw](https://github.com/vsgopenmw-dev/vsgopenmw) and [VulkanSceneGraph](https://github.com/vsg-dev/VulkanSceneGraph).

It is an unofficial version, changed in 2026. The teams of TES3MP and OpenMW have nothing to do with it.

Only the graphics are new. The client works with the usual TES3MP 0.8.1 servers, and you can play together with people who use the original client.

* TES3MP version: 0.8.1
* OpenMW version: 0.47.0
* License: GPLv3 with additional allowed terms (see [LICENSE](LICENSE) for more information)

You need to own Morrowind to play, and a graphics card with a Vulkan driver. In Windows that means at least one of these:

* NVIDIA GeForce GTX 650
* AMD Radeon HD 7750
* The integrated graphics of an Intel Core processor of the 6th generation

There are no Vulkan drivers for older cards like the GeForce GT 620, use the original client with them.

Features
--------

* The picture is prepared by several threads while the game already works on the next frame. The goal is a higher frame rate in big cities.
* Distant terrain and buildings, with simpler models in the distance
* Ground and distant buildings that are hidden behind something else are skipped, which saves a lot of work for the graphics card
* Shadows with soft edges, water with reflections and refraction
* HDR, bloom, tone mapping and eye adaptation
* Post processing effects in the .omwfx format of OpenMW 0.48
* Normal maps, specular maps and per-pixel lighting
* Antialiasing that also works for leaves and grates
* A render scale for slower graphics cards, with AMD FSR 1
* A low latency mode, with NVIDIA Reflex if the graphics card supports it
* Weapon sheathing with scabbards and, if you like, quivers
* The settings window is in English or Russian

Most of it can be changed in the settings window of the game. These options are only in `settings.cfg`:

| Option | What it does |
|--------|--------------|
| `[GUI] language` | Language of the settings window: `en`, `ru` or `auto` |
| `[Game] weapon sheathing`, `show quivers`, `shield sheathing` | Shows weapons, quivers and shields on the body when they aren't in the hands. Needs a mod with such models. |
| `[Game] fit sheathed items` | On by default: these things lie close to the body and follow it. `false` leaves them exactly where the mod puts them. |
| `[Game] enchanted item glow` | The shimmer on enchanted items |
| `[Camera] view over shoulder`, `head bobbing` | The camera options of OpenMW |
| `[Groundcover] enabled` | Grass from groundcover mods |
| `[Camera] crosshair in third person` | Shows the crosshair in third person |
| `[Shaders] antialias alpha test` | Smooths leaves and grates too, together with antialiasing |
| `[Post Processing] enabled` | `false` turns off post processing completely |
| `[Video] background framerate limit` | The highest frame rate while another program has the focus, 30 by default. `0` means no difference. |

All options are described in [files/settings-default.cfg](files/settings-default.cfg).

Installation
------------

**Windows**: you need the 64-bit version of Windows 10 (1903 or newer) or Windows 11.

1. Download `tes3mp-vulkan-windows.zip` from the [releases](../../releases).
2. Unpack it into a folder of its own, not over another version of TES3MP and not into `Program Files`.
3. Start `openmw-launcher.exe`. The first time it looks for the files of Morrowind. You can turn on mods there, and "Play" opens the list of servers. Windows may say that it doesn't know the publisher, because the programs aren't signed. Click on "More info" and then on "Run anyway".

**Linux**: there are no downloads, see [BUILDING.md](BUILDING.md) for how to build the client.

The client uses the same configuration as TES3MP and OpenMW 0.47, `Documents\My Games\OpenMW` in Windows and `~/.config/openmw` in Linux. If one of them already works on your computer, there is nothing to set up and you don't need the launcher: `tes3mp-browser` is the list of servers. Otherwise start the launcher once, its wizard finds the files of the game.

`tes3mp` is the game itself. It takes the address of the server from `tes3mp-client-default.cfg` or from the command line:

    tes3mp --connect=127.0.0.1:25565

Effects
-------

Put .omwfx files into a folder named `Shaders` in your Data Files, and textures that belong to them where their readme says. Then turn them on in the settings window, Video > Shaders. Effects are applied in the order in which you turn them on. Effects for OpenMW 0.48 should work. If one doesn't, the reason is in the log.

An effect calculates every pixel of the picture anew, often more than once, so a few large ones can take ten times as long as the world itself. If the frame rate is too low, use fewer effects or a smaller render scale in Video > Detail: the picture is then drawn with fewer pixels and scaled up to the size of the window. With the environment variable `TES3MP_GPU_TIMING=1`, the log says how long each effect takes.

What doesn't work yet
---------------------

* Only NIF models are read, not the formats of OpenSceneGraph and not COLLADA.
* So far the client was tested in Linux, with an NVIDIA graphics card and with the integrated graphics of an Intel processor. The first players have started to use the Windows version. AMD cards should work, but nobody has reported about one yet.

If something goes wrong
-----------------------

The log is in the folder with the configuration, its name starts with `tes3mp-client`. It also names your graphics card and its driver. If the client crashes in Windows, there is also a file whose name ends with `-crash.dmp`. Please send both when you report a problem.

If the world is dark but the interface isn't, look at Gamma Correction in the settings window, Video. The normal value is 1.

Most other problems with the picture come from an old driver, so install the newest one for your graphics card first. There are also some environment variables to find out more:

| Variable | What it does |
|----------|--------------|
| `TES3MP_VALIDATE=1` | Writes the messages of the Vulkan validation layers to the log. They have to be installed. |
| `TES3MP_OFF=occlusion,lightgrid` | Turns off techniques of the renderer. The picture should look the same without them. There are `staticbatches`, `lightgrid`, `lateworld`, `latelatch`, `framequeue`, `reflex`, `watertest`, `occlusion` and `normals`. |
| `TES3MP_GPU_TIMING=1` | Writes to the log how long the graphics card needs for each part of the frame |

F3 and F4 show statistics on the screen, F12 takes a screenshot.

For developers
--------------

* [BUILDING.md](BUILDING.md): how to build the client and the server
* [ARCHITECTURE.md](ARCHITECTURE.md): how the code is organized, and how a frame is made
* [CONTRIBUTING.md](CONTRIBUTING.md): problems, ideas and pull requests

Credits
-------

* David Cernat, Stanislav Zhukov (Koncord) and all others who made TES3MP, see [tes3mp-credits.md](tes3mp-credits.md)
* The OpenMW team, see [AUTHORS.md](AUTHORS.md)
* The developers of vsgopenmw
* Robert Osfield and the contributors of VulkanSceneGraph
* Arseny Kapoulkine for [meshoptimizer](https://github.com/zeux/meshoptimizer)
* AMD for FidelityFX [FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) and [CAS](https://github.com/GPUOpen-Effects/FidelityFX-CAS), the scaling and the sharpening come from there

The AI tool Claude was used in the work on this version.

Font licenses: DejaVuLGCSansMono.ttf, see [files/mygui/DejaVuFontLicense.txt](files/mygui/DejaVuFontLicense.txt), and RussoOne-Regular.ttf, see [docs/license/RussoOne Font License.txt](docs/license/RussoOne%20Font%20License.txt)
