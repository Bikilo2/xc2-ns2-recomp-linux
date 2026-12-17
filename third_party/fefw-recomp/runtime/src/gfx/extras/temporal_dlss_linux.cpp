// SPDX-License-Identifier: GPL-3.0-or-later
// Linux build: NVIDIA DLSS runs through Streamline's Windows DLLs (temporal_dlss.cpp), which do not exist here. Every query answers
// "not available", so [dlss] upscaler = auto falls back to the other upscalers and an explicit DLSS request is logged and ignored.
#ifndef NXRT_LINUX
#error "temporal_dlss_linux.cpp is part of the Linux build only"
#endif
#include "extras/framegen.h"
#include "extras/temporal.h"

#include <string>

namespace nxrt::extras {

void set_dlss_preset_live(const char*) {}
std::string dlss_preset_current() { return "default"; }
bool temporal_dlss_available() { return false; }
bool temporal_dlss_started() { return false; }
TemporalBackend* temporal_dlss(void*, bool) { return nullptr; }
PFN_vkGetInstanceProcAddr streamline_preinit() { return nullptr; }
bool streamline_framegen_available() { return false; }
void streamline_check_framegen(VkPhysicalDevice) {}
void streamline_shutdown() {}
void* streamline_proc(const char*) { return nullptr; }

}  // namespace nxrt::extras
