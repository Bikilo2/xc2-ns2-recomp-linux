#!/usr/bin/env python3
"""
XC2 PBR Scene Scan Decoder, Multi-Camera Merger & CC0 Material Batch Packer.

Usage:
  1. Decode a T1.5 scene scan JSON (or auto-merge multiple views for a map) into a blueprint:
       python tools/pbr/decode_scene_scan.py decode work/scene_scan/ma07a_w12.json --top 20
       python tools/pbr/decode_scene_scan.py decode ma07a --top 20
  2. Explicitly merge multi-camera scan JSONs for a map into one deduplicated JSON:
       python tools/pbr/decode_scene_scan.py merge ma07a
       python tools/pbr/decode_scene_scan.py merge work/scene_scan/ma07a_w12_*.json -o work/scene_scan/ma07a_merged.json
  3. Pack CC0 PBR materials into work/tex_override/ according to a pack plan JSON:
       python tools/pbr/decode_scene_scan.py pack my_pack_plan.json
"""
from __future__ import annotations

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
DEFAULT_SCAN_DIR = REPO_ROOT / "work" / "scene_scan"
DEFAULT_HASH_DICT = DEFAULT_SCAN_DIR / "hash_dict.json"

RT_LIKE_FMTS = {"DEPTH16", "DEPTH24", "DEPTH32F", "DEPTH24_STENCIL8", "DEPTH32F_STENCIL8", "RGBA16F", "R11G11B10F", "R32F"}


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
        _header = f.readline()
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


def load_hash_dict(path: Path | None) -> dict[str, dict]:
    if not path or not path.exists():
        return {}
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
        return raw.get("hashes", raw) if isinstance(raw, dict) else {}
    except Exception:
        return {}


def resolve_scan_inputs(inputs: list[str], scan_dir: Path = DEFAULT_SCAN_DIR) -> list[Path]:
    """Resolve file paths, glob patterns, or bare map prefixes (e.g. 'ma07a') to scan JSON paths."""
    found: list[Path] = []
    seen: set[Path] = set()

    def add_if_scan(p: Path) -> None:
        name = p.name
        if not name.endswith(".json"):
            return
        if name.endswith(".blueprint.json") or name.endswith("_merged.json") or name.startswith("hash_dict"):
            return
        rp = p.resolve()
        if rp not in seen and p.is_file():
            seen.add(rp)
            found.append(p)

    for item in inputs:
        p = Path(item)
        if p.is_file():
            rp = p.resolve()
            if rp not in seen:
                seen.add(rp)
                found.append(p)
            continue
        # Glob pattern?
        if any(ch in item for ch in "*?["):
            for m in sorted(glob.glob(item)):
                add_if_scan(Path(m))
            continue
        # Bare map prefix (e.g. 'ma07a' or 'ma07a_w12') -> search in work/scene_scan/
        for cand in sorted(scan_dir.glob(f"{item}_*.json")) + sorted(scan_dir.glob(f"{item}.json")):
            add_if_scan(cand)
    return found


