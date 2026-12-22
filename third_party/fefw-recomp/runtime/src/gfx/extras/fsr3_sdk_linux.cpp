// SPDX-License-Identifier: GPL-3.0-or-later
// Linux build: the FidelityFX API entry points temporal_ffx.cpp calls, over the FSR 3.1.4 upscaler and Vulkan backend of the FidelityFX SDK v1.1.4
// (third_party/ffx_fsr3; the last SDK whose Vulkan backend is published as source). It does what the SDK's own ffx_api DLL does for an upscale
// context (ffx_provider_fsr3upscale.cpp), for the descriptors of the newer API headers the runtime uses (third_party/amd_ffx_api), and hands the
// backend the shaders of fsr3_shaders.inc in place of the SDK's generated permutation headers.
#ifndef NXRT_LINUX
#error "fsr3_sdk_linux.cpp is part of the Linux build only"
#endif
#include "extras/fsr3_linux.h"

#include <volk.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

#include "../../../third_party/amd_ffx_api/api/include/ffx_api_types.h"
#include "../../../third_party/amd_ffx_api/api/include/vk/ffx_api_vk.h"
#include "../../../third_party/amd_ffx_api/upscalers/include/ffx_upscale.h"

// both sets of headers define a struct of this name (with the same members)
#define VkDeviceContext Fsr3SdkVkDeviceContext
#include <FidelityFX/host/backends/vk/ffx_vk.h>
#undef VkDeviceContext
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <ffx_shader_blobs.h>
#include <fsr3upscaler/ffx_fsr3upscaler_private.h>

