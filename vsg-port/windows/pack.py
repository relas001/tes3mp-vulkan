#!/usr/bin/env python3
"""Puts the Windows build into a folder and a zip archive, together with the libraries that it needs.

    vsg-port/windows/pack.py [build folder]

The result is in the folder package of the build folder. The programs in package/symbols still have the line numbers, keep
them for crash reports, see BUILDING.md."""

import pathlib
import re
import shutil
import subprocess
import sys
import zipfile
from urllib.parse import unquote

SOURCE = pathlib.Path(__file__).resolve().parents[2]
WIN = SOURCE / 'deps' / 'windows'
SYSROOT = WIN / 'sysroot' / 'clang64'
SDL = next(WIN.glob('SDL2-*'))
FFMPEG = next(WIN.glob('ffmpeg-*'))

NAME = 'tes3mp-vulkan-windows'
PROGRAMS = ['tes3mp', 'openmw-launcher', 'openmw-wizard', 'openmw-iniimporter', 'tes3mp-browser']

# Libraries that are loaded by name, so no program lists them: picture formats, the window system and the look of Qt
PLUGINS = [
    *(('bin/osgPlugins-3.6.5/mingw_osgdb_%s.dll' % name, 'osgPlugins-3.6.5') for name in ('bmp', 'dds', 'jpeg', 'png', 'tga')),
    ('share/qt5/plugins/platforms/qwindows.dll', 'platforms'),
    ('share/qt5/plugins/styles/qwindowsvistastyle.dll', 'styles'),
]

# Part of Windows. vulkan-1.dll comes with the driver of the graphics card.
SYSTEM = {name + '.dll' for name in '''advapi32 avrt bcrypt bcryptprimitives cfgmgr32 comctl32 comdlg32 crypt32 d2d1 d3d11
d3d9 dbghelp dnsapi dwmapi dwrite dxgi gdi32 glu32 imm32 iphlpapi kernel32 mpr msimg32 msvcrt ncrypt netapi32 ntdll ole32
oleaut32 opengl32 psapi rpcrt4 secur32 setupapi shell32 shlwapi synchronization ucrtbase user32 userenv usp10 uxtheme
version vulkan-1 winmm winspool ws2_32 wsock32 wtsapi32'''.split()}

LICENSES = {
    'Base64': [SOURCE / 'extern/Base64/Base64.h'],
    'Bullet': [SOURCE / 'deps/bullet-double/LICENSE.txt'],
    'CrabNet': [SOURCE / 'deps/CrabNet/LICENSE'],
    'DejaVu': [SOURCE / 'files/mygui/DejaVuFontLicense.txt'],
    'FFmpeg': [FFMPEG / 'COPYING.LGPLv2.1', FFMPEG / 'LICENSE.md'],
    'icu': [*SYSROOT.glob('share/icu/*/LICENSE')],
    'meshoptimizer': [SOURCE / 'extern/meshoptimizer/LICENSE.md'],
    'MyGUI': [SOURCE / 'deps/mygui-src/COPYING.MIT'],
    'osg-ffmpeg-videoplayer': [SOURCE / 'extern/osg-ffmpeg-videoplayer/License.txt'],
    'PicoSHA2': [SOURCE / 'extern/PicoSHA2/picosha2.h'],
    'RussoOne': [SOURCE / 'docs/license/RussoOne Font License.txt'],
    'SDL2': [SDL / 'LICENSE.txt'],
    'VulkanSceneGraph': [SOURCE / 'deps/vsg/LICENSE.md'],
    'vsgXchange': [SOURCE / 'deps/vsgxchange/LICENSE.md'],
}

LICENSES_TEXT = '''\
These folders contain the licenses of the libraries and fonts that this version of TES3MP uses. The source code of this
version is here:

https://github.com/relas001/tes3mp-vulkan

OpenAL Soft may be used under the LGPL 2.1, its text is FFmpeg/COPYING.LGPLv2.1.

Base64 and PicoSHA2 have their license at the beginning of the file. The license of AMD FidelityFX is at the beginning of
resources/shaders/postprocess/upscale.comp.

MyGUI, VulkanSceneGraph, vsgXchange, Bullet and CrabNet are built by vsg-port/windows/build-deps.sh in the source code of
TES3MP. vsg-port/build-deps.sh has the addresses of their sources, the changes are in vsg-port/patches.

SDL2 and FFmpeg are from here:

{downloads}

The other libraries are compiled packages of MSYS2. These pages have links to their sources:

{packages}
'''


