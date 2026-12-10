# Architecture (target, approach (a))

```
realmrun (C11, SDL2, single binary per arch)
├── platform/   SDL2 window, renderer, audio, timing, input events (only layer that touches SDL)
│   ├── video     640x480 8-bit indexed framebuffer → one streaming SDL texture, uploaded **only when the
│   │             frame changed** (dirty flag/rects; palette → RGBA at upload). Scaling: **nearest** aspect-fit
│   │             (default; 2.5x = 1600x1200 on the Claw) or **integer** (2x = 1280x960 + border), any rotation.
│   │             **SDL2 2D renderer API only** (SDL_CreateRenderer + SDL_Texture); no desktop-GL/shader calls.
│   │             On ARM Linux force `SDL_HINT_RENDER_DRIVER=opengles2` (Mali-G31 is GLES 2/3 only, no desktop GL)
│   │             with the software renderer as fallback; works on KMSDRM (no X/Wayland). Palette 8bpp→RGBA runs
│   │             on the CPU (one 256-entry LUT; convert + upload dirty rects, whole frame on a palette change).
│   │             A GLES2 palette shader is **not** possible via the SDL2 2D renderer and would need a separate
│   │             optional GLES2 backend outside this rule — not planned. (D-019)
│   ├── frame     **event-driven, no busy loop.** Block in SDL_WaitEvent(Timeout) and render only on change
│   │             (input, state change, scheduled game timer such as an animation tick). **No fps cap (D-016)**:
│   │             no fixed frame rate, no rate setting; timer cadence comes from the original (spec S-M2-01).
│   │             Idle → blocks in SDL_WaitEvent, zero CPU, nothing drawn. Safety limit (not a cap): at most one
│   │             present per wake generation, so no redraw loop without a new event/change/timer
│   │             (`src/core/frame_pacing.h`). Mouse/touch cursor = SDL hardware cursor, moves at input rate
│   │             without any redraw; window hidden/minimised (SDL_WINDOWEVENT_HIDDEN/MINIMIZED, focus lost) → no redraw
│   │             and audio paused (no music decode) until shown again. No vsync spin: present only after a redraw
│   ├── audio     SDL audio device driving a pure fixed-point WAV sfx mixer (src/core/mixer.*); OGG music
│   │             (src/core/music.*) streamed via the system libvorbisfile (dynamic, optional — D-020, not
│   │             vendored stb_vorbis) with the CD-track→MUSIC/TrackNN.ogg map; device paused while hidden.
│   │             Chained Ogg links must share sample rate and channel count; reject format changes at open
│   ├── movie     Smacker (D-005) via **runtime `dlopen`** (optional, never a link-time dep) of the system/distro
│   │             libavformat + libavcodec (+libavutil): smacker demuxer (libavformat) + smackvid/smackaud decoders
│   │             (libavcodec) only, no ffmpeg CLI, nothing bundled in releases (LEGAL §5); → same framebuffer path.
│   │             Videos skippable and **off by default in a generic low-RAM mode (≤ 1 GB RAM)** (D-019 — the VIM1S
│   │             has 2 GB, so this is a fallback, not its spec); missing/disabled decoder = skip clip, keep playing
│   └── input     unified pointer + action events (see below), each event tagged with its source device
│                 (instance id / GUID / shared class) for the seat manager
├── vfs/        case-insensitive index of the user's data dir (read-only) + overlay for mods; writes go to
│               $XDG_DATA_HOME/realmrun/<profile>/ (saves, options) – never into the user's game dir
├── formats/    pcx, pal, rul (rules), arm/itm/her/... records, sage_res (UI), scenario/map DATs, w3c, sav
├── ui/         SAGE-compatible screen/widget engine driven by War3.RES layouts
├── seats/      (`src/core/seats.*`) seat manager (D-017, pure, no SDL): seat ↔ device binding, active-seat routing, claim/reconnect
├── game/       pure game state + rules (no SDL), deterministic, unit-testable; rules loaded from .rul;
│               `fixes/` = Code Patch fixes written from scratch (FORMATS §S-M5-W3CP), default on (`codepatch_fixes`, advanced off-switch)
├── ai/         computer players (separate module, testable headless)
└── app/        main loop, screen stack, settings, CLI (--data, --rules=Frontier.rul, --version)
```

## Input model
- **Selected backends only (D-015)**: preset key `input=` (comma list of `controller`, `touch`, `mouse`,
  `keyboard`, `pen`, `joystick`; chosen in the installer, pre-selected from hardware detection, editable later in
  options). At start the engine opens only those backends (e.g. no `SDL_INIT_GAMECONTROLLER` / no event handling
  for an unselected class). With `controller` selected, hotplug (SDL_CONTROLLERDEVICEADDED/REMOVED) works at runtime
  even if none was connected at start.
- **Lock-out guard**: touch and mouse are safe fallbacks. If neither is selected they are still handled in UI
  screens (menus, options, mapper, dialogs) — never on the map — and if *no* selected backend has a device present
  (e.g. controller-only set, controller unplugged) touch + mouse + keyboard Esc/Enter are enabled for all input
  until a selected device appears. The input options screen is always reachable by touch/mouse, so the user can
  never be locked out of the UI.
- Everything becomes **pointer events in 640x480 game coordinates** (mapped through the aspect-fit
  transform, so it works at any resolution/rotation) plus **actions** (keys/shortcuts).
- Touch (SDL_FINGER*): tap = left click; long press (≥500 ms, <10 px move) or two-finger tap = right click;
  one-finger drag = map pan (or left-drag in UI widgets); pinch = optional zoom (map only). Haptic-free.
