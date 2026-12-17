// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for the two entry points media/movie_mf.cpp (Media Foundation, H.264/AAC movies of the Switch 1 library) offers the runtime.
// Switch 2 titles play their films through the dav1d/libvorbis decoder (movie_vdec.cpp, movie_adec.cpp), which is portable.
#ifndef NXRT_LINUX
#error "movie_posix.cpp is part of the Linux build only"
#endif
#include "nxrt/movie.h"

namespace nxrt::media {
bool install_movie_hle() { return false; }   // no Media Foundation: the Switch 1 movie:: library stays the game's own
const char* const* movie_import_names(size_t* count) { if (count) *count = 0; return nullptr; }
MovieStats movie_stats() { return {}; }
}  // namespace nxrt::media
