#!/usr/bin/env python3
"""First run of the XC2 NS2 recompilation on Linux: the native counterpart of xc2_setup.py.

It reuses that engine as a library (the status file, the step protocol, the lifter driver, the shader chain, the ini),
so the launcher reads the same progress either way. What differs is the toolchain: clang + CMake + Ninja build the
native xc2_boot (xc2/release/linux), the recompiler runs under a private Python 3.12 venv, and the shader translator
is the .NET harness published for linux-x64. Nothing here touches the game dump: exefs and romfs are symlinked.

Steps (ids are the Windows ones, so the launcher's titles apply):
  doctor   the tools on PATH, with the install command for each one that is missing
  sources  the recompiler archive (sha256 checked), the Ryujinx and ASTC decoder sources, the Python 3.12 venv
  ingest   symlink exefs/romfs/dlc from the dump
  lift     the NSO modules -> C++
  link     cmake + ninja -> <install>/xc2_boot
  shaders  publish the translator, translate the archive's shaders, headless prefill
  done     launch.env, nxrt.ini, game/romfs-301
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import sys
import tarfile
import time
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import xc2_setup as S  # noqa: E402

LIFTER_DEPS = ["zbic", "lz4", "capstone", "unicorn", "pyelftools", "zstandard"]


def need_tools():
    """(label, found path or None, how to install it). Only what the steps below actually run."""
    which = shutil.which
    items = [
        ("clang", which("clang++") and which("clang"), "sudo dnf install clang"),
        ("CMake", which("cmake"), "sudo dnf install cmake"),
        ("Ninja", which("ninja") or which("ninja-build"), "sudo dnf install ninja-build"),
        ("Git", which("git"), "sudo dnf install git"),
        ("pkg-config", which("pkg-config") or which("pkgconf"), "sudo dnf install pkgconf-pkg-config"),
        ("Python 3.12", which("python3.12") or which("uv"), "sudo dnf install python3.12 (or install uv: https://docs.astral.sh/uv/)"),
        (".NET SDK 10", which("dotnet"), "sudo dnf install dotnet-sdk-10.0"),
    ]
    return items


def step_doctor_linux(r):
    started = r.step("doctor")
    missing = []
    for label, found, hint in need_tools():
        r.log("  %-12s %s" % (label, found or "MISSING (%s)" % hint))
        if not found:
            missing.append("%s: %s" % (label, hint))
    if missing:
        return r.end_step("doctor", started, False, "missing: " + "; ".join(missing))
    return r.end_step("doctor", started, True, "the machine is ready")


def download(r, url, sha256, dest):
    """Fetch url into dest (cached); False when the hash does not match."""
    if dest.is_file() and S.sha256_of(dest) == sha256:
        return True
    r.log("  downloading %s" % url)
    if r.dry:
        return True
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    with urllib.request.urlopen(url, timeout=120) as resp, open(tmp, "wb") as f:
        shutil.copyfileobj(resp, f)
    got = S.sha256_of(tmp)
    if got != sha256:
        r.log("  sha256 mismatch: %s != %s" % (got, sha256))
        tmp.unlink(missing_ok=True)
        return False
    os.replace(tmp, dest)
    return True


def fetch_commit(r, urls, commit, paths, work, dst):
    """The files under paths of one commit of a git repository, copied into dst, from the first of urls that has the commit.

    git names every object by its hash and checks it on arrival, so asking for a full commit id pins the content whatever
    server it came from: a mirror can be missing the commit, it cannot hand over a different one. Only the wanted files are
    downloaded (a partial clone with a sparse checkout): astc-encoder alone carries hundreds of MB of test images."""
    if len(commit) != 40 or not shutil.which("git"):
        r.log("  git and a full commit id are needed to fetch sources by commit")
        return False
    for url in urls:
        r.log("  fetching commit %s from %s" % (commit[:12], url))
        if r.dry:
            return True
        shutil.rmtree(work, ignore_errors=True)
        work.parent.mkdir(parents=True, exist_ok=True)
        git = ["git", "-C", work]
        if (r.run(["git", "init", "-q", work]) == 0
                and r.run(git + ["remote", "add", "origin", url]) == 0
                and r.run(git + ["fetch", "-q", "--depth", "1", "--no-tags", "--filter=blob:none", "origin", commit]) == 0
                and r.run(git + ["sparse-checkout", "set", "--no-cone"] + ["/" + p for p in paths]) == 0
                and r.run(git + ["-c", "advice.detachedHead=false", "checkout", "-q", commit]) == 0):
            for p in paths:
                src, out = work / p.rstrip("/"), dst / p.rstrip("/")
                out.parent.mkdir(parents=True, exist_ok=True)
                if src.is_dir():
                    shutil.copytree(src, out, dirs_exist_ok=True)
                elif src.is_file():
                    shutil.copy2(src, out)
            shutil.rmtree(work, ignore_errors=True)
            return True
    return False


RYUBING_DIRS = ("src/Ryujinx.Common", "src/Spv.Generator", "src/Ryujinx.Graphics.Shader")
RYUBING_FILES = ("Directory.Build.props", "Directory.Packages.props", "global.json", "nuget.config", "LICENSE.txt")


def stage_ryubing(r, repo, spec, cache_dir):
    """Port of tools/shaders/scripts/setup_ryujinx.ps1: copy the three projects the translator needs."""
    dst = repo / "third_party" / "fefw-recomp" / "tools" / "shaders" / "third_party" / "ryubing"
    if (dst / "src" / "Ryujinx.Graphics.Shader").is_dir() and (dst / "Directory.Build.props").is_file():
        r.log("  Ryujinx sources already staged")
        return True
    tgz = cache_dir / "ryubing.tar.gz"
    try:
        have = download(r, spec["url"], spec["sha256"], tgz)
    except OSError as e:   # urllib's HTTPError and URLError are OSErrors
        r.log("  the archive is not available (%s)" % e)
        have = False
    if not have:
        ok = fetch_commit(r, spec.get("git_mirrors", []), spec.get("commit", ""),
                          [d + "/" for d in RYUBING_DIRS] + list(RYUBING_FILES), cache_dir / "ryubing-git", dst)
        return ok and (r.dry or (dst / "src" / "Ryujinx.Graphics.Shader").is_dir())
    if r.dry:
        return True
    r.log("  staging Ryujinx sources into the shader tool folder")
    with tarfile.open(tgz, "r:gz") as tf:
        for m in tf.getmembers():
            parts = m.name.split("/")[1:]
            rel = "/".join(p for p in parts if p)
            if not rel or ".." in parts:
                continue
            if not (rel in RYUBING_FILES or any(rel == d or rel.startswith(d + "/") for d in RYUBING_DIRS)):
                continue
            if "/obj/" in "/" + rel + "/" or "/bin/" in "/" + rel + "/":
                continue
            out = dst / rel
            if m.isdir():
                out.mkdir(parents=True, exist_ok=True)
            elif m.isfile():
                out.parent.mkdir(parents=True, exist_ok=True)
                with tf.extractfile(m) as src, open(out, "wb") as f:
                    shutil.copyfileobj(src, f)
    return (dst / "src" / "Ryujinx.Graphics.Shader").is_dir()


def stage_astcenc(r, repo, spec, cache_dir):
    """The ASTC decoder's sources (tools/textures/scripts/fetch_third_party.ps1 on Windows). No desktop GPU samples ASTC, so without
    the transcoder built from them the game's ASTC textures are never prepared. The BC7 encoder is in the tree already (bc7e_cpp.cpp)."""
    dst = repo / spec["dest"]
    if (dst / "Source" / "astcenc.h").is_file():
        r.log("  astc-encoder sources already staged")
        return True
    ok = fetch_commit(r, [spec["url"]], spec["commit"], ["Source/", "LICENSE.txt"], cache_dir / "astc-encoder-git", dst)
    return ok and (r.dry or (dst / "Source" / "astcenc.h").is_file())