- Mouse: passthrough. Game cursor shown as an SDL hardware cursor (SDL_CreateColorCursor from the user's cursor
  bitmap, D-013), so it moves at input rate without a redraw.
- GameController (SDL_GameController + bundled `gamecontrollerdb.txt` + `SDL_HINT_GAMECONTROLLERCONFIG_FILE`
  user override), hotplug via SDL_CONTROLLERDEVICEADDED/REMOVED, Xbox/PS/Switch Pro/Steam/MSI Claw/generic.
  Default layout = the owner's current AntiMicroX profile (settings-inventory.md §Controller), including the
  hold-RB second layer; virtual cursor on right stick with acceleration, left stick = map scroll.
- **Controller mapper (D-014)**, one shared UI module used by the installer (`realmrun --map-controller`) and the
  in-game options screen. Two levels, both on SDL GameController mappings:
  1. *Device mapping* (physical → SDL standard buttons/axes): from bundled `gamecontrollerdb.txt`; if the device
     is unknown or wrong, a guided "press A / move left stick …" wizard builds an SDL mapping string and applies it
     with `SDL_GameControllerAddMapping`.
  2. *Action layout* (SDL standard buttons/axes → game actions, both layers): default = `claw-default`
     (settings-inventory §Controller); player can rebind any action, stick role, deadzone and cursor speed.
  - Saved **per controller GUID** (`SDL_JoystickGetGUIDString`) in `$XDG_CONFIG_HOME/realmrun/controllers/<guid>.toml`:
    our own minimal TOML-subset (no TOML library) — top-level `version=1`, `guid=`, `sdl_mapping=`, `layout_id=`
    then the `[layer0]`/`[layer1]` action bindings. Written atomically (temp file + `rename`); the reader is
    tolerant (unknown top-level keys are preserved for forward-compat, a corrupt/missing file falls back to
    `claw-default`). Loaded on hotplug — the seat manager uses the per-GUID layout.
  - **Reset to default** per controller: removes the override file → `claw-default` + gamecontrollerdb mapping.
  - Touch and mouse stay active at all times (also inside the mapper, which is fully operable by touch/mouse);
    a binding conflict or an unmapped "Back" can never lock the player out (Esc / touch always exits the mapper).
- On-screen keyboard: SDL_StartTextInput for name entry.

## Player/seat manager – local co-op without split screen (D-017)
- **Seat** = one human player: name, faction/side, colour, bound controller(s) (instance id while connected,
  GUID + serial if SDL reports one for re-binding), optional per-seat layout override on top of the per-GUID
  layout (D-014; needed when two identical pads share a GUID). 1–6 seats; AI sides need no seat.
- **Routing** (input layer → seat manager → game): every input event carries its source. The seat manager forwards
  it only if it comes from (a) a controller bound to the active seat, or (b) a shared class (touch, mouse,
  keyboard, if selected in `input=`) – shared devices always act for the active seat. Controllers of other seats
  are dropped (default `seat_inactive_input=ignore`) or limited to read-only actions (`readonly`: cursor/info
  panels, no orders). Unbound controllers: a button press during seat setup or a claim prompt binds them.
- **Turn hand-over**: on turn start the game asks the seat manager to activate seat N → swap cursor (position +
  colour/style per seat), load seat N's controller layout, show a player banner in the side colour
  ("<name>'s turn – press any button"). Any button on seat N's controller (or a shared device) dismisses it and
  takes control. Hand-over is an event → one redraw, no polling (D-016).
- **Hotplug/disconnect**: active seat's controller removed → pause (no game input, timers stopped) + prompt:
  reconnect, claim with another controller, or continue on shared touch/mouse/keyboard. Reconnect matches GUID +
  serial, else asks "press a button to claim seat N". Disconnect of a waiting seat → badge, prompt at its turn.
  Lock-out guard (D-015) still applies: touch/mouse can always reach the prompt and options.
- **Simultaneous phases** (if the original has them for hotseat): input is routed per seat by device, each seat's
  orders go to its own side; the single hardware cursor belongs to the shared devices, controller cursors of the
  other seats are drawn in seat colour. Exact behaviour pending spec (BACKLOG open questions).
- Network play out of scope (ROADMAP).

## Data/settings flow
installer → verifies user files (manifests/) → installs the full mod set (MODS.md, always on) → writes `realmrun.toml`
preset (data path, overlay always mounted, rules=Frontier.rul, all campaigns, codepatch_fixes=on,
640x480, nearest aspect-fit, event-driven redraw without fps cap (D-016), music on, controller layout) → launcher entry `realmrun --profile frontier`.

## T-M2-05 movie implementation (2026-10-30)

The movie modules live in `src/core/movie.{h,c}` and `src/core/movie_libav.c` because both are
SDL-free C11. The backend vtable supports synthetic tests without libav. `realmrun_movie_open()`
resolves a case-insensitive VFS path; `next()` fills caller-owned 640×480 indices and 768 RGB palette
bytes (aspect-fit nearest; original indexed colours or deterministic RGB332). Mark the whole frame
dirty on a delivered frame, schedule the next wake using `duration_ms`, forward any input to
`realmrun_movie_input()`, and pause while hidden. There is no internal timer/thread or fps cap.
Native-rate mono/stereo s16 audio is delivered synchronously to an optional sink; the consumer
must queue/resample it for its device and discard pending audio on skip/close. The scaffold SDL
loop does not yet select clips; this is the reusable player/sink API for the future screen layer.

