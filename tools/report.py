#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
r"""Run the game once with every diagnostic on and pack what it said into one zip.

    app\tools\python\python.exe app\tools\report.py                  run, window, diagnostics on
    app\tools\python\python.exe app\tools\report.py --headless --seconds 30
    app\tools\python\python.exe app\tools\report.py --from-log work\logs\play-....log
    XC2_INSTALL_DIR=<run folder> python3 tools/report.py              Linux: the folder with xc2_boot and nxrt.ini

A bug report about rendering is worth nothing as prose: the facts that decide a diagnosis are the validation
layer's VUIDs, the capability lines the driver reports, whether the device was lost, and the frame times. This
runs the game with all of them on and writes work\reports\report-<stamp>.zip, which can be attached to an issue
as-is. It never kills a game you started yourself; with --seconds it stops the one it started.

Pure standard library, so the Python that ships in the package runs it. No PowerShell, no .NET.
"""
import argparse
import ctypes
import datetime
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
import time
import zipfile

def resolve_install_root(script_path):
    """Resolve the install/repo root from report.py's location.

    Supports both the #92 phase-2 split package layout (<install>\\app\\tools\\report.py -> <install>)
    and the legacy flat / repo checkout layout (<install>\\tools\\report.py -> <install>). XC2_INSTALL_DIR names a run
    folder that is somewhere else: the launcher sets it on Linux, where the script is inside the read-only AppImage.
    """
    if os.environ.get("XC2_INSTALL_DIR"):
        return os.path.abspath(os.environ["XC2_INSTALL_DIR"])
    parent = os.path.dirname(os.path.dirname(os.path.abspath(script_path)))
    if os.path.basename(parent).lower() == "app" and not os.path.isfile(os.path.join(parent, "xc2_boot.exe")):
        outer = os.path.dirname(parent)
        if os.path.isdir(outer):
            return outer
    return parent


ROOT = resolve_install_root(__file__)
EXE_NAME, RUNTIME_NAME = ("xc2_boot.exe", "xc2_rt.dll") if sys.platform == "win32" else ("xc2_boot", "libxc2_rt.so")

VUID_RE = re.compile(r"(VUID-[A-Za-z0-9_-]+|Undefined-Value-[A-Za-z]+)")


def read_env(path):
    env = {}
    if os.path.isfile(path):
        for line in Path(path).read_text(encoding="utf-8", errors="ignore").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            env[k.strip()] = v.strip()
    return env


def standalone_inputs():
    """CLI fallback when the launcher has not supplied resolved Play inputs."""
    root = Path(ROOT)
    env = read_env(root / "launch.env")
    ini = root / "nxrt.ini"
    values = {}
    group = ""
    if ini.is_file():
        for line in ini.read_text(encoding="utf-8-sig", errors="ignore").splitlines():
            line = line.strip()
            if line.startswith("[") and "]" in line:
                group = line[1:line.index("]")].strip().lower()
            elif "=" in line and not line.startswith(("#", ";")):
                key, value = line.split("=", 1)
                value = value.strip()
                if value.startswith('"') and '"' in value[1:]:
                    value = value.split('"', 2)[1]
                else:
                    value = re.split(r"\s+[;#]", value, 1)[0]
                values.setdefault((group, key.strip().lower()), value.strip())
    lang = values.get(("system", "language"))
    if lang:
        env["NXRT_SYSTEM_LANGUAGE"] = lang
    fps = values.get(("xc2", "fps"), "")
    if fps in ("0", "30"):
        rate, hz = "0", "30"
    else:
        n = int(fps) if re.fullmatch(r"\+?[0-9]{1,10}", fps) else 60
        rate = hz = str(n if 31 <= n <= 240 else 60)
    env.update(NXRT_XC2_FPS=rate, NXRT_NVN_PRESENT_INTERVAL_HZ=hz,
               NXRT_INI=str(ini), NXRT_LAUNCHER_DIR=str(root),
               NXRT_FS_ROMFS=str(root / "game/romfs-301"), NXRT_FS_SAVE_DIR=str(root / "save"),
               NXRT_NVN_SHADER_CACHE=str(root / "shader_cache/spirv"),
               NXRT_NVN_DUMP_MISSING=str(root / "work/missing"))
    if (root / "game/dlc-301").is_dir():
        env["NXRT_AOC_DIR"] = str(root / "game/dlc-301")
    patched = root / "build/exefs-patched"
    use_patch = all((patched / name).is_file() for name in ("main", "m3_state.json"))
    return str(patched if use_patch else root / "exefs"), env


def signature(path):
    try:
        st = path.stat()
        return st.st_mtime_ns, st.st_size, st.st_ino
    except OSError:
        return None


