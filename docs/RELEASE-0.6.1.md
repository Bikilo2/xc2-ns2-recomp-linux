# XC2 NS2 Recomp v0.6.1 — upstream 0.6.0 on Linux, F2 Hub in German

This is the release of the Linux fork [Bikilo2/xc2-ns2-recomp-linux](https://github.com/Bikilo2/xc2-ns2-recomp-linux). It is upstream [`v0.6.0`](RELEASE-0.6.0.md) plus everything below. Both launchers follow **this** repository for updates.

## Which file do I download?

| file | what it is | do I need it? |
|---|---|---|
| `XC2-package-dist-0.6.1.zip` | Windows player package: launcher, `xc2_rt.dll`, `xc2_setup.py`, `tools/pbr` workbench, toolchain | **yes** on Windows |
| `XC2-launcher-0.6.1-linux-x86_64.AppImage` | Linux launcher with everything bundled (needs glibc 2.36+ and FUSE 2) | **yes** on Linux |

Each file has a `.sha256` next to it.

---

## New since the fork's v0.5.2

- **Upstream v0.6.0:** the F2 Conduit Hub with the save manager, World Codex, 3D and Voice Studio and Fitting Room. See [its notes](RELEASE-0.6.0.md).
- **German F2 Hub:** it opens in German for a German game and has a **DE** button next to 中文 and EN. For a German game, monster, item, area and weapon names come from the game's own German text.
- **Sound for the F2 Voice Studio on Linux.**

Names follow the game's language, not the DE / EN button. The voice subtitle overlay and its history panel have no German labels yet.

## What this fork adds to upstream

| Area | Upstream v0.6.0 | This release |
|---|---|---|
| Platform | Windows | Windows and native Linux x86-64 (AppImage with self-update) |
| F1 menu and Graphics Tuner | Chinese, English | Chinese, English, German |
| F2 Hub | Chinese, English | Chinese, English, German |
| Launcher | Chinese, English | Chinese, English, German, French; dark theme; names of the add-ons in your dump |
| Linux graphics and video | — | FSR 3.1 built in, 4K AV1 hardware film decoding, HDR detection |
| Updates | upstream releases | this repository's releases |

The full list is in the [README](../README.md#differences-to-upstream).
