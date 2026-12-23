# realmrun — native engine for Warlords III: Darklords Rising

**realmrun v1.8.0** is an unofficial, clean-room native engine (portable **C11 + SDL2**, `GPL-3.0-or-later`) that
plays your own copy of *Warlords III: Darklords Rising* (1998) natively on **Windows x64, macOS Apple Silicon,
Linux x86_64 and Linux ARM64** — including handhelds and SBCs (MSI Claw, Steam Deck, Khadas VIM1S, Raspberry Pi).
No Wine, no Proton. It ships **zero** original game data: you bring your own GOG copy.

This release extends **Curved CRT** across the full widescreen display and improves rendering performance
across platforms, with dedicated ARM64 tuning for the Khadas VIM1S.

Project page: https://goodoldgames.dev/en/page/warlords-iii · Landing page: https://realmrun.goodoldgames.dev/
Latest release notes: https://goodoldgames.dev/en/post/devlog-warlords-iii-v172-curved-crt-borders-and-vim1s-speed

> Not affiliated with, endorsed by or sponsored by the original developer, publisher, any rights holder or any
> store. All trademarks belong to their owners. See [`LEGAL.md`](LEGAL.md).

## Downloads (v1.8.0)

All files are also attached to the GitHub release and mirrored on goodoldgames.dev. SHA-256 sums are in
[`MANIFEST.txt`](https://goodoldgames.dev/media/realmrun-1.8.0-MANIFEST.txt) and on the release page.
GitHub release: https://github.com/kolim4801/realmrun-warlords3/releases/tag/v1.8.0.

| Platform | Package | Link |
| :-- | :-- | :-- |
| Windows x64 | Per-user installer (no admin, bundled `innoextract.exe`) | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-win64-setup.exe |
| Windows x64 | Portable ZIP | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-win64.zip |
| macOS (Apple Silicon) | `.dmg` (ad-hoc signed, **not** Apple-notarized) | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-macos-arm64.dmg |
| macOS (Apple Silicon) | portable `.tar.gz` | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-macos-arm64.tar.gz |
| Linux x86_64 | Graphical setup wizard `.run` (recommended) | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-linux-x86_64.run |
| Linux ARM64 | Graphical setup wizard `.run` (VIM1S, Raspberry Pi, ARM64 handhelds) | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-linux-aarch64.run |
| Linux | Lightweight online wizard | https://goodoldgames.dev/media/warlords3-setup-wizard-1.8.0-linux-x86_64 · https://goodoldgames.dev/media/warlords3-setup-wizard-1.8.0-linux-aarch64 |
| Linux | portable `.tar.gz` (advanced) | https://goodoldgames.dev/media/warlords3-native-port-1.8.0-linux-x86_64.tar.gz · https://goodoldgames.dev/media/warlords3-native-port-1.8.0-linux-aarch64.tar.gz |
| Any | Source archive | https://goodoldgames.dev/media/realmrun-1.8.0-src.tar.gz |

macOS: because the build is not notarized, Gatekeeper asks you to approve it once (System Settings → Privacy &
Security → *Open Anyway*), or compile from source.

## Quick start

1. Buy/download **Warlords III: Darklords Rising** from GOG (`setup_warlords_iii_darklords_rising_*.exe`) and put the
   installer in your *Downloads* folder (or have your installed game folder ready).
2. Run the installer for your platform:
   - **Windows**: run `warlords3-native-port-1.8.0-win64-setup.exe`, start *Warlords III (realmrun)* and pick your
     game folder or your GOG installer — the bundled `innoextract.exe` unpacks it for you, no internet needed.
   - **macOS**: drag the app to *Applications*, open it, pick your game folder or GOG installer (bundled
     `innoextract`). Hold **Option** while starting, or use *Options → Change Data Folder on Restart*, to choose again.
   - **Linux**: `chmod +x warlords3-native-port-1.8.0-linux-x86_64.run && ./warlords3-native-port-1.8.0-linux-x86_64.run` (or `warlords3-native-port-1.8.0-linux-aarch64.run` on ARM64).
     The wizard works with mouse, keyboard, **controller** and **touch**, scales to small handheld screens, finds your
     GOG installer or folder, and unpacks it with the bundled `innoextract` — fully offline. The online wizard verifies
     its download with SHA-256 first and works with BusyBox tools (Buildroot handhelds).
   - Command line: `./install --gog-installer /path/setup_warlords_iii_*.exe [--display crt|linear|sharp|integer]`
     or `./install --original /path/to/game-folder`.
3. Launch from the menu/desktop shortcut or `~/.local/bin/warlords3-native-port`.

## What's New in v1.8.0 — Smoothness Overhaul

- Terrain scroll-blit cache, GPU cursor overlay and cursor-only presentation, with fallback rendering.
- Flat CRT scanlines use a single textured quad; VSync and Smooth Motion are selectable options.
- Sub-tile march interpolation, camera glide, pan inertia and left-stick magnetism smooth movement.
- AI real-time and touch fast-forward controls with hotkeys, plus approximately 250 ms audio crossfades.
- Verified: Linux x86_64 117/117 ASan/UBSan CTest, macOS arm64 100/100 CTest, and public CI 115/115 ASan/UBSan CTest. Stripped binaries: x86_64 1.8 MiB and VIM1S Cortex-A35 1.5 MiB.

## Display filters and controls

- Six presets (default **CRT Scanlines**): **Linear Smooth**, **Sharp Pixel**, **Integer 2x**, **CRT Scanlines**,
  **Curved CRT** (barrel-curved glass, vignette, scanlines that follow the curve) and **xBR Smooth**
  (an xBR-style edge-directed 2x upscaler running on the CPU, no shader needed).
  `Shift+F11` cycles forward, `Ctrl+Shift+F11` backward, `F11` / `Alt+Enter` toggles fullscreen; on a gamepad hold
  **Back/Select** and press **RB / LB**. The choice is also in the two-page `F10` options ("Display Filter") and in
  the installer (`--display linear|sharp|integer|crt|curved|xbr`).
- **Widescreen side panels**: Marbled midnight-blue and burnished-gold borders in the launcher/main menu
  (`WARLORDS III` / `CONTROLS` left, `DISPLAY` right) and gameplay (**Unit Information** with smart card compaction
  on the left, **Protocol** with explicit turn headers on the right). Panel textures are GPU-cached and auto-hide in
  `4:3`. `Shift+F12` (gamepad **Back + X**) toggles them; the installer has `--panels on|off`.
- **Full-width Curved CRT** applies barrel curvature (`k = 0.06`), vignette and curved scanlines seamlessly
  across the central game viewport and both marbled-blue and gold side panels / menu borders when panels are visible
  on unrotated displays. In unrotated `4:3` output or with panels hidden, it curves the standalone game viewport;
  rotated output hides side panels and falls back to flat CRT. It works
  on OpenGL ES 2, Metal and Direct3D, and in software with a 65×65 bilinear LUT and dirty-rect updates.
  Mouse unprojection follows the same curvature.
- **ARM64 and cross-platform performance** improves with `Release (-O3)` builds (`tools/make-release.sh` passes `-DREALMRUN_MTUNE_A35=ON` for portable ARM64 `-mtune=cortex-a35` scheduling; use `-DREALMRUN_TUNE_A35=ON` for `-mcpu=cortex-a35` on Cortex-A35/Mali-G31 boards such as the Khadas VIM1S).
  Rendering uses cached curved slice vertex/index geometry (`SDL_RenderGeometry`), palette-LUT RGBA expansion and stack-buffered incremental
  dirty-rect xBR upscaling with flat-pixel bypass. `map_render.c` uses viewport culling and neighbor terrain
  run-length caching across interior tiles.
- **Touch**: tap a tile to preview the route, tap again to march, one finger drags the map, long-press (450 ms)
  inspects a tile.
- **Gamepad**: D-pad/face buttons navigate menus with a gold focus frame; sticks drive the live cursor.
- **Mouse/keyboard**: right-drag pans the map (a plain right-click inspects a tile), edge scrolling, hover tooltips,
  `Space` turbo during AI turns, End-Turn assistant.

## Features

- Complete turn loop with 8-empire diplomacy, cities/production/vectoring, heroes with free skill/spell selection,
  quests, artifacts, ruins, naval embarkation, full-arena or fast combat, AI levels Knight/Lord/Warlord.
- Seven-report suite with history graphs, live options (`~/.config/realmrun/options.toml`), rolling five-slot
  autosaves with readable metadata, Map/Scenario editor (`--editor`), clean-room `.SAV` importer (`--import-sav`).
- LAN (TCP, `RRM1` protocol) with **UDP auto-discovery** and token-based reconnect, play-by-email (`.rrpbem`),
  1–6 human seats on one machine plus AI.
- Built-in re-implementation of the **Warlords III Code Patch by trixy** (20 fixes, toggleable) — see Credits.
- Handheld-aware input hints (mouse / gamepad / touch), music fades, mute-when-unfocused, persistent window geometry.

## Build from source

```sh
sudo apt install cmake ninja-build pkg-config libsdl2-dev libvorbis-dev libogg-dev   # Debian/Ubuntu
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure
./build/realmrun --data /path/to/your/Warlords3 --setup
```

- macOS: `bash tools/build-macos.sh --version X` (Homebrew `sdl2 libvorbis libogg innoextract`).
- Windows (cross-compile from Linux with MinGW-w64): `sh tools/build-windows.sh --version X`.
- Linux packages: `sh tools/make-release.sh --version X --out DIR` (add `--innoextract DIR` to bundle the tool).
- Release tests run under ASan+UBSan: 115 active ASan+UBSan CTest suites (117 total, 2 packaging/perf skipped).
  `sh tools/check-clean.sh` rejects any tracked game data.

Layout: `src/core` (rules, AI, formats, networking — no SDL), `src/ui` (HUD, menus), `src/platform` (SDL loop,
audio, input), `tools` (CLIs and packaging), `tests`, `packaging` (installers), `docs` (formats, architecture).

## No game data, clean room

This repository and all release archives contain **no** original code, art, music, video, text or executables
(`tools/check-clean.sh` enforces it). The engine reads data only from an installation you own. Behaviour is
implemented from our own format notes in [`docs/FORMATS.md`](docs/FORMATS.md). See [`LEGAL.md`](LEGAL.md).

## Credits

xBR-style upscaling is inspired by Hyllian's xBR (MIT); realmrun's implementation is independent.

- **Warlords III Code Patch by trixy** — https://www.moddb.com/mods/warlords-iii-code-patch. Its fixes and tweaks are
  re-implemented natively in realmrun with the author's written permission
  ([`docs/legal/`](docs/legal/trixy-W3CP-permission-2026-10-30.md)); the patch files themselves are not included.
- *innoextract* by Daniel Scharrer (zlib licence) is bundled to unpack your own installer offline; Boost, liblzma, zlib,
  bzip2, zstd and SDL2 licences are listed in [`THIRD-PARTY-NOTICES.txt`](THIRD-PARTY-NOTICES.txt).
- Full credits list: [`docs/CREDITS.md`](docs/CREDITS.md).

## Licence

Source code: **GPL-3.0-or-later** ([`LICENSE`](LICENSE)). Documentation: **CC BY 4.0** ([`LICENSE-docs`](LICENSE-docs)).
The game itself stays proprietary and is never included. Release signing with GPG is not set up yet; verify downloads
with the published SHA-256 sums.

Contributions: see [`docs/CONTRIBUTING.md`](docs/CONTRIBUTING.md).