CMake uses pkg-config **include flags only**, or `REALMRUN_LIBAV_INCLUDE_DIR`; it never imports
libav link targets/flags. `REALMRUN_HAVE_LIBAV_HEADERS=OFF`, missing/incompatible headers, and
cross compilation produce a stub (`E_UNSUPPORTED`). Runtime loading uses the exact header major
sonames (`.so.N` / `.N.dylib`), checks all three version functions and every required symbol, forces
the `smk` demuxer and opens only `smackvid`/`smackaud`. Other codecs are rejected, including PCM
variants; only the first Smacker audio stream is played. No CLI/subprocess or third-party code is
included. **Size per D-019: 0 B bundled dependency payload**, plus our own small player/loader code;
the system libraries are loaded only during open/availability checks.

Decode is **streaming** (D-019): `open()` only probes the header and opens the codecs, so it is O(1)
in movie length — no whole-file read, no `/tmp` spool, and startup does not scale with intro length.
`next()` pulls and decodes lazily, reusing **one** `AVPacket` and **one** `AVFrame` allocated at open
plus about 1.13 MiB of fixed decoder-owned storage (the caller supplies the framebuffer). The one
unavoidable allocation during playback is libav's own: the public FFmpeg APIs refill the refcounted
buffers those two objects own per frame — **our** code never allocates after open. avformat owns its
bounded buffered I/O over the resolved path, so RAM never holds the complete movie. Bounds are
640×480 source pixels, eight streams, 8 MiB per packet, 65536 audio frames per chunk, and 192 kHz
mono/stereo audio; limits fail gracefully. Startup/RSS/device sign-off still need L2/L4-perf
validation; no original video was used in implementation. Open policy choices are recorded as (?)
questions in HANDOFF-LOG.

`config.enabled=-1` defaults to auto: known physical RAM ≤1 GiB disables movies; unknown RAM does
not. `config.ram_bytes` can supply the probe/budget result (including a cgroup limit); zero queries
`sysconf`. `enabled=1` overrides low-RAM mode, `enabled=0` disables; `REALMRUN_NO_MOVIES=1` always
wins. Unavailable/disabled playback returns `E_UNSUPPORTED` before attempting the VFS lookup.

## Resource budget (D-019 — low-end ARM64 target; initial targets, verify)
Reference device: **Khadas VIM1S** (Amlogic S905Y4, 4× Cortex-A35, Mali-G31 MP2, GLES 2/3 only, 2 GB RAM,
KMSDRM). The engine must run well here, not only on the Claw. All numbers below are **bot proposals / initial
targets to verify** at L4-perf (proxy) and L5b (real device), then tuned once measured.

| metric | budget | basis |
|---|---|---|
| RSS steady (menu/idle), 640×480×8 | ≤ 64 MiB | 8bpp fb ~300 KiB + one RGBA staging ~1.2 MiB + one streaming texture ~1.2 MiB (GPU) + SDL2/libc + loaded UI art |
| RSS peak (large scenario) | ≤ 128 MiB | + map/scenario, unit/city art, audio buffers; leaves headroom for OS/compositor on 2 GB |
| binary size (engine, stripped) | ≤ 2 MiB | C11, SDL2 dynamically linked; no C++/MFC runtime |
| Smacker libav* | **system/distro, `dlopen`, not in our release** (LEGAL §5) | libavformat + libavcodec (+libavutil); a bundled minimal build is an open LGPL question, not the plan |
| CPU, idle on map | ≈ 0 % of one A35 core | D-016: blocked in SDL_WaitEvent, no presents |
| CPU, map scroll | ≤ 25 % of one A35 core | one present per input, nearest scale, upload changed region |
| CPU, AI turn | ≤ 1 A35 core, ≤ 2 s/turn typical | single-threaded, leaves 3 cores free; bound later by M6 |
| GPU | 1 streaming 640×480 texture, present only on change | palette→RGBA on the CPU (convert + upload dirty rects, whole frame on palette change); a GLES2 shader would need a separate backend (not planned); 0 presents/s idle |
| startup → main menu | ≤ 2 s | |
| scenario load | ≤ 3 s | |

Measured with `realmrun --stats` (frames presented, uploads, wakeups/s; RSS VmHWM; getrusage CPU). Turn-based, so
most of the time nothing changes on screen: idle ≤1% CPU and no GPU work (no presents), scrolling/animations redraw
only on input or the original's timer cadence (S-M2-01), no fixed frame rate, hidden window ≈0% CPU. Each new
third-party dependency must be justified with its on-disk/RSS size.

**Measured binary sizes (T-M7-03b / BACKLOG 22):** Stripped binaries under `MinSizeRel` vs `Release`: x86_64 engine is 162,808 B (MinSizeRel) vs 285,648 B (Release); aarch64 cross `realmrun-scn` is 133,592 B (MinSizeRel) vs 199,096 B (Release). Both comfortably satisfy the ≤ 2 MiB budget; MinSizeRel is retained as the packaging default per D-019.

