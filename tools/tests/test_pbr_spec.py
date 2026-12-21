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
    import stylize_pbr  # noqa: E402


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

    def test_semantic_mat_bin_character_guard(self):
        import struct
        with tempfile.TemporaryDirectory(prefix="xc2_sem_guard_") as td:
            base = Path(td)
            pack = base / "01_char_risk_pack"
            pack.mkdir()
            (pack / "pack.json").write_text(json.dumps({"name": "Char Risk Pack"}), encoding="utf-8")
            alb = np.full((64, 64, 4), [140, 120, 110, 255], dtype=np.uint8)
            dds_codec.encode_rgba_to_dds(alb, pack / "1111222233334444_face_col.dds", "bc1_srgb")
            rock = np.full((64, 64, 4), [110, 115, 110, 255], dtype=np.uint8)
            dds_codec.encode_rgba_to_dds(rock, pack / "5555666677778888_rock_col.dds", "bc1_srgb")

            # Build minimal XCSM v1 semantic_mat.bin (sorted by hash)
            sem_bin = base / "semantic_mat.bin"
            hdr = struct.pack("<4sIII", b"XCSM", 1, 2, 0)
            e1 = struct.pack("<QBBH", 0x1111222233334444, 9, 235, 1)  # CharSkin + FLAG_CHAR_MODEL
            e2 = struct.pack("<QBBH", 0x5555666677778888, 1, 220, 0)  # StoneRock
            sem_bin.write_bytes(hdr + e1 + e2)

            rep = pack_spec.validate_pack(pack, semantic_path=sem_bin)
            self.assertTrue(rep["ok"])
            self.assertEqual(rep["summary"]["fail"], 0)
            self.assertEqual(rep["summary"]["char_risk_count"], 1)
            self.assertIn("CharSkin", rep["summary"]["semantic_tags"])
            self.assertIn("StoneRock", rep["summary"]["semantic_tags"])
            c6 = next(c for c in rep["checks"] if c["id"] == "dict_pairing")
            self.assertEqual(c6["status"], "warn")

    def test_stylize_pbr_borrow_skeleton_and_validate_6of6(self):
        with tempfile.TemporaryDirectory(prefix="xc2_stylize_") as td:
            base = Path(td)
            # Build synthetic vanilla albedo (warm mossy green gradient) & noisy photorealistic PBR rock
            y, x = np.mgrid[0:256, 0:256].astype(np.float32) / 255.0
            van_alb = np.stack([0.28 + 0.12 * x, 0.45 + 0.15 * y, 0.22 + 0.08 * x], axis=-1)
            rng = np.random.default_rng(42)
            pbr_alb = np.clip(0.55 + 0.15 * np.sin(x * 24.0) * np.cos(y * 24.0) + rng.normal(0, 0.06, (256, 256)), 0, 1)
            pbr_alb_rgb = np.stack([pbr_alb, pbr_alb * 0.95, pbr_alb * 0.9], axis=-1).astype(np.float32)

            out_alb = stylize_pbr.stylize_albedo(pbr_alb_rgb, van_alb, preset="rock")
            # Low-frequency mean color must stay close to vanilla mossy green (not shift to neutral grey!)
            self.assertAlmostEqual(float(out_alb[:, :, 1].mean()), float(van_alb[:, :, 1].mean()), delta=0.05)
            self.assertGreater(float(out_alb[:, :, 1].mean()), float(out_alb[:, :, 0].mean()) + 0.10)

            # Noisy DirectX normal -> denoised OpenGL +Y normal with strong +Z
            dx_nrm = np.full((256, 256, 3), [0.5, 0.5, 1.0], dtype=np.float32)
            dx_nrm[:, :, 0] = np.clip(0.5 + 0.25 * np.sin(x * 16.0) + rng.normal(0, 0.12, (256, 256)), 0, 1)
            dx_nrm[:, :, 1] = np.clip(0.5 + 0.25 * np.cos(y * 16.0) + rng.normal(0, 0.12, (256, 256)), 0, 1)
            out_nrm = stylize_pbr.stylize_normal(dx_nrm, flip_y=True, preset="rock")
            self.assertGreater(float(out_nrm[:, :, 2].mean()), 0.92)  # Strong +Z

            # End-to-end convert_material_set -> pack_spec.validate_pack 6/6 PASS
            import io
            def to_png_bytes(arr_f32: np.ndarray, mode: str) -> bytes:
                buf = io.BytesIO()
                u8 = np.clip(np.round(arr_f32 * 255.0), 0, 255).astype(np.uint8)
                Image.fromarray(u8, mode=mode).save(buf, format="PNG")
                return buf.getvalue()

            channels = {
                "color": ("Rock_Color.png", to_png_bytes(pbr_alb_rgb, "RGB")),
                "normal_dx": ("Rock_NormalDX.png", to_png_bytes(dx_nrm, "RGB")),
                "roughness": ("Rock_Roughness.png", to_png_bytes(np.full((256, 256), 0.7, dtype=np.float32), "L")),
                "ao": ("Rock_AO.png", to_png_bytes(np.full((256, 256), 0.85, dtype=np.float32), "L")),
            }
            out_pack = base / "01_stylized_rock"
            res = stylize_pbr.convert_material_set(
                channels,
                {
                    "albedo": "1111222233334444",
                    "normal": "9999aaaabbbbcccc",
                    "gloss": "aaaa1111bbbb2222",
                    "albedo_fmt": "bc1_srgb",
                    "normal_fmt": "bc5_unorm",
                    "gloss_fmt": "bc1_unorm",
                },
                out_pack,
                stem_base="gormott_rock",
                size=256,
                preset="rock",
                stylized=True,
                vanilla_albedo=van_alb,
            )
            self.assertTrue(res["ok"])
            self.assertEqual(len(res["written"]), 3)
            (out_pack / "pack.json").write_text(json.dumps({"name": "Stylized Rock"}), encoding="utf-8")
            hdict = {
                "1111222233334444": {"name": "MA05A_ROCK_COL", "fmt": "BC1", "maps": ["ma05a"]},
                "9999aaaabbbbcccc": {"name": "MA05A_ROCK_NRM", "fmt": "RGTC2", "maps": ["ma05a"]},
                "aaaa1111bbbb2222": {"name": "MA05A_ROCK_GLS", "fmt": "BC1", "maps": ["ma05a"]},
            }
            rep = pack_spec.validate_pack(out_pack, hash_dict=hdict)
            self.assertEqual(rep["summary"]["fail"], 0)
            self.assertEqual(rep["summary"]["warn"], 0)
            self.assertEqual(rep["summary"]["pass"], 6)


if __name__ == "__main__":
    unittest.main()
