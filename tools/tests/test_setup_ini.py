#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for the nxrt.ini setup leaves behind.

The launcher's Settings page creates the file when the player saves while Set up is still compiling. Setup then found a file and left it
alone, without the game's paths: the game looked for game/romfs and stopped before its first picture.
"""
import importlib.util
import pathlib
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]

# what launcher/src-tauri/src/settings.rs (baseline_game_ini and apply) writes, shortened
SAVED_DURING_SETUP = """; nxrt.ini: settings of the XC2 NS2 recomp runtime.

[am]
operation_mode = docked
resolution = 3840x2160

[gfx]
window_width = 3840

[dlss]
upscaler = fsr3
"""


def load_setup():
    spec = importlib.util.spec_from_file_location("xc2_setup", ROOT / "tools" / "setup" / "xc2_setup.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class SetupIniTests(unittest.TestCase):
    def setUp(self):
        self.setup = load_setup()
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.install = pathlib.Path(self._tmp.name)
        for folder in ("exefs", "romfs", "game/dlc-301"):
            (self.install / folder).mkdir(parents=True)
        self.ini = self.install / "nxrt.ini"

    def write_ini(self):
        made = self.setup.write_ini(self.install, ROOT)
        return made, self.setup._ini_keys(self.ini.read_text(encoding="utf-8").splitlines())

    def test_a_fresh_install_gets_the_template(self):
        made, keys = self.write_ini()
        self.assertIn("fs/romfs", made)
        self.assertEqual(keys[("fs", "romfs")], "romfs")
        self.assertEqual(keys[("dlss", "upscaler")], "taau")

    def test_settings_saved_during_setup_keep_their_values_and_get_the_paths(self):
        self.ini.write_text(SAVED_DURING_SETUP, encoding="utf-8")
        made, keys = self.write_ini()
        self.assertEqual(sorted(made), ["aoc/dir", "fs/exefs", "fs/mods", "fs/romfs", "fs/save_dir", "nvn/bc7_cache", "nvn/shader_cache"])
        self.assertEqual((keys[("fs", "romfs")], keys[("fs", "exefs")], keys[("aoc", "dir")]), ("romfs", "exefs", "game/dlc-301"))
        self.assertEqual((keys[("fs", "save_dir")], keys[("nvn", "shader_cache")]), ("save", "shader_cache/spirv"))
        self.assertTrue(self.ini.read_text(encoding="utf-8").startswith(SAVED_DURING_SETUP))
        # a second setup finds nothing to add
        before = self.ini.read_bytes()
        self.assertIsNone(self.write_ini()[0])
        self.assertEqual(self.ini.read_bytes(), before)

    def test_lines_that_are_there_stay(self):
        self.ini.write_text("[FS]\n; mine\nromfs = /games/xc2/romfs\nexefs =\n\n[aoc]\ndir =\n[nvn]\ndraw_ring = 1\n", encoding="utf-8")
        made, keys = self.write_ini()
        self.assertEqual(sorted(made), ["fs/mods", "nvn/bc7_cache", "nvn/shader_cache"])   # no save_dir: the saves of a file that worked stay found
        self.assertEqual((keys[("fs", "romfs")], keys[("fs", "exefs")], keys[("aoc", "dir")]), ("/games/xc2/romfs", "", ""))
        self.assertEqual(keys[("nvn", "draw_ring")], "1")
        text = self.ini.read_text(encoding="utf-8")
        self.assertEqual((text.lower().count("[fs]"), text.count("[nvn]"), text.count("; mine")), (1, 1, 1))


if __name__ == "__main__":
    unittest.main()