**Harness (T-E-05 / BACKLOG 0).** `tools/perf-budget.sh` is the box/headless slice (T-E-05a + T-E-05b + T-E-05c).
It builds MinSizeRel into its own build dir, strips a copy of each engine/CLI binary, and **asserts** the budgets
that are meaningful without a display or the real board: the **stripped engine (`realmrun`) ≤ 2 MiB**, the **peak
RSS (`ru_maxrss` via a tiny `fork`/`wait4` helper `tools/rss_run.c`) ≤ 128 MiB** of headless runs on **synthetic
inputs only** (`realmrun-probe`, `realmrun-scn --turns` on a synthetic scenario built by `tools/perf_mkscn.c` from
the S-M4-01 format constants — never game data, `realmrun-ui --menu`, and `realmrun --probe` under dummy SDL
drivers, informational), and **(T-E-05b) the average AI turn wall time ≤ 2 s** on a larger synthetic scenario run
with `realmrun-scn --ai-sides ALL --ai-difficulty 3` (several active sides played by the baseline AI, several
cities producing stacks the AI routes/captures). **(T-E-05c)** layers session-level diplomacy onto the identical
T-E-05b workload — `realmrun-scn --ai-sides ALL --ai-difficulty 3 --diplomacy` on the same synthetic scenario,
the same side-turn count (`--ai-turns`) — and **asserts the same two budgets** (avg AI turn ≤ 2 s, peak RSS ≤ 128
MiB) under distinct `ai_diplo.*` keys; runs by default, opt out with `--no-diplomacy`. It emits a machine-readable
`key=value` summary and exits nonzero on a breach; `--arch arm64` adds a cross build run under qemu-aarch64
(informational — qemu RSS/timing is not A35). Opt-in ctest `perf` (SKIP 77 unless `REALMRUN_TEST_PERF=1`), like
`test_package.sh`.

The AI-turn wall budget **can** be asserted here (unlike startup/scenario-load) because the AI turn is **pure C11**
— the headless `realmrun-scn` loop runs the real baseline AI, movement and path finder with no SDL — so its wall
time is a genuine CLI-measurable property. It is a **fast-box regression bound**: the box is not a Cortex-A35, so
passing here is necessary-not-sufficient, and the real A35 AI-turn sign-off still belongs to L4-perf/L5b. Per-turn
timing is not exposed by the CLI, so the asserted figure is the **average** (total wall ÷ AI side-turns; with
`--ai-sides` covering every active side each side-turn is an AI turn, and the synthetic scenario has no combat so
no side is eliminated and all turns run). It still does **not** measure the **startup → menu / scenario-load**
wall budgets (SDL-engine-on-A35 properties, not these CLI proxies), **steady-state idle RSS** (needs the running
engine + `--stats` sampled over time), **CPU %** under A35-class cgroup limits, or **GPU/GLES** present counts.
Those higher layers are L4-perf (the cgroup ARM64 VM, next below T-E-05) and L5b (the real VIM1S), per
MASTER-PLAN §3 and `docs/VIM1S.md`.

## T-M3-03 UI engine implementation (2026-10-31)

The `ui/` layer in the tree above is implemented as its own CMake library `src/ui/` (target `realmrun_ui`),
linked onto `realmrun_core` exactly like the other core modules — **pure C11, no SDL**, so it builds and is
unit-tested without a display (the SDL glue that pushes its 8-bit framebuffer to a texture stays in
`src/platform`, D-010/D-019 video path). It is driven entirely by `docs/FORMATS.md` §"Tail layout tree
(S-M3-01b)" on top of the T-M3-02 `src/core/sage_res.*` reader.

Files: `ui_screen.c` (blob-chain walk + 44-B node class-switch parse + containment tree + clamp + hit-test),
`ui_stack.c` (screen stack), `ui_render.c` (framebuffer renderer), `ui_input.c` (pointer + focus routing);
public API in `ui.h`. **Allocation-light** (D-019): the engine heap-allocates nothing — screens and nodes live
in fixed pools inside the caller-allocated `realmrun_ui` context (~1.8 MiB; allocate once on the heap/static, not
a small stack), and it borrows the parsed `realmrun_sage_res` plus its backing bytes (no copy). All multi-byte
decoding uses explicit little-endian byte shifts (ARM64-safe, qemu-aarch64 tested).

What is **fact-driven vs deferred**: screens are the single-record (`nrec==1`) framed sections walked with no
recsize cap; the 44-B base node exposes class/id/font-id and a class-switched rect (only the two column maps the
spec proves — class 1 → cols 9,10; class 19/default → cols 5,6), with all other columns kept raw. Everything the
spec leaves (?) — the per-class field map, the parent/child encoding (done via a documented rect-containment
heuristic in one function), the variable inline-payload framing (default 44-B stride; a pluggable policy supplies
a length, never guessed), and node→string-pool/bitmap/font resolution (surfaced via render callbacks) — is left
open for **T-M3-04**, which wires the real menus/fonts (SDL_ttf) and resolves semantics by L3 Proton comparison.
Remaining (?) items are logged in `docs/research/HANDOFF-LOG.md`.

## T-M4-03 scenario map renderer (2026-10-31)

