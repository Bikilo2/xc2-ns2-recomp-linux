// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for media/video_nvdec.cpp (nvcuvid.dll through the Windows driver): not offered here, so every film decodes on the
// CPU with dav1d / libvpx, the same fall-back the Windows build takes when the GPU is not an NVIDIA one.
#ifndef NXRT_LINUX
#error "nvdec_posix.cpp is part of the Linux build only"
#endif
#include "../../media/video_nvdec.h"

namespace nxrt::media {
bool nvdec_available(std::string* why) { if (why) *why = "NVDEC is not offered on Linux"; return false; }
NvDec* nvdec_create(int, int, int, std::string* why) { if (why) *why = "NVDEC is not offered on Linux"; return nullptr; }
bool nvdec_decode(NvDec*, const uint8_t*, size_t, int64_t, std::vector<NvDecPicture>*) { return false; }
void nvdec_destroy(NvDec*) {}
}  // namespace nxrt::media
