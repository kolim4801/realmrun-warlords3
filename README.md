# realmrun

Unofficial clean-room native engine (`v1.11.1`, C11 + SDL2) for Windows 64-bit, macOS Apple Silicon,
Linux x86_64/ARM64 and handhelds (MSI Claw, Steam Deck, Khadas VIM1S), for a late-1990s
turn-based fantasy strategy game. Play your own legally obtained copy natively, without
Wine/Proton, with smart touch, game-controller, mouse and keyboard support on desktops and handhelds.

Requires your own copy of Warlords III: Darklords Rising (not included). Not affiliated with or endorsed by
the rights holders; trademarks belong to their owners.

**Parity baseline (`v1.4.0`).** Complete and playable — dual-VM side-by-side verified against original 1998 `Darklord.exe` (GOG 1.02) across overland campaign `Drak-Dum` (4/4 chapters, turns 1–11+), underground dungeons (`The Dark Tomb`), and 1v1 scenarios (`The Garden`), hardened by a deep static/dynamic audit across gameplay, AI, campaigns, editor/random-map formats, LAN/PBEM networking, HUD/modal input, and installer paths (`113/113` active ASan/UBSan CTest suites (`115` total), `112/112` scenarios parsed and simulated (`20` full 8-empire maps), `10/10` campaigns (`83/83` episodes)), featuring the 7-report suite & History line graphs, live Options persistence (`~/.config/realmrun/options.toml`), City Razing & 2×2 Capture modal, authentic marbled-blue dialogs (`DLG_BIG`/`DLG_MED`/`FRAME200`) and 9-shade UI palette parity, LAN TCP-IP (`RRM1`) & PBEM (`.rrpbem`), built-in clean-room Scenario/Map Editor (`--editor`), clean-room `.SAV` importer (`--import-sav`), slot-0 White Empire & INI mapping across shipped scenarios, Warlord AI parity, authentic hero joining, level-up & free 10-slot skill/spell selection, hero spellbooks, quests, temple blessings, 4-slot artifact satchels, diplomacy & bribery, audio/music (`.WAV`/`.OGG`) and Smacker (`.SMK`) cutscenes. The complete 1998 parity overhaul adds full 8-empire diplomacy, City Ops and the vectoring queue, authentic `keys.w3` bindings, non-blocking animated march, three-tier `MVARROW` movement pathing, right-click tile inspect, the F1 help modal, authentic hero portraits and chrome, and AI tactical parity. See `docs/ROADMAP.md`.

## What's New in v1.11.1

- Original `.SAV` import supports all eight empires plus Neutral (`9 x 504 B`) for sides, treasuries and cities, cleans up contradictory Turn-1 stacks on captured or razed cities, and reports undecoded turn, army stack, hero, inventory and active order state as partial imports.
- Launch presets now wire music, input class gating, data and overlay VFS mounts, rules, campaign filtering, and controller layout, database and profile loading (`sdl_preset.c`, `sdl_input.{h,c}`).
- Smacker playback supports uncompressed `pcm_u8`/`pcm_s16le` audio and multiple tracks, `AVFrame.duration` timing, SAR 1:2 line-doubling, libav discovery via Homebrew, MacPorts, `$REALMRUN_LIBAV_DIR` and Win32 `LoadLibraryExA`, non-640x480 framebuffers, and audio pause when minimized or hidden.

## What's New in v1.11.0

- Pure-C11 fixed-point Audio Acoustics DSP: `Classic` bit-exact legacy bypass with active-voice unity-pitch reset, default `Subtle Hall`, and `EAX Stone Hall`. Reverb uses an SFX-only wet send (OGG music stays dry), with master/SFX- and effective-gain-gated return and gentle music ducking, a soft-knee limiter, a 1-pole warmth LPF for low-rate/8-bit WAVs, and viewport stereo panning from per-event tile coordinates.
- Smoothness Tiers 1–3: lock-free SPSC audio ring buffer, fog-aware hover flood cache, cached `strat_lut[256]` and minimap, zero-allocation four-strip HUD border snapshot, persistent two-thread indexed xBR worker, smooth camera and AI pacing, and low-CPU waits. AI city wall upgrades are clean-room implementations.
- Display filters and widescreen panels: `Linear`, `Sharp`, `Integer 2x`, `CRT`, `Curved CRT` across marbled unit/protocol side panels, and `xBR`. Use `Shift+F11` / `Back+LB/RB` for filters and `Shift+F12` to toggle panels.
- Offline one-click installers bundle `innoextract 1.9` for Linux (`.run`, `.tar.gz`, online GUI wizard), Windows 64-bit (`.exe`, `.zip`), and macOS `arm64` (`.dmg`, `.tar.gz`). They include pre-overwrite validation, staged GOG extraction (`-L` rollback), architecture checks, SHA-256 verification, and fail-closed `make-run.sh`.
- [Downloads & Release Notes](https://github.com/kolim4801/realmrun-warlords3/releases/tag/v1.11.1) · [Project Site](https://realmrun.goodoldgames.dev/) · [Setup Guide & Downloads](https://goodoldgames.dev/en/page/warlords-iii)

## You need your own game files
This repository contains **no** game data, executables, art, music, text, branding or original
code. The engine loads data only from an installation you own (verified by hash, see `manifests/`).
Community mods are fetched from their official sources by the installer and only where their
terms allow it (see `docs/MODS.md`).

## Disclaimer
This is an independent fan project for interoperability. It is **not affiliated with, endorsed by
or sponsored by** the original developer, publisher, any rights holder or any store. All
trademarks belong to their respective owners and are used here only to describe compatibility.
See `LEGAL.md`.

## Licence
realmrun's own source code is licensed under **GPL-3.0-or-later** (`LICENSE`); its own docs under
**CC BY 4.0** (`LICENSE-docs`) (D-004). This covers only our code and docs – it does **not** cover the
game itself, which stays proprietary and is never included (see `LEGAL.md`).

## Credits
- **Warlords III Code Patch by trixy** – https://www.moddb.com/mods/warlords-iii-code-patch – its fixes and tweaks
  are reimplemented natively in realmrun (on by default, `codepatch_fixes=off` to disable) with the author's
  written permission (`docs/legal/trixy-W3CP-permission-2026-10-30.md`). The patch files themselves are not
  included or needed.
- Full credits list: `docs/CREDITS.md`.

## Docs
- [Release notes (GitHub Releases v1.11.1)](https://github.com/kolim4801/realmrun-warlords3/releases/tag/v1.11.1)
- [Internal/local handover notes](docs/HANDOVER.md) – start here (any AI engine or human)
- `docs/FEASIBILITY.md` – approach evaluation and recommendation
- `docs/ARCHITECTURE.md`, `docs/ROADMAP.md`, `docs/BACKLOG.md`, `docs/DECISIONS.md`
- `docs/settings-inventory.md` – reference install being replicated (handheld)
- `docs/MODS.md` – installed mods and their licences
- `docs/CREDITS.md` – in-game credits spec; `docs/legal/` – permissions on file
- `docs/FORMATS.md` – file-format notes
- `docs/INSTALLER.md` – installer plan
- `docs/research/LOG.md` – research log (facts only)
- `LEGAL.md` – licences, clean-room approach, open legal questions
