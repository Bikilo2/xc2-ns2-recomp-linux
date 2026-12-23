#!/usr/bin/env bash
# Installs what the native Linux build and Set up need, on Fedora (dnf) and Debian / Ubuntu (apt): the compiler and
# build tools, the development libraries SDL3 and the media code are built against, Python 3.12 and the .NET 10 SDK
# (the shader translator). Only packages that are missing are installed; nothing else on the machine is touched.
#
#   tools/setup/install-deps-linux.sh              install what is missing (asks once before it uses sudo)
#   tools/setup/install-deps-linux.sh --check      only list what is missing
#   tools/setup/install-deps-linux.sh --launcher   also the packages for building the Tauri launcher (Rust is not
#                                                  packaged the same everywhere: see the note at the end)
#   tools/setup/install-deps-linux.sh --yes        do not ask
set -euo pipefail

check_only=0
want_launcher=0
assume_yes=0
for arg in "$@"; do
    case "$arg" in
        --check) check_only=1 ;;
        --launcher) want_launcher=1 ;;
        --yes|-y) assume_yes=1 ;;
        -h|--help) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $arg (see --help)" >&2; exit 2 ;;
    esac
done

[ -r /etc/os-release ] || { echo "no /etc/os-release: cannot tell the distribution" >&2; exit 1; }
# shellcheck disable=SC1091
. /etc/os-release
family=""
for id in ${ID:-} ${ID_LIKE:-}; do
    case "$id" in
        fedora|rhel|centos|rocky|almalinux|nobara) family=fedora; break ;;
        debian|ubuntu|linuxmint|pop|raspbian|neon) family=debian; break ;;
    esac
done
if [ -z "$family" ]; then
    echo "unsupported distribution (${PRETTY_NAME:-unknown}); this script knows Fedora and Debian / Ubuntu families." >&2
    echo "Install the equivalents of the lists in docs/BUILD.md, section 7." >&2
    exit 1
fi

if [ "$family" = fedora ]; then
    pkgs=(
        clang cmake ninja-build make git pkgconf-pkg-config curl tar xz unzip
        python3.12 dotnet-sdk-10.0
        # SDL3 is built from source by CMake; these are the things it links against
        alsa-lib-devel pipewire-devel pulseaudio-libs-devel
        libX11-devel libXext-devel libXcursor-devel libXi-devel libXrandr-devel libXfixes-devel libXScrnSaver-devel libXtst-devel
        libxkbcommon-devel wayland-devel wayland-protocols-devel libdecor-devel
        libdrm-devel mesa-libgbm-devel mesa-libEGL-devel libusb1-devel dbus-devel systemd-devel
        # video and audio of the cut scenes, and the Vulkan headers
        libdav1d-devel libvorbis-devel libogg-devel libvpx-devel vulkan-headers vulkan-loader-devel
    )
    launcher_pkgs=(webkit2gtk4.1-devel openssl-devel libappindicator-gtk3-devel librsvg2-devel libxdo-devel file nodejs nodejs-npm)
    have() { rpm -q --whatprovides "$1" >/dev/null 2>&1; }
    install_cmd=(dnf install -y)
else
    pkgs=(
        clang cmake ninja-build make git pkg-config curl ca-certificates tar xz-utils unzip
        python3.12 python3.12-venv dotnet-sdk-10.0
        libasound2-dev libpipewire-0.3-dev libpulse-dev
        libx11-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev libxfixes-dev libxss-dev libxtst-dev
        libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev
        libdrm-dev libgbm-dev libegl-dev libusb-1.0-0-dev libdbus-1-dev libudev-dev
        libdav1d-dev libvorbis-dev libogg-dev libvpx-dev libvulkan-dev
    )
    launcher_pkgs=(libwebkit2gtk-4.1-dev libssl-dev libayatana-appindicator3-dev librsvg2-dev libxdo-dev file build-essential nodejs npm)
    have() { dpkg-query -W -f='${Status}' "$1" 2>/dev/null | grep -q "install ok installed"; }
    install_cmd=(apt-get install -y)
fi
[ "$want_launcher" = 1 ] && pkgs+=("${launcher_pkgs[@]}")

missing=()
for p in "${pkgs[@]}"; do
    have "$p" || missing+=("$p")
done

echo "System: ${PRETTY_NAME:-$family}"
if [ ${#missing[@]} -eq 0 ]; then
    echo "All packages are installed."
else
    echo "Missing (${#missing[@]}): ${missing[*]}"
fi

# On Debian and Ubuntu a package may not exist in the release's archive: drop those from the install and say how to get them.
unavailable=()
if [ "$family" = debian ] && [ ${#missing[@]} -gt 0 ]; then
    avail=()
    for p in "${missing[@]}"; do
        if apt-cache show "$p" >/dev/null 2>&1; then avail+=("$p"); else unavailable+=("$p"); fi
    done
    missing=("${avail[@]}")
fi

if [ "$check_only" = 1 ]; then
    [ ${#unavailable[@]} -gt 0 ] && echo "Not in this release's package archive: ${unavailable[*]}"
    [ ${#missing[@]} -eq 0 ] && [ ${#unavailable[@]} -eq 0 ]
    exit $?
fi

if [ ${#missing[@]} -gt 0 ]; then
    sudo_cmd=()
    [ "$(id -u)" -ne 0 ] && sudo_cmd=(sudo)
    if [ "$family" = debian ]; then
        echo "Refreshing the package index"
        "${sudo_cmd[@]}" apt-get update
    fi
    if [ "$assume_yes" != 1 ]; then
        printf 'Install %d package(s) with %s? [y/N] ' "${#missing[@]}" "${sudo_cmd[*]:-root} ${install_cmd[*]}"
        read -r answer
        case "$answer" in y|Y|yes|YES) ;; *) echo "Nothing installed."; exit 1 ;; esac
    fi
    "${sudo_cmd[@]}" "${install_cmd[@]}" "${missing[@]}"
fi

# Things a distribution may not package: say what to do, do not download and run anything on the user's behalf.
notes=()
for p in "${unavailable[@]}"; do
    case "$p" in
        dotnet-sdk-10.0) notes+=(".NET 10 SDK: not in this release's archive. Install it from Microsoft (https://learn.microsoft.com/dotnet/core/install/linux), or put the SDK folder on PATH (DOTNET_ROOT).") ;;
        python3.12|python3.12-venv) notes+=("Python 3.12: not in this release's archive. Install 'uv' (https://docs.astral.sh/uv/) and run 'uv python install 3.12'; Set up uses uv when python3.12 is missing.") ;;
        *) notes+=("$p: not in this release's archive; install an equivalent.") ;;
    esac
done
if [ "$want_launcher" = 1 ] && ! command -v cargo >/dev/null 2>&1; then
    notes+=("Rust: not found. Install it with rustup (https://rustup.rs) or your distribution's cargo/rustc package, then 'cargo install tauri-cli'.")
fi

echo
echo "Done. Next: start the launcher, choose your game files, press Set up"
echo "(or: python3 tools/setup/xc2_setup_linux.py --repo <checkout> --install <run folder> --dump <your dump>)."
if [ ${#notes[@]} -gt 0 ]; then
    echo
    echo "Still to do by hand:"
    for n in "${notes[@]}"; do echo "  - $n"; done
    exit 1
fi