`src/core/map_render.{c,h}` renders a scrollable/zoomable viewport of a parsed scenario (`src/core/scenario.*`,
T-M4-02) into the same **8-bit indexed 640×480 framebuffer** the UI engine and video path use (D-008/D-019) —
**pure C11, no SDL, no per-frame heap**, so it unit-tests without a display. It consumes `docs/FORMATS.md`
§"Cell and table semantics (S-M4-01c)": tiles tinted by terrain class (+1) via the TERRCOL `u16` palette-index
ramps (class used as a **bounded** slot index — the class↔slot mapping is still spec-(?), so this is a documented
heuristic, not an assertion), fine shade by +0 graphic (or +2 area), +3/placement-table structure markers,
+9 road overlay; every table index is bounded before dereference and the opaque cell bytes stay untouched.
Scroll is pixel-space clamped to the in-map W×H extent (padding columns never drawn); a dirty flag feeds the
`src/core/redraw.*` scheduler so idle costs **0 presents** and a scroll/zoom repaints once per input (the D-019
"≤25 % of one A35 core on scroll" budget). The minimap nearest-blits the decoded STRAT_L/S (sharing the
framebuffer palette) or synthesises from terrain class when the BMP is absent, with a viewport rectangle and
click-to-jump. `tools/realmrun-mapview` is the SDL front-end (scroll/zoom/minimap-click, event-driven redraw)
with a **headless `--dump-ppm`** mode that needs no SDL for CI / owner L2. Rendering heuristics left open
(class→slot mapping, ramp-shade rule, +9 encoding, display palette source) are logged in
`docs/research/HANDOFF-LOG.md` for the L3 Proton compare in T-M4-04.

## T-M4-05 cities / production / turn loop (2026-10-31)

`src/core/city.{c,h}` + `src/core/game.{c,h}` are the runtime city/economy/turn layer on top of the
scenario reader (`src/core/scenario.*`, T-M4-02) and the stack/movement/fog layer (T-M4-04a) — **pure C11,
no SDL, no heap in the turn hot path** (the sole allocation is the per-side fog layer, made once at
`realmrun_game_init` and freed by `realmrun_game_free`). A city is read from the measured CITY.DAT record
fields (S-M4-01d: defence @160, level @166, income @167, style @168 < 4, owner @169, up to four produced
army-type tags @170..205); the per-army **build cost/turns are (?)** so they come from an injected
`realmrun_unit_lookup` (neutral placeholder default — never an original number). The game owns per-side
active/treasury state, the city table, the stack pool and the fog layer; the hotseat loop runs income →
production delivery (treasury-gated) → move-point reset → fog refresh on begin-turn and elimination →
next-active-side on end-turn, with a **pluggable victory hook** (default last-side-standing). Side id 0 is
NEUTRAL; players are the active nonzero SIDES slots (a documented engine mapping — the slot↔owner offset
stays spec-(?)).

**Save format (our own, versioned — NOT a Warlords format).** `realmrun_game_save`/`_load` serialise the
full game state to a self-describing little-endian blob, decoded with explicit byte shifts so it is
byte-identical on x86_64 and arm64 (the same convention as the record readers). Layout: 4-byte magic
`RRGS`, `u16` version (= 2), `u16` side count, `u32` turn, `i32` current side, then per side `u8 active` +
`i32 treasury` + `i32 mana`; the four `u64` rng words; the fog grid `u32 w,h` + the raw explored/visible bitsets; the
city table (`u16` count + fixed-size records carrying the economy fields, production state and the name /
army-tag strings verbatim); and the live stacks (`u16` used count + per-stack side/pos/move-type/unit
list, each unit `u16 move_points`, `u16 move_max`, `u8 kind`, `u8 hits_bonus`). **v2** (2026-11-08) added
the per-side `mana` pool and the per-unit W3CP F-13 `hits_bonus` — both runtime-only in v1. Older v1
blobs still load (clean migration: `mana` re-hydrates from the config's `start_mana` default,
`hits_bonus` defaults to 0) and re-save as v2; anything newer is rejected (`E_UNSUPPORTED`). The map is
**not** stored — it is re-attached from the scenario at load and its W×H validated
against the saved fog grid — and the non-serialisable callbacks (production lookup, victory hook, sight
radius) are re-supplied by the caller's config. A newer version is rejected (`E_UNSUPPORTED`); a
short/overrun blob is rejected (`E_TRUNCATED`) without over-reading. This is the engine's own save state
(ARCHITECTURE `formats/ … sav`), not the original `.SAV`; original-save import stays a separate future
task. T-M4-05a open items (production cost/turns numbers, other victory conditions, the SIDES
control-level enum, L3 parity) are logged in `docs/research/HANDOFF-LOG.md`.

### Headless session CLI (realmrun-owned output format)

`realmrun-scn DIR --turns N [--ai-sides LIST] [--ai-difficulty D]`
keeps its existing stdout and game-only simulation by default. Add `--diplomacy`
to use a game+diplomacy session: AI uses the same difficulty and shared caller
path scratch; each side ends through the session API. Each `  round ...` line
appends `, wars N`, counting unordered pairs with `1 <= a < b < side_count`
whose relation is WAR (neutral excluded, eliminated slots included). The count
is sampled after AI actions and before that side's end-turn. This is our own
CLI format, with no original-game output/parity claim.

`--save FILE` requires `--diplomacy` and writes the final session RRSV blob
after the run, including zero-turn runs. Same-seed runs are deterministic.
Serialization, open, write or close failure exits nonzero. Missing option values,
unknown options and flags outside `--turns` mode produce usage and fail.

`--load FILE` requires `--diplomacy` and resumes a prior `--save` blob: right
after `realmrun_session_init` on the scenario directory, the file is read fully
(bounded at 16 MiB — a resume file is caller/user-supplied input, not engine
output) and restored into the session via `realmrun_session_load` before the N
turns run, so the loop continues from the saved game/diplomacy/codepatch state
including the saved turn counter. `--load` and `--save` may name the same file
(the whole file is read into memory before any write starts). A missing,
oversized, corrupt or truncated file is a load failure, not a usage error: a
clear message on stderr and exit 1, with no stdout output. Without `--load` the
output is byte-identical to before this option existed. Because the printed
summary's side-turn count is per-invocation rather than cumulative, splitting a
run into `--save` then `--load --save` prints a different final line than one
continuous run with the same total turns (the turn count differs); the saved
blobs from the two paths are still byte-identical, and so are the printed
per-round lines once the counts are aligned.