def imports(path):
    text = subprocess.run(['llvm-readobj', '--coff-imports', path], capture_output=True, text=True, check=True).stdout
    return sorted({name.lower() for name in re.findall(r'^\s+Name: (\S+\.(?:dll|drv))\s*$', text, re.M | re.I)})


def is_system(name):
    return name in SYSTEM or name.startswith(('api-ms-win-', 'ext-ms-')) or name.endswith('.drv')


def add_libraries(folder):
    available = {path.name.lower(): path for place in (SYSROOT / 'bin', SDL / 'x86_64-w64-mingw32/bin') for path in place.glob('*.dll')}
    todo = [path for path in folder.rglob('*') if path.suffix in ('.exe', '.dll')]
    present = {path.name.lower() for path in todo}
    while todo:
        path = todo.pop()
        for name in imports(path):
            if name in present or is_system(name):
                continue
            if name not in available:
                sys.exit(f'{path.name} needs {name}, but there is no such library')
            present.add(name)
            todo.append(pathlib.Path(shutil.copy2(available[name], folder)))


def sources():
    addresses = re.findall(r'^[0-9a-f]{64} (\S+)$', (SOURCE / 'vsg-port/windows/packages.txt').read_text(), re.M)
    downloads, packages = [], []
    for address in addresses:
        package = re.fullmatch(r'.*/(mingw-w64-clang-x86_64-.+)-([^-]+-[^-]+)-any\.pkg\.tar\.zst', address)
        if package:
            packages.append(f'https://packages.msys2.org/package/{package[1]}  {unquote(package[2])}')
        else:
            downloads.append(address)
    return {'downloads': '\n'.join(downloads), 'packages': '\n'.join(packages)}


def add_licenses(folder):
    for name, files in LICENSES.items():
        (folder / name).mkdir(parents=True)
        for file in files:
            shutil.copy2(file, folder / name)
    shutil.copytree(SYSROOT / 'share/licenses', folder, dirs_exist_ok=True)
    (folder / 'README.txt').write_text(LICENSES_TEXT.format(**sources()), newline='\r\n')


def main():
    build = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else SOURCE / 'build-windows').resolve()
    package = build / 'package'
    shutil.rmtree(package, ignore_errors=True)
    folder = package / NAME
    symbols = package / 'symbols'
    folder.mkdir(parents=True)
    symbols.mkdir()

    for name in PROGRAMS:
        shutil.copy2(build / f'{name}.exe', symbols)
        subprocess.run(['llvm-strip', '--strip-all', '-o', folder / f'{name}.exe', build / f'{name}.exe'], check=True)
    for path, target in PLUGINS:
        (folder / target).mkdir(exist_ok=True)
        shutil.copy2(SYSROOT / path, folder / target)
    add_libraries(folder)

    shutil.copytree(build / 'resources', folder / 'resources')
    for name in ('defaults.bin', 'gamecontrollerdb.txt', 'tes3mp-client-default.cfg'):
        shutil.copy2(build / name, folder)
    shutil.copy2(build / 'openmw.cfg.install', folder / 'openmw.cfg')
    for name, target in (('README.md', 'README.txt'), ('LICENSE', 'LICENSE.txt'), ('AUTHORS.md', 'AUTHORS.txt'),
                         ('tes3mp-credits.md', 'tes3mp-credits.txt')):
        shutil.copy2(SOURCE / name, folder / target)
    add_licenses(folder / 'licenses')

    archive = package / f'{NAME}.zip'
    with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as output:
        for path in sorted(folder.rglob('*')):
            if path.is_file():
                output.write(path, path.relative_to(package))
    size = sum(path.stat().st_size for path in folder.rglob('*') if path.is_file())
    print(f'{archive}, {archive.stat().st_size / 1e6:.0f} MB, unpacked {size / 1e6:.0f} MB')


main()