def venv_python(install):
    return install / "build" / "venv" / "bin" / "python"


def ensure_venv(r, install):
    py = venv_python(install)
    probe = "import zbic, lz4.block, capstone, unicorn, elftools, zstandard"
    if py.is_file() and S.subprocess.run([str(py), "-c", probe], capture_output=True).returncode == 0:
        r.log("  Python venv already there")
        return True
    r.log("  creating the Python 3.12 venv with the recompiler's packages")
    venv = install / "build" / "venv"
    if shutil.which("python3.12"):
        if r.run(["python3.12", "-m", "venv", venv]) != 0:
            return False
        return r.run([py, "-m", "pip", "install", "--disable-pip-version-check", "-q"] + LIFTER_DEPS) == 0
    # no system Python 3.12 (Debian 13): uv fetches one and fills the venv
    if r.run(["uv", "venv", "--python", "3.12", venv]) != 0:
        return False
    return r.run(["uv", "pip", "install", "--python", py, "-q"] + LIFTER_DEPS) == 0


def step_sources_linux(r, repo, install):
    started = r.step("sources")
    lock = json.loads((repo / "tools" / "setup" / "deps.lock.json").read_text(encoding="utf-8"))
    by = {s["name"]: s for s in lock["sources"]}
    cache = install / "build" / "cache"
    nx = by["nxrecomp"]
    dest = repo / nx["dest"]
    if S.have_nxrecomp(dest):
        r.log("  nxrecomp already in place")
    else:
        # fetch_nxrecomp caches under <repo>/work; here the archive stays with the install instead.
        tgz = cache / nx["url"].rsplit("/", 1)[-1]
        if not download(r, nx["url"], nx["sha256"], tgz):
            return r.end_step("sources", started, False, "the recompiler could not be fetched")
        if not r.dry:
            with tarfile.open(tgz, "r:gz") as tf:
                names = tf.getnames()
                top = names[0].split("/")[0] if names else ""
                strip = 1 if top and all(n == top or n.startswith(top + "/") for n in names) else 0
                for m in tf.getmembers():
                    parts = m.name.split("/")[strip:]
                    rel = "/".join(p for p in parts if p)
                    if not rel or ".." in parts:
                        continue
                    out = dest / rel
                    if m.isdir():
                        out.mkdir(parents=True, exist_ok=True)
                    elif m.isfile():
                        out.parent.mkdir(parents=True, exist_ok=True)
                        with tf.extractfile(m) as src, open(out, "wb") as f:
                            shutil.copyfileobj(src, f)
    if not stage_ryubing(r, repo, by["ryubing"], cache):
        return r.end_step("sources", started, False, "the Ryujinx sources could not be fetched")
    if not stage_astcenc(r, repo, by["astc-encoder"], cache):
        return r.end_step("sources", started, False, "the ASTC decoder's sources could not be fetched")
    if not r.dry and not ensure_venv(r, install):
        return r.end_step("sources", started, False, "the Python packages could not be installed")
    return r.end_step("sources", started, True)


