// SPDX-License-Identifier: GPL-3.0-or-later
// Linux build: AMD FSR 3.1 compiled into the program (third_party/ffx_fsr3, fsr3_sdk_linux.cpp), behind the four entry points of the FidelityFX API
// that temporal_ffx.cpp takes from AMD's DLLs on Windows. AMD ships no Linux library.
#pragma once
#include "../../../third_party/amd_ffx_api/api/include/ffx_api.h"

namespace nxrt::extras {

struct FfxEntryPoints {
    PfnFfxCreateContext create;
    PfnFfxDestroyContext destroy;
    PfnFfxQuery query;
    PfnFfxDispatch dispatch;
};
FfxEntryPoints fsr3_builtin();

}  // namespace nxrt::extras
