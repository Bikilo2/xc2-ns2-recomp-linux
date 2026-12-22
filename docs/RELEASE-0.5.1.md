# XC2 NS2 Recomp v0.5.1 — A Closer Look at Alrest

> **Built out of love. Please support the official release and the future of the Xenoblade series.**

## Which file do I download?

| file | what it is | do I need it? |
|---|---|---|
| `XC2-package-dist-0.5.1.zip` | full player package: `0.5.1` launcher, `xc2_rt.dll`, `xc2_setup.py`, `tools/pbr` workbench, full toolchain | **yes** — new installs, manual upgrades, or `v0.2.2+` one-click **About → Updates** |
| `xc2-launcher-0.5.1-src.zip` | launcher source code | no |

*(Exact SHA-256 checksums are in `SHA256SUMS.txt` on the release page.)*

---

After every major release, there is always a quick point release meant to catch and fix what turns up in the wild. **`v0.5.1` started out as that quick follow-up—except it ended up not quite so small.**

Alongside a thorough round of community fixes (solving 4K AV1 cutscene OOM crashes, missing G-Buffer decals, handheld 16:10 display distortion, AMD RADV shield artifacts, Wardrobe F1 menu sync, grass AO balance, and Dual Aegis dynamic-slot guards), this release brings out the **6DoF Free Camera & Hide 2D HUD photo mode** that was carefully polished on a local experimental branch, and delivers a **full R0–R5-A leap for the Deferred PBR pipeline**—spanning physical water and auto-detected waterfalls, far screen-space and local-light shadows, exposure-space tone mapping, foreground-safe full-res DoF, Painterly Style Fusion for texture packs, and **R5-A Hi-Z Visibility Bitmask SSGI** promoted to the default SSGI path.

---

## Community Pull Request — Handheld Mode 16:10 / Native Resolution Fix ([#257](https://github.com/weile10000/xc2-ns2-recomp/pull/257), fixes [#250](https://github.com/weile10000/xc2-ns2-recomp/issues/250))

A warm thank-you to **@ItsPoofy** for another clean, root-cause pull request right after `v0.5.0`:

- **Skip docked ultrawide / native-res overrides in handheld mode (`xc2_native_res.cpp`)**: In handheld mode (`[am] operation_mode = handheld`), XC2 ignores the docked mode table (`0x8d9ce0` / docked mode 5), rebuilds at `1280x720 → 1920x1080`, and applies a `1920x1080` window crop. Skipping docked `ultrawide` / `native_res` / `res_class` overrides in `resolve_render_intent()` and `live_res_apply()` keeps handheld output cleanly aligned with the engine's `1920x1080` crop without distorting `ScnObjCam` aspect on 16:10 handhelds (such as Steam Deck) and other handheld setups.

---

## 6DoF Free Camera & Hide 2D HUD Photo Mode ([#219](https://github.com/weile10000/xc2-ns2-recomp/issues/219))

> **Opt-in (off by default):** Enable **Free Camera** in **F1 → Gameplay** (`[xc2] freecam`), then press **`Insert`** anytime to detach the camera and **`H`** to hide the 2D HUD—live, with no restart.

Polished on a local experimental branch and split cleanly into `main`, Alrest now has a full **6DoF Free Camera & Clean Photo Mode** built right into the runtime:

- **Full 6DoF flight & framing**: Fly anywhere around scenes with `WASD` + `Space`/`E` (up) / `Ctrl`/`Q` (down), mouse look, `Z`/`C` roll (`R` or `Home` to reset), `[` `]` or `PgUp`/`PgDn` vertical FOV, `+`/`-` speed adjustment, and `Shift` (3× fast) / `Alt` (0.25× slow) precision modifiers.
- **Park-camera mode (`Shift+Insert`)**: Detach input lock so the camera stays parked at your chosen angle while you walk Rex, Pyra, and Mythra right into the frame.
- **Clean 2D HUD toggle (`H`)**: Hides all 2D UI cleanly in both **SDR and HDR** by presenting the pre-UI `hudless_view` buffer, automatically restoring the HUD when you exit Free Camera.
- **3 camera pose presets**: Save and recall up to 3 exact camera positions/orientations right in **F1 → Gameplay**—handy for scenic photography, Dual Aegis shots, and pixel-aligned A/B comparisons.

