# XC2 NS2 Recomp v0.5.0 — May Light and Flame Always Stay by Your Side

> **Built out of love. Please support the official release and the future of the Xenoblade series.**

## Which file do I download?

| file | what it is | do I need it? |
|---|---|---|
| `XC2-package-dist-0.5.0.zip` | full player package: `0.5.0` launcher, ThinLTO+PGO `xc2_rt.dll`, `xc2_setup.py`, `tools/pbr` workbench, full toolchain | **yes** — new installs, manual upgrades, or `v0.2.2+` one-click **About → Updates** |
| `xc2-launcher-0.5.0-src.zip` | launcher source code | no |

*(Exact SHA-256 checksums are in `SHA256SUMS.txt` on the release page.)*

---

In `v0.4.0`, we wanted to bring real light and warmth back to Alrest's skies. In **`v0.5.0`**, that wish becomes a quiet, everyday miracle: **Pyra and Mythra can now walk across Alrest beside Rex at the same time.**

Beyond **Dual Aegis**, this release brings real-time **hair and cloth physics** that move with Alrest's wind, brings our **deferred PBR & semantic material pipeline** to a stable, zero-manual milestone, lands **four thoughtful community PRs**, incorporates **eight load-time, replay, and compiler optimizations** shared across the Switch recompilation community, and quietly refactors the codebase to lay the groundwork for a future **Conduit** foundation.

---

## Dual Aegis — Flame and Light, Together at Last ([#255](https://github.com/weile10000/xc2-ns2-recomp/pull/255), [#256](https://github.com/weile10000/xc2-ns2-recomp/pull/256))

> **Opt-in (off by default):** Turn on **Dual Aegis (Pyra & Mythra)** anytime in **F1 → Gameplay** (`[xc2] dual_aegis`), live with no restart.

Ever since 2017, so many of us have wondered what it would feel like to cross the plains of Gormott, wander beneath Uraya's glowing canopy, or climb the snowy steps of Tantal without having to choose between Pyra and Mythra—to simply turn the camera and see **both of them** walking right behind Rex.

In `v0.5.0`, that scene is finally yours:

- **Natural, unhurried companionship**: When you sprint, stop short, turn a corner, or cross a narrow bridge, Pyra and Mythra follow along Rex's path with a gentle lag and adaptive side-by-side spacing—keeping clear of walls and never crowding the camera.
- **Seamless with the rest of the game**: Switching Rex to another Blade dismisses the extra Aegis cleanly; handing the party lead directly to Pyra or Mythra via `party_switch` automatically pauses the companion so nobody fights over player control; fast travel, party-menu edits, and live toggling have all been tested across long field sessions with zero crashes.

<details>
<summary><strong>For developers: how Dual Aegis works under the hood (zero-relift)</strong></summary>

- Implemented as a self-contained module (`xc2/src/aegis/xc2_dual_aegis.{h,cpp}`) with zero changes to `sites-main.txt`.
- Wakes the inactive Aegis via two-phase `STAY` initialization (`copyTransformToSetup` → `enterStayObject` → `setupEnterGameObj`) into the unused `GfGamePlayerFormation` slot 6, restoring the exact vanilla empty slot `{-1, ~0, 1}` on exit.
- Post-hooks `TaskFieldSensor::execute` for a `0.37 s` lagged NavMesh breadcrumb trail (`2.25 m / 0.55 m` start/stop hysteresis, `0.45 m / 1.35 m` speed-adaptive lateral offset), and arms a resident `AICtrl::update` guard protecting all 6 field AI tasks against transient `-1` indices during fast travel and formation rebuilds.

</details>

---

## What else is new in v0.5.0

### 1. Real-Time Hair & Cloth Physics ([#256](https://github.com/weile10000/xc2-ns2-recomp/pull/256))

> **Opt-in (off by default):** Turn on **XPBD Hair & Cloth Physics** live in **F1 → Gameplay** (`[xc2] xpbd_physics`).

When the wind sweeps across Gormott or you dash down a slope, hair, ribbons, scarves, and capes now respond with real-time physics—and because the simulation runs right before skinning, every swaying strand carries naturally into **sun shadows**, **PBR highlights**, and **TAAU / FSR / DLSS motion vectors** with no ghosting.

Five live body/shoulder/head colliders keep hair from clipping through shoulders, cutscenes fade smoothly back to authored animation, and overlapping stock bone dynamics step aside automatically.

<details>
<summary><strong>For developers: XPBD solver notes</strong></summary>