def step_link_linux(r, repo, install, jobs):
    started = r.step("link")
    src = repo / "xc2" / "release" / "linux"
    build = install / "build" / "native"
    lift = install / "build" / "lift"
    cfg = ["cmake", "-S", src, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
           "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++", "-DXC2_LIFT_DIR=%s" % lift,
           "-DNXRT_ASTC2BC7=ON"]
    if r.run(cfg, cwd=repo, on_line=S.build_progress(r, "configure")) != 0:
        return r.end_step("link", started, False, "cmake could not configure the game build; see the log")
    cmd = ["cmake", "--build", build, "--target", "xc2_boot"]
    if jobs > 0:
        cmd += ["-j", str(jobs)]
    if r.run(cmd, cwd=repo, on_line=S.build_progress(r, "compile")) != 0:
        return r.end_step("link", started, False, "the game build failed; see the log")
    exe = build / "xc2_boot"
    if not r.dry:
        if not exe.is_file():
            return r.end_step("link", started, False, "the build produced no xc2_boot")
        tmp = install / "xc2_boot.new"
        shutil.copy2(exe, tmp)
        os.replace(tmp, install / "xc2_boot")
    S.finalize_m3_state(r, install)
    return r.end_step("link", started, True)


def bundled(repo):
    """The AppImage's payload carries its own compiler, Python, shader translator and a prebuilt runtime: nothing is installed."""
    return ((repo / "tools" / "zig" / "zig").is_file() and (repo / "runtime" / "libxc2_rt.so").is_file()
            and (repo / "tools" / "python" / "bin" / "python3").is_file())


LIFT_FLAGS = ["-std=c++20", "-O1", "-w", "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing", "-ffp-contract=off",
              "-fno-math-errno", "-fno-threadsafe-statics", "-mcx16", "-msse4.2", "-mpopcnt", "-mavx", "-mfma", "-fPIC",
              "-DNX_INLINE_INDIRECT=1"]
ZIG_TARGET = "x86_64-linux-gnu.2.17"   # the exe asks little of glibc; libxc2_rt.so carries what needs more