def finish_frame_csv(path):
    """A timed stop can interrupt a buffered write mid-row. Only touch this run's CSV."""
    if not path.is_file():
        return ""
    with path.open("r+b") as stream:
        size = stream.seek(0, os.SEEK_END)
        if size:
            stream.seek(max(0, size - 1024))
            tail = stream.read()
            if tail.endswith(b"\n"):
                return ""
            # The runtime writes five bounded numeric fields followed by a newline.
            # A complete row is much shorter than this window.
            end = tail.rfind(b"\n")
            if end >= 0:
                stream.truncate(size - len(tail) + end + 1)
                return "Timing CSV: omitted an unfinished final line after the run stopped."
    path.unlink()
    return "Timing CSV: no complete lines recorded."


class MovieStartup:
    """Watch the first input separately from frame progress. A loading screen still presents."""
    event = re.compile(r"vcodec: decoder (\d+)( started| first input|: submit | stopped| finalized)")
    timestamp = re.compile(r"^\[\s*(\d+(?:\.\d+)?) ")

    def __init__(self):
        self.offset = 0
        self.pending = {}
        self.finished = set()
        self.seconds = 0.0
        self.requests = 0
        self.last_request = -10.0
        self.created = None

    def feed(self, line):
        stamp = self.timestamp.match(line)
        if not stamp:
            return
        self.seconds = float(stamp[1])
        match = self.event.search(line)
        if not match:
            return
        dec, action = match.groups()
        if action == " started":
            if dec not in self.finished:
                self.pending.setdefault(dec, self.seconds)
        else:
            self.pending.pop(dec, None)
            if action != " stopped":
                self.finished.add(dec)

    def overdue(self):
        return [dec for dec, start in self.pending.items() if self.seconds - start >= 8]

    def poll(self, log, request):
        # Consume only complete records. Use the game clock so buffered output cannot
        # turn a slow log flush into a false timeout. Never target a different PID.
        try:
            with open(log, "rb") as f:
                f.seek(self.offset)
                for raw in f:
                    if not raw.endswith(b"\n"):
                        break
                    self.offset += len(raw)
                    self.feed(raw.decode("utf-8", errors="replace"))
            if self.requests < 2 and self.seconds - self.last_request >= 5 and self.overdue():
                self.requests += 1
                self.last_request = self.seconds
                request.touch(exist_ok=False)
                self.created = signature(request)
                print("movie input delayed, requested thread dump for decoder", *self.overdue())
        except OSError:
            pass  # Missing/locked log or read-only installation: still package the run.


def run_game(args, out_dir):
    exe = args.exe or os.path.join(ROOT, EXE_NAME)
    if not os.path.isfile(exe):
        sys.exit("no game executable at %s (run Set up first)" % exe)
    log_dir = Path(ROOT) / "work/logs"
    log_dir.mkdir(parents=True, exist_ok=True)
    log = str(log_dir / (Path(out_dir).name + ".log"))
    csv = os.path.join(out_dir, "frame-times.csv")
    env = dict(os.environ)
    spec = env.pop("XC2_REPORT_INPUTS", None)
    exefs, inputs = json.loads(spec) if spec else standalone_inputs()
    env.update(inputs)
    env["NXRT_LOG"] = log
    if not args.no_validation:
        env["NXRT_GFX_VALIDATION"] = "1"
    env["NXRT_NVN_DS_DEBUG"] = "1"
    env["NXRT_NVN_FS_DEBUG"] = "1"
    env["NXRT_NVN_FRAME_CSV"] = csv
    dumps = {folder / name: signature(folder / name)
             for folder in (Path(ROOT), Path(exe).absolute().parent)
             for name in ("xc2_boot_freeze.txt", "xc2_boot_crash.txt", "xc2_boot_devicelost.txt")}
    started = time.time_ns()
    t0 = time.time()
    argv = [exe, "--exefs", exefs, "--link", "host", "--gfx", "headless" if args.headless else "window", "--log", log]
    print("running: %s" % " ".join(argv))
    print("close the game when you have seen enough; this packages the run afterwards.")
    p = subprocess.Popen(argv, cwd=ROOT, env=env)
    # A frozen game never exits, and a report is worth most exactly then: stop when the log has not grown for --stall
    # seconds (a frozen render thread writes nothing), or after --seconds when one is given.
    stall = max(10, args.stall)
    last_size, last_change = -1, time.time()
    movie = MovieStartup()
    request = Path(exe).absolute().parent / ("dump_threads.%s" % p.pid)
    try:
        while p.poll() is None:
            if args.seconds and time.time() - t0 >= args.seconds:
                print("stopping after %d s" % args.seconds)
                break
            try:
                size = os.path.getsize(log)
            except OSError:
                size = -1
            if size > movie.offset:
                movie.poll(log, request)
            if size != last_size:
                last_size, last_change = size, time.time()
            elif time.time() - last_change >= stall:
                print("the log has not grown for %d s: the game looks frozen, stopping it (the report keeps what it wrote)" % stall)
                break
            time.sleep(1.0)
    except KeyboardInterrupt:
        print("interrupted: packaging what the run wrote")
    if p.poll() is None:
        p.terminate()
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
    if movie.created and signature(request) == movie.created:
        try:
            request.unlink()
        except OSError:
            pass
    ended = time.time_ns()
    for path, previous in dumps.items():
        now = signature(path)
        if now and now != previous and started <= now[0] <= ended:
            (Path(out_dir) / path.name).write_bytes(path.read_bytes())
    return log, ["ExeFS      " + exefs, "fps / Hz   %s / %s" % (env["NXRT_XC2_FPS"], env["NXRT_NVN_PRESENT_INTERVAL_HZ"])]


