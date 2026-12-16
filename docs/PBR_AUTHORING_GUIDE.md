# XC2 PBR Texture Authoring Guide

> **Audience:** Texture artists, Substance 3D Painter / Blender / Photoshop creators, CC0 material packers, and modders migrating from other PC modding ecosystems (including Skyrim / ENB / Community Shaders).
>
> **CLI Python Note:** Packaged release users do not need to install Python separately — replace `python tools/pbr/...` below with `app\tools\python\python.exe app\tools\pbr\...` from your install folder (or simply use the **PBR Live Workbench** UI buttons with zero command line).
>
> For end-user installation, load order (`_order.json`), and basic T3 hot-replace rules, see [TEXTURE_PACKS.md](TEXTURE_PACKS.md).

---

## 1. End-to-End Authoring Workflow

1. **Pick the target surface in-game**: Press **`End` → `Diagnostics`** → click the top **Magnifier** → left-click any surface in the scene (Deep Pick).
2. **Inspect & export a Vanilla Reference Kit**: Click **Open Workbench** in the `End` panel. The Live Workbench automatically shows every bound texture, its official XC2 asset name, channel role, and cross-map impact scope. Click **Export Vanilla Ref Kit** to decode full-resolution vanilla PNGs directly from your local `bf2.ard` along with `manifest.json`, `README.txt`, and a `pack_template/pack.json`.
3. **Author your textures** in Substance 3D Painter, Blender, Photoshop, or from CC0 sources (ambientCG / Poly Haven) following the XC2 channel and format specs below.
4. **Encode to pre-mipped DX10 DDS** using `tools/pbr/decode_scene_scan.py convert`, `texconv`, Intel Texture Works, or the Live Workbench drag-and-drop importer.
5. **Run the 6-Point Spec Audit** (`Spec Audit` button in Workbench or `python tools/pbr/pack_spec.py validate <pack_dir>`) to catch truncated payloads, missing mipmaps, wrong normal formats, or missing Early-Z masks before sharing.
6. **Hot-reload & test live**: Place your pack under `tex_override/<pack_name>/`, manage priority in the Launcher's **Texture Packs** page, and click **Hot Reload Textures** in-game or in Workbench to inspect changes immediately.

---

## 2. Standard PBR (Metal-Roughness / glTF / CC0) vs. XC2 Engine Spec

Most modern 3D tools (Substance 3D Painter, Blender Principled BSDF, Quixel, ambientCG, Poly Haven) use **Metal-Roughness PBR**. XC2's Monolith Soft engine uses a deferred G-Buffer with **OpenGL (+Y) tangent-space normals**, **Glossiness / channel-packed parameter maps**, and **separate Early-Z cutout masks** on many foliage shaders.

| Standard PBR Channel | XC2 Asset Suffix / Slot | Color Space | Recommended DDS | Key Differences & Authoring Notes |
|---|---|---|---|---|
| **Base Color / Albedo** | `_COL` (or map surface name) | **sRGB** | `BC7_SRGB` *(lightweight: `BC1_SRGB`)* | Keep physically plausible albedo luminance (~0.04–0.85; avoid crushed blacks or blown-out whites). Match vanilla color temperature so lighting and toon shading remain cohesive. |
| **Normal Map** | `_NRM` / `_NORM` | **Linear** | `BC7_UNORM` *(or `BC5_UNORM` **only** if original is `RGTC2`)* | **OpenGL (+Y up)** tangent space. If your tool outputs DirectX (-Y), **flip the Green (G) channel**. Never pack an RGB vanilla normal (`BC1`/`BC3`) as `BC5_UNORM` — shaders reading `.xyz` directly will break without Z. |
| **Roughness** | `_GLS` / `_PRM` / `temp*` | **Linear** | `BC7_UNORM` *(single-channel: `BC4_UNORM`)* | Many XC2 terrain/prop shaders expect **Glossiness (`1.0 - Roughness`)** or pack Gloss + AO + Mask across RGB channels. Always inspect the exported vanilla PNG channels before authoring! |
| **Metallic / Specular** | `_MTL` / `_MET` | **Linear** | `BC7_UNORM` | Linear scalar or packed mask. Do not tag as sRGB. |
| **Ambient Occlusion** | `_AO` / `_OCC` / packed in `temp*` | **Linear** | `BC4_UNORM` *(or `BC7_UNORM` if packed)* | Keep subtle (0.3–1.0) so it complements runtime XeGTAO / SSGI rather than double-darkening crevices. |
| **Opacity / Cutout** | `_ALP` (`RGTC1`) | **Linear** | `BC4_UNORM` | Many 3D foliage/grass shaders use a **separate Early-Z BC4 mask texture** (`_ALP`) rather than Albedo alpha. **Always replace `_COL` and `_ALP` as a matched pair** so depth silhouettes align. |
| **Emissive** | `_GLO_COL` (color) / `_GLO_MSK` (mask) | sRGB (`_COL`) / Linear (`_MSK`) | `BC7_SRGB` / `BC7_UNORM` | Emissive surfaces feed into PBR SSGI emissive bounce when `[pbr] lighting` is enabled. |
| **Material Region Mask** | `_MSK` / `_MASK` | **Linear** | `BC7_UNORM` | Controls shader-specific blending (character skin/cloth/metal zones, terrain splats). Inspect vanilla channels before editing. |

