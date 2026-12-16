#!/usr/bin/env python3
"""Unit tests for XC2 PBR 6-point Spec validator and Vanilla Reference Kit exporter (no game dump required)."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

# NumPy and Pillow are bundled in the release (tools/build/python-lock.json) and installed by CI, but a bare
# dev/runner Python may not have them. Keep the rest of the tool test suite discoverable by skipping this module
# when they are absent instead of failing test discovery.
try:
    import numpy as np
    from PIL import Image
except ImportError as _exc:  # pragma: no cover - depends on the interpreter
    np = None
    Image = None
    _MISSING_DEPS = str(_exc)
else:
    _MISSING_DEPS = ""

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "pbr"))

if not _MISSING_DEPS:
    import dds_codec  # noqa: E402
    import pack_spec  # noqa: E402


@unittest.skipIf(_MISSING_DEPS, f"PBR test dependencies missing: {_MISSING_DEPS}")
class PbrPackSpecTests(unittest.TestCase):
    def _make_clean_pack(self, root: Path) -> Path:
        pack = root / "01_clean_pack"
        pack.mkdir(parents=True, exist_ok=True)
        (pack / "pack.json").write_text(
            json.dumps({"name": "Clean Test Pack", "version": "1.0.0", "author": "CI"}),
            encoding="utf-8",
        )
        # 256x256 Albedo (BC1_SRGB with full mips, mid-grey luma)
        alb = np.full((256, 256, 4), [140, 130, 120, 255], dtype=np.uint8)
        dds_codec.encode_rgba_to_dds(alb, pack / "1111222233334444_grass_col.dds", "bc1_srgb")
        # 256x256 Early-Z BC4 mask (half white, half black)
        msk = np.zeros((256, 256, 4), dtype=np.uint8)
        msk[:128, :, :] = 255
        dds_codec.encode_rgba_to_dds(msk, pack / "5555666677778888_grass_alp.dds", "bc4_unorm")
        # 256x256 BC5 normal (OpenGL +Y, flat tangent normal)
        nrm = np.full((256, 256, 4), [128, 128, 255, 255], dtype=np.uint8)
        dds_codec.encode_rgba_to_dds(nrm, pack / "9999aaaabbbbcccc_grass_nrm.dds", "bc5_unorm", is_normal=True)
        # 256x256 multi-channel _ALP cloud map (vanilla RGBA_DXT1, not RGTC1) -> BC1/BC7 UNORM must NOT warn BC4
        cld = np.full((256, 256, 4), [180, 160, 140, 255], dtype=np.uint8)
        dds_codec.encode_rgba_to_dds(cld, pack / "1234567890abcdef_MA00A_CLOUD_01_ALP.dds", "bc1_unorm")
        return pack

    def test_clean_pack_passes_all_six_checks(self):
        hdict = {
            "1111222233334444": {"name": "MA01A_GRASS_COL", "fmt": "BC1", "maps": ["ma01a"]},
            "5555666677778888": {"name": "MA01A_GRASS_ALP", "fmt": "RGTC1", "maps": ["ma01a"]},
            "9999aaaabbbbcccc": {"name": "MA01A_GRASS_NRM", "fmt": "RGTC2", "maps": ["ma01a"]},
            "1234567890abcdef": {"name": "MA00A_CLOUD_01_ALP", "fmt": "RGBA_DXT1", "maps": ["ma01a"]},
        }
        with tempfile.TemporaryDirectory(prefix="xc2_spec_ok_") as td:
            pack = self._make_clean_pack(Path(td))
            rep = pack_spec.validate_pack(pack, hash_dict=hdict)
            self.assertTrue(rep["ok"])
            self.assertEqual(rep["summary"]["fail"], 0)
            self.assertEqual(rep["summary"]["warn"], 0)
            self.assertEqual(rep["summary"]["pass"], 6)

    def test_catches_truncated_dds_missing_mips_bc5_rgb_mismatch_black_mask_and_missing_alp(self):
        hdict = {
            "aaaa111122223333": {"name": "MA01A_LEAF_COL", "fmt": "BC1", "maps": ["ma01a"]},
            "aaaa111122229999": {"name": "MA01A_LEAF_ALP", "fmt": "RGTC1", "maps": ["ma01a"]},
            "bbbb111122223333": {"name": "MA01A_ROCK_NRM", "fmt": "BC1", "maps": ["ma01a"]},
            "cccc111122223333": {"name": "MA01A_CUTOUT_ALP", "fmt": "RGTC1", "maps": ["ma01a"]},
        }
        with tempfile.TemporaryDirectory(prefix="xc2_spec_bad_") as td:
            pack = Path(td) / "bad_pack"
            pack.mkdir()
            (pack / "pack.json").write_text("{broken json", encoding="utf-8")

            # 1) Leaf COL without its paired LEAF_ALP -> Check 6 WARN
            alb = np.full((256, 256, 4), [120, 160, 90, 255], dtype=np.uint8)
            dds_codec.encode_rgba_to_dds(alb, pack / "aaaa111122223333_leaf_col.dds", "bc1_srgb")

            # 2) RGB vanilla normal (BC1) erroneously encoded as BC5_UNORM -> Check 4 FAIL
            nrm = np.full((256, 256, 4), [128, 128, 255, 255], dtype=np.uint8)
            dds_codec.encode_rgba_to_dds(nrm, pack / "bbbb111122223333_rock_nrm.dds", "bc5_unorm", is_normal=True)

            # 3) All-black BC4 cutout mask -> Check 5 FAIL
            blk = np.zeros((256, 256, 4), dtype=np.uint8)
            dds_codec.encode_rgba_to_dds(blk, pack / "cccc111122223333_cutout_alp.dds", "bc4_unorm")

            # 4) Single-mip 256x256 DDS with truncated payload -> Check 2 FAIL & Check 3 FAIL
            hdr = dds_codec.build_dx10_dds_header("bc1_srgb", 256, 256, 1)
            (pack / "dddd111122223333_trunc.dds").write_bytes(hdr + b"\x00" * 64)

            rep = pack_spec.validate_pack(pack, hash_dict=hdict)
            by_id = {c["id"]: c["status"] for c in rep["checks"]}
            self.assertEqual(by_id["naming_manifest"], "fail")
            self.assertEqual(by_id["dds_integrity"], "fail")
            self.assertEqual(by_id["dimensions_mipmaps"], "fail")
            self.assertEqual(by_id["format_colorspace"], "fail")
            self.assertEqual(by_id["channel_semantics"], "fail")
            self.assertEqual(by_id["dict_pairing"], "warn")

    def test_export_reference_kit_from_tex_export_fallback(self):
        with tempfile.TemporaryDirectory(prefix="xc2_refkit_") as td:
            base = Path(td)
            exp_dir = base / "tex_export"
            exp_dir.mkdir()
            img = np.full((64, 64, 4), [90, 140, 200, 255], dtype=np.uint8)
            Image.fromarray(img, "RGBA").save(exp_dir / "deadbeef00112233_orig.png")

            out_dir = base / "kit_out"
            hdict = {
                "deadbeef00112233": {
                    "name": "MA07A_ROCK_COL",
                    "fmt": "BC1",
                    "maps": ["ma07a"],
                }
            }
            res = pack_spec.export_reference_kit(
                [{"hash": "deadbeef00112233", "slot": "s0"}],
                out_dir,
                ard_extractor=None,
                hash_dict=hdict,
                export_dir=exp_dir,
                kit_title="Uraya Rock",
                map_res="ma07a",
            )
            self.assertTrue(res["ok"])
            self.assertEqual(res["exported_count"], 1)
            self.assertTrue((out_dir / "manifest.json").exists())
            self.assertTrue((out_dir / "README.txt").exists())
            self.assertTrue((out_dir / "pack_template" / "pack.json").exists())
            manifest = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["textures"][0]["target_override_dds"], "deadbeef00112233_MA07A_ROCK_COL.dds")
            self.assertTrue((out_dir / manifest["textures"][0]["reference_png"]).exists())


if __name__ == "__main__":
    unittest.main()