## T-M6-05a SDL front-end session hookup (2026-10-31)

The SDL front-end can now play a scenario's session, not just the scaffold
frame. The policy lives in a new **pure-C11, no-SDL** module
`src/core/frontend_session.{c,h}` (`realmrun_core`), so it unit-tests headless;
`src/platform/sdl_loop.c` gains only a thin optional hook.

`realmrun_frontend_session` owns a `realmrun_scenario` handle + a live
`realmrun_session` (diplomacy on, built with the neutral-placeholder production
config) and the scrollable map viewport over it (`src/core/map_render.*`,
T-M4-03). It exposes exactly what the loop drives: **open** (open the scenario
directory, `realmrun_session_init` — or `realmrun_session_load` a save — and
build the render scene + display palette + one AI path scratch), **render** (draw
the current viewport into the caller's 8-bit indexed framebuffer, allocating
nothing — the D-019 per-frame budget), **end-turn** (one side-turn step mirroring
the headless sim: begin the current side's turn, run `realmrun_session_ai_turn`
when it is an AI side per the `ai_mask`, then `realmrun_session_end_turn`, which
advances `current` to the next active player), **scroll/zoom** (map-view mutators,
returning whether anything changed so the loop marks the frame dirty), and
**save** (write the session RRSV blob to a file). The only heap use is at open
(scenario buffers, minimap decode, the AI scratch); render/step/scroll allocate
nothing, and `_close` releases everything. The display palette is the STRAT_L/S
embedded palette when the scenario ships one (its indices share the framebuffer
palette with the TERRCOL ramps) else a deterministic synthetic spread — the same
choice `tools/realmrun-mapview` makes. A `--load` blob is read with a 16 MiB cap
(`REALMRUN_FRONTEND_LOAD_MAX`); a larger file is rejected up front.

`src/platform/sdl_loop.c` gets one optional field, `realmrun_sdl_loop_opts.session`
(a borrowed, forward-declared `realmrun_frontend_session *`). **NULL (the default)
keeps the loop byte-for-byte the old scaffold** — placeholder frame, no controller,
no gameplay input. Non-NULL: the loop takes the session's palette, sizes its map
viewport to the framebuffer, opens the first game controller, renders the map via
the glue on each present (through the existing dirty-rect texture-upload path —
still event-driven, no fps cap, zero CPU when idle, paused when hidden, D-016/
D-019), and treats input as gameplay. **End turn** = `Return`/`Keypad Enter`/`Space`
or the controller `Start` button; **scroll** = arrow keys / D-pad; **zoom** = `+`/`-`
or the shoulder buttons (the raw-button convention `tools/realmrun-mapview` already
uses). `Esc` / window-close still quit.

### Usage

```
realmrun --scenario DIR [--load FILE] [--save FILE] [--ai-sides LIST] [--ai-difficulty N]
```

Opens scenario directory `DIR`, starts (or `--load`s) a session and plays its map.
`--save FILE` writes the session on a clean quit; `--load`/`--save` without
`--scenario` is an error. With **no** `--scenario`, every existing invocation
(`--loop`, `--preset`, `--fullscreen`, `--stats`, …) is unchanged. `src/main.c`
opens the session, runs the loop, then (on a clean quit) saves and closes it; the
loop itself does no file I/O.

## T-M6-05b SDL front-end AI sides (2026-11-01)

The SDL front-end session gains selective AI control and turn auto-advance:
`src/main.c` gains `--ai-sides LIST` (comma list of 1-based side numbers, e.g. `2`
or `1,2`, or `none` for pure human hotseat, validated against scenario side
count `REALMRUN_GAME_MAX_SIDES` (8), requiring `--scenario`) and `--ai-difficulty N`
(integer 1..3 per `REALMRUN_AI_DIFFICULTY_MIN`..`MAX`, overflow-safe,
requiring `--scenario`), feeding `frontend_session`'s `ai_mask` and `ai_difficulty`.

In `src/core/frontend_session`, `realmrun_frontend_session_end_turn` features an
**auto-advance** when an explicit AI mask was provided (`have_ai_mask == 1`):
- After a human end-turn, consecutive AI sides are stepped automatically
  (begin-turn → `realmrun_session_ai_turn` → `realmrun_session_end_turn`) until
  the current side is human.
- A hard bound of at most one step per side per call (tracked via a stepped
  bitmask) prevents looping forever and holds even when a side is eliminated
  mid-round (all-AI: exactly one round per end-turn input).
- Without an explicit `--ai-sides` mask (`have_ai_mask == 0`), `end_turn` retains
  the byte-unchanged hotseat stepping behaviour (advancing exactly one side per
  input). Pure human hotseat can also be selected explicitly via `--ai-sides none`.

**Quick-save**: pressing `F5` writes the session blob to the `--save` path if one
was provided on the command line via `realmrun_frontend_session_save_file`. When no
`--save` path is given, pressing `F5` is a safe no-op.

No new args => behaviour byte-unchanged.

The AI combat model, production costs and victory condition are the documented
neutral placeholders (S-M4-01d / D-012), not original Warlords numbers. Open (?)
items — richer input routing through the controller **action mapping** layer
(the end-turn button is a direct binding for now), rendering live stacks/fog over
the terrain, and an on-screen turn/side HUD — are logged in
`docs/research/HANDOFF-LOG.md`.

