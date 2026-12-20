# SPDX-License-Identifier: GPL-3.0-or-later
# Native Linux build: one static xc2_boot executable = the runtime (third_party/fefw-recomp/runtime) + the xc2 boot code + the
# libraries lifted from the player's own dump. There is no DLL split here (that exists so Zig can link a Windows exe without MSVC).
#
#   cmake -S xc2/release/linux -B <build dir outside the checkout> -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DXC2_LIFT_DIR=<dir holding main, sdk, subsdk0..3, rtld>
#   cmake --build <build dir>
#
# Nothing here is derived from the game: the lifted C++ is read from XC2_LIFT_DIR, which the player produces from their own dump
# (tools/build/build.ps1 -LiftOnly on Windows). It is never copied into this repository.
cmake_minimum_required(VERSION 3.25)
project(xc2_boot_linux C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "this project is the Linux build; Windows uses xc2/release/CMakeLists.txt")
endif()

get_filename_component(XC2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(FEFW "${XC2_ROOT}/third_party/fefw-recomp")
set(XC2_LIFT_DIR "" CACHE PATH "Directory holding the lifted module sources (main sdk subsdk0 subsdk1 subsdk2 subsdk3 rtld)")
# The release split, as on Windows (xc2/release/CMakeLists.txt): libxc2_rt.so holds the runtime and the boot code, and the player's exe is the
# small xc2/src/xc2_stub.cpp plus the lifted code, which Set up compiles with the zig that travels in the AppImage. Nothing lifted is built here.
option(XC2_SPLIT_RT "build libxc2_rt.so (runtime + boot code) instead of the all-in-one xc2_boot" OFF)
if(NOT XC2_SPLIT_RT AND (NOT XC2_LIFT_DIR OR NOT IS_DIRECTORY "${XC2_LIFT_DIR}/main"))
    message(FATAL_ERROR "pass -DXC2_LIFT_DIR=<dir with main, sdk, subsdk0..3, rtld>: the lifted sources of your own dump")
endif()

if(NOT DEFINED XC2_BUILD_STAMP)
    execute_process(COMMAND git -C "${XC2_ROOT}" describe --tags --always --dirty
                    OUTPUT_VARIABLE XC2_BUILD_STAMP OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _stamp_rc)
    if(_stamp_rc OR NOT XC2_BUILD_STAMP)
        set(XC2_BUILD_STAMP "unknown")
    endif()
endif()
message(STATUS "xc2 build stamp: ${XC2_BUILD_STAMP}")

set(NXRT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NXRT_BUILD_GFX ON CACHE BOOL "" FORCE)
set(NXRT_BUILD_GAMES ON CACHE BOOL "" FORCE)
set(NXRT_GAMES "xc2ns2" CACHE STRING "" FORCE)
set(NXRT_TEST_GAME "xc2ns2" CACHE STRING "" FORCE)
set(NXRT_RECOMP_INCLUDE "${FEFW}/recomp/include" CACHE PATH "")
if(XC2_SPLIT_RT)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)   # everything below ends up inside a shared object
endif()
add_subdirectory("${FEFW}/runtime" runtime)

