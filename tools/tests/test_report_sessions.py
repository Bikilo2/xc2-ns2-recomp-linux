"""Exercise report creation without launching a game."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import report


class Reports(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.enterContext(patch.object(report, "ROOT", tmp.name))
        self.enterContext(patch.dict(os.environ))
        os.environ.pop("XC2_REPORT_INPUTS", None)
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        (self.root / report.EXE_NAME).touch()
        self.reports = self.root / "work/reports"
        self.reports.mkdir(parents=True)
        (self.reports / "frame-times.csv").write_text("stale")
        (self.root / "xc2_boot_crash.txt").write_text("unrelated")
        (self.root / "launch.env").write_text("NXRT_XC2_FPS=60\nNXRT_LOG=stale")
        self.calls = []

    def intercept(self, argv, cwd, env):
        self.assertEqual(cwd, str(self.root))
        self.assertEqual(argv[argv.index("--log")+1], env["NXRT_LOG"])
        self.assertEqual(argv[argv.index("--link")+1], "host")
        Path(env["NXRT_LOG"]).write_text("fresh")
        self.calls.append((Path(argv[argv.index("--exefs")+1]), env))
        return Mock(poll=lambda: 0)

    def collect(self, *args):
        before = set(self.reports.glob("*.zip"))
        with patch.object(sys, "argv", ["report.py", *args]), patch.object(report.subprocess, "Popen", self.intercept):
            report.main()
        archive, = set(self.reports.glob("*.zip")) - before
        with zipfile.ZipFile(archive) as z:
            self.assertNotIn("xc2_boot_crash.txt", z.namelist())
            return {name: z.read(name) for name in z.namelist()}

    def test_cli(self):
        patched = self.root / "build/exefs-patched"
        patched.mkdir(parents=True)
        (patched / "main").touch()
        self.assertEqual(report.standalone_inputs()[0], str(self.root / "exefs"))
        (patched / "m3_state.json").touch()
        for fps, rate, hz in [(0,0,30), (30,0,30), (60,60,60), (90,90,90), (120,120,120), (240,240,240), (241,60,60)]:
            (self.root / "nxrt.ini").write_text(f'[XC2]\nfps = {fps} ; hi\n[system]\nlanguage="ja"')
            files = self.collect("--no-validation")
            self.assertEqual(files["run.log"], b"fresh")
            self.assertNotIn("frame-times.csv", files)
            exefs, env = self.calls[-1]
            self.assertEqual(exefs, patched)
            self.assertEqual(env["NXRT_SYSTEM_LANGUAGE"], "ja")
            self.assertEqual((env["NXRT_XC2_FPS"], env["NXRT_NVN_PRESENT_INTERVAL_HZ"]), (str(rate), str(hz)))
        self.assertEqual(len({env["NXRT_NVN_FRAME_CSV"] for _, env in self.calls}), len(self.calls))

    def test_launcher(self):
        os.environ["XC2_REPORT_INPUTS"] = json.dumps(["chosen", {"NXRT_XC2_FPS":"90", "NXRT_NVN_PRESENT_INTERVAL_HZ":"90"}])
        original = self.intercept

        def with_csv(argv, cwd, env):
            Path(env["NXRT_NVN_FRAME_CSV"]).write_bytes(b"current\n")
            return original(argv, cwd, env)

        self.intercept = with_csv
        self.assertEqual(self.collect()["frame-times.csv"], b"current\n")
        self.assertEqual(self.calls[0][0], Path("chosen"))
        self.assertNotIn("XC2_REPORT_INPUTS", self.calls[0][1])

    def test_install_folder_of_the_launcher(self):
        with patch.dict(os.environ, {"XC2_INSTALL_DIR": str(self.root)}):
            self.assertEqual(report.resolve_install_root("/mount/repo/tools/report.py"), str(self.root))
        with patch.dict(os.environ, {"XC2_INSTALL_DIR": ""}):
            self.assertEqual(report.resolve_install_root(str(self.root / "tools" / "report.py")), str(self.root))

    def test_interrupted_frame_csv(self):
        path = self.root / "this-run.csv"
        rows = b"present,start_ms,end_ms,wait_ms,game_fps\r\n1,1.000,2.000,0.000,60.00\r\n"
        path.write_bytes(rows + b"2,3.000,4.000,0.00")
        self.assertIn("unfinished", report.finish_frame_csv(path))
        self.assertEqual(path.read_bytes(), rows)
        self.assertEqual(report.finish_frame_csv(path), "")
        path.write_bytes(b"")
        self.assertTrue(report.finish_frame_csv(path))
        self.assertFalse(path.exists())

    def test_movie_startup(self):
        log = self.root / "movie.log"
        request = self.root / "dump_threads.123"
        watch = report.MovieStartup()
        log.write_bytes(b"[ 68.609 I t1] vcodec: decoder 1 started\n[ 80.100 I t2] hitch: 60 fps")
        watch.poll(log, request)
        self.assertFalse(request.exists())
        with log.open("ab") as f:
            f.write(b"\n")
        watch.poll(log, request)
        self.assertTrue(request.exists())
        request.unlink()
        for sec in (81, 86, 100):
            with log.open("ab") as f:
                f.write(("[ %d.000 I t2] hitch: 60 fps\n" % sec).encode())
            watch.poll(log, request)
            self.assertEqual(request.exists(), sec == 86)
            request.unlink(missing_ok=True)

    def test_movie_requests_only_own_pid(self):
        os.environ["XC2_REPORT_INPUTS"] = json.dumps(["chosen", {"NXRT_XC2_FPS":"60", "NXRT_NVN_PRESENT_INTERVAL_HZ":"60"}])
        request = self.root / "dump_threads.123"
        unrelated = self.root / "dump_threads.456"
        unrelated.write_bytes(b"keep")
        def launch(argv, cwd, env):
            Path(env["NXRT_LOG"]).write_text("[ 68.610 I t1] vcodec: decoder 1 started\n[ 90.1 I t2] hitch: 60 fps\n")
            proc = Mock(pid=123)
            proc.poll.side_effect = [None, 0, 0]
            return proc
        self.intercept = launch
        with patch.object(report.time, "sleep", side_effect=lambda _: self.assertTrue(request.exists())):
            files = self.collect()
        self.assertIn(b"No first input logged", files["environment.txt"])
        self.assertFalse(request.exists())
        self.assertEqual(unrelated.read_bytes(), b"keep")

    def test_movie_no_false_alarm(self):
        for event in ("first input", "stopped", "finalized", ": submit 400 bytes"):
            watch = report.MovieStartup()
            watch.feed("[ 1.2 I t1] vcodec: decoder 1 started")
            watch.feed("[ 1.3 I t1] vcodec: decoder 1" + ("" if event.startswith(":") else " ") + event)
            watch.feed("[ 55.0 I t2] hitch: 60 fps")
            self.assertFalse(watch.overdue())

    def test_validation_status(self):
        log = self.root / "validation.log"
        for text, status in [
            ("gfx: device ready: GPU, validation on, headless", b"validation active."),
            ("gfx: device ready: GPU, validation off, window", b"validation inactive."),
            ("VK_LAYER_KHRONOS_validation is not installed\ngfx: device ready: GPU, validation off, window",
             b"requested but layer missing"),
            ("NXRT_GFX_VALIDATION=1", b"validation status unknown"),
        ]:
            with self.subTest(status=status):
                log.write_text(text, encoding="utf-8")
                files = self.collect("--from-log", str(log))
                for name in ("README.txt", "vuids.txt"):
                    self.assertIn(status, files[name])

    def test_historical(self):
        old = self.root / "old.log"
        old.write_bytes(b"old")
        (self.root / "nxrt.ini").write_text("unrelated")
        files = self.collect("--from-log", str(old))
        self.assertEqual(files["run.log"], b"old")
        self.assertNotIn(b"unrelated", files["environment.txt"])
        self.assertNotIn("frame-times.csv", files)
        self.assertFalse(self.calls)
        with self.assertRaises(SystemExit):
            self.collect("--from-log", str(self.root / "missing.log"))
