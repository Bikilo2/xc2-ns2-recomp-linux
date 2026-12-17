# SPDX-License-Identifier: GPL-3.0-or-later
# Cross-compile the Windows x86-64 build from Linux with clang-cl, lld-link and a Windows SDK + MSVC CRT laid out by
# xwin (https://github.com/Jake-Shadle/xwin; `xwin --accept-license splat --output <dir>` downloads Microsoft's
# redistributable files, so running it means accepting Microsoft's licence terms).
#
#   cmake -S <source> -B <build outside the checkout> -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=tools/build/toolchain-windows-xwin.cmake -DXWIN_DIR=<xwin splat folder>
#
# XWIN_DIR may also come from the environment. LLVM tools (clang-cl, lld-link, llvm-rc, llvm-mt, llvm-lib) must be on
# PATH. The output cannot be run on Linux; check it with llvm-readobj --file-headers --coff-imports.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

# the compiler probe re-reads this file in its own project: hand it the value
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES XWIN_DIR)
if(NOT XWIN_DIR AND DEFINED ENV{XWIN_DIR})
    set(XWIN_DIR "$ENV{XWIN_DIR}")
endif()
if(NOT XWIN_DIR OR NOT EXISTS "${XWIN_DIR}/crt/include")
    message(FATAL_ERROR "XWIN_DIR must point at an `xwin splat` folder (it has crt/ and sdk/); got '${XWIN_DIR}'")
endif()
set(XWIN_DIR "${XWIN_DIR}" CACHE PATH "xwin splat folder")

set(CMAKE_C_COMPILER clang-cl)
set(CMAKE_CXX_COMPILER clang-cl)
set(CMAKE_LINKER lld-link)
set(CMAKE_AR llvm-lib)
set(CMAKE_RC_COMPILER llvm-rc)
set(CMAKE_MT llvm-mt)
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)

set(_sdk "${XWIN_DIR}/sdk")
set(_crt "${XWIN_DIR}/crt")
# Windows headers are included with the capitalisation Microsoft documents, xwin lays some out in lower case and a Linux file system
# tells them apart: a folder in the build tree holds the few mixed-case names the sources use (symbolic links, no copies).
set(_case "${CMAKE_BINARY_DIR}/xwin-case")
file(MAKE_DIRECTORY "${_case}")
foreach(_pair "Softpub.h|softpub.h")
    string(REPLACE "|" ";" _pair "${_pair}")
    list(GET _pair 0 _want)
    list(GET _pair 1 _have)
    if(EXISTS "${_sdk}/include/um/${_have}" AND NOT EXISTS "${_case}/${_want}")
        file(CREATE_LINK "${_sdk}/include/um/${_have}" "${_case}/${_want}" SYMBOLIC)
    endif()
endforeach()
set(_inc
    /imsvc "${_case}"
    /imsvc "${_crt}/include"
    /imsvc "${_sdk}/include/ucrt"
    /imsvc "${_sdk}/include/um"
    /imsvc "${_sdk}/include/shared"
    /imsvc "${_sdk}/include/winrt"
    /imsvc "${_sdk}/include/cppwinrt")
string(REPLACE ";" " " _inc_flags "${_inc}")
set(CMAKE_C_FLAGS_INIT "--target=x86_64-pc-windows-msvc ${_inc_flags}")
set(CMAKE_CXX_FLAGS_INIT "--target=x86_64-pc-windows-msvc ${_inc_flags}")
set(CMAKE_RC_FLAGS_INIT "-I${_sdk}/include/um -I${_sdk}/include/shared -I${_sdk}/include/ucrt -I${_crt}/include")
set(_libs "/libpath:${_crt}/lib/x86_64 /libpath:${_sdk}/lib/um/x86_64 /libpath:${_sdk}/lib/ucrt/x86_64")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_libs}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_libs}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_libs}")
set(CMAKE_STATIC_LINKER_FLAGS_INIT "")
# Static MSVC runtime, as the native Windows build uses.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# Programs run on the build machine, libraries and headers come from the sysroot only.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH "${XWIN_DIR}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
