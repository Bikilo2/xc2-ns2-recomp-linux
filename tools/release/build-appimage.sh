#!/usr/bin/env bash
# Builds the Linux AppImage of the launcher from the committed tree (git archive HEAD), so uncommitted files never end up in a release.
#
# The AppImage is self-contained: besides the launcher it carries the zig compiler, a Python 3.12 with the recompiler's packages, the
# recompiler itself, the shader translator (published for linux-x64, self-contained .NET) and the prebuilt runtime libxc2_rt.so with the
# few libraries it needs. Nothing has to be installed on the player's machine. What cannot be shipped is the game itself: Set up lifts and
# compiles it from the player's own dump on first start (a few minutes), into a folder under ~/.local/share/xc2-ns2-recomp. The tree is
# used in place from the AppImage's read-only mount; nothing is extracted or copied.
#
#   tools/release/build-appimage.sh                     build for this machine
#   tools/release/build-appimage.sh --out <folder>      where the .AppImage and its .sha256 go
#   tools/release/build-appimage.sh --container [image] compile the runtime and the launcher inside a podman container (default debian:12), so
#                                                       the AppImage runs on older distributions than the one you build on (glibc is the floor)
#   tools/release/build-appimage.sh --update-repo <owner/name> --tag <tag>
#                                                       the launcher checks that GitHub repository's releases for updates (default
#                                                       shikosu/xc2-ns2-recomp-linux), and counts any other latest release tag than
#                                                       <tag> (this build's own) as newer (XC2_UPDATE_REPO, XC2_BUILD_TAG)
#   tools/release/build-appimage.sh --worktree          include uncommitted changes and new files that are not ignored (a test build,
#                                                       not a release)
#   tools/release/build-appimage.sh --smoke <file.AppImage> [image...]
#                                                       test a built AppImage in rootless podman containers (default debian:12,
#                                                       ubuntu:24.04, fedora:44, archlinux:latest): no network once the test packages
#                                                       are installed, no home folder, Xvfb; also checks its contents (XC2_SMOKE_TIMEOUT
#                                                       seconds per distribution, default 600)
#
# Every build ends with that contents check: no game data in the AppImage, and a licence file for each bundled component.
#
# Build machine needs: git, curl, tar, xz, zstd, the .NET 10 SDK (shader translator), and either node + npm, a Rust toolchain and the
# packages of tools/setup/install-deps-linux.sh --launcher, or podman (--container, which uses pinned node and Rust). Downloads (pinned,
# sha256 checked): zig, Python, the recompiler, the Ryujinx sources, rustup-init, licence texts and, by CMake, the runtime's libraries
# (FFmpeg from ffmpeg.org among them, so the container needs network); the Tauri bundler fetches linuxdeploy
# and appimagetool into ~/.cache/tauri (not pinned).
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
work="${XC2_RELEASE_WORK:-$(dirname "$repo")/xc2-release-build}"
out="$work/dist"
container=""
ref="HEAD"
worktree=""
image="debian:12"
update_repo="${XC2_UPDATE_REPO:-shikosu/xc2-ns2-recomp-linux}"
build_tag="${XC2_BUILD_TAG:-}"
smoke=""
smoke_images=()
while [ $# -gt 0 ]; do
    case "$1" in
        --out) out="$(realpath -m "$2")"; shift 2 ;;
        --container) container=1; if [ $# -gt 1 ] && [[ "$2" != --* ]]; then image="$2"; shift; fi; shift ;;
        --update-repo) update_repo="$2"; shift 2 ;;
        --tag) build_tag="$2"; shift 2 ;;
        --worktree) worktree=1; shift ;;
        --smoke)
            [ $# -gt 1 ] || { echo "--smoke needs an AppImage" >&2; exit 2; }
            smoke="$(realpath -m "$2")"; shift 2
            while [ $# -gt 0 ] && [[ "$1" != --* ]]; do smoke_images+=("$1"); shift; done ;;
        -h|--help) sed -n '2,/^set -euo/p' "$0" | sed '/^set -euo/d; s/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

# ---- pinned downloads ---------------------------------------------------------------------------------------------------------
ZIG_URL="https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz"
ZIG_SHA="3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a"
PY_URL="https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.12.16%2B20261215-x86_64-unknown-linux-gnu-install_only.tar.gz"
PY_SHA="bcf13b51a5db1de95ae4e72498c0d46f14dd79a7fee55b58cb7f4166687b9093"
NODE_URL="https://nodejs.org/dist/v22.24.0/node-v22.24.0-linux-x64.tar.xz"
NODE_SHA="d97f6cf3dcda8aac8401ffc168b0e6b6debb387a10816752e40e4bc88de33fa2"
# capstone must stay at 5.0.9 (docs/ENVIRONMENT.md, section 2)
LIFTER_PIP="zbic==1.0.1.post1 lz4==4.4.5 capstone==5.0.9 unicorn==2.1.4 pyelftools==0.33 zstandard==0.26.0"
# the texture workbench and the texture pack check (tools/pbr), at the versions of tools/build/python-lock.json
TEXTURE_PIP="numpy==2.5.5 pillow==13.0.0"
# Rust in the container
RUSTUP_URL="https://static.rust-lang.org/rustup/archive/1.29.4/x86_64-unknown-linux-gnu/rustup-init"
RUSTUP_SHA="dd881cd289f588cae10e098b675fe77e2dc66cba7246a2ef2381f33a0f363c13"
RUST_VERSION="1.99.1"
# licence texts the bundled components do not carry themselves; the Python one is the full build of the archive above
PY_LIC_URL="https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.12.16%2B20261215-x86_64-unknown-linux-gnu-pgo%2Blto-full.tar.zst"
PY_LIC_SHA="eff872bb6a82e410bc3299ebde0ab017db93baace8635215644c27ed1a9c5cdf"
# the headers FFmpeg is built with (runtime/cmake/media_deps.cmake, same archive): their MIT notice is at the top of each header
NVCODEC_URL="https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/n13.0.19.1.tar.gz"
NVCODEC_SHA="c293161bd92dac53f2f8fab08abcd4f96773c3644a57b23c2260b4be2311ab2f"
# <file under licenses/> <sha256> <url>
LICENCE_FILES="
python/LICENSE.unicorn.txt 6f04ae8364d0079a192b14635f4b1da294ce18724c034c39a6a41d1b09df6100 https://raw.githubusercontent.com/unicorn-engine/unicorn/2.1.4/COPYING
nuget/Gommon.txt 7f71077057073b6d766b26c39603465a968895b5147320a29c64ab7a72be4926 https://raw.githubusercontent.com/GreemDev/Gommon/ab886ed6381901562a50b837724f40922a1006c1/LICENSE
nuget/Humanizer.txt e24ec7f2eea5c5f4b3e2c08308109ba99b49b4b56ea7ff0e0a178f2bdd4bbce8 https://raw.githubusercontent.com/Humanizr/Humanizer/v3.0.10/license.txt
nuget/MsgPack.txt c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4 https://raw.githubusercontent.com/msgpack/msgpack-cli/1.0.1/LICENSE.txt
nuget/Microsoft.IO.RecyclableMemoryStream.txt 7d6aa3550cf7aeb25ef542f616d8ead585633e3b607c65e1db4aa804e4971a91 https://raw.githubusercontent.com/microsoft/Microsoft.IO.RecyclableMemoryStream/v3.0.1/LICENSE
"

stage="$work/stage"
cache="$work/cache"
payload="$stage/payload/repo"
payload_dirs=(xc2 crates third_party config tools/setup tools/shader tools/mods tools/pbr tools/voice/extract_bdat_speakers.py tools/analysis tools/run tools/report.py docs/BUILD.md docs/WHATSNEW.txt LICENSE LICENSE.nxnative.MIT THIRD_PARTY_NOTICES.md licenses README.md README.de.md README.zh.md)

version="$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$repo/launcher/src-tauri/tauri.conf.json" | head -1)"
stamp="$(git -C "$repo" describe --tags --always 2>/dev/null || git -C "$repo" rev-parse --short HEAD)"
[ -n "$smoke$worktree" ] || [ -z "$(git -C "$repo" status --porcelain)" ] || echo "note: uncommitted changes and new files are NOT in the AppImage (it is built from HEAD, $stamp)" >&2
if [ -n "$container" ] && ! command -v podman >/dev/null; then echo "podman is needed for --container" >&2; exit 1; fi

