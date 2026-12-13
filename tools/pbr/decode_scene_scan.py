#!/usr/bin/env python3
"""
XC2 PBR Scene Scan Decoder & CC0 Material Batch Packer.

Usage:
  1. Decode a T1.5 scene scan JSON into an exact shader-channel blueprint:
       python tools/pbr/decode_scene_scan.py decode work/scene_scan/ma07a_w12.json --top 20
  2. Pack CC0 PBR materials into work/tex_override/ according to a pack plan JSON:
       python tools/pbr/decode_scene_scan.py pack my_pack_plan.json
"""
import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SPV_DIR = REPO_ROOT / "xc2" / "build" / "boot" / "shader_cache" / "spirv"
DEFAULT_EXPORT_DIR = REPO_ROOT / "work" / "tex_export"
DEFAULT_OVERRIDE_DIR = REPO_ROOT / "work" / "tex_override"


def find_spirv_cross() -> str | None:
    exe = shutil.which("spirv-cross")
    if exe:
        return exe
    sdk = os.environ.get("VULKAN_SDK", "")
    if sdk:
        cand = Path(sdk) / "Bin" / "spirv-cross.exe"
        if cand.exists():
            return str(cand)
    return None


def load_flags_tsv(path: Path) -> dict[str, dict]:
    out = {}
    if not path.exists():
        return out
    with path.open("r", encoding="utf-8", errors="ignore") as f:
        header = f.readline()
        for line in f:
            parts = line.rstrip("\r\n").split("\t")
            if len(parts) >= 5:
                out[parts[0]] = {
                    "outputs": parts[1],
                    "encoded_A": parts[2],
                    "low2": parts[3],
                    "classification": parts[4],
                }
    return out