def section(out_dir, name, lines):
    path = os.path.join(out_dir, name)
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n" if lines else "(nothing in this run)\n")
    return path


def collect_flags(lines):
    """5-second triage flags: highlight non-default / external conditions at the top of environment.txt."""
    flags = []
    # 1. CPU affinity check on Windows (catches manual core pinning like #82)
    if sys.platform == "win32":
        try:
            proc_mask = ctypes.c_size_t()
            sys_mask = ctypes.c_size_t()
            h = ctypes.windll.kernel32.GetCurrentProcess()
            if ctypes.windll.kernel32.GetProcessAffinityMask(h, ctypes.byref(proc_mask), ctypes.byref(sys_mask)):
                allowed = bin(proc_mask.value).count("1")
                total = bin(sys_mask.value).count("1")
                if total > 0 and allowed < total:
                    flags.append("FLAG: CPU affinity restricted (%d/%d logical cores)" % (allowed, total))
        except Exception:
            pass
    # 2. Runtime vs link/prefill stamp check (catches mixed builds after upgrade)
    rt_dll = ""
    for cand in (
        os.path.join(ROOT, RUNTIME_NAME),
        os.path.join(ROOT, "app", "runtime", RUNTIME_NAME),
        os.path.join(ROOT, "runtime", RUNTIME_NAME),
    ):
        if os.path.isfile(cand):
            rt_dll = cand
            break
    if rt_dll:
        try:
            st = os.stat(rt_dll)
            cur = {"size": st.st_size, "mtime": int(st.st_mtime)}
            for label, rel in (("link-stamp", "link-stamp.json"), ("prefill-stamp", "prefill-stamp.json")):
                sp = os.path.join(ROOT, "build", rel)
                if os.path.isfile(sp):
                    got = json.loads(open(sp, encoding="utf-8").read())
                    if got.get("size") != cur["size"] or got.get("mtime") != cur["mtime"]:
                        flags.append("FLAG: %s mismatch vs %s (mixed build?)" % (label, RUNTIME_NAME))
        except Exception:
            pass
    # 3. Mods / ExeFS patches present
    mods_dir = os.path.join(ROOT, "mods")
    if os.path.isdir(mods_dir):
        mods = sorted(d for d in os.listdir(mods_dir)
                      if not d.startswith(".") and os.path.isdir(os.path.join(mods_dir, d)))
        if mods:
            flags.append("FLAG: %d mod folder(s) present: %s" % (len(mods), ", ".join(mods[:8])))
    # 4. Vulkan validation actually active (impacts performance measurements)
    if any("validation on," in l for l in lines):
        flags.append("FLAG: Vulkan validation layer was ACTIVE in this run (perf numbers are lower than normal)")
    return flags