fetch() {   # fetch <url> <sha256> <file>
    if [ -f "$3" ] && echo "$2  $3" | sha256sum -c - >/dev/null 2>&1; then return; fi
    mkdir -p "$(dirname "$3")"
    echo "downloading $1"
    curl -fsSL -o "$3.part" "$1"
    echo "$2  $3.part" | sha256sum -c - >/dev/null || { echo "sha256 mismatch for $1" >&2; rm -f "$3.part"; exit 1; }
    mv "$3.part" "$3"
}

# the tree of HEAD plus every change and every new file that is not ignored, made in a copy of the index: the checkout and its
# index stay as they are
worktree_tree() {
    local index tree
    index="$(mktemp)" || return 1
    if ! { cp "$(git -C "$repo" rev-parse --absolute-git-dir)/index" "$index" &&
           GIT_INDEX_FILE="$index" git -C "$repo" add -A -- "${payload_dirs[@]}" launcher &&
           tree="$(GIT_INDEX_FILE="$index" git -C "$repo" write-tree)"; }; then
        rm -f "$index"
        return 1
    fi
    rm -f "$index"
    echo "$tree"
}

stage_tree() {
    if [ -n "$worktree" ]; then
        ref="$(worktree_tree)"
        echo "test build from the working tree; new files included:" >&2
        git -C "$repo" ls-files --others --exclude-standard -- "${payload_dirs[@]}" launcher | sed 's/^/  /' >&2
    fi
    rm -rf "$stage"
    mkdir -p "$payload" "$stage/src" "$out" "$cache"
    git -C "$repo" archive "$ref" "${payload_dirs[@]}" | tar -x -C "$payload"
    printf '%s %s\n' "$version" "$stamp" > "$payload/PAYLOAD-VERSION"
    git -C "$repo" archive "$ref" launcher | tar -x -C "$stage/src"
}