def step_doctor_bundled(r, repo):
    started = r.step("doctor")
    miss = [str(p.relative_to(repo)) for p in (repo / "tools" / "zig" / "zig", repo / "runtime" / "libxc2_rt.so",
                                               repo / "tools" / "python" / "bin" / "python3", repo / "spirv_harness" / S.HARNESS_NAME)
            if not p.is_file()]
    for p in miss:
        r.log("  missing %s" % p)
    if miss:
        return r.end_step("doctor", started, False, "this AppImage is incomplete: " + ", ".join(miss))
    r.log("  compiler, Python, shader translator and runtime are inside the AppImage")
    return r.end_step("doctor", started, True, "nothing to install")


def step_link_bundled(r, repo, install, jobs):
    """Compile the lifted modules and the stub with the bundled zig, link against the prebuilt libxc2_rt.so (Windows does the same)."""
    started = r.step("link")
    from concurrent.futures import ThreadPoolExecutor
    zig = repo / "tools" / "zig" / "zig"
    rt = repo / "runtime"
    lift = install / "build" / "lift"
    obj = install / "build" / "obj-zig"
    cache = install / "build" / "zig-cache"
    stamp = (rt / "XC2_BUILD_STAMP").read_text(encoding="utf-8").strip() if (rt / "XC2_BUILD_STAMP").is_file() else "unknown"
    inc = repo / "third_party" / "nxrecomp" / "recomp" / "include"
    flags = LIFT_FLAGS + ["-I", str(inc)]
    flags_id = hashlib.sha256((" ".join(flags) + ZIG_TARGET + str(zig.stat().st_size)).encode()).hexdigest()[:16]
    env = {"ZIG_GLOBAL_CACHE_DIR": str(cache), "ZIG_LOCAL_CACHE_DIR": str(cache)}
    srcs = sorted(lift.glob("*/*.cpp"))
    if not srcs:
        return r.end_step("link", started, False, "nothing was lifted")
    if r.dry:
        return r.end_step("link", started, True)
    obj.mkdir(parents=True, exist_ok=True)
    flag_file = obj / ".flags"
    if not flag_file.is_file() or flag_file.read_text().strip() != flags_id:
        for o in obj.rglob("*.o"):
            o.unlink()
        flag_file.write_text(flags_id)
    todo = []
    objs = []
    for src in srcs:
        o = obj / src.parent.name / (src.stem + ".o")
        o.parent.mkdir(parents=True, exist_ok=True)
        objs.append(o)
        if not o.is_file() or o.stat().st_mtime < src.stat().st_mtime:
            todo.append((src, o))
    stub_o = obj / "stub.o"
    stub_src = repo / "xc2" / "src" / "xc2_stub.cpp"
    base = [str(zig), "c++", "-target", ZIG_TARGET]
    full_env = os.environ.copy()
    full_env.update(env)
    done = [0]
    errors = []

    def compile_one(job):
        src, o, extra = job
        tmp = o.with_suffix(".o.tmp")
        p = S.subprocess.run(base + flags + extra + ["-c", str(src), "-o", str(tmp)], capture_output=True, text=True, env=full_env)
        if p.returncode != 0:
            errors.append("%s: %s" % (src.name, (p.stderr or "")[:600]))
            return
        os.replace(tmp, o)
        done[0] += 1
        r.note_progress("compile %d/%d" % (done[0], len(todo) + 1), done[0] / float(len(todo) + 1))

    jobs_list = [(src, o, ["-I", str(src.parent)]) for src, o in todo]
    jobs_list.append((stub_src, stub_o, ["-I", str(repo / "xc2" / "src"), "-DXC2_MODULES_7=1", '-DXC2_BUILD_STAMP="%s"' % stamp]))
    n = jobs if jobs > 0 else max(2, (os.cpu_count() or 4) - 1)
    r.log("  compiling %d file(s) with the bundled zig (%d at a time)" % (len(jobs_list), n))
    with ThreadPoolExecutor(n) as ex:
        list(ex.map(compile_one, jobs_list))
    if errors:
        for e in errors[:5]:
            r.log("  " + e)
        return r.end_step("link", started, False, "the game code did not compile; see the log")
    # the runtime libraries sit beside the exe (RUNPATH $ORIGIN), as the DLLs do on Windows
    for lib in sorted(rt.glob("*.so*")):
        dst = install / lib.name
        tmp = install / (lib.name + ".new")
        shutil.copy2(lib, tmp)
        os.replace(tmp, dst)
    exe = install / "xc2_boot"
    tmp = install / "xc2_boot.new"
    cmd = base + ["-o", str(tmp)] + [str(o) for o in objs] + [str(stub_o), "-L", str(install), "-lxc2_rt",
                                                              "-Wl,-rpath,$ORIGIN", "-Wl,--no-allow-shlib-undefined", "-s"]
    if r.run(cmd, cwd=install, env=env) != 0:
        return r.end_step("link", started, False, "linking the game failed; see the log")
    missing = unresolved_symbols(tmp)
    if missing:
        tmp.unlink(missing_ok=True)
        r.log("  the runtime (libxc2_rt.so) leaves %d symbol(s) undefined, first: %s" % (len(missing), ", ".join(missing[:5])))
        return r.end_step("link", started, False,
                          "the game runtime is incomplete (undefined: %s); the launcher's runtime is broken, update it" % missing[0])
    os.replace(tmp, exe)
    S.finalize_m3_state(r, install)
    return r.end_step("link", started, True)



