AMD FidelityFX SDK v1.1.4, the FSR 3.1.4 upscaler and the Vulkan backend (component and backend sources, host and GLSL headers, shaders): the files
the Linux build compiles, in the SDK's own layout below sdk/. MIT licence (LICENSE.txt).
Source: https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, tag v1.1.4 (commit c6efa6bf7f2027b3ec94f28578bb5965eabb9e55).
Later SDKs publish the Vulkan backend as Windows DLLs only.

Changed in three places, each marked "Changed in xc2-ns2-recomp-linux":
- include/FidelityFX/host/ffx_types.h: FFX_SDK_DEFAULT_CONTEXT_SIZE doubled where wchar_t is 4 bytes.
- src/backends/vk/ffx_vk.cpp: EffectContext without alignas(32), which the scratch buffer does not honour.
- include/FidelityFX/gpu/fsr3upscaler/ffx_fsr3upscaler_callbacks_glsl.h: rw_luma_history declared rgba16f, the format its image has (was rgba8).

Compiled by cmake/gfx.cmake with src/gfx/extras/fsr3_compat_linux.h included first; used by src/gfx/extras/fsr3_sdk_linux.cpp. The shaders are compiled
by scripts/gen_fsr3_shaders.py into src/gfx/extras/fsr3_shaders.inc.