- Self-contained module (`xc2/src/physics/xc2_bone_probe.{h,cpp}`) hooking `fw::AnimPoseModifier::apply` after `samplePose + solveIK + skd::Dynamics` and before `DrMdo` skinning UBO packing.
- 4-substep world-space XPBD chains anchored to immutable `anm::Skeleton::m_referencePose`, deduplicated across the engine's 2×/frame `applyPose` calls, with explicit velocity clamping, low-pass horizontal `WindManager` gusts, and 4 tuned material classes (`Hair`, `Mantle`, `Ribbon`, `SoftBody`) covering all `DJ_*` dynamic joints automatically.

</details>

### 2. Deferred PBR Reaches Maturity & Semantic Material ID Turns On by Default

Over the last few weeks, the experimental PBR path has grown from a collection of post-process passes into a clean, cohesive renderer:

- **One clean deferred pass for two art styles**: World terrain, stone, grass, and water are shaded physically with full clustered local lighting (256 point + 256 spot lights), micro-normals, wetness, and multi-bounce ambient occlusion—while characters and Core Crystals stay faithful to XC2's own dual-LUT anime shading, paired with softer face normals, subtle skin translucency, and clean eye/hair highlights. Legacy post-process workarounds have been retired.
- **Per-pixel Semantic Material ID (`[pbr] semantic_id`, now `true` by default)**: The renderer now knows *what* each pixel belongs to—rock, foliage, water, armor, eye, hair, or skin—without touching your disk `shader_cache`. If no semantic table is present, it falls back cleanly with zero overhead.
- **Automatic generation on install & upgrade**: You no longer need to run any helper scripts by hand. Setup and upgrades now build `scene_scan/semantic_mat.bin` locally from your own dump (~45 seconds once, then cached; zero game bytes shipped).
- **Scene polish & anti-sparkle**:
  - Restores Uraya's glowing blue flora cores and ties Soft Bloom to the game's live auto-exposure, while toning down excess sky light inside enclosed caverns.
  - Cleans up granular metallic-edge sparkle across TAAU and PBR via SpecAA, Nyquist mip bias, and trimmed temporal filtering.
  - Unifies the 3-layer graphics toggles ([#241](https://github.com/weile10000/xc2-ns2-recomp/issues/241)), honors the Eye Jewel master strength slider under M3 ([#240](https://github.com/weile10000/xc2-ns2-recomp/issues/240)), and fixes a batch of deterministic G-Buffer/material shader bugs.

### 3. Paving the Way for the Conduit — Quiet Architectural Decoupling

Not every important change shows up in a screenshot. In `v0.5.0`, we spent deliberate effort untangling the project's internals:

- Split the monolithic `xc2_boot.cpp` into **11 focused feature units**;
- Separated PBR, HDR, and workbench hooks cleanly out of the core `nvn_replay` renderer;
- Broke the giant PBR shader generator into modular GLSL source files;
- Kept new systems like Dual Aegis and XPBD Physics as self-contained, zero-relift modules.

Why does this matter? Because we are quietly preparing the ground for a future **Conduit** foundation—a clean, extensible gateway where gameplay features, visual modules, and community creations can plug into XC2 independently without colliding with each other or entangling the core runtime. `v0.5.0` is the structural bridge that makes that future possible.

### 4. Community Pull Requests (PRs #251–#254)

A warm thank-you to **@ItsPoofy** for four thoughtful, well-tested pull requests in this release:

- **AMD / small `maxBufferSize` oversized pool fix** ([#251](https://github.com/weile10000/xc2-ns2-recomp/pull/251), fixes [#245](https://github.com/weile10000/xc2-ns2-recomp/issues/245)) — Splits oversized memory pools cleanly and completes split transfers, fixing crashes and corruption on affected AMD GPUs.
- **Vulkan GPU selector in the launcher** ([#252](https://github.com/weile10000/xc2-ns2-recomp/pull/252)) — Safely enumerates Vulkan GPUs and adds an EN/ZH device dropdown under Launcher **Settings → Picture**, making multi-GPU and laptop setups effortless.
- **Nighttime point-light character contact shadows** ([#253](https://github.com/weile10000/xc2-ns2-recomp/pull/253), fixes [#248](https://github.com/weile10000/xc2-ns2-recomp/issues/248)) — Retains contact shadows behind characters lit by point lights at night.
- **Unlimited Deep Pick layers & blend-state export** ([#254](https://github.com/weile10000/xc2-ns2-recomp/pull/254)) — Lifts the 16-layer ceiling in the PBR Workbench pixel probe and exports per-target blend states for texture authors.

### 5. Faster Loads, Leaner Replay & ThinLTO + PGO (With Citations & Thanks)

`v0.5.0` brings **eight load-time, replay, and compiler optimizations**—most visibly cutting shader preload on launch from **7.8 seconds down to 0.6 seconds**, tightening CPU replay and memory-tracking overhead, and shipping a **Clang ThinLTO + PGO** build of `xc2_rt.dll` (`19.8 MB → 16.5 MB`, `-16.7%`).

Open-source Switch recompilation thrives because developers share what they discover. Each optimization below builds on work first explored by other independent projects and developers in the community—we want every single citation and thank-you to be clear and front-and-center:

| ID | What changed | Earliest visible reference / source & acknowledgements |
|---|---|---|
| **`LOAD-01`** | **Keep `spirv.preload.pack` across normal launches** — reads translated shaders sequentially instead of re-opening thousands of loose files (`7.8 s → 0.6 s` for 7,956 shaders). | Reference: `MorpheusCode117/xc3-ns2-recomp@0479aa0` (**@eyeshield117**, 2026-12-19). Adapted for XC2 launcher & `play.ps1`. |
| **`REP-01`** | **4-slot LRU `TpoolSnap` & `SpoolSnap` caches** — avoids re-copying full descriptor tables when draws alternate between pools within a frame. | Source: `oakosb/xc3-ns2-recomp@188483a` (**@oakos**, 2026-12-06); also informed by `leitoga/XC3-PC-PORT@32e2b5f`, `Puddz/Aionios-Native@795c156`, `MorpheusCode117/xc3-ns2-recomp@dd560e1`. |
| **`REP-02`** | **64-page block skip in `mirror_capture` subpage scan** — tracks per-64-page write stamps (`Mirror::cpu_wr_blk`) to skip clean interior ranges in `O(N/64)`. | Source: `Puddz/Aionios-Native@904eeb1` (**@Puddz**, 2026-12-13). |
| **`REP-03`** | **Exclude fragment/geometry stages from stream-out (XFB) keys & layouts** — keeps unrelated bound FS/GS shaders from fragmenting `ProgLayout` and `GraphicsKey`. | Source: `MorpheusCode117/xc3-ns2-recomp@f6c26fd` (**@KazimeirzOdnowiciel**, 2026-12-11); also informed by `Puddz/Aionios-Native@03770c8`. |
| **`REP-04`** | **Wider `GetWriteWatch` span coalescing (`[memory] ww_gap_words = 16`, 4 MiB)** — reduces kernel transitions across sparse armed pool pages (tunable via `NXRT_MEMORY_WW_GAP_WORDS`). | Source: `leitoga/XC3-PC-PORT@32e2b5f` (**@leitoga**, 2026-12-08); also informed by `Cybermoon14/xc3-ns2-recomp@a30afe6` (**@Cybermoon14**). |
| **`BLD-01`** | **Native 16-byte lock-free atomics (`-mcx16`)** — enabled across runtime & `xc2_rt` C/C++ targets, matching the `+cx16` baseline already used by lifted modules. | Reference: `metrist38/fefw-recomp@039751d` (**@metrist38**, 2026-11-27); also informed by `XiONDiGiTaL/EmblemWeave@04a1e464`, `MorpheusCode117/xc1de-ns2-recomp@cdc69de`, `Puddz/Aionios-Native@45e3d26`. |
| **`BLD-02`** | **Clang ThinLTO (`-flto=thin`, `/OPT:REF`, `/OPT:ICF`)** — cross-TU inlining and dead-code stripping across `nxrt`, `nxrt_gfx`, `nxrt_game_xc2ns2_core`, and `xc2_rt`. | Reference: `metrist38/fefw-recomp@fba540b` (**@metrist38**, 2026-11-27); also informed by `Puddz/Aionios-Native@45e3d26`, `MorpheusCode117/xc1de-ns2-recomp@cdc69de`. |
| **`BLD-03`** | **Clang PGO + ThinLTO release build** — profile-guided layout and branch optimization for `xc2_rt.dll` (`19.8 MB → 16.5 MB`, `-16.7%`, profiled on 17,425 functions). | Reference: `metrist38/fefw-recomp@e7f9911` (**@metrist38**, 2026-11-27); also informed by `Puddz/Aionios-Native@45e3d26` (2026-12-09). |

### 6. Surround Audio & Grass Stability

- **Opt-in native 5.1 surround sound**: Implemented `set:sys GetAudioOutputMode` (cmd 43). Stereo users see zero change; setting `[audio] channels = 6` in `nxrt.ini` negotiates native 6-channel 48 kHz 5.1 output.
- **High-density grass wraparound fix ([#184](https://github.com/weile10000/xc2-ns2-recomp/issues/184))**: Expanded dynamic GPU staging/vertex buffers and fixed a 16-bit instance counter wrap above 65,535 grass blades (eliminating full-screen vertex stretching in dense areas like Chapter 4's opening flashback at high grass distances).

---

## Installing / upgrading

- **From `v0.4.x` or `v0.3.x` (recommended)**: Open the launcher → **About → Check now → Install update** (or extract `XC2-package-dist-0.5.0.zip` over the existing install folder). Your saves, `save_backups/`, `mods/`, `wardrobe/`, `tex_override/`, `nxrt.ini`, and `shader_cache/` are preserved. Click **Finish upgrade** when prompted—setup will build `scene_scan/semantic_mat.bin` locally (~45 s once, then cached).
- **Clean install**: Extract `XC2-package-dist-0.5.0.zip` into a new empty folder, run `xc2-launcher.exe`, point it at your own retail 3.0.1 dump, and click **Set up**.
- **From `v0.2.x`**: A clean install is recommended; use **Play → Import saves** to migrate your progress.

---

## Known issues

- **Dual Aegis, XPBD Physics, PBR & Weapon Transmog are opt-in (off by default)** — Toggle them live anytime in **F1 → Gameplay / Graphics**.
- **Procedural grass draw-distance ceiling (~60–70 m)** — Bounded by the engine's fixed-size `MpfAuto` 7,680-byte streaming window; contributions welcome.
- **NVIDIA flashback / cutscene video corruption ([#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206))** — Switch **Cutscene hwdec backend** to **CUDA / NVDEC** in Launcher **Settings → Picture** or **F1 → Graphics** and restart.
- **NVIDIA `frames_in_flight = 2` default / DLSS black lines ([#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74))** — If unstable at >120 fps, set `[gfx] frames_in_flight = 1`; clear NVIDIA App DLSS model overrides if you see black lines.
- **Supported platforms** — Native **Windows 11 x64** is the primary target; **Windows 10 x64** and **Linux / SteamOS (Proton / Wine)** are best-effort.

---

## Credits & legal notice

- **Community PRs** — Warm thanks to **@ItsPoofy** ([#251](https://github.com/weile10000/xc2-ns2-recomp/pull/251), [#252](https://github.com/weile10000/xc2-ns2-recomp/pull/252), [#253](https://github.com/weile10000/xc2-ns2-recomp/pull/253), [#254](https://github.com/weile10000/xc2-ns2-recomp/pull/254)), and to every player who shared logs, bug reports, and retests.
- **Switch Recompilation Community Acknowledgements** — Sincere thanks to **@metrist38** (`metrist38/fefw-recomp`), **@oakos** (`oakosb/xc3-ns2-recomp`), **@Puddz** (`Puddz/Aionios-Native`), **@KazimeirzOdnowiciel** & **@eyeshield117** (`MorpheusCode117/xc3-ns2-recomp`, `MorpheusCode117/xc1de-ns2-recomp`), **@leitoga** (`leitoga/XC3-PC-PORT`), **@Cybermoon14** (`Cybermoon14/xc3-ns2-recomp`), and **XiONDiGiTaL** (`EmblemWeave`) for their open-source research and performance work under GPL-3.0-or-later.
- **Upstream & references** — **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**, `Goldoire/fefw-recomp` *(vendored fork in `third_party/fefw-recomp/`)*, **Ryujinx** (MIT), **[@capibawa](https://github.com/capibawa)** (`nxnative`), **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**, **[Lichii](https://github.com/zortos293/Lichii)**, and **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)** *(architectural inspiration; 6-line multi-bounce AO approximation from Jimenez et al. 2016, GPL-3.0)*. Third-party libraries keep their own licences — see `licenses/` and `THIRD_PARTY_NOTICES.md`.
- **Licence** — **GPL-3.0-or-later**. Nothing here grants any rights to Nintendo's game code or assets.
- **Legal** — An independent, non-commercial fan project. Not affiliated with, sponsored by, or endorsed by Nintendo or MONOLITH SOFT. *Xenoblade Chronicles*, *Xenoblade Chronicles 2*, *Nintendo Switch* and *Nintendo Switch 2* are trademarks of Nintendo.

---

# XC2 NS2 重编译 v0.5.0 —— 愿光与焰始终围绕你身边

> **始于热爱，请支持正版，为了《异度神剑》系列的未来。**

## 我该下哪个文件？

| 文件 | 是什么 | 需要吗 |
|---|---|---|
| `XC2-package-dist-0.5.0.zip` | 完整玩家包：`0.5.0` 启动器、ThinLTO+PGO 优化版 `xc2_rt.dll`、`xc2_setup.py`、`tools/pbr` 工作台与完整工具链 | **要** —— 全新安装、手动覆盖升级，或 `v0.2.2+` 启动器内一键更新 |
| `xc2-launcher-0.5.0-src.zip` | 启动器源码 | 不用 |

*（精确 SHA-256 校验值见发布页的 `SHA256SUMS.txt`。）*

---

在 `v0.4.0`，我们试着替阿尔斯特的天空找回真实的光与温度；到了 **`v0.5.0`**，一个藏在许多玩家心底多年的念想，终于落在了脚下这条路上——**焰与光，现在可以同时陪在莱克斯身边，一起走过幽界的每一阵风。**

除了 **光焰同屏**，这一版还带来了会随风摇曳的 **实时发丝与布料物理**、走向成熟且无需手工配置的 **延迟 PBR 与语义材质管线**、四项来自社区的实用 PR、八项借鉴自开源 Switch 重编译社区的加载与性能优化；同时，我们也在水面之下做了一次安静却关键的架构解耦，为未来的 **Conduit（门 / 导引器）** 基座铺好第一块路砖。

---

## 光焰同屏 —— 焰与光，终于并肩同行（[#255](https://github.com/weile10000/xc2-ns2-recomp/pull/255)、[#256](https://github.com/weile10000/xc2-ns2-recomp/pull/256)）

> **默认关闭、随时热切换：** 游戏内打开 **F1 → 玩法**，勾选 **「光焰同屏（焰与光同行）」**（`[xc2] dual_aegis`），无需重启即刻生效。

从 2017 年起，大概每个走过古拉草原的人都曾闪过同一个念头：如果不用每次把其中一位收进空气里，如果回头看去时，焰和光都能安安静静地跟在莱克斯身后，一起看英维迪亚的蓝光和檀佩兰提亚的云海，该有多好。

现在，这一幕不需要脑补了：

- **自然从容的同行感**：奔跑、急停、转弯、过窄桥时，焰与光会沿着莱克斯的脚步微微错峰、一左一右自然跟上，不会撞墙卡住，也不会挤占镜头。
- **与原版玩法无缝相处**：把莱克斯切换成其他异刃时，另一位圣杯会安静退场；若通过 `party_switch` 直接操纵焰或光当领队，系统会自动暂退同行状态，绝不抢控；跨图传送、调整编队与开关热切换均已通过长时间实机测试，平稳可靠。

<details>
<summary><strong>给开发者看的技术细节（零重新提升实现）</strong></summary>

- 独立模块实现于 `xc2/src/aegis/xc2_dual_aegis.{h,cpp}`，不改动 `sites-main.txt`。
- 通过两阶段 `STAY` 唤醒（`copyTransformToSetup` → `enterStayObject` → `setupEnterGameObj`）将非激活圣杯挂载至原版闲置的 `GfGamePlayerFormation` 6 号槽位，退场时精确还原原版空槽 `{-1, ~0, 1}`。
- 在 `TaskFieldSensor::execute` 注入 `0.37 s` 延迟的 NavMesh 面包屑路径（`2.25 m / 0.55 m` 滞回起停、`0.45 m / 1.35 m` 速度自适应侧偏），并常驻 `AICtrl::update` 瞬态守卫保护 6 处野外探索 AI 任务，避免传送或编队重建时访问 `-1` 槽位。

</details>

---

## v0.5.0 的其他更新

### 1. 实时发丝与布料物理（[#256](https://github.com/weile10000/xc2-ns2-recomp/pull/256)）

> **默认关闭、随时热切换：** 在 **F1 → 玩法** 开启 **「XPBD 发丝与布料物理」**（`[xc2] xpbd_physics`）。

当古拉的风吹过草原、或者从山坡一路冲刺而下时，角色的长发、丝带、围巾与披风现在会顺着惯性与风场自然摆动。由于物理计算直接衔接在角色蒙皮之前，每一缕飘动的发丝都会真实地投射进 **太阳阴影**、参与 **PBR 高光计算**，并带着正确的运动矢量进入 **TAAU / FSR / DLSS**，干净顺滑、没有鬼影。

贴身的肩颈与躯干碰撞体会尽量防止发丝穿模，进入过场动画时平滑淡出，与原版重叠的旧骨骼动态也会自动让位。

<details>
<summary><strong>给开发者看的解算器说明</strong></summary>

- 独立模块 `xc2/src/physics/xc2_bone_probe.{h,cpp}` 挂钩在 `fw::AnimPoseModifier::apply`（`samplePose + solveIK + skd::Dynamics` 之后、`DrMdo` 蒙皮 UBO 打包之前）。
- 4 子步世界空间 XPBD 链条以不可变 `anm::Skeleton::m_referencePose` 为静止基准，对每帧双次 `applyPose` 调用做按帧去重消除 60 Hz 抽搐，配合显式速度钳位、水平低通 `WindManager` 风场与 5 组身体胶囊体，自动覆盖全部 `DJ_*` 动态骨（分 `Hair` / `Mantle` / `Ribbon` / `SoftBody` 四档材质）。

</details>

### 2. 延迟 PBR 走向成熟，语义材质 ID 默认开启

经过一轮彻底的梳理，实验性 PBR 管线不再是层层叠叠的后期补丁，而是收敛成了一套统一、干净的延迟渲染管线：

- **同一遍着色，兼顾真实世界与二次元角色**：山岩、草地、水面与建筑走完备的物理光照，完整接入游戏原生的 256 点光 + 256 聚光灯簇、微法线、雨天湿润度与多反弹环境光遮蔽；角色与核心水晶则严格尊重原版双 LUT 卡通着色，再叠加柔和的面部法线、细腻的皮肤透光与眼部/发丝高光，旧版后期修补项随之退役。
- **逐像素语义材质 ID（`[pbr] semantic_id`，现已默认开启）**：渲染器现在能准确认出每个像素究竟是岩石、植被、水面、铠甲、眼睛、头发还是皮肤，且完全不改动磁盘上的 `shader_cache`。即便本地暂时缺少语义表，也会自动零开销回退。
- **安装与升级全自动生成**：不再需要任何手工命令。全新安装或覆盖升级时，安装程序会自动从你的本地镜像离线生成 `scene_scan/semantic_mat.bin`（首次约 45 秒，后续直接复用缓存；随包 0 字节游戏数据）。
- **细节打磨与抗闪烁**：
  - 找回英维迪亚发光蓝草的通透荧光，让柔和泛光顺应游戏自身的自动曝光，同时收敛密闭溶洞里过强的天空光与雾效；
  - 通过 SpecAA、Nyquist Mip 偏移与截断时域滤波，明显消除了锋利金属边缘的颗粒状闪烁；
  - 统一了三层画质开关（[#241](https://github.com/weile10000/xc2-ns2-recomp/issues/241)），修复 M3 下眼部高光主强度被忽略的问题（[#240](https://github.com/weile10000/xc2-ns2-recomp/issues/240)），并一并修正了多项 G-Buffer 与材质着色器缺陷。

### 3. 安静但重要的一步：架构解耦，为未来的 Conduit（门 / 导引器）基座铺路

不是每一次重要的进展都直接体现在截屏里。在 `v0.5.0` 的开发周期中，我们花了不少力气把日渐庞大的代码重新理顺、拆开：

- 将原本臃肿的单文件 `xc2_boot.cpp` 拆分成 **11 个职责清晰的独立特性单元**；
- 将 PBR、HDR 与工作台钩子从 `nvn_replay` 渲染核心彻底解耦；
- 将庞大的 PBR 着色器生成脚本拆分为模块化 GLSL 源码；
- 光焰同屏与 XPBD 物理也都以「零重新提升、自包含模块」的方式独立落位。

做这些看似「不显山不露水」的工程整理，不只是为了让代码更好维护，更是为了给未来的 **Conduit（门 / 导引器）** 基座铺平道路——一个清晰、可扩展的模块化入口，让今后的玩法拓展、画面增强与社区创意都能像通过「门」一样优雅地接入幽界，彼此独立、互不牵绊。`v0.5.0` 正是迈向这一步的结构桥梁。

### 4. 社区贡献（PR #251–#254）

衷心感谢 **@ItsPoofy** 为本版本带来的四个扎实、贴心的 PR：

- **AMD / 小 `maxBufferSize` 超大显存池修复**（[#251](https://github.com/weile10000/xc2-ns2-recomp/pull/251)，修复 [#245](https://github.com/weile10000/xc2-ns2-recomp/issues/245)）—— 对超大内存池进行安全分片导入与完整拆分传输，解决部分 AMD 显卡下的崩溃与贴图错乱。
- **启动器 Vulkan 显卡选择下拉菜单**（[#252](https://github.com/weile10000/xc2-ns2-recomp/pull/252)）—— 安全枚举本机 Vulkan 显卡并在启动器 **设置 → 画面** 提供中英文下拉选择，双显卡笔记本与多卡主机省心不少。
- **夜间点光源角色接触阴影修复**（[#253](https://github.com/weile10000/xc2-ns2-recomp/pull/253)，修复 [#248](https://github.com/weile10000/xc2-ns2-recomp/issues/248)）—— 修复夜间点光源照射下角色背后接触阴影缺失的问题。
- **Deep Pick 解除 16 层上限并导出混合状态**（[#254](https://github.com/weile10000/xc2-ns2-recomp/pull/254)）—— 解除 PBR 工作台像素深拾取的层数上限并导出每目标混合状态，方便材质作者定位材质层级。

### 5. 更快的启动、更轻的回放与 ThinLTO + PGO（附完整引用与鸣谢）

`v0.5.0` 汇集了 **8 项加载、回放与编译层面的性能优化**——最直观的感受是进入游戏时的着色器预热从 **7.8 秒缩短到 0.6 秒**；同时，CPU 回放与内存追踪开销进一步收紧，正式版 `xc2_rt.dll` 也首次采用 **Clang ThinLTO + PGO** 构建（体积从 `19.8 MB` 精简至 `16.5 MB`，减少 `16.7%`）。

开源 Switch 静态重编译生态能一路向前，靠的是社区开发者们彼此分享的探索成果。以下每一项优化都受惠于其他独立开源重编译项目与开发者的公开研究，在此郑重列出出处引用并致谢：

| 编号 | 优化内容与效果 | 最早可见引用来源与鸣谢 |
|---|---|---|
| **`LOAD-01`** | **常态保留 `spirv.preload.pack` 预热包** —— 顺序直读预热包而非每次启动逐个打开数千零散着色器文件（7,956 个着色器预热耗时 `7.8 s → 0.6 s`）。 | 参考来源：`MorpheusCode117/xc3-ns2-recomp@0479aa0`（感谢 **@eyeshield117**，2026-12-19），针对 XC2 启动器与 `play.ps1` 适配。 |
| **`REP-01`** | **`TpoolSnap` / `SpoolSnap` 升级 4 槽 LRU 缓存** —— 帧内多纹理/采样器池交替绘制时避免整表重复拷贝。 | 源自：`oakosb/xc3-ns2-recomp@188483a`（感谢 **@oakos**，2026-12-06）；同时参考 `leitoga/XC3-PC-PORT@32e2b5f`、`Puddz/Aionios-Native@795c156`、`MorpheusCode117/xc3-ns2-recomp@dd560e1`。 |
| **`REP-02`** | **`mirror_capture` 子页扫描 64 页整块跳过** —— 记录每 64 页写时间戳（`Mirror::cpu_wr_blk`），以 `O(N/64)` 跳过干净内存区间。 | 源自：`Puddz/Aionios-Native@904eeb1`（感谢 **@Puddz**，2026-12-13）。 |
| **`REP-03`** | **Stream-Out（XFB）管线键与布局剔除片元/几何着色器** —— 避免无关 FS/GS 状态污染 `ProgLayout` 与 `GraphicsKey`。 | 源自：`MorpheusCode117/xc3-ns2-recomp@f6c26fd`（感谢 **@KazimeirzOdnowiciel**，2026-12-11）；同时参考 `Puddz/Aionios-Native@03770c8`。 |
| **`REP-04`** | **放宽 `GetWriteWatch` 脏页合并跨度（`[memory] ww_gap_words = 16`，4 MiB）** —— 减少稀疏受控池页的内核态切换次数（支持 `NXRT_MEMORY_WW_GAP_WORDS` 调节）。 | 源自：`leitoga/XC3-PC-PORT@32e2b5f`（感谢 **@leitoga**，2026-12-08）；同时参考 `Cybermoon14/xc3-ns2-recomp@a30afe6`（感谢 **@Cybermoon14**）。 |
| **`BLD-01`** | **全运行时与 `xc2_rt` 开启 `-mcx16`** —— 与重编译模块已要求的 `+cx16` 对齐，解锁原生 16 字节无锁原子指令。 | 参考来源：`metrist38/fefw-recomp@039751d`（感谢 **@metrist38**，2026-11-27）；同时参考 `XiONDiGiTaL/EmblemWeave@04a1e464`、`MorpheusCode117/xc1de-ns2-recomp@cdc69de`、`Puddz/Aionios-Native@45e3d26`。 |
| **`BLD-02`** | **Clang ThinLTO（`-flto=thin`、`/OPT:REF`、`/OPT:ICF`）** —— 跨编译单元内联与死代码剥离，覆盖 `nxrt`、`nxrt_gfx`、`nxrt_game_xc2ns2_core` 与 `xc2_rt`。 | 参考来源：`metrist38/fefw-recomp@fba540b`（感谢 **@metrist38**，2026-11-27）；同时参考 `Puddz/Aionios-Native@45e3d26`、`MorpheusCode117/xc1de-ns2-recomp@cdc69de`。 |
| **`BLD-03`** | **Clang PGO + ThinLTO 正式构建** —— 基于 17,425 个函数真实运行画像优化热路径布局，`xc2_rt.dll` 瘦身 `16.7%`。 | 参考来源：`metrist38/fefw-recomp@e7f9911`（感谢 **@metrist38**，2026-11-27）；同时参考 `Puddz/Aionios-Native@45e3d26`（2026-12-09）。 |

### 6. 原生 5.1 环绕声与高密草地修复

- **可选原生 5.1 环绕声**：实现了 `set:sys GetAudioOutputMode`（cmd 43）。默认立体声零变动；在 `nxrt.ini` 中配置 `[audio] channels = 6` 即可启用原生 6 声道 48 kHz 5.1 输出。
- **高密草地超过 65,535 实例时的拉伸修复（[#184](https://github.com/weile10000/xc2-ns2-recomp/issues/184)）**：扩容动态 GPU 缓冲并修复 16 位实例计数回绕，解决了高草地视距下（如第四章开场回忆）偶发的全屏顶点拉伸问题。

---

## 安装与升级

- **从 `v0.4.x` 或 `v0.3.x` 升级（推荐）**：启动器内 **关于 → 立即检查 → 安装更新**（或直接用 `XC2-package-dist-0.5.0.zip` 覆盖解压到原目录）。存档、`save_backups/`、Mod、`wardrobe/`、`tex_override/`、`nxrt.ini` 与着色器缓存均会保留；点击 **「完成升级」** 后，安装程序会自动在本地生成 `scene_scan/semantic_mat.bin`（首次约 45 秒，后续直接复用）。
- **全新安装**：将 `XC2-package-dist-0.5.0.zip` 解压到新的空文件夹，运行 `xc2-launcher.exe`，选择你自己的 3.0.1 正版镜像后点击 **「开始构建」**。
- **从 `v0.2.x` 升级**：建议全新安装，再通过 **游玩 → 导入存档** 迁移进度。

---

## 已知问题

- **光焰同屏、XPBD 物理、PBR 与武器幻化均默认关闭** —— 可在游戏内 **F1 → 玩法 / 画面** 按需实时开启。
- **程序化草地加载距离上限（约 60–70 米）** —— 受限于引擎原生的固定尺寸 `MpfAuto` 7,680 字节流送窗口，欢迎有兴趣的开发者参与攻克。
- **N 卡回忆/过场花屏（[#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206)）** —— 请在启动器 **设置 → 画面** 或游戏内 **F1 → 画面** 将 **过场视频硬解后端** 切换为 **CUDA / NVDEC** 后重启游戏。
- **NVIDIA 默认 `frames_in_flight = 2` / DLSS 黑线（[#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74)）** —— 若 `>120 fps` 下不稳定可在 `nxrt.ini` 中设 `[gfx] frames_in_flight = 1`；若出现 DLSS 黑线请清除 NVIDIA App 的 DLSS 模型覆盖。
- **支持平台** —— 以原生 **Windows 11 x64** 为主要目标，**Windows 10 x64** 与 **Linux / SteamOS（Proton / Wine）** 为尽力支持。

---

## 致谢与法律声明

- **社区 PR 贡献** —— 感谢 **@ItsPoofy**（[#251](https://github.com/weile10000/xc2-ns2-recomp/pull/251)、[#252](https://github.com/weile10000/xc2-ns2-recomp/pull/252)、[#253](https://github.com/weile10000/xc2-ns2-recomp/pull/253)、[#254](https://github.com/weile10000/xc2-ns2-recomp/pull/254)）以及每一位提交日志、报错与复测反馈的玩家和开发者。
- **开源 Switch 重编译社区鸣谢** —— 诚挚感谢 **@metrist38**（`metrist38/fefw-recomp`）、**@oakos**（`oakosb/xc3-ns2-recomp`）、**@Puddz**（`Puddz/Aionios-Native`）、**@KazimeirzOdnowiciel** 与 **@eyeshield117**（`MorpheusCode117/xc3-ns2-recomp`、`MorpheusCode117/xc1de-ns2-recomp`）、**@leitoga**（`leitoga/XC3-PC-PORT`）、**@Cybermoon14**（`Cybermoon14/xc3-ns2-recomp`）与 **XiONDiGiTaL**（`EmblemWeave`）在 GPL-3.0-or-later 协议下开源的研究与性能优化工作。
- **上游与参考项目** —— **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**、`Goldoire/fefw-recomp` *（派生副本保留于 `third_party/fefw-recomp/`）*、**Ryujinx**（MIT）、**[@capibawa](https://github.com/capibawa)**（`nxnative`）、**[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**、**[Lichii](https://github.com/zortos293/Lichii)** 与 **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)** *（架构思路灵感；6 行 Multi-Bounce AO 近似公式出自 Jimenez et al. 2016，GPL-3.0）*。第三方库保留各自许可证，详见 `licenses/` 与 `THIRD_PARTY_NOTICES.md`。
- **许可证** —— **GPL-3.0-or-later**。本项目不授予任何任天堂游戏代码或资源的权利。
- **法律声明** —— 本项目为独立的非商业同人技术项目，与任天堂或 MONOLITH SOFT 无任何关联、赞助或背书关系。*Xenoblade Chronicles*、*Xenoblade Chronicles 2*、*Nintendo Switch* 与 *Nintendo Switch 2* 为任天堂商标。
