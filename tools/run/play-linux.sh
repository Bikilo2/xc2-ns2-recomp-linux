#!/bin/bash
# Starts the native Linux build in a window. Paths come from the environment (no defaults point into a home folder):
#   XC2_LINUX_BIN   the xc2_boot executable
#   XC2_LINUX_RUN   the run folder (nxrt.ini, launch.env, shader_cache, save)
#   XC2_EXEFS       the exefs folder of the base title
# See xc2/release/linux/CMakeLists.txt for how to build it.
set -eu
: "${XC2_LINUX_BIN:?set XC2_LINUX_BIN}" "${XC2_LINUX_RUN:?set XC2_LINUX_RUN}" "${XC2_EXEFS:?set XC2_EXEFS}"
cd "$XC2_LINUX_RUN"
set -a
[ -f ./launch.env ] && . ./launch.env
set +a
export NXRT_INI="$XC2_LINUX_RUN/nxrt.ini"
export LC_ALL="${LC_ALL:-en_US.UTF-8}"
exec "$XC2_LINUX_BIN" --exefs "$XC2_EXEFS" --link host --gfx window --log boot.log "$@"