### Color Space & Runtime sRGB Inheritance
- The T3 runtime **automatically inherits sRGB vs. UNORM from the original XC2 NVN texture** (`key.srgb`), preventing accidental double-gamma even if a DDS is tagged `_TYPELESS` or `_UNORM`.
- Even so, always tag color maps (`_SRGB`) and data maps (`_UNORM`) cleanly at export time so mipmap downsampling happens in the right color space (sRGB-aware filtering for Albedo; linear / unit-renormalized filtering for Normals).

### DDS Format & VRAM Budget Reference (2048 × 2048 with Full Mipmaps)

| Format | Bytes / 4×4 Block | 2K VRAM (w/ Mips) | Best For |
|---|---:|---:|---|
| `BC7_SRGB` / `BC7_UNORM` | 16 B | **5.33 MB** | Hero Albedo, character faces/eyes, RGB normals, packed PRM maps |
| `BC5_UNORM` | 16 B | **5.33 MB** | 2-channel normals **only when vanilla format is `RGTC2`** |
| `BC4_UNORM` | 8 B | **2.67 MB** | Single-channel Early-Z `_ALP` masks, AO, single-channel Gloss |
| `BC1_SRGB` / `BC1_UNORM` | 8 B | **2.67 MB** | Lightweight opaque terrain packs |
| `BC3_SRGB` / `BC3_UNORM` | 16 B | **5.33 MB** | Legacy smooth-alpha textures |
| Uncompressed PNG | 4 B / px | **21.33 MB** | Prototyping only — convert to DDS before release |

**Hard requirements:**
- Power-of-two dimensions recommended (`1024×1024` or `2048×2048`; avoid `>4096` unless justified).
- All BCn formats **must** be multiples of 4 in width and height.
- **Full mipmap chain required** for every texture `>= 256 px` (missing mipmaps cause severe shimmering and aliasing in motion).

---

## 3. DCC Export Recipes (Substance / Blender / Photoshop / CC0)

### Substance 3D Painter
1. Open the exported vanilla PNGs from your Reference Kit to verify UV layout and channel packing.
2. In **Project Configuration**, set **Normal Map Format = OpenGL**.
3. In **Export Textures**, create a preset outputting 8-bit PNGs:
   - `BaseColor` → RGB (sRGB)
   - `Normal` → `Normal OpenGL` (Linear)
   - `Glossiness` → `Converted Maps → Glossiness` (or invert `Roughness` if the target XC2 slot is Gloss)
   - `Opacity` / `AO` / `Metallic` → Grayscale (Linear)
4. Convert your exported PNGs to pre-mipped DX10 DDS:
   ```powershell
   python tools/pbr/decode_scene_scan.py convert <your_png_dir> --out-dir tex_override/my_pack --pack-name "My 2K Pack"
   ```
   *(Uses `xc2_bc7enc` or `texconv` for BC7 if available; falls back cleanly to built-in NumPy BC1/BC4/BC5/RGBA8 with sRGB-aware and normal-renormalized mipmaps.)*

### Blender (Principled BSDF / Shader Bake)
- Blender natively uses **OpenGL (+Y)** tangent-space normal maps — no green-channel flip is needed.
- When baking Roughness for a Glossiness slot, pass Roughness through an **Invert Color** node before baking, and set Color Management View Transform to **Standard** (or export data maps as **Non-Color**).
- Bake Diffuse Color with **Direct + Indirect disabled** (Color only) so you don't bake lighting into Albedo.

