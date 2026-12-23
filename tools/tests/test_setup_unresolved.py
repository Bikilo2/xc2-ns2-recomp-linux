#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for Set up's check that the bundled runtime resolves every symbol.

Release 0.5.1 shipped a libxc2_rt.so with one function missing. It linked, Set up reported success, and the game stopped at its
start with `symbol lookup error`. Set up now refuses such a runtime, and says why.
"""
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "setup"))
import xc2_setup_linux as L  # noqa: E402

CC = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC and shutil.which("ldd") and sys.platform.startswith("linux"), "needs a C compiler and ldd on Linux")
class UnresolvedSymbolTests(unittest.TestCase):
    def build(self, lib_source):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        d = pathlib.Path(tmp.name)
        (d / "lib.c").write_text(lib_source, encoding="utf-8")
        (d / "main.c").write_text("int fn(void); int main(void) { return fn(); }\n", encoding="utf-8")
        subprocess.run([CC, "-shared", "-fPIC", "-o", str(d / "libt.so"), str(d / "lib.c")], check=True)
        subprocess.run([CC, "-o", str(d / "exe"), str(d / "main.c"), "-L", str(d), "-lt", "-Wl,-rpath,$ORIGIN", "-Wl,--allow-shlib-undefined"], check=True)   # the bundled zig linker let this through
        return d / "exe"

    def test_a_complete_runtime_has_none(self):
        exe = self.build("int fn(void) { return 0; }\n")
        self.assertEqual(L.unresolved_symbols(exe), [])

    def test_a_missing_function_is_named(self):
        # the shared object calls a function nothing defines, as libxc2_rt.so did with xc2::freecam::draw_f1_ui
        exe = self.build("int missing_fn(void);\nint fn(void) { return missing_fn(); }\n")
        self.assertEqual(L.unresolved_symbols(exe), ["missing_fn"])


if __name__ == "__main__":
    unittest.main()
