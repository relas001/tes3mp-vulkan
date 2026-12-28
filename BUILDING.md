Building
========

Linux
-----

You need a compiler with C++20, CMake, Ninja and these libraries: Boost, FFmpeg 5.1 or newer, OpenAL, OpenSceneGraph 3.6, SDL2, LZ4, FreeType, LuaJIT, glslang, SPIRV-Tools and the Vulkan headers and loader, 1.3.280 or newer. OpenSceneGraph is still needed for collision shapes and some calculations, but it doesn't draw anything.

In Arch Linux:

    sudo pacman -S --needed base-devel git cmake ninja boost ffmpeg openal openscenegraph sdl2-compat lz4 freetype2 luajit glslang spirv-tools vulkan-headers vulkan-icd-loader

1. Build the other libraries. The script downloads MyGUI, VulkanSceneGraph, vsgXchange, Bullet and CrabNet into the folder `deps` and builds them there. Nothing is installed in the system.

       vsg-port/build-deps.sh

2. Configure and build the client:

       vsg-port/configure.sh
       cmake --build build --target tes3mp

3. Start it:

       build/tes3mp

The folder `build` also contains the resources, so the client works right from there. The path of MyGUI is saved in the program, so don't move `deps`.

`cmake --build build --target tes3mp-server` builds the server.

The build uses all processor cores. If the memory isn't enough for that, let it compile fewer files at once, for example with `cmake --build build --target tes3mp -j 4`. For the libraries it's `JOBS=4 vsg-port/build-deps.sh`. The same goes for Windows.

The launcher, the installation wizard and the server list are turned off in `configure.sh`, because they need Qt 5 and the wizard also needs unshield (`qt5-base` and `unshield` in Arch Linux). To build them too:

    vsg-port/configure.sh -DBUILD_LAUNCHER=ON -DBUILD_WIZARD=ON -DBUILD_MWINIIMPORTER=ON -DBUILD_BROWSER=ON
    cmake --build build

Then start `build/openmw-launcher`. The editor and the small tools of OpenMW are turned off too and haven't been tested with this version.

Why these libraries aren't taken from the system
------------------------------------------------

* VulkanSceneGraph: `vsg-port/patches/vsg-1.1.16.patch` fixes some problems with several threads and with minimized windows, makes the upload of data faster and safe while the last frame is still being drawn, goes on with the memory of the computer when the graphics card has none left, stores compiled shaders on the disk and adds what the low latency mode needs.
* vsgXchange: `vsg-port/patches/vsgxchange-1.1.14.patch` fixes a memory leak with DDS textures. It's also built without OpenEXR, Assimp and curl, the client doesn't need them.
* MyGUI: with `vsg-port/patches/mygui-3.4.3.patch` hidden windows don't take any time. The patch also makes it work with the standard library of Clang, which the Windows version uses.
* Bullet: OpenMW needs the version with double precision, most distributions only have single precision.
* CrabNet: the network library of TES3MP, there are no packages for it.

Version check of the servers
----------------------------

A server compares the second line of `resources/version`, the hash of a commit, with its own. The packets are the same as in TES3MP 0.8.1, so CMake writes the hash of that release there. If you change the packets, change the hash in `CMakeLists.txt` too.

Windows
-------

The Windows version is built with Clang, in Windows itself or in Linux. Most libraries come from [MSYS2](https://www.msys2.org) as compiled packages, the others are built from the same sources as in Linux. Visual Studio isn't needed, and it isn't supported either.

If you use Windows, you need the 64-bit version of Windows 10 or 11 and about 10 GB of free space:

1. Install [MSYS2](https://www.msys2.org) and open "MSYS2 CLANG64" in the start menu. All commands below are for this window, the others of MSYS2 don't work.

2. Install the tools. If the first command closes the window, open it again and repeat the command.

       pacman -Syu
       pacman -S --needed git make mingw-w64-clang-x86_64-{clang,lld,llvm-tools,cmake,ninja,python,vulkan-headers}

3. Get the source code. The folder needs a short path without spaces, this makes `C:\tes3mp-vulkan`:

       cd /c
       git clone https://github.com/relas001/tes3mp-vulkan.git
       cd tes3mp-vulkan

If you use Linux, you need the packages from above and also Clang 23, LLD, LLVM, the code generators of Qt 5.15 and Python. In Arch Linux:

    sudo pacman -S --needed clang lld llvm qt5-base python

The rest is the same in Windows and in Linux:

1. Download the libraries, about 160 MB. They go into the folder `deps/windows`, `vsg-port/windows/packages.txt` is the list.

       vsg-port/windows/download.sh

   MSYS2 deletes old packages after some time. If one is gone, put the address of the newer one and its checksum into the list.

2. Build the other libraries:

       vsg-port/windows/build-deps.sh

3. Configure and build the client, the launcher, the installation wizard and the server list:

       vsg-port/windows/configure.sh
       cmake --build build-windows

4. Put everything that the players need into the folder `build-windows/package/tes3mp-vulkan-windows` and into an archive next to it:

       vsg-port/windows/pack.py

The client is ready to use in this folder. After a change in the code only the last two commands are needed, `cmake --build build-windows` and `vsg-port/windows/pack.py`. The client works in Wine too, so you can try it without Windows.

If the client crashes in Windows, it writes a file whose name ends with `-crash.dmp` next to the log. This shows where it happened, if the folder `build-windows/package` is still from the same build:

    vsg-port/windows/read_crash.py tes3mp-client-2026-12-25-12_00_00-crash.dmp

Let GitHub build it
-------------------

GitHub builds the client for Windows after every change, and does the same in your copy of the repository. So you can change something without installing anything: make a fork, turn on the builds on its page "Actions" and edit the files. When the build is finished, the archive is at the bottom of its page, under "Artifacts".