# zig, Python with the lifter's packages and the recompiler: the tools Set up runs
bundle_tools() {
    fetch "$ZIG_URL" "$ZIG_SHA" "$cache/zig.tar.xz"
    mkdir -p "$payload/tools/zig"
    tar -xJf "$cache/zig.tar.xz" -C "$payload/tools/zig" --strip-components=1
    fetch "$PY_URL" "$PY_SHA" "$cache/python.tar.gz"
    mkdir -p "$payload/tools/python"
    tar -xzf "$cache/python.tar.gz" -C "$payload/tools/python" --strip-components=1
    # shellcheck disable=SC2086   # one argument per package
    "$payload/tools/python/bin/python3" -m pip install --disable-pip-version-check --no-warn-script-location --only-binary :all: -q $LIFTER_PIP $TEXTURE_PIP
    "$payload/tools/python/bin/python3" -m pip freeze > "$payload/tools/python/PACKAGES.txt"
    find "$payload/tools/python" -name __pycache__ -type d -prune -exec rm -rf {} +
    # the recompiler, from the archive deps.lock.json pins
    local url sha
    url="$(python3 -c "import json,sys; d=json.load(open(sys.argv[1])); print(next(s['url'] for s in d['sources'] if s['name']=='nxrecomp'))" "$payload/tools/setup/deps.lock.json")"
    sha="$(python3 -c "import json,sys; d=json.load(open(sys.argv[1])); print(next(s['sha256'] for s in d['sources'] if s['name']=='nxrecomp'))" "$payload/tools/setup/deps.lock.json")"
    fetch "$url" "$sha" "$cache/nxrecomp.tar.gz"
    mkdir -p "$payload/third_party/nxrecomp"
    tar -xzf "$cache/nxrecomp.tar.gz" -C "$payload/third_party/nxrecomp" --strip-components=1
}

# the shader translator, published self-contained for linux-x64 (needs the .NET SDK here, not on the player's machine)
bundle_harness() {
    # XC2_RYUBING_DIR: an already staged Ryujinx source folder, for when the pinned download is unavailable
    if [ -n "${XC2_RYUBING_DIR:-}" ]; then
        mkdir -p "$payload/third_party/fefw-recomp/tools/shaders/third_party"
        cp -a "$XC2_RYUBING_DIR" "$payload/third_party/fefw-recomp/tools/shaders/third_party/ryubing"
    fi
    python3 "$payload/tools/setup/xc2_setup_linux.py" --make-harness-bundle "$payload" "$payload/spirv_harness"
    # debug symbols and the translated-resource folders (the translator runs with the invariant culture) are not needed
    find "$payload/spirv_harness" -name '*.pdb' -delete
    find "$payload/spirv_harness" -mindepth 1 -maxdepth 1 -type d -exec sh -c 'ls "$1" | grep -qv "\.resources\.dll$" || rm -rf "$1"' _ {} \;
    rm -rf "$payload/third_party/fefw-recomp/tools/shaders/third_party/ryubing" "$payload/third_party/fefw-recomp/tools/shaders/build"
}

