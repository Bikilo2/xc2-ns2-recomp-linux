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
#                                                       the launcher checks that GitHub repository's releases for updates, and counts any
#                                                       other latest release tag than <tag> (this build's own) as newer (XC2_UPDATE_REPO, XC2_BUILD_TAG)
#   tools/release/build-appimage.sh --worktree          include uncommitted changes of tracked files (a test build, not a release)
#
# Build machine needs: git, curl, tar, xz, node + npm, a Rust toolchain, the .NET 10 SDK (shader translator), and either the packages of
# tools/setup/install-deps-linux.sh --launcher or podman (--container). Downloads (pinned, sha256 checked): zig, Python, the recompiler,
# the Ryujinx sources; the Tauri bundler fetches linuxdeploy and appimagetool into ~/.cache/tauri.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
work="${XC2_RELEASE_WORK:-$(dirname "$repo")/xc2-release-build}"
out="$work/dist"
container=""
ref="HEAD"
image="debian:12"
update_repo="${XC2_UPDATE_REPO:-}"
build_tag="${XC2_BUILD_TAG:-}"
while [ $# -gt 0 ]; do
    case "$1" in
        --out) out="$(realpath -m "$2")"; shift 2 ;;
        --container) container=1; if [ $# -gt 1 ] && [[ "$2" != --* ]]; then image="$2"; shift; fi; shift ;;
        --update-repo) update_repo="$2"; shift 2 ;;
        --tag) build_tag="$2"; shift 2 ;;
        --worktree) ref="$(git -C "$repo" stash create || true)"; ref="${ref:-HEAD}"; shift ;;
        -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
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
LIFTER_PIP="zbic lz4 capstone unicorn pyelftools zstandard"

stage="$work/stage"
cache="$work/cache"
payload="$stage/payload/repo"
payload_dirs=(xc2 third_party config tools/setup tools/shader tools/mods tools/analysis tools/run docs/BUILD.md docs/WHATSNEW.txt LICENSE LICENSE.nxnative.MIT THIRD_PARTY_NOTICES.md licenses README.md README.de.md README.zh.md)

version="$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$repo/launcher/src-tauri/tauri.conf.json" | head -1)"
stamp="$(git -C "$repo" describe --tags --always 2>/dev/null || git -C "$repo" rev-parse --short HEAD)"
[ -z "$(git -C "$repo" status --porcelain --untracked-files=no)" ] || echo "note: uncommitted changes are NOT in the AppImage (it is built from HEAD, $stamp)" >&2
if [ -n "$container" ] && ! command -v podman >/dev/null; then echo "podman is needed for --container" >&2; exit 1; fi

fetch() {   # fetch <url> <sha256> <file>
    if [ -f "$3" ] && echo "$2  $3" | sha256sum -c - >/dev/null 2>&1; then return; fi
    mkdir -p "$(dirname "$3")"
    echo "downloading $1"
    curl -fsSL -o "$3.part" "$1"
    echo "$2  $3.part" | sha256sum -c - >/dev/null || { echo "sha256 mismatch for $1" >&2; rm -f "$3.part"; exit 1; }
    mv "$3.part" "$3"
}

