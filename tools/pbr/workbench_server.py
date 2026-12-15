#!/usr/bin/env python3
"""
XC2 PBR Live Workbench Server — Zero-Dependency Local Web UI for Real-Time Game Sync.

Features:
  1. Watches `work/scene_scan/picked_asset.json` (written live by in-game Deep Pick)
     and automatically displays the clicked surface's layers, thumbnails (decoded
     directly from local bf2.ard), official names, channel roles, and cross-map impact.
  2. Sends live commands via `work/scene_scan/workbench_cmd.json` to the running game:
     - Magenta highlight (with smart auto-linking to sibling Albedo when clicking
       Normal/Gloss/AO/BC4 mask textures, plus clear user explanation)
     - Clear highlight / Remote Scene Scan / Hot Reload Textures
  3. Built-in CC0 asset search links (ambientCG / Poly Haven) tailored to the clicked material.
  4. Drag-and-drop CC0 `.zip` (or single PNG/JPG) importer: auto-detects Color,
     NormalGL / NormalDX (auto-flips G channel to OpenGL +Y), Roughness -> Gloss,
     AO, Opacity/Alpha, matches original albedo tone, encodes pre-mipped DDS into
     `work/tex_override/90_workbench_draft/`, and auto-triggers in-game Hot Reload.
"""
from __future__ import annotations

import argparse
import base64
import io
import json
import os
import re
import shutil
import sys
import time
import urllib.parse
import webbrowser
import zipfile
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import numpy as np
from PIL import Image

PBR_DIR = Path(__file__).resolve().parent
REPO_ROOT = PBR_DIR.parents[1]
sys.path.insert(0, str(PBR_DIR))

import build_hash_dict  # noqa: E402
import dds_codec  # noqa: E402
import decode_scene_scan  # noqa: E402
import mibl_thumb  # noqa: E402
import workbench_html  # noqa: E402

SCAN_DIR = REPO_ROOT / "work" / "scene_scan"
EXPORT_DIR = REPO_ROOT / "work" / "tex_export"
OVERRIDE_DIR = REPO_ROOT / "work" / "tex_override"
DRAFT_PACK_DIR = OVERRIDE_DIR / "90_workbench_draft"
HASH_DICT_PATH = SCAN_DIR / "hash_dict.json"
PICKED_PATH = SCAN_DIR / "picked_asset.json"
CMD_PATH = SCAN_DIR / "workbench_cmd.json"
THUMB_DIR = SCAN_DIR / "thumbs"