### Photoshop / GIMP
- Use **Intel Texture Works** (Photoshop) or **NVIDIA Texture Tools Exporter** (standalone/Photoshop):
  - **Albedo**: `BC7 8bpp Fine (sRGB, DX11+)` + **Generate Mip Maps**
  - **RGB Normal / Packed Data**: `BC7 8bpp Fine (Linear, DX11+)` + **Generate Mip Maps**
  - **2-Channel `RGTC2` Normal**: `BC5 (Linear)` + **Generate Mip Maps**
  - **Early-Z `_ALP` Mask**: `BC4 (Linear)` + **Generate Mip Maps**
- If converting a DirectX normal map in Photoshop: select the **Green** channel in the Channels panel and press `Ctrl+I` (Invert).

### CC0 Material Bundles (3Dassets.one / ambientCG / Poly Haven / CGBookcase / TextureCan / ShareTextures)
- Download a **2K-PNG.zip** (or standard PBR `.zip`) bundle directly from any CC0 source — **3Dassets.one** searches across all major CC0 texture sites at once.
- Drag and drop the `.zip` into the **PBR Live Workbench** right-hand dropzone: it automatically unpacks, flips `NormalDX → NormalGL`, converts `Roughness → Glossiness`, optionally matches vanilla Albedo tone, encodes pre-mipped DDS into `90_workbench_draft/`, and triggers live in-game Hot Reload.

---

## 4. Migrating from Skyrim (Vanilla / ENB Complex Material / Community Shaders PBR) → XC2

Many PC texture authors come from Skyrim SE/AE + MO2. While the **Launcher's Texture Packs page** intentionally mirrors MO2's top-wins load order, **XC2's texture conventions differ from Skyrim in five critical ways**:

| Concept | Skyrim Vanilla | Skyrim ENB Complex Material | Skyrim Community Shaders PBR | **XC2 (NS2 Recomp)** |
|---|---|---|---|---|
| **Address / Matching** | Fixed virtual path (`textures/.../rock.dds`) | Fixed virtual path | Fixed virtual path + JSON PBR config | **16-hex FNV-1a content hash** prefix (`<16hex>_label.dds`) |
| **Normal Orientation** | **DirectX (-Y)** (`_n.dds`) | **DirectX (-Y)** (`_n.dds`) | **DirectX (-Y)** (`_n.dds`) | **OpenGL (+Y)** — **MUST flip Green (G) channel!** |
| **Normal Format** | `BC7` / `BC5` / `DXT5` | `BC7` / `BC5` | `BC5` / `BC7` | **`BC7_UNORM`** for RGB normals; `BC5_UNORM` **only** when vanilla is `RGTC2` |
| **Spec / Gloss / Roughness** | `_n.dds` **Alpha** = Specular / Gloss | `_m.dds`: R=EnvMask, G=Gloss, B=Metal | `_rmaos.dds`: R=Rough, G=Metal, B=AO, A=Spec | Separate or packed XC2 slots (`_GLS`, `_MTL`, `temp*`); **do not stuff Gloss into `_NRM` Alpha** unless vanilla uses it |
| **Parallax / Height** | `_p.dds` (R = Height) | `_p.dds` (R = Height) | `_p.dds` / `_d.dds` Alpha | No parallax height slot in stock XC2 shaders (micro-normals are procedural via `[pbr] world`) |
| **Foliage Cutout** | `_d.dds` Alpha (`BC3` / `BC7`) | `_d.dds` Alpha | `_d.dds` Alpha | Often a **separate `BC4_UNORM` Early-Z mask (`_ALP`)** paired with `_COL` |

### Top 5 Pitfalls for Skyrim Authors
1. **Inverted lighting bumps (DirectX → OpenGL)**: Dropping a Skyrim `_n.dds` straight into XC2 makes crevices look like ridges under sunlight. Always invert the Green channel (`G = 255 - G`).
2. **Packing Gloss into Normal Alpha**: XC2 normal maps generally do not read specular/gloss from `_NRM.a` the way Skyrim `_n.dds` does; check the exported Reference Kit to see which slot actually carries gloss/roughness.
3. **Blindly using `BC5_UNORM` for all normals**: Skyrim's shaders always reconstruct Z from `.xy`, whereas several XC2 shaders read `.xyz` directly from RGB normal maps. Only use `BC5_UNORM` when the Workbench / Reference Kit shows original format `RGTC2`.
4. **Forgetting the Early-Z `_ALP` mask on grass/leaves**: Replacing only the leaf `_COL` texture leaves the vanilla grass silhouette in the Early-Z depth prepass. Replace both `_COL` and `_ALP` together.
5. **Cross-map shared hashes**: Because XC2 matches by content hash rather than per-cell paths, one rock or tree bark hash may be shared across 4+ Titans. Always check the **Impact Scope badge** (`Map-Exclusive` / `Shared` / `Global Shared` / `Character Model`) in the Live Workbench before publishing.