def unresolved_symbols(path):
    """The symbols the dynamic loader cannot resolve for <path>: `ldd -r` relocates everything and names what is missing.

    The linker cannot be trusted with this. A runtime built without one of its sources links as a shared object with the
    function undefined, `--no-allow-shlib-undefined` did not object (0.5.1, bundled zig), Set up reported success and the
    game then stopped at its start with `symbol lookup error`. Empty when ldd is not there."""
    ldd = shutil.which("ldd")
    if not ldd:
        return []
    p = S.subprocess.run([ldd, "-r", str(path)], capture_output=True, text=True, timeout=120)
    return sorted(set(re.findall(r"undefined symbol: (\S+)", (p.stdout or "") + (p.stderr or ""))))


def publish_harness(r, repo, install):
    """dotnet publish of the SpirvHarness project for linux-x64 into <install>/build/harness."""
    out = install / "build" / "harness"
    exe = out / S.HARNESS_NAME
    proj = repo / "third_party" / "fefw-recomp" / "tools" / "shaders" / "harness" / "SpirvHarness.csproj"
    stamp = out / ".published"
    want = hashlib.sha256((str(S.sha256_of(proj)) + sys.platform).encode()).hexdigest() if proj.is_file() else ""
    if exe.is_file() and stamp.is_file() and stamp.read_text().strip() == want:
        r.log("  the shader translator is already published")
        return True
    if not proj.is_file():
        r.log("  missing %s" % proj)
        return False
    r.log("  publishing the shader translator (.NET)")
    env = {"DOTNET_CLI_TELEMETRY_OPTOUT": "1", "DOTNET_NOLOGO": "1"}
    rc = r.run(["dotnet", "publish", proj, "-c", "Release", "-r", "linux-x64", "--self-contained", "true",
                "-p:PublishSingleFile=false", "-o", out], cwd=proj.parent, env=env)
    if r.dry:
        return True
    if rc != 0 or not exe.is_file():
        return False
    if not r.dry:
        stamp.write_text(want, encoding="utf-8")
    return True


def step_shaders_linux(r, repo, install, py, jobs):
    started = r.step("shaders")
    if not publish_harness(r, repo, install):
        return r.end_step("shaders", started, False, "the shader translator could not be built; see the log")
    # step_shaders_package announces its own step again; the status page simply sees "shaders" continue.
    return S.step_shaders_package(r, repo, install, py, jobs)


def make_harness_bundle(repo, out):
    """Release tool, not part of Set up: stage the Ryujinx sources, publish the shader translator and move it to out."""
    install = Path(out).resolve().parent / (Path(out).name + "-work")
    install.mkdir(parents=True, exist_ok=True)
    r = S.Runner(install, False)
    S.HARNESS_NAME = "spirv_harness"
    S.HARNESS_DIR = install / "build" / "harness"
    lock = json.loads((repo / "tools" / "setup" / "deps.lock.json").read_text(encoding="utf-8"))
    spec = next(x for x in lock["sources"] if x["name"] == "ryubing")
    if not stage_ryubing(r, repo, spec, install / "build" / "cache") or not publish_harness(r, repo, install):
        return 1
    shutil.rmtree(out, ignore_errors=True)
    shutil.move(str(install / "build" / "harness"), str(out))
    shutil.rmtree(install, ignore_errors=True)
    return 0