def main():
    ap = argparse.ArgumentParser(description="Collect one diagnostics report into a zip.")
    ap.add_argument("--headless", action="store_true", help="no window")
    ap.add_argument("--seconds", type=int, default=0, help="stop the game this many seconds after it starts")
    ap.add_argument("--stall", type=int, default=60, help="stop when the log has not grown for this many seconds (a frozen game)")
    ap.add_argument("--from-log", default="", help="package this log instead of running the game")
    ap.add_argument("--exe", default="", help="the game executable (default: xc2_boot in the install folder)")
    ap.add_argument("--no-validation", action="store_true", help="do not force NXRT_GFX_VALIDATION=1 (better for perf captures)")
    ap.add_argument("--no-zip", action="store_true")
    args = ap.parse_args()

    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    reports = Path(ROOT) / "work/reports"
    reports.mkdir(parents=True, exist_ok=True)
    out_dir = tempfile.mkdtemp(prefix="report-%s-" % stamp, dir=reports)
    if args.from_log:
        log = args.from_log
        env_lines = ["Historical log only. Original settings and environment unknown."]
    else:
        log, env_lines = run_game(args, out_dir)
        note = finish_frame_csv(Path(out_dir) / "frame-times.csv")
        if note:
            env_lines.append(note)
    if not os.path.isfile(log):
        sys.exit("no log at %s; refusing to substitute another session" % log)
    with open(log, encoding="utf-8", errors="ignore") as f:
        lines = [l.rstrip("\n") for l in f]
    ready = next((line for line in reversed(lines) if "gfx: device ready:" in line), "")
    validation = "Vulkan validation status unknown (no confirmed device status)."
    if "validation on," in ready:
        validation = "Vulkan validation active."
    elif any("VK_LAYER_KHRONOS_validation is not installed" in l for l in lines):
        validation = "Vulkan validation inactive (requested but layer missing). An empty list is inconclusive."
        print("note: the log reports a missing Vulkan validation layer -")
        print("      nothing in this run checked the API usage. The rest of the report is still useful.")

    elif "validation off," in ready:
        validation = "Vulkan validation inactive. An empty list is inconclusive."

    # 1. the validation layer, which is the whole point
    vuids = [l for l in lines if "VUID-" in l or "Undefined-Value-" in l]
    counts = {}
    for l in vuids:
        m = VUID_RE.search(l)
        if m:
            counts[m.group(1)] = counts.get(m.group(1), 0) + 1
    summary = ["count  id"] + ["%-6d %s" % (n, k) for k, n in sorted(counts.items(), key=lambda kv: -kv[1])]
    section(out_dir, "vuids.txt",
            [validation, ""] + summary + ["", "--- first 20 full messages ---"] + vuids[:20])

    # 2. what the driver says it can do
    section(out_dir, "features.txt",
            [l for l in lines if "gfx: features:" in l or "gfx: device ready:" in l or "gfx: swapchain" in l])

    # 3. did the device go away
    section(out_dir, "device-lost.txt",
            [l for l in lines if re.search(r"device lost|DEVICE_LOST|svcBreak|HOST EXCEPTION|vkQueueSubmit2 failed|vkWaitForFences", l)])

    movie = MovieStartup()
    for line in lines:
        movie.feed(line)
    for dec in movie.overdue():
        env_lines.append("Movie decoder %s started at %.3fs. No first input logged through %.3fs."
                         % (dec, movie.pending[dec], movie.seconds))

    # 4. what was running
    if not args.from_log:
        flags = collect_flags(lines)
        if flags:
            env_lines.append("triage flags:")
            for fl in flags:
                env_lines.append("  " + fl)
        else:
            env_lines.append("triage flags: none")
        exe = args.exe or os.path.join(ROOT, EXE_NAME)
        if os.path.isfile(exe):
            st = os.stat(exe)
            env_lines.append("exe        %s  %.1f MB  %s" % (time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
                                                            st.st_size / 1048576.0, exe))
        for ini_name in ("nxrt.ini", "controls.ini"):
            ini = os.path.join(ROOT, ini_name)
            if os.path.isfile(ini):
                env_lines.append("%-10s %s" % (ini_name, ini))
                for l in Path(ini).read_text(encoding="utf-8", errors="ignore").splitlines():
                    if l.strip():
                        env_lines.append("  " + l.rstrip())
        env_lines.append("serial     %s" % os.path.join(ROOT, "shader_cache", "spirv"))
        if os.path.isdir(os.path.join(ROOT, "shader_cache", "spirv")):
            env_lines.append("  %d shader(s)" % len([f for f in os.listdir(os.path.join(ROOT, "shader_cache", "spirv")) if f.endswith(".spv")]))
        env_lines.append("python     %s" % sys.version.replace("\n", " "))
        env_lines.append("platform   %s" % sys.platform)
    section(out_dir, "environment.txt", env_lines)

    (Path(out_dir) / "run.log").write_bytes(Path(log).read_bytes())

    readme = """Rendering report, %s\n%s

run.log            the whole log of one run
vuids.txt          every VUID by count, then the first 20 in full
features.txt       the capability lines the driver reported
device-lost.txt    anything that says the device went away (empty is good)
environment.txt    live settings when available, omitted for historical logs
frame-times.csv    one line per presented frame (when generated)
xc2_boot_*.txt     freeze / crash / device-lost dumps from the run (when generated)

Attach the zip to the issue as-is. Nothing here is game data: it is the log, the settings and the timing.
""" % (stamp, validation)
    with open(os.path.join(out_dir, "README.txt"), "w", encoding="utf-8") as f:
        f.write(readme)

    if args.no_zip:
        print("report folder: %s" % out_dir)
        return
    zip_path = out_dir + ".zip"
    with zipfile.ZipFile(zip_path, "x", zipfile.ZIP_DEFLATED) as z:
        for name in os.listdir(out_dir):
            z.write(os.path.join(out_dir, name), name)
    print("report zip: %s" % zip_path)
    print("attach that file to the issue.")


if __name__ == "__main__":
    main()