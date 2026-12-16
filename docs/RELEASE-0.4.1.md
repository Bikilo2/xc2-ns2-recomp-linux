# XC2 NS2 Recomp v0.4.1 — Weapons, Worlds & Texture Packs

> **Built out of love. Please support the official release and the future of the Xenoblade series.**

## Which file do I download?

| file | what it is | do I need it? |
|---|---|---|
| `XC2-package-dist-0.4.1.zip` | full player package: `0.4.1` launcher, updated `xc2_rt.dll`, `xc2_setup.py`, `tools/pbr` workbench, full toolchain | **yes** — new installs, manual upgrades, or `v0.2.2+` one-click **About → Updates** |
| `xc2-launcher-0.4.1-src.zip` | launcher source code | no |

*(Exact SHA-256 checksums are in `SHA256SUMS.txt` on the release page.)*

---

Projects carrying a `4.1` version number seem to hold a quiet magic of their own. May the new PBR texture-replacement pipeline in this release glide like that whale swimming through the deep sea—embracing a more open spirit to reshape the world you love. *(These release notes were lovingly crafted by Gemini.)*

## From the community

`v0.4.1` builds directly on `v0.4.0` with 70+ commits spanning live weapon transmog, the PBR Gen-2 & Texture Pack ecosystem, zero-lag 3D navigation, grass/world LOD polish, hot-path performance, and critical VRAM/DLSS stability fixes. Huge thanks to our community contributors:

- **Runtime-BDAT Live Weapon Transmog** ([#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232), by **@MoFan13**)  
  Adds a dual-pane live weapon appearance catalog in **F1 → Gameplay** covering **106 Blades** (64 Rare + 42 Common, including all 9 playable Torna drivers) and **305 weapon appearances**, with bilingual EN/ZH names decoded read-only from your own `bf2.arh` and instant in-field reload.
- **Restored multi-ring grass & unified World LOD / shadows** ([#231](https://github.com/weile10000/xc2-ns2-recomp/pull/231), by **@MoFan13**)  
  Restores multi-ring dense grass and near-grass shading, exposes grass/shadow sub-controls, and unifies `[pbr] world` + world LOD/NPC sub-settings under a single **World LOD, grass & shadows** switch in **F1 → Graphics**.
- **Zero-lag 3D navigation overlay camera** ([#233](https://github.com/weile10000/xc2-ns2-recomp/pull/233), by **@Hansnmor**)  
  Locks F4 3D navigation beacons and the ground ribbon to the render thread's same-frame unjittered G-Buffer View-Projection matrix, eliminating frame lag at 60/90/120 fps independently of PBR.
- **Zero-size bind safety & lock-free hot paths** ([#221](https://github.com/weile10000/xc2-ns2-recomp/pull/221), by **@Revelans**)  
  Eliminates mirror escapes on zero-size vertex/storage/uniform bindings and empty indexed draws, and adds lock-free flag checks so disabled PBR/world switches incur zero seqlock overhead.

---

## What's new in v0.4.1

### 1. Live Weapon Transmog ([#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232))

- **106 Blades / 305 Weapon Appearances**: Toggle **Weapon transmog** (`[xc2] weapon_transmog`, off by default) in **F1 → Gameplay** to assign any unlocked weapon model to any Blade across both the main game and *Torna — The Golden Country*.
- **Clean Bilingual Catalog**: Reads official English and Chinese names directly from your local `bf2.arh` (`common_ms.bdat`), filters unlocalized/enemy placeholder rows, and merges duplicate Blade rows (`Dagas`, `Sever`, `Corvin`, `Pneuma` event aliases) so transmog slots stay consistent across quests and NG+.
- **Instant In-Field Reload**: Changes apply live on Blade switch or immediately in the field without restarting.

### 2. PBR Gen-2 Upgrade, Texture Pack Manager & Live Workbench

> **Opt-in & zero overhead when off:** Both `[pbr] lighting` and `[pbr] gen2` remain off by default, and T3 texture overrides add zero cost when `tex_override/` is empty.

- **Launcher MO2-Style Texture Packs Page**: Drag and drop `.zip`, `.7z`, or folders into the new **Texture Packs** tab in `xc2-launcher.exe`. Reorder packs with top-wins priority (`tex_override/_order.json`), toggle packs on/off without modifying author `pack.json`, inspect cross-pack 16-hex hash conflicts, and monitor 4-state traffic-light load health from runtime logs.
- **Bundled PBR Live Workbench (`tools/pbr/`)**:
  - **How to open (3 steps):** ① Press **`End`** in-game to open the Graphics Tuner → ② Switch to the **Diagnostics & Experiments** tab → ③ Click **Open Workbench** in the top magnifier bar to launch the local browser workbench (zero CMD window; Edge/Chrome standalone window).
  - **T1 Super Pixel Probe (Deep Pick)** & **T1.5 Multi-Camera Scene Scanner** with instant full-group neon-magenta highlighting;
  - **All-Map Cross-Scene Impact Index** & direct `bf2.ard` vanilla thumbnail decoding;
  - **One-Click CC0 Texture Search** (`3Dassets.one`, `ambientCG`, `Poly Haven`, `CGBookcase`, `TextureCan`, `ShareTextures`) and drag-and-drop `.zip` / PNG auto-conversion (NormalDX → NormalGL flip, Roughness → Gloss, optional vanilla tone matching, pre-mipped DDS encoding, and live in-game hot reload);
  - **Creator Kit & Spec Guide**: Bilingual [`docs/PBR_AUTHORING_GUIDE.md`](PBR_AUTHORING_GUIDE.md) (walkthrough, DCC export recipes, Skyrim → XC2 differences), 6-point `pack_spec.py` validator, and Vanilla Reference Kit exporter for Substance / Blender / Photoshop workflows.
- **PBR Gen-2 Rendering Enhancements**:
  - **Character Shading (M3)**: 5-submaterial separation (Eye / Hair / Metal / Skin / Cloth), XC3-inspired skin subsurface diffusion & Eye Jewel 2.1 highlights, and anisotropic hair strand shift;
  - **Shadows & Bloom (M2)**: PCSS contact-hardening soft shadows with smooth CSM cascade blending/far fade, source-level vanilla Bloom scaling, and 7-mip adaptive Soft Bloom;
  - **World & Cloud Sea (M4)**: Rock/cliff triplanar micro-normal detail with zero-lag render-thread camera lock, foliage tuft relief & dual-lobe backlit SSS, weather-linked wetness, and live sea-level Cloud Sea volume relief + zero-noise 3D coastal mist.
- **Zero-Decode DDS Texture Loader (T3)**: Direct DX10/DX9 DDS (`BC7`/`BC5`/`BC4`/`BC3`/`BC1`/`RGBA8`) upload with full pre-generated mipmaps and strict sRGB/UNORM inheritance.

### 3. Unified World LOD / Grass & 3D Navigation ([#231](https://github.com/weile10000/xc2-ns2-recomp/pull/231), [#233](https://github.com/weile10000/xc2-ns2-recomp/pull/233))

- **Single World Switch in F1 → Graphics**: Consolidated `[pbr] world`, multi-ring grass restoration, near-grass shading fix, shadow quality/distance, and world LOD/NPC sub-settings under one switch; defaulted `npc_dist_mult` to `1.0` with field entity pool guards ([#223](https://github.com/weile10000/xc2-ns2-recomp/issues/223)).
- **Render-Thread 3D Navigation Camera**: F4 3D waypoints and ground path ribbon now track the unjittered render-thread G-Buffer camera directly at full display refresh rate.

### 4. Stability, Performance & Packaging Fixes

- **DLSS / VRAM Budget Warning Fix ([#121](https://github.com/weile10000/xc2-ns2-recomp/issues/121), [#228](https://github.com/weile10000/xc2-ns2-recomp/issues/228), [#234](https://github.com/weile10000/xc2-ns2-recomp/issues/234))**: Preserves DLSS output instead of dropping frames / black-screening when the driver emits `eWarnOutOfVRAM` budget warnings, and fixes nighttime PBR lighting.
- **Dark-Scene PBR & Wardrobe Playable-Model Fix ([#220](https://github.com/weile10000/xc2-ns2-recomp/issues/220))**: Attenuates eye highlights in dark scenes, respects Cloud Sea depth when compositing PBR, and prefers playable models over cutscene variants in Wardrobe; logs skip reasons/DRSM flags when third-party `.wismt` mods stay raw.
- **Lock-Free Hot Paths & Empty-Draw Guards ([#221](https://github.com/weile10000/xc2-ns2-recomp/pull/221))**: Early-outs for disabled PBR/CSM/draw-distance hooks, 48 MiB default grass pool (expanded only when `[pbr] world` is on), and safe handling of zero-size bindings and 0-index draws.
- **Diagnostics & Packaging Hardening**: Split NVN trace snapshot exports across presents, reject non-finite World ini values, atomic multi-key config writes, pinned embedded Python dependencies (`numpy`, `pillow`, `lz4`, `zstandard`, `capstone`), and strict payload/ZIP SHA-256 verification.

---

## Installing / upgrading

- **From `v0.4.0` or `v0.3.x` (recommended)**: Open the launcher → **About → Check now → Install update** (or extract `XC2-package-dist-0.4.1.zip` over the existing install folder). User data (`save/`, `save_backups/`, `mods/`, `wardrobe/`, `tex_override/`, `nxrt.ini`, `shader_cache/`) is preserved. If a step needs updating, **Play** will offer **Finish upgrade**.
- **Clean install**: Extract `XC2-package-dist-0.4.1.zip` into a new empty folder, run `xc2-launcher.exe`, select your own retail 3.0.1 dump, and click **Set up**.
- **From `v0.2.x`**: A clean install is recommended; use **Play → Import saves** to bring over your saves.

---

## Known issues

- **Experimental PBR & Weapon Transmog are opt-in (off by default)** — Toggle them in **F1 → Graphics / Gameplay**.
- **Procedural grass draw-distance ceiling (~60–70 m)** — Bounded by the engine's fixed-size `MpfAuto` 7,680-byte streaming window; contributions welcome.
- **NVIDIA flashback / cutscene video corruption ([#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206))** — Switch **Cutscene hwdec backend** to **CUDA / NVDEC** in Launcher **Settings → Picture** or **F1 → Graphics** and restart.
- **NVIDIA `frames_in_flight = 2` default / DLSS black lines ([#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74))** — If unstable at >120 fps, set `[gfx] frames_in_flight = 1`; clear NVIDIA App DLSS model overrides if you see black lines.
- **Supported platforms** — Native **Windows 11 x64** is the primary target; **Windows 10 x64** and **Linux / SteamOS (Proton / Wine)** are best-effort.

---

## Credits & legal notice

- **Community** — Thank you to **@MoFan13**, **@Hansnmor**, **@Revelans**, and everyone submitting PRs, crash reports, logs, and retests.
- **Upstream & references** — **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**, `Goldoire/fefw-recomp` *(vendored fork in `third_party/fefw-recomp/`)*, **Ryujinx** (MIT), **[@capibawa](https://github.com/capibawa)** (`nxnative`), **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**, **[Lichii](https://github.com/zortos293/Lichii)**, and **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)** *(architectural inspiration; 6-line multi-bounce AO approximation from Jimenez et al. 2016, GPL-3.0)*. Third-party libraries keep their own licences — see `licenses/` and `THIRD_PARTY_NOTICES.md`.
- **Licence** — **GPL-3.0-or-later**. Nothing here grants any rights to Nintendo's game code or assets.
- **Legal** — An independent, non-commercial fan project. Not affiliated with, sponsored by, or endorsed by Nintendo or MONOLITH SOFT. *Xenoblade Chronicles*, *Xenoblade Chronicles 2*, *Nintendo Switch* and *Nintendo Switch 2* are trademarks of Nintendo.

---

# XC2 NS2 重编译 v0.4.1 —— 武器幻化、世界进阶与材质包生态

> **始于热爱，请支持正版，为了《异度神剑》系列的未来。**

## 我该下哪个文件？

| 文件 | 是什么 | 需要吗 |
|---|---|---|
| `XC2-package-dist-0.4.1.zip` | 完整玩家包：`0.4.1` 启动器、新版 `xc2_rt.dll`、`xc2_setup.py`、`tools/pbr` 工作台与完整工具链 | **要** —— 全新安装、手动覆盖升级，或 `v0.2.2+` 启动器内一键更新 |
| `xc2-launcher-0.4.1-src.zip` | 启动器源码 | 不用 |

*（精确 SHA-256 校验值见发布页的 `SHA256SUMS.txt`。）*

---

带4.1版本号的项目似乎有一些别样的魔力，我希望这个版本新增的PBR材质替换功能也能犹如深海中游曳的那头鲸鱼，以更开放的态度去改变你喜欢的世界（本篇公告由亲爱的Gemini完成）

## 社区贡献（PR）

`v0.4.1` 在 `v0.4.0` 基础上汇聚了 70 余次提交，涵盖实时武器幻化、PBR Gen-2 与材质包/工作台完整生态、零延迟 3D 导航、密草与世界视距统一、热路径性能优化以及多项高优显存/DLSS 稳定性修复。诚挚感谢社区贡献者：

- **运行时 BDAT 实时武器幻化**（[#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232)，感谢 **@MoFan13**）  
  在 **F1 → 玩法** 新增双栏实时武器幻化目录，覆盖正篇与黄金国共 **106 位异刃**（64 稀有 + 42 普通，含黄金国 9 位可玩角色）与 **305 种武器外观**，中英双语名称直接从本地 `bf2.arh` 只读解码，野外换装即时生效。
- **多环密草恢复与世界视距/阴影单总开关统一**（[#231](https://github.com/weile10000/xc2-ns2-recomp/pull/231)，感谢 **@MoFan13**）  
  恢复多环密草内圈与近景草表现，并将 `[pbr] world` 与世界 LOD/草地/阴影子项统一收口至 **F1 → 画面** 单个「世界视距与阴影增强」总开关。
- **3D 导航叠层锁定渲染线程同帧 G-Buffer 相机**（[#233](https://github.com/weile10000/xc2-ns2-recomp/pull/233)，感谢 **@Hansnmor**）  
  F4 3D 导航路标与地面引导线直接锁定渲染线程同帧去抖动 `vp_c3` 相机（独立于 PBR），在 60/90/120 fps 下彻底消除跟随延迟与抖动。
- **零尺寸绑定防护与热路径无锁优化**（[#221](https://github.com/weile10000/xc2-ns2-recomp/pull/221)，感谢 **@Revelans**）  
  拦截空网格引起的零尺寸顶点/存储/UBO 绑定与 0 索引绘制越界，并为 PBR/世界视距热路径引入无锁标志检查，关闭开关时零额外开销。

---

## v0.4.1 核心更新

### 1. 实时武器幻化（[#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232)）

- **106 异刃 / 305 种官方武器外观**：在 **F1 → 玩法** 开启 **武器幻化**（`[xc2] weapon_transmog`，默认关闭），即可为正篇与《黄金之国伊拉》的任意异刃实时指定武器外观。
- **纯净中英双语目录**：从玩家本地 `bf2.arh`（`common_ms.bdat`）只读解码官方中/英文名，过滤未本地化与敌人占位行，并将雄黄（任务前后）、斩铁（敌人/二周目队友）、神八与灵（事件行）的重复行规范合并，避免任务推进或切周目后槽位断档。
- **野外即时刷新**：切刃或在野外切换外观均即时生效，无需重启或切图。

### 2. PBR Gen-2 渲染升级、材质包管理与实时工作台

> **默认关闭、空目录零开销：** `[pbr] lighting` 与 `[pbr] gen2` 仍默认关闭；`tex_override/` 为空时 T3 材质替换零开销。

- **启动器 MO2 风格「材质包」管理页**：在 `xc2-launcher.exe` 新增 **材质包** 页面，支持 `.zip` / `.7z` / 文件夹拖拽导入、顶部优先排序（`tex_override/_order.json`）、无损启停（不改动作者 `pack.json`）、包间 16-hex 哈希冲突检测，以及基于运行日志的四态红绿灯加载健康度。
- **内置 PBR 实时工作台（`tools/pbr/`）**：
  - **三步打开工作台**：① 游戏内按 **`End`** 键呼出调参面板 → ② 切到 **「诊断与实验」** 页签 → ③ 点击顶部放大镜条右侧的 **「打开工作台」**，即可无黑框静默拉起本地浏览器独立窗口；
  - **T1 超级像素探针（Deep Pick）** 与 **T1.5 多视角场景扫描**，支持整组材质瞬间品红高亮定位；
  - **全地图跨场景影响倒排索引** 与直接解码 `bf2.ard` 显示原版贴图缩略图；
  - **一键直达 CC0 免版权素材站**（`3Dassets.one` 全站聚合、`ambientCG`、`Poly Haven`、`CGBookcase`、`TextureCan`、`ShareTextures`），拖入下载的 `.zip` 或单张 PNG 即可自动翻转 DX→GL 法线、Roughness→Gloss 转换、对齐原图色调、编码带 Mipmap 的 DDS 并实时热重载游戏；
  - **创作者套件与规范指南**：新增双语 [`docs/PBR_AUTHORING_GUIDE.md`](PBR_AUTHORING_GUIDE.md#中文)（完整上手指南、Substance/Blender/PS 导出配方与老滚5迁移速查）、6 项 Spec 体检器 `pack_spec.py` 与原版参考套件导出。
- **PBR Gen-2 画质进阶**：
  - **角色渲染（M3）**：5 类二次元子材质分离（眼 / 发 / 金属 / 皮肤 / 布料）、XC3 风格皮肤次表面散射与 Eye Jewel 2.1 眼部高光、各向异性发丝高光；
  - **阴影与泛光（M2）**：PCSS 接触硬化软阴影 + CSM 级联平滑过渡与远景淡出、源头级原版 Bloom 缩放 + 7-mip 自适应柔和 Bloom；
  - **世界与云海（M4）**：岩壁/悬崖三平面微法线与零延迟渲染线程相机锁定、草地/植被微浮雕与双瓣背光次表面透光、天气联动地面湿润度，以及云海实时海平面探针 + 零噪点 3D 体积海岸雾。
- **零解码 DDS 材质加载器（T3）**：支持 DX10/DX9 预生成 Mipmap 的 DDS（`BC7`/`BC5`/`BC4`/`BC3`/`BC1`/`RGBA8`）直传显存并严格继承原贴图 sRGB/UNORM 色彩空间。

### 3. 世界视距 / 密草统一与 3D 导航零延迟（[#231](https://github.com/weile10000/xc2-ns2-recomp/pull/231)、[#233](https://github.com/weile10000/xc2-ns2-recomp/pull/233)）

- **F1 → 画面 单总开关收口**：整合 `[pbr] world`、多环密草与近景草修复、阴影距离/画质以及世界 LOD/NPC 子项；`npc_dist_mult` 默认调整为 `1.0` 并增加野外实体池防溢出保护（[#223](https://github.com/weile10000/xc2-ns2-recomp/issues/223)）。
- **零延迟 3D 导航**：F4 3D 路标与地面路径带直接对齐渲染线程 G-Buffer 去抖动相机。

### 4. 稳定性、性能与打包校验修复

- **显存预算警告 DLSS 黑屏/丢输出修复（[#121](https://github.com/weile10000/xc2-ns2-recomp/issues/121)、[#228](https://github.com/weile10000/xc2-ns2-recomp/issues/228)、[#234](https://github.com/weile10000/xc2-ns2-recomp/issues/234)）**：驱动上报 `eWarnOutOfVRAM` 时完整保留 DLSS 输出不再丢帧/黑屏，并修正夜间 PBR 光照表现。
- **暗场 PBR 与衣橱过场模型修复（[#220](https://github.com/weile10000/xc2-ns2-recomp/issues/220)）**：暗场衰减眼部过曝高光、PBR 合成尊重云海深度、衣橱优先匹配可玩模型而非过场变体，并在第三方 `.wismt` Mod 未能自动修复时输出清晰跳过原因与 DRSM 标记日志。
- **热路径无锁与空绘制防护（[#221](https://github.com/weile10000/xc2-ns2-recomp/pull/221)）**：关闭 PBR/CSM/视距开关时热路径直接早退、草地池默认 48 MiB（仅在开启 `[pbr] world` 时扩容），并拦截空网格引起的零尺寸绑定与 0 索引绘制。
- **诊断与发布包校验加固**：NVN 快照按帧分片导出避免触发看门狗、拒绝非有限数值的 World ini 参数、多键配置原子写盘、锁定内置 Python 依赖（`numpy`/`pillow`/`lz4`/`zstandard`/`capstone`）并校验全量 ZIP SHA-256。

---

## 安装与升级

- **从 `v0.4.0` 或 `v0.3.x` 升级（推荐）**：启动器内 **关于 → 立即检查 → 安装更新**（或直接用 `XC2-package-dist-0.4.1.zip` 覆盖解压到原目录）。存档、`save_backups/`、Mod、`wardrobe/`、`tex_override/`、`nxrt.ini` 与着色器缓存均会保留；若需要补跑更新步骤，**「游玩」** 按钮会提示 **「完成升级」**。
- **全新安装**：将 `XC2-package-dist-0.4.1.zip` 解压到新的空文件夹，运行 `xc2-launcher.exe`，选择你自己的 3.0.1 正版镜像后点击 **「开始构建」**。
- **从 `v0.2.x` 升级**：建议全新安装，再通过 **游玩 → 导入存档** 迁移进度。

---

## 已知问题

- **实验性 PBR 与武器幻化默认关闭** —— 可在 **F1 → 画面 / 玩法** 按需开启。
- **程序化草地加载距离上限（约 60–70 米）** —— 受限于引擎原生的固定尺寸 `MpfAuto` 7,680 字节流送窗口，欢迎有兴趣的开发者参与攻克。
- **N 卡回忆/过场花屏（[#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206)）** —— 请在启动器 **设置 → 画面** 或游戏内 **F1 → 画面** 将 **过场视频硬解后端** 切换为 **CUDA / NVDEC** 后重启游戏。
- **NVIDIA 默认 `frames_in_flight = 2` / DLSS 黑线（[#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74)）** —— 若 `>120 fps` 下不稳定可在 `nxrt.ini` 中设 `[gfx] frames_in_flight = 1`；若出现 DLSS 黑线请清除 NVIDIA App 的 DLSS 模型覆盖。
- **支持平台** —— 以原生 **Windows 11 x64** 为主要目标，**Windows 10 x64** 与 **Linux / SteamOS（Proton / Wine）** 为尽力支持。

---

## 致谢与法律声明

- **社区** —— 感谢 **@MoFan13**、**@Hansnmor**、**@Revelans** 以及所有提交 PR、日志、报错与复测反馈的玩家和开发者。
- **上游与参考项目** —— **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**、`Goldoire/fefw-recomp` *（派生副本保留于 `third_party/fefw-recomp/`）*、**Ryujinx**（MIT）、**[@capibawa](https://github.com/capibawa)**（`nxnative`）、**[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**、**[Lichii](https://github.com/zortos293/Lichii)** 与 **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)** *（架构思路灵感；6 行 Multi-Bounce AO 近似公式出自 Jimenez et al. 2016，GPL-3.0）*。第三方库保留各自许可证，详见 `licenses/` 与 `THIRD_PARTY_NOTICES.md`。
- **许可证** —— **GPL-3.0-or-later**。本项目不授予任何任天堂游戏代码或资源的权利。
- **法律声明** —— 本项目为独立的非商业同人技术项目，与任天堂或 MONOLITH SOFT 无任何关联、赞助或背书关系。*Xenoblade Chronicles*、*Xenoblade Chronicles 2*、*Nintendo Switch* 与 *Nintendo Switch 2* 为任天堂商标。