---

## 5. Vanilla Reference Kit Export & 6-Point Spec Audit

### Exporting a Vanilla Reference Kit
- **In Live Workbench**: Pick any surface in-game, select the layer tab, and click **Export Vanilla Ref Kit**. Full-resolution vanilla PNGs are written to `work/ref_kits/<map>_<asset>_<timestamp>/` along with `manifest.json`, `README.txt`, and `pack_template/pack.json`.
- **Via CLI**:
  ```powershell
  python tools/pbr/pack_spec.py export-ref <16hex_hash_1> <16hex_hash_2> -o work/ref_kits/my_kit --title "Gormott Rock"
  ```

### Running the 6-Point Spec Audit (`validate`)
- **In Live Workbench**: Click **Spec Audit (6-Point)** in the top bar, choose any pack under `tex_override/`, and click **Run 6-Point Spec Audit**.
- **Via CLI** (also available via `decode_scene_scan.py validate`):
  ```powershell
  python tools/pbr/pack_spec.py validate tex_override/my_pack
  ```

| # | Audit Check | What It Verifies |
|---|---|---|
| **1** | **16-Hex Naming & `pack.json`** | Valid `^[0-9a-fA-F]{16}` filename prefixes, duplicate hash detection inside the same pack, valid `pack.json` syntax & metadata. |
| **2** | **DDS Header, Format & Payload** | Valid DX10 / DX9 DDS header, T3-supported format, exact byte-length verification across all mipmap levels (catches truncated files), flags uncompressed `.png` files for release. |
| **3** | **Dimensions, 4×4 Alignment & Mipmaps** | Power-of-two advisory, mandatory 4×4 block alignment for BCn, VRAM warning above 4096 px, and full mipmap chain verification (`mip_count = 1` on `>=256 px` is a hard `FAIL`). |
| **4** | **Channel Format & sRGB/UNORM** | Catches `BC5_UNORM` used on RGB vanilla normals (`FAIL`), advises `BC4_UNORM` on single-channel `_ALP` masks, and flags mismatched `_SRGB` vs `_UNORM` tags. |
| **5** | **Normal Orientation & Mask Sanity** | Lightweight mip-0 pixel audit on decodable textures: checks tangent-space normal Z (`B` channel mean), catches all-black cutout masks (`FAIL` — invisible mesh!), and flags pitch-black / blown-out Albedo. |
| **6** | **XC2 Hash Dictionary & Early-Z Pairing** | Cross-checks every hash against your local all-map `hash_dict.json`, reports global multi-map impact, and warns if a `_COL` texture is replaced without its paired `_ALP` Early-Z mask. |

---

## 6. Packaging & Distribution Checklist

Before uploading your texture pack as a `.zip` or `.7z`:
- [ ] All textures converted to **pre-mipped DX10 DDS** (zero loose `.png` files left in the release archive).
- [ ] `pack.json` included at the pack root (`name`, `version`, `author`, `description`, `map_res`).
- [ ] **6-Point Spec Audit** reports `0 FAIL` (and every remaining `WARN` is intentional).
- [ ] Drag-and-drop tested in the Launcher's **Texture Packs** page (installs cleanly, shows green health indicator in-game).
- [ ] Third-party CC0 / open-source textures credited in a `CREDITS.txt` inside the pack folder.

---
---

<a id="中文"></a>
# XC2 PBR 材质包专业创作指南

> **适用对象：** 材质美术师、Substance 3D Painter / Blender / Photoshop 创作者、CC0 材质打包作者，以及从其他 PC Mod 生态（包括《上古卷轴5 / Skyrim》、ENB、Community Shaders）迁移而来的 Mod 作者。
>
> **命令行路径说明：** 正式发布包玩家无需单独安装 Python——将下文命令中的 `python tools/pbr/...` 替换为安装目录下的 `app\tools\python\python.exe app\tools\pbr\...` 即可（或直接点选 **PBR 实时工作台** 按钮零命令行完成）。
>
> 普通玩家安装、加载顺序（`_order.json`）与 T3 热替换基础规则请见 [TEXTURE_PACKS.md](TEXTURE_PACKS.md)。

