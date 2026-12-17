#!/usr/bin/env python3
"""First run of the XC2 NS2 recompilation on Linux: the native counterpart of xc2_setup.py.

It reuses that engine as a library (the status file, the step protocol, the lifter driver, the shader chain, the ini),
so the launcher reads the same progress either way. What differs is the toolchain: clang + CMake + Ninja build the
native xc2_boot (xc2/release/linux), the recompiler runs under a private Python 3.12 venv, and the shader translator
is the .NET harness published for linux-x64. Nothing here touches the game dump: exefs and romfs are symlinked.

Steps (ids are the Windows ones, so the launcher's titles apply):
  doctor   the tools on PATH, with the install command for each one that is missing
  sources  the recompiler archive (sha256 checked), the Ryujinx sources, the Python 3.12 venv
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


def stage_ryubing(r, repo, spec, cache_dir):
    """Port of tools/shaders/scripts/setup_ryujinx.ps1: copy the three projects the translator needs."""
    dst = repo / "third_party" / "fefw-recomp" / "tools" / "shaders" / "third_party" / "ryubing"
    if (dst / "src" / "Ryujinx.Graphics.Shader").is_dir() and (dst / "Directory.Build.props").is_file():
        r.log("  Ryujinx sources already staged")
        return True
    tgz = cache_dir / "ryubing.tar.gz"
    if not download(r, spec["url"], spec["sha256"], tgz):
        return False
    if r.dry:
        return True
    want_dirs = ("src/Ryujinx.Common", "src/Spv.Generator", "src/Ryujinx.Graphics.Shader")
    want_files = ("Directory.Build.props", "Directory.Packages.props", "global.json", "nuget.config", "LICENSE.txt")
    r.log("  staging Ryujinx sources into the shader tool folder")
    with tarfile.open(tgz, "r:gz") as tf:
        for m in tf.getmembers():
            parts = m.name.split("/")[1:]
            rel = "/".join(p for p in parts if p)
            if not rel or ".." in parts:
                continue
            if not (rel in want_files or any(rel == d or rel.startswith(d + "/") for d in want_dirs)):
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
           "-DNXRT_ASTC2BC7=OFF"]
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


def main():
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
    r.log("mode    linux: clang + cmake build the native xc2_boot")

    S.EXE_NAME = "xc2_boot"
    S.HARNESS_NAME = "spirv_harness"
    S.HARNESS_DIR = install / "build" / "harness"
    py = venv_python(install)
    S.PYTHON_EXE = py
    # The lifter driver (step_lift_package) spawns the venv's python with no env of its own; the process env carries it.
    os.environ["PYTHONPATH"] = str(repo / "third_party" / "nxrecomp" / "recomp")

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