namespace {

// ---- shaders ------------------------------------------------------------------------------------------------------------------------
struct Fsr3Resource { const char* name; uint32_t binding; };
struct Fsr3Program {
    const uint32_t* spirv;
    uint32_t size;
    const Fsr3Resource* resources;
    uint32_t srv, uav, cb;
};
struct Fsr3Choice { uint8_t pass, options; uint8_t program; };
#include "extras/fsr3_shaders.inc"

constexpr uint32_t kMaxResources = 32;
constexpr size_t kPrograms = sizeof kFsr3Programs / sizeof kFsr3Programs[0];

// The backend wants parallel arrays: one binding, count 1 and set 0 for every resource (gen_fsr3_shaders.py refuses anything else).
struct Reflection {
    const char* names[kMaxResources];
    uint32_t bindings[kMaxResources];
};
struct Reflections {
    Reflection r[kPrograms];
    uint32_t ones[kMaxResources], zeros[kMaxResources];
    Reflections() {
        for (uint32_t i = 0; i < kMaxResources; ++i) ones[i] = 1, zeros[i] = 0;
        for (size_t p = 0; p < kPrograms; ++p) {
            const Fsr3Program& g = kFsr3Programs[p];
            for (uint32_t i = 0; i < g.srv + g.uav + g.cb && i < kMaxResources; ++i) {
                r[p].names[i] = g.resources[i].name;
                r[p].bindings[i] = g.resources[i].binding;
            }
        }
    }
};

const Fsr3Program* program_of(uint32_t pass, uint32_t options) {
    for (const Fsr3Choice& c : kFsr3Choices)
        if (c.pass == pass && c.options == options) return &kFsr3Programs[c.program];
    return nullptr;
}

// ---- conversions between the two sets of headers --------------------------------------------------------------------------------------
FfxSurfaceFormat format_of(uint32_t f) {
    switch (f) {
    case FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT: return FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case FFX_API_SURFACE_FORMAT_R16G16_FLOAT: return FFX_SURFACE_FORMAT_R16G16_FLOAT;
    case FFX_API_SURFACE_FORMAT_R32_FLOAT: return FFX_SURFACE_FORMAT_R32_FLOAT;
    default: return FFX_SURFACE_FORMAT_UNKNOWN;
    }
}

// The images temporal_ffx.cpp hands over: two-dimensional, one mip, in the general layout. False: something else.
bool resource_of(const FfxApiResource& in, const wchar_t* name, FfxResource* out) {
    if (!in.resource) return true;   // an optional input that is not there: *out stays null
    FfxResourceDescription d = {};
    d.type = FFX_RESOURCE_TYPE_TEXTURE2D;
    d.format = format_of(in.description.format);
    d.width = in.description.width;
    d.height = in.description.height;
    d.depth = 1;
    d.mipCount = 1;
    d.flags = FFX_RESOURCE_FLAGS_NONE;
    d.usage = FFX_RESOURCE_USAGE_UAV;
    if (in.description.type != FFX_API_RESOURCE_TYPE_TEXTURE2D || in.state != FFX_API_RESOURCE_STATE_UNORDERED_ACCESS ||
        in.description.mipCount != 1 || d.format == FFX_SURFACE_FORMAT_UNKNOWN)
        return false;
    *out = ffxGetResourceVK(in.resource, d, name, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
}

ffxReturnCode_t result_of(FfxErrorCode e) {
    if (e == FFX_OK) return FFX_API_RETURN_OK;
    return e == static_cast<FfxErrorCode>(FFX_ERROR_OUT_OF_MEMORY) ? FFX_API_RETURN_ERROR_MEMORY : FFX_API_RETURN_ERROR_RUNTIME_ERROR;
}

// ---- the context ----------------------------------------------------------------------------------------------------------------------
constexpr uint64_t kVersionId = (0xF5A5CA1Eull << 32) | FFX_SDK_MAKE_VERSION(FFX_FSR3UPSCALER_VERSION_MAJOR, FFX_FSR3UPSCALER_VERSION_MINOR, FFX_FSR3UPSCALER_VERSION_PATCH);
constexpr const char* kVersionName = "3.1.4";
static_assert(FFX_FSR3UPSCALER_VERSION_MAJOR == 3 && FFX_FSR3UPSCALER_VERSION_MINOR == 1 && FFX_FSR3UPSCALER_VERSION_PATCH == 4);

struct Context {
    std::unique_ptr<uint64_t[]> scratch;   // the backend's state; FfxInterface points into it
    FfxInterface backend = {};
    FfxFsr3UpscalerContext upscaler = {};
    bool upscaler_made = false;
    // what the upscaler wants the caller to own (the SDK shares them with its frame interpolation)
    FfxResourceInternal depth = {}, motion = {}, previous_depth = {};
    bool shared_made[3] = {};
    ffxApiMessage message = nullptr;

    void say(uint32_t type, const wchar_t* text) const { if (message) message(type, text); }
    ~Context() {
        FfxResourceInternal* const res[3] = {&depth, &motion, &previous_depth};
        for (int i = 0; i < 3; ++i)
            if (shared_made[i]) backend.fpDestroyResource(&backend, *res[i], 0);
        if (upscaler_made) ffxFsr3UpscalerContextDestroy(&upscaler);
    }
};

template <class T>
const T* find_desc(const ffxApiHeader* h, uint64_t type) {
    for (; h; h = h->pNext)
        if (h->type == type) return reinterpret_cast<const T*>(h);
    return nullptr;
}

uint32_t create_flags(uint32_t f) {
    uint32_t o = 0;
    if (f & FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE) o |= FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE;
    if (f & FFX_UPSCALE_ENABLE_DEPTH_INVERTED) o |= FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED;
    if (f & FFX_UPSCALE_ENABLE_DEPTH_INFINITE) o |= FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE;
    if (f & FFX_UPSCALE_ENABLE_AUTO_EXPOSURE) o |= FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE;
    if (f & FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION) o |= FFX_FSR3UPSCALER_ENABLE_DYNAMIC_RESOLUTION;
    if (f & FFX_UPSCALE_ENABLE_DEBUG_CHECKING) o |= FFX_FSR3UPSCALER_ENABLE_DEBUG_CHECKING;
    return o;
}

ffxReturnCode_t create_context(ffxContext* out, ffxCreateContextDescHeader* desc, const ffxAllocationCallbacks*) {
    if (!out || !desc) return FFX_API_RETURN_ERROR_PARAMETER;
    *out = nullptr;
    const auto* cd = find_desc<ffxCreateContextDescUpscale>(desc, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE);
    if (!cd) return FFX_API_RETURN_NO_PROVIDER;
    const auto* be = find_desc<ffxCreateBackendVKDesc>(desc, FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK);
    if (!be) return FFX_API_RETURN_ERROR_PARAMETER;
    auto c = std::unique_ptr<Context>(new (std::nothrow) Context);
    if (!c) return FFX_API_RETURN_ERROR_MEMORY;
    c->message = cd->fpMessage;
    // the options gen_fsr3_shaders.py compiles no shaders for
    if (!(cd->flags & FFX_UPSCALE_ENABLE_DEPTH_INVERTED) ||
        (cd->flags & (FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS | FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION))) {
        c->say(FFX_API_MESSAGE_TYPE_ERROR, L"this build has shaders for a reversed depth and unjittered motion vectors at render size only");
        return FFX_API_RETURN_ERROR_PARAMETER;
    }
    if (cd->flags & FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE)
        c->say(FFX_API_MESSAGE_TYPE_WARNING, L"FSR 3.1.4 has no option for non-linear colour: ignored");

    Fsr3SdkVkDeviceContext dc = {be->deviceContext.vkDevice, be->deviceContext.vkPhysicalDevice, be->deviceContext.vkDeviceProcAddr};
    const size_t bytes = ffxGetScratchMemorySizeVK(dc.vkPhysicalDevice, 1);
    c->scratch.reset(new (std::nothrow) uint64_t[(bytes + 7) / 8]());
    if (!c->scratch) return FFX_API_RETURN_ERROR_MEMORY;
    FfxErrorCode e = ffxGetInterfaceVK(&c->backend, ffxGetDeviceVK(&dc), c->scratch.get(), bytes, 1);
    if (e != FFX_OK) return result_of(e);

    FfxFsr3UpscalerContextDescription d = {};
    d.flags = create_flags(cd->flags);
    d.maxRenderSize = {cd->maxRenderSize.width, cd->maxRenderSize.height};
    d.maxUpscaleSize = {cd->maxUpscaleSize.width, cd->maxUpscaleSize.height};
    d.fpMessage = reinterpret_cast<FfxFsr3UpscalerMessage>(cd->fpMessage);   // the same signature but for the type's enum
    d.backendInterface = c->backend;
    e = ffxFsr3UpscalerContextCreate(&c->upscaler, &d);
    if (e != FFX_OK) return result_of(e);
    c->upscaler_made = true;

    FfxFsr3UpscalerSharedResourceDescriptions shared = {};
    e = ffxFsr3UpscalerGetSharedResourceDescriptions(&c->upscaler, &shared);
    if (e != FFX_OK) return result_of(e);
    const FfxCreateResourceDescription* const want[3] = {&shared.dilatedDepth, &shared.dilatedMotionVectors, &shared.reconstructedPrevNearestDepth};
    FfxResourceInternal* const have[3] = {&c->depth, &c->motion, &c->previous_depth};
    for (int i = 0; i < 3; ++i) {
        e = c->backend.fpCreateResource(&c->backend, want[i], 0, have[i]);
        if (e != FFX_OK) return result_of(e);
        c->shared_made[i] = true;
    }
    *out = c.release();
    return FFX_API_RETURN_OK;
}

ffxReturnCode_t destroy_context(ffxContext* context, const ffxAllocationCallbacks*) {
    if (!context || !*context) return FFX_API_RETURN_ERROR_PARAMETER;
    delete static_cast<Context*>(*context);
    *context = nullptr;
    return FFX_API_RETURN_OK;
}

ffxReturnCode_t query(ffxContext*, ffxQueryDescHeader* h) {
    if (!h) return FFX_API_RETURN_ERROR_PARAMETER;
    if (h->type == FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION) {
        auto* q = reinterpret_cast<ffxQueryGetProviderVersion*>(h);
        q->versionId = kVersionId;
        q->versionName = kVersionName;
        return FFX_API_RETURN_OK;
    }
    if (h->type == FFX_API_QUERY_DESC_TYPE_GET_VERSIONS) {
        auto* q = reinterpret_cast<ffxQueryDescGetVersions*>(h);
        if (!q->outputCount) return FFX_API_RETURN_ERROR_PARAMETER;
        const bool ours = q->createDescType == FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        if (ours && *q->outputCount > 0) {
            if (q->versionIds) q->versionIds[0] = kVersionId;
            if (q->versionNames) q->versionNames[0] = kVersionName;
        }
        *q->outputCount = ours ? 1 : 0;
        return FFX_API_RETURN_OK;
    }
    return FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE;
}

ffxReturnCode_t dispatch(ffxContext* context, const ffxDispatchDescHeader* h) {
    if (!context || !*context || !h) return FFX_API_RETURN_ERROR_PARAMETER;
    if (h->type != FFX_API_DISPATCH_DESC_TYPE_UPSCALE) return FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE;
    Context& c = *static_cast<Context*>(*context);
    const auto& in = *reinterpret_cast<const ffxDispatchDescUpscale*>(h);
    FfxFsr3UpscalerDispatchDescription d = {};
    d.commandList = in.commandList;
    if (!resource_of(in.color, L"colour", &d.color) || !resource_of(in.depth, L"depth", &d.depth) || !resource_of(in.motionVectors, L"motion", &d.motionVectors) ||
        !resource_of(in.exposure, L"exposure", &d.exposure) || !resource_of(in.reactive, L"reactive", &d.reactive) ||
        !resource_of(in.transparencyAndComposition, L"composition", &d.transparencyAndComposition) || !resource_of(in.output, L"output", &d.output)) {
        c.say(FFX_API_MESSAGE_TYPE_ERROR, L"an image of a kind this build does not pass on");
        return FFX_API_RETURN_ERROR_PARAMETER;
    }
    d.dilatedDepth = c.backend.fpGetResource(&c.backend, c.depth);
    d.dilatedMotionVectors = c.backend.fpGetResource(&c.backend, c.motion);
    d.reconstructedPrevNearestDepth = c.backend.fpGetResource(&c.backend, c.previous_depth);
    d.jitterOffset = {in.jitterOffset.x, in.jitterOffset.y};
    d.motionVectorScale = {in.motionVectorScale.x, in.motionVectorScale.y};
    d.renderSize = {in.renderSize.width, in.renderSize.height};
    d.upscaleSize = {in.upscaleSize.width, in.upscaleSize.height};
    d.enableSharpening = in.enableSharpening;
    d.sharpness = in.sharpness;
    d.frameTimeDelta = in.frameTimeDelta;
    d.preExposure = in.preExposure;
    d.reset = in.reset;
    d.cameraNear = in.cameraNear;
    d.cameraFar = in.cameraFar;
    d.cameraFovAngleVertical = in.cameraFovAngleVertical;
    d.viewSpaceToMetersFactor = in.viewSpaceToMetersFactor;
    d.flags = in.flags & FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW ? static_cast<uint32_t>(FFX_FSR3UPSCALER_DISPATCH_DRAW_DEBUG_VIEW) : 0u;
    return result_of(ffxFsr3UpscalerContextDispatch(&c.upscaler, &d));
}

}  // namespace

// ---- what the Vulkan backend links against --------------------------------------------------------------------------------------------
extern "C" {

FfxErrorCode ffxGetPermutationBlobByIndex(FfxEffect effect, FfxPass pass, FfxBindStage, uint32_t options, FfxShaderBlob* out) {
    const Fsr3Program* p = effect == FFX_EFFECT_FSR3UPSCALER ? program_of(pass, options) : nullptr;
    if (!p) return FFX_ERROR_INVALID_ENUM;   // create_context let no such option through
    static const Reflections all;
    const Reflection& r = all.r[p - kFsr3Programs];
    const uint32_t uav = p->srv, cb = p->srv + p->uav;
    const FfxShaderBlob blob = {
        reinterpret_cast<const uint8_t*>(p->spirv), p->size,
        p->cb, p->srv, p->uav, 0, 0, 0, 0,
        const_cast<const char**>(r.names + cb), r.bindings + cb, all.ones, all.zeros,
        const_cast<const char**>(r.names), r.bindings, all.ones, all.zeros,
        const_cast<const char**>(r.names + uav), r.bindings + uav, all.ones, all.zeros,
        // storage buffers, samplers and acceleration structures: none
    };
    std::memcpy(static_cast<void*>(out), &blob, sizeof blob);   // its members are const
    return FFX_OK;
}

FfxErrorCode ffxIsWave64(FfxEffect, uint32_t, bool& wave64) {
    wave64 = false;   // the backend reports shader model 5.1, and FSR 3 asks for 64-wide subgroups from 6.6 on
    return FFX_OK;
}

FfxErrorCode ffxSetFrameGenerationConfigToSwapchainVK(const FfxFrameGenerationConfig*) { return FFX_ERROR_INVALID_ARGUMENT; }   // no frame generation here

}  // extern "C"

namespace nxrt::extras {
FfxEntryPoints fsr3_builtin() { return {&create_context, &destroy_context, &query, &dispatch}; }
}  // namespace nxrt::extras
