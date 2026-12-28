# SPDX-License-Identifier: GPL-3.0-or-later
# libvpx (BSD-3-Clause; x86inc macros ISC) for the host nn::codec VP9/VP8 decoders (src/media/video_codec.cpp).
# libvpx builds with its own configure script, not CMake, so it is taken prebuilt from vcpkg, static with the static MSVC runtime (/MT)
# like everything else here:
#     vcpkg install libvpx:x64-windows-static        (vcpkg port libvpx 1.16.0#3)
# NXRT_LIBVPX_ROOT points at that install (default: C:/vcpkg, then $VCPKG_ROOT) (the folder with include/vpx and lib/vpx.lib). Without it the runtime builds without the
# decoders (NXRT_HAVE_LIBVPX=0) and Switch 2 movies are left out.
set(NXRT_LIBVPX_ROOT "" CACHE PATH "vcpkg x64-windows-static install with libvpx (include/vpx, lib/vpx.lib); empty: look in the usual places")
set(_nxrt_vpx_roots "${NXRT_LIBVPX_ROOT}" "C:/vcpkg/installed/x64-windows-static")
if(DEFINED ENV{VCPKG_ROOT})
    list(APPEND _nxrt_vpx_roots "$ENV{VCPKG_ROOT}/installed/x64-windows-static")
endif()
list(TRANSFORM _nxrt_vpx_roots APPEND "/include" OUTPUT_VARIABLE _nxrt_vpx_inc)
list(TRANSFORM _nxrt_vpx_roots APPEND "/lib" OUTPUT_VARIABLE _nxrt_vpx_lib)
if(NXRT_LINUX)   # Linux port: the distribution's packages (libvpx-devel)
    find_path(NXRT_LIBVPX_INCLUDE vpx/vpx_decoder.h)
    find_library(NXRT_LIBVPX_LIB NAMES vpx)
else()
    find_path(NXRT_LIBVPX_INCLUDE vpx/vpx_decoder.h PATHS ${_nxrt_vpx_inc} NO_DEFAULT_PATH)
    find_library(NXRT_LIBVPX_LIB NAMES vpx vpxmt PATHS ${_nxrt_vpx_lib} NO_DEFAULT_PATH)
endif()
if(NXRT_LIBVPX_INCLUDE AND NXRT_LIBVPX_LIB)
    message(STATUS "nxrt: libvpx ${NXRT_LIBVPX_LIB} (host VP9/VP8 decoders)")
    target_include_directories(nxrt SYSTEM PRIVATE "${NXRT_LIBVPX_INCLUDE}")
    target_link_libraries(nxrt PUBLIC "${NXRT_LIBVPX_LIB}")
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_LIBVPX=1)
else()
    message(STATUS "nxrt: libvpx not found (looked in: ${_nxrt_vpx_roots}): no host video decoders")
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_LIBVPX=0)
endif()

# libvorbis (BSD-3-Clause) for the movie player's sound (src/media/movie_adec.cpp, movie::AudioDecoder). Prebuilt from vcpkg
# like libvpx:  vcpkg install libvorbis:x64-windows-static
# NXRT_VORBIS_ROOT points at that install (default: C:/vcpkg, then $VCPKG_ROOT). Without it the film is silent
# (NXRT_HAVE_VORBIS=0) and the picture is unaffected; the release project (xc2/release) detects the same library on its own.
set(NXRT_VORBIS_ROOT "" CACHE PATH "vcpkg x64-windows-static install with libvorbis (include/vorbis, lib/vorbis.lib); empty: look in the usual places")
set(_nxrt_vorbis_roots "${NXRT_VORBIS_ROOT}" "C:/vcpkg/installed/x64-windows-static")
if(DEFINED ENV{VCPKG_ROOT})
    list(APPEND _nxrt_vorbis_roots "$ENV{VCPKG_ROOT}/installed/x64-windows-static")
