# XC2 NS2 Recomp v0.6.0 — The Conduit Opens

> **Built out of love. Please support the official release and the future of the Xenoblade series.**

## Which file do I download?

| file | what it is | do I need it? |
|---|---|---|
| `XC2-package-dist-0.6.0.zip` | full player package: `0.6.0` launcher, `xc2_rt.dll`, `xc2_setup.py`, `tools/pbr` workbench, full toolchain | **yes** — new installs, manual upgrades, or `v0.2.2+` one-click **About → Updates** |
| `xc2-launcher-0.6.0-src.zip` | launcher source code | no |

*(Exact SHA-256 checksums are in `SHA256SUMS.txt` on the release page.)*

---

Every feature we have built or brought into this project since day one—Dual Aegis, 3D navigation, the voice subtitle framework, field party switching, live Wardrobe & Weapon Transmog, and now the Conduit suite—has been driven by a single goal: **to let people who love *Xenoblade Chronicles 2* experience this journey more completely and more joyfully.** Just as importantly, we have always guarded your right to **turn every single enhancement off** and enjoy the game completely untouched, exactly as it was originally crafted. May everyone set out across Alrest in whatever way feels most free to you. Thank you for being here.

In `v0.5.0`, we quietly decoupled the internals to prepare the ground for a future **Conduit** foundation. In **`v0.6.0`**, that gateway opens—press **`F2`** anytime in-game to summon a unified companion suite built directly on top of your own local 3.0.1 archive: **modern multi-slot saves**, a **10-tab World Codex with native waypoint routing**, an **in-engine 3D Model & Voice Studio (`Ontos`)**, and a **live 3D Fitting Room**—alongside **11 stability, pacing, display, and PBR fixes** from community reports and the launch of our official **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)**.

---

## 1. Modern Multi-Slot Save Manager & Quick Hub (`F2`)

No more juggling a single save slot or worrying about overwriting a 150-hour playthrough:

- **Multi-slot manual saves + periodic auto-saves + unified 15-backup rotation**: Reads native `scenario_flag` chapters, official area titles, party portraits, and crisp thumbnails captured asynchronously on the existing frame fence (`vk_renderer.cpp` `AsyncCap`), eliminating the ~85 ms present hitch when opening the hub or auto-saving.
- **Title-screen loading & Base ↔ Torna hot-loading**: Load any slot directly from the title screen or switch between the main game and *Torna – The Golden Country* without restarting.
- **Built on `ConduitRT`**: Powered by a new `InputArbiter`, `RGBA16F` linear multi-canvas Uber-SDF vector UI, and a single-descriptor `2560×2560` LRU portrait atlas—with live **in-place EN / ZH language switching** right inside the hub.

---

## 2. World Codex — 10-Tab Bilingual Encyclopedia & Native Navigation (`F2`)

Built to replace Alt+Tabbing to external wikis and spreadsheets, the **World Codex** parses your own local 3.0.1 archive in real time (zero game data shipped) and stays strictly faithful to vanilla rules:

- **Full coverage across Base Game & Torna**:
  - **Monsters & Unique Monsters**: Stats, drops, patrol routes, graves, and verified rematch destinations.
  - **Materials & Gathering**: Traces direct, indirect, salvage, quest, and shop sources down to discovered landmarks, Field Skills, and parsed spawn conditions.
  - **Pouch Items, Core Chips, Shops & Deeds**: Separates regular shops from craft/exchange counters, tracks real Development Level discounts, and reads your live deed & item ownership.
  - **Quests, Merc Missions & Torna Community**: Cross-links child/parent quests, shop unlocks, and Blade Affinity requirements.
  - **Blade Affinity Charts & Heart-to-Hearts**: Prioritizes unmet nodes, reads native unlock flags separately from task counters, indexes Heart-to-Heart anchors & inn scripts, and routes you to the exact next step.
  - **Battle Lessons**: Review tutorial tips anytime.
- **Spoiler-safe by design**: Until you explicitly opt into free-view, locked monsters, undiscovered locations, unreached shop expansions, and cross-region targets follow the game's own visibility gates—never spoiling names or destinations ahead of your progress.
- **Native Skip Travel hand-off**: Pick a verified target and let the Codex open the game's own Skip Travel confirmation dialog, then resume 3D guidance along walkable approach points once you arrive.

