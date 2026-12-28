<div align="center">

# 异度之刃 2 · Nintendo Switch 2 Edition

**Windows / Linux x86-64 提前（静态）重编译 · 原生 Vulkan 渲染**

[![最新版本](https://img.shields.io/github/v/release/weile10000/xc2-ns2-recomp?display_name=tag&style=flat-square&color=2b7fff)](https://github.com/weile10000/xc2-ns2-recomp/releases/latest)
[![开源协议: GPL-3.0-or-later](https://img.shields.io/badge/License-GPL--3.0--or--later-blue.svg?style=flat-square)](LICENSE)
[![运行平台: Windows x64](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D6?style=flat-square)](#从源码构建)
[![运行平台: Linux x64](https://img.shields.io/badge/Platform-Linux%20x64-FCC624?style=flat-square&logo=linux&logoColor=black)](#在-linux-上从源码构建)
[![图形接口: Vulkan 1.3](https://img.shields.io/badge/Graphics-Vulkan%201.3-AC162C?style=flat-square)](docs/COMPATIBILITY.md)

[English](README.md) · [Deutsch](README.de.md) · **中文** · [发布页面 (Releases)](https://github.com/weile10000/xc2-ns2-recomp/releases) · [社区讨论 (Discussions)](https://github.com/weile10000/xc2-ns2-recomp/discussions) · [更新日志](CHANGELOG.md) · [兼容性说明](docs/COMPATIBILITY.md) · [模组指南](docs/MODS.md#中文) · [材质创作指南](docs/PBR_AUTHORING_GUIDE.md#中文) · [语音字幕](docs/VOICE-SUBTITLES.md#中文) · [问题反馈 (Issues)](https://github.com/weile10000/xc2-ns2-recomp/issues)

</div>

---

将《异度之刃 2 – Nintendo Switch 2 Edition》的 **Switch 2 主程序**做提前（静态）重编译，在 Windows x86-64 与 Linux x86-64（无需 Wine / Proton）上通过原生 Vulkan 直接运行。**非模拟器实现：** 游戏原始的 ARM64 NSO 模块会被举升为 C++、本地原生编译，并与轻量化 Switch 系统及 NVN/NVN2 运行时层链接运行。

> [!IMPORTANT]
> **本仓库不包含任何游戏本体代码、美术资源或解密密钥，也不包含任何解密逻辑。**
> 发行包仅分发开源启动器、通用运行时（`xc2_rt.dll` / `libxc2_rt.so`）与构建工具链；任何包含举升后游戏代码的可执行程序（`xc2_boot.exe` / `xc2_boot`）与着色器缓存（`.spv`）从不随包分发，必须由你在自己电脑上使用合法持有的游戏副本现场构建。`.nup` 是未加密 dump 的明文容器，启动器只做解包读取，不参与任何解密。
> **本项目唯一官方发布渠道为本仓库 [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases)。** 任何第三方视频、群聊或网盘附带的游戏本体资源与整合包均与本项目无任何关联。
> **⚠️ 安全警告：** 本项目维护者**绝不会**在 Issue 评论区让你运行 `irm | iex`、`powershell -enc`、`mshta` 等所谓「清缓存修复」的远程下载执行命令。请仅信任带有 **Owner / Collaborator** 徽章的回复，遇到可疑命令切勿运行并请立即举报。

## 目标程序信息

| 项目 | 说明 |
|---|---|
| **Title / Application ID** | `0100E95004038000`（Update `1114112`） |
| **重编译程序目标** | **Program 1**（`0400E95004038001`）· SDK 21.4.4 ("Ounce") · NVN2 231.39 · 零售版 **3.0.1** |
| **附加内容（DLC）** | `0100E95004039001` … `0100E95004039063`（从同份 dump 自动识别，号段非连续） |
| **验证硬件与已知限制** | 主要在 **AMD RDNA 2**（RX 6800 XT · 1440p/4K：常规 59–60 fps、大型平原 43–52 fps）完成验证；**NVIDIA / Intel** 覆盖有限且存在已知问题（如 N 卡 [#32](https://github.com/weile10000/xc2-ns2-recomp/issues/32)、[#39](https://github.com/weile10000/xc2-ns2-recomp/issues/39)、[#25](https://github.com/weile10000/xc2-ns2-recomp/issues/25)）。详见 [COMPATIBILITY.md](docs/COMPATIBILITY.md)、[BENCHMARK-301.md](docs/reports/BENCHMARK-301.md) 与 [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) |

### 实机运行截图（AMD RX 6800 XT · Vulkan 1.4 · 零售版 3.0.1）

| 标题画面（`1920×1080` 预览图，源自 `2560×1440` 60 Hz 运行日志 · 含 `TitleLogoSwap` 归档 MOD · 无屏显帧率） | 古拉原野实机画面（`1280×720` 预览图 · 通关存档 · 零售版 `3.0.1` · 无屏显帧率） |
|---|---|
| ![标题画面](docs/images/title-301-1440p.jpg) | ![古拉原野实机画面](docs/images/gormott-field-301.jpg) |

---

## 核心特性

| 子系统 | 实现能力 |
|---|---|
| **静态重编译与链接** | 通过 `nxrecomp` 举升全套 7 个 Switch 2 NSO 模块（`main`、`sdk`、`subsdk0..3`、`rtld`），并用自带 Zig/Clang 或 MSVC/clang-cl 链接为原生程序 |
| **图形渲染与超分** | NVN / NVN2 → Vulkan 1.3 重放；Maxwell / Ampere 着色器离线转译为 SPIR-V；内建 **TAAU**，原生 30–240 FPS 与实时分辨率/超宽屏缩放，启动器内置 **AMD FSR 3/4** 与 **NVIDIA DLSS** 官方直链下载（Windows；Linux 版内建 **FSR 3.1**），支持延迟渲染 **PBR 光照**、3D 体积雾与 Hi-Z SSGI |
| **4K 影片与过场** | FFmpeg Vulkan Video / D3D11VA / NVDEC 硬件解码 4K AV1 影片（Linux 为 Vulkan Video / NVDEC；`dav1d` 软解兜底），叠加实时过场可无缝交还场景 |
| **音频** | 软件 Opus 解码 + `nn::audio` 路由至 Windows XAudio2（立体声 + 可选 5.1 环绕声；Linux 使用 SDL3 音频） |
| **多语言支持** | 启动器直接切换零售 3.0.1 自带的全部 11 种文本语言（含简繁中文、日、英、法、德、意、西、韩等）；支持日/英双语语音 |
| **操作、镜头与交互** | 键鼠与手柄自定义重映射；游戏内按 **F1** 呼出设置浮层（菜单支持中、英、德文）、按 **F2** 呼出 **Conduit 全景枢纽**（中、英、德文；多槽位存档与本篇/伊拉热切换、全 10 标签双语世界百科与原生快速旅行导航、Ontos 3D 模型与语音鉴赏室、实时 3D 试衣间）；支持 **6DoF 自由镜头与隐藏 HUD**、3D 导航、语音字幕；启动器负责前置配置与一键诊断打包 |
| **Linux** | 原生 ELF 构建（无需 Wine / Proton）：自包含 AppImage（内置 Zig、Python 与着色器翻译器）、自动添加应用菜单入口、`XC2_PLAY=1` 可跳过启动器直接游玩 |
| **MOD、金手指与衣橱** | MO2 风格启动器模组管理（拖拽导入、RomFS/`bf2.ard` 运行时覆写、`.ips`/`.pchtxt` 代码补丁、Atmosphère DMNT 金手指虚拟机）、实时 **衣橱换装（Wardrobe）** 与 **武器幻化**（自动修复 Switch 1 `.wismt` 着色器）以及高清材质包（详见 [docs/MODS.md](docs/MODS.md#中文)、[docs/TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md)） |

---

## 项目定位与功能边界

为保证代码库长期可维护并尊重原作设计，本项目在主线功能与社区 Mod/金手指之间划定明确边界：

1. **核心使命（主线必做）**：忠实静态重编译、稳定性、性能优化与 PC 原生平台/图形体验（Vulkan 重放、PBR/体积雾、超分、高帧率、超宽屏、音频、输入与诊断工具）。
2. **审慎 QoL（游戏内现代化增强）**：**不篡改原版核心规则、进度解锁条件、抽卡/掉率数值或逻辑时间步进**的体验补强（如只读信息浮层、拍照模式、纯视觉衣橱/幻化、多槽位存档管理等）；关闭后存档与游戏状态仍保持 100% 原版兼容。
3. **金手指与玩法魔改（不纳入主线内置）**：内置修改器、修改抽卡/掉落概率、一周目强开二周目（NG+）限定内容、移速或战斗倍速（与过场、定时器和状态机强耦合）等需求均归属 **社区 Mod 或 DMNT 金手指**（参见 [docs/MODS.md](docs/MODS.md#中文)），欢迎前往 **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)** 的 `Mods & Cheats` 板块自由交流。开启第三方 Mod/金手指后出现的崩溃或存档异常不在官方 Issue 受理范围内。

---

## 与上游的差异

本仓库是 [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp) 的分支，并持续合并上游 `main`（含 v0.6.0）。分支额外提供：

| 方面 | 差异 |
|---|---|
| **Linux 移植** | 原生 Linux x86-64 运行时（`libxc2_rt.so`）与游戏构建：Windows API 的 POSIX 兼容层、SDL3 音频与输入、原生 Set up（`tools/setup/xc2_setup_linux.py`）及依赖安装脚本（`tools/setup/install-deps-linux.sh`） |
| **AppImage** | 自包含启动器（内置 Zig、Python、着色器翻译器），从本仓库的发行版自更新，自动添加应用菜单入口；由 `tools/release/build-appimage.sh` 构建 |
| **发布** | 推送 `v*` 标签即在 CI 中构建 AppImage 与 Windows 包并发布（`.github/workflows/release.yml`）；两个启动器都从**本**仓库检查更新 |
| **启动器** | 德语与法语翻译、深色主题、可选 Discord Rich Presence、显示 dump 中检测到的追加内容（DLC）名称、运行时变化时重新要求 Set up |
| **Linux 图形与媒体** | 内建 **FSR 3.1**、通过 Vulkan Video / NVDEC 硬件解码 4K AV1、HDR 检测 |
| **游戏界面** | 德语 F1 菜单与 Graphics Tuner、Linux 下的中文菜单字体、过场动画与 NPC 对话气泡期间隐藏导航标记 |
| **Amiibo** | 将 `amiibo/` 文件夹中的 `.bin` 作为扫描的标签使用（`[amiibo] bin`、`dir`、`pick`） |
| **构建** | 在 Linux 上用 clang-cl 与 xwin 交叉构建 Windows 版（实验性，见 [docs/BUILD.md](docs/BUILD.md) 第 8 节） |

其余部分（提升器、渲染器、Windows 包结构）均来自上游。对两边都适用的修复会回馈上游。

---

## 快速开始（发行版便携包）

请选择你的平台：[Windows 11](#windows-11-x64--发行版便携包) 或 [Linux](#linuxx86-64实验性-appimage)。两种发行包均为自包含环境，无需另外安装依赖。

### Windows 11 x64 — 发行版便携包

**无需预先安装 MSVC、Python、.NET 或 Zig**。

1. **下载并解压**：从 [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases/latest) 下载最新版发行包，解压到一个**干净的独立文件夹**。
2. **首次初始化（Set up）**：运行 `xc2-launcher.exe`，选择你自己合法提取的 3.0.1 游戏副本（`.nup` 整包，或已解包的 `exefs/` + `romfs/` 目录），点击 **Set up**。工具会自动完成文件挂载、C++ 代码举升与原生编译、全量着色器 SPIR-V 翻译以及首帧无头预热。
3. **开始游玩（Play）**：初始化完成后点击 **Play**。更换显卡驱动后的首次启动会短暂编译一次 GPU 管线，随后即可进入标题画面。

### Linux（x86-64，实验性）— AppImage

无需 Wine 或 Proton：游戏作为原生 Linux 程序运行，AppImage 自带全部所需组件（编译器、Python、着色器翻译器、预编译运行时）。

1. **下载** [本 Fork 的 Releases](https://github.com/Bikilo2/xc2-ns2-recomp-linux/releases) 中的 `XC2-launcher-<版本>-linux-x86_64.AppImage`，执行 `chmod +x` 后运行。需要 64 位桌面系统，**glibc 2.36 及以上**（Debian 12+、Ubuntu 24.04+、Fedora 38+）并安装 **FUSE 2**；没有 FUSE 时用 `./XC2-launcher-*.AppImage --appimage-extract-and-run` 启动。若提示缺少 `libGLESv2.so.2`，请安装发行版的 OpenGL ES 库（Debian / Ubuntu 为 `libgles2`）。启动时会自动在应用程序菜单中添加入口（设置 `XC2_NO_DESKTOP_ENTRY=1` 可关闭）。
2. **Set up**：选择你自己的 3.0.1 游戏副本并点击 **Set up**。游戏会在你的机器上举升并编译，输出到 `~/.local/share/xc2-ns2-recomp/play`（首次约 4–5 分钟；AppImage 内不含任何游戏数据）。
3. **Play**：初始化完成后启动器直接打开 **Play** 页。`XC2_PLAY=1 ./XC2-launcher-*.AppImage` 可直接启动游戏（适合 Steam 启动选项，加 `XC2_SAFE_MODE=1` 可跳过模组）。

启动器与游戏内 F1 菜单支持中文、英文和德文；启动器另有法文。从源码构建请见 [docs/BUILD.md](docs/BUILD.md) 第 7、7.2 节（`tools/setup/install-deps-linux.sh` 可在 Fedora 与 Debian / Ubuntu 上安装依赖包）。

<details>
<summary><strong>自备清单、存档位置、游戏内快捷键与反馈报告方法（点击展开）</strong></summary>

| 需要准备 | 说明 |
|---|---|
| **3.0.1 游戏副本**（`.nup` 或 `exefs/` + `romfs/`） | 在启动器 **Set up** 指定；符合 `<id>/romfs` 或 `<id>/0/romfs` 结构的 DLC 会自动挂载 |
| **超分厂商 DLL** *(可选，Windows)* | 内建 TAAU 开箱即用，Linux 另内建 FSR 3.1；如需在 Windows 上使用 FSR 3/4 或 DLSS，可在 **启动器 → 设置 → 超分** 勾选许可后一键从 NVIDIA / AMD 官方渠道下载至 `upscalers/` |
| **存档与配置位置** | 均保存在启动器同级的 `save/`、`nxrt.ini`（运行时配置）与 `controls.ini`（游戏内 F1 设置与键位）中；Linux 下位于 play 目录（AppImage 为 `~/.local/share/xc2-ns2-recomp/play`） |

* **游戏内快捷键**：`F1` —— 打开设置浮层 · `F10` —— 帧率监控 · `F11` / `Alt+Enter` —— 切换全屏
* **Discord Rich Presence**（默认关闭）：在启动器的「设置 → 启动器 → Discord 应用 ID」中填入你自己的 Discord 应用 ID 即可开启（保存为 `launcher.json` 中的 `discord_app_id`；也可使用环境变量 `XC2_DISCORD_APP_ID`）。开启后，游戏运行期间启动器会在 Discord 中显示「Xenoblade Chronicles 2」与已游玩时间（Windows 与 Linux；不发送其他任何信息，未运行 Discord 时无任何动作）。启动器不内置任何应用 ID。
* **反馈问题**：请先确认使用的是 [最新发行版](https://github.com/weile10000/xc2-ns2-recomp/releases/latest)，然后通过 **启动器 → Play → 录一份报告**（或 **About → 录一份报告**）复现后关闭窗口，把生成的 `work\reports\report-<时间戳>.zip`（Linux 为 `work/reports/`）附到 [GitHub Issues](https://github.com/weile10000/xc2-ns2-recomp/issues)（内含日志、配置与显卡参数，不含任何游戏文件）。

</details>

---

## 工作原理

```
ExeFS (NSO) ──nxrecomp 举升──▶ C++ ──Zig / clang-cl──▶ 模块静态库 ──┐
                                                                      ├──▶ xc2_boot(.exe) + xc2_rt.dll / libxc2_rt.so
运行时层（fefw-recomp：NVN/NVN2、hid、fs、audio、kernel、F1 菜单）─────┘
        │
        └──▶ Vulkan 1.3 重放 ──▶ SPIR-V 缓存（离线 harness + Ryujinx 翻译器）
```

通用 Switch 系统服务与 NVN 重放层位于 `third_party/fefw-recomp/`；所有与《异度之刃 2（3.0.1）》强绑定的部分（举升点表、启动胶水、音频/Opus 垫片、影片接管、启动器与着色器/MOD 工具）均在本仓库维护。

## 从源码构建

环境要求：**原生 Windows 11 x64**（主要测试与官方支持目标；Windows 10 x64 仅提供尽力适配，暂不保证完整回归测试，欢迎社区 PR 或 Fork）、**支持 Vulkan 1.3 的显卡**、**16 GB+ 内存**、**约 60 GB 可用磁盘空间**，以及全套构建工具链（VS Build Tools、LLVM/`clang-cl`、CMake + Ninja、.NET 10 SDK、Vulkan SDK、Python 3.12+、PowerShell 7）。完整步骤请查阅 [docs/BUILD.md](docs/BUILD.md) 与 [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md)。原生 Linux 构建见[下文](#在-linux-上从源码构建)。

```powershell
# 先将 3.0.1 的 ExeFS 模块放入 xc2\game\xc2ns301\
.\tools\build\build.ps1 -Exefs xc2\game\xc2ns301 -Run:$false -LiftOnly `
    -Modules 'main,sdk,subsdk0,subsdk1,subsdk2,subsdk3,rtld' `
    -LiftDir xc2\build\301\lift -ObjDir xc2\build\301\obj -LibDir xc2\build\301\lib
.\tools\build\build-release.ps1      # xc2_rt.dll + the Zig-linked xc2_boot.exe -> xc2\build\release
```

### 在 Linux 上从源码构建

环境要求：**Linux x86-64**（已在 Fedora、Debian、Ubuntu 上测试；需要带 **Vulkan 1.3** 驱动的桌面环境）、**16 GB+ 内存**、**约 30 GB 可用磁盘空间**，以及 clang、CMake、Ninja、Python 3.12、.NET 10 SDK 和 SDL3 / 媒体库的开发包。下面的脚本会安装缺失的依赖（使用 `sudo` 前会询问）；详情见 [docs/BUILD.md](docs/BUILD.md) 第 7、7.2 节。

```bash
tools/setup/install-deps-linux.sh                      # --check 仅列出缺失项，--launcher 额外安装启动器所需的包
# 举升你的 dump、用 clang + CMake 构建原生 xc2_boot、翻译着色器、写入 nxrt.ini 与 launch.env
python3 tools/setup/xc2_setup_linux.py --repo . --install ~/xc2-run --dump <包含 exefs/ 与 romfs/ 的文件夹>
cd ~/xc2-run && set -a && . ./launch.env && set +a && NXRT_INI=$PWD/nxrt.ini ./xc2_boot --exefs exefs --link host --gfx window --log boot.log
tools/release/build-appimage.sh --container            # 自包含 AppImage（需要 podman）；不加 --container 则为本机构建
```

启动器（`launcher/`，Tauri）可在窗口中完成同样的 Set up 与 Play：使用 `npm ci && cargo tauri build` 构建（BUILD.md 第 7.1 节）。

---

## 仓库目录结构

| 路径 | 说明 |
|---|---|
| [`xc2/`](xc2/README.md) | 游戏专属实现：举升位点表（`sites/`）、启动胶水（`src/`）、模块配置（`recomp/`）、分离式 DLL 构建（`release/`）、冒烟测试（`tests/`） |
| [`launcher/`](launcher/README.md) | Windows / Linux Tauri + JS 启动器（`.nup` 解包、Set up 调度、可视化配置、官方 DLSS/FSR 下载与报告录制） |
| [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md) | Switch OS 与 NVN → Vulkan 运行时分支（全部改动记录于 `MODIFICATIONS.md`） |
| [`tools/`](tools/README.md) | 构建、运行、安装与分析脚本（`setup/`、`shader/`、`build/`、`run/`、`analysis/`、`ci/`、`mods/`） |
| [`config/`](config/) | 配置键名 Schema（`keys.tsv`）、安装 ini 模板（`nxrt.ini.in`）与开发运行配置 |
| [`docs/`](docs/) | 公开文档、架构说明、分析报告与各版本历史发布公告 |
| [`licenses/`](licenses/) 与 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | 随包分发组件的第三方开源许可文本 |
| [`.github/`](.github/) | CI 检查工作流（`tools/ci/*.py`）与 Issue 模板 |

## 文档导航

| 分类 | 文档列表 |
|---|---|
| **使用与排查** | [QUICKSTART.md](docs/QUICKSTART.md) · [COMPATIBILITY.md](docs/COMPATIBILITY.md) · [TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) · [SETTINGS.md](docs/SETTINGS.md) |
| **构建与架构** | [BUILD.md](docs/BUILD.md) · [ENVIRONMENT.md](docs/ENVIRONMENT.md) · [ARCHITECTURE.md](docs/ARCHITECTURE.md) · [MEDIA.md](docs/MEDIA.md) · [MODS.md](docs/MODS.md#中文) · [TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md) · [PBR_AUTHORING_GUIDE.md](docs/PBR_AUTHORING_GUIDE.md#中文) · [VOICE-SUBTITLES.md](docs/VOICE-SUBTITLES.md#中文) |
| **规范与社区** | [INVARIANTS.md](docs/INVARIANTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) · [CHANGELOG.md](CHANGELOG.md) · [STATUS.md](STATUS.md) · [SECURITY.md](SECURITY.md) · [Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions) |

---

## 致谢与法律声明

* **[nxrecomp](https://github.com/drakolordx7/nxrecomp)** —— 静态 ARM64 → C++ 重编译器
* `Goldoire/fefw-recomp` *（原 GitHub 仓库已下架 / 404）* —— Switch 基础运行时、NVN/NVN2 Vulkan 重放与着色器管线底座（完整独立分支留存于 [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md)）
* **Ryujinx**（MIT）—— `spirv_harness` 背后的 Maxwell 着色器翻译器
* **[@capibawa](https://github.com/capibawa)** —— [`nxnative`（`xc2-ns2-profile` 分支）](https://github.com/capibawa/nxnative/tree/xc2-ns2-profile) 的启动参数与宿主媒体方案参考
* **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)** 与 **[Lichii](https://github.com/zortos293/Lichii)** —— 相关地址与结构参考
* **社区贡献者** —— 每位 PR 贡献者均会在对应版本的 [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) 中署名致谢
* **依赖与 AI 辅助研发** —— SDL3、Vulkan-Headers、VMA、dav1d、FFmpeg、Dear ImGui 等第三方库见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。项目架构设计、实机测试与代码审查合入均由人类维护者主导把关，AI 协作如下：
  * 开发过程与 **DeepSeek** 结对协作（[deepseek.md](deepseek.md)）
  * **Gemini 4**（[gemini.md](gemini.md)）—— 自 v0.2.1 版本起辅助项目维护
  * **GPT**（[gpt.md](gpt.md)）—— 自 v0.4.0 起参与项目。维护者称 GPT 为“项目的真正大脑和最高审计师”。

**开源许可：** 本项目自有代码采用 **GPL-3.0-or-later**（[LICENSE](LICENSE)）；第三方组件保留其各自许可。**此处任何许可均不授予任天堂游戏代码或资源的任何权利；由玩家自行构建产出的举升二进制文件不属于本仓库分发内容，权利仍归原权利方所有。**

**法律声明：** 本项目为独立、非商业性的技术爱好者项目，与任天堂或 MONOLITH SOFT 没有任何关联，亦未获得其赞助或认可。*Xenoblade Chronicles*、*Xenoblade Chronicles 2*、*Nintendo Switch* 与 *Nintendo Switch 2* 均为任天堂公司的注册商标。