endif()
list(TRANSFORM _nxrt_vorbis_roots APPEND "/include" OUTPUT_VARIABLE _nxrt_vorbis_inc)
list(TRANSFORM _nxrt_vorbis_roots APPEND "/lib" OUTPUT_VARIABLE _nxrt_vorbis_lib)
if(NXRT_LINUX)   # Linux port: the distribution's packages (libvorbis-devel, libogg-devel)
    find_path(NXRT_VORBIS_INCLUDE vorbis/codec.h)
    find_library(NXRT_VORBIS_LIB NAMES vorbis)
    find_library(NXRT_OGG_LIB NAMES ogg)
else()
    find_path(NXRT_VORBIS_INCLUDE vorbis/codec.h PATHS ${_nxrt_vorbis_inc} NO_DEFAULT_PATH)
    find_library(NXRT_VORBIS_LIB NAMES vorbis PATHS ${_nxrt_vorbis_lib} NO_DEFAULT_PATH)
    find_library(NXRT_OGG_LIB NAMES ogg PATHS ${_nxrt_vorbis_lib} NO_DEFAULT_PATH)
endif()
if(NXRT_VORBIS_INCLUDE AND NXRT_VORBIS_LIB AND NXRT_OGG_LIB)
    message(STATUS "nxrt: libvorbis ${NXRT_VORBIS_LIB} (movie audio)")
    target_include_directories(nxrt SYSTEM PRIVATE "${NXRT_VORBIS_INCLUDE}")
    target_link_libraries(nxrt PUBLIC "${NXRT_VORBIS_LIB}" "${NXRT_OGG_LIB}")
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_VORBIS=1)
else()
    message(STATUS "nxrt: libvorbis not found (looked in: ${_nxrt_vorbis_roots}): the film stays silent")
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_VORBIS=0)
endif()

# dav1d (BSD-2-Clause, third_party/dav1d) for the Switch 2 movie player's AV1 decoder (src/media/movie_vdec.cpp): built from source, C only.
option(NXRT_DAV1D "Build dav1d for AV1 movies (src/media/movie_vdec.cpp)" ON)
if(NXRT_DAV1D AND NXRT_LINUX)
    # Linux port: the distribution's dav1d (libdav1d-devel), which carries upstream's assembly; the vendored copy is configured for Windows.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(NXRT_SYS_DAV1D REQUIRED IMPORTED_TARGET dav1d)
    target_link_libraries(nxrt PUBLIC PkgConfig::NXRT_SYS_DAV1D)
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_DAV1D=1)
elseif(NXRT_DAV1D)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../third_party/dav1d" "${CMAKE_BINARY_DIR}/third_party/dav1d")
    target_link_libraries(nxrt PUBLIC nxrt_dav1d)
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_DAV1D=1)
else()
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_DAV1D=0)
endif()

