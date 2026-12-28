# Builds for 64-bit Windows in Linux or in Windows: clang and lld of the system, headers and libraries of MSYS2 (CLANG64)

get_filename_component(TES3MP_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(WIN "${TES3MP_ROOT}/deps/windows")

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_SYSROOT "${WIN}/sysroot/clang64")

set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_RC_COMPILER llvm-windres)
find_program(CMAKE_AR llvm-ar REQUIRED)
find_program(CMAKE_RANLIB llvm-ranlib REQUIRED)

set(CMAKE_C_COMPILER_TARGET x86_64-w64-windows-gnu)
set(CMAKE_CXX_COMPILER_TARGET x86_64-w64-windows-gnu)
# Keeps the paths of this computer out of the programs
set(CMAKE_C_FLAGS_INIT "-fmacro-prefix-map=${TES3MP_ROOT}/=")
if (NOT CMAKE_HOST_WIN32)
    # See download.sh
    string(PREPEND CMAKE_C_FLAGS_INIT "-resource-dir ${WIN}/resource -idirafter ${WIN}/casefix ")
endif()
set(CMAKE_CXX_FLAGS_INIT "${CMAKE_C_FLAGS_INIT} -stdlib=libc++")
foreach(kind EXE SHARED MODULE)
    set(CMAKE_${kind}_LINKER_FLAGS_INIT "-fuse-ld=lld -rtlib=compiler-rt -unwindlib=libunwind")
endforeach()

# Programs come from the system, everything else only from here
file(GLOB sdl2 "${WIN}/SDL2-*/x86_64-w64-mingw32")
set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}" "${WIN}/libs" "${sdl2}")
# Without this CMake would only look into subfolders when it runs in Windows
set(CMAKE_SYSTEM_PREFIX_PATH /)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