if(XC2_SPLIT_RT)
    set(X "${XC2_ROOT}/xc2/src")
    add_library(xc2_rt SHARED
        "${X}/xc2_boot.cpp" "${X}/aegis/xc2_dual_aegis.cpp" "${X}/boot/xc2_shader_prepare.cpp" "${X}/diag/xc2_probes.cpp"
        "${X}/display/xc2_native_res.cpp" "${X}/env/xc2_world_env_debug.cpp" "${X}/fps/xc2_frame_rate.cpp"
        "${X}/gfx/xc2_manual_exposure.cpp" "${X}/gfx/xc2_qte_ring.cpp" "${X}/grass/xc2_seam_grass.cpp"
        "${X}/input/xc2_live_input.cpp" "${X}/pbr/xc2_pbr_lighting.cpp" "${X}/physics/xc2_bone_probe.cpp"
        "${X}/play/xc2_play_defaults.cpp"
        "${X}/x2_opus301.cpp" "${X}/x2_audio301.cpp" "${X}/xc2_nav_overlay.cpp" "${X}/xc2_nav_mesh.cpp"
        "${X}/xc2_party_overlay.cpp" "${X}/xc2_game_state.cpp" "${X}/xc2_party_switch.cpp" "${X}/xc2_wardrobe.cpp"
        "${X}/xc2_weapon_transmog.cpp" "${X}/xc2_gfx_enhance.cpp" "${X}/xc2_prompts.cpp" "${X}/xc2_toon_grad.cpp"
        "${X}/voice/xc2_voice_db.cpp" "${X}/voice/xc2_voice_director.cpp" "${X}/voice/xc2_voice_renderer.cpp"
        "${X}/voice/xc2_voice_hooks.cpp" "${X}/voice/xc2_voice_overlay.cpp")
    target_include_directories(xc2_rt BEFORE PRIVATE "${FEFW}/runtime/src/os/posix/include")
    target_include_directories(xc2_rt PRIVATE "${FEFW}/recomp/include" "${FEFW}/runtime/include" "${FEFW}/runtime/games"
                                              "${FEFW}/runtime/src/gfx/play" "${X}")
    FetchContent_GetProperties(sdl3)
    if(sdl3_SOURCE_DIR)
        target_include_directories(xc2_rt SYSTEM PRIVATE "${sdl3_SOURCE_DIR}/include")
    endif()
    target_compile_definitions(xc2_rt PRIVATE XC2_RT_DLL=1 XC2_MODULES_7=1 NXRT_LINUX=1 NOMINMAX WIN32_LEAN_AND_MEAN
                                              XC2_BUILD_STAMP="${XC2_BUILD_STAMP}")
    target_compile_options(xc2_rt PRIVATE -fno-strict-aliasing -ffp-contract=off -mcx16 -mfma -fPIC -fno-omit-frame-pointer -fms-extensions
                           -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unknown-pragmas -Wno-deprecated-declarations
                           "SHELL:-include ${FEFW}/runtime/src/os/posix/include/nxrt_crt_compat.h")
    target_link_libraries(xc2_rt PRIVATE nxrt_game_xc2ns2_core nxrt_gfx nxrt)
    # The lifted code in the player's exe imports what src/xc2_rt.def lists on Windows. Those functions sit in static archives nothing in the
    # library itself references, so the linker would drop them: -u keeps each one, and a shared object exports everything it keeps.
    file(STRINGS "${XC2_ROOT}/xc2/release/src/xc2_rt.def" _def_lines)
    foreach(_l ${_def_lines})
        if(_l MATCHES "^[ \t]+([A-Za-z_][A-Za-z0-9_]*)([ \t]+DATA)?[ \t]*$")
            target_link_options(xc2_rt PRIVATE "LINKER:-u,${CMAKE_MATCH_1}")
        endif()
    endforeach()
    # the host frames in a crash dump are named through dladdr
    target_link_options(xc2_rt PRIVATE -rdynamic)
    return()
endif()

# ---- the lifted modules ------------------------------------------------------------------------------------------------------
# The flags the Windows release build uses (tools/build/build-release.ps1), minus the Windows target and Zig's -mcpu.
set(XC2_MODULES main sdk subsdk0 subsdk1 subsdk2 subsdk3 rtld)
set(XC2_LIFT_FLAGS -O1 -w -fno-exceptions -fno-rtti -fno-strict-aliasing -ffp-contract=off -fno-math-errno -fno-threadsafe-statics
                   -mcx16 -msse4.2 -mpopcnt -mavx -mfma)
set(XC2_LIFT_OBJECTS "")
foreach(m ${XC2_MODULES})
    file(GLOB _srcs CONFIGURE_DEPENDS "${XC2_LIFT_DIR}/${m}/*.cpp")
    if(NOT _srcs)
        message(FATAL_ERROR "no lifted sources for ${m} in ${XC2_LIFT_DIR}/${m}")
    endif()
    add_library(xc2_lift_${m} OBJECT ${_srcs})
    target_include_directories(xc2_lift_${m} PRIVATE "${FEFW}/recomp/include" "${XC2_LIFT_DIR}/${m}")
    target_compile_definitions(xc2_lift_${m} PRIVATE NX_INLINE_INDIRECT=1)
    target_compile_options(xc2_lift_${m} PRIVATE ${XC2_LIFT_FLAGS})
    list(APPEND XC2_LIFT_OBJECTS $<TARGET_OBJECTS:xc2_lift_${m}>)
