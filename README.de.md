<div align="center">

# Xenoblade Chronicles 2 · Nintendo Switch 2 Edition

**Ahead-of-Time-(statische) Rekompilierung für Windows & Linux x86-64 · Nativer Vulkan-Renderer**

[![Neueste Version](https://img.shields.io/github/v/release/weile10000/xc2-ns2-recomp?display_name=tag&style=flat-square&color=2b7fff)](https://github.com/weile10000/xc2-ns2-recomp/releases/latest)
[![Lizenz: GPL-3.0-or-later](https://img.shields.io/badge/License-GPL--3.0--or--later-blue.svg?style=flat-square)](LICENSE)
[![Plattform: Windows 11 x64](https://img.shields.io/badge/Platform-Windows%2011%20x64-0078D6?style=flat-square)](#aus-dem-quellcode-bauen)
[![Plattform: Linux x64](https://img.shields.io/badge/Platform-Linux%20x64-FCC624?style=flat-square&logo=linux&logoColor=black)](#unter-linux-aus-dem-quellcode-bauen)
[![Grafik: Vulkan 1.3](https://img.shields.io/badge/Graphics-Vulkan%201.3-AC162C?style=flat-square)](docs/COMPATIBILITY.md)

[English](README.md) · **Deutsch** · [中文](README.zh.md) · [Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) · [Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions) · [Changelog](CHANGELOG.md) · [Kompatibilität](docs/COMPATIBILITY.md) · [Mods](docs/MODS.md) · [Texturen erstellen](docs/PBR_AUTHORING_GUIDE.md) · [Sprach-Untertitel](docs/VOICE-SUBTITLES.md) · [Issues](https://github.com/weile10000/xc2-ns2-recomp/issues)

</div>

---

Eine Ahead-of-Time-Rekompilierung („statisch“) des **Nintendo-Switch-2-Programms von *Xenoblade Chronicles 2 – Nintendo Switch 2 Edition***, die nativ auf Windows x86-64 und Linux x86-64 (ohne Wine oder Proton) über Vulkan läuft. **Kein Emulator:** Die originalen ARM64-NSO-Module des Spiels werden zu C++ umgesetzt, nativ kompiliert und gegen eine schlanke Switch-OS- und NVN/NVN2-Laufzeitschicht gelinkt.

> [!IMPORTANT]
> **Dieses Repository enthält keinen Spielcode, keine Spieldaten und keine kryptografischen Schlüssel, und nichts darin entschlüsselt irgendetwas.**
> Die Release-Pakete enthalten nur den quelloffenen Launcher, die generische Laufzeit (`xc2_rt.dll` / `libxc2_rt.so`) und die Build-Werkzeuge. Aus dem Spiel abgeleitete Builds (`xc2_boot.exe` / `xc2_boot`, umgesetzter Spielcode) und übersetzte Shader-Caches (`.spv`) werden nie verteilt – sie entstehen lokal auf deinem eigenen PC aus deiner eigenen, legal erworbenen Kopie des Spiels. Eine `.nup` ist ein Klartext-Container für einen unverschlüsselten Dump; der Launcher liest sie unverändert.
> **Offizielle Releases werden ausschließlich in den [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) dieses Repositorys veröffentlicht.** Videos, Tauschlinks oder Repacks Dritter, die Spieldateien enthalten, haben mit diesem Projekt nichts zu tun.
> **⚠️ Sicherheitswarnung:** Die Maintainer werden dich in Issue-Kommentaren **niemals** bitten, `irm | iex`, `powershell -enc`, `mshta` oder einen anderen „Cache-leeren / Schnell-Fix“-Befehl aus dem Netz auszuführen. Vertraue nur Antworten mit dem Abzeichen **Owner** oder **Collaborator** und melde verdächtige Befehle sofort.

## Zielprogramm

| Feld | Angabe |
|---|---|
| **Titel / Application-ID** | `0100E95004038000` (Update `1114112`) |
| **Rekompiliertes Programm** | **Program 1** (`0400E95004038001`) · SDK 21.4.4 („Ounce“) · NVN2 231.39 · Retail **3.0.1** |
| **Zusatzinhalte (DLC)** | `0100E95004039001` … `0100E95004039063` (werden automatisch aus deinem Dump erkannt, die IDs sind nicht lückenlos) |
| **Geprüfte Hardware & bekannte Probleme** | Hauptsächlich auf **AMD RDNA 2** geprüft (RX 6800 XT · 1440p/4K: typisch 59–60 fps, 43–52 fps in offenen Ebenen); **NVIDIA / Intel** sind nur begrenzt abgedeckt und haben offene GPU-/Startprobleme (z. B. [#32](https://github.com/weile10000/xc2-ns2-recomp/issues/32), [#39](https://github.com/weile10000/xc2-ns2-recomp/issues/39), [#25](https://github.com/weile10000/xc2-ns2-recomp/issues/25)). Siehe [COMPATIBILITY.md](docs/COMPATIBILITY.md), [BENCHMARK-301.md](docs/reports/BENCHMARK-301.md) und die [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases) |

### Screenshots (AMD RX 6800 XT · Vulkan 1.4 · Retail 3.0.1)

| Titelbildschirm (`1920×1080`-Vorschau aus einem `2560×1440`-60-Hz-Log · Test-Mod `TitleLogoSwap` · ohne OSD-Einblendung) | Gormott-Ebene (`1280×720`-Vorschau · neuer Spielstand · Retail `3.0.1` · ohne OSD-Einblendung) |
|---|---|
| ![Titelbildschirm](docs/images/title-301-1440p.jpg) | ![Gormott-Ebene](docs/images/gormott-field-301.jpg) |

---

## Kernfunktionen

| Teilsystem | Umsetzung |
|---|---|
| **Rekompilierung & Linken** | `nxrecomp` setzt alle 7 Switch-2-NSO-Module (`main`, `sdk`, `subsdk0..3`, `rtld`) zu C++ um und linkt nativ mit dem mitgelieferten Zig/Clang oder MSVC/clang-cl |
| **Grafik & Upscaling** | NVN / NVN2 → Vulkan-1.3-Replay; Maxwell- und Ampere-SASS wird offline zu SPIR-V übersetzt; eingebautes **TAAU**, native 30–240 FPS und Auflösungs-/Ultrawide-Skalierung im laufenden Spiel, optionale offizielle Downloader für **AMD FSR 3/4** und **NVIDIA DLSS** (Windows; unter Linux ist **FSR 3.1** eingebaut) sowie Deferred-**PBR-Beleuchtung**, volumetrischer 3D-Froxel-Nebel und Hi-Z-SSGI |
| **Videos & Zwischensequenzen** | 4K-AV1-Hardwaredekodierung (`3840×2160`) über FFmpeg Vulkan Video / D3D11VA / NVDEC (unter Linux Vulkan Video / NVDEC) mit `dav1d` als Software-Fallback und Live-Übergabe zurück ins Spiel |
| **Audio** | Software-Opus + `nn::audio`, geleitet an Windows XAudio2 (Stereo + zuschaltbares 5.1-Surround; unter Linux SDL3-Audio) |
| **Sprachen** | Alle 11 Textsprachen der Retail-Version im Launcher wählbar (`zh-Hans`, `zh-Hant`, `ja`, `en-GB`, `fr`, `de`, `it`, `es`, `ko` usw.); japanische und englische Sprachausgabe |
| **Eingabe, Kamera & Oberfläche** | Tastatur/Maus und Gamepad frei belegbar; **F1**-Einstellungs-Overlay und **F2 Conduit Hub** (Speicherverwaltung mit mehreren Plätzen samt Wechsel Base↔Torna, zweisprachiger World Codex mit 10 Reitern und nativem Skip Travel, Ontos-3D-Modell- und Voice-Studio, 3D-Anprobe; auch auf Deutsch); F1-Overlay (Anzeige, Upscaling, Audio, Pad, Tastenbelegung, Extras; Menüs auf Chinesisch, Englisch und Deutsch); **freie 6DoF-Kamera und HUD ausblenden**, 3D-Navigation, Sprach-Untertitel; der Launcher übernimmt das Set up und Diagnoseberichte per Klick |
| **Linux** | Nativer ELF-Build (ohne Wine/Proton): eigenständiges AppImage mit Zig, Python und Shader-Übersetzer, Eintrag im Anwendungsmenü, `XC2_PLAY=1` überspringt den Launcher |
| **Mods, Cheats & Garderobe** | Mod-Manager im Launcher im MO2-Stil mit Drag-and-drop, RomFS-/`bf2.ard`-Overrides zur Laufzeit, `.ips`/`.pchtxt`-Codepatches, Atmosphère-DMNT-Cheat-VM, **Wardrobe** und **Waffen-Transmog** im laufenden Spiel (mit automatischer Reparatur von Switch-1-`.wismt`-Shadern) und eigene Texturpakete (siehe [docs/MODS.md](docs/MODS.md), [docs/TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md)) |

---

## Projektumfang & Nicht-Ziele

Damit der Code wartbar bleibt und dem Originalspiel treu ist, wird klar zwischen Hauptfunktionen und Community-Mods/Cheats unterschieden:

1. **Kern (im Umfang):** Originalgetreue statische Rekompilierung, Stabilität, Leistung und native PC-Plattform-/Grafikfunktionen (Vulkan-Replay, PBR/Volumetrie, Upscaling, hohe Bildwiederholraten, Ultrawide, Audio, Eingabe und Diagnose).
2. **Nicht-invasive Komfortfunktionen (werden sorgfältig abgewogen):** Verbesserungen für Zugänglichkeit oder Bedienung, **ohne die originalen Spielregeln, Fortschrittssperren, Drop-/Gacha-Berechnungen oder den Logik-Zeitschritt zu verändern** – z. B. reine Anzeige-Overlays, Fotomodus, rein optische Wardrobe/Transmog oder Verwaltung mehrerer Spielstände. Werden sie abgeschaltet, bleiben Spielstände zu 100 % mit dem Original kompatibel.
3. **Cheats & Balance-Eingriffe (nicht Teil des Hauptprojekts):** Eingebaute Trainer, veränderte Gacha-/Drop-Raten, das Freischalten von NG+-Inhalten im ersten Durchgang oder Speedhacks für Laufen/Kampf (eng verzahnt mit Zwischensequenzen, Timern und Zustandsautomaten). Das gehört in **Community-Mods oder DMNT-Cheats** ([docs/MODS.md](docs/MODS.md)) und kann in den **[GitHub Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions)** (`Mods & Cheats`) geteilt werden. Probleme, die mit aktivierten Mods oder Cheats von Dritten auftreten, werden nicht als offizielle Fehlerberichte angenommen.

---

## Unterschiede zu Upstream

Dieses Repository ist ein Fork von [weile10000/xc2-ns2-recomp](https://github.com/weile10000/xc2-ns2-recomp) und wird mit ihm abgeglichen (Upstream-`main` wird eingemergt, einschließlich v0.5.1). Das fügt der Fork hinzu:

| Bereich | Was anders ist |
|---|---|
| **Linux-Port** | Nativer Linux-x86-64-Build der Laufzeit (`libxc2_rt.so`) und des Spiels: POSIX-Schicht für die Windows-API, SDL3-Audio und -Eingabe, natives Set up (`tools/setup/xc2_setup_linux.py`) und ein Installer für Abhängigkeiten (`tools/setup/install-deps-linux.sh`) |
| **AppImage** | Eigenständiger Launcher mit Zig, Python und Shader-Übersetzer; aktualisiert sich selbst aus den Releases dieses Repositorys; Eintrag im Anwendungsmenü. Gebaut mit `tools/release/build-appimage.sh` |
| **Releases** | Ein gepushter `v*`-Tag baut AppImage und Windows-Paket in der CI und veröffentlicht beide (`.github/workflows/release.yml`). Beide Launcher suchen Updates in **diesem** Repository |
| **Launcher** | Deutsche und französische Übersetzung, dunkles Design, optionale Discord Rich Presence, Namen der in deinem Dump gefundenen Zusatzinhalte (DLC), Set up wird erneut verlangt, wenn der Launcher eine andere Laufzeit mitbringt |
| **Linux-Grafik & -Medien** | **FSR 3.1** eingebaut, 4K-AV1-Hardwaredekodierung über Vulkan Video / NVDEC, HDR-Erkennung |
| **Spiel-Oberfläche** | Deutsches F1-Menü, F2 Hub und Graphics Tuner, chinesische Menüschrift unter Linux, Navigationsmarker in Zwischensequenzen und während einer NPC-Sprechblase ausgeblendet |
| **Amiibo** | `.bin`-Dumps aus einem Ordner `amiibo/` werden als gescannte Tags angeboten (`[amiibo] bin`, `dir`, `pick`) |
| **Build** | Experimenteller Windows-Cross-Build unter Linux mit clang-cl und xwin ([docs/BUILD.md](docs/BUILD.md), Abschnitt 8) |

Alles Übrige (Lifter, Renderer, Aufbau des Windows-Pakets) stammt von Upstream. Korrekturen, die für beide gelten, sollen zu Upstream zurückfließen.

---

## Schnellstart (Release-Paket)

Wähle deine Plattform: [Windows 11](#windows-11-x64--release-paket) oder [Linux](#linux-x86-64-experimentell--appimage). Beide Pakete sind eigenständig – du musst nichts weiter installieren.

### Windows 11 x64 — Release-Paket

Visual Studio, Python, .NET oder Zig müssen nicht installiert sein.

1. **Herunterladen & Entpacken:** Lade das neueste Release-Archiv von den [GitHub Releases](https://github.com/weile10000/xc2-ns2-recomp/releases/latest) herunter und entpacke es in einen leeren Ordner.
2. **Set up:** Starte `xc2-launcher.exe`, wähle deinen eigenen 3.0.1-Dump (ein `.nup`-Paket oder einen entpackten Ordner mit `exefs/` und `romfs/`) und klicke auf **Set up**. Der Launcher entpackt bzw. verlinkt deinen Dump, setzt `xc2_boot.exe` um und kompiliert es, übersetzt alle Spiel-Shader zu SPIR-V und führt einen kurzen Vorlauf ohne Fenster aus.
3. **Spielen:** Klicke auf **Play**. Beim allerersten Start pro GPU-Treiber baut Vulkan kurz seinen Pipeline-Cache auf, bevor der Titelbildschirm erscheint.

### Linux (x86-64, experimentell) — AppImage

Ohne Wine oder Proton: Das Spiel läuft als natives Linux-Programm, und das AppImage bringt alles mit, was es braucht (Compiler, Python, Shader-Übersetzer, vorgebaute Laufzeit).

1. **Herunterladen:** Lade `XC2-launcher-<version>-linux-x86_64.AppImage` aus den [Releases dieses Forks](https://github.com/Bikilo2/xc2-ns2-recomp-linux/releases) herunter, setze es mit `chmod +x` ausführbar und starte es. Nötig sind ein 64-Bit-Desktop mit **glibc 2.36 oder neuer** (Debian 12+, Ubuntu 24.04+, Fedora 38+) und **FUSE 2**; ohne FUSE startest du es mit `./XC2-launcher-*.AppImage --appimage-extract-and-run`. Meldet es einen Fehler zu `libGLESv2.so.2`, installiere die OpenGL-ES-Bibliothek deiner Distribution (`libgles2` unter Debian und Ubuntu). Beim Start trägt es sich in dein Anwendungsmenü ein (`XC2_NO_DESKTOP_ENTRY=1` schaltet das ab).
2. **Set up:** Wähle deinen eigenen 3.0.1-Dump und klicke auf **Set up**. Dein Spiel wird auf deinem Rechner umgesetzt und kompiliert, nach `~/.local/share/xc2-ns2-recomp/play` (beim ersten Mal etwa 4–5 Minuten; im AppImage stecken keine Spieldaten).
3. **Spielen:** Nach dem Set up öffnet der Launcher auf **Play**. `XC2_PLAY=1 ./XC2-launcher-*.AppImage` startet das Spiel direkt (praktisch für Steam-Startoptionen; mit `XC2_SAFE_MODE=1` werden Mods übersprungen).

Launcher sowie F1- und F2-Menü im Spiel gibt es auf Chinesisch, Englisch und Deutsch; der Launcher zusätzlich auf Französisch. Aus einem Checkout bauen: [docs/BUILD.md](docs/BUILD.md), Abschnitte 7 und 7.2 (`tools/setup/install-deps-linux.sh` installiert die Pakete unter Fedora und Debian / Ubuntu).

<details>
<summary><strong>Was du bereitstellen musst, Speicherorte, Tastenkürzel im Spiel &amp; Fehlerberichte</strong></summary>

| Was | Wo / Hinweise |
|---|---|
| **3.0.1-Spiel-Dump** (`.nup` oder `exefs/` + `romfs/`) | Wird im Launcher unter **Set up** gewählt (Zusatzinhalte unter `<id>/romfs` oder `<id>/0/romfs` werden automatisch erkannt) |
| **Upscaler-DLLs** *(optional, Windows)* | TAAU funktioniert ohne Zutun, unter Linux auch FSR 3.1; für FSR 3/4 oder DLSS unter Windows holst du über **Launcher → Einstellungen → Upscaler** die offiziellen NVIDIA-Streamline- bzw. AMD-FidelityFX-Pakete nach `upscalers/` |
| **Spielstände & Konfiguration** | Neben dem Launcher in `save/`, `nxrt.ini` (Laufzeit) und `controls.ini` (Einstellungen des F1-Overlays); unter Linux im Play-Ordner, beim AppImage `~/.local/share/xc2-ns2-recomp/play` |

* **Tastenkürzel im Spiel:** `F1` – Einstellungs-Overlay · `F10` – FPS-Anzeige · `F11` / `Alt+Enter` – Vollbild umschalten
* **Discord Rich Presence** *(standardmäßig aus)*: Zum Einschalten trägst du die ID einer eigenen Discord-Anwendung unter Einstellungen → Launcher → Discord-Anwendungs-ID ein (gespeichert als `discord_app_id` in der `launcher.json`; die Umgebungsvariable `XC2_DISCORD_APP_ID` geht auch). Solange das Spiel läuft, zeigt der Launcher dann in Discord „Xenoblade Chronicles 2“ und die verstrichene Zeit an (Windows und Linux; es wird nichts anderes gesendet, und ohne laufendes Discord passiert nichts). Es ist keine Anwendungs-ID eingebaut.
* **Fehler melden:** Prüfe zuerst, dass du das [neueste Release](https://github.com/weile10000/xc2-ns2-recomp/releases/latest) nutzt, und erstelle dann über **Launcher → Play → Bericht aufzeichnen** (oder **Info → Bericht aufzeichnen**) die Datei `work\reports\report-<stamp>.zip` (unter Linux `work/reports/`; enthält Logs, Einstellungen und GPU-Fähigkeiten – keine Spieldaten) und hänge sie an ein [GitHub-Issue](https://github.com/weile10000/xc2-ns2-recomp/issues).

</details>

---

## Architektur

```
ExeFS (NSO) ──nxrecomp lift──▶ C++ ──Zig / clang-cl──▶ Modul-Libs ──┐
                                                                    ├──▶ xc2_boot(.exe) + xc2_rt.dll / libxc2_rt.so
Laufzeit (fefw-recomp: NVN/NVN2, hid, fs, audio, kernel, F1-UI) ────┘
        │
        └──▶ Vulkan-1.3-Replay ──▶ SPIR-V-Cache (Offline-Harness + Ryujinx-Übersetzer)
```

Die zugrunde liegende Switch-/NVN-Schicht liegt in `third_party/fefw-recomp/`, alles Spezifische zu *Xenoblade Chronicles 2 (3.0.1)* – Lift-Stellen, Boot-Code, Audio-/Opus-Shims, Videobehandlung, Launcher sowie Shader- und Mod-Werkzeuge – liegt in diesem Repository.

## Aus dem Quellcode bauen

Voraussetzungen: **natives Windows 11 x64** *(Hauptziel der Release-Tests; Windows 10 x64 wird nach bestem Wissen unterstützt, ohne garantierte vollständige Regressionstests; Linux hat einen eigenen [nativen Build](#unter-linux-aus-dem-quellcode-bauen) – Pull Requests und Forks aus der Community sind willkommen)*, eine **Vulkan-1.3-GPU**, **16 GB+ RAM**, **~60 GB freier Speicher** (für den Quell-Checkout, das umgesetzte C++ und die Objektdateien) und die Entwicklungswerkzeuge (VS Build Tools, LLVM/`clang-cl`, CMake + Ninja, .NET-10-SDK, Vulkan SDK, Python 3.12+, PowerShell 7). Alle Schritte: [docs/BUILD.md](docs/BUILD.md) und [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md). Der native Linux-Build ist [weiter unten](#unter-linux-aus-dem-quellcode-bauen) beschrieben.

```powershell
# Lege deine 3.0.1-ExeFS-Module in xc2\game\xc2ns301\ ab
.\tools\build\build.ps1 -Exefs xc2\game\xc2ns301 -Run:$false -LiftOnly `
    -Modules 'main,sdk,subsdk0,subsdk1,subsdk2,subsdk3,rtld' `
    -LiftDir xc2\build\301\lift -ObjDir xc2\build\301\obj -LibDir xc2\build\301\lib
.\tools\build\build-release.ps1      # xc2_rt.dll + das mit Zig gelinkte xc2_boot.exe -> xc2\build\release
```

### Unter Linux aus dem Quellcode bauen

Voraussetzungen: **Linux x86-64** (getestet unter Fedora, Debian und Ubuntu; ein Desktop mit **Vulkan-1.3**-Treiber), **16 GB+ RAM**, **~30 GB freier Speicher** sowie clang, CMake, Ninja, Python 3.12 und das .NET-10-SDK samt den Entwicklungsbibliotheken, gegen die SDL3 und der Medien-Code linken. Das Skript installiert, was fehlt (und fragt, bevor es `sudo` nutzt); Details in [docs/BUILD.md](docs/BUILD.md), Abschnitte 7 und 7.2.

```bash
tools/setup/install-deps-linux.sh                      # --check listet nur, was fehlt; --launcher fügt die Pakete des Launchers hinzu
# deinen Dump umsetzen, das native xc2_boot mit clang + CMake bauen, die Shader übersetzen, nxrt.ini und launch.env schreiben
python3 tools/setup/xc2_setup_linux.py --repo . --install ~/xc2-run --dump <Ordner mit exefs/ und romfs/>
cd ~/xc2-run && set -a && . ./launch.env && set +a && NXRT_INI=$PWD/nxrt.ini ./xc2_boot --exefs exefs --link host --gfx window --log boot.log
tools/release/build-appimage.sh --container            # das eigenständige AppImage (braucht podman); ohne --container wird für diesen Rechner gebaut
```

Der Launcher (`launcher/`, Tauri) erledigt dasselbe Set up und Spielen aus seinem Fenster: Bauen mit `npm ci && cargo tauri build` (BUILD.md, Abschnitt 7.1).

---

## Struktur des Repositorys

| Pfad | Beschreibung |
|---|---|
| [`xc2/`](xc2/README.md) | Spielspezifischer Code: Hook-/Site-Tabellen (`sites/`), Boot-Code (`src/`), Modulkonfiguration (`recomp/`), Build mit geteilter DLL (`release/`), Smoke-Tests (`tests/`) |
| [`launcher/`](launcher/README.md) | Launcher aus Tauri + JS für Windows und Linux (`.nup`-Entpacker, Set-up-Ablauf, Einstellungen, offizielle DLSS-/FSR-Downloader, Berichtserfassung) |
| [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md) | Fork der Laufzeit Switch-OS & NVN → Vulkan (mit Patch-Protokoll in `MODIFICATIONS.md`) |
| [`tools/`](tools/README.md) | Werkzeuge für Entwicklung und Set up (`setup/`, `shader/`, `build/`, `run/`, `analysis/`, `ci/`, `mods/`) |
| [`config/`](config/) | Schema der Laufzeitkonfiguration (`keys.tsv`), ini-Vorlage der Installation (`nxrt.ini.in`) und Entwicklungs-Profile |
| [`docs/`](docs/) | Öffentliche Anleitungen, Architekturbeschreibungen, Berichte und archivierte Release-Notes |
| [`licenses/`](licenses/) & [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | Lizenzen der mitgelieferten Fremdbibliotheken |
| [`.github/`](.github/) | CI-Workflows (Prüfungen unter `tools/ci/*.py`) und Issue-Vorlagen |

## Dokumentation

| Kategorie | Dokumente |
|---|---|
| **Erste Schritte** | [QUICKSTART.md](docs/QUICKSTART.md) · [COMPATIBILITY.md](docs/COMPATIBILITY.md) · [TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) · [SETTINGS.md](docs/SETTINGS.md) |
| **Bauen & Interna** | [BUILD.md](docs/BUILD.md) · [ENVIRONMENT.md](docs/ENVIRONMENT.md) · [ARCHITECTURE.md](docs/ARCHITECTURE.md) · [MEDIA.md](docs/MEDIA.md) · [MODS.md](docs/MODS.md) · [TEXTURE_PACKS.md](docs/TEXTURE_PACKS.md) · [PBR_AUTHORING_GUIDE.md](docs/PBR_AUTHORING_GUIDE.md) · [VOICE-SUBTITLES.md](docs/VOICE-SUBTITLES.md) |
| **Regeln & Community** | [INVARIANTS.md](docs/INVARIANTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) · [CHANGELOG.md](CHANGELOG.md) · [STATUS.md](STATUS.md) · [SECURITY.md](SECURITY.md) · [Discussions](https://github.com/weile10000/xc2-ns2-recomp/discussions) |

---

## Danksagung & rechtlicher Hinweis

* **[nxrecomp](https://github.com/drakolordx7/nxrecomp)** – statischer ARM64-→-C++-Rekompiler
* `Goldoire/fefw-recomp` *(das Upstream-GitHub-Repository wurde entfernt / 404)* – Basis-Switch-Laufzeit, NVN/NVN2-Vulkan-Replay und Shader-Pipeline (eigenständiger, mitgelieferter Fork unter [`third_party/fefw-recomp/`](third_party/fefw-recomp/MODIFICATIONS.md) erhalten)
* **Ryujinx** (MIT) – Maxwell-Shader-Übersetzer hinter `spirv_harness`
* **[@capibawa](https://github.com/capibawa)** – [`nxnative` (`xc2-ns2-profile`)](https://github.com/capibawa/nxnative/tree/xc2-ns2-profile): Startschalter und Muster für Host-Medien
* **[AksharDP/xc2-recomp](https://github.com/AksharDP/xc2-recomp)** & **[Lichii](https://github.com/zortos293/Lichii)** – Adress- und Referenzfunde
* **Mitwirkende aus der Community** – in jedem [GitHub Release](https://github.com/weile10000/xc2-ns2-recomp/releases) einzeln genannt
* **Mitgelieferte Bibliotheken & KI-gestützte Entwicklung** – SDL3, Vulkan-Headers, VMA, Dav1d, FFmpeg, Dear ImGui ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)). Architektur, Tests auf echter Hardware sowie die abschließende Code-Durchsicht und das Mergen liegen beim menschlichen Maintainer, mit KI-Unterstützung:
  * Zusammenarbeit mit **DeepSeek** ([deepseek.md](deepseek.md))
  * **Gemini 4** ([gemini.md](gemini.md)) – unterstützt die Pflege seit v0.2.1
  * **GPT** ([gpt.md](gpt.md)) – seit v0.4.0, laut Maintainer „das eigentliche Gehirn hinter dem Projekt und sein oberster Prüfer“.

**Lizenz:** Der Projektcode steht unter **GPL-3.0-or-later** ([LICENSE](LICENSE)). Abhängigkeiten von Dritten behalten ihre jeweiligen Lizenzen. **Keine Lizenz hier gewährt Rechte am urheberrechtlich geschützten Spielcode oder an den Spieldaten von Nintendo; umgesetzte Binärdateien der Nutzer bleiben Eigentum ihrer jeweiligen Rechteinhaber.**

**Rechtlicher Hinweis:** Unabhängiges, nicht kommerzielles Fan-Projekt. Nicht mit Nintendo oder MONOLITH SOFT verbunden, von ihnen nicht gesponsert und nicht gebilligt. *Xenoblade Chronicles*, *Xenoblade Chronicles 2*, *Nintendo Switch* und *Nintendo Switch 2* sind Marken von Nintendo.