<details>
<summary><strong>For developers: how Free Camera & Hide HUD work under the hood (zero-relift)</strong></summary>

- Implemented as a self-contained module (`xc2/src/camera/xc2_freecam.{h,cpp}`, `xc2_freecam_math.h`) hooking `ml::ScnObjCam::updateViewMatrix` (`0x7100bbb0c0`) before CPU frustum culling and shadow-cascade matrix construction, without mutating upstream `GfCamera` state.
- Session-only `nxrt::extras::set_hide_hud` / `hide_hud_enabled` in `third_party/fefw-recomp` (`nvn_hdr_ui.cpp`, `nvn_present.cpp`) reuses the existing pre-UI `hudless_view` copy for zero-artifact SDR & HDR capture.

</details>

---

## Deferred PBR Evolution (R0–R5-A): Water, Shadows, DoF & Hi-Z Bitmask SSGI

What started as post-0.5.0 PBR tuning grew into a full multi-stage upgrade across the entire Deferred PBR pipeline (still opt-in via **F1 → Graphics**):

- **R5-A Hi-Z Visibility Bitmask SSGI (now the default SSGI path)**: Promoted from experimental opt-in to the production default SSGI implementation (`ssgi_enable = true` under PBR) with near-zero incremental frame cost and clean indirect light bounce; temporary toggle clutter has been removed.
- **R3-A & R3-B Next-Gen Physical Water & Auto-Detected Forward Waterfalls**:
  - Deferred water receives physical shading with distance-calmed SSR that stays composed from shore to horizon.
  - Forward waterfalls across the entire game (**all 61 shader variants**) are now auto-detected via SPIR-V reflection and processed across multi-batch draws with exposure-aware optical tuning, preserving the original waterfall structure without "blue jelly" tinting at mid/far distances.
- **R4-A Shadows & Default True Sun Angle**: Adds 24-step far screen-space shadows, dual-channel `rg16f` Top-2 local-light anti-leak shadows, default PCSS, and default-on `csm_true_sun_angle`.
- **R2-A & R2-B Exposure-Space Tone Mapping & Foreground-Safe DoF**: Introduces an exposure-space hue-preserving ToneMap soft shoulder alongside a full-resolution, foreground-safe Scatter-as-Gather Depth of Field pass with live health/status readouts.
- **R0 / R1 World Profile Engine & R4-B Painterly Style Fusion**: Cleanly splits legacy paths with a live world-profile health check, adds the zero-C++ **Painterly Style Fusion** texture converter (`tools/pbr/stylize_pbr.py`) guarded by `semantic_mat.bin` so characters are never accidentally overwritten, and adds launcher texture-pack spec audit & automatic safe rollback.

---

## Stability, Display & Community Issue Fixes

A huge thank-you to everyone who filed detailed logs, screenshots, and repros right after `v0.5.0`:

- **4K AV1 Cutscene OOM Crash Fix ([#264](https://github.com/weile10000/xc2-ns2-recomp/issues/264), [#265](https://github.com/weile10000/xc2-ns2-recomp/issues/265), [#261](https://github.com/weile10000/xc2-ns2-recomp/issues/261))**: `#184`'s dense-grass buffer expansion in `v0.5.0` consumed +37 MiB from the game's fixed 114 MiB GPU dynamic pool (`0x308BC81000`), leaving too little headroom for 4K triple-buffered NV12 AV1 cutscenes (35.6 MiB) and causing a null-pointer `memset` crash. Added `entryhook 71008d5a00` to expand the pool to **178 MiB (+64 MiB)**—verified crash-free on 4K AV1 playback.
- **Pre-Deferred G-Buffer Decals Restored ([#262](https://github.com/weile10000/xc2-ns2-recomp/issues/262))**: Depth-read-only decal draws (roof/wall moss and surface markings) were prematurely triggering `overwrite_col/etc/nom` G-Buffer capture before decals finished drawing. Decals now pass through cleanly and G-Buffer MRTs refresh before `DrShdLgtClustered`.
- **Dual Aegis Story / Merc Group & NG+ Slot Guard**: Removed hardcoded Blade slots `0/3` in `xc2_dual_aegis.cpp` in favor of live validation via `GfData::isBladeInActiveParty`, `getBladeDriverId`, and `getDriverBladeSlot`—preventing mismatches during story/Merc Group absences and NG+ party layouts.
- **Wardrobe Mod Options Missing in F1 Menu ([#246](https://github.com/weile10000/xc2-ns2-recomp/issues/246))**: Replaced startup value-copy of `wardrobe::f1_choices()` with live binding (`bind_f1_choices()` + release barrier sync) so delayed mod options always appear in F1.
- **AMD RADV Hexagonal Shield Black Blocks ([#249](https://github.com/weile10000/xc2-ns2-recomp/issues/249))**: Added `spirv_nan_safe_minmax` (`[nvn] nan_safe_minmax = true` by default) to rewrite GLSL.std.450 `FMin`/`FMax`/`FClamp` to NaN-safe `NMin`/`NMax`/`NClamp`, matching Maxwell `FMNMX`/`.SAT` behavior on AMD RADV.
- **Grass Brightness / AO Balance under XeGTAO ([#266](https://github.com/weile10000/xc2-ns2-recomp/issues/266))**: Restored total AO conservation on foliage (`eff_tssao_w = clamp(1.0 - eff_gtao_w, 0.0, 1.0)`) so grass keeps natural grounding instead of turning washed out or overly bright when XeGTAO is enabled.
- **Setup Non-NTFS Junction Diagnostics ([#263](https://github.com/weile10000/xc2-ns2-recomp/issues/263))**: `xc2_setup.py` now captures `mklink /J` stderr and prints a clear hint to check for an NTFS drive instead of failing silently on exFAT/FAT32 volumes.

---

## Installing / upgrading

- **From `v0.5.0`, `v0.4.x`, or `v0.3.x` (recommended)**: Open the launcher → **About → Check now → Install update** (or extract `XC2-package-dist-0.5.1.zip` over the existing install folder). Your saves, `save_backups/`, `mods/`, `wardrobe/`, `tex_override/`, `nxrt.ini`, `scene_scan/semantic_mat.bin`, and `shader_cache/` are preserved. Click **Finish upgrade** when prompted—because `v0.5.1` adds the `178 MiB` GPU pool hook (`sites-main.txt`), setup will automatically re-lift and relink `main` (your shader cache is kept intact).
- **Clean install**: Extract `XC2-package-dist-0.5.1.zip` into a new empty folder, run `xc2-launcher.exe`, point it at your own retail 3.0.1 dump, and click **Set up**.
- **From `v0.2.x`**: A clean install is recommended; use **Play → Import saves** to migrate your progress.

---

## Known issues

- **Free Camera, Dual Aegis, XPBD Physics, PBR & Weapon Transmog are opt-in (off by default)** — Toggle them live anytime in **F1 → Gameplay / Graphics**.
- **Procedural grass draw-distance ceiling (~60–70 m)** — Bounded by the engine's fixed-size `MpfAuto` 7,680-byte streaming window; contributions welcome.
- **NVIDIA flashback / cutscene video corruption ([#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206))** — Switch **Cutscene hwdec backend** to **CUDA / NVDEC** in Launcher **Settings → Picture** or **F1 → Graphics** and restart.
- **NVIDIA `frames_in_flight = 2` default / DLSS black lines ([#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74))** — If unstable at >120 fps, set `[gfx] frames_in_flight = 1`; clear NVIDIA App DLSS model overrides if you see black lines.
- **Supported platforms** — Native **Windows 11 x64** is the primary target; **Windows 10 x64** and **Linux / SteamOS (Proton / Wine)** are best-effort.

---

## Credits & legal notice

- **Community PR & testing** — Warm thanks to **@ItsPoofy** ([#257](https://github.com/weile10000/xc2-ns2-recomp/pull/257), fixes [#250](https://github.com/weile10000/xc2-ns2-recomp/issues/250)), and to every player and developer who reported issues, shared diagnostic bundles, and verified fixes across `#219`, `#246`, `#249`, `#250`, `#261`, `#262`, `#263`, `#264`, `#265`, and `#266`.
- **Upstream & references** — **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**, `Goldoire/fefw-recomp` *(vendored fork in `third_party/fefw-recomp/`)*, **Ryujinx** (MIT), **[@capibawa](https://github.com/capibawa)** (`nxnative`), **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**, **[Lichii](https://github.com/zortos293/Lichii)**, and **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)** *(architectural inspiration; 6-line multi-bounce AO approximation from Jimenez et al. 2016, GPL-3.0)*. Third-party libraries keep their own licences — see `licenses/` and `THIRD_PARTY_NOTICES.md`.
- **Licence** — **GPL-3.0-or-later**. Nothing here grants any rights to Nintendo's game code or assets.
- **Legal** — An independent, non-commercial fan project. Not affiliated with, sponsored by, or endorsed by Nintendo or MONOLITH SOFT. *Xenoblade Chronicles*, *Xenoblade Chronicles 2*, *Nintendo Switch* and *Nintendo Switch 2* are trademarks of Nintendo.

---

# XC2 NS2 重编译 v0.5.1 —— 换个角度，再看一眼幽界

> **始于热爱，请支持正版，为了《异度神剑》系列的未来。**

## 我该下哪个文件？

| 文件 | 是什么 | 需要吗 |
|---|---|---|
| `XC2-package-dist-0.5.1.zip` | 完整玩家包：`0.5.1` 启动器、`xc2_rt.dll`、`xc2_setup.py`、`tools/pbr` 工作台与完整工具链 | **要** —— 全新安装、手动覆盖升级，或 `v0.2.2+` 启动器内一键更新 |
| `xc2-launcher-0.5.1-src.zip` | 启动器源码 | 不用 |

*（精确 SHA-256 校验值见发布页的 `SHA256SUMS.txt`。）*

---

按惯例，每个大版本之后都会紧跟着一个用来快速修复问题的小版本。**不过，这个 `v0.5.1` 也许并没有那么「小」。**

除了把 `v0.5.0` 发布后社区集中反馈的问题逐一修稳（包括 4K AV1 播片显存池溢出崩溃、延迟前贴花丢失、掌机模式 16:10 画面变形、AMD RADV 护盾黑块、衣柜 Mod 选项不同步、XeGTAO 下草地过亮，以及光焰同屏动态槽位保护），本版本还把在本地实验分支里打磨许久的 **6DoF 自由相机与隐藏 2D HUD 纯净摄影模式** 正式带进主线，并一口气完成了延迟 PBR 管线的 **R0–R5-A 全阶段演进**——带来新一代物理水面与全游戏自动识别瀑布、远景屏幕空间阴影与局部光防漏光阴影、曝光空间保色 ToneMap、前景安全全分辨率景深、画风保真融合材质工作流，以及正式转正默认开启的 **R5-A Hi-Z 位掩码 SSGI**。

---

## 社区贡献 —— 掌机模式 16:10 / 原生分辨率根因修复（[#257](https://github.com/weile10000/xc2-ns2-recomp/pull/257)，修复 [#250](https://github.com/weile10000/xc2-ns2-recomp/issues/250)）

衷心感谢 **@ItsPoofy** 在 `v0.5.0` 发布后再次带来扎实、直击根因的社区 PR：

- **掌机模式下跳过底座超宽 / 分辨率覆写（`xc2_native_res.cpp`）**：当启用掌机模式（`[am] operation_mode = handheld`）时，游戏本体会忽略底座模式表（`0x8d9ce0` / docked mode 5），按 `1280x720 → 1920x1080` 重建并设置 `1920x1080` 窗口裁剪。本 PR 在 `resolve_render_intent()` 与 `live_res_apply()` 中跳过底座 `ultrawide` / `native_res` / `res_class` 覆写，使掌机输出与引擎原生 `1920x1080` 裁剪严格对齐，彻底解决 16:10 掌机（如 Steam Deck）及掌机模式下的画面拉伸与 `ScnObjCam` 纵横比畸变问题。

---

## 6DoF 自由相机与隐藏 2D HUD 纯净摄影（[#219](https://github.com/weile10000/xc2-ns2-recomp/issues/219)）

> **默认关闭、随时热切换：** 在 **F1 → 玩法** 启用 **自由相机**（`[xc2] freecam`），游戏内随时按 **`Insert`** 切出自由视角、按 **`H`** 隐藏 2D HUD，无需重启即刻生效。

经过本地实验分支多轮打磨并干净拆回主线，现在你可以用一套完整的 **6DoF 自由相机 + 纯净摄影模式** 重新端详幽界的每一处风景：

- **全自由度飞行与构图**：`WASD` 平面移动、`Space`/`E` 上升、`Ctrl`/`Q` 下降、鼠标旋转视角、`Z`/`C` 滚转（`R` 或 `Home` 复位）、`[` `]` 或 `PgUp`/`PgDn` 调节垂直 FOV、`+`/`-` 调节移速，按住 `Shift`（3× 加速）或 `Alt`（0.25× 慢速）微调机位。
- **固定机位走角色（`Shift+Insert`）**：随时解除游戏输入锁定，把相机停在理想构图点，再操控莱克斯与光、焰走进镜头里。
- **一键隐藏 2D HUD（`H`）**：直接复用 UI 绘制前的 `hudless_view` 画面，完整兼容 **SDR 与 HDR**，退出自由相机时自动恢复界面。
- **3 组机位预设**：在 **F1 → 玩法** 内保存与载入最多 3 组精准机位，无论是拍光焰同行大片还是做像素级画质 A/B 对比都格外顺手。

<details>
<summary><strong>给开发者看的技术细节（零重新提升实现）</strong></summary>

- 独立模块实现于 `xc2/src/camera/xc2_freecam.{h,cpp}` 与 `xc2_freecam_math.h`，挂钩在 `ml::ScnObjCam::updateViewMatrix`（`0x7100bbb0c0`）入口，在引擎构建投影矩阵、CPU 视锥裁剪与阴影级联之前注入 6DoF 视图矩阵与 FOV，不破坏上游 `GfCamera` 状态。
- 在 `third_party/fefw-recomp`（`nvn_hdr_ui.cpp`、`nvn_present.cpp`）新增会话级 `nxrt::extras::set_hide_hud` / `hide_hud_enabled`，复用既有 `hudless_view` 拷贝实现零伪影 SDR/HDR 纯净输出。

</details>

---

## 延迟 PBR 管线大步演进（R0–R5-A）：水面、阴影、景深与 Hi-Z 位掩码 SSGI

在 `v0.5.0` 的成熟基础上，延迟 PBR 管线（仍在 **F1 → 画面** 按需开启）迎来了一整轮扎实升级：

- **R5-A Hi-Z 位掩码 SSGI 正式转正默认开启**：以几乎为零的额外耗时替代旧版 SSGI 路径，间接光反弹更干净稳定，并清理了临时实验开关。
- **R3-A & R3-B 新一代物理水面与全游戏自动瀑布增强**：
  - 延迟水面升级为物理着色 + 随距离自然收敛的屏幕空间反射（SSR），近岸到远景过渡更沉稳。
  - 前向瀑布通过 SPIR-V 反射三特征自动覆盖全游戏 **61 个变体** 并支持每帧多批次包裹，结合上一帧曝光持久化调优，拉开暗槽吸收与丝缕层次的同时克制染色，避免中远景细瀑布发蓝发假。
- **R4-A 阴影闭环与默认真太阳角**：新增远景 24 步长距离屏幕空间阴影与双通道 `rg16f` Top-2 局部光防漏光阴影，同时默认开启 `csm_true_sun_angle` 与 PCSS 柔影。
- **R2-A & R2-B 曝光空间 ToneMap 与前景安全景深**：新增曝光空间保色软肩 ToneMap，以及全分辨率、不糊前景的 Scatter-as-Gather 景深与实时状态观测。
- **R0 / R1 世界档案引擎与 R4-B 画风保真融合**：清晰隔离旧版路径并加入实时健康检查；新增零 C++ 改动的 **画风保真融合（Painterly Style Fusion）** 材质转换工具（`tools/pbr/stylize_pbr.py`）与 `semantic_mat.bin` 角色护栏，并在启动器内加入材质包规范审计与异常自动安全回退。

---

## 稳定性、显示与社区反馈修复

衷心感谢在 `v0.5.0` 发布后第一时间提交日志、对比图与复现步骤的每一位玩家和开发者：

- **4K AV1 过场播片显存池溢出崩溃修复（[#264](https://github.com/weile10000/xc2-ns2-recomp/issues/264)、[#265](https://github.com/weile10000/xc2-ns2-recomp/issues/265)、[#261](https://github.com/weile10000/xc2-ns2-recomp/issues/261)）**：`v0.5.0` 的高密草地扩容（`#184`）从游戏固定的 114 MiB GPU 动态池（`0x308BC81000`）多占了 +37 MiB，挤占了 4K 三缓冲 NV12 影片所需的 35.6 MiB 导致空指针 `memset` 崩溃。现通过 `entryhook 71008d5a00` 将该池扩容至 **178 MiB（+64 MiB）**，实机验证 4K AV1 播片稳定无崩溃。
- **延迟前 G-Buffer 贴花丢失修复（[#262](https://github.com/weile10000/xc2-ns2-recomp/issues/262)）**：修复深度只读贴花（屋顶/墙面青苔与地面标识等）提前触发 `overwrite_col/etc/nom` 捕获导致贴花消失的问题，并在 `DrShdLgtClustered` 前按需刷新 G-Buffer MRT。
- **光焰同屏剧情/佣兵团离队与 NG+ 槽位保护**：去除 `xc2_dual_aegis.cpp` 中对 `0/3` 槽位的硬编码假设，改为实时校验 `GfData::isBladeInActiveParty`、`getBladeDriverId` 与 `getDriverBladeSlot`，避免剧情离队、派驻佣兵团或二周目编队变化时的异常。
- **衣柜 Mod 选项在 F1 菜单缺失修复（[#246](https://github.com/weile10000/xc2-ns2-recomp/issues/246)）**：将启动期值拷贝 `wardrobe::f1_choices()` 改为实时绑定与释放屏障同步，延迟加载的衣柜 Mod 选项立即可见。
- **AMD RADV 六角护盾黑块修复（[#249](https://github.com/weile10000/xc2-ns2-recomp/issues/249)）**：新增 `spirv_nan_safe_minmax`（`[nvn] nan_safe_minmax = true` 默认开启），将 GLSL.std.450 `FMin`/`FMax`/`FClamp` 重写为 NaN 安全的 `NMin`/`NMax`/`NClamp`，对齐主机 Maxwell `FMNMX`/`.SAT` 语义。
- **XeGTAO 下草地发亮/过薄修复（[#266](https://github.com/weile10000/xc2-ns2-recomp/issues/266)）**：修正植被分支的总 AO 权重守恒（`eff_tssao_w = clamp(1.0 - eff_gtao_w, 0.0, 1.0)`），开启 XeGTAO 时草地层次不再发飘发亮。
- **安装程序非 NTFS 盘诊断提示（[#263](https://github.com/weile10000/xc2-ns2-recomp/issues/263)）**：`xc2_setup.py` 现在会捕获 `mklink /J` 错误输出，并在检测到 exFAT/FAT32 等非 NTFS 分区时给出明确排查提示。

---

## 安装与升级

- **从 `v0.5.0`、`v0.4.x` 或 `v0.3.x` 升级（推荐）**：启动器内 **关于 → 立即检查 → 安装更新**（或直接用 `XC2-package-dist-0.5.1.zip` 覆盖解压到原目录）。存档、`save_backups/`、Mod、`wardrobe/`、`tex_override/`、`nxrt.ini`、`scene_scan/semantic_mat.bin` 与着色器缓存均会保留；由于本版本在 `sites-main.txt` 中新增了 178 MiB 显存池钩子，点击 **「完成升级」** 后安装程序会自动快速重新提升并链接 `main`（着色器缓存无需重跑）。
- **全新安装**：将 `XC2-package-dist-0.5.1.zip` 解压到新的空文件夹，运行 `xc2-launcher.exe`，选择你自己的 3.0.1 正版镜像后点击 **「开始构建」**。
- **从 `v0.2.x` 升级**：建议全新安装，再通过 **游玩 → 导入存档** 迁移进度。

---

## 已知问题

- **自由相机、光焰同屏、XPBD 物理、PBR 与武器幻化均默认关闭** —— 可在游戏内 **F1 → 玩法 / 画面** 按需实时开启。
- **程序化草地加载距离上限（约 60–70 米）** —— 受限于引擎原生的固定尺寸 `MpfAuto` 7,680 字节流送窗口，欢迎有兴趣的开发者参与攻克。
- **N 卡回忆/过场花屏（[#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206)）** —— 请在启动器 **设置 → 画面** 或游戏内 **F1 → 画面** 将 **过场视频硬解后端** 切换为 **CUDA / NVDEC** 后重启游戏。
- **NVIDIA 默认 `frames_in_flight = 2` / DLSS 黑线（[#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74)）** —— 若 `>120 fps` 下不稳定可在 `nxrt.ini` 中设 `[gfx] frames_in_flight = 1`；若出现 DLSS 黑线请清除 NVIDIA App 的 DLSS 模型覆盖。
- **支持平台** —— 以原生 **Windows 11 x64** 为主要目标，**Windows 10 x64** 与 **Linux / SteamOS（Proton / Wine）** 为尽力支持。

---

## 致谢与法律声明

- **社区 PR 贡献与反馈** —— 衷心感谢 **@ItsPoofy** 贡献 PR [#257](https://github.com/weile10000/xc2-ns2-recomp/pull/257)（修复 [#250](https://github.com/weile10000/xc2-ns2-recomp/issues/250)），以及在 `#219`、`#246`、`#249`、`#250`、`#261`、`#262`、`#263`、`#264`、`#265`、`#266` 中提供日志、诊断包与复测反馈的每一位玩家和开发者。
- **上游与参考项目** —— **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**、`Goldoire/fefw-recomp` *（派生副本保留于 `third_party/fefw-recomp/`）*、**Ryujinx**（MIT）、**[@capibawa](https://github.com/capibawa)**（`nxnative`）、**[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**、**[Lichii](https://github.com/zortos293/Lichii)** 与 **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)** *（架构思路灵感；6 行 Multi-Bounce AO 近似公式出自 Jimenez et al. 2016，GPL-3.0）*。第三方库保留各自许可证，详见 `licenses/` 与 `THIRD_PARTY_NOTICES.md`。
- **许可证** —— **GPL-3.0-or-later**。本项目不授予任何任天堂游戏代码或资源的权利。
- **法律声明** —— 本项目为独立的非商业同人技术项目，与任天堂或 MONOLITH SOFT 无任何关联、赞助或背书关系。*Xenoblade Chronicles*、*Xenoblade Chronicles 2*、*Nintendo Switch* 与 *Nintendo Switch 2* 为任天堂商标。
