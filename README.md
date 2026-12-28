<div align="center">

# Xenoblade Chronicles 2 · Nintendo Switch 2 Edition

**Ahead-of-Time (Static) Recompilation for Windows & Linux x86-64 · Native Vulkan Renderer**

[![Latest Release](https://img.shields.io/github/v/release/weile10000/xc2-ns2-recomp?display_name=tag&style=flat-square&color=2b7fff)](https://github.com/weile10000/xc2-ns2-recomp/releases/latest)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/License-GPL--3.0--or--later-blue.svg?style=flat-square)](LICENSE)
[![Platform: Windows 11 x64](https://img.shields.io/badge/Platform-Windows%2011%20x64-0078D6?style=flat-square)](#build-from-source)
[![Platform: Linux x64](https://img.shields.io/badge/Platform-Linux%20x64-FCC624?style=flat-square&logo=linux&logoColor=black)](#build-from-source-on-linux)
[![Graphics: Vulkan 1.3](https://img.shields.io/badge/Graphics-Vulkan%201.3-AC162C?style=flat-square)](docs/COMPATIBILITY.md)

**English** · [Deutsch](README.de.md) · [中文](README.zh.md) · [Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) · [Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions) · [Changelog](CHANGELOG.md) · [Compatibility](docs/COMPATIBILITY.md) · [Mods](docs/MODS.md) · [Texture Authoring](docs/PBR_AUTHORING_GUIDE.md) · [Voice Subtitles](docs/VOICE-SUBTITLES.md) · [Issues](https://github.com/weile10000/xc2-ns2-recomp/issues)

</div>

---

An ahead-of-time ("static") recompilation of the **Nintendo Switch 2 program of *Xenoblade Chronicles 2 – Nintendo Switch 2 Edition*** running natively on Windows x86-64 and Linux x86-64 (no Wine or Proton) via Vulkan. **No emulator:** the game's original ARM64 NSO modules are lifted to C++, compiled natively, and linked against a lightweight Switch OS & NVN/NVN2 runtime layer.

> [!IMPORTANT]
> **This repository contains no game code, game assets, or cryptographic keys, and nothing here decrypts anything.**
> Release packages ship only the open-source launcher, generic runtime (`xc2_rt.dll` / `libxc2_rt.so`), and build toolchain. Game-derived builds (`xc2_boot.exe` / `xc2_boot`, lifted game code) and translated shader caches (`.spv`) are never distributed — they are built locally on your own PC from your own legally acquired copy of the game. A `.nup` is a plaintext container for an unencrypted dump; the launcher reads it as-is.
> **Official releases are published exclusively on this repository's [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases).** Any third-party videos, file-sharing links, or repacks bundling game files are completely unaffiliated with this project.
> **⚠️ Security Warning:** Maintainers will **never** ask you in Issue comments to run `irm | iex`, `powershell -enc`, `mshta`, or any remote "cache-clear / quick-fix" command. Only trust replies with the **Owner** or **Collaborator** badge, and report any suspicious commands immediately.

## Target Program

| Field | Detail |
|---|---|
| **Title / Application ID** | `0100E95004038000` (update `1114112`) |
| **Recompiled Program** | **Program 1** (`0400E95004038001`) · SDK 21.4.4 ("Ounce") · NVN2 231.39 · Retail **3.0.1** |
| **Add-on Content (DLC)** | `0100E95004039001` … `0100E95004039063` (auto-discovered from your dump, non-contiguous IDs) |
| **Verified Hardware & Known Issues** | Primarily verified on **AMD RDNA 2** (RX 6800 XT · 1440p/4K: 59–60 fps typical, 43–52 fps open plains); **NVIDIA / Intel** have limited coverage and open GPU/startup issues (e.g. [#32](https://github.com/weile10000/xc2-ns2-recomp/issues/32), [#39](https://github.com/weile10000/xc2-ns2-recomp/issues/39), [#25](https://github.com/weile10000/xc2-ns2-recomp/issues/25)). See [COMPATIBILITY.md](docs/COMPATIBILITY.md), [BENCHMARK-301.md](docs/reports/BENCHMARK-301.md), and [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) |

### Screenshots (AMD RX 6800 XT · Vulkan 1.4 · Retail 3.0.1)

| Title Screen (`1920×1080` preview from `2560×1440` 60 Hz log · `TitleLogoSwap` test mod · no OSD overlay) | Gormott Field (`1280×720` preview · Clear Save · Retail `3.0.1` · no OSD overlay) |
|---|---|
| ![Title Screen](docs/images/title-301-1440p.jpg) | ![Gormott Field](docs/images/gormott-field-301.jpg) |

---

## Core Capabilities

| Subsystem | Implementation |
|---|---|
| **Recompilation & Link** | `nxrecomp` lifts all 7 Switch 2 NSO modules (`main`, `sdk`, `subsdk0..3`, `rtld`) to C++ and links natively with bundled Zig/Clang or MSVC/clang-cl |
| **Graphics & Upscaling** | NVN / NVN2 → Vulkan 1.3 replay; Maxwell & Ampere SASS translated offline to SPIR-V; built-in **TAAU**, native 30–240 FPS & live resolution/ultrawide scaling, optional official downloaders for **AMD FSR 3/4** and **NVIDIA DLSS** (Windows; on Linux **FSR 3.1** is built in), plus deferred **PBR lighting**, 3D froxel volumetrics, and Hi-Z SSGI |
| **Movies & Cutscenes** | 4K AV1 (`3840×2160`) hardware decoding via FFmpeg Vulkan Video / D3D11VA / NVDEC (Vulkan Video / NVDEC on Linux) with `dav1d` software fallback and live cutscene hand-back |
| **Audio** | Software Opus + `nn::audio` routed to Windows XAudio2 (stereo + opt-in 5.1 surround; SDL3 audio on Linux) |
| **Languages** | All 11 retail text languages selectable in the launcher (`zh-Hans`, `zh-Hant`, `ja`, `en-GB`, `fr`, `de`, `it`, `es`, `ko`, etc.); Japanese & English voices |
| **Input, Camera & UI** | Keyboard/mouse and gamepad remapping; live **F1** settings overlay and **F2 Conduit Hub** (multi-slot save manager with Base↔Torna hot-load, 10-tab bilingual World Codex with native Skip Travel routing, Ontos 3D Model & Voice Studio, live 3D Fitting Room; F1 menu and F2 Hub in Chinese, English and German); **6DoF Free Camera & Hide HUD**, 3D navigation, voice subtitles; launcher handles setup and one-click diagnostic reports |
| **Linux** | Native ELF build (no Wine/Proton): self-contained AppImage with bundled Zig, Python and shader translator, desktop menu entry, `XC2_PLAY=1` to skip the launcher |
| **Mods, Cheats & Wardrobe** | MO2-style launcher Mod Manager with drag-and-drop intake, RomFS/`bf2.ard` runtime overrides, `.ips`/`.pchtxt` code patches, Atmosphère DMNT Cheats VM, live **Wardrobe** & **Weapon Transmog** (with automatic Switch 1 `.wismt` shader repair), and custom Texture Packs (see [docs/MODS.md](docs/MODS.md), [docs/TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md)) |

---

## Project Scope & Non-Goals

To keep the codebase maintainable and faithful to the original game, we draw a clear boundary between mainline features and community mods/cheats:

1. **Mainline Core (In Scope):** Faithful static recompilation, stability, performance, and native PC platform/graphics features (Vulkan replay, PBR/volumetrics, upscaling, high refresh rate, ultrawide, audio, input, and diagnostics).
2. **Non-Invasive QoL (Carefully Considered):** Enhancements that improve accessibility or platform convenience **without altering stock gameplay rules, progression locks, drop/gacha math, or logic time-step** — e.g. read-only overlays, photo mode, visual-only Wardrobe/Transmog, or multi-slot save management. Disabling them leaves saves 100% stock-compatible.
3. **Gameplay Cheats & Balance Tweaks (Out of Scope for Mainline):** Built-in trainers, gacha/drop rate edits, unlocking NG+ content in a fresh playthrough, or walking/battle speedhacks (which couple deeply with cutscenes, timers, and state machines). These belong in **community mods or DMNT cheats** ([docs/MODS.md](docs/MODS.md)) and can be shared in **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)** (`Mods & Cheats`). Issues occurring with third-party mods or cheats enabled are not accepted as official bug reports.

---

## Differences to upstream

This repository is a fork of [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp) and is kept in step with it (upstream `main` is merged in, including its v0.6.0). What the fork adds:

| Area | What is different |
|---|---|
| **Linux port** | Native Linux x86-64 build of the runtime (`libxc2_rt.so`) and the game: POSIX layer for the Windows API surface, SDL3 audio and input, native Set up (`tools/setup/xc2_setup_linux.py`) and a dependency installer (`tools/setup/install-deps-linux.sh`) |
| **AppImage** | Self-contained launcher with bundled Zig, Python and shader translator; self-updates from this repository's releases; desktop menu entry. Built by `tools/release/build-appimage.sh` |
| **Releases** | Pushing a `v*` tag builds the AppImage and the Windows package in CI and publishes both (`.github/workflows/release.yml`). Both launchers check **this** repository for updates |
| **Launcher** | German and French translation, dark theme, optional Discord Rich Presence, names of the add-ons (DLC) found in your dump, Set up is asked for again when the launcher carries a different runtime |
| **Linux graphics & media** | **FSR 3.1** built in, 4K AV1 hardware decoding through Vulkan Video / NVDEC, HDR detection |
| **Game UI** | German F1 menu, F2 Hub and Graphics Tuner, sound for the F2 Voice Studio on Linux, Chinese menu font on Linux, navigation markers hidden in cutscenes and while an NPC speech bubble is shown |
| **Amiibo** | `.bin` dumps from an `amiibo/` folder are presented as scanned tags (`[amiibo] bin`, `dir`, `pick`) |
| **Build** | Experimental Windows cross-build from Linux with clang-cl and xwin ([docs/BUILD.md](docs/BUILD.md), section 8) |

Everything else (the lifter, the renderer, the Windows package layout) is upstream's. Fixes that apply to both are meant to go back upstream.

---

## Quick Start (Release Package)

Pick your platform: [Windows 11](#windows-11-x64--release-package) or [Linux](#linux-x86-64-experimental--appimage). Both packages are self-contained — nothing else to install.

### Windows 11 x64 — Release Package

No Visual Studio, Python, .NET, or Zig installation is required.

1. **Download & Extract** the latest release archive from [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases/latest) into a clean folder.
2. **Set up** — Run `xc2-launcher.exe`, select your own 3.0.1 dump (a `.nup` package or an extracted directory holding `exefs/` and `romfs/`), and click **Set up**. The launcher unpacks/links your dump, lifts and compiles `xc2_boot.exe`, translates all game shaders to SPIR-V, and runs a short headless prefill pass.
3. **Play** — Click **Play**. On the very first boot per GPU driver, Vulkan compiles its pipeline cache briefly before entering the title screen.

### Linux (x86-64, experimental) — AppImage

No Wine or Proton: the game runs as a native Linux program, and the AppImage carries everything it needs (compiler, Python, shader translator, prebuilt runtime).

1. **Download** `XC2-launcher-<version>-linux-x86_64.AppImage` from the [releases of this fork](https://github.com/Bikilo2/xc2-ns2-recomp-linux/releases), then `chmod +x` it and run it. Needs a 64-bit desktop with **glibc 2.36 or newer** (Debian 12+, Ubuntu 24.04+, Fedora 38+) and **FUSE 2**; without FUSE start it as `./XC2-launcher-*.AppImage --appimage-extract-and-run`. If it stops with a message about `libGLESv2.so.2`, install your distribution's OpenGL ES library (`libgles2` on Debian and Ubuntu). On start it adds itself to your application menu (`XC2_NO_DESKTOP_ENTRY=1` turns that off).
2. **Set up** — choose your own 3.0.1 dump and click **Set up**. Your game is lifted and compiled on your machine into `~/.local/share/xc2-ns2-recomp/play` (about 4–5 minutes on the first run; no game data is in the AppImage).
3. **Play** — the launcher opens on **Play** once setup is done. `XC2_PLAY=1 ./XC2-launcher-*.AppImage` starts the game directly (handy for Steam launch options; add `XC2_SAFE_MODE=1` to skip mods).

The launcher and the in-game F1 and F2 menus come in Chinese, English and German; the launcher also in French. Building from a checkout instead: [docs/BUILD.md](docs/BUILD.md), sections 7 and 7.2 (`tools/setup/install-deps-linux.sh` installs the packages on Fedora and Debian / Ubuntu).

<details>
<summary><strong>What you must supply, save locations, in-game hotkeys &amp; bug reports</strong></summary>

| What | Where / Notes |
|---|---|
| **3.0.1 Game Dump** (`.nup` or `exefs/` + `romfs/`) | Selected in Launcher → **Set up** (add-on content under `<id>/romfs` or `<id>/0/romfs` is picked up automatically) |
| **Upscaler DLLs** *(optional, Windows)* | TAAU works out of the box, on Linux FSR 3.1 as well; for FSR 3/4 or DLSS on Windows, use **Launcher → Settings → Upscaler** to fetch official NVIDIA Streamline / AMD FidelityFX packages into `upscalers/` |
| **Saves & Config** | Saved next to the launcher in `save/`, `nxrt.ini` (runtime), and `controls.ini` (in-game F1 overlay settings); on Linux inside the play folder, `~/.local/share/xc2-ns2-recomp/play` for the AppImage |

* **In-game hotkeys**: `F1` — Settings overlay · `F10` — FPS counter · `F11` / `Alt+Enter` — Fullscreen toggle
* **Discord Rich Presence** *(off by default)*: to switch it on, enter the id of a Discord application of your own under Settings → Launcher → Discord application ID (stored as `discord_app_id` in `launcher.json`; the environment variable `XC2_DISCORD_APP_ID` works too). While the game runs, the launcher then shows "Xenoblade Chronicles 2" and the elapsed time in Discord (Windows and Linux; nothing else is sent, and nothing happens when Discord is not running). No application id is built in.
* **Reporting a bug**: Always check you are on the [latest release](https://github.com/weile10000/xc2-ns2-recomp/releases/latest) first, then use **Launcher → Play → Record a report** (or **About → Record a report**) to capture `work\reports\report-<stamp>.zip` (`work/reports/` on Linux; contains logs, settings, and GPU capabilities — no game data) and attach it to a [GitHub Issue](https://github.com/weile10000/xc2-ns2-recomp/issues).

</details>

---

## Architecture

```
ExeFS (NSO) ──nxrecomp lift──▶ C++ ──Zig / clang-cl──▶ module libs ──┐
                                                                     ├──▶ xc2_boot(.exe) + xc2_rt.dll / libxc2_rt.so
Runtime (fefw-recomp: NVN/NVN2, hid, fs, audio, kernel, F1 UI) ──────┘
        │
        └──▶ Vulkan 1.3 Replay ──▶ SPIR-V Cache (offline harness + Ryujinx translator)
```

The underlying Switch/NVN layer lives in `third_party/fefw-recomp/`, while everything specific to *Xenoblade Chronicles 2 (3.0.1)* — lift sites, boot glue, audio/Opus shims, movie handling, launcher, and shader/mod tooling — lives in this repository.

## Build from Source

Requirements: **Native Windows 11 x64** *(primary target covered by release testing; Windows 10 x64 receives best-effort compatibility without guaranteed full regression support; Linux has its own [native build](#build-from-source-on-linux) — community PRs and forks are welcome)*, **Vulkan 1.3 GPU**, **16 GB+ RAM**, **~60 GB free disk** (for source checkout + lifted C++ + objects), and the dev toolchain (VS Build Tools, LLVM/`clang-cl`, CMake + Ninja, .NET 10 SDK, Vulkan SDK, Python 3.12+, PowerShell 7). Full steps: [docs/BUILD.md](docs/BUILD.md) & [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md). The native Linux build is described [below](#build-from-source-on-linux).

```powershell
# Place your 3.0.1 ExeFS modules in xc2\game\xc2ns301\
.\tools\build\build.ps1 -Exefs xc2\game\xc2ns301 -Run:$false -LiftOnly `
    -Modules 'main,sdk,subsdk0,subsdk1,subsdk2,subsdk3,rtld' `
    -LiftDir xc2\build\301\lift -ObjDir xc2\build\301\obj -LibDir xc2\build\301\lib
.\tools\build\build-release.ps1      # xc2_rt.dll + the Zig-linked xc2_boot.exe -> xc2\build\release
```

### Build from Source on Linux

Requirements: **Linux x86-64** (Fedora, Debian or Ubuntu tested; a desktop with a **Vulkan 1.3** driver), **16 GB+ RAM**, **~30 GB free disk**, and clang, CMake, Ninja, Python 3.12 and the .NET 10 SDK plus the development libraries SDL3 and the media code link against. The script installs whatever is missing (asks before it uses `sudo`); full details in [docs/BUILD.md](docs/BUILD.md), sections 7 and 7.2.

```bash
tools/setup/install-deps-linux.sh                      # --check only lists what is missing, --launcher adds the launcher's packages
# lift your dump, build the native xc2_boot with clang + CMake, translate the shaders, write nxrt.ini and launch.env
python3 tools/setup/xc2_setup_linux.py --repo . --install ~/xc2-run --dump <folder holding exefs/ and romfs/>
cd ~/xc2-run && set -a && . ./launch.env && set +a && NXRT_INI=$PWD/nxrt.ini ./xc2_boot --exefs exefs --link host --gfx window --log boot.log
tools/release/build-appimage.sh --container            # the self-contained AppImage (needs podman); without --container it builds for this machine
```

The launcher (`launcher/`, Tauri) does the same Set up and Play from its window: build it with `npm ci && cargo tauri build` (BUILD.md, section 7.1).

---

## Repository Layout

| Path | Description |
|---|---|
| [`xc2/`](xc2/README.md) | Game-specific code: hook/site tables (`sites/`), boot glue (`src/`), module config (`recomp/`), split-DLL build (`release/`), smoke tests (`tests/`) |
| [`launcher/`](launcher/README.md) | Tauri + JS launcher for Windows and Linux (`.nup` unpacker, setup runner, settings UI, official DLSS/FSR downloaders, report capture) |
| [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md) | Switch OS & NVN → Vulkan runtime fork (with patch log in `MODIFICATIONS.md`) |
| [`tools/`](tools/README.md) | Developer & setup tooling (`setup/`, `shader/`, `build/`, `run/`, `analysis/`, `ci/`, `mods/`) |
| [`config/`](config/) | Runtime configuration schema (`keys.tsv`), install ini template (`nxrt.ini.in`), and dev run profiles |
| [`docs/`](docs/) | Public guides, architecture specs, reports, and archived release notes |
| [`licenses/`](licenses/) & [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | Bundled third-party dependency licences |
| [`.github/`](.github/) | CI workflows (`tools/ci/*.py` checks) and issue templates |

## Documentation

| Category | Documents |
|---|---|
| **Getting Started** | [QUICKSTART.md](docs/QUICKSTART.md) · [COMPATIBILITY.md](docs/COMPATIBILITY.md) · [TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) · [SETTINGS.md](docs/SETTINGS.md) |
| **Building & Internals** | [BUILD.md](docs/BUILD.md) · [ENVIRONMENT.md](docs/ENVIRONMENT.md) · [ARCHITECTURE.md](docs/ARCHITECTURE.md) · [MEDIA.md](docs/MEDIA.md) · [MODS.md](docs/MODS.md) · [TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md) · [PBR_AUTHORING_GUIDE.md](docs/PBR_AUTHORING_GUIDE.md) · [VOICE-SUBTITLES.md](docs/VOICE-SUBTITLES.md) |
| **Governance & Community** | [INVARIANTS.md](docs/INVARIANTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) · [CHANGELOG.md](CHANGELOG.md) · [STATUS.md](STATUS.md) · [SECURITY.md](SECURITY.md) · [Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions) |

---

## Credits & Legal Notice

* **[nxrecomp](https://github.com/drakolordx7/nxrecomp)** — Static ARM64 → C++ recompiler
* `Goldoire/fefw-recomp` *(upstream GitHub repo removed / 404)* — Base Switch runtime, NVN/NVN2 Vulkan replay, and shader pipeline (self-contained vendored fork preserved at [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md))
* **Ryujinx** (MIT) — Maxwell shader translator behind `spirv_harness`
* **[@capibawa](https://github.com/capibawa)** — [`nxnative` (`xc2-ns2-profile`)](https://github.com/capibawa/nxnative/tree/xc2-ns2-profile) launch switches & host media patterns
* **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)** & **[Lichii](https://github.com/zortos293/Lichii)** — Address & reference findings
* **Community Contributors** — Credited individually in each [GitHub Release](https://github.com/weile10000/xc2-ns2-recomp/releases)
* **Vendored Libraries & AI-Assisted Development** — SDL3, Vulkan-Headers, VMA, Dav1d, FFmpeg, Dear ImGui ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)). Architecture, on-hardware testing, and final code review/merging are led by the human maintainer, with AI assistance:
  * Paired with **DeepSeek** ([deepseek.md](deepseek.md))
  * **Gemini 4** ([gemini.md](gemini.md)) — assisting maintenance starting from v0.2.1
  * **GPT** ([gpt.md](gpt.md)) — since v0.4.0, “the real brains behind the project and its chief auditor,” in the maintainer’s words.

**Licence:** Project code is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)). Third-party dependencies retain their respective licences. **No licence here grants any rights to Nintendo's copyrighted game code or assets; lifted user binaries remain the property of their respective rights holders.**

**Legal Notice:** Independent, non-commercial fan project. Not affiliated with, sponsored by, or endorsed by Nintendo or MONOLITH SOFT. *Xenoblade Chronicles*, *Xenoblade Chronicles 2*, *Nintendo Switch*, and *Nintendo Switch 2* are trademarks of Nintendo.