endforeach()

# ---- the boot code -----------------------------------------------------------------------------------------------------------
set(X "${XC2_ROOT}/xc2/src")
add_executable(xc2_boot
    "${X}/xc2_boot.cpp" "${X}/aegis/xc2_dual_aegis.cpp" "${X}/boot/xc2_shader_prepare.cpp" "${X}/diag/xc2_probes.cpp"
        "${X}/display/xc2_native_res.cpp" "${X}/env/xc2_world_env_debug.cpp" "${X}/fps/xc2_frame_rate.cpp"
        "${X}/gfx/xc2_manual_exposure.cpp" "${X}/gfx/xc2_qte_ring.cpp" "${X}/grass/xc2_seam_grass.cpp"
        "${X}/input/xc2_live_input.cpp" "${X}/pbr/xc2_pbr_lighting.cpp" "${X}/physics/xc2_bone_probe.cpp"
        "${X}/play/xc2_play_defaults.cpp"
        "${X}/x2_opus301.cpp" "${X}/x2_audio301.cpp" "${X}/xc2_nav_overlay.cpp" "${X}/xc2_nav_mesh.cpp"
    "${X}/xc2_party_overlay.cpp" "${X}/xc2_game_state.cpp" "${X}/xc2_party_switch.cpp" "${X}/xc2_wardrobe.cpp"
    "${X}/xc2_weapon_transmog.cpp" "${X}/xc2_gfx_enhance.cpp" "${X}/xc2_prompts.cpp" "${X}/xc2_toon_grad.cpp"
    "${X}/voice/xc2_voice_db.cpp" "${X}/voice/xc2_voice_director.cpp" "${X}/voice/xc2_voice_renderer.cpp"
    "${X}/voice/xc2_voice_hooks.cpp" "${X}/voice/xc2_voice_overlay.cpp"
    ${XC2_LIFT_OBJECTS})
# The Windows stand-in headers come first, as for the runtime itself.
target_include_directories(xc2_boot BEFORE PRIVATE "${FEFW}/runtime/src/os/posix/include")
target_include_directories(xc2_boot PRIVATE "${FEFW}/recomp/include" "${FEFW}/runtime/include" "${FEFW}/runtime/games"
                                            "${FEFW}/runtime/src/gfx/play" "${X}")
FetchContent_GetProperties(sdl3)
if(sdl3_SOURCE_DIR)
    target_include_directories(xc2_boot SYSTEM PRIVATE "${sdl3_SOURCE_DIR}/include")
endif()
target_compile_definitions(xc2_boot PRIVATE XC2_MODULES_7=1 NXRT_LINUX=1 NOMINMAX WIN32_LEAN_AND_MEAN XC2_BUILD_STAMP="${XC2_BUILD_STAMP}")
target_compile_options(xc2_boot PRIVATE -fno-strict-aliasing -ffp-contract=off -mcx16 -mfma -fPIC -fno-omit-frame-pointer -fms-extensions
                       -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unknown-pragmas -Wno-deprecated-declarations
                       "SHELL:-include ${FEFW}/runtime/src/os/posix/include/nxrt_crt_compat.h")
# Everything lifted is compiled without -fPIC defaults being an issue: the executable is position independent, and the guest ranges
# (0x71_0000_0000 and up) stay free because the loader places a PIE near 0x55..., far below them.
target_link_libraries(xc2_boot PRIVATE nxrt_game_xc2ns2_core nxrt_gfx nxrt)
# -rdynamic: host frames are named through dladdr (runtime/src/os/posix/symbols_posix.cpp).
target_link_options(xc2_boot PRIVATE -rdynamic)