---

## 1. 专业创作端到端流程

1. **游戏内精准拾取**：在运行中的游戏里按 **`End` → `诊断与实验`** → 点击顶部**放大镜** → 左键点击画面中想重绘的物体（Deep Pick 穿透拾取）。
2. **导出原版参考套件**：在 `End` 面板点击**打开工作台**。实时工作台会自动列出该物体绑定的全部贴图、官方资产名、通道语义及跨地图影响范围。点击**导出原版参考套件**，直接从本机 `bf2.ard` 解码导出全分辨率原版 PNG，并自动生成 `manifest.json`、`README.txt` 与 `pack_template/pack.json`。
3. **在 DCC 软件中制作贴图**：将原版参考图导入 Substance 3D Painter、Blender、Photoshop 或参照 CC0 素材（ambientCG / Poly Haven）制作，遵守下文 XC2 通道与格式规范。
4. **编码为带完整 Mipmap 的 DX10 DDS**：使用 `tools/pbr/decode_scene_scan.py convert`、`texconv`、Intel Texture Works 或工作台右侧拖拽区一键转码。
5. **运行 6 项 Spec 自动体检**：在工作台点击**材质包 Spec 体检**（或命令行运行 `python tools/pbr/pack_spec.py validate <材质包目录>`），发包前自动拦截截断文件、漏 Mipmap、错误法线格式或漏配 Early-Z 蒙版等问题。
6. **热重载实机验收**：将材质包放入 `tex_override/<包名>/`，在启动器**材质包**页调整优先级，并在游戏内或工作台点击**热重载游戏材质**即时查看效果。

---

## 2. 通用标准 PBR（Metal-Roughness / glTF / CC0）与 XC2 引擎规格对照

现代 3D 创作软件（Substance 3D Painter、Blender Principled BSDF、Quixel、ambientCG、Poly Haven）普遍采用 **Metal-Roughness PBR**。XC2 的 Monolith Soft 延迟渲染管线则采用 **OpenGL (+Y 朝上) 切线空间法线**、**光泽度 / 多通道打包参数图**，以及植被常用的**独立 Early-Z 镂空蒙版**。

| 通用标准 PBR 通道 | XC2 常见后缀 / 槽位 | 色彩空间 | 推荐 DDS 格式 | 关键差异与制作要点 |
|---|---|---|---|---|
| **Base Color / Albedo（基础底色）** | `_COL`（或场景地表名） | **sRGB** | `BC7_SRGB` *（轻量：`BC1_SRGB`）* | 保持物理合理的反照率亮度（约 0.04–0.85，避免死黑或过曝全白）；色温尽量贴合原版以维持卡通/PBR 光照协调。 |
| **Normal Map（法线贴图）** | `_NRM` / `_NORM` | **Linear（线性）** | `BC7_UNORM` *（**仅原版为 `RGTC2` 时**用 `BC5_UNORM`）* | **OpenGL (+Y 朝上)** 切线空间。若软件默认输出 DirectX (-Y)，**务必翻转绿 (G) 通道**。切勿把原版 RGB 法线（`BC1`/`BC3`）压成 `BC5_UNORM`，直接读 `.xyz` 的 Shader 会丢失 Z 通道变异常。 |
| **Roughness（粗糙度）** | `_GLS` / `_PRM` / `temp*` | **Linear（线性）** | `BC7_UNORM` *（单通道：`BC4_UNORM`）* | 许多 XC2 地形/物件 Shader 期望**光泽度（`Gloss = 1.0 - Roughness`）**，或将 Gloss + AO + Mask 打包在 RGB 多通道中。制作前请务必先查看导出的原版 PNG 各通道内容！ |
| **Metallic / Specular（金属度/高光）** | `_MTL` / `_MET` | **Linear（线性）** | `BC7_UNORM` | 线性标量或打包蒙版，切勿标记为 sRGB。 |
| **Ambient Occlusion（环境光遮蔽）** | `_AO` / `_OCC` / 打包于 `temp*` | **Linear（线性）** | `BC4_UNORM` *（多通道打包用 `BC7_UNORM`）* | 强度保持克制（0.3–1.0），与运行时 XeGTAO / SSGI 互补而非在缝隙处双重发黑。 |
| **Opacity / Cutout（镂空蒙版）** | `_ALP`（`RGTC1`） | **Linear（线性）** | `BC4_UNORM` | 许多 3D 立草/水草/树叶使用**独立的 Early-Z BC4 镂空蒙版（`_ALP`）** 而非 Albedo Alpha。**替换 `_COL` 时必须成套替换 `_ALP`**，否则深度剪影会与颜色错位。 |
| **Emissive（自发光）** | `_GLO_COL`（底色）/ `_GLO_MSK`（蒙版） | sRGB（`_COL`）/ 线性（`_MSK`） | `BC7_SRGB` / `BC7_UNORM` | 开启 `[pbr] lighting` 后，自发光表面会参与 SSGI 间接光反弹。 |
| **Material Region Mask（材质区域蒙版）** | `_MSK` / `_MASK` | **Linear（线性）** | `BC7_UNORM` | 控制角色皮肤/布料/金属分区或地形混合权重，修改前先检查原版各通道含义。 |

