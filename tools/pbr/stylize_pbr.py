#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
XC2 Painterly Style Fusion (画风保真融合) Stylized PBR Converter.

Converts generic photorealistic CC0 PBR materials (ambientCG, Poly Haven, Substance, etc.)
into Monolith-compatible painterly XC2 DDS texture overrides:
  1. Albedo: tileable frequency separation — preserves the vanilla texture's low-frequency
     painterly color blocks, moss/weathering gradients, and palette while injecting only
     denoised mid-frequency structural micro-detail from the PBR source.
  2. Normal: auto DirectX -> OpenGL (+Y) flip, tileable high-frequency noise suppression
     (eliminates DSLR grain & TAAU/FSR shimmer), large-scale relief extraction at painterly
     strength (0.55–0.70), optional vanilla normal blend, and strict +Z unit renormalization.
  3. Roughness / AO: denoised Roughness -> XC2 Glossiness conversion with material-aware
     response curves and soft AO floor so surfaces neither look plastic nor crush to black.
  4. Output: pre-mipped DX10 DDS files via `dds_codec.py`, ready for `pack_spec.py` 6-point audit.
"""
from __future__ import annotations

import argparse
import io
import json
import math
import re
import sys
import zipfile
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter

PBR_DIR = Path(__file__).resolve().parent
if str(PBR_DIR) not in sys.path:
    sys.path.insert(0, str(PBR_DIR))

import dds_codec  # noqa: E402
import pack_spec  # noqa: E402


@dataclass(frozen=True)
class MaterialPreset:
    name: str
    label_zh: str
    label_en: str
    albedo_detail: float
    albedo_lowpass_sigma: float
    albedo_grain_sigma: float
    albedo_chroma_keep: float
    normal_strength: float
    normal_denoise_sigma: float
    vanilla_normal_blend: float
    gloss_center: float
    gloss_min: float
    gloss_max: float
    ao_floor: float


MATERIAL_PRESETS: dict[str, MaterialPreset] = {
    "default": MaterialPreset(
        name="default",
        label_zh="通用风格化 (均衡)",
        label_en="Stylized Balanced",
        albedo_detail=0.45,
        albedo_lowpass_sigma=14.0,
        albedo_grain_sigma=0.8,
        albedo_chroma_keep=0.82,
        normal_strength=0.62,
        normal_denoise_sigma=1.6,
        vanilla_normal_blend=0.25,
        gloss_center=0.25,
        gloss_min=0.06,
        gloss_max=0.58,
        ao_floor=0.24,
    ),
    "rock": MaterialPreset(
        name="rock",
        label_zh="岩石 / 悬崖 / 地面",
        label_en="Rock / Cliff / Ground",
        albedo_detail=0.52,
        albedo_lowpass_sigma=16.0,
        albedo_grain_sigma=0.9,
        albedo_chroma_keep=0.85,
        normal_strength=0.68,
        normal_denoise_sigma=1.8,
        vanilla_normal_blend=0.25,
        gloss_center=0.22,
        gloss_min=0.05,
        gloss_max=0.55,
        ao_floor=0.22,
    ),
    "foliage": MaterialPreset(
        name="foliage",
        label_zh="草地 / 苔藓 / 植被",
        label_en="Grass / Moss / Foliage",
        albedo_detail=0.38,
        albedo_lowpass_sigma=12.0,
        albedo_grain_sigma=0.7,
        albedo_chroma_keep=0.88,
        normal_strength=0.55,
        normal_denoise_sigma=1.5,
        vanilla_normal_blend=0.30,
        gloss_center=0.28,
        gloss_min=0.08,
        gloss_max=0.52,
        ao_floor=0.30,
    ),
    "wood_arch": MaterialPreset(
        name="wood_arch",
        label_zh="木石建筑 / 城墙 / 瓦片",
        label_en="Wood & Masonry Architecture",
        albedo_detail=0.48,
        albedo_lowpass_sigma=14.0,
        albedo_grain_sigma=0.8,
        albedo_chroma_keep=0.82,
        normal_strength=0.64,
        normal_denoise_sigma=1.5,
        vanilla_normal_blend=0.25,
        gloss_center=0.24,
        gloss_min=0.06,
        gloss_max=0.54,
        ao_floor=0.24,
    ),
    "cloth": MaterialPreset(
        name="cloth",
        label_zh="织物 / 皮革 / 旗帜",
        label_en="Cloth / Leather / Banner",
        albedo_detail=0.32,
        albedo_lowpass_sigma=10.0,
        albedo_grain_sigma=0.7,
        albedo_chroma_keep=0.90,
        normal_strength=0.55,
        normal_denoise_sigma=1.2,
        vanilla_normal_blend=0.35,
        gloss_center=0.20,
        gloss_min=0.05,
        gloss_max=0.45,
        ao_floor=0.28,
    ),
}


def get_preset(name: str | None) -> MaterialPreset:
    key = (name or "default").strip().lower()
    return MATERIAL_PRESETS.get(key, MATERIAL_PRESETS["default"])


def _gaussian_blur_tileable(arr_f32: np.ndarray, radius: float) -> np.ndarray:
    """Fast tileable Gaussian blur using Pillow's C filter with wrap padding."""
    if radius <= 0.05:
        return arr_f32.copy()
    is_2d = arr_f32.ndim == 2
    h, w = arr_f32.shape[:2]
    pad = max(1, min(min(h, w) // 2, int(math.ceil(radius * 2.5))))
    if is_2d:
        padded = np.pad(arr_f32, ((pad, pad), (pad, pad)), mode="wrap")
        u8 = np.clip(np.round(padded * 255.0), 0, 255).astype(np.uint8)
        blurred = Image.fromarray(u8, mode="L").filter(ImageFilter.GaussianBlur(radius=float(radius)))
        out = np.asarray(blurred, dtype=np.float32) / 255.0
        return out[pad : pad + h, pad : pad + w]

    c = arr_f32.shape[2]
    padded = np.pad(arr_f32, ((pad, pad), (pad, pad), (0, 0)), mode="wrap")
    u8 = np.clip(np.round(padded * 255.0), 0, 255).astype(np.uint8)
    mode = "RGB" if c == 3 else "RGBA"
    blurred = Image.fromarray(u8, mode=mode).filter(ImageFilter.GaussianBlur(radius=float(radius)))
    out = np.asarray(blurred, dtype=np.float32) / 255.0
    return out[pad : pad + h, pad : pad + w, :]


def load_image_f32(src: Path | bytes, size: int | None = None, *, is_rgb: bool = True) -> np.ndarray:
    """Load an image from path or raw bytes into float32 [0, 1] RGB (H,W,3) or L (H,W)."""
    if isinstance(src, (bytes, bytearray)):
        im = Image.open(io.BytesIO(src))
    else:
        im = Image.open(src)
    with im:
        if size is not None and im.size != (size, size):
            im = im.resize((size, size), Image.Resampling.LANCZOS)
        arr = np.asarray(im, dtype=np.float32)
    if arr.size and float(arr.max()) > 255.0:
        arr = arr / 65535.0
    else:
        arr = arr / 255.0
    arr = np.clip(arr, 0.0, 1.0)
    if is_rgb:
        if arr.ndim == 2:
            return np.stack([arr, arr, arr], axis=-1)
        return arr[:, :, :3].copy()
    if arr.ndim == 3:
        return arr[:, :, 0].copy()
    return arr.copy()


def stylize_albedo(
    pbr_rgb: np.ndarray,
    vanilla_rgb: np.ndarray | None = None,
    *,
    preset: str = "default",
    detail_strength: float | None = None,
    lowpass_sigma: float | None = None,
    chroma_keep: float | None = None,
) -> np.ndarray:
    """
    Painterly Style Fusion Albedo synthesis:
      - When `vanilla_rgb` is supplied: preserves vanilla's low-frequency painterly palette,
        moss/weathering patches, and value hierarchy, while injecting denoised mid-frequency
        structural detail from `pbr_rgb`.
      - When `vanilla_rgb` is None: suppresses DSLR micro-grain and keeps albedo in a
        physically plausible painterly range [0.03, 0.88].
    """
    pr = get_preset(preset)
    d_str = pr.albedo_detail if detail_strength is None else float(np.clip(detail_strength, 0.0, 1.2))
    sigma_lo = pr.albedo_lowpass_sigma if lowpass_sigma is None else max(2.0, float(lowpass_sigma))
    c_keep = pr.albedo_chroma_keep if chroma_keep is None else float(np.clip(chroma_keep, 0.0, 1.0))

    # Scale blur radii proportionally to texture resolution (baseline 1024px)
    res_scale = max(0.25, min(pbr_rgb.shape[0], pbr_rgb.shape[1]) / 1024.0)
    r_grain = pr.albedo_grain_sigma * res_scale
    r_low = sigma_lo * res_scale

    pbr_clean = _gaussian_blur_tileable(pbr_rgb, r_grain)

    if vanilla_rgb is None:
        return np.clip(pbr_clean, 0.03, 0.88).astype(np.float32)

    if vanilla_rgb.shape[:2] != pbr_rgb.shape[:2]:
        v_u8 = np.clip(np.round(vanilla_rgb * 255.0), 0, 255).astype(np.uint8)
        v_im = Image.fromarray(v_u8, mode="RGB").resize(
            (pbr_rgb.shape[1], pbr_rgb.shape[0]), Image.Resampling.LANCZOS
        )
        van = np.asarray(v_im, dtype=np.float32) / 255.0
    else:
        van = vanilla_rgb.astype(np.float32)

    pbr_low = _gaussian_blur_tileable(pbr_clean, r_low)
    pbr_mid = pbr_clean - pbr_low

    # Separate mid-frequency detail into luminance + restrained chroma so PBR color cast
    # never overrides XC2's hand-painted moss/stone/wood hues.
    dl = (
        0.2126 * pbr_mid[:, :, 0]
        + 0.7152 * pbr_mid[:, :, 1]
        + 0.0722 * pbr_mid[:, :, 2]
    )[:, :, None]
    dc = pbr_mid - dl

    # Gently attenuate detail on very dark or very bright vanilla areas to avoid clipping
    van_luma = (
        0.2126 * van[:, :, 0]
        + 0.7152 * van[:, :, 1]
        + 0.0722 * van[:, :, 2]
    )[:, :, None]
    headroom = np.clip(1.0 - np.abs(van_luma - 0.5) * 1.1, 0.35, 1.0)

    out = van + (d_str * headroom) * (dl + (1.0 - c_keep) * dc)
    # Keep physically plausible bounds without crushing vanilla highlights
    hi_cap = np.maximum(0.88, van.max(axis=-1, keepdims=True))
    return np.clip(out, 0.03, np.minimum(hi_cap, 0.94)).astype(np.float32)


def stylize_normal(
    pbr_nrm_rgb: np.ndarray,
    vanilla_nrm_rgb: np.ndarray | None = None,
    *,
    preset: str = "default",
    flip_y: bool = False,
    strength: float | None = None,
    denoise_sigma: float | None = None,
    vanilla_blend: float | None = None,
) -> np.ndarray:
    """
    Large-scale denoised painterly tangent-space Normal (OpenGL +Y):
      - Auto-flips G channel when `flip_y=True` (DirectX -> OpenGL).
      - Denoises XY with a tileable Gaussian filter to strip noisy photorealistic micro-grain
        that causes TAAU/FSR shimmering at distance.
      - Scales relief to painterly range (default 0.55–0.70), optionally blends with vanilla
        normal, and strictly renormalizes with Z >= 0.25 so +Z always points outward.
    """
    pr = get_preset(preset)
    n_str = pr.normal_strength if strength is None else float(np.clip(strength, 0.1, 1.5))
    d_sig = pr.normal_denoise_sigma if denoise_sigma is None else max(0.0, float(denoise_sigma))
    v_blend = pr.vanilla_normal_blend if vanilla_blend is None else float(np.clip(vanilla_blend, 0.0, 0.85))

    nrm = pbr_nrm_rgb.astype(np.float32).copy()
    if flip_y:
        nrm[:, :, 1] = 1.0 - nrm[:, :, 1]

    res_scale = max(0.25, min(nrm.shape[0], nrm.shape[1]) / 1024.0)
    if d_sig > 0.05:
        nrm = _gaussian_blur_tileable(nrm, d_sig * res_scale)

    vx = (nrm[:, :, 0] * 2.0 - 1.0) * n_str
    vy = (nrm[:, :, 1] * 2.0 - 1.0) * n_str

    if vanilla_nrm_rgb is not None and v_blend > 0.01:
        if vanilla_nrm_rgb.shape[:2] != nrm.shape[:2]:
            vu8 = np.clip(np.round(vanilla_nrm_rgb * 255.0), 0, 255).astype(np.uint8)
            vim = Image.fromarray(vu8, mode="RGB").resize(
                (nrm.shape[1], nrm.shape[0]), Image.Resampling.LANCZOS
            )
            van = np.asarray(vim, dtype=np.float32) / 255.0
        else:
            van = vanilla_nrm_rgb.astype(np.float32)
        van_x = van[:, :, 0] * 2.0 - 1.0
        van_y = van[:, :, 1] * 2.0 - 1.0
        vx = vx * (1.0 - v_blend) + van_x * v_blend
        vy = vy * (1.0 - v_blend) + van_y * v_blend

    # Clamp XY slope length to <= 0.92 so Z stays strongly positive (+Z)
    xy_len2 = vx * vx + vy * vy
    too_steep = xy_len2 > (0.92 * 0.92)
    if np.any(too_steep):
        scale = 0.92 / np.sqrt(np.maximum(xy_len2[too_steep], 1e-6))
        vx[too_steep] *= scale
        vy[too_steep] *= scale
        xy_len2 = vx * vx + vy * vy

    vz = np.sqrt(np.maximum(1.0 - xy_len2, 0.0625))
    inv_len = 1.0 / np.maximum(np.sqrt(vx * vx + vy * vy + vz * vz), 1e-6)
    out = np.empty_like(nrm, dtype=np.float32)
    out[:, :, 0] = np.clip(vx * inv_len * 0.5 + 0.5, 0.0, 1.0)
    out[:, :, 1] = np.clip(vy * inv_len * 0.5 + 0.5, 0.0, 1.0)
    out[:, :, 2] = np.clip(vz * inv_len * 0.5 + 0.5, 0.0, 1.0)
    return out


def stylize_roughness_ao(
    roughness: np.ndarray | None = None,
    ao: np.ndarray | None = None,
    *,
    preset: str = "default",
) -> np.ndarray:
    """
    Convert PBR Roughness + optional AO into XC2-compatible Glossiness/AO RGBA8 array.
    R/B carry denoised painterly Glossiness; G carries soft-floored AO (or Gloss if no AO).
    """
    pr = get_preset(preset)
    ref = roughness if roughness is not None else ao
    if ref is None:
        raise ValueError("Either roughness or ao must be provided")
    h, w = ref.shape[:2]
    res_scale = max(0.25, min(h, w) / 1024.0)

    rgba = np.full((h, w, 4), 255, dtype=np.uint8)
    if roughness is not None:
        rgh = _gaussian_blur_tileable(roughness.astype(np.float32), 0.9 * res_scale)
        raw_gloss = 1.0 - rgh
        # Recenter variance around preset gloss_center while preserving material contrast
        gloss = np.clip(
            (raw_gloss - float(raw_gloss.mean())) * 0.95 + pr.gloss_center,
            pr.gloss_min,
            pr.gloss_max,
        )
        g_u8 = np.clip(np.round(gloss * 255.0), 0, 255).astype(np.uint8)
        rgba[:, :, 0] = g_u8
        rgba[:, :, 1] = g_u8
        rgba[:, :, 2] = g_u8

    if ao is not None:
        ao_clean = _gaussian_blur_tileable(ao.astype(np.float32), 0.7 * res_scale)
        ao_soft = np.clip(ao_clean * (1.0 - pr.ao_floor) + pr.ao_floor, pr.ao_floor, 1.0)
        rgba[:, :, 1] = np.clip(np.round(ao_soft * 255.0), 0, 255).astype(np.uint8)

    return rgba


def detect_pbr_channels_from_zip(zip_bytes: bytes) -> dict[str, tuple[str, bytes]]:
    """Detect standard CC0 / Substance PBR channel images inside a zip archive."""
    channels: dict[str, tuple[str, bytes]] = {}
    with zipfile.ZipFile(io.BytesIO(zip_bytes)) as zf:
        for info in zf.infolist():
            if info.is_dir():
                continue
            bn = Path(info.filename).name
            bl = bn.lower()
            if not bl.endswith((".png", ".jpg", ".jpeg", ".tga", ".webp")):
                continue
            raw = zf.read(info)
            _classify_channel_bytes(channels, bn, raw)
    return channels


def detect_pbr_channels_from_dir(folder: Path) -> dict[str, tuple[str, bytes]]:
    """Detect standard CC0 / Substance PBR channel images inside a local directory."""
    channels: dict[str, tuple[str, bytes]] = {}
    for p in sorted(folder.rglob("*")):
        if not p.is_file():
            continue
        bl = p.name.lower()
        if not bl.endswith((".png", ".jpg", ".jpeg", ".tga", ".webp")):
            continue
        _classify_channel_bytes(channels, p.name, p.read_bytes())
    return channels


def _classify_channel_bytes(channels: dict[str, tuple[str, bytes]], bn: str, raw: bytes) -> None:
    bl = bn.lower()
    if any(k in bl for k in ("color", "albedo", "diff", "basecolor", "col.", "_col", "-col")):
        channels.setdefault("color", (bn, raw))
    elif any(k in bl for k in ("normalgl", "norm_gl", "nor_gl", "nrm_gl")):
        channels["normal_gl"] = (bn, raw)
    elif any(k in bl for k in ("normaldx", "norm_dx", "nor_dx", "nrm_dx")):
        channels.setdefault("normal_dx", (bn, raw))
    elif any(k in bl for k in ("normal", "_nrm", "-nrm", "_nor", "-nor")):
        channels.setdefault("normal_gl", (bn, raw))
    elif any(k in bl for k in ("rough", "_rgh", "-rgh")):
        channels.setdefault("roughness", (bn, raw))
    elif any(k in bl for k in ("ambientocclusion", "_ao", "-ao", "occlusion")):
        channels.setdefault("ao", (bn, raw))
    elif any(k in bl for k in ("opacity", "alpha", "mask")):
        channels.setdefault("alpha", (bn, raw))


def convert_material_set(
    channels: dict[str, tuple[str, bytes]],
    targets: dict[str, str],
    out_dir: Path,
    *,
    stem_base: str = "stylized",
    size: int = 2048,
    preset: str = "default",
    stylized: bool = True,
    detail_strength: float | None = None,
    normal_strength: float | None = None,
    vanilla_albedo: np.ndarray | None = None,
    vanilla_normal: np.ndarray | None = None,
) -> dict:
    """
    Convert a detected PBR channel dictionary into pre-mipped XC2 DDS overrides in `out_dir`.
    Returns {"ok", "written", "notes", "detected_channels", "preset", "stylized"}.
    """
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    pr = get_preset(preset)
    written: list[dict] = []
    notes: list[str] = []

    # 1. Albedo
    alb_hash = str(targets.get("albedo", "")).strip().lower()
    if alb_hash and "color" in channels:
        cname, cbytes = channels["color"]
        col = load_image_f32(cbytes, size=size, is_rgb=True)
        if stylized:
            col = stylize_albedo(
                col,
                vanilla_albedo,
                preset=pr.name,
                detail_strength=detail_strength,
            )
            if vanilla_albedo is not None:
                notes.append(
                    f"Albedo 已启用「画风保真融合」（保留原版低频色块/青苔分布 + PBR 中高频微结构，预设={pr.name}，源={cname}）"
                )
            else:
                notes.append(
                    f"Albedo 已启用风格化去噪与物理色域保护（未提供原版图，预设={pr.name}，源={cname}）"
                )
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        rgba[:, :, :3] = np.clip(np.round(col * 255.0), 0, 255).astype(np.uint8)
        if "alpha" in channels:
            alp = load_image_f32(channels["alpha"][1], size=size, is_rgb=False)
            rgba[:, :, 3] = np.clip(np.round(alp * 255.0), 0, 255).astype(np.uint8)
        alb_fmt = str(targets.get("albedo_fmt", "bc7_srgb")).lower()
        out_p = out_dir / f"{alb_hash}_{stem_base}_col_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, alb_fmt, is_normal=False)
        written.append({
            "hash": alb_hash,
            "role": "Albedo",
            "file": out_p.name,
            "fmt": fmt,
            "mips": mips,
            "mb": round(pbytes / (1024 * 1024), 2),
        })

    # 2. Normal
    nrm_hash = str(targets.get("normal", "")).strip().lower()
    if nrm_hash and ("normal_gl" in channels or "normal_dx" in channels):
        if "normal_gl" in channels:
            nname, nbytes = channels["normal_gl"]
            flip_g = False
        else:
            nname, nbytes = channels["normal_dx"]
            flip_g = True
            notes.append(f"检测到 DirectX 法线 ({nname})，已自动翻转 G 通道适配 XC2 OpenGL +Y")
        nrm = load_image_f32(nbytes, size=size, is_rgb=True)
        eff_str = (
            (pr.normal_strength if normal_strength is None else float(normal_strength))
            if stylized
            else (0.85 if normal_strength is None else float(normal_strength))
        )
        eff_denoise = pr.normal_denoise_sigma if stylized else 0.0
        eff_vblend = pr.vanilla_normal_blend if (stylized and vanilla_normal is not None) else 0.0
        nrm_out = stylize_normal(
            nrm,
            vanilla_normal if stylized else None,
            preset=pr.name,
            flip_y=flip_g,
            strength=eff_str,
            denoise_sigma=eff_denoise,
            vanilla_blend=eff_vblend,
        )
        if stylized:
            notes.append(
                f"Normal 已提取去碎噪大尺度起伏（强度 {eff_str:.2f}，平滑半径 {eff_denoise:.1f}px，防远景闪烁）"
            )
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        rgba[:, :, :3] = np.clip(np.round(nrm_out * 255.0), 0, 255).astype(np.uint8)
        nrm_fmt = str(targets.get("normal_fmt", "bc7_unorm")).lower()
        out_p = out_dir / f"{nrm_hash}_{stem_base}_nrm_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, nrm_fmt, is_normal=True)
        written.append({
            "hash": nrm_hash,
            "role": "NormalGL",
            "file": out_p.name,
            "fmt": fmt,
            "mips": mips,
            "mb": round(pbytes / (1024 * 1024), 2),
        })

    # 3. Early-Z / Alpha BC4 Mask
    alp_hash = str(targets.get("alpha", "")).strip().lower()
    if alp_hash and "alpha" in channels:
        aname, abytes = channels["alpha"]
        alp = load_image_f32(abytes, size=size, is_rgb=False)
        u8 = np.clip(np.round(alp * 255.0), 0, 255).astype(np.uint8)
        rgba = np.full((size, size, 4), 255, dtype=np.uint8)
        rgba[:, :, 0] = u8
        rgba[:, :, 1] = u8
        rgba[:, :, 2] = u8
        out_p = out_dir / f"{alp_hash}_{stem_base}_alp_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, "bc4_unorm", is_normal=False)
        written.append({
            "hash": alp_hash,
            "role": "Early-Z Alpha Mask",
            "file": out_p.name,
            "fmt": fmt,
            "mips": mips,
            "mb": round(pbytes / (1024 * 1024), 2),
        })
        notes.append(f"已同步生成 Early-Z BC4 镂空蒙版 ({aname})")

    # 4. Gloss / AO
    gloss_hash = str(targets.get("gloss", "")).strip().lower()
    if gloss_hash and ("roughness" in channels or "ao" in channels):
        rgh_arr = load_image_f32(channels["roughness"][1], size=size, is_rgb=False) if "roughness" in channels else None
        ao_arr = load_image_f32(channels["ao"][1], size=size, is_rgb=False) if "ao" in channels else None
        rgba = stylize_roughness_ao(rgh_arr, ao_arr, preset=pr.name)
        notes.append(
            f"已合成风格化 Gloss/AO（预设={pr.name}，光泽区间 [{pr.gloss_min:.2f}, {pr.gloss_max:.2f}]，AO 下限 {pr.ao_floor:.2f}）"
        )
        gfmt = str(targets.get("gloss_fmt", "bc7_unorm")).lower()
        out_p = out_dir / f"{gloss_hash}_{stem_base}_gloss_{size}.dds"
        fmt, mips, pbytes = dds_codec.encode_rgba_to_dds(rgba, out_p, gfmt, is_normal=False)
        written.append({
            "hash": gloss_hash,
            "role": "Gloss/AO",
            "file": out_p.name,
            "fmt": fmt,
            "mips": mips,
            "mb": round(pbytes / (1024 * 1024), 2),
        })

    return {
        "ok": len(written) > 0,
        "written": written,
        "notes": notes,
        "detected_channels": sorted(channels.keys()),
        "preset": pr.name,
        "stylized": stylized,
    }


def _ensure_pack_json(out_dir: Path, name: str, author: str, map_res: str) -> None:
    pj = out_dir / "pack.json"
    if pj.exists():
        return
    meta = {
        "name": name or out_dir.name,
        "version": "1.0.0",
        "author": author or "Community Author",
        "enabled": True,
        "priority": 50,
        "map_res": map_res or "",
        "description": "Generated by XC2 Painterly Style Fusion Converter (画风保真融合).",
    }
    pj.write_text(json.dumps(meta, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(
        description="XC2 Painterly Style Fusion (画风保真融合) Stylized PBR Converter"
    )
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_conv = sub.add_parser("convert", help="Convert one PBR .zip or folder into stylized XC2 DDS overrides")
    p_conv.add_argument("--pbr", required=True, help="Path to CC0 PBR .zip archive or folder containing PNG/JPG maps")
    p_conv.add_argument("--out-dir", required=True, help="Output texture pack directory")
    p_conv.add_argument("--albedo-hash", default="", help="Target 16-hex hash for Albedo")
    p_conv.add_argument("--normal-hash", default="", help="Target 16-hex hash for Normal")
    p_conv.add_argument("--alpha-hash", default="", help="Target 16-hex hash for Early-Z Alpha mask (BC4)")
    p_conv.add_argument("--gloss-hash", default="", help="Target 16-hex hash for Gloss/AO")
    p_conv.add_argument("--normal-fmt", default="bc7_unorm", help="DDS format for normal map (bc7_unorm or bc5_unorm)")
    p_conv.add_argument("--vanilla-albedo", default="", help="Optional vanilla reference Albedo PNG for frequency fusion")
    p_conv.add_argument("--vanilla-normal", default="", help="Optional vanilla reference Normal PNG for subtle relief blend")
    p_conv.add_argument("--preset", default="default", choices=sorted(MATERIAL_PRESETS.keys()))
    p_conv.add_argument("--size", type=int, default=2048, help="Output square texture resolution (default: 2048)")
    p_conv.add_argument("--detail-strength", type=float, default=None, help="Override Albedo mid-freq detail strength (0.0–1.2)")
    p_conv.add_argument("--normal-strength", type=float, default=None, help="Override Normal relief strength (0.55–0.70 recommended)")
    p_conv.add_argument("--raw", action="store_true", help="Disable painterly stylization (raw CC0 conversion)")
    p_conv.add_argument("--pack-name", default="", help="Optional pack.json display name")
    p_conv.add_argument("--author", default="", help="Optional pack.json author")
    p_conv.add_argument("--map-res", default="", help="Optional pack.json map_res tag (e.g. ma05a)")
    p_conv.add_argument("--validate", action="store_true", help="Run 6-point pack_spec.py audit after conversion")
    p_conv.add_argument("--json", action="store_true", help="Print machine-readable JSON result")

    p_batch = sub.add_parser("batch", help="Batch-convert multiple materials from a JSON plan into a pack")
    p_batch.add_argument("plan", help="Path to batch JSON plan")
    p_batch.add_argument("--validate", action="store_true", help="Run 6-point pack_spec.py audit after batch")
    p_batch.add_argument("--json", action="store_true", help="Print machine-readable JSON result")

    args = ap.parse_args()

    if args.cmd == "convert":
        pbr_path = Path(args.pbr)
        if not pbr_path.exists():
            print(f"ERROR: PBR source not found: {pbr_path}", file=sys.stderr)
            return 1
        channels = (
            detect_pbr_channels_from_zip(pbr_path.read_bytes())
            if pbr_path.is_file() and pbr_path.suffix.lower() == ".zip"
            else detect_pbr_channels_from_dir(pbr_path)
        )
        van_alb = load_image_f32(Path(args.vanilla_albedo), size=args.size, is_rgb=True) if args.vanilla_albedo else None
        van_nrm = load_image_f32(Path(args.vanilla_normal), size=args.size, is_rgb=True) if args.vanilla_normal else None
        stem = re.sub(r"[^0-9a-zA-Z]+", "_", pbr_path.stem).strip("_").lower()[:24] or "stylized"
        out_dir = Path(args.out_dir)
        res = convert_material_set(
            channels,
            {
                "albedo": args.albedo_hash,
                "normal": args.normal_hash,
                "alpha": args.alpha_hash,
                "gloss": args.gloss_hash,
                "normal_fmt": args.normal_fmt,
            },
            out_dir,
            stem_base=stem,
            size=args.size,
            preset=args.preset,
            stylized=not args.raw,
            detail_strength=args.detail_strength,
            normal_strength=args.normal_strength,
            vanilla_albedo=van_alb,
            vanilla_normal=van_nrm,
        )
        if res["ok"]:
            _ensure_pack_json(out_dir, args.pack_name, args.author, args.map_res)
        if args.validate and res["ok"]:
            res["audit"] = pack_spec.validate_pack(out_dir)
        if args.json:
            print(json.dumps(res, indent=2, ensure_ascii=False))
        else:
            print(f"Converted {len(res['written'])} DDS file(s) -> {out_dir}")
            for w in res["written"]:
                print(f"  - {w['role']}: {w['file']} ({w['fmt']}, {w['mips']} mips, {w['mb']} MB)")
            for n in res["notes"]:
                print(f"  * {n}")
        return 0 if res["ok"] else 1

    if args.cmd == "batch":
        plan_path = Path(args.plan)
        plan = json.loads(plan_path.read_text(encoding="utf-8"))
        out_dir = Path(plan["out_dir"])
        if not out_dir.is_absolute():
            out_dir = (plan_path.parent / out_dir).resolve()
        results = []
        for idx, item in enumerate(plan.get("materials", [])):
            src = Path(item["pbr"])
            if not src.is_absolute():
                src = (plan_path.parent / src).resolve()
            ch = (
                detect_pbr_channels_from_zip(src.read_bytes())
                if src.is_file() and src.suffix.lower() == ".zip"
                else detect_pbr_channels_from_dir(src)
            )
            sz = int(item.get("size", plan.get("size", 2048)))
            va = item.get("vanilla_albedo")
            vn = item.get("vanilla_normal")
            van_alb = load_image_f32((plan_path.parent / va).resolve() if va and not Path(va).is_absolute() else Path(va), size=sz, is_rgb=True) if va else None
            van_nrm = load_image_f32((plan_path.parent / vn).resolve() if vn and not Path(vn).is_absolute() else Path(vn), size=sz, is_rgb=True) if vn else None
            stem = re.sub(r"[^0-9a-zA-Z]+", "_", str(item.get("name") or src.stem)).strip("_").lower()[:24] or f"mat_{idx}"
            r = convert_material_set(
                ch,
                item.get("targets", {}),
                out_dir,
                stem_base=stem,
                size=sz,
                preset=str(item.get("preset", plan.get("preset", "default"))),
                stylized=bool(item.get("stylized", True)),
                detail_strength=item.get("detail_strength"),
                normal_strength=item.get("normal_strength"),
                vanilla_albedo=van_alb,
                vanilla_normal=van_nrm,
            )
            results.append(r)
        _ensure_pack_json(
            out_dir,
            str(plan.get("pack_name", out_dir.name)),
            str(plan.get("author", "")),
            str(plan.get("map_res", "")),
        )
        out_obj = {"ok": any(r["ok"] for r in results), "out_dir": str(out_dir), "items": results}
        if args.validate and out_obj["ok"]:
            out_obj["audit"] = pack_spec.validate_pack(out_dir)
        if args.json:
            print(json.dumps(out_obj, indent=2, ensure_ascii=False))
        else:
            total_w = sum(len(r["written"]) for r in results)
            print(f"Batch complete: {total_w} DDS file(s) written to {out_dir}")
        return 0 if out_obj["ok"] else 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