## S-M6-05 / T-M6-05c: Front-end play HUD (realmrun-own, provisional) (2026-11-01)

Specification and implementation for **T-M6-05c** (full detail in [`docs/FRONTEND-HUD.md`](FRONTEND-HUD.md)).
This implements realmrun's **own provisional** in-game HUD layout for the playable front-end session
(`src/core/frontend_session.{c,h}`, T-M6-05a), enabling playable testing without UI decisions.
This is **NOT** a description of the original game's UI layout; **S-M3-02** remains open for original-look screens.

Architectural highlights:
- **Module placement (`src/ui/hud.{c,h}` in `realmrun_ui`)**: Pure-C11, no-SDL view-model and procedural
  renderer compiled into `realmrun_ui` (reusing `src/ui/diplo_report.h`); `realmrun_platform`, `realmrun`,
  and `test_hud` link `realmrun_ui`.
- **Turn lifecycle in `frontend_session`**: `realmrun_game_begin_turn` runs when a side's turn **starts**
  (at fresh `open` for the initial side and immediately after each `realmrun_session_end_turn` advances
  `current`), not at end-turn time, so fog, stack move points, and city income are fresh while a human
  views the HUD; AI sides keep `begin_turn -> session_ai_turn -> session_end_turn` (`step_ai_side` and the
  non-AI branch drop their own pre-step `begin_turn`); `--load` restores the already-begun turn state as-is
  so `save -> --load -> save` remains byte-identical (cross-CLI save boundary marked **(?)**).
- **Turn/side HUD strip (640x20)**: Top border at `x=0, y=0, w=640, h=20` in the 640x480 8bpp
  framebuffer (`map_dst_x`, `map_dst_y` in config, default `0, 0`; offset viewport `dst_y=20` marked
  **(?)**). Procedural drawing only with `hud.c`'s own `static` shape/pip helpers (matching
  `seat_overlay.c:draw_icon`: `0` square, `1` triangle up, `2` diamond, `3` circle, `4` plus, `5` X) and
  a built-in 5x7 uppercase bitmap font (case-folding `'a'..'z'` to `'A'..'Z'`, covering space, `'0'..'9'`,
  `'A'..'Z'` incl. `'B'`/`'F'`, and punctuation `. ( ) : [ ] ! ? - + /`). Uses a realmrun-own
  `side_colour[0..7]` palette-index table in `realmrun_hud_config` (zero-init safe defaults: `ink==bg`
  falls back to `255/0`, `ink==frame` to `ink^255`). Displays `game.turn`, side ID (`SIDE %d`), side
  colour swatch + procedural icon for human sides only (`ai_mask` bit clear; true `realmrun_seats`
  seat-number binding deferred to **T-M4-06** **(?)**) vs `AI` text marker for AI sides, and treasury
  (`sides[current].treasury`). Event-driven dirty-rect rules (D-016/D-019): 0 dirty rects / 0 presents idle.
- **Live stack markers over terrain**: Iterates `session.game.stacks` for live stacks
  (`used != 0 && count >= 1`), projecting via `realmrun_map_view` + `(map_dst_x, map_dst_y)` and culling
  outside the viewport. Filtered via `realmrun_fog_visible` (`src/core/fog.h`; friendly always visible,
  foreign hidden when not visible, no ghost markers; allied shared sight **(?)**). Unit count `1..8`
  drawn by reusing `draw_pips`; move bar driven by `realmrun_stack_move_points(stack) > 0`.
  `realmrun_hud_select_stack(hud, fs, idx)` projects old/new tile rects via `fs` to emit dirty rects and
  draws corner brackets (`┌ ┐ └ ┘`).
- **Peace-offer UI & input table**: Built over `diplomacy.h` and `diplo_report.h`. Incoming peace offers
  for human sides are queued in ascending side order (`1..7`) with a per-turn `declined_peace_mask` in
  the view-model (cleared on turn/side change; persistent decline API marked **(?)**). Outgoing offer
  dialog cycles active WAR targets, computing `ire = realmrun_diplo_disposition(st, target_side, current_side)`
  and `band = realmrun_diplo_report_band(codepatch, ire)` (vanilla `realmrun_diplo_band` unless `F-03`).
  Actions come from keyboard keys and raw controller buttons (`realmrun_ctrl_button`) via an unambiguous
  modal-aware table (`Return`/`KP_Enter` = confirm in modal, end turn otherwise; `Space`/`Start` = end
  turn only when no modal; `Esc`/`B` = back; `'P'`/`Y` = open peace when no modal). Wired into
  `src/platform/sdl_loop.c` when `opts->session` is attached (`Esc` closes an open modal without quitting
  the loop). Seat routing deferred to **T-M4-06** (**(?)**).

## AI behaviour & diplomacy policy (`S-M6-02` / `T-M6-03`)