### 色彩空间与运行时 sRGB 自动继承
- T3 运行时会**严格从原版 XC2 NVN 贴图继承 sRGB / UNORM 属性**（`key.srgb`），即使 DDS 被标成 `_TYPELESS` 或 `_UNORM`，也不会出现双重 Gamma 发白。
- 尽管如此，导出时仍应规范区分 `_SRGB`（颜色）与 `_UNORM`（数据），以确保 Mipmap 下采样在正确的色彩空间内进行（Albedo 走 sRGB 线性混合，法线走单位向量重归一化滤波）。

### DDS 压缩格式与显存参考（2048 × 2048 含完整 Mipmap）

| 格式 | 字节 / 4×4 块 | 2K 显存（含 Mip） | 适用场景 |
|---|---:|---:|---|
| `BC7_SRGB` / `BC7_UNORM` | 16 B | **5.33 MB** | 高品质颜色、角色面部/眼睛、RGB 法线、多通道参数图 |
| `BC5_UNORM` | 16 B | **5.33 MB** | 2 通道法线（**仅当原版为 `RGTC2` 时使用**） |
| `BC4_UNORM` | 8 B | **2.67 MB** | 单通道 Early-Z `_ALP` 镂空蒙版、AO、单通道 Gloss |
| `BC1_SRGB` / `BC1_UNORM` | 8 B | **2.67 MB** | 轻量级不透明地表包 |
| `BC3_SRGB` / `BC3_UNORM` | 16 B | **5.33 MB** | 传统平滑透明贴图 |
| 未压缩 PNG | 4 B / 像素 | **21.33 MB** | 仅适合临时原型调试——正式发布前请务必转为 DDS |

**硬性底线：**
- 建议使用 2 的幂次尺寸（推荐 `1024×1024` 或 `2048×2048`；非必要不超过 `4096`）。
- 所有 BCn 块压缩格式的宽高**必须是 4 的倍数**。
- 所有 `>= 256 px` 贴图**必须包含完整 Mipmap 链**（仅 1 层 Mip 会在远景移动时产生剧烈闪烁与摩尔纹）。

---

## 3. 主流 DCC 软件导出指南（Substance / Blender / Photoshop / CC0）

### Substance 3D Painter
1. 先打开「原版参考套件」导出的 PNG 确认 UV 布局与通道打包方式。
2. 在 **Project Configuration** 中将 **Normal Map Format 设为 OpenGL**。
3. 在 **Export Textures** 中导出 8-bit PNG：
   - `BaseColor` → RGB（sRGB）
   - `Normal` → `Normal OpenGL`（Linear）
   - `Glossiness` → `Converted Maps → Glossiness`（若目标 XC2 槽位为光泽度，可直接反转 Roughness）
   - `Opacity` / `AO` / `Metallic` → 灰度（Linear）
4. 一键批量转为带完整 Mipmap 的 DX10 DDS：
   ```powershell
   python tools/pbr/decode_scene_scan.py convert <你的PNG目录> --out-dir tex_override/my_pack --pack-name "My 2K Pack"
   ```
   *（自动优先调用 `xc2_bc7enc` 或 `texconv` 编码 BC7；若未安装则无缝回退至内置 NumPy BC1/BC4/BC5/RGBA8 编码器，同样生成 sRGB 感知与法线重归一化 Mipmap。）*

### Blender（Principled BSDF / 烘焙）
- Blender 原生就是 **OpenGL (+Y)** 切线空间法线，无需翻转绿通道。
- 为光泽度槽位烘焙 Roughness 时，在节点中串一个 **Invert Color** 节点，并将数据贴图设为 **Non-Color**。
- 烘焙 Diffuse Color 时取消勾选 Direct / Indirect（仅保留 Color），避免把光照烤进 Albedo。