def decode_fs_slots(spv_path: Path, spirv_cross_exe: str) -> dict[str, dict]:
    """Decompile FS SPIR-V and extract exact swizzles read per binding slot."""
    if not spv_path.exists():
        return {}
    proc = subprocess.run(
        [spirv_cross_exe, str(spv_path), "--vulkan-semantics"],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        return {}
    src = proc.stdout

    # Map sampler variable name -> s<set>b<binding>
    var_to_slot: dict[str, str] = {}
    for m in re.finditer(
        r"layout\(set\s*=\s*(\d+),\s*binding\s*=\s*(\d+)\)\s+uniform\s+sampler2D\s+(\w+);",
        src,
    ):
        var_to_slot[m.group(3)] = f"s{m.group(1)}b{m.group(2)}"

    slot_swizzles: dict[str, set[str]] = {slot: set() for slot in var_to_slot.values()}
    slot_samples: dict[str, int] = {slot: 0 for slot in var_to_slot.values()}
    for var, slot in var_to_slot.items():
        pat = re.compile(rf"texture\w*\(\s*{re.escape(var)}\b(?:\([^()]*\)|[^()])*\)(?:\.([xyzwrgba]+))?")
        for m in pat.finditer(src):
            slot_samples[slot] += 1
            sw = m.group(1) or "xyzw"
            slot_swizzles[slot].add(sw)

    info = {}
    for slot in var_to_slot.values():
        sws = sorted(slot_swizzles[slot])
        info[slot] = {
            "sample_count": slot_samples[slot],
            "swizzles": sws,
        }
    return info


def classify_exported_png(tex_hash: str, export_dir: Path, swizzles: list[str]) -> dict:
    files = sorted(glob.glob(str(export_dir / f"{tex_hash}_*.png")))
    if not files:
        # Infer solely from shader swizzles
        role = "Unknown"
        if swizzles == ["xyz"] or swizzles == ["xyzw"]:
            role = "Color/Normal (RGB)"
        elif all(len(s) == 1 for s in swizzles):
            role = f"Scalar ({','.join(swizzles)})"
        elif swizzles:
            role = f"Packed ({','.join(swizzles)})"
        return {"exported": False, "role": role}

    try:
        from PIL import Image
        import numpy as np
    except ImportError:
        return {"exported": True, "path": files[-1], "role": "Exported (install Pillow+numpy for stats)"}

    im = Image.open(files[-1])
    arr = np.array(im, dtype=np.float32)
    mean = arr[:, :, :3].mean(axis=(0, 1))
    std = arr[:, :, :3].std(axis=(0, 1))

    # Heuristic role classification combining PNG statistics + shader swizzles
    is_normal = (110 <= mean[0] <= 145) and (110 <= mean[1] <= 145) and (mean[2] >= 210)
    if is_normal:
        role = "NormalGL (RGB)"
    elif any(s in ("xyz", "xyzw") for s in swizzles):
        role = "Albedo (RGB)"
    elif swizzles == ["x"]:
        role = "AO (.x)" if mean[0] > 140 else "Gloss/Mask (.x)"
    elif swizzles == ["y"]:
        role = "Gloss (.y)" if mean[1] < 140 else "AO/Mask (.y)"
    elif swizzles == ["z"]:
        role = "Gloss (.z)" if mean[2] < 140 else "AO/Mask (.z)"
    elif swizzles == ["xy"]:
        role = f"Packed (.x={'Gloss' if mean[0]<140 else 'AO'}, .y={'AO' if mean[1]>140 else 'Gloss'})"
    else:
        role = f"Data ({','.join(swizzles)})"

    return {
        "exported": True,
        "path": os.path.basename(files[-1]),
        "size": list(im.size),
        "mean_rgb": [round(float(v), 1) for v in mean],
        "std_rgb": [round(float(v), 1) for v in std],
        "role": role,
    }


def cmd_decode(args: argparse.Namespace) -> int:
    scan_path = Path(args.scan_json)
    if not scan_path.exists():
        print(f"ERROR: scan JSON not found: {scan_path}", file=sys.stderr)
        return 1
    data = json.loads(scan_path.read_text(encoding="utf-8"))
    spirv_cross = find_spirv_cross()
    if not spirv_cross:
        print("WARNING: spirv-cross not found on PATH; shader swizzle decoding skipped.", file=sys.stderr)

    flags_path = Path(args.flags_tsv) if args.flags_tsv else None
    flags_map = load_flags_tsv(flags_path) if flags_path else {}
    spv_dir = Path(args.spv_dir)
    export_dir = Path(args.export_dir)
    groups = data.get("groups", [])[: args.top]

    fs_cache: dict[str, dict] = {}
    out_groups = []
    md_lines = [
        f"# Scene Scan Blueprint — {data.get('map_name', '')} ({data.get('map_res', '')}, weather={data.get('weather_id')})",
        "",
        f"- Total draws: **{data.get('total_draws')}**, Total material groups: **{data.get('total_groups')}** (showing Top {len(groups)})",
        "",
    ]

    for g in groups:
        fs = g.get("fs_hash", "")
        if fs and fs not in fs_cache and spirv_cross:
            fs_cache[fs] = decode_fs_slots(spv_dir / f"{fs}.spv", spirv_cross)
        slot_map = fs_cache.get(fs, {})
        finfo = flags_map.get(fs, {})
        mat_tag = f"MatID={finfo.get('low2', '?')} (out={finfo.get('outputs', g.get('ncolor'))})"

        md_lines.append(
            f"## #{g['rank']} `fs={fs}` — {g['draw_count']} draws (score={g['score']}, {mat_tag})"
        )
        md_lines.append("| Slot | Hash | Size | Uses | Shader Swizzle | Inferred Role | Exported Mean RGB |")
        md_lines.append("|---|---|---|---:|---|---|---|")

        dec_tex = []
        for t in g.get("textures", []):
            slot = t["slot"]
            sw_info = slot_map.get(slot, {})
            sws = sw_info.get("swizzles", [])
            cls = classify_exported_png(t["hash"], export_dir, sws)
            dec_tex.append({**t, "swizzles": sws, "samples": sw_info.get("sample_count", 0), **cls})
            mean_str = str(cls["mean_rgb"]) if "mean_rgb" in cls else "-"
            sw_str = ",".join(sws) if sws else "-"
            if sw_info.get("sample_count", 0) >= 4:
                sw_str += f" (x{sw_info['sample_count']})"
            md_lines.append(
                f"| `{slot}` | `{t['hash']}` | {t['width']}x{t['height']} | {t['frame_uses']} | `{sw_str}` | {cls['role']} | {mean_str} |"
            )
        md_lines.append("")
        out_groups.append({**g, "flags": finfo, "textures": dec_tex})

    out_md = scan_path.with_suffix(".blueprint.md")
    out_json = scan_path.with_suffix(".blueprint.json")
    out_md.write_text("\n".join(md_lines), encoding="utf-8")
    out_json.write_text(json.dumps({**data, "groups": out_groups}, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"Blueprint Markdown : {out_md}")
    print(f"Blueprint JSON     : {out_json}")
    return 0


def cmd_pack(args: argparse.Namespace) -> int:
    from PIL import Image
    import numpy as np

    plan = json.loads(Path(args.plan_json).read_text(encoding="utf-8"))
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    export_dir = Path(args.export_dir)

    def load_tiled(path: Path, is_rgb: bool, tile: int, size: int = 2048):
        if tile <= 1:
            im = Image.open(path).resize((size, size), Image.LANCZOS)
        else:
            sub = size // tile
            im = Image.open(path).resize((sub, sub), Image.LANCZOS)
        arr = np.array(im, dtype=np.float32)
        if arr.max() > 255.0:
            arr /= 65535.0
        else:
            arr /= 255.0
        if is_rgb:
            arr = np.stack([arr] * 3, axis=-1) if arr.ndim == 2 else arr[:, :, :3]
        else:
            arr = arr[:, :, 0] if arr.ndim == 3 else arr
        if tile > 1:
            arr = np.tile(arr, (tile, tile, 1) if is_rgb else (tile, tile))
        return arr

    for entry in plan.get("materials", []):
        name = entry["name"]
        cc0 = Path(entry["cc0_dir"])
        prefix = entry["cc0_prefix"]
        tile = int(entry.get("tile", 1))
        size = int(entry.get("size", 2048))
        nrm_strength = float(entry.get("normal_strength", 0.85))
        gloss_mean = float(entry.get("gloss_mean", 0.24))

        col = load_tiled(cc0 / f"{prefix}_Color.png", True, tile, size)
        nrm = load_tiled(cc0 / f"{prefix}_NormalGL.png", True, tile, size)
        rgh = load_tiled(cc0 / f"{prefix}_Roughness.png", False, tile, size)
        ao = load_tiled(cc0 / f"{prefix}_AmbientOcclusion.png", False, tile, size)

        gloss_raw = np.clip(1.0 - rgh, 0.0, 1.0)
        gloss = np.clip((gloss_raw - gloss_raw.mean()) * 1.15 + gloss_mean, 0.05, 0.65)
        g_u8 = np.round(gloss * 255.0).astype(np.uint8)
        a_u8 = np.round(np.clip(ao * 0.94 + 0.06, 0.20, 1.0) * 255.0).astype(np.uint8)

        targets = entry.get("targets", {})
        if "albedo" in targets:
            h = targets["albedo"]
            orig_files = sorted(glob.glob(str(export_dir / f"{h}_*.png")))
            if orig_files:
                orig = np.array(Image.open(orig_files[-1]), dtype=np.float32)[:, :, :3] / 255.0
                om = orig.mean(axis=(0, 1))
                col_m = np.clip(col * (om / np.maximum(col.mean(axis=(0, 1)), 1e-4)), 0.0, 1.0)
            else:
                col_m = col
            out = np.full((size, size, 4), 255, dtype=np.uint8)
            out[:, :, :3] = np.round(col_m * 255.0).astype(np.uint8)
            Image.fromarray(out, "RGBA").save(out_dir / f"{h}_{name}_albedo.png", optimize=True)

        if "normal" in targets:
            h = targets["normal"]
            v = nrm * 2.0 - 1.0
            v[:, :, 0] *= nrm_strength
            v[:, :, 1] *= nrm_strength
            v /= np.maximum(np.sqrt(np.sum(v ** 2, axis=-1, keepdims=True)), 1e-6)
            out = np.full((size, size, 4), 255, dtype=np.uint8)
            out[:, :, :3] = np.clip(np.round((v * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
            Image.fromarray(out, "RGBA").save(out_dir / f"{h}_{name}_normal.png", optimize=True)

        for pspec in targets.get("packed", []):
            h = pspec["hash"]
            ch_map = pspec["channels"]  # e.g. {"r": "gloss", "g": "ao", "b": 90}
            out = np.full((size, size, 4), 255, dtype=np.uint8)
            for idx, ch in enumerate(("r", "g", "b")):
                val = ch_map.get(ch, 128)
                if val == "gloss":
                    out[:, :, idx] = g_u8
                elif val == "ao":
                    out[:, :, idx] = a_u8
                elif val == "roughness":
                    out[:, :, idx] = np.round(rgh * 255.0).astype(np.uint8)
                else:
                    out[:, :, idx] = int(val)
            Image.fromarray(out, "RGBA").save(out_dir / f"{h}_{name}_packed.png", optimize=True)

        print(f"Packed material '{name}' -> {out_dir}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="XC2 Scene Scan Shader Decoder & CC0 PBR Batch Packer")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_dec = sub.add_parser("decode", help="Decode scene_scan JSON into shader-channel blueprint")
    p_dec.add_argument("scan_json")
    p_dec.add_argument("--top", type=int, default=20)
    p_dec.add_argument("--spv-dir", default=str(DEFAULT_SPV_DIR))
    p_dec.add_argument("--export-dir", default=str(DEFAULT_EXPORT_DIR))
    p_dec.add_argument("--flags-tsv", default=os.environ.get("XC2_FLAGS_TSV", ""))
    p_dec.set_defaults(func=cmd_decode)

    p_pack = sub.add_parser("pack", help="Batch-pack CC0 PBR materials into tex_override")
    p_pack.add_argument("plan_json")
    p_pack.add_argument("--out-dir", default=str(DEFAULT_OVERRIDE_DIR))
    p_pack.add_argument("--export-dir", default=str(DEFAULT_EXPORT_DIR))
    p_pack.set_defaults(func=cmd_pack)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