# FFmpeg's hardware decoders for the films on Linux (src/media/video_ffmpeg.cpp): Vulkan Video on every vendor and NVDEC on NVIDIA; and its
# Opus decoder (with libswresample, which it needs) for a game's own voice player. Windows
# points NXRT_FFMPEG_DIR at a prebuilt shared FFmpeg (CMakeLists.txt); here the three libraries are built from the pinned release, static and
# cut down to what the film path uses. LGPL-2.1-or-later (no --enable-gpl). The drivers are opened at run time, so the result needs neither
# libvulkan nor libcuda to start, and without them the CPU decoders (dav1d, libvpx) take over as before. The assembly is left out: the CPU
# side of these decoders only parses headers.
option(NXRT_LINUX_FFMPEG "Linux: build FFmpeg's hardware film decoders (Vulkan Video, NVDEC) from source" ON)
if(NXRT_LINUX AND NXRT_LINUX_FFMPEG AND NXRT_BUILD_GFX AND NOT NXRT_FFMPEG_DIR)
    find_program(NXRT_MAKE NAMES make gmake)
    find_program(NXRT_PKG_CONFIG NAMES pkg-config pkgconf)
    if(NOT NXRT_MAKE OR NOT NXRT_PKG_CONFIG)
        message(FATAL_ERROR "nxrt: the hardware film decoders are built with make and pkg-config; install them or pass -DNXRT_LINUX_FFMPEG=OFF (films are then decoded on the CPU)")
    endif()
    include(ExternalProject)
    set(_ff "${CMAKE_BINARY_DIR}/ffmpeg")
    include(ProcessorCount)
    ProcessorCount(_ff_jobs)
    if(_ff_jobs GREATER 8 OR _ff_jobs EQUAL 0)
        set(_ff_jobs 8)
    endif()
    # nv-codec-headers n13.0.19.1 (MIT): the declarations of the NVIDIA driver's decoder, which FFmpeg opens with dlopen
    ExternalProject_Add(nxrt_nv_codec_headers
        URL https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/n13.0.19.1.tar.gz
        URL_HASH SHA256=c293161bd92dac53f2f8fab08abcd4f96773c3644a57b23c2260b4be2311ab2f
        DOWNLOAD_NAME nv-codec-headers-n13.0.19.1.tar.gz
        DOWNLOAD_DIR "${NXRT_DEPS_DIR}"
        PREFIX "${_ff}/nv"
        BUILD_IN_SOURCE ON
        CONFIGURE_COMMAND ""
        BUILD_COMMAND ""
        INSTALL_COMMAND "${NXRT_MAKE}" -s install "PREFIX=${_ff}/install")
    # FFmpeg 9.0.3, released by ffmpeg.org (signed with the FFmpeg release key)
    ExternalProject_Add(nxrt_ffmpeg
        URL https://ffmpeg.org/releases/ffmpeg-9.0.3.tar.xz
        URL_HASH SHA256=ca9648b3add91f598ae8fecdddc18d8e58adc210efff22fd14a3ed39664aa7da
        DOWNLOAD_DIR "${NXRT_DEPS_DIR}"
        PREFIX "${_ff}/src"
        DEPENDS nxrt_nv_codec_headers
        CONFIGURE_COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${_ff}/install/lib/pkgconfig" <SOURCE_DIR>/configure
            "--prefix=${_ff}/install" "--cc=${CMAKE_C_COMPILER}" "--extra-cflags=-I${CMAKE_BINARY_DIR}/_deps/vulkan_headers-src/include"
            --enable-static --disable-shared --enable-pic --disable-debug --disable-programs --disable-doc --disable-autodetect --disable-x86asm
            --disable-everything --disable-avdevice --disable-avfilter --disable-avformat --disable-swscale --disable-network
            --enable-vulkan --enable-ffnvcodec --enable-cuda --enable-nvdec
            --enable-swresample --enable-decoder=av1,vp9,vp8,opus --enable-hwaccel=av1_vulkan,vp9_vulkan,av1_nvdec,vp9_nvdec,vp8_nvdec
        BUILD_COMMAND "${NXRT_MAKE}" -s "-j${_ff_jobs}"
        INSTALL_COMMAND "${NXRT_MAKE}" -s install
        BUILD_BYPRODUCTS "${_ff}/install/lib/libavcodec.a" "${_ff}/install/lib/libswresample.a" "${_ff}/install/lib/libavutil.a")
    file(MAKE_DIRECTORY "${_ff}/install/include")
    add_dependencies(nxrt nxrt_ffmpeg)
    target_include_directories(nxrt SYSTEM PRIVATE "${_ff}/install/include")
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_FFMPEG=1)
    # --exclude-libs: a shared object linked from these (libxc2_rt.so) must not export another copy of the av_* names
    target_link_libraries(nxrt PUBLIC "${_ff}/install/lib/libavcodec.a" "${_ff}/install/lib/libswresample.a" "${_ff}/install/lib/libavutil.a" m)
    target_link_options(nxrt INTERFACE "LINKER:--exclude-libs,libavcodec.a:libswresample.a:libavutil.a")
    message(STATUS "nxrt: hardware film decoders from FFmpeg 9.0.3 (Vulkan Video, NVDEC), built from source")
endif()