def stage_astcenc_only(repo, cache):
    """Release tool, not part of Set up: the ASTC decoder's sources for a runtime built outside Set up (build-appimage.sh, CI)."""
    cache = Path(cache).resolve()
    cache.mkdir(parents=True, exist_ok=True)
    lock = json.loads((repo / "tools" / "setup" / "deps.lock.json").read_text(encoding="utf-8"))
    spec = next(x for x in lock["sources"] if x["name"] == "astc-encoder")
    return 0 if stage_astcenc(S.Runner(cache, False), repo, spec, cache) else 1


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--make-harness-bundle":
        return make_harness_bundle(Path(sys.argv[2]).resolve(), sys.argv[3])
    if len(sys.argv) == 4 and sys.argv[1] == "--stage-astcenc":
        return stage_astcenc_only(Path(sys.argv[2]).resolve(), sys.argv[3])
    ap = argparse.ArgumentParser(description="first run of the XC2 NS2 recompilation on Linux")
    ap.add_argument("--repo", required=True)
    ap.add_argument("--install", required=True)
    ap.add_argument("--package", action="store_true", help="accepted for the launcher; there is no Linux package")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--nup")
    g.add_argument("--dump")
    g.add_argument("--exefs")
    ap.add_argument("--romfs")
    ap.add_argument("--jobs", type=int, default=0)
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--skip", default="")
    a = ap.parse_args()

    repo = Path(a.repo).resolve()
    install = Path(a.install).resolve()
    nup = Path(a.nup).resolve() if a.nup else None
    dump = Path(a.dump).resolve() if a.dump else None
    exefs_in = Path(a.exefs).resolve() if a.exefs else None
    romfs_in = Path(a.romfs).resolve() if a.romfs else None
    if not a.dry_run:
        install.mkdir(parents=True, exist_ok=True)
    r = S.Runner(install, a.dry_run)
    skip = {s.strip() for s in a.skip.split(",") if s.strip()}
    r.log("repo    %s" % repo)
    r.log("install %s" % install)
    r.log("input   %s" % (nup or dump or exefs_in))
    r.log("mode    linux")

    S.EXE_NAME = "xc2_boot"
    S.HARNESS_NAME = "spirv_harness"
    # The lifter driver (step_lift_package) spawns the interpreter with no env of its own; the process env carries it.
    os.environ["PYTHONPATH"] = str(repo / "third_party" / "nxrecomp" / "recomp")
    if bundled(repo):
        # An AppImage: everything is in the payload, which is a read-only mount, and Set up only writes into the install folder.
        r.log("mode    bundled: compiler, Python and shader translator come with the AppImage")
        py = repo / "tools" / "python" / "bin" / "python3"
        S.PYTHON_EXE = py
        S.HARNESS_DIR = repo / "spirv_harness"
        os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
        os.environ["DOTNET_SYSTEM_GLOBALIZATION_INVARIANT"] = "1"   # no ICU needed on the player's machine
        os.environ["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
        steps = [
            ("doctor", lambda: step_doctor_bundled(r, repo)),
            ("sources", lambda: r.end_step("sources", r.step("sources"), True, "everything is in the AppImage")),
            ("ingest", lambda: S.step_ingest(r, repo, install, nup, dump, exefs_in, romfs_in)),
            ("lift", lambda: S.step_lift_package(r, repo, install, py, a.jobs)),
            ("link", lambda: step_link_bundled(r, repo, install, a.jobs)),
            ("shaders", lambda: S.step_shaders_package(r, repo, install, py, a.jobs)),
            ("done", lambda: S.step_done_package(r, repo, install)),
        ]
    else:
        S.HARNESS_DIR = install / "build" / "harness"
        py = venv_python(install)
        S.PYTHON_EXE = py
        steps = [
            ("doctor", lambda: step_doctor_linux(r)),
            ("sources", lambda: step_sources_linux(r, repo, install)),
            ("ingest", lambda: S.step_ingest(r, repo, install, nup, dump, exefs_in, romfs_in)),
            ("lift", lambda: S.step_lift_package(r, repo, install, py, a.jobs)),
            ("link", lambda: step_link_linux(r, repo, install, a.jobs)),
            ("shaders", lambda: step_shaders_linux(r, repo, install, py, a.jobs)),
            ("done", lambda: S.step_done_package(r, repo, install)),
        ]
    r.total_steps = len(steps)
    r.announce()
    for name, fn in steps:
        if name in skip:
            r.end_step(name, time.time(), True, "skipped")
            continue
        if not fn():
            r.write_status(state="error")
            r.log("stopped at %s" % name)
            return 1
    r.write_status(state="done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