class WorkbenchState:
    def __init__(self) -> None:
        self.hash_dict_raw: dict = {}
        self.hashes: dict[str, dict] = {}
        self.map_labels: dict[str, str] = {}
        self.romfs_dir: Path = build_hash_dict.detect_default_romfs()
        self.ard = mibl_thumb.ArdThumbnailExtractor(self.romfs_dir, THUMB_DIR)
        self.spirv_cross = decode_scene_scan.find_spirv_cross()
        self.fs_cache: dict[str, dict] = {}
        self.reload_dict()

    def reload_dict(self) -> None:
        if HASH_DICT_PATH.exists():
            try:
                self.hash_dict_raw = json.loads(HASH_DICT_PATH.read_text(encoding="utf-8"))
                self.hashes = self.hash_dict_raw.get("hashes", self.hash_dict_raw)
                self.map_labels = dict(self.hash_dict_raw.get("map_labels", {}))
            except Exception:
                self.hash_dict_raw = {}
                self.hashes = {}
                self.map_labels = {}

    def get_fs_slots(self, fs_hash: str) -> dict:
        if not fs_hash or not self.spirv_cross:
            return {}
        if fs_hash not in self.fs_cache:
            spv = decode_scene_scan.DEFAULT_SPV_DIR / f"{fs_hash}.spv"
            self.fs_cache[fs_hash] = decode_scene_scan.decode_fs_slots(spv, self.spirv_cross)
        return self.fs_cache[fs_hash]

    def get_thumb_path(self, tex_hash: str) -> Path | None:
        h = tex_hash.lower()
        exp = sorted(EXPORT_DIR.glob(f"{h}_*.png")) if EXPORT_DIR.exists() else []
        if exp:
            return exp[-1]
        dinfo = self.hashes.get(h, {})
        src = str(dinfo.get("source", ""))
        return self.ard.get_or_build_thumbnail(h, src, max_dim=128)

    def suggest_cc0_query(self, names: list[str]) -> tuple[str, str]:
        joined = " ".join(names).upper()
        rules = [
            (("GRASS", "LAWN", "TURF"), ("Grass", "草地 / 草皮")),
            (("LEAF", "FOLIAGE", "PLNT", "VINE", "BUSH"), ("Foliage", "立草 / 植被 / 树叶")),
            (("MOSS",), ("Moss", "苔藓")),
            (("BARK", "TRUNK", "WOOD", "TREE"), ("Bark", "树皮 / 木材")),
            (("ROCK", "STONE", "CLIFF", "TERRACE", "ROK"), ("Rock", "岩石 / 悬崖")),
            (("SOIL", "DIRT", "MUD", "SAND", "GRD"), ("Ground", "泥土 / 地面")),
            (("WATER", "SEA", "RIVER"), ("Water", "水面法线")),
            (("METAL", "BRASS", "IRON", "SHIP", "TANK", "FENCE"), ("Metal", "金属 / 船体")),
            (("BRICK", "WALL", "TILE", "FLOOR", "BRIDGE"), ("Bricks", "砖石 / 建筑地板")),
            (("CLOUD", "SKY"), ("Cloud", "云海 / 天空")),
        ]
        for keys, res in rules:
            if any(k in joined for k in keys):
                return res
        return ("Ground", "通用地表材质")

    def enrich_picked(self) -> dict:
        if not PICKED_PATH.exists():
            return {"available": False, "mtime": 0}
        mtime = PICKED_PATH.stat().st_mtime
        raw = json.loads(PICKED_PATH.read_text(encoding="utf-8"))
        overrides = workbench_html.scan_tex_overrides(OVERRIDE_DIR)
        cur_map = str(raw.get("map_res", "") or "")
        labels = dict(self.map_labels)
        if cur_map and raw.get("map_name") and cur_map not in labels:
            labels[cur_map] = str(raw["map_name"])

        layers_out = []
        for h in raw.get("hits", []):
            fs = str(h.get("fs_hash", ""))
            slot_map = self.get_fs_slots(fs)
            texs_out = []
            albedo_hashes = []
            layer_names = []
            has_albedo = False
            has_bc4_alpha = False

            for t in h.get("textures", []):
                if t.get("is_rt"):
                    continue
                th = str(t.get("hash", "")).lower()
                if not th or th == "0000000000000000":
                    continue
                slot = str(t.get("slot", ""))
                sw_info = slot_map.get(slot, {})
                sws = sw_info.get("swizzles", [])
                cls = decode_scene_scan.classify_exported_png(th, EXPORT_DIR, sws)
                dinfo = self.hashes.get(th, {})
                asset_name = dinfo.get("name") or "?"
                layer_names.append(asset_name)
                orig_fmt = str(t.get("fmt") or dinfo.get("fmt") or "?")
                role = cls.get("role") or "Unknown"
                # Heuristic upgrade when not yet exported as PNG
                if role in ("Color/Normal (RGB)", "Unknown"):
                    up = asset_name.upper()
                    if any(k in up for k in ("_NRM", "_NORM", "NORMAL")):
                        role = "NormalGL (RGB)"
                    elif any(k in up for k in ("_ALP", "ALPHA", "MASK")) or orig_fmt.startswith("RGTC1"):
                        role = "Alpha/Early-Z Mask (.r)"
                    elif any(k in up for k in ("_COL", "ALBEDO", "DIFF", "LAWN", "GRASS", "BODY", "ROCK")):
                        role = "Albedo (RGB)"
                rec_fmt, rec_tip = workbench_html.recommend_dds_format(role, orig_fmt, asset_name)
                is_color_vis = (rec_fmt == "BC7_SRGB") or ("albedo" in role.lower()) or ("_col" in asset_name.lower())
                if is_color_vis:
                    has_albedo = True
                    albedo_hashes.append({"hash": th, "name": asset_name})
                if rec_fmt == "BC4_UNORM" or "_alp" in asset_name.lower():
                    has_bc4_alpha = True

                maps_list = list(dinfo.get("maps", []))
                if cur_map and dinfo and cur_map not in maps_list:
                    maps_list = sorted(set(maps_list + [cur_map]))
                other_maps = [m for m in maps_list if m != cur_map]
                scope = dinfo.get("scope", "exclusive" if not other_maps else ("global" if len(other_maps) >= 4 else "shared"))

                ov_list = overrides.get(th, [])
                active_ov = next((x for x in ov_list if x["enabled"]), None)

                texs_out.append(
                    {
                        "slot": slot,
                        "hash": th,
                        "asset_name": asset_name,
                        "materials": list(dinfo.get("materials", []))[:6],
                        "width": int(t.get("width", dinfo.get("width", 0))),
                        "height": int(t.get("height", dinfo.get("height", 0))),
                        "orig_fmt": orig_fmt,
                        "role": role,
                        "swizzles": sws,
                        "rec_fmt": rec_fmt,
                        "rec_tip": rec_tip,
                        "is_color_vis": is_color_vis,
                        "scope": scope,
                        "maps": maps_list,
                        "other_maps": other_maps,
                        "models": list(dinfo.get("models", []))[:6],
                        "frame_uses": int(t.get("frame_uses", 0)),
                        "override": active_ov,
                        "override_count": len(ov_list),
                        "has_thumb": self.get_thumb_path(th) is not None,
                    }
                )

            if not texs_out:
                continue
            cc0_q, cc0_cat = self.suggest_cc0_query(layer_names)
            warnings = []
            if has_albedo and has_bc4_alpha:
                warnings.append("同层含独立 Early-Z BC4 镂空蒙版，替换颜色贴图时请成套替换蒙版 (§1086)")
            layers_out.append(
                {
                    "layer": h.get("layer", 0),
                    "pass_kind": h.get("pass_kind", 0),
                    "draw_index": h.get("draw_index", 0),
                    "fs_hash": fs,
                    "fs_frame_uses": h.get("fs_frame_uses", 0),
                    "albedo_hashes": albedo_hashes,
                    "cc0_query": cc0_q,
                    "cc0_category": cc0_cat,
                    "warnings": warnings,
                    "textures": texs_out,
                }
            )

        return {
            "available": True,
            "mtime": mtime,
            "request_id": raw.get("request_id", 0),
            "map_res": cur_map,
            "map_name": labels.get(cur_map, raw.get("map_name", cur_map)),
            "weather_id": raw.get("weather_id", 0),
            "qx": raw.get("qx", 0),
            "qy": raw.get("qy", 0),
            "status": raw.get("status", ""),
            "map_labels": labels,
            "maps_indexed_count": len(self.hash_dict_raw.get("maps_indexed", [])),
            "layers": layers_out,
        }


STATE = WorkbenchState()


def send_game_cmd(payload: dict) -> None:
    SCAN_DIR.mkdir(parents=True, exist_ok=True)
    payload = {**payload, "ts": time.time()}
    tmp = CMD_PATH.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
    os.replace(tmp, CMD_PATH)


def _load_image_bytes(data: bytes, size: int, is_rgb: bool) -> np.ndarray:
    im = Image.open(io.BytesIO(data)).resize((size, size), Image.LANCZOS)
    arr = np.array(im, dtype=np.float32)
    if arr.max() > 255.0:
        arr /= 65535.0
    else:
        arr /= 255.0
    if is_rgb:
        if arr.ndim == 2:
            arr = np.stack([arr] * 3, axis=-1)
        else:
            arr = arr[:, :, :3]
    else:
        arr = arr[:, :, 0] if arr.ndim == 3 else arr
    return arr


