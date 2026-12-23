# XC2 NS2 Recomp v0.5.2 — Linux merged, releases built by CI

This is the release of the Linux fork [Bikilo2/xc2-ns2-recomp-linux](https://github.com/Bikilo2/xc2-ns2-recomp-linux). It is upstream `v0.5.1` plus everything below. Both launchers follow **this** repository for updates.

## Which file do I download?

| file | what it is | do I need it? |
|---|---|---|
| `XC2-package-dist-0.5.2.zip` | Windows player package: launcher, `xc2_rt.dll`, `xc2_setup.py`, `tools/pbr` workbench, toolchain | **yes** on Windows |
| `XC2-launcher-0.5.2-linux-x86_64.AppImage` | Linux launcher with everything bundled (needs glibc 2.36+ and FUSE 2) | **yes** on Linux |

Each file has a `.sha256` next to it.

---

## Fixed: the Linux game did not start (0.5.1)

The `0.5.1` AppImages (`v0.5.1` and `v0.5.1-linux.1`) stopped when the game started, with `symbol lookup error: libxc2_rt.so: undefined symbol: _ZN3xc27freecam10draw_f1_uiEb`. The Free Camera source had been added upstream but not to the Linux build, and the build linked without it. If you ran Set up with one of those AppImages, update to this release and run **Set up** again.

It cannot happen unnoticed again:

- the Linux build takes its source list from the Windows project file, so a new file cannot be forgotten, and the runtime links with `-z defs`, so a missing function fails the build;
- **Set up** checks the finished game with `ldd -r` and stops with the name of the missing symbol instead of reporting success;
- the release build starts the finished AppImage in clean `debian:12` and `ubuntu:24.04` containers and checks `libxc2_rt.so` before anything is published.

## Linux

- **Hardware film decoding:** 4K AV1 cutscenes decode through Vulkan Video / NVDEC; `dav1d` stays the software fallback.
- **FSR 3.1 is built in**, no download needed.
- **HDR detection** and a short guide for HDR on Linux.
- **Kernel write tracking** in the runtime, and a **hidden window no longer slows the game**.
- **A draw no longer waits for the disk** to record a new pipeline.
- **Launcher tools work from the AppImage.** The log button opens the log of the current session, the launcher finds the reports the game writes, and three display faults are fixed.
- **Set up** adds the game's paths to an `nxrt.ini` that the Settings page created first.
- If the AppImage stops with a message about `libGLESv2.so.2`, install your distribution's OpenGL ES library (`libgles2` on Debian and Ubuntu).

## Launcher

- **French translation** (joining Chinese, English and German).
- **The add-ons found in your dump are listed by name** on the Play and Set up pages (Torna ~ The Golden Country, New Quests Pack, New Rare Blade Pack, New Challenge Mode Pack, Helpful Items Pack, My Nintendo Bonus Items, Japanese-Voice Pack).
- **Discord Rich Presence is off by default** and needs a Discord application id of your own (`discord_app_id` in `launcher.json`, or `XC2_DISCORD_APP_ID`). Earlier fork builds had it on with the project's id.

## Releases and updates

- Pushing a `v*` tag now builds the AppImage and the Windows package in CI and publishes both. Everything the release is built from is pinned and checked by hash, except FFmpeg (the latest GPL shared build) and the Ryujinx sources, which are kept as an asset of the `build-deps` release because the upstream archive is gone.
- The Windows launcher checks this repository for updates, like the AppImage does.

## Documentation and fixes

- One README per language: [English](../README.md), [Deutsch](../README.de.md), [中文](../README.zh.md), with a section on the differences to upstream.
- The three `[amiibo]` settings (`bin`, `dir`, `pick`) are in the settings table.
- Two tests that depended on the clock's resolution no longer do.