### Photoshop / GIMP
- 推荐使用 **Intel Texture Works**（PS 插件）或 **NVIDIA Texture Tools Exporter**：
  - **颜色贴图**：`BC7 8bpp Fine (sRGB, DX11+)` + 勾选 **Generate Mip Maps**
  - **RGB 法线 / 多通道参数图**：`BC7 8bpp Fine (Linear, DX11+)` + 勾选 **Generate Mip Maps**
  - **2 通道 `RGTC2` 法线**：`BC5 (Linear)` + 勾选 **Generate Mip Maps**
  - **Early-Z `_ALP` 蒙版**：`BC4 (Linear)` + 勾选 **Generate Mip Maps**
- 在 PS 中将 DirectX 法线转为 OpenGL：在「通道」面板单选 **绿 (Green)** 通道，按 `Ctrl+I` 反相即可。

### CC0 素材站（3Dassets.one / ambientCG / Poly Haven / CGBookcase / TextureCan / ShareTextures）
- 推荐通过 **3Dassets.one** 一站式聚合搜索，或直接前往 ambientCG、Poly Haven、CGBookcase、TextureCan、ShareTextures 下载 **2K-PNG.zip** 压缩包，拖入 **PBR 实时工作台**右侧拖拽区即可：工作台会自动拆包、翻转 `NormalDX → NormalGL`、反转 `Roughness → Glossiness`、自动对齐原图色调、生成带 Mipmap 的 DDS 写入 `90_workbench_draft/`，并通知游戏热重载。

---

## 4. 从《上古卷轴5 / Skyrim》（原版 / ENB Complex Material / Community Shaders PBR）迁移速查

很多 PC 材质作者有丰富的老滚5 + MO2 制作经验。虽然我们的**启动器材质包页面**特意对齐了 MO2 的顶部优先加载逻辑，但 **XC2 的贴图引擎规范与老滚5 存在 5 个核心差异**：

| 维度 | Skyrim 原版 | Skyrim ENB Complex Material | Skyrim Community Shaders PBR | **XC2（NS2 重编译）** |
|---|---|---|---|---|
| **资产寻址方式** | 固定虚拟路径（`textures/.../rock.dds`） | 固定虚拟路径 | 固定虚拟路径 + PBR JSON 配置 | **16 位十六进制 FNV-1a 内容哈希**前缀（`<16hex>_备注.dds`） |
| **法线方向约定** | **DirectX (-Y)**（`_n.dds`） | **DirectX (-Y)**（`_n.dds`） | **DirectX (-Y)**（`_n.dds`） | **OpenGL (+Y)** —— **必须翻转绿 (G) 通道！** |
| **法线压缩格式** | `BC7` / `BC5` / `DXT5` | `BC7` / `BC5` | `BC5` / `BC7` | RGB 法线用 **`BC7_UNORM`**；仅原版为 `RGTC2` 时用 `BC5_UNORM` |
| **高光 / 光泽 / 粗糙度** | `_n.dds` 的 **Alpha** 存 Specular / Gloss | `_m.dds`：R=EnvMask、G=Gloss、B=Metal | `_rmaos.dds`：R=Rough、G=Metal、B=AO、A=Spec | 独立或打包在 XC2 参数图（`_GLS`、`_MTL`、`temp*`）；**不要习惯性把 Gloss 塞进 `_NRM` Alpha** |
| **视差 / 高度图** | `_p.dds`（R=Height） | `_p.dds`（R=Height） | `_p.dds` / `_d.dds` Alpha | 原版 XC2 Shader 无视差高度槽位（微观起伏由 `[pbr] world` 程序化微法线提供） |
| **植被镂空透明** | `_d.dds` Alpha（`BC3`/`BC7`） | `_d.dds` Alpha | `_d.dds` Alpha | 许多草叶使用**独立 `BC4_UNORM` Early-Z 蒙版（`_ALP`）** 与 `_COL` 配对 |