# licence texts for what bundle_tools and bundle_harness put in (the libraries of runtime/ are handled by build_runtime)
bundle_licences() {
    local file sha url ver pack root header
    mkdir -p "$payload/licenses/python" "$payload/licenses/nuget" "$payload/licenses/dotnet" "$payload/licenses/nv-codec-headers"
    fetch "$NVCODEC_URL" "$NVCODEC_SHA" "$cache/nv-codec-headers.tar.gz"
    rm -rf "$cache/nv-codec-headers" && mkdir -p "$cache/nv-codec-headers"
    tar -xzf "$cache/nv-codec-headers.tar.gz" -C "$cache/nv-codec-headers" --strip-components=1
    for header in "$cache"/nv-codec-headers/include/ffnvcodec/*.h; do
        echo "== include/ffnvcodec/$(basename "$header")"
        awk '/\/\*/ { on = 1 } on { print } on && /\*\// { exit }' "$header"
    done > "$payload/licenses/nv-codec-headers/LICENSE.txt"
    fetch "$PY_LIC_URL" "$PY_LIC_SHA" "$cache/python-full.tar.zst"
    tar --zstd -xf "$cache/python-full.tar.zst" -C "$payload/licenses/python" --strip-components=2 python/licenses
    while read -r file sha url; do
        [ -n "$file" ] || continue
        fetch "$url" "$sha" "$cache/licences/$file"
        cp "$cache/licences/$file" "$payload/licenses/$file"
    done <<<"$LICENCE_FILES"
    # the .NET runtime inside the shader translator: its runtime pack, or the SDK it was published with
    ver="$(sed -n 's|.*"runtimepack\.Microsoft\.NETCore\.App\.Runtime\.linux-x64/\([^"]*\)".*|\1|p' "$payload/spirv_harness/spirv_harness.deps.json" | head -1)"
    pack="${NUGET_PACKAGES:-$HOME/.nuget/packages}/microsoft.netcore.app.runtime.linux-x64/$ver"
    if [ -f "$pack/LICENSE.TXT" ]; then
        cp "$pack/LICENSE.TXT" "$pack/THIRD-PARTY-NOTICES.TXT" "$payload/licenses/dotnet/"
    else
        root="${DOTNET_ROOT:-$(dirname "$(readlink -f "$(command -v dotnet)")")}"
        cp "$root/LICENSE.txt" "$payload/licenses/dotnet/LICENSE.TXT"
        cp "$root/ThirdPartyNotices.txt" "$payload/licenses/dotnet/THIRD-PARTY-NOTICES.TXT"
    fi
}

# the ASTC decoder's sources, compiled into libxc2_rt.so and not shipped as sources (removed again after the build)
astcenc_dir="$payload/third_party/fefw-recomp/tools/textures/third_party"
stage_astcenc() {
    python3 "$payload/tools/setup/xc2_setup_linux.py" --stage-astcenc "$payload" "$cache/astcenc"
}

runtime_licence() {   # runtime_licence <library> <file>: the licence text of the distribution package it comes from
    local real pkg
    real="$(readlink -f "$1")"
    if command -v dpkg >/dev/null; then
        pkg="$(dpkg -S "*/$(basename "$real")" | head -1 | cut -d: -f1)"
        cat "/usr/share/doc/$pkg/copyright" > "$2" || true
    elif command -v rpm >/dev/null; then
        pkg="$(rpm -qf --qf '%{NAME}\n' "$real" | head -1)"
        rpm -qL "$pkg" | xargs -r cat > "$2" || true
        # some packages ship the text as documentation, not as %license (Fedora's libogg)
        [ -s "$2" ] || rpm -ql "$pkg" | grep -E '/(COPYING|LICEN[CS]E)[^/]*$' | xargs -r cat > "$2" || true
    elif command -v pacman >/dev/null; then
        pkg="$(pacman -Qoq "$real")"
        cat "/usr/share/licenses/$pkg"/* > "$2" || true
    fi
    [ -s "$2" ] || { echo "no licence text found for $1" >&2; return 1; }
}

# libxc2_rt.so (runtime + boot code) and the shared libraries it needs that a desktop does not already have
build_runtime() {
    local b="$work/rt-build"
    cmake -S "$payload/xc2/release/linux" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
          -DXC2_SPLIT_RT=ON -DNXRT_ASTC2BC7=ON "-DXC2_BUILD_STAMP=$stamp"
    cmake --build "$b" --target xc2_rt
    mkdir -p "$payload/runtime"
    cp "$b/libxc2_rt.so" "$payload/runtime/"
    rm -rf "$astcenc_dir"
    printf '%s\n' "$stamp" > "$payload/runtime/XC2_BUILD_STAMP"
    # libraries it links to dynamically, minus the ones every system has
    ldd "$b/libxc2_rt.so" | awk '/=> \// {print $3}' | grep -Ev '/(libc|libm|libdl|libpthread|librt|libstdc\+\+|libgcc_s|ld-linux[^/]*)\.so' | while read -r lib; do
        cp -L "$lib" "$payload/runtime/$(basename "$lib")"
        mkdir -p "$payload/licenses/runtime"
        runtime_licence "$lib" "$payload/licenses/runtime/$(basename "$lib").txt"
    done
    strip --strip-unneeded "$payload"/runtime/*.so* 2>/dev/null || true
    # each library finds its neighbours in the folder it sits in: the exe's runpath does not reach a library's own dependencies
    # shellcheck disable=SC2016   # $ORIGIN is for the dynamic loader
    for lib in "$payload"/runtime/*.so*; do patchelf --set-rpath '$ORIGIN' "$lib"; done
}

# What must hold for any AppImage: no game data, and a licence file for each component it bundles. Takes the extracted tree
# (or the bundler's AppDir), prints one line per problem.
check_contents() {   # check_contents <root>
    local root="$1" r="$1/usr/share/xc2-ns2-recomp/repo" bad=0 f d n lic
    problem() { echo "$1"; bad=1; }
    need() {   # need <component> <path that shows it is bundled> <licence file pattern>...
        local what="$1" here="$2"
        shift 2
        compgen -G "$here" >/dev/null || return 0
        for f in "$@"; do compgen -G "$f" >/dev/null && return 0; done
        problem "no licence file for $what"
    }
    [ -d "$r" ] || { echo "not an AppImage of this launcher: no usr/share/xc2-ns2-recomp/repo"; return 1; }

    while IFS= read -r f; do problem "game data: ${f#"$root"/}"; done < <(find "$root" \( -iname '*.nso' -o -iname '*.nup' -o -iname '*.ard' \
        -o -iname '*.arh' -o -iname '*.nca' -o -iname '*.xci' -o -iname '*.nsp' -o -iname '*.spv' -o -iname '*.pack' -o -iname 'prod.keys' \))
    while IFS= read -r f; do
        [ "$(head -c 4 "$f" | tr -d '\0')" != NSO0 ] || problem "game data: ${f#"$root"/}"
    done < <(find "$root" -type f \( -name main -o -name sdk -o -name 'subsdk[0-3]' -o -name rtld \))

    need "this project" "$r" "$r/LICENSE"
    need "the game code half (xc2/)" "$r/xc2" "$r/xc2/LICENSE"
    need "fefw-recomp" "$r/third_party/fefw-recomp" "$r/third_party/fefw-recomp/LICENSE"
    need "nxrecomp" "$r/third_party/nxrecomp" "$r/third_party/nxrecomp/LICENSE"
    need "FSR 3.1" "$r/runtime/libxc2_rt.so" "$r/third_party/fefw-recomp/runtime/third_party/ffx_fsr3/LICENSE.txt"
    need "miniz" "$r/third_party/miniz" "$r/third_party/miniz/LICENSE"
    need "zig" "$r/tools/zig/zig" "$r/tools/zig/LICENSE"
    need "Python" "$r/tools/python/bin/python3" "$r/tools/python/lib/python3.*/LICENSE.txt"
    need "the libraries built into Python (OpenSSL and others)" "$r/tools/python/bin/python3" "$r/licenses/python/LICENSE.openssl*"
    for d in "$r"/tools/python/lib/python3.*/site-packages/*.dist-info; do
        [ -d "$d" ] || continue
        n="$(basename "$d" .dist-info)"
        [ -n "$(find "$d" \( -iname '*licen[cs]e*' -o -iname 'copying*' \) -print -quit)" ] || need "the Python package $n" "$d" "$r/licenses/python/LICENSE.${n%-*}.txt"
    done

    d="$r/spirv_harness"
    need "the .NET runtime" "$d/libcoreclr.so" "$r/licenses/dotnet/LICENSE*"
    need "the .NET runtime's third-party notices" "$d/libcoreclr.so" "$r/licenses/dotnet/THIRD-PARTY-NOTICES*"
    need "Ryujinx (shader translator)" "$d/Ryujinx*.dll" "$r/third_party/fefw-recomp/tools/shaders/licenses/LICENSE.Ryubing.MIT"
    for f in "$d"/*.dll; do
        [ -f "$f" ] || continue
        n="$(basename "$f" .dll)"
        case "$n" in
            Microsoft.IO.RecyclableMemoryStream) ;;
            System|System.*|Microsoft.CSharp|Microsoft.VisualBasic*|Microsoft.Win32.*|mscorlib|netstandard|WindowsBase) continue ;;   # .NET
            Ryujinx.*|Spv.Generator|AmpereDecoder|spirv_harness) continue ;;                                                           # Ryujinx, ours
            Humanizer*) n=Humanizer ;;
        esac
        need "the NuGet package $n" "$d/$n*.dll" "$r/licenses/nuget/$n.txt"
    done

    # linked into libxc2_rt.so
    lic="$r/third_party/nxrecomp/tools/release/licenses"
    for n in SDL3 imgui volk VulkanMemoryAllocator Vulkan-Headers zstd; do
        need "$n" "$r/runtime/libxc2_rt.so" "$lic/LICENSE.$n*" "$r/licenses/LICENSE.$n*"
    done
    lic="$r/third_party/fefw-recomp/tools/textures/licenses"
    need "astc-encoder (ASTC decoder)" "$r/runtime/libxc2_rt.so" "$lic/LICENSE.astc-encoder.Apache-2.0"
    need "bc7e (BC7 encoder)" "$r/runtime/libxc2_rt.so" "$lic/LICENSE.bc7enc_rdo"
    need "the Apache-2.0 text (astc-encoder, bc7e)" "$r/runtime/libxc2_rt.so" "$r/licenses/Apache-2.0.txt"
    # FFmpeg's decoders, when the runtime has them: the name of the driver library it opens stays in the stripped file
    if grep -qaF libnvcuvid.so "$r/runtime/libxc2_rt.so" 2>/dev/null; then
        need "FFmpeg (LGPL-2.1)" "$r/runtime/libxc2_rt.so" "$r/licenses/LGPL-2.1.txt"
        need "nv-codec-headers" "$r/runtime/libxc2_rt.so" "$r/licenses/nv-codec-headers/LICENSE.txt"
        need "the notice of the source FFmpeg was built from" "$r/runtime/libxc2_rt.so" "$r/THIRD_PARTY_NOTICES.md"
    fi
    # the libraries next to it
    for f in "$r"/runtime/*.so*; do
        [ -f "$f" ] || continue
        n="$(basename "$f")"
        [ "$n" = libxc2_rt.so ] || need "runtime/$n" "$f" "$r/licenses/runtime/$n.txt" "$root/usr/share/doc/${n%%.so*}*/copyright"
    done
    need "WebKitGTK" "$root/usr/lib/libwebkit2gtk*" "$root/usr/share/doc/libwebkit2gtk*/copyright"
    need "GTK" "$root/usr/lib/libgtk-3*" "$root/usr/share/doc/libgtk-3*/copyright"
    return "$bad"
}

# The bundler's libraries that came without their licence text, each looked up in the package it was taken from: only the build
# machine can tell which package that was. linuxdeploy copies most copyright files, not all.
unlicensed_libraries() {   # unlicensed_libraries <AppDir>
    local lib pkg found
    while IFS= read -r lib; do
        [ ! -s "$1/usr/share/xc2-ns2-recomp/repo/licenses/libraries/$(basename "$lib").txt" ] || continue
        found=""
        for pkg in $(dpkg -S "*/$(basename "$lib")" 2>/dev/null | sed 's/:.*//' | sort -u); do
            [ ! -f "$1/usr/share/doc/$pkg/copyright" ] || found=1
        done
        [ -n "$found" ] || printf '%s\n' "$lib"
    done < <(find "$1/usr/lib" -type f -name '*.so*')
}

# --smoke, inside a container: start the launcher under Xvfb and try the bundled tools. Ends with "RESULT ok" or "RESULT <reasons>".
smoke_inner() {
    local reasons=() root r pid="" code i seen="" out
    export HOME=/tmp/home DISPLAY=:99
    mkdir -p "$HOME" /tmp/smoke
    cd /tmp/smoke
    cp /app.AppImage app && chmod +x app
    ./app --appimage-extract >/dev/null || { echo "RESULT the AppImage cannot be extracted"; return 1; }
    root=/tmp/smoke/squashfs-root
    r="$root/usr/share/xc2-ns2-recomp/repo"
    if [ -n "${XC2_SMOKE_CONTENTS:-}" ]; then
        if out="$(check_contents "$root")"; then echo "CONTENTS ok"; else echo "$out"; echo "CONTENTS $(printf '%s' "$out" | tr '\n' ';')"; fi
    fi

    Xvfb :99 -screen 0 1280x1024x24 -nolisten tcp >/tmp/xvfb.log 2>&1 &
    for i in $(seq 50); do xdotool getmouselocation >/dev/null 2>&1 && break; sleep 0.2; done
    ./app --appimage-extract-and-run >launcher.log 2>&1 &
    pid=$!
    for i in $(seq 120); do
        if xdotool search --name "XC2 NS2 recomp launcher" >/dev/null 2>&1; then seen=1; break; fi
        kill -0 "$pid" 2>/dev/null || break
        sleep 1
    done
    [ -z "$seen" ] || sleep 5   # a launcher that dies right after opening is no good either
    if ! kill -0 "$pid" 2>/dev/null; then
        code=0; wait "$pid" || code=$?
        i="before its window appeared"
        [ -z "$seen" ] || i="after its window appeared"
        reasons+=("launcher exited with status $code $i: $(tail -n 3 launcher.log | tr '\n' ' ')")
    elif [ -z "$seen" ]; then
        reasons+=("no launcher window after 120 s")
    fi
    echo "---- launcher output"; tail -n 40 launcher.log
    kill "$pid" 2>/dev/null || true

    out="$(ldd "$root/usr/bin/xc2-launcher" 2>&1 | grep 'not found' || true)"
    [ -z "$out" ] || { echo "$out"; reasons+=("launcher: missing libraries: $(echo "$out" | awk '{print $1}' | sort -u | tr '\n' ' ')"); }
    # -r also processes the relocations, so it lists every symbol the dynamic loader could not resolve
    if [ -f "$r/runtime/libxc2_rt.so" ]; then
        out="$(ldd -r "$r/runtime/libxc2_rt.so" 2>&1 || true)"
        echo "---- ldd -r libxc2_rt.so"; echo "$out"
        i="$(echo "$out" | grep 'not found' | awk '{print $1}' | sort -u | tr '\n' ' ' || true)"
        [ -z "$i" ] || reasons+=("libxc2_rt.so: missing libraries: $i")
        i="$(echo "$out" | grep -c 'undefined symbol' || true)"
        [ "$i" = 0 ] || reasons+=("libxc2_rt.so: $i undefined symbol(s), first $(echo "$out" | awk '/undefined symbol/ {print $3; exit}')")
    else
        reasons+=("no runtime/libxc2_rt.so")
    fi

    out="$("$r/tools/zig/zig" version 2>&1)" || reasons+=("zig does not run: $(echo "$out" | head -n 1)")
    echo "zig $out"
    out="$("$r/tools/python/bin/python3" -I -B -c 'import sys, capstone, lz4.block, zbic; print(sys.version)' 2>&1)" || reasons+=("Python: $(echo "$out" | tail -n 1)")
    echo "python $out"
    for i in tools/report.py tools/pbr/pack_spec.py tools/pbr/workbench_server.py; do
        out="$("$r/tools/python/bin/python3" -B "$r/$i" --help 2>&1)" || reasons+=("$i does not run: $(echo "$out" | tail -n 1)")
    done
    out="$("$r/spirv_harness/spirv_harness" 2>&1 || true)"
    [[ "$out" == *"usage: spirv_harness"* ]] || reasons+=("spirv_harness does not run: $(echo "$out" | head -n 1)")
    echo "$out" | head -n 3

    if [ ${#reasons[@]} -eq 0 ]; then echo "RESULT ok"; return 0; fi
    echo "RESULT $(printf '%s; ' "${reasons[@]}")"
    return 1
}

smoke_one() {   # smoke_one <image> <log file> <1: also check the contents>
    local image="$1" log="$2" tag name result
    tag="localhost/xc2-smoke-$(printf '%s' "$image" | tr -c 'a-z0-9' '-')"
    name="xc2-smoke-$$-$(printf '%s' "$image" | tr -c 'a-z0-9' '-')"
    # the test packages, in an image of their own (cached by podman): the run below has no network. Besides Xvfb and xdotool, the
    # libraries an AppImage leaves to the desktop on purpose (fonts, GL and GLES, Wayland client, ALSA), which a desktop has
    if ! timeout -k 10 900 podman build -t "$tag" -f - "$work/smoke/context" >"$log" 2>&1 <<EOF
FROM $image
RUN if command -v apt-get >/dev/null; then export DEBIAN_FRONTEND=noninteractive; apt-get update && \\
        asound=libasound2; ! apt-cache show libasound2t64 >/dev/null 2>&1 || asound=libasound2t64; \\
        apt-get install -y --no-install-recommends xvfb xauth xdotool libfontconfig1 libfreetype6 libfribidi0 libharfbuzz0b \\
            libwayland-client0 libegl1 libgles2 libgl1 libgbm1 libdrm2 libgpg-error0 \$asound; \\
    elif command -v dnf >/dev/null; then dnf install -y xorg-x11-server-Xvfb xdotool findutils fontconfig freetype fribidi harfbuzz \\
            libwayland-client libglvnd-egl libglvnd-gles libglvnd-glx mesa-libgbm libdrm libgpg-error alsa-lib; \\
    else pacman -Syu --noconfirm xorg-server-xvfb xdotool fontconfig freetype2 fribidi harfbuzz wayland libglvnd mesa libdrm \\
            libgpg-error alsa-lib; fi
EOF
    then echo "the test packages could not be installed (see $log)"; return 1; fi
    podman run --rm --name "$name" --network=none --security-opt label=disable --timeout "${XC2_SMOKE_TIMEOUT:-600}" \
        -e XC2_SMOKE_CONTENTS="$3" -v "$smoke:/app.AppImage:ro" "$tag" \
        bash -c "set -uo pipefail
$(declare -f check_contents smoke_inner)
smoke_inner" >>"$log" 2>&1 || true
    result="$(sed -n 's/^RESULT //p' "$log" | tail -n 1)"
    [ -n "$result" ] || result="the container ended without a result, or ran longer than ${XC2_SMOKE_TIMEOUT:-600} s (see $log)"
    echo "$result"
    [ "$result" = ok ]
}

run_smoke() {
    local logs="$work/smoke" image slug failed=0 i contents
    command -v podman >/dev/null || { echo "podman is needed for --smoke" >&2; exit 1; }
    [ -f "$smoke" ] || { echo "no such file: $smoke" >&2; exit 1; }
    [ ${#smoke_images[@]} -gt 0 ] || smoke_images=(debian:12 ubuntu:24.04 fedora:44 archlinux:latest)
    mkdir -p "$logs/context"
    local pids=()
    contents=1
    for image in "${smoke_images[@]}"; do
        slug="$(printf '%s' "$image" | tr -c 'a-z0-9.' '-')"
        smoke_one "$image" "$logs/$slug.log" "$contents" >"$logs/$slug.result" &
        pids+=("$!")
        contents=""
    done
    for i in "${!smoke_images[@]}"; do
        image="${smoke_images[$i]}"
        slug="$(printf '%s' "$image" | tr -c 'a-z0-9.' '-')"
        wait "${pids[$i]}" || failed=1
        echo "$image: $(cat "$logs/$slug.result")"
    done
    image="${smoke_images[0]}"
    slug="$(printf '%s' "$image" | tr -c 'a-z0-9.' '-')"
    contents="$(sed -n 's/^CONTENTS //p' "$logs/$slug.log" | tail -n 1)"
    echo "contents: ${contents:-not checked (see $logs/$slug.log)}"
    [ "$contents" = ok ] || failed=1
    echo "logs: $logs"
    return "$failed"
}

install_build_packages() {   # install_build_packages <install-deps-linux.sh>: in the container
    local log=/tmp/install-deps.log report p left=()
    # its exit status also covers what Debian 12 has no package for, so what is still missing is asked afterwards
    bash "$1" --yes --launcher >"$log" 2>&1 || true
    report="$(bash "$1" --check --launcher 2>&1 || true)"
    case "$report" in
        *"All packages are installed."*) return 0 ;;
        *"Missing ("*) ;;
        *) echo "install-deps-linux.sh failed:" >&2; echo "$report" >&2; tail -n 30 "$log" >&2; return 1 ;;
    esac
    for p in $(printf '%s\n' "$report" | sed -n 's/^Missing ([0-9]*): //p'); do
        case "$p" in
            python3.12|python3.12-venv|dotnet-sdk-10.0) ;;   # not needed here: Python is bundled, the translator is published outside
            *) left+=("$p") ;;
        esac
    done
    [ ${#left[@]} -eq 0 ] && return 0
    tail -n 30 "$log" >&2
    echo "build packages missing in the container: ${left[*]}" >&2
    return 1
}

build_launcher() {
    export CARGO_TARGET_DIR="$work/target"
    # linuxdeploy's bundled strip cannot read the newer ELF sections some distributions ship; the files are fine unstripped.
    export NO_STRIP=true
    # the launcher follows this repository's releases (update.rs reads both at compile time); empty: the upstream project
    [ -z "$update_repo" ] || export FEFW_UPDATE_REPO="$update_repo"
    [ -z "$build_tag" ] || export FEFW_BUILD_ID="$build_tag"
    # run linuxdeploy / appimagetool without FUSE (containers, CI)
    export APPIMAGE_EXTRACT_AND_RUN=1
    cat > "$stage/bundle.json" <<JSON
{"bundle":{"active":true,"targets":["appimage"],"linux":{"appimage":{"files":{"/usr/share/xc2-ns2-recomp/repo":"$payload"}}}}}
JSON
    cd "$stage/src/launcher"
    npm ci --no-audit --no-fund
    rm -rf "$CARGO_TARGET_DIR/release/bundle/appimage"   # nothing left over from an earlier build gets picked up
    npx tauri build --bundles appimage --config "$stage/bundle.json"
    local built name appdir lib
    find_appdir() { find "$CARGO_TARGET_DIR/release/bundle/appimage" -maxdepth 1 -type d -name '*.AppDir' | head -1; }
    # which libraries the bundler takes is only known afterwards: add the licence texts it left out and bundle once more
    if command -v dpkg >/dev/null; then
        appdir="$(find_appdir)"
        [ -n "$appdir" ] || { echo "the bundler left no AppDir" >&2; exit 1; }
        lib="$(unlicensed_libraries "$appdir")"
        if [ -n "$lib" ]; then
            mkdir -p "$payload/licenses/libraries"
            while IFS= read -r lib; do runtime_licence "$lib" "$payload/licenses/libraries/$(basename "$lib").txt"; done <<<"$lib"
            rm -rf "$CARGO_TARGET_DIR/release/bundle/appimage"
            npx tauri build --bundles appimage --config "$stage/bundle.json"
        fi
    else
        echo "note: the licence of each library in usr/lib is only checked on Debian-family build machines" >&2
    fi
    built="$(find "$CARGO_TARGET_DIR/release/bundle/appimage" -name '*.AppImage' | head -1)"
    [ -n "$built" ] || { echo "the bundler produced no AppImage" >&2; exit 1; }
    appdir="$(find_appdir)"
    [ -n "$appdir" ] || { echo "the bundler left no AppDir to check" >&2; exit 1; }
    local ok=1
    check_contents "$appdir" || ok=""
    if command -v dpkg >/dev/null; then
        while IFS= read -r lib; do echo "no licence file for ${lib#"$appdir"/}"; ok=""; done < <(unlicensed_libraries "$appdir")
    fi
    [ -n "$ok" ] || { echo "the AppImage is not releasable (see above)" >&2; exit 1; }
    name="XC2-launcher-$version-linux-x86_64.AppImage"
    cp "$built" "$out/$name"
    ( cd "$out" && sha256sum "$name" > "$name.sha256" )
    echo "built $out/$name"
    echo "glibc needed: $(objdump -T "$CARGO_TARGET_DIR/release/xc2-launcher" 2>/dev/null | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)"
}

if [ -n "$smoke" ]; then
    run_smoke && exit 0
    exit 1
fi

[ -z "$container" ] || fetch "$RUSTUP_URL" "$RUSTUP_SHA" "$cache/rustup-init"
stage_tree
bundle_tools
bundle_harness
bundle_licences
stage_astcenc

if [ -n "$container" ]; then
    # The compile steps run in the container (its glibc is the AppImage's floor); the staged tree and the output folder are mounted, the checkout is not.
    podman run --rm -v "$work:$work:z" -v "$out:$out:z" "$image" bash -ec '
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq --no-install-recommends curl ca-certificates build-essential make pkg-config file xz-utils git patchelf binutils >/dev/null
        # package names come from the same list the installer script uses
        set -o pipefail
        '"$(declare -f install_build_packages)"'
        install_build_packages '"$payload"'/tools/setup/install-deps-linux.sh
        # the distribution node is too old for vite: the official tarball, checked against its published sha256
        curl -fsSL -o /tmp/node.tar.xz '"$NODE_URL"'
        echo "'"$NODE_SHA"'  /tmp/node.tar.xz" | sha256sum -c -
        mkdir -p /opt/node && tar -xJf /tmp/node.tar.xz -C /opt/node --strip-components=1 && export PATH=/opt/node/bin:$PATH
        cp '"$cache"'/rustup-init /tmp/rustup-init && chmod +x /tmp/rustup-init
        /tmp/rustup-init -y --profile minimal --default-toolchain '"$RUST_VERSION"' >/dev/null
        . "$HOME/.cargo/env"
        cd '"$work"'
        '"$(declare -f runtime_licence build_runtime check_contents unlicensed_libraries build_launcher)"'
        work='"$work"'; stage='"$stage"'; payload='"$payload"'; out='"$out"'; version='"$version"'; stamp='"$stamp"'; astcenc_dir='"$astcenc_dir"'; update_repo='"$update_repo"'; build_tag='"$build_tag"'
        build_runtime
        build_launcher'
else
    build_runtime
    build_launcher
fi
