# XC2 Texture Packs & T3 Hot-Replace Specification

The T3 texture hot-replace loader matches textures by their 64-bit FNV-1a content hash (`<16-hex-chars>`) and supports both **zero-decode DDS** (pre-compressed BCn with pre-generated mipmaps, uploaded straight via `vkCmdCopyBufferToImage`) and **PNG** (decoded on CPU with automatic mipmap generation).

When the `tex_override/` directory is empty or missing, the loader has **zero runtime overhead**.

### Where to Place Texture Packs

| Installation Type | Default Path | Notes |
|---|---|---|
| **Packaged Release** | `<install_root>/tex_override/` | Sits right next to `xc2_boot.exe`, `mods/`, and `save/` |
| **Source / Dev (`play.ps1 -Profile dev`)** | `work/tex_override/` | Resolved next to `work/save-301/` (if `<cwd>/tex_override` does not exist) |
| **Custom Override** | `NXRT_TEX_OVERRIDE_DIR=<path>` | Environment variable overrides automatic discovery |

---

## 1. Directory Layout & Precedence

```text
tex_override/                         # <install_root>/tex_override/ (or work/tex_override/ in dev)
├── _order.json                       # Optional launcher-managed load order & enable/disable state
├── <16hex>_optional_label.dds        # Root loose overrides (HIGHEST priority — dev iteration)
├── 01_characters_2k/                 # Pack directory (arbitrary nested subfolders allowed)
│   ├── pack.json                     # Optional metadata (enabled, priority, name, ...)
│   ├── f5a726bf65c9ab4c_nia_eye.dds
│   └── eyes/
│       └── 4eee3f8f43081220_rex_eye.dds
├── 02_uraya_pbr_2k/
│   ├── pack.json
│   └── ...
└── 99_wip_disabled/                  # Ignored automatically (_disabled / .disabled / leading '.')
```

### Resolution Rules (Deterministic)

1. **Launcher `_order.json` (optional)**: Managed automatically by the Launcher's **Texture Packs** page (`{"order": ["top_pack", ...], "disabled": ["off_pack", ...]}`). Index `0` in `order` has the **highest priority** among packs (top of list wins conflicts, matching the Mods page). Any folder in `disabled` is skipped without modifying its `pack.json`.
2. **Disabling a pack**: A pack directory is skipped if its name starts with `.`, ends with `_disabled` or `.disabled`, appears in `_order.json`'s `disabled` list, or (when not listed in `_order.json`) its `pack.json` sets `"enabled": false`.
3. **Pack layering**: Packs listed in `_order.json` override unlisted packs; unlisted packs fall back to `(priority ascending, folder_name ascending)` where higher `priority` (or later alphabetical folder name) wins.
4. **Root overrides**: Loose files directly in `tex_override/` always override all pack folders.
5. **Format preference**: Within the same priority layer, `.dds` always beats `.png` for the same 16-hex hash.
6. **Filename rule**: The filename stem must start with 16 hex digits (`0-9a-fA-F`), optionally followed by `_`, `-`, or `.` and a human-readable label (e.g. `8738cbe4a02a1088_uraya_rock_albedo.dds`).

### Optional `pack.json`

```json
{
  "name": "Uraya 2K PBR Pack",
  "version": "1.0.0",
  "author": "Community",
  "enabled": true,
  "priority": 10,
  "map_res": "ma07a",
  "description": "High-resolution BC7/BC5 terrain and water overrides for Uraya."
}
```

---

## 2. Supported DDS Formats & Color Space Rules

Both **DX10** (`DXGI_FORMAT_*`) and legacy **DX9** (`DXT1/3/5`, `ATI1/BC4U`, `ATI2/BC5U`, 32-bit `RGBA8/BGRA8`) 2D DDS files with full mipmap chains are supported.

| Format | Bytes / 4×4 block | VRAM vs 2K RGBA8 PNG (21.3 MB) | Recommended Use |
|---|---:|---:|---|
| **BC7** (`BC7_UNORM` / `BC7_SRGB`) | 16 B | **5.33 MB (−75%)** | High-quality Albedo, character eyes/faces, RGB normal maps |
| **BC5** (`BC5_UNORM`) | 16 B | **5.33 MB (−75%)** | 2-channel normal maps (`.xy` only) & 2-channel Gloss/AO maps |
| **BC4** (`BC4_UNORM`) | 8 B | **2.67 MB (−87.5%)** | Single-channel AO, Gloss, Roughness, or Glow masks |
| **BC1** (`BC1_UNORM` / `BC1_SRGB`) | 8 B | **2.67 MB (−87.5%)** | Opaque terrain Albedo / lightweight packs |
| **BC3** (`BC3_UNORM` / `BC3_SRGB`) | 16 B | **5.33 MB (−75%)** | Textures with smooth alpha gradients |
| **RGBA8** (`R8G8B8A8`) | 4 B / px | 21.3 MB (0%) | Lossless pre-mipped fallback |

> **Automatic sRGB / UNORM Inheritance**: The runtime strictly inherits sRGB vs UNORM from the original XC2 NVN texture (`key.srgb`), preventing accidental double-gamma or washed-out colors even if a DDS is tagged `_TYPELESS` or `_UNORM`.
>
> **Normal Map Convention**: XC2 world terrain normal maps use **OpenGL (+Y up)** tangent space. Only use `BC5_UNORM` when the target shader reconstructs Z from `.xy` (original texture is BC5); if a shader reads `.xyz`, use `BC7_UNORM` or `BC1_UNORM`.

---

## 3. Authoring & Conversion CLI (`tools/pbr/decode_scene_scan.py`)

```powershell
# 1. Decode multi-camera scene scans into a material blueprint (with official asset names)
python tools/pbr/decode_scene_scan.py decode ma07a --top 20

# 2. Pack CC0 PBR materials directly into a DDS texture pack (uses texconv for BC7 if installed,
#    otherwise falls back cleanly to built-in NumPy BC1/BC4/BC5/RGBA8 with full mipmaps)
python tools/pbr/decode_scene_scan.py pack my_plan.json --format dds

# 3. Convert an existing folder of override PNGs into a pre-mipped DDS pack
python tools/pbr/decode_scene_scan.py convert work/tex_override --out-dir work/tex_override/01_uraya_2k --pack-name "Uraya 2K"

# 4. Run the 6-point Spec audit on a pack before sharing
python tools/pbr/pack_spec.py validate work/tex_override/01_uraya_2k
```

In-game, press **`End` → `诊断与实验 / Diagnostics`** and click **`热重载材质 / Hot Reload Textures`** to rescan packs and hot-swap overrides live without restarting.

For channel conventions (Standard PBR & Skyrim → XC2 migration), DCC export presets, Vanilla Reference Kit export, and the full 6-point Spec audit, see [PBR_AUTHORING_GUIDE.md](PBR_AUTHORING_GUIDE.md).