def merge_scan_files(paths: list[Path]) -> dict:
    """Merge multiple single-frame scene scan JSONs (multi-camera views) into one deduplicated summary."""
    if not paths:
        raise ValueError("No scan JSON files to merge")

    first = json.loads(paths[0].read_text(encoding="utf-8"))
    if len(paths) == 1:
        first.setdefault("camera_count", 1)
        first.setdefault("merged_from", [paths[0].name])
        return first

    map_id = first.get("map_id", -1)
    map_res = first.get("map_res", "map")
    map_name = first.get("map_name", "")
    weathers: set[int] = set()
    total_draws_sum = 0

    # Keyed by (fs_hash, pass_kind, tuple((slot, hash)))
    merged_groups: dict[tuple, dict] = {}
    tex_uses_sum: dict[str, int] = {}
    tex_uses_max: dict[str, int] = {}

    for p in paths:
        d = json.loads(p.read_text(encoding="utf-8"))
        if "weather_id" in d:
            weathers.add(int(d["weather_id"]))
        total_draws_sum += int(d.get("total_draws", 0))

        seen_tex_in_cam: dict[str, int] = {}
        for g in d.get("groups", []):
            texs = g.get("textures", [])
            for t in texs:
                th = t["hash"]
                fu = int(t.get("frame_uses", 0))
                if fu > seen_tex_in_cam.get(th, 0):
                    seen_tex_in_cam[th] = fu

            key = (
                g.get("fs_hash", ""),
                int(g.get("pass_kind", 0)),
                tuple((t["slot"], t["hash"]) for t in texs),
            )
            dc = int(g.get("draw_count", 0))
            max_dim = max((max(int(t.get("width", 0)), int(t.get("height", 0))) for t in texs), default=256)
            if key not in merged_groups:
                merged_groups[key] = {
                    "pass_kind": int(g.get("pass_kind", 0)),
                    "ncolor": int(g.get("ncolor", 0)),
                    "blend": int(g.get("blend", 0)),
                    "fs_hash": g.get("fs_hash", ""),
                    "draw_count": dc,
                    "max_draw_count": dc,
                    "camera_hits": 1,
                    "max_dim": max_dim,
                    "textures": [dict(t) for t in texs],
                }
            else:
                acc = merged_groups[key]
                acc["draw_count"] += dc
                acc["max_draw_count"] = max(acc["max_draw_count"], dc)
                acc["camera_hits"] += 1

        for th, fu in seen_tex_in_cam.items():
            tex_uses_sum[th] = tex_uses_sum.get(th, 0) + fu
            tex_uses_max[th] = max(tex_uses_max.get(th, 0), fu)

    out_groups = []
    for acc in merged_groups.values():
        pk = acc["pass_kind"]
        pass_w = 4 if pk == 1 else (2 if pk == 3 else 1)
        res_w = max(1, acc.pop("max_dim") // 256)
        acc["score"] = acc["draw_count"] * res_w * pass_w
        for t in acc["textures"]:
            th = t["hash"]
            t["frame_uses"] = tex_uses_sum.get(th, t.get("frame_uses", 0))
            t["max_frame_uses"] = tex_uses_max.get(th, t.get("frame_uses", 0))
        out_groups.append(acc)

    out_groups.sort(key=lambda g: (g["score"], g["camera_hits"], g["draw_count"]), reverse=True)
    for i, g in enumerate(out_groups):
        g["rank"] = i + 1

    return {
        "map_id": map_id,
        "map_res": map_res,
        "map_name": map_name,
        "weather_id": sorted(weathers)[0] if len(weathers) == 1 else sorted(weathers),
        "camera_count": len(paths),
        "merged_from": [p.name for p in paths],
        "total_draws": total_draws_sum,
        "total_groups": len(out_groups),
        "groups": out_groups,
    }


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


def cmd_merge(args: argparse.Namespace) -> int:
    paths = resolve_scan_inputs(args.inputs, Path(args.scan_dir))
    if not paths:
        print(f"ERROR: no scan JSON files matched: {args.inputs}", file=sys.stderr)
        return 1
    merged = merge_scan_files(paths)
    if args.out:
        out_path = Path(args.out)
    else:
        map_res = merged.get("map_res", "map")
        out_path = paths[0].parent / f"{map_res}_merged.json"
    out_path.write_text(json.dumps(merged, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"Merged {len(paths)} view(s) -> {out_path} ({merged['total_groups']} groups, {merged['total_draws']} draws)")
    for p in paths:
        print(f"  + {p.name}")
    return 0


def cmd_decode(args: argparse.Namespace) -> int:
    paths = resolve_scan_inputs(args.scan_inputs, Path(args.scan_dir))
    if not paths:
        print(f"ERROR: no scan JSON found for: {args.scan_inputs}", file=sys.stderr)
        return 1

    if len(paths) > 1:
        data = merge_scan_files(paths)
        map_res = data.get("map_res", "map")
        out_stem = paths[0].parent / f"{map_res}_merged"
        # Also persist the merged JSON alongside the blueprint
        merged_json = out_stem.with_suffix(".json")
        merged_json.write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")
        print(f"Auto-merged {len(paths)} views -> {merged_json}")
    else:
        data = json.loads(paths[0].read_text(encoding="utf-8"))
        out_stem = paths[0].with_suffix("")

    spirv_cross = find_spirv_cross()
    if not spirv_cross:
        print("WARNING: spirv-cross not found on PATH; shader swizzle decoding skipped.", file=sys.stderr)

    flags_path = Path(args.flags_tsv) if args.flags_tsv else None
    flags_map = load_flags_tsv(flags_path) if flags_path else {}
    dict_path = Path(args.dict) if args.dict else DEFAULT_HASH_DICT
    hash_dict = load_hash_dict(dict_path)
    if hash_dict:
        print(f"Loaded hash dictionary: {len(hash_dict)} entries ({dict_path.name})")

    spv_dir = Path(args.spv_dir)
    export_dir = Path(args.export_dir)
    groups = data.get("groups", [])[: args.top]

    fs_cache: dict[str, dict] = {}
    out_groups = []
    cam_info = f", cameras={data.get('camera_count', 1)}" if data.get("camera_count", 1) > 1 else ""
    md_lines = [
        f"# Scene Scan Blueprint — {data.get('map_name', '')} ({data.get('map_res', '')}, weather={data.get('weather_id')}{cam_info})",
        "",
        f"- Total draws: **{data.get('total_draws')}**, Total material groups: **{data.get('total_groups')}** (showing Top {len(groups)})",
    ]
    if data.get("merged_from"):
        md_lines.append(f"- Views merged ({len(data['merged_from'])}): `{', '.join(data['merged_from'])}`")
    md_lines.append("")

    for g in groups:
        fs = g.get("fs_hash", "")
        if fs and fs not in fs_cache and spirv_cross:
            fs_cache[fs] = decode_fs_slots(spv_dir / f"{fs}.spv", spirv_cross)
        slot_map = fs_cache.get(fs, {})
        finfo = flags_map.get(fs, {})
        mat_tag = f"MatID={finfo.get('low2', '?')} (out={finfo.get('outputs', g.get('ncolor'))})"
        cam_tag = f", views={g['camera_hits']}" if g.get("camera_hits", 1) > 1 else ""

        md_lines.append(
            f"## #{g['rank']} `fs={fs}` — {g['draw_count']} draws (score={g['score']}{cam_tag}, {mat_tag})"
        )
        md_lines.append("| Slot | Hash | Official Asset / Material | Size | Uses | Shader Swizzle | Inferred Role | Exported Mean RGB |")
        md_lines.append("|---|---|---|---|---:|---|---|---|")

        dec_tex = []
        for t in g.get("textures", []):
            slot = t["slot"]
            th = t["hash"]
            sw_info = slot_map.get(slot, {})
            sws = sw_info.get("swizzles", [])
            cls = classify_exported_png(th, export_dir, sws)
            dinfo = hash_dict.get(th)
            if dinfo:
                asset_name = dinfo.get("name", "")
                asset_mats = dinfo.get("materials", [])
                asset_src = dinfo.get("source", "")
            elif t.get("fmt", "") in RT_LIKE_FMTS:
                asset_name = "[Runtime RT/LUT]"
                asset_mats = []
                asset_src = "runtime"
            else:
                asset_name = "?"
                asset_mats = []
                asset_src = ""

            dec_tex.append(
                {
                    **t,
                    "asset_name": asset_name,
                    "materials": asset_mats,
                    "asset_source": asset_src,
                    "swizzles": sws,
                    "samples": sw_info.get("sample_count", 0),
                    **cls,
                }
            )
            mean_str = str(cls["mean_rgb"]) if "mean_rgb" in cls else "-"
            sw_str = ",".join(sws) if sws else "-"
            if sw_info.get("sample_count", 0) >= 4:
                sw_str += f" (x{sw_info['sample_count']})"
            md_lines.append(
                f"| `{slot}` | `{th}` | `{asset_name}` | {t['width']}x{t['height']} | {t['frame_uses']} | `{sw_str}` | {cls['role']} | {mean_str} |"
            )
        md_lines.append("")
        out_groups.append({**g, "flags": finfo, "textures": dec_tex})

    out_md = out_stem.with_suffix(".blueprint.md")
    out_json = out_stem.with_suffix(".blueprint.json")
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
            ch_map = pspec["channels"]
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
    ap = argparse.ArgumentParser(description="XC2 Scene Scan Shader Decoder, Merger & CC0 PBR Batch Packer")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_dec = sub.add_parser("decode", help="Decode scene_scan JSON(s) (or map prefix) into shader-channel blueprint")
    p_dec.add_argument("scan_inputs", nargs="+", help="Scan JSON path(s), glob, or map prefix (e.g. ma07a)")
    p_dec.add_argument("--top", type=int, default=20)
    p_dec.add_argument("--spv-dir", default=str(DEFAULT_SPV_DIR))
    p_dec.add_argument("--export-dir", default=str(DEFAULT_EXPORT_DIR))
    p_dec.add_argument("--scan-dir", default=str(DEFAULT_SCAN_DIR))
    p_dec.add_argument("--dict", default=str(DEFAULT_HASH_DICT), help="Offline hash_dict.json from Module C")
    p_dec.add_argument("--flags-tsv", default=os.environ.get("XC2_FLAGS_TSV", ""))
    p_dec.set_defaults(func=cmd_decode)

    p_mrg = sub.add_parser("merge", help="Merge multiple multi-camera scene_scan JSONs into one deduplicated JSON")
    p_mrg.add_argument("inputs", nargs="+", help="Scan JSON path(s), glob, or map prefix (e.g. ma07a)")
    p_mrg.add_argument("-o", "--out", default="", help="Output merged JSON path")
    p_mrg.add_argument("--scan-dir", default=str(DEFAULT_SCAN_DIR))
    p_mrg.set_defaults(func=cmd_merge)

    p_pack = sub.add_parser("pack", help="Batch-pack CC0 PBR materials into tex_override")
    p_pack.add_argument("plan_json")
    p_pack.add_argument("--out-dir", default=str(DEFAULT_OVERRIDE_DIR))
    p_pack.add_argument("--export-dir", default=str(DEFAULT_EXPORT_DIR))
    p_pack.set_defaults(func=cmd_pack)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