---

## 3. Ontos 3D Studio, Voice Studio & Live Fitting Room (`F2`)

- **Ontos 3D Model Studio**: A custom `spch`-free model loader (`crates/ontos`, built on top of `xc3_lib` / `xc3_model` 0.23.0) paired with a dedicated Vulkan 4× MSAA viewport inside `F2`, showcasing **all Drivers, 65 Blades, 304 Weapons (including dual-wield & outfits), and normal monsters** directly from your local `/model/` archive—complete with Studio PBR/M3 lighting & shadow maps, live `.mot` animation playback with TRS crossfading, dynamic follow camera (`Confront` / `Resonance` modes), **micro-expressions** (morph targets, `FC_*` facial bone overlays, blinking & saccades), 4 UI themes (Obsidian default), and clean PNG capture.
- **Voice Studio**: Browse and play in-game voice lines with live **RMS lip-sync** and bilingual subtitles.
- **Live 3D Fitting Room**: Built directly on the Live Wardrobe ([#212](https://github.com/weile10000/xc2-ns2-recomp/pull/212), **@Revelans**) and Live Weapon Transmog ([#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232), **@MoFan13**) foundations, sharing the same 3D viewport core so you can preview outfits and weapon skins in 3D before applying them—supporting multi-character batch apply and team preset restore. The original F1 Gameplay appearance controls have been consolidated into **F2** as the default appearance hub (with F1 fallback retained).

---

## 4. Stability, Pacing, Display & PBR Fixes

Thank you to everyone who sent logs, screenshots, and diagnostic bundles after `v0.5.1` (please retest on `v0.6.0` and let us know in the linked issues):

- **Frame pacing & CPU idle ([#279](https://github.com/weile10000/xc2-ns2-recomp/issues/279), [#268](https://github.com/weile10000/xc2-ns2-recomp/issues/268))**: Bounded coarse sleep in `renderSyncSys` cuts frame-limiter busy-wait overhead; 3.0.1 `fps_follow` now reads lock-free `frame_times_recent`.
- **AMD FSR 3 Frame Generation stalls ([#269](https://github.com/weile10000/xc2-ns2-recomp/issues/269), [#276](https://github.com/weile10000/xc2-ns2-recomp/issues/276))**: Suppresses AMD Anti-Lag 2 for sessions where FFX presentation hooks are active, preventing recurring stalls while preserving your saved low-latency preference and standalone upscaling.
- **AMD iGPU large-pool import mitigation ([#245](https://github.com/weile10000/xc2-ns2-recomp/issues/245), [#154](https://github.com/weile10000/xc2-ns2-recomp/issues/154), [#274](https://github.com/weile10000/xc2-ns2-recomp/issues/274))**: Defaults to lazy disjoint imports for direct host pools ≥ 256 MiB on AMD iGPUs without mirror capture (keeping smaller movie pools contiguous) and adds live heap/import telemetry; confirmation on affected iGPU hardware is ongoing.
- **Win32 fullscreen alignment ([#277](https://github.com/weile10000/xc2-ns2-recomp/issues/277))**: Snaps fullscreen window bounds to `MONITORINFO::rcMonitor` via `SWP_FRAMECHANGED`, fixing decorated-to-borderless offsets (`-8, -31`) that left the taskbar visible.
- **Field party-leader switch warp fix ([#271](https://github.com/weile10000/xc2-ns2-recomp/issues/271))**: Explicitly captures the controlled actor's position into `PartyChangeRequest` before switching field leaders so the party no longer warps back to a landmark.
- **PBR visual fixes ([#273](https://github.com/weile10000/xc2-ns2-recomp/issues/273), [#270](https://github.com/weile10000/xc2-ns2-recomp/issues/270), [#272](https://github.com/weile10000/xc2-ns2-recomp/issues/272))**:
  - Skips DoF replacement on auto-focus variant `b05ab4239763ca67` (fixing cutscene-wide blur);
  - Lowers the dark-room eye lighting floor (`0.55 → 0.14`) and widens adjacent character blocker checks so eyes stop glowing in dark interiors and point-light character shadows stay intact;
  - Eliminates volumetric fog flicker, blocky pulsing lights, and invisible mid-air light orbs via degenerate-light rejection, `halo_rad <= eff_rad * 0.90`, and luminance-adaptive temporal blending.
- **Diagnostics ([#278](https://github.com/weile10000/xc2-ns2-recomp/issues/278), [#281](https://github.com/weile10000/xc2-ns2-recomp/issues/281))**: Adds opt-in exact feedback-shader copy override, NVIDIA diagnostic checkpoints around upscaler/feedback passes, truthful Vulkan validation-layer reporting, and thread-dump capture for movie startup waits.

---

## 5. Community Hub & Clear Project Scope

We have officially opened **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)** (`Announcements`, `General & Q&A`, `Ideas & Architecture`, and `Mods & Cheats`) and documented our **Project Scope & Non-Goals** in `README.md` and `CONTRIBUTING.md`:

- **Mainline** focuses on faithful static recompilation, stability, rendering/platform features, and non-invasive QoL that preserves stock gameplay rules and save compatibility.
- **Cheats, rate edits, NG+ unlock bypasses, and speedhacks** belong to community mods/DMNT cheats—please share and collaborate on them in **Discussions (`Mods & Cheats`)**, and bring technical ideas or PR proposals to **Discussions (`Ideas & Architecture`)**!

---

## Installing / upgrading

- **From `v0.5.1` (recommended)**: Open the launcher → **About → Check now → Install update** (or extract `XC2-package-dist-0.6.0.zip` over your existing install folder). Your saves, `save_backups/`, `mods/`, `wardrobe/`, `tex_override/`, `nxrt.ini`, `scene_scan/semantic_mat.bin`, and `shader_cache/` are preserved; **`v0.6.0` requires no re-lift** when upgrading from `v0.5.1`.
- **From `v0.5.0`, `v0.4.x`, or `v0.3.x`**: Same in-place update; click **Finish upgrade** when prompted if your install needs the `v0.5.1` pool hook re-link.
- **Clean install**: Extract `XC2-package-dist-0.6.0.zip` into a new empty folder, run `xc2-launcher.exe`, point it at your own retail 3.0.1 dump, and click **Set up**.

---

## Known issues

- **World Codex data completeness**: The World Codex derives all entries directly from your local in-game BDAT/archive data rather than hand-curated external wikis, so rare edge-case conditions, hidden triggers, or niche entries may be incomplete or have minor omissions.
- **3D Navigation in complex terrain**: The waypoint & NavMesh router may occasionally fail or stall across complex multi-level verticality, scripted gates/elevators, or special environmental transitions.
- **All optional gameplay & visual enhancements remain opt-in**: Free Camera, Dual Aegis, XPBD Physics, Deferred PBR, and Weapon Transmog are off by default and can be toggled live anytime in **F1 / F2**.
- **Procedural grass draw-distance ceiling (~60–70 m)** — Bounded by the engine's fixed-size `MpfAuto` 7,680-byte streaming window.
- **NVIDIA flashback / cutscene video corruption ([#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206))** — Switch **Cutscene hwdec backend** to **CUDA / NVDEC** in Launcher **Settings → Picture** or **F1 → Graphics** and restart.
- **NVIDIA `frames_in_flight = 2` default / DLSS black lines ([#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74))** — If unstable at >120 fps, set `[gfx] frames_in_flight = 1`; clear NVIDIA App DLSS model overrides if you see black lines.
- **Supported platforms** — Native **Windows 11 x64** is the primary target; **Windows 10 x64** and **Linux / SteamOS (Proton / Wine)** are best-effort.

---

## Credits & legal notice

- **Appearance foundation (Wardrobe & Weapon Transmog)** — Special thanks again to **@Revelans** ([#212](https://github.com/weile10000/xc2-ns2-recomp/pull/212), Live Wardrobe & Switch 1→2 costume repair) and **@MoFan13** ([#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232), Runtime-BDAT Live Weapon Transmog). Their original systems remain the core engine behind the new **F2 Live 3D Fitting Room**, where the former F1 appearance entry has now been consolidated (with F1 fallback preserved).
- **Model & asset format foundation (`xc3_lib` / `xc3_model`)** — Heartfelt thanks to **[@ScanMountGoat](https://github.com/ScanMountGoat)** and contributors of **[xc3_lib](https://github.com/ScanMountGoat/xc3_lib)** (`xc3_lib` & `xc3_model` 0.23.0, MIT). Our `crates/ontos` C-FFI loader, `spch`-free XC2 3.0.1 pipeline, and Vulkan `StudioViewport` / Fitting Room renderer are built in-house on top of `xc3_lib` / `xc3_model`'s authoritative binary format parsing, LOD import, skinning/skeleton structures, Murmur3 bone hashing, and XC2 material/alpha-mask rules.
- **Community testing & reports** — Thank you to everyone who submitted logs, screenshots, and diagnostic bundles across `#154`, `#245`, `#268`, `#269`, `#270`, `#271`, `#272`, `#273`, `#274`, `#276`, `#277`, `#278`, `#279`, and `#281`.
- **Upstream & references** — **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**, `Goldoire/fefw-recomp` *(vendored fork in `third_party/fefw-recomp/`)*, **Ryujinx** (MIT), **[@capibawa](https://github.com/capibawa)** (`nxnative`), **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**, **[Lichii](https://github.com/zortos293/Lichii)**, and **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)**. Third-party libraries keep their own licences — see `licenses/` and `THIRD_PARTY_NOTICES.md`.
- **Licence** — **GPL-3.0-or-later**. Nothing here grants any rights to Nintendo's game code or assets.
- **Legal** — An independent, non-commercial fan project. Not affiliated with, sponsored by, or endorsed by Nintendo or MONOLITH SOFT. *Xenoblade Chronicles*, *Xenoblade Chronicles 2*, *Nintendo Switch* and *Nintendo Switch 2* are trademarks of Nintendo.

---

# XC2 NS2 重编译 v0.6.0 —— 门扉开启（Conduit）

> **始于热爱，请支持正版，为了《异度神剑》系列的未来。**

## 我该下哪个文件？

| 文件 | 是什么 | 需要吗 |
|---|---|---|
| `XC2-package-dist-0.6.0.zip` | 完整玩家包：`0.6.0` 启动器、`xc2_rt.dll`、`xc2_setup.py`、`tools/pbr` 工作台与完整工具链 | **要** —— 全新安装、手动覆盖升级，或 `v0.2.2+` 启动器内一键更新 |
| `xc2-launcher-0.6.0-src.zip` | 启动器源码 | 不用 |

*（精确 SHA-256 校验值见发布页的 `SHA256SUMS.txt`。）*

---

项目建立以来，我们所做的每一项功能补全与引入——光焰同行、3D 导航、语音字幕框架、野外异刃切换、服装与武器幻化，乃至今天上线的一整套 Conduit 系统——归根结底都只为了同一个目标：**让热爱《异度之刃 2》的玩家，能够更加完整、更加愉快地享受这场旅程。** 与此同时，我们也始终严格保留着每一位玩家**随时关掉所有改进、去享受原汁原味游戏魅力的权利**。愿大家都能以更自由的方式，走完属于自己的幽界之旅。谢谢你们一路相伴。

在 `v0.5.0` 里，我们曾悄悄为未来的 **Conduit（门扉/枢纽）** 架构铺下地基。到了 **`v0.6.0`**，这扇门正式打开了——游戏内随时按下 **`F2`**，即可呼出一整套基于你本地 3.0.1 归档实时构建、严格不破坏原版规则与存档兼容性的现代伴随系统：**多槽位存档管理器**、**全 10 标签双语世界百科与原生导航**、**自研 `Ontos` 3D 模型与语音鉴赏室**，以及 **实时 3D 试衣间**；同时落地 **11 项社区反馈的稳定性、帧率、显示与 PBR 渲染修复**，并正式上线 **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)** 社区板块。

---

## 一、现代多槽位存档管理器 & Quick Hub（`F2`）

告别原版单存档槽位的提心吊胆：
- **多槽位手动存读档 + 定时自动存档 + 统一 15 份安全轮转备份**：直接读取原版 `scenario_flag` 章节、官方地名、队伍立绘与缩略图；缩略图采用帧尾 Fence 异步回读（`vk_renderer.cpp` `AsyncCap`），消除了打开界面或自动存档时的 ~85 ms 卡顿。
- **标题界面直接读档 & 本篇/伊拉无缝热切换**：无需重启即可在主标题读档，或在《异度之刃 2》本篇与《黄金之国伊拉》之间直接切换读取。
- **全新 `ConduitRT` 底层**：由统一输入仲裁（`InputArbiter`）、`RGBA16F` 线性多画布 Uber-SDF 矢量渲染与单描述符 `2560×2560` LRU 图集驱动，支持在界面内一键即时切换简中 / 英文。

---

## 二、世界百科（World Codex）—— 全 10 标签双语图鉴与原生导航（`F2`）

不再需要频繁 Alt+Tab 切出去查 Wiki 和表格——世界百科全部从你本地 3.0.1 游戏归档实时解析（零游戏数据分发），完整覆盖本篇与伊拉：
- **怪物与珍稀种**：属性、掉落、巡逻点、墓碑与实测可抵达的复战导航。
- **素材与采集**：区分直接/间接/打捞/任务/购买来源，按已发现地标、场景技能与解析后的出现条件精准指路。
- **收纳包、核心晶片、商铺与权利书**：分离常规商铺与手艺/交换作坊，读取发展度折扣与实时持有/购买履历。
- **任务、佣兵团与伊拉人和之力**：贯通父子任务、商铺解锁与异刃牵绊互链。
- **异刃牵绊圆环 & 牵绊对话（Heart-to-Heart）**：优先呈现未完成条件，解析宿屋脚本与前置条件，直接定位下一步目标。
- **战斗教学回顾**：随时重温系统教学。
- **严格防剧透设计**：未手动开启自由浏览前，所有未解锁怪物、未探索地点、商铺增售行与跨图驻点均遵循游戏原生可见性门控；选中目标后可直接唤起原版快速旅行确认框，落地后自动接力 3D 导航。

---

## 三、Ontos 3D 鉴赏室、语音鉴赏室与实时试衣间（`F2`）

- **Ontos 3D 模型鉴赏室**：基于 `xc3_lib` / `xc3_model` 0.23.0 构建的自研免 `spch` 轻量化解析器（`crates/ontos`）+ 独立 Vulkan 4× MSAA 3D 视口，直接从本地 `/model/` 归档实时渲染**全量御刃者、65 位异刃、304 把武器（含双持与服装）及普通怪物**；支持 PBR/M3 角色光照与阴影、`.mot` 实时动作播放与平滑过渡、动态跟随镜头（`Confront` / `Resonance` 模式）、**微表情系统**（Morph 变形、`FC_*` 面部骨骼叠加、自然眨眼与扫视）、4 套主题（默认 Obsidian）及纯净 PNG 截图。
- **Voice Studio 语音鉴赏室**：游戏内语音试听播放器，自带实时 **RMS 口型同步** 与双语字幕。
- **实时 3D 试衣间（Fitting Room）**：直接建立在 **@Revelans**（PR [#212](https://github.com/weile10000/xc2-ns2-recomp/pull/212) 实时衣橱与 NS1→NS2 服装修复）与 **@MoFan13**（PR [#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232) 运行时 BDAT 实时武器幻化）的底座之上，并与 3D 视口共享内核，换装与武器幻化可先 3D 实时预览再一键应用，支持多角色批量应用与队伍预设恢复。原 **F1 玩法**中的默认外观入口已整合升级至 **F2 试衣间**（保留 `F1` 回退兼容）。

---

## 四、稳定性、帧率、显示与 PBR 渲染修复（11 项）

感谢 `v0.5.1` 发布后提交日志与复现报告的每一位玩家（以下对应 Issue 均欢迎在 `v0.6.0` 复测反馈）：
- **帧率控制与 CPU 占用（[#279](https://github.com/weile10000/xc2-ns2-recomp/issues/279)、[#268](https://github.com/weile10000/xc2-ns2-recomp/issues/268)）**：帧限制器粗等待段改为有界休眠降低空转占用；3.0.1 `fps_follow` 改用无锁 `frame_times_recent`。
- **AMD FSR 3 补帧卡顿（[#269](https://github.com/weile10000/xc2-ns2-recomp/issues/269)、[#276](https://github.com/weile10000/xc2-ns2-recomp/issues/276)）**：当 FSR 3 补帧安装呈现钩子时自动在当次会话抑制 AMD Anti-Lag 2，消除周期性卡顿，同时保留用户低延迟设置与单独超分行为。
- **AMD 集显大池导入缓解（[#245](https://github.com/weile10000/xc2-ns2-recomp/issues/245)、[#154](https://github.com/weile10000/xc2-ns2-recomp/issues/154)、[#274](https://github.com/weile10000/xc2-ns2-recomp/issues/274)）**：AMD 集显无镜像捕获时，对 ≥ 256 MiB 直址大池默认采用无重叠按需导入（保留较小过场池）并补充实时堆预算遥测；受影响集显硬件复测仍在进行中。
- **Win32 全屏边界对齐（[#277](https://github.com/weile10000/xc2-ns2-recomp/issues/277)）**：切全屏与启动时以 `SWP_FRAMECHANGED` 对齐 `MONITORINFO::rcMonitor`，修复 `(-8, -31)` 偏移露出任务栏。
- **野外切领队误回传送点（[#271](https://github.com/weile10000/xc2-ns2-recomp/issues/271)）**：切换队伍领队前显式写入当前操控角色坐标，防止落入回传送点逻辑。
- **PBR 画面修复（[#273](https://github.com/weile10000/xc2-ns2-recomp/issues/273)、[#270](https://github.com/weile10000/xc2-ns2-recomp/issues/270)、[#272](https://github.com/weile10000/xc2-ns2-recomp/issues/272)）**：跳过自动对焦 DoF 变体 `b05ab4239763ca67` 修复过场全屏模糊；下调暗室眼部光照下限（`0.55 → 0.14`）并放宽邻近角色遮挡体检测，修复暗室发光眼与点光源角色阴影缺失；剔除零半径/半空低亮补光、约束 `halo_rad <= eff_rad * 0.90` 并采用亮度自适应时域混合，修复体积雾闪烁、方块脉冲光与半空隐形光球。
- **通用诊断增强（[#278](https://github.com/weile10000/xc2-ns2-recomp/issues/278)、[#281](https://github.com/weile10000/xc2-ns2-recomp/issues/281)）**：新增可选精确着色器复制对照、NVIDIA 诊断检查点、如实上报 Vulkan 校验层状态，以及过场启动等待线程转储采集。

---

## 五、社区讨论区上线与功能边界说明

我们已正式开启 **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)**（含 `Announcements`、`General & Q&A`、`Ideas & Architecture`、`Mods & Cheats` 四个板块），并在 `README.md` 与 `CONTRIBUTING.md` 中明确了项目功能边界：
- **主线范围**：聚焦忠实静态重编译、稳定性、渲染/平台体验，以及不破坏原版规则与存档兼容性的非侵入式便利增强。
- **社区生态**：金手指、抽卡/掉率修改、一周目解锁二周目内容、移速/战斗倍速等玩法魔改归属社区 Mod 与 DMNT 金手指，欢迎前往 **Discussions（`Mods & Cheats`）** 自由交流；也欢迎开发者在 **Discussions（`Ideas & Architecture`）** 探讨新构思与 PR 方案！

---

## 安装与升级

- **从 `v0.5.1` 升级（推荐）**：打开启动器 → **关于 → 立即检查 → 安装更新**（或直接用 `XC2-package-dist-0.6.0.zip` 覆盖解压到原目录）。存档、`save_backups/`、Mod、`wardrobe/`、`tex_override/`、`nxrt.ini`、`scene_scan/semantic_mat.bin` 与着色器缓存均会自动保留；**从 `v0.5.1` 升级无需重新举升**。
- **从 `v0.5.0`、`v0.4.x` 或 `v0.3.x` 升级**：同样直接覆盖更新；若提示 **「完成升级」** 点击即可自动完成旧版链接同步。
- **全新安装**：将 `XC2-package-dist-0.6.0.zip` 解压到新的空文件夹，运行 `xc2-launcher.exe`，选择你自己的 3.0.1 正版镜像后点击 **「开始构建」**。

---

## 已知问题

- **世界百科资料完整性说明**：世界百科所有条目均直接实时解析自你本地的游戏内 BDAT 与归档数据，未引入外部人工整理资料，部分极冷门条件、隐藏触发或边缘条目可能存在不全面或疏漏。
- **复杂场景下的 3D 导航限制**：面对多层立体高低差、剧情机关门/升降梯或特殊地形过渡时，路径规划与导航系统可能出现绕路或失效。
- **所有可选玩法与画质增强默认关闭**：自由相机、光焰同屏、XPBD 物理、延迟 PBR 与武器幻化均保持默认关闭，可在游戏内 **F1 / F2** 随时按需开关。
- **程序化草地加载距离上限（约 60–70 米）** —— 受限于引擎原生的固定尺寸 `MpfAuto` 7,680 字节流送窗口。
- **N 卡回忆/过场花屏（[#206](https://github.com/weile10000/xc2-ns2-recomp/issues/206)）** —— 请在启动器 **设置 → 画面** 或游戏内 **F1 → 画面** 将 **过场视频硬解后端** 切换为 **CUDA / NVDEC** 后重启游戏。
- **NVIDIA 默认 `frames_in_flight = 2` / DLSS 黑线（[#74](https://github.com/weile10000/xc2-ns2-recomp/issues/74)）** —— 若 `>120 fps` 下不稳定可在 `nxrt.ini` 中设 `[gfx] frames_in_flight = 1`；若出现 DLSS 黑线请清除 NVIDIA App 的 DLSS 模型覆盖。
- **支持平台** —— 以原生 **Windows 11 x64** 为主要目标，**Windows 10 x64** 与 **Linux / SteamOS（Proton / Wine）** 为尽力支持。

---

## 致谢与法律声明

- **外观与幻化底座再次致谢（衣橱 & 武器幻化）** —— 再次诚挚感谢 **@Revelans**（PR [#212](https://github.com/weile10000/xc2-ns2-recomp/pull/212) 实时衣橱与 NS1→NS2 服装修复）与 **@MoFan13**（PR [#232](https://github.com/weile10000/xc2-ns2-recomp/pull/232) 运行时 BDAT 实时武器幻化）。两位贡献者的底层实现依然是全新 **F2 实时 3D 试衣间** 的核心引擎，原 F1 玩法中的外观入口已顺滑整合至 F2（并保留 F1 回退兼容）。
- **模型与资产格式底座（`xc3_lib` / `xc3_model`）** —— 衷心感谢 **[@ScanMountGoat](https://github.com/ScanMountGoat)** 及 **[xc3_lib](https://github.com/ScanMountGoat/xc3_lib)**（`xc3_lib` 与 `xc3_model` 0.23.0，MIT 协议）的全部贡献者。我们在其权威的二进制格式解析、LOD 导入、蒙皮/骨架数据结构、Murmur3 骨骼哈希及 XC2 材质/Alpha-mask 规则基础上，自研构建了 `crates/ontos` 免 `spch` C-FFI 加载层与独立的 Vulkan `StudioViewport` / 试衣间渲染管线。
- **社区反馈与测试** —— 衷心感谢在 `#154`、`#245`、`#268`、`#269`、`#270`、`#271`、`#272`、`#273`、`#274`、`#276`、`#277`、`#278`、`#279` 与 `#281` 中提供日志、截图与诊断包的每一位玩家和开发者。
- **上游与参考项目** —— **[nxrecomp](https://github.com/drakolordx7/nxrecomp)**、`Goldoire/fefw-recomp` *（派生副本保留于 `third_party/fefw-recomp/`）*、**Ryujinx**（MIT）、**[@capibawa](https://github.com/capibawa)**（`nxnative`）、**[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)**、**[Lichii](https://github.com/zortos293/Lichii)** 与 **[Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)**。第三方库保留各自许可证，详见 `licenses/` 与 `THIRD_PARTY_NOTICES.md`。
- **许可证** —— **GPL-3.0-or-later**。本项目不授予任何任天堂游戏代码或资源的权利。
- **法律声明** —— 本项目为独立的非商业同人技术项目，与任天堂或 MONOLITH SOFT 无任何关联、赞助或背书关系。*Xenoblade Chronicles*、*Xenoblade Chronicles 2*、*Nintendo Switch* 与 *Nintendo Switch 2* 为任天堂商标。