`src/core/ai.{c,h}` (`realmrun_ai_take_turn`, `realmrun_ai_diplo_policy`, and its 3-argument peace-only wrapper `realmrun_ai_peace_policy`, wired from `realmrun_session_ai_turn` in `src/core/session.c` after `realmrun_ai_take_turn` succeeds) implements the Medium/High-confidence parity targets from `docs/FORMATS.md` §"Original AI behaviour spec (S-M6-02)" (§9 Targets 1–7) across the three AI levels (`Knight = 1`, `Lord = 2`, `Warlord = 3`), while keeping unproven internal formulas explicitly documented as realmrun-own choices marked **(?)**:
- **Targeting, expansion pace & attack ratios (`S-M6-02` §9 Targets 1 & 5, superseding provisional `T-M6-03a/03b/03d`)**: With `cfg.diplo == NULL`, all non-owned cities (neutral + enemy) are valid targets; with `cfg.diplo` non-NULL, all levels `1..3` target only neutral or `WAR` cities and never attack `PEACE` or `ALLIED` stacks. Neutral-city expansion is paced per AI turn via `realmrun_ai_neutral_task_cap(difficulty)` (`Knight = 1`, `Lord = 2`, `Warlord = 0` unlimited, **(?)**), ensuring `Warlord >= Lord >= Knight` neutral expansion pace while allowing all levels to target `WAR` enemy cities. A neutral expansion task is counted only when the stack actually advances toward or attacks/captures that neutral city this turn, and at most one stack may claim a given neutral city per turn. Combat attack thresholds (`realmrun_ai_attack_strength_ratio`) require `attacker >= 2 * defender` at `Knight` (`d1`) and `attacker >= defender` (`1:1`) at `Lord`/`Warlord` (`d2`/`d3`, **(?)**).
- **Three-pass order-independent diplomacy policy (`S-M6-02` §9 Targets 1–4, `T-M6-03e` / `T-M6-03f`)**: `diplo_policy_impl` evaluates sides `1 .. diplo->side_count - 1` in three sequential passes so peace resolution, shared-enemy alliance evaluation, and war declarations are independent of rival side-index ordering:
  - **Pass 1 — Peace accept/offer on `WAR` pairs (`S-M6-02` §9 Target 4, `T-M6-03e`, all levels `1..3`)**: An AI `side` accepts a pending peace offer (`realmrun_diplo_peace_offer_pending(diplo, m, side)`) when own ire toward `m` is in band `<= REALMRUN_AI_PEACE_IRE_BAND_MAX` (`1`, ire `< 10`, **(?)**); otherwise, if still at war, it offers peace (`realmrun_diplo_offer_peace`) when own ire is in band `<= 1` OR `m`'s strength (`cities + live army units`) is at least `REALMRUN_AI_LOSING_RATIO` (`2`, **(?)**) times `side`'s. Pairs that began the call at `WAR` are recorded in `was_war[m]` and skipped in Passes 2–3.
  - **Pass 2 — Alliance accept/offer on `PEACE` pairs (`S-M6-02` §9 Target 3, superseding provisional `ire < 5`)**: For each `m` that began the call at `PEACE`, an AI `side` accepts a pending alliance offer (`realmrun_diplo_offer_pending(diplo, m, side)`) only when own ire toward `m` is `0` (`<= REALMRUN_AI_ALLY_IRE_MAX = 0`, High confidence per `S-M6-02` §5 & §9 Target 3), calling `realmrun_diplo_ally`. Otherwise, if still at `PEACE`, it offers alliance (`realmrun_diplo_offer_alliance`) to `m` when own ire is `0` AND both `side` and `m` are at `WAR` with at least one common enemy `e` after Pass 1 (**(?)**).
  - **Pass 3 — War declaration & single-enemy war preference (`S-M6-02` §9 Targets 1 & 2, superseding provisional `d2/d3`-only war)**: At all levels `1..3` in `realmrun_ai_diplo_policy` (`realmrun_ai_peace_policy` remains peace/alliance-only), an AI `side` that is **not** already at `WAR` with any active/populated enemy (`!ai_has_active_war(g, diplo, side)`) declares war (`realmrun_diplo_declare_war`) on the first `m` (in ascending side order) that began the call at `PEACE` (never `ALLIED` or `was_war[m]`), is active/populated, is **not** itself already at `WAR` with any active/populated side (`!ai_has_active_war(g, diplo, m)`), has no peace offer pending in either direction, has own ire toward `m` in the top band (`>= REALMRUN_AI_WAR_IRE_BAND_MIN` = `8`, ire `>= 90`, **(?)**), AND has own strength (`cities + live army units`) positive and at least `REALMRUN_AI_WAR_RATIO` (`2`, **(?)**) times `m`'s, partitioning multi-side games into disjoint 1-on-1 war pairs (`1<->4`, `2<->5`, `3<->6`) rather than dogpiling an engaged side.
- **Post-peace rule without new saved state (?)**: `realmrun_diplo_state` and the RRDP/RRSV save format carry no round timestamp. Same-turn peace-to-war is prevented structurally because any `m` at `WAR` in Pass 1 is marked `was_war[m]` and skipped in Passes 2–3, and war is never declared while a peace offer is pending; previous-round peace-to-war is prevented without extra saved state by the hysteresis between peace (`band <= 1` or losing `1:2`, plus end-turn disposition recompute dropping the `+10` war term) and war (`band == 8` AND winning `2:1`). Deterministic (fixed ascending side order, no RNG), no heap, independent of fog.
- **W3CP `F-07` AI hero skill/spell upgrade weighting (`BACKLOG` 12f, `REALMRUN_CODEPATCH_F07` / `codepatch.ai-skills`)**: the upgrade weight and randomness helpers live in `src/core/codepatch_misc.h` (`realmrun_move_upgrade_weight`, `realmrun_warding_upgrade_weight` / `realmrun_warding_tier_from_bits`, `realmrun_caster_spell_upgrade_weight`, `realmrun_randomize_upgrade_weight` / `_roll`, tested in `tests/test_codepatch_misc.c`); `ai.{c,h}` keeps no duplicates.