### 老滚作者最容易踩的 5 个坑
1. **凹凸光照反了（DirectX → OpenGL）**：直接把老滚 `_n.dds` 放进 XC2 会导致阳光下凹陷变凸起。务必把绿通道取反（`G = 255 - G`）。
2. **习惯把 Gloss 塞进法线 Alpha**：XC2 大多数法线贴图不从 `_NRM.a` 读高光/光泽度；请以导出的「原版参考套件」为准，确认真正承载光泽/粗糙度的贴图槽位。
3. **所有法线无脑压 `BC5_UNORM`**：老滚 Shader 统一由 `.xy` 重建 Z，但 XC2 不少 Shader 直接采样 RGB 法线的 `.xyz`。只有工作台/参考套件标明原版格式为 `RGTC2` 时才用 `BC5_UNORM`。
4. **草叶/树叶漏换独立 Early-Z `_ALP` 蒙版**：只换 `_COL` 颜色图会导致游戏 Early-Z 深度预通道仍按原版轮廓裁剪。请成套替换 `_COL` + `_ALP`。
5. **忽略跨地图共享哈希**：XC2 按内容哈希而非单地图路径匹配，一张岩石或树皮哈希可能同时被 4 张以上巨神兽地图共用。发包前务必在工作台确认**跨地图影响徽章**（`仅本图独占` / `跨图共享` / `全局公共` / `角色模型`）。

---

## 5. 原版参考套件导出与 6 项 Spec 自动体检

### 一键导出原版参考套件
- **在实时工作台**：游戏内点选任意物体后，在对应穿透层标题栏点击**导出原版参考套件**。全分辨率原版 PNG 与 `manifest.json`、`README.txt`、`pack_template/pack.json` 会自动输出到 `work/ref_kits/<地图>_<资产名>_<时间戳>/`。
- **命令行 CLI**：
  ```powershell
  python tools/pbr/pack_spec.py export-ref <16位哈希1> <16位哈希2> -o work/ref_kits/my_kit --title "古拉岩石"
  ```

### 运行 6 项 Spec 自动体检（`validate`）
- **在实时工作台**：点击顶部**材质包 Spec 体检**，选择 `tex_override/` 下的任意材质包，点击**开始 6 项 Spec 体检**即可查看 6 张红绿灯卡片与逐文件诊断明细。
- **命令行 CLI**（也支持 `decode_scene_scan.py validate`）：
  ```powershell
  python tools/pbr/pack_spec.py validate tex_override/my_pack
  ```

| 序号 | 体检项目 | 检查内容 |
|---|---|---|
| **1** | **16 位哈希命名与 `pack.json`** | 校验 `^[0-9a-fA-F]{16}` 文件名前缀、包内重复哈希冲突、`pack.json` JSON 语法与元数据完整性。 |
| **2** | **DDS 头部、格式与载荷完整性** | 校验 DX10 / DX9 头部合法性、T3 运行时格式支持、按全部 Mipmap 层精确核对载荷字节数（拦截损坏/截断文件），并提醒包内残留的未压缩 `.png`。 |
| **3** | **分辨率、4×4 块对齐与 Mipmap 链** | 检查 2 的幂次建议、BCn 强制 4×4 块对齐、>4096 显存预警，以及完整 Mipmap 链校验（`>=256 px` 若 `mip_count=1` 直接判 `FAIL`）。 |
| **4** | **通道压缩格式与 sRGB/UNORM 匹配** | 拦截对原版 RGB 法线误用 `BC5_UNORM`（`FAIL`），建议单通道 `_ALP` 使用 `BC4_UNORM`，提醒 `_SRGB` / `_UNORM` 错标。 |
| **5** | **法线朝向与蒙版像素健康抽检** | 对可离线解码的贴图做 mip-0 像素抽检：核验切线空间法线 Z（蓝通道均值）、拦截全黑镂空蒙版（`FAIL`——会导致模型隐身），并提示死黑/过曝 Albedo。 |
| **6** | **XC2 全图字典命中与 Early-Z 成套校验** | 对照本机全图 `hash_dict.json` 校验哈希存在性、提示全局多图影响范围，并在替换了植被 `_COL` 却漏配 `_ALP` Early-Z 蒙版时发出警告。 |

---

## 6. 发包前自检清单

打包 `.zip` / `.7z` 分享给社区前，请确认：
- [ ] 全部贴图已转为**带完整 Mipmap 的 DX10 DDS**（正式包中不残留散装 `.png`）。
- [ ] 包根目录包含完整的 `pack.json`（`name`、`version`、`author`、`description`、`map_res`）。
- [ ] **6 项 Spec 自动体检**结果为 `0 FAIL`（若有 `WARN` 均已确认属有意为之）。
- [ ] 在启动器**材质包**页面拖拽导入测试通过，实机运行状态灯呈绿色。
- [ ] 若使用了 CC0 / 开源第三方素材，在包内附带 `CREDITS.txt` 注明来源与协议。