stage_tree() {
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
    "$payload/tools/python/bin/python3" -m pip install --disable-pip-version-check --no-warn-script-location --only-binary :all: -q $LIFTER_PIP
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

# libxc2_rt.so (runtime + boot code) and the shared libraries it needs that a desktop does not already have
build_runtime() {
    local b="$work/rt-build"
    cmake -S "$payload/xc2/release/linux" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
          -DXC2_SPLIT_RT=ON -DNXRT_ASTC2BC7=OFF "-DXC2_BUILD_STAMP=$stamp"
    cmake --build "$b" --target xc2_rt
    mkdir -p "$payload/runtime"
    cp "$b/libxc2_rt.so" "$payload/runtime/"
    printf '%s\n' "$stamp" > "$payload/runtime/XC2_BUILD_STAMP"
    # libraries it links to dynamically, minus the ones every system has
    ldd "$b/libxc2_rt.so" | awk '/=> \// {print $3}' | grep -Ev '/(libc|libm|libdl|libpthread|librt|libstdc\+\+|libgcc_s|ld-linux[^/]*)\.so' | while read -r lib; do
        cp -L "$lib" "$payload/runtime/$(basename "$lib")"
    done
    strip --strip-unneeded "$payload"/runtime/*.so* 2>/dev/null || true
    # each library finds its neighbours in the folder it sits in: the exe's runpath does not reach a library's own dependencies
    for lib in "$payload"/runtime/*.so*; do patchelf --set-rpath '$ORIGIN' "$lib"; done
}

build_launcher() {
    export CARGO_TARGET_DIR="$work/target"
    # linuxdeploy's bundled strip cannot read the newer ELF sections some distributions ship; the files are fine unstripped.
    export NO_STRIP=true
    # the launcher follows this repository's releases (update.rs reads both at compile time); unset: the upstream project
    [ -z "$update_repo" ] || export FEFW_UPDATE_REPO="$update_repo"
    [ -z "$build_tag" ] || export FEFW_BUILD_ID="$build_tag"
    # run linuxdeploy / appimagetool without FUSE (containers, CI)
    export APPIMAGE_EXTRACT_AND_RUN=1
    cat > "$stage/bundle.json" <<JSON
{"bundle":{"active":true,"targets":["appimage"],"linux":{"appimage":{"files":{"/usr/share/xc2-ns2-recomp/repo":"$payload"}}}}}
JSON
    cd "$stage/src/launcher"
    npm ci --no-audit --no-fund
    npx tauri build --bundles appimage --config "$stage/bundle.json"
    local built name
    built="$(find "$CARGO_TARGET_DIR/release/bundle/appimage" -name '*.AppImage' | head -1)"
    [ -n "$built" ] || { echo "the bundler produced no AppImage" >&2; exit 1; }
    name="XC2-launcher-$version-linux-x86_64.AppImage"
    cp "$built" "$out/$name"
    ( cd "$out" && sha256sum "$name" > "$name.sha256" )
    echo "built $out/$name"
    echo "glibc needed: $(objdump -T "$CARGO_TARGET_DIR/release/xc2-launcher" 2>/dev/null | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)"
}

stage_tree
bundle_tools
bundle_harness

if [ -n "$container" ]; then
    # The compile steps run in the container (its glibc is the AppImage's floor); the staged tree and the output folder are mounted, the checkout is not.
    podman run --rm -v "$work:$work:z" -v "$out:$out:z" "$image" bash -ec '
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq --no-install-recommends curl ca-certificates build-essential file xz-utils git patchelf binutils >/dev/null
        # package names come from the same list the installer script uses
        bash '"$payload"'/tools/setup/install-deps-linux.sh --yes --launcher >/dev/null 2>&1 || true
        # the distribution node is too old for vite: the official tarball, checked against its published sha256
        curl -fsSL -o /tmp/node.tar.xz '"$NODE_URL"'
        echo "'"$NODE_SHA"'  /tmp/node.tar.xz" | sha256sum -c -
        mkdir -p /opt/node && tar -xJf /tmp/node.tar.xz -C /opt/node --strip-components=1 && export PATH=/opt/node/bin:$PATH
        curl -fsSL https://sh.rustup.rs | sh -s -- -y --profile minimal >/dev/null
        . "$HOME/.cargo/env"
        cd '"$work"'
        '"$(declare -f build_runtime build_launcher)"'
        work='"$work"'; stage='"$stage"'; payload='"$payload"'; out='"$out"'; version='"$version"'; stamp='"$stamp"'; update_repo='"$update_repo"'; build_tag='"$build_tag"'
        build_runtime
        build_launcher'
else
    build_runtime
    build_launcher
fi