def import_cc0_bundle(
    filename: str,
    file_bytes: bytes,
    targets: dict,
    *,
    size: int = 2048,
    match_tone: bool = True,
    normal_strength: float = 0.85,
) -> dict:
    """
    Accept a CC0 `.zip` (ambientCG / Poly Haven) or a single PNG/JPG image,
    auto-detect PBR channels, flip NormalDX -> NormalGL if needed, convert
    Roughness -> Gloss, encode pre-mipped DDS into `90_workbench_draft/`,
    and trigger live in-game Hot Reload.
    """
    DRAFT_PACK_DIR.mkdir(parents=True, exist_ok=True)
    pjson = DRAFT_PACK_DIR / "pack.json"
    if not pjson.exists():
        pjson.write_text(
            json.dumps(
                {
                    "name": "Workbench Live Draft (工作台实时草稿包)",
                    "version": "1.0.0",
                    "author": "Local User",
                    "enabled": True,
                    "priority": 90,
                    "description": "Auto-generated by XC2 PBR Live Workbench for instant preview.",
                },
                indent=2,
                ensure_ascii=False,
            )
            + "\n",
            encoding="utf-8",
        )

    lower_name = filename.lower()
    channels: dict[str, tuple[str, bytes]] = {}
    notes: list[str] = []

    if lower_name.endswith(".zip"):
        with zipfile.ZipFile(io.BytesIO(file_bytes)) as zf:
            for info in zf.infolist():
                if info.is_dir():
                    continue
                bn = Path(info.filename).name
                bl = bn.lower()
                if not bl.endswith((".png", ".jpg", ".jpeg", ".tga", ".webp")):
                    continue
                raw = zf.read(info)
                if any(k in bl for k in ("color", "albedo", "diff", "basecolor", "col.")):
                    channels.setdefault("color", (bn, raw))
                elif "normalgl" in bl or "norm_gl" in bl:
                    channels["normal_gl"] = (bn, raw)
                elif "normaldx" in bl or "norm_dx" in bl:
                    channels.setdefault("normal_dx", (bn, raw))
                elif "normal" in bl or "_nrm" in bl or "_nor" in bl:
                    channels.setdefault("normal_gl", (bn, raw))
                elif "rough" in bl:
                    channels.setdefault("roughness", (bn, raw))
                elif "ambientocclusion" in bl or "_ao" in bl or "occlusion" in bl:
                    channels.setdefault("ao", (bn, raw))
                elif "opacity" in bl or "alpha" in bl or "mask" in bl:
                    channels.setdefault("alpha", (bn, raw))
    else:
        # Single image upload -> bind to the primary target provided
        if targets.get("albedo"):
            channels["color"] = (filename, file_bytes)
        elif targets.get("normal"):
            channels["normal_gl"] = (filename, file_bytes)
        elif targets.get("alpha"):
            channels["alpha"] = (filename, file_bytes)

    written: list[dict] = []
    stem_base = re.sub(r"[^0-9a-zA-Z]+", "_", Path(filename).stem).strip("_").lower()[:24] or "custom"

    # 1. Albedo
    alb_hash = str(targets.get("albedo", "")).strip().lower()
    if alb_hash and "color" in channels:
        cname, cbytes = channels["color"]
        col = _load_image_bytes(cbytes, size, is_rgb=True)
        if match_tone:
            orig_thumb = STATE.get_thumb_path(alb_hash)
            if orig_thumb and orig_thumb.exists():
                orig = np.array(Image.open(orig_thumb).convert("RGB"), dtype=np.float32) / 255.0
                om = orig.mean(axis=(0, 1))
                cm = np.maximum(col.mean(axis=(0, 1)), 1e-4)
                # Gentle 65% blend toward original mean tone to avoid neon/washed look
                scale = 0.35 + 0.65 * (om / cm)
                col = np.clip(col * scale, 0.0, 1.0)
                notes.append(f"Albedo 已参考原图平均色调温和对齐 ({cname})")
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        rgba[:, :, :3] = np.round(col * 255.0).astype(np.uint8)
        if "alpha" in channels:
            alp = _load_image_bytes(channels["alpha"][1], size, is_rgb=False)
            rgba[:, :, 3] = np.round(np.clip(alp, 0.0, 1.0) * 255.0).astype(np.uint8)
        out_p = DRAFT_PACK_DIR / f"{alb_hash}_{stem_base}_col_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, "bc7_srgb", is_normal=False)
        written.append({"hash": alb_hash, "role": "Albedo", "file": out_p.name, "fmt": fmt, "mips": mips, "mb": round(pbytes / (1024 * 1024), 2)})

    # 2. Normal (auto-flip DX -> GL if only NormalDX exists)
    nrm_hash = str(targets.get("normal", "")).strip().lower()
    if nrm_hash and ("normal_gl" in channels or "normal_dx" in channels):
        if "normal_gl" in channels:
            nname, nbytes = channels["normal_gl"]
            flip_g = False
        else:
            nname, nbytes = channels["normal_dx"]
            flip_g = True
            notes.append(f"检测到 DirectX 法线 ({nname})，已自动翻转 G 通道适配 XC2 OpenGL +Y")
        nrm = _load_image_bytes(nbytes, size, is_rgb=True)
        if flip_g:
            nrm[:, :, 1] = 1.0 - nrm[:, :, 1]
        v = nrm * 2.0 - 1.0
        v[:, :, 0] *= normal_strength
        v[:, :, 1] *= normal_strength
        v /= np.maximum(np.sqrt(np.sum(v ** 2, axis=-1, keepdims=True)), 1e-6)
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        rgba[:, :, :3] = np.clip(np.round((v * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
        nrm_fmt = str(targets.get("normal_fmt", "bc7_unorm")).lower()
        out_p = DRAFT_PACK_DIR / f"{nrm_hash}_{stem_base}_nrm_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, nrm_fmt, is_normal=True)
        written.append({"hash": nrm_hash, "role": "NormalGL", "file": out_p.name, "fmt": fmt, "mips": mips, "mb": round(pbytes / (1024 * 1024), 2)})

    # 3. Early-Z / Alpha BC4 Mask
    alp_hash = str(targets.get("alpha", "")).strip().lower()
    if alp_hash and "alpha" in channels:
        aname, abytes = channels["alpha"]
        alp = _load_image_bytes(abytes, size, is_rgb=False)
        u8 = np.round(np.clip(alp, 0.0, 1.0) * 255.0).astype(np.uint8)
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        rgba[:, :, 0] = u8
        rgba[:, :, 1] = u8
        rgba[:, :, 2] = u8
        out_p = DRAFT_PACK_DIR / f"{alp_hash}_{stem_base}_alp_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, "bc4_unorm", is_normal=False)
        written.append({"hash": alp_hash, "role": "Early-Z Alpha Mask", "file": out_p.name, "fmt": fmt, "mips": mips, "mb": round(pbytes / (1024 * 1024), 2)})
        notes.append(f"已同步生成 Early-Z BC4 镂空蒙版 ({aname})")

    # 4. Gloss / AO scalar if mapped
    gloss_hash = str(targets.get("gloss", "")).strip().lower()
    if gloss_hash and ("roughness" in channels or "ao" in channels):
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        if "roughness" in channels:
            rgh = _load_image_bytes(channels["roughness"][1], size, is_rgb=False)
            gloss = np.clip((1.0 - rgh - (1.0 - rgh).mean()) * 1.1 + 0.25, 0.05, 0.65)
            g_u8 = np.round(gloss * 255.0).astype(np.uint8)
            rgba[:, :, 0] = g_u8
            rgba[:, :, 1] = g_u8
            rgba[:, :, 2] = g_u8
            notes.append("已将 Roughness 自动反转为 XC2 Glossiness 并限制合理光泽区间")
        if "ao" in channels:
            ao = _load_image_bytes(channels["ao"][1], size, is_rgb=False)
            rgba[:, :, 1] = np.round(np.clip(ao * 0.94 + 0.06, 0.20, 1.0) * 255.0).astype(np.uint8)
        gfmt = str(targets.get("gloss_fmt", "bc7_unorm")).lower()
        out_p = DRAFT_PACK_DIR / f"{gloss_hash}_{stem_base}_gloss_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, gfmt, is_normal=False)
        written.append({"hash": gloss_hash, "role": "Gloss/AO", "file": out_p.name, "fmt": fmt, "mips": mips, "mb": round(pbytes / (1024 * 1024), 2)})

    if written:
        send_game_cmd({"action": "reload"})
        notes.append("已自动通知运行中的游戏执行热重载 (Hot Reload Textures)")
    return {"ok": len(written) > 0, "written": written, "notes": notes, "detected_channels": sorted(channels.keys())}


LIVE_UI_HTML = r"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8" />
<meta name="viewport" content="width=device-width, initial-scale=1.0" />
<title>XC2 PBR 实时联调工作台 (Live Workbench)</title>
<style>
  :root {
    --bg: #0e1218; --panel: #161c26; --panel2: #1e2634; --border: #2a3447;
    --text: #e6ecf5; --muted: #93a1b8; --accent: #4da3ff;
    --green: #3ddc97; --yellow: #f7c948; --red: #ff6b6b; --magenta: #ef44cc;
    --mono: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  }
  * { box-sizing: border-box; }
  body { margin: 0; background: var(--bg); color: var(--text); font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", "Microsoft YaHei", sans-serif; font-size: 13px; }
  header { padding: 14px 22px; background: #131924; border-bottom: 1px solid var(--border); display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center; gap: 10px; }
  h1 { margin: 0; font-size: 17px; }
  .sub { color: var(--muted); font-size: 12px; margin-top: 2px; }
  .wrap { max-width: 1460px; margin: 0 auto; padding: 16px 22px 60px; }
  .btn { background: var(--panel2); color: var(--text); border: 1px solid var(--border); border-radius: 6px; padding: 6px 12px; cursor: pointer; font-size: 12px; }
  .btn:hover { border-color: var(--accent); background: #253044; }
  .btn.primary { background: #1e4d8c; border-color: var(--accent); color: #fff; }
  .btn.magenta { background: rgba(239,68,204,.22); border-color: var(--magenta); color: #ffd4f7; }
  .btn.danger { background: rgba(255,107,107,.16); border-color: var(--red); color: #ffd0d0; }
  .btn.xs { padding: 3px 8px; font-size: 11px; }
  .banner { background: var(--panel); border: 1px solid var(--border); border-radius: 8px; padding: 12px 16px; margin-bottom: 14px; }
  .banner.warn { background: rgba(247,201,72,.12); border-color: rgba(247,201,72,.4); color: var(--yellow); }
  .banner.info { background: rgba(77,163,255,.10); border-color: rgba(77,163,255,.35); }
  .layer-tabs { display: flex; flex-wrap: wrap; gap: 6px; margin-bottom: 14px; }
  .layer-tab { background: var(--panel); border: 1px solid var(--border); border-radius: 6px; padding: 7px 12px; cursor: pointer; }
  .layer-tab.active { border-color: var(--accent); background: #1d2a3f; }
  .grid2 { display: grid; grid-template-columns: 1.5fr 1fr; gap: 16px; align-items: start; }
  @media (max-width: 1050px) { .grid2 { grid-template-columns: 1fr; } }
  .card { background: var(--panel); border: 1px solid var(--border); border-radius: 8px; overflow: hidden; margin-bottom: 14px; }
  .card-hdr { padding: 10px 14px; background: #131923; border-bottom: 1px solid var(--border); display: flex; justify-content: space-between; align-items: center; gap: 8px; flex-wrap: wrap; }
  .card-body { padding: 12px 14px; }
  table { width: 100%; border-collapse: collapse; }
  th, td { padding: 8px 9px; border-bottom: 1px solid var(--border); text-align: left; vertical-align: top; }
  th { font-size: 11px; color: var(--muted); background: #121720; }
  .mono { font-family: var(--mono); font-size: 12px; }
  .muted { color: var(--muted); font-size: 11px; }
  .thumb { width: 54px; height: 54px; border-radius: 6px; border: 1px solid var(--border); object-fit: cover; background: #0a0d12; display: block; }
  .badge { display: inline-block; padding: 2px 7px; border-radius: 999px; font-size: 11px; font-weight: 600; margin: 1px 3px 1px 0; }
  .b-green { background: rgba(61,220,151,.15); color: var(--green); border: 1px solid rgba(61,220,151,.35); }
  .b-yellow { background: rgba(247,201,72,.15); color: var(--yellow); border: 1px solid rgba(247,201,72,.35); }
  .b-red { background: rgba(255,107,107,.15); color: var(--red); border: 1px solid rgba(255,107,107,.35); }
  .b-blue { background: rgba(77,163,255,.15); color: var(--accent); border: 1px solid rgba(77,163,255,.35); }
  .b-gray { background: rgba(147,161,184,.12); color: var(--muted); border: 1px solid rgba(147,161,184,.25); }
  .dropzone {
    border: 2px dashed var(--accent);
    border-radius: 8px;
    padding: 22px 14px;
    text-align: center;
    background: rgba(77,163,255,.06);
    cursor: pointer;
    transition: background .15s;
  }
  .dropzone.over { background: rgba(77,163,255,.18); }
  select, input[type="text"] { background: var(--panel2); color: var(--text); border: 1px solid var(--border); border-radius: 5px; padding: 5px 8px; font-size: 12px; width: 100%; }
  .form-row { margin-bottom: 9px; }
  .form-row label { display: block; font-size: 11px; color: var(--muted); margin-bottom: 3px; }
  .toast { position: fixed; right: 18px; bottom: 18px; background: #1f2a3c; border: 1px solid var(--accent); color: #fff; padding: 10px 14px; border-radius: 8px; max-width: 440px; opacity: 0; pointer-events: none; transition: opacity .2s; z-index: 99; }
  .toast.show { opacity: 1; }
  .cc0-links { display: flex; flex-wrap: wrap; gap: 8px; margin-top: 8px; }
  a.btn { text-decoration: none; display: inline-block; }
</style>
</head>
<body>
<header>
  <div>
    <h1>XC2 PBR 实时联调工作台 (Live Workbench)</h1>
    <div class="sub" id="hdrSub">正在连接游戏实时拾取数据 (work/scene_scan/picked_asset.json)...</div>
  </div>
  <div style="display:flex;gap:8px;flex-wrap:wrap;">
    <button class="btn magenta" id="btnClearHl" style="display:none;" onclick="clearHighlight()">关闭品红高亮</button>
    <button class="btn" onclick="sendCmd({action:'scene_scan'}, '已通知游戏执行一次全场景扫描')">远程扫描当前视角</button>
    <button class="btn primary" onclick="sendCmd({action:'reload'}, '已通知游戏热重载 tex_override 材质包')">热重载游戏材质</button>
  </div>
</header>

<div class="wrap">
  <div class="banner info" id="guideBanner">
    <b>小白 3 步上手：</b>
    ① 在运行中的游戏里按 <b>End</b> 打开诊断面板，点击画面上你想改的草/石头/地面（Deep Pick 拾取）→ 这里会自动弹出它的全部贴图与影响范围；
    ② 点「高亮定位」在游戏里确认位置（非颜色贴图会自动联动高亮同组 Albedo 并提示）；
    ③ 从右侧推荐站点下载免费 CC0 素材 <code>.zip</code>，<b>直接拖进右侧框内</b>，自动转 DDS 并热重载进游戏看效果！
  </div>

  <div id="hlAlert" class="banner warn" style="display:none;"></div>
  <div id="layerTabs" class="layer-tabs"></div>
  <div id="mainArea"></div>
</div>

<div class="toast" id="toast"></div>

<script>
let stateData = null;
let lastMtime = 0;
let selectedLayerIdx = 0;
let activeHlKey = '';

function setHlActive(key) {
  activeHlKey = key || '';
  const btn = document.getElementById('btnClearHl');
  if (btn) btn.style.display = activeHlKey ? 'inline-block' : 'none';
}

function clearHighlight() {
  setHlActive('');
  sendCmd({ action: 'clear_highlight' }, '已关闭游戏内品红高亮');
}

function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

function showToast(msg) {
  const t = document.getElementById('toast');
  t.textContent = msg;
  t.classList.add('show');
  clearTimeout(window.__t);
  window.__t = setTimeout(() => t.classList.remove('show'), 3200);
}

function showHlAlert(msg) {
  const el = document.getElementById('hlAlert');
  if (!msg) { el.style.display = 'none'; return; }
  el.innerHTML = msg;
  el.style.display = 'block';
}

async function sendCmd(payload, toastMsg) {
  const r = await fetch('/api/cmd', { method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify(payload) });
  const j = await r.json();
  if (toastMsg) showToast(toastMsg);
  if (payload.action === 'clear_highlight') showHlAlert('');
  return j;
}

function highlightTexture(layerIdx, texIdx) {
  const layer = stateData.layers[layerIdx];
  const t = layer.textures[texIdx];
  const key = 'tex:' + t.hash;
  if (activeHlKey === key) {
    clearHighlight();
    return;
  }
  setHlActive(key);
  if (t.is_color_vis) {
    showHlAlert('');
    sendCmd({ action: 'highlight', hashes: [t.hash], fs_hash: '' }, `已高亮颜色贴图：${t.asset_name}（再双击可取消）`);
    return;
  }
  // Non-color texture: smartly link to sibling Albedo so user sees visible magenta!
  if (layer.albedo_hashes && layer.albedo_hashes.length > 0) {
    const alb = layer.albedo_hashes[0];
    showHlAlert(
      `⚠️ <b>防误解提示：</b>你点击的 <code>${esc(t.asset_name)}</code> 属于 <b>${esc(t.role)}</b>（非颜色通道），单独替换成洋红在画面上不会呈紫红色。` +
      `工作台已为你<b>自动联动高亮同材质组的颜色贴图 <code>${esc(alb.name)}</code></b>，帮你立刻在游戏里定位它所在的位置！（再双击取消高亮）`
    );
    sendCmd({ action: 'highlight', hashes: [alb.hash], fs_hash: '' }, `已自动联动高亮同组 Albedo：${alb.name}`);
  } else {
    showHlAlert(
      `⚠️ <b>通道提示：</b><code>${esc(t.asset_name)}</code> 是 <b>${esc(t.role)}</b>（纯数据/蒙版通道），且当前层未检测到颜色贴图。` +
      `高亮后画面不会呈紫红色，而是可能表现为法线扭曲、高光异常或草叶蒙版变成实心方块，这属于正常现象。`
    );
    sendCmd({ action: 'highlight', hashes: [t.hash], fs_hash: '' }, `已高亮数据贴图：${t.asset_name}（无紫红属正常）`);
  }
}

function highlightLayer(layerIdx) {
  const layer = stateData.layers[layerIdx];
  const key = 'layer:' + layer.layer;
  if (activeHlKey === key) {
    clearHighlight();
    return;
  }
  setHlActive(key);
  const hs = (layer.albedo_hashes && layer.albedo_hashes.length > 0)
    ? layer.albedo_hashes.map(x => x.hash)
    : layer.textures.map(x => x.hash);
  if (layer.albedo_hashes && layer.albedo_hashes.length > 0) {
    showHlAlert(`✅ 已高亮本层 <b>${hs.length}</b> 张颜色贴图（未锁死单一 Shader 变体，远近 LOD 会同步变紫红）。`);
  } else {
    showHlAlert(`⚠️ 本层不含明显 Albedo 颜色贴图，已尝试高亮全部 ${hs.length} 张绑定贴图（若为纯法线/蒙版层可能无紫红）。`);
  }
  sendCmd({ action: 'highlight', hashes: hs, fs_hash: '' }, `已高亮材质层 #${layer.layer}`);
}

function mapBadge(code) {
  const lbl = (stateData && stateData.map_labels && stateData.map_labels[code]) ? `${code} ${stateData.map_labels[code]}` : code;
  return `<span class="badge b-gray">${esc(lbl)}</span>`;
}

function scopeBadge(t) {
  if (t.scope === 'exclusive') return '<span class="badge b-green">🟢 仅本图独占</span>';
  if (t.scope === 'shared') return `<span class="badge b-yellow">🟡 跨 ${t.maps.length} 图共享</span>`;
  return `<span class="badge b-red">🔴 全局公共 (${t.maps.length}图)</span>`;
}

function render() {
  if (!stateData || !stateData.available || !stateData.layers || stateData.layers.length === 0) {
    document.getElementById('layerTabs').innerHTML = '';
    document.getElementById('mainArea').innerHTML = `
      <div class="card"><div class="card-body" style="padding:36px;text-align:center;color:var(--muted);">
        尚未收到游戏内的点击拾取记录。<br/><br/>
        请在运行中的游戏里按 <b>End</b> 打开调试面板，使用 <b>Deep Pick</b> 点击屏幕上任意草地/石头/物体，本页面将在 1 秒内自动刷新显示！
      </div></div>`;
    return;
  }

  document.getElementById('hdrSub').textContent =
    `当前地图：${stateData.map_name} (${stateData.map_res}) · 天气=${stateData.weather_id} · 拾取请求 #${stateData.request_id} · 全图字典覆盖 ${stateData.maps_indexed_count} 张地图`;

  if (selectedLayerIdx >= stateData.layers.length) selectedLayerIdx = 0;

  let tabs = '';
  stateData.layers.forEach((L, idx) => {
    const active = idx === selectedLayerIdx ? 'active' : '';
    const first = L.textures[0] ? L.textures[0].asset_name : L.fs_hash.slice(0, 8);
    tabs += `<div class="layer-tab ${active}" onclick="selectedLayerIdx=${idx};render()">
      <b>穿透层 #${L.layer}</b> · ${esc(L.cc0_category)}
      <div class="muted">${esc(first)} (${L.textures.length} 张贴图)</div>
    </div>`;
  });
  document.getElementById('layerTabs').innerHTML = tabs;

  const L = stateData.layers[selectedLayerIdx];
  const albDef = L.textures.find(t => t.is_color_vis);
  const nrmDef = L.textures.find(t => t.role.toLowerCase().includes('normal'));
  const alpDef = L.textures.find(t => t.rec_fmt === 'BC4_UNORM' || t.asset_name.toLowerCase().includes('_alp'));
  const glsDef = L.textures.find(t => !t.is_color_vis && !t.role.toLowerCase().includes('normal') && t.rec_fmt !== 'BC4_UNORM');

  let warnHtml = '';
  for (const w of L.warnings || []) {
    warnHtml += `<div class="banner warn" style="margin:0;border-radius:0;border-left:0;border-right:0;">⚠️ ${esc(w)}</div>`;
  }

  let rows = '';
  L.textures.forEach((t, ti) => {
    const thumb = t.has_thumb
      ? `<img class="thumb" src="/api/thumb/${t.hash}" alt="${t.hash}" />`
      : `<div class="thumb" style="display:flex;align-items:center;justify-content:center;font-size:10px;color:var(--muted);">${t.width}×${t.height}</div>`;
    const otherMaps = (t.other_maps || []).slice(0, 6).map(mapBadge).join('') +
      (t.other_maps && t.other_maps.length > 6 ? `<span class="badge b-gray">+${t.other_maps.length - 6}图</span>` : '');
    const ov = t.override
      ? `<span class="badge b-green">✅ ${esc(t.override.pack)}</span><div class="muted mono">${esc(t.override.file)}</div>`
      : '<span class="badge b-gray">未替换</span>';
    rows += `<tr ondblclick="highlightTexture(${selectedLayerIdx}, ${ti})" title="双击快速品红高亮 / 再双击取消高亮" style="cursor:pointer;">
      <td>${thumb}</td>
      <td>
        <div><b>${esc(t.asset_name)}</b></div>
        <div class="muted mono">${t.hash} · ${t.width}×${t.height} ${esc(t.orig_fmt)}</div>
        <div style="margin-top:4px;">
          <span class="badge b-blue">${esc(t.role)}</span>
          <span class="badge b-gray">推荐 ${esc(t.rec_fmt)}</span>
        </div>
      </td>
      <td>
        ${scopeBadge(t)}
        <div style="margin-top:4px;">${otherMaps || '<span class="muted">仅影响当前地图</span>'}</div>
      </td>
      <td>
        ${ov}
        <div style="margin-top:6px;">
          <button class="btn magenta xs" onclick="highlightTexture(${selectedLayerIdx}, ${ti})">高亮定位</button>
        </div>
      </td>
    </tr>`;
  });

  const optList = (defHash) => {
    let s = '<option value="">(不替换此通道)</option>';
    for (const t of L.textures) {
      const sel = (defHash && t.hash === defHash) ? 'selected' : '';
      s += `<option value="${t.hash}" ${sel}>${esc(t.asset_name)} [${t.hash.slice(0,8)} · ${esc(t.role)}]</option>`;
    }
    return s;
  };

  const qEnc = encodeURIComponent(L.cc0_query);
  document.getElementById('mainArea').innerHTML = `
  <div class="grid2">
    <div class="card">
      <div class="card-hdr">
        <div><b>你点中的物体：层 #${L.layer}（${esc(L.cc0_category)}）</b> <span class="muted mono">fs=${esc(L.fs_hash)}</span></div>
        <button class="btn magenta xs" onclick="highlightLayer(${selectedLayerIdx})">在游戏里品红高亮整层</button>
      </div>
      ${warnHtml}
      <table>
        <thead><tr><th style="width:66px;">原图</th><th>资产 & 通道</th><th style="width:240px;">跨地图影响</th><th style="width:140px;">状态 & 操作</th></tr></thead>
        <tbody>${rows}</tbody>
      </table>
    </div>

    <div>
      <div class="card">
        <div class="card-hdr"><b>① 去哪里找免费素材？（CC0 免版权）</b></div>
        <div class="card-body">
          <div class="muted">识别为 <b>${esc(L.cc0_category)}</b>，推荐直接搜索关键词 <code>${esc(L.cc0_query)}</code> 并下载 <b>2K-PNG.zip</b>：</div>
          <div class="cc0-links">
            <a class="btn primary" target="_blank" href="https://ambientcg.com/list?q=${qEnc}">去 ambientCG 找 ${esc(L.cc0_query)} ↗</a>
            <a class="btn" target="_blank" href="https://polyhaven.com/textures?q=${qEnc}">去 Poly Haven 找 ${esc(L.cc0_query)} ↗</a>
          </div>
        </div>
      </div>

      <div class="card">
        <div class="card-hdr">
          <b>② 拖入 CC0 压缩包 (.zip) 一键替换并热重载</b>
          <button class="btn danger xs" onclick="clearDraft()">清空草稿包</button>
        </div>
        <div class="card-body">
          <div class="form-row"><label>颜色贴图 (Albedo) 目标</label><select id="tAlb">${optList(albDef ? albDef.hash : '')}</select></div>
          <div class="form-row"><label>法线贴图 (Normal，DX自动转GL) 目标</label><select id="tNrm">${optList(nrmDef ? nrmDef.hash : '')}</select></div>
          <div class="form-row"><label>Early-Z / Alpha 镂空蒙版 (BC4) 目标</label><select id="tAlp">${optList(alpDef ? alpDef.hash : '')}</select></div>
          <div class="form-row"><label>光泽/AO 贴图 (Roughness自动转Gloss) 目标</label><select id="tGls">${optList(glsDef ? glsDef.hash : '')}</select></div>
          <div style="display:flex;gap:10px;align-items:center;margin-bottom:10px;">
            <div style="flex:1;"><label class="muted">输出分辨率</label>
              <select id="tSize"><option value="2048" selected>2048 × 2048 (推荐 2K)</option><option value="1024">1024 × 1024 (轻量 1K)</option></select>
            </div>
            <label style="margin-top:14px;font-size:12px;"><input type="checkbox" id="tTone" checked /> 自动对齐原图色调</label>
          </div>
          <div class="dropzone" id="dz" onclick="document.getElementById('fileIn').click()">
            <b>把下载的 CC0 .zip 压缩包（或单张 PNG）拖到这里</b>
            <div class="muted" style="margin-top:4px;">自动拆包 → 自动翻转 DX 法线 → 自动转 DDS → 自动热重载游戏</div>
          </div>
          <input type="file" id="fileIn" style="display:none;" accept=".zip,.png,.jpg,.jpeg,.tga" onchange="handleFiles(this.files)" />
          <div id="importLog" class="muted" style="margin-top:10px;"></div>
        </div>
      </div>
    </div>
  </div>`;

  const dz = document.getElementById('dz');
  dz.ondragover = (e) => { e.preventDefault(); dz.classList.add('over'); };
  dz.ondragleave = () => dz.classList.remove('over');
  dz.ondrop = (e) => { e.preventDefault(); dz.classList.remove('over'); handleFiles(e.dataTransfer.files); };
}

async function handleFiles(files) {
  if (!files || !files.length) return;
  const f = files[0];
  const log = document.getElementById('importLog');
  log.innerHTML = `正在转码并导入 <b>${esc(f.name)}</b>（2K BC7 编码需 2–8 秒，请稍候）...`;
  const buf = await f.arrayBuffer();
  const b64 = btoa(new Uint8Array(buf).reduce((s, b) => s + String.fromCharCode(b), ''));
  const targets = {
    albedo: document.getElementById('tAlb').value,
    normal: document.getElementById('tNrm').value,
    alpha: document.getElementById('tAlp').value,
    gloss: document.getElementById('tGls').value,
  };
  const r = await fetch('/api/import_cc0', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify({
      filename: f.name,
      data_b64: b64,
      targets,
      size: parseInt(document.getElementById('tSize').value, 10),
      match_tone: document.getElementById('tTone').checked,
    })
  });
  const j = await r.json();
  if (j.ok) {
    const lines = j.written.map(w => `✅ ${w.role}: ${w.file} (${w.fmt}, ${w.mb} MB)`).join('<br/>');
    const notes = (j.notes || []).map(n => `💡 ${esc(n)}`).join('<br/>');
    log.innerHTML = `<div style="color:var(--green);">${lines}</div><div style="margin-top:6px;">${notes}</div>`;
    showToast(`导入成功（${j.written.length} 张 DDS），已通知游戏热重载！`);
    pollState(true);
  } else {
    log.innerHTML = `<span style="color:var(--red);">未生成任何贴图：请确认目标槽位已选择，且压缩包内含 Color/Normal/Alpha PNG（识别到的通道：${esc((j.detected_channels||[]).join(', '))}）</span>`;
  }
}

async function clearDraft() {
  await fetch('/api/clear_draft', { method: 'POST' });
  showToast('已清空工作台草稿包并通知游戏热重载');
  pollState(true);
}

async function pollState(force = false) {
  try {
    const r = await fetch('/api/state');
    const j = await r.json();
    if (force || !stateData || j.mtime !== lastMtime) {
      const isNewPick = stateData && j.mtime !== lastMtime && j.available;
      lastMtime = j.mtime || 0;
      stateData = j;
      if (isNewPick) {
        selectedLayerIdx = 0;
        showToast(`收到游戏新拾取：${j.map_name}（${j.layers.length} 个穿透层）`);
      }
      render();
    }
  } catch (e) {}
}

pollState(true);
setInterval(() => pollState(false), 1200);
</script>
</body>
</html>
"""


class WorkbenchHandler(BaseHTTPRequestHandler):
    def log_message(self, fmt: str, *args) -> None:
        return  # keep console clean

    def _send_json(self, obj: dict, status: int = 200) -> None:
        raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path in ("/", "/index.html"):
            raw = LIVE_UI_HTML.encode("utf-8")
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return

        if parsed.path == "/api/state":
            self._send_json(STATE.enrich_picked())
            return

        if parsed.path.startswith("/api/thumb/"):
            th = parsed.path[len("/api/thumb/") :].strip().lower()
            if re.fullmatch(r"[0-9a-f]{16}", th):
                p = STATE.get_thumb_path(th)
                if p and p.exists():
                    raw = p.read_bytes()
                    self.send_response(HTTPStatus.OK)
                    self.send_header("Content-Type", "image/png")
                    self.send_header("Cache-Control", "public, max-age=3600")
                    self.send_header("Content-Length", str(len(raw)))
                    self.end_headers()
                    self.wfile.write(raw)
                    return
            self.send_error(HTTPStatus.NOT_FOUND)
            return

        self.send_error(HTTPStatus.NOT_FOUND)

    def do_POST(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        clen = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(clen) if clen > 0 else b"{}"
        try:
            data = json.loads(body.decode("utf-8"))
        except Exception:
            data = {}

        if parsed.path == "/api/cmd":
            send_game_cmd(data)
            self._send_json({"ok": True})
            return

        if parsed.path == "/api/import_cc0":
            try:
                fbytes = base64.b64decode(data.get("data_b64", ""))
                res = import_cc0_bundle(
                    str(data.get("filename", "upload.zip")),
                    fbytes,
                    dict(data.get("targets", {})),
                    size=int(data.get("size", 2048)),
                    match_tone=bool(data.get("match_tone", True)),
                )
                self._send_json(res)
            except Exception as exc:
                self._send_json({"ok": False, "error": str(exc)}, status=500)
            return

        if parsed.path == "/api/clear_draft":
            if DRAFT_PACK_DIR.exists():
                for fp in DRAFT_PACK_DIR.glob("*.dds"):
                    fp.unlink(missing_ok=True)
                for fp in DRAFT_PACK_DIR.glob("*.png"):
                    fp.unlink(missing_ok=True)
            send_game_cmd({"action": "reload"})
            self._send_json({"ok": True})
            return

        self.send_error(HTTPStatus.NOT_FOUND)


def main() -> int:
    ap = argparse.ArgumentParser(description="XC2 PBR Live Workbench local HTTP server")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=17654)
    ap.add_argument("--no-browser", action="store_true")
    args = ap.parse_args()

    url = f"http://{args.host}:{args.port}/"
    print(f"XC2 PBR Live Workbench running at {url}")
    print(f"  Dictionary : {HASH_DICT_PATH} ({len(STATE.hashes)} hashes, {len(STATE.map_labels)} map labels)")
    print(f"  Live Pick  : {PICKED_PATH}")
    print(f"  Game Bridge: {CMD_PATH}")
    print("Press Ctrl+C to stop.")

    srv = ThreadingHTTPServer((args.host, args.port), WorkbenchHandler)
    if not args.no_browser:
        webbrowser.open(url)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down workbench server.")
    finally:
        STATE.ard.close()
        srv.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
