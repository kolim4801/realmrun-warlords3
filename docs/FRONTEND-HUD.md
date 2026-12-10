# Front-end play HUD (realmrun-own, provisional) — Spec S-M6-05

Authoritative specification for implementation task **T-M6-05c**.

> [!IMPORTANT]
> **Scope & Clean-room Discipline:**
> This document specifies **realmrun's own provisional in-game HUD layout** for the playable
> front-end session (`src/core/frontend_session.{c,h}`, T-M6-05a). It is **NOT** a description,
> recreation, or reverse-engineered specification of the original game's in-game screen layout.
> Spec **S-M3-02** remains open for original-look screens and SAGE layout trees.
>
> All rendering described here is **procedural only** into the native 640×480 8bpp indexed
> framebuffer (D-008, D-019). **No original game art, no PCX files, no SAGE fonts, and no bundled
> TTF fonts are used.** Every unknown, open engine choice, or parameter awaiting future parity
> measurement is explicitly marked with **(?)**.

---

## 1. Architectural Principles & Module Placement

1. **Clean-room, Own Provisional Design:**
   Designed from first principles to make `realmrun` interactively playable without blocked
   original-look SAGE UI dependencies (S-M3-02).
2. **Resource-First & Battery-First (D-016, D-019):**
   The HUD is completely event-driven. Framebuffer presentation occurs **only on state changes**
   (turn change, stack selection, dialog transition, or map scroll/zoom). When waiting for player
   input, exactly **0 dirty rects** are emitted and **0 presents** occur (zero CPU idle).
3. **Module Placement (`src/ui/hud.{c,h}` in `realmrun_ui`):**
   - The HUD view-model and procedural renderer live in **`src/ui/hud.h`** and **`src/ui/hud.c`**,
     compiled into the pure-C11, SDL-free **`realmrun_ui`** static library (`src/ui/CMakeLists.txt`).
   - Placing the HUD in `src/ui/` allows direct reuse of `src/ui/diplo_report.h`
     (`realmrun_diplo_report_band` and `realmrun_diplo_report_band_label`) alongside
     `src/core/frontend_session.h`, `src/core/controller.h`, `src/core/seat_overlay.h`, and
     `src/core/redraw.h`.
   - **CMake Linkage Requirement for T-M6-05c:**
     - `src/ui/CMakeLists.txt` adds `hud.c` to `realmrun_ui`.
     - `src/platform/CMakeLists.txt` (`realmrun_platform`) and root `CMakeLists.txt` (`realmrun`)
       must link `realmrun_ui` so `src/platform/sdl_loop.c` can include `../ui/hud.h` and call
       `realmrun_hud_*`.
     - `tests/CMakeLists.txt` (`test_hud`) links `realmrun_ui`.
4. **Redundant Identity & Accessibility (D-017, COUCH-COOP-PLAN §6):**
   Side colour is accompanied by explicit text labels (`SIDE 1`..`SIDE 7`, `H` vs `AI`) and, for
   human sides, a non-colour procedural icon shape. Colour is never the sole indicator.

---

## 2. Turn / Side HUD Strip

### 2.1 Geometry & Viewport Placement

The HUD strip occupies the top 20 rows of the native 640×480 8bpp indexed framebuffer:

```
(0,0) +---------------------------------------------------------------+ (639,0)
      | T:01   [Swatch+Icon] SIDE 1 H        G:150     [!] [P]PEACE   |  Height: 20 px
(0,19)+---------------------------------------------------------------+ (639,19)
      |                                                               |
      |                     MAP VIEWPORT (640x480 at dst 0,0)         |
      |                                                               |
```

- **Strip Bounding Box:** `x = 0`, `y = 0`, `w = 640`, `h = 20` pixels (`REALMRUN_HUD_STRIP_H = 20`).
- **Map Viewport Origin (`map_dst_x`, `map_dst_y`):**
  - `realmrun_map_render` takes destination coordinates `(dst_x, dst_y)` at render time rather than
    storing them in `realmrun_map_view`; `realmrun_frontend_session_render` renders at `(0, 0)` today.
  - `realmrun_hud_config` and `realmrun_hud_view_model` store `map_dst_x` and `map_dst_y` (defaulting
    to `0, 0` on zero-init). In T-M6-05c, the HUD strip overlays rows `y = 0..19` on top of the
    `(0, 0)` map render. Shrinking the map viewport to `640×460` at `map_dst_y = 20` so top-row tiles
    are never covered by the strip remains an open layout refinement **(?)**, supported without API
    changes via `cfg.map_dst_x` / `cfg.map_dst_y`.
- **Background & Border:**
  - Background fill: `hud->bg` palette index (default `0`).
  - Bottom dividing line: 1-pixel horizontal rule at `y = 19` (`x = 0..639`) in `hud->ink` (default `255`),
    or `hud->frame` with `hud->ink` inner line.

### 2.2 Content Elements, Side Colours & Seat/AI Markers

Across the 640-pixel width, the strip is divided into four functional zones:

| Zone | X Span | Elements | Data Source |
|---|---|---|---|
| **Turn Counter** | `x = 4..76` | Text `"T:%02d"` (e.g. `T:01`, `T:42`, `T:999`) | `fs->session.game.turn` (1-based round counter) |
| **Side & Role** | `x = 84..316` | - Side colour swatch (12×12 px at `y = 4`)<br>- Human icon shape (inside swatch) OR AI marker<br>- Text `"SIDE %d H"` or `"SIDE %d AI"` | - `fs->session.game.current` (`1..7`)<br>- `hud->side_colour[side]` (`0..7`)<br>- `fs->ai_mask` bit `(1u << side)` |
| **Economy / Gold** | `x = 324..444` | Text `"G:%d"` (e.g. `G:150`, `G:0`, `G:-25`, or `G:--` if invalid side) | `fs->session.game.sides[current].treasury` |
| **Status / Hints** | `x = 452..636` | - Pending incoming peace badge `"[!]"` (when `peace_pending != 0`)<br>- Transient status `"NO TARGETS AT WAR"` OR hint `"[P]PEACE"` | - `realmrun_diplo_peace_offer_pending`<br>- `hud->no_war_targets_notice` |

#### Realmrun-Own Side Colour Table (`side_colour[0..7]`)
- `realmrun_frontend_session` does not own a `realmrun_seat_overlay` or `realmrun_seats` instance
  (and `realmrun_seat_overlay_seat_colour` only covers registered human seats, returning `-1` for AI
  and neutral sides).
- The HUD therefore defines its **own** per-side palette-index lookup table
  `uint8_t side_colour[REALMRUN_GAME_MAX_SIDES]` in `realmrun_hud_config` and
  `realmrun_hud_view_model` covering **all sides `0..7`** (`0` = neutral, `1..7` = player sides, whether
  human or AI).
- **Default Provisional Table (?):** When `cfg == NULL` or when all 8 bytes of `cfg->side_colour`
  are `0` (zero-initialized config), `realmrun_hud_init` populates:
  ```c
  static const uint8_t REALMRUN_HUD_DEFAULT_SIDE_COLOURS[REALMRUN_GAME_MAX_SIDES] = {
      1, /* side 0: neutral (dark grey in synth_palette) */
      2, /* side 1 */
      3, /* side 2 */
      4, /* side 3 */
      5, /* side 4 */
      6, /* side 5 */
      7, /* side 6 */
      8  /* side 7 */
  };
  ```
  (Indices `1..5` match the bright distinct overlay entries in `frontend_session.c`'s `synth_palette`;
  mapping to scenario `SIDES` colour tags awaits S-M3-02 / S-M4-01d **(?)**.)

#### Side ID, Human vs AI Marker, and Seat Icon Deferral (T-M4-06)
- **No `seats` Table in `frontend_session` Yet:**
  `realmrun_frontend_session` currently tracks human vs AI sides solely via `fs->ai_mask` (bit `s` set
  $\Rightarrow$ side `s` is AI; bit `s` clear $\Rightarrow$ side `s` is human). It does not yet own a
  `realmrun_seats` table mapping human sides to `player 1..6` seat numbers (wiring turn-bound seats
  into the turn loop is task **T-M4-06**).
- **Side Identifier:**
  The HUD strip always displays the 1-based **side ID** (`"SIDE %d"`, `1..7`), never an unbacked `P%d`
  seat number.
- **Human vs AI Visual Distinction:**
  Let `is_ai = (fs->ai_mask & (1u << side)) != 0`.
  - **Human Side (`is_ai == 0`):**
    1. Draws the 12×12 side colour swatch filled with `hud->side_colour[side]` and framed with 1px
       `hud->frame`.
    2. Draws a 1-based procedural **seat icon shape** centered inside the swatch (with a `hud->frame`
       backing box and `hud->ink` foreground) using `realmrun_seat_overlay_icon_for(side)` as the
       provisional shape selector until true `realmrun_seats` player numbers are wired in **T-M4-06**
       (marked **(?)**).
    3. Draws text `"SIDE %d H"`.
  - **AI Side (`is_ai != 0`):**
    1. Draws the 12×12 side colour swatch filled with `hud->side_colour[side]` and framed with 1px
       `hud->frame`, **without** a human seat icon shape inside.
    2. Draws text `"SIDE %d AI"`.

### 2.3 Procedural Drawing Helpers & 5×7 Bitmap Font

#### Static Procedural Drawing Helpers
The drawing helpers in `src/core/seat_overlay.c` (`fb_fill`, `fb_px`, `fb_frame`, `draw_icon`,
`draw_pips`) are `static` to `seat_overlay.c` and are not exported. To keep `src/core/seat_overlay.{c,h}`
untouched, **`src/ui/hud.c` implements its own `static` procedural drawing helpers** using the exact
same integer-only, `libm`-free algorithms and `REALMRUN_OVERLAY_ICONS` (`6`) shape mapping as
`seat_overlay.c`:

- **Icon Shapes (`shape % 6`, matching `seat_overlay.c:draw_icon`):**
  - `0` (`realmrun_seat_overlay_icon_for(1)`): **Filled square** (`on = 1`)
  - `1` (`realmrun_seat_overlay_icon_for(2)`): **Triangle up** (`on = ax <= (yy + r) / 2`)
  - `2` (`realmrun_seat_overlay_icon_for(3)`): **Diamond** (`on = (ax + ay) <= r`)
  - `3` (`realmrun_seat_overlay_icon_for(4)`): **Circle** (`on = (xx * xx + yy * yy) <= r * r`)
  - `4` (`realmrun_seat_overlay_icon_for(5)`): **Plus / cross** (`on = (ax <= r / 3) || (ay <= r / 3)`)
  - `5` (`realmrun_seat_overlay_icon_for(6)`): **X** (`on = (ax - ay <= 1 && ay - ax <= 1)`)
- **Other Static Primitives in `src/ui/hud.c`:**
  - `hud_fb_fill(fb, x, y, w, h, idx)`: Clipped axis-aligned rectangle fill.
  - `hud_fb_px(fb, x, y, idx)`: Clipped single pixel write.
  - `hud_fb_frame(fb, x, y, w, h, idx)`: Clipped 1-pixel inner border.
  - `hud_draw_pips(fb, x, y, w, n, idx, backing)`: Centered row of `n` small `1×1` or `2×2` squares
    over a `backing`-coloured bar (used for stack unit counts).

#### Built-in 5×7 Uppercase Bitmap Font
To render all HUD strip text and peace dialog strings without external font assets:
- **Metrics:** 5 columns × 7 rows per glyph (`uint8_t rows[7]`, bits `4..0` per row), 1-pixel horizontal
  advance gap (6 px per character cell), 2-pixel vertical line gap (9 px per line).
- **Case-Folding Rule:**
  Before looking up a byte `c`, lowercase ASCII `'a'..'z'` is folded to uppercase `'A'..'Z'`
  (`if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));`). This ensures mixed-case strings from
  `realmrun_diplo_report_band_label(band)` (`"Calm"`, `"Cordial"`, `"Guarded"`, `"Uneasy"`, `"Wary"`,
  `"Irritated"`, `"Resentful"`, `"Belligerent"`, `"Hostile"`) render completely in uppercase.
- **Complete Required Glyph Set (48 entries):**
  - Space: `' '` (all rows `0`)
  - Digits (10): `'0'` .. `'9'`
  - Uppercase ASCII letters (all 26): `'A'` .. `'Z'` (explicitly including `'B'` for `"Belligerent"`,
    `'F'` for `"OFFER"` / `"Resentful"`, `'C'`, `'D'`, `'E'`, `'G'`, `'H'`, `'I'`, `'L'`, `'M'`, `'N'`,
    `'O'`, `'P'`, `'R'`, `'S'`, `'T'`, `'U'`, `'W'`, `'Y'`, and the remaining uppercase letters so any
    ASCII word can be drawn).
  - Punctuation (11): `':'`, `'.'`, `'('`, `')'`, `'['`, `']'`, `'!'`, `'?'`, `'-'`, `'+'`, `'/'`.
  - Any byte outside this set renders as `' '` (blank 6 px advance).

### 2.4 Dirty-Rect Rules (D-016, D-019)

- `realmrun_hud_view_model` caches the strip-visible state:
  `turn`, `current_side`, `gold`, `is_ai`, `peace_pending`, `no_war_targets_notice`.
- When `realmrun_hud_sync(hud, fs)` detects a change in any cached strip field, it marks dirty the
  strip rectangle:
  `{ x = 0, y = 0, w = 640, h = 20 }` (forwarded to `hud->redraw` via `realmrun_redraw_mark_rect` if
  non-NULL).
- When `realmrun_hud_sync(hud, fs)` is called repeatedly with unchanged session state: **0 dirty rects
  are emitted** and `realmrun_hud_sync` returns `0`.

### 2.5 Turn Hand-Over Banner & TURN.PCX Art (T-M4-06 slice 2 + recon 2026-11-08)

While `realmrun_frontend_session_banner_up(fs)` is 1, `realmrun_hud_render` paints the hotseat
privacy hand-over banner. The **D-017 procedural band stays leading**: a solid
`{ x = 120, y = 180, w = 400, h = 120 }` band (`bg` fill + side-colour/ink frames, `TURN n`,
`NOW PLAYING`, `PLAYER`, `[ENTER] BEGIN TURN`) is always drawn first — it is both the privacy
underlay and the complete fallback when no art is available.

- **Art source:** `PICTS/TURN.PCX` from the install, read once at session open in
  `src/platform/sdl_loop.c` via `realmrun_vfs_read_file` on the session's data VFS
  (case-insensitive request `"picts/turn.pcx"` — the hardcoded path is the durable fallback) and
  decoded with `realmrun_pcx_decode`. SDL/IO stays in the platform layer; `realmrun_ui` remains
  SDL-free (borrowed pointers only). A missing/undecodable file leaves the art `NULL` — the
  zero-init-safe `realmrun_hud_config` fields `turn_art` + `session_palette` behave exactly like the
  `ink == bg` fallback rule.
- **Placement & blit:** new static `hud_fb_blit` (same int64-clamp conventions as `hud_fb_fill`)
  blits the decoded 8bpp indexes at the measured fixed origin `REALMRUN_HUD_TURN_ART_X/Y = (20, 53)`
  with the art's own extents (original measures 600×374), clipped per pixel at fb edges, over the
  band underlay and under the band text.
- **Palette mapping:** deterministic nearest-index mapping — a 256-entry LUT built at
  `realmrun_hud_init` maps each art palette RGB to the squared-distance-nearest session palette
  index, ties resolved to the **lowest** index. Without a session palette the blit copies raw art
  indexes.
- **Dirty rects:** a banner raise/dismiss transition now dirties the **union** of the procedural
  band rect and the art bounds (art at `(20, 53)` sized `width × height`), so a D-016 caller
  repaints everything the banner covered (`hud_mark_turn_banner_rect`).
- **Opaque blit, no transparency key** (`(?)` until L3-Proton-Compare): every art index is blitted;
  the ragged-edge transparency key, the three `cls = 19` text anchors, the RES `Sec 18 / Blob 13`
  → Section-0 `picts\` order/index screen→bitmap mapping, and any "original look" claim stay
  spec-blocked. No original asset ships (LEGAL §3/§4).

---

## 3. Live Stack Markers Over Terrain & Turn Lifecycle

### 3.1 Session Data Source (`src/core/stack.h`)

Army stacks are read from `fs->session.game.stacks` (`realmrun_stack_pool`).
Iterate all pool slots `0 <= i < REALMRUN_STACK_POOL`:
- **Live Stack Criterion:**
  A slot holds a live drawable stack iff:
  ```c
  const realmrun_stack *s = &fs->session.game.stacks.stacks[i];
  if (s->used != 0 && s->count >= 1) { ... }
  ```
  *(Note: `realmrun_stack_spawn` sets `used = 1` with `count = 0` before units are added; empty slots
  with `count <= 0` must be skipped.)*
- **Stack Attributes:**
  - `s->side`: Owning side (`0` = neutral, `1..7` = player sides).
  - `s->x`, `s->y`: Strategic map tile coordinates.
  - `s->count`: Unit count (`1 <= s->count <= REALMRUN_STACK_MAX_UNITS` [8]).
  - **Remaining Move Points:** Queried via `uint16_t mp = realmrun_stack_move_points(s);`
    (`src/core/stack.h` — returns the minimum `move_points` across `s->units[0..count-1]`, or `0` if
    empty/exhausted; `realmrun_stack` has no struct field named `move_points`).

### 3.2 Projection & Viewport Culling

Using `v = &fs->view` (`realmrun_map_view`, `src/core/map_render.h`) and the HUD's configured map
origin `(hud->map_dst_x, hud->map_dst_y)` (default `0, 0`):

$$\text{px} = (\text{int})(\text{tx} \times \text{v->tile\_px}) - (\text{int})\text{v->scroll\_x} + \text{hud->map\_dst\_x}$$
$$\text{py} = (\text{int})(\text{ty} \times \text{v->tile\_px}) - (\text{int})\text{v->scroll\_y} + \text{hud->map\_dst\_y}$$

- **Viewport Clipping / Culling Bounds:**
  Let `vp_x0 = hud->map_dst_x`, `vp_y0 = hud->map_dst_y` (always; markers under the strip rows
  `y = 0..19` are simply overpainted by the strip, which is drawn after the markers),
  `vp_x1 = hud->map_dst_x + v->view_w`, `vp_y1 = hud->map_dst_y + v->view_h`.
  If `px + (int)v->tile_px <= vp_x0` or `px >= vp_x1` or `py + (int)v->tile_px <= vp_y0` or
  `py >= vp_y1`, the stack tile lies outside the visible map area and is culled.
  *(Render order also ensures `realmrun_hud_render` draws stack markers first, then the top HUD strip,
  then any active modal dialog on top.)*

### 3.3 Fog of War & Visibility Filtering (`src/core/fog.h`)

Visibility is enforced via `realmrun_fog_visible(&fs->session.game.fog, viewer, s->x, s->y)`:
- Let `viewer = realmrun_frontend_session_current_side(fs)`.
  1. **Friendly Stacks (`s->side == viewer`):** Always visible and drawn when inside the viewport.
  2. **Foreign / Neutral Stacks (`s->side != viewer`):**
     - If `viewer >= 1 && viewer < fs->session.game.side_count`:
       Query `realmrun_fog_visible(&fs->session.game.fog, viewer, s->x, s->y)`.
       - Returns `1`: Tile is currently in sight this turn $\rightarrow$ **draw marker**.
       - Returns `0`: Tile is shrouded in fog $\rightarrow$ **suppress marker (do not draw)**.
     - If `viewer <= 0` (no active side / spectator fallback **(?)**): draw all live stacks.
  3. **Explored-but-Fogged Tiles:**
     Tiles with `realmrun_fog_explored == 1` and `realmrun_fog_visible == 0` do **not** show live or
     ghost stack markers (ghost markers ruled out for provisional clean-room simplicity **(?)**).
  4. **Co-op Allied Shared Sight (?):**
     Fog visibility is strictly per-side (`viewer` only). Shared allied fog in couch co-op stays
     marked **(?)**.

### 3.4 Procedural Marker Appearance (Side Colour, Pips & Move Bar)

Each visible stack marker is drawn inside its tile footprint `(px, py, tile_px, tile_px)` using
`colour = hud->side_colour[s->side & 7]`:

- **Small Zoom (`tile_px < 16`):**
  - Centered square/shield of size `ms = tile_px >= 6 ? tile_px - 2 : tile_px` at
    `(px + (tile_px - ms) / 2, py + (tile_px - ms) / 2)`.
  - Filled with `colour` and outlined with 1px `hud->frame` (when `ms >= 3`).
- **Standard / Large Zoom (`tile_px >= 16`):**
  - Centered banner box of size `ms = tile_px - 4` (clamped to `12 <= ms <= 20`).
  - Filled with `colour` and outlined with 1px `hud->frame`.
  - **Unit Count via Pips (reusing `hud_draw_pips`, no second font):**
    - Draws `s->count` (`1..8`) pips inside the banner using `hud_draw_pips`:
      - For `1 <= s->count <= 4`: one row of `s->count` pips (`hud->ink` on `hud->frame` backing).
      - For `5 <= s->count <= 8`: top row of `4` pips and bottom row of `s->count - 4` pips.
  - **Movement Status Bar:**
    - A 1-pixel horizontal bar along the bottom inner edge of the marker:
      - Drawn in `hud->ink` when `realmrun_stack_move_points(s) > 0` (stack can still move).
      - Drawn in `hud->frame` when `realmrun_stack_move_points(s) == 0` (movement exhausted).

### 3.5 Selected-Stack Highlight & `realmrun_hud_select_stack`

- `realmrun_hud_view_model` tracks `selected_stack_index` (`-1` when none) plus the cached tile
  coordinates `selected_stack_x` and `selected_stack_y` of that selection.
- **Visual Highlight:**
  When `selected_stack_index` names a live visible stack at tile `(tx, ty)`, 4 corner brackets
  (`┌`, `┐`, `└`, `┘`, arm length `min(3, tile_px / 3)` px) are drawn around the tile perimeter
  `(px, py, tile_px, tile_px)` in `hud->ink` (`255`).
- **`realmrun_hud_select_stack(hud, fs, stack_index)` Behaviour:**
  - Takes `const realmrun_frontend_session *fs` so it can look up `fs->session.game.stacks` and
    project tile rects via `fs->view` and `(hud->map_dst_x, hud->map_dst_y)`.
  - If `stack_index < 0 || stack_index >= REALMRUN_STACK_POOL`, or if `fs` is non-NULL and slot
    `stack_index` is not live (`!used || count < 1`), normalizes `stack_index = -1`.
  - If `stack_index == hud->selected_stack_index`, returns immediately (**0 dirty rects**).
  - Otherwise, if `fs` is non-NULL:
    - If an old stack was selected (`hud->selected_stack_index >= 0`), projects the old tile
      `(hud->selected_stack_x, hud->selected_stack_y)` through `fs->view` + `hud->map_dst_x/y` and
      marks that `tile_px × tile_px` rect dirty on `hud->redraw`.
    - If `stack_index >= 0`, caches `selected_stack_x = s->x`, `selected_stack_y = s->y`, projects the
      new tile rect, and marks it dirty on `hud->redraw`.
  - Updates `hud->selected_stack_index = stack_index`.

### 3.6 Turn Lifecycle Change in `frontend_session` (Required for T-M6-05c)

In T-M6-05a, `realmrun_frontend_session_end_turn` called `realmrun_game_begin_turn(g)` at the
*end-turn* step (`begin_turn -> ai_turn -> session_end_turn`), which meant that while a human player
viewed the map during their turn, `realmrun_game_begin_turn` had **not** yet executed for
`game.current` (leaving `game.fog` unrevealed on turn 1, stack move points unrefreshed, and turn-start
income/production unapplied).

**T-M6-05c updates `src/core/frontend_session.{c,h}` so `realmrun_game_begin_turn` runs when a side's
turn STARTS:**

1. **At `realmrun_frontend_session_open`:**
   - **Fresh scenario (`opts->load_path == NULL`):** Immediately after `realmrun_session_init`
     succeeds, call `realmrun_game_begin_turn(&fs->session.game)` for the initial `game.current` side.
     Thus when the first frame renders and `realmrun_hud_sync` runs, the starting side's fog is
     revealed, its stacks have full move points, and its turn-1 city income is in `treasury`.
   - **Loaded save (`opts->load_path != NULL`):** `realmrun_session_load` restores the saved session
     as-is without calling `realmrun_game_begin_turn` again, because a save produced by
     `realmrun_frontend_session_save_file` was written during an already-begun turn (after
     `begin_turn` ran for `game.current`). Calling `begin_turn` again on load would double-apply
     income/upkeep/production and break `save -> --load -> save` byte-identity.
2. **At `realmrun_frontend_session_end_turn(fs)`:**
   - The current side `side = g->current` already had `realmrun_game_begin_turn(g)` run when its turn
     started.
   - If `side` is an AI side (`(fs->ai_mask >> (unsigned)side) & 1u`), run
     `realmrun_session_ai_turn(&fs->session, fs->ai_difficulty, NULL, fs->scratch.buf ? &fs->scratch : NULL, &rep)`.
     *(AI sides therefore still execute the exact sequence `begin_turn -> session_ai_turn -> session_end_turn`.)*
   - Call `int winner = realmrun_session_end_turn(&fs->session);`, which runs elimination, evaluates
     victory, recomputes diplomacy (`realmrun_diplo_game_end_turn`), and advances `g->current` to the
     next active player side.
   - If the game continues (`winner < 0 && g->current >= 1 && g->current < g->side_count`),
     **immediately call `realmrun_game_begin_turn(g)`** for the newly active `g->current` side before
     returning `winner`.
   - **T-M6-05b auto-advance (when `fs->have_ai_mask` is set):** the existing `stepped_mask` loop
     stays, but its per-side step (`step_ai_side`) no longer calls `realmrun_game_begin_turn` itself:
     each step is `session_ai_turn -> session_end_turn -> (if the game continues) begin_turn` for the
     new `g->current`. So every side is begun exactly once, at the moment it becomes current, and the
     side the loop stops on (human, or an AI side already stepped this call) is already begun. The
     non-AI branch likewise drops its old `begin_turn` call. The one-step-per-side bound and the
     T-M6-05b tests (`tests/test_frontend_session.c`) remain valid; their expectations on `current`
     do not change, only when `begin_turn` runs.
3. **Save/Load Implication (?):**
   Because `frontend_session` now sits inside an already-begun turn while waiting for input (or saving
   on quit), a save written by `realmrun_frontend_session_save_file` records the state **post-`begin_turn`**
   for `game.current`, whereas headless `realmrun-scn --turns N --diplomacy --save` writes the state
   **post-`end_turn` / pre-`begin_turn`**. Within `frontend_session` itself, `save -> --load -> save`
   remains strictly byte-identical because `open` with `opts->load_path != NULL` does not re-run
   `begin_turn`. Whether the save format should eventually carry an explicit `turn_begun` flag to
   unify mid-turn front-end saves with between-turn CLI saves is noted as an open question **(?)**.

---

## 4. Peace-Offer UI & Input Mapping

### 4.1 Diplomacy API Foundation (`src/core/diplomacy.h`, `src/ui/diplo_report.h`)

- `realmrun_diplo_peace_offer_pending(st, s, m)`: `1` iff side `s` has a pending peace offer to `m`.
- `realmrun_diplo_offer_peace(st, s, m)`: sets directional `peace_offered[s][m] = 1`.
- `realmrun_diplo_accept_peace(st, a, b)`: sets symmetric `REALMRUN_DIPLO_PEACE` and clears pending
  offers both ways.
- `realmrun_diplo_relation_of(st, a, b)`: returns `REALMRUN_DIPLO_PEACE`, `_WAR`, or `_ALLIED`.
- `realmrun_diplo_disposition(st, s, m)`: returns cached disposition (ire) `d(s -> m)` in `0..100`.
- `realmrun_diplo_report_band(cfg, ire)`: returns ire band `0..8` (uses vanilla `realmrun_diplo_band(ire)`
  unless `cfg` enables W3CP `REALMRUN_CODEPATCH_F03`, where band `0` requires `ire == 0`).
- `realmrun_diplo_report_band_label(band)`: returns realmrun-own neutral band string (`"Calm"` .. `"Hostile"`).

### 4.2 Incoming Peace Offer Modal Prompt (Queueing & Per-Turn Decline Mask)

#### Per-Turn Declined-Offer Mask & Multi-Offer Queueing
Because `src/core/diplomacy.h` has no `decline_peace` mutator (`peace_offered[s][m]` stays `1` unless
peace is made, war is declared, or an alliance is formed), `realmrun_hud_view_model` maintains:
- `uint8_t declined_peace_mask`: bit `s` (`1u << s`) is set when the current side declines an incoming
  offer from side `s` during the current turn.
- **Mask Reset:** Whenever `realmrun_hud_sync` observes a change in `fs->session.game.turn` or
  `fs->session.game.current`, it clears `hud->declined_peace_mask = 0` and `hud->no_war_targets_notice = 0`.
- **Queueing in Ascending Side Order (`s = 1 .. side_count - 1`):**
  When the active side `current_side` is a **human side** (`(fs->ai_mask & (1u << current_side)) == 0`)
  and `hud->dialog.kind == REALMRUN_HUD_MODAL_NONE`, `realmrun_hud_sync` scans foreign sides `s` in
  ascending order `1 <= s < fs->session.game.side_count` (`s != current_side`, `sides[s].active != 0`):
  - If `realmrun_diplo_peace_offer_pending(&fs->session.diplomacy, s, current_side) != 0` and
    `(hud->declined_peace_mask & (1u << s)) == 0`, the modal opens for the **lowest such side `s`**:
    - `hud->dialog.kind = REALMRUN_HUD_MODAL_INCOMING_PEACE`
    - `hud->dialog.target_side = s`
    - `hud->dialog.selected_button = 0` (`[ ACCEPT ]` focused by default)
    - Marks the modal bounding box `{ 160, 150, 320, 160 }` dirty.
- **Advancing to Next Queued Offer on Accept / Decline:**
  - **Accept (`CONFIRM` with `selected_button == 0`):**
    Calls `realmrun_diplo_accept_peace(&fs->session.diplomacy, s, current_side)`. Then immediately
    scans ascending `s' > s` for the next pending, un-declined offer to `current_side`. If one exists,
    keeps `REALMRUN_HUD_MODAL_INCOMING_PEACE` open with `target_side = s'` and `selected_button = 0`;
    otherwise sets `hud->dialog.kind = REALMRUN_HUD_MODAL_NONE`. Marks modal + strip rects dirty and
    outputs `REALMRUN_HUD_RES_PEACE_ACCEPTED`.
  - **Decline (`CONFIRM` with `selected_button == 1`, or `BACK`):**
    Sets `hud->declined_peace_mask |= (uint8_t)(1u << s)`. Immediately scans ascending `s' > s` for the
    next pending, un-declined offer to `current_side`. If one exists, updates `target_side = s'` and
    `selected_button = 0`; otherwise closes the modal (`hud->dialog.kind = REALMRUN_HUD_MODAL_NONE`).
    Marks modal + strip rects dirty and outputs `REALMRUN_HUD_RES_REDRAW`.
  - **`hud->peace_pending` definition:** `1` iff some active foreign side `s` (`1 <= s < side_count`,
    `s != current_side`, `sides[s].active != 0`) has
    `realmrun_diplo_peace_offer_pending(&fs->session.diplomacy, s, current_side) != 0` **and**
    `(hud->declined_peace_mask & (1u << s)) == 0`; else `0`. `realmrun_hud_apply_action` recomputes
    `peace_pending` itself after Accept/Decline (before returning), so the next `realmrun_hud_render`
    already shows the updated `[!]` badge and a following `realmrun_hud_sync` emits no duplicate
    strip dirty rect when nothing else changed. `declined_peace_mask` resets to 0 when
    `game.current` changes.
    *(Adding an explicit `realmrun_diplo_reject_peace` in `diplomacy.h` remains marked **(?)**.)*

#### Incoming Modal Geometry & Visual Layout
- **Bounding Box:** `x = 160`, `y = 150`, `w = 320`, `h = 160` (`REALMRUN_HUD_INCOMING_MODAL_RECT`).
- **Frame:** Solid `hud->bg` fill, 2px outer border in `hud->side_colour[offering_side]`, 1px inner
  border in `hud->ink`.
- **Content:**
  - Header: `"PEACE OFFER"`
  - Offering side colour swatch + text: `"SIDE %d OFFERS PEACE."`
  - Buttons: `"[ ACCEPT ]"` (`selected_button == 0`) and `"[ DECLINE ]"` (`selected_button == 1`).
    Focused button is drawn with `hud->ink` fill and `hud->bg` text; unfocused button with `hud->bg`
    fill, 1px `hud->ink` border, and `hud->ink` text.

### 4.3 Outgoing "Offer Peace" Dialog & Exact Band Computation

#### Trigger & Preconditions
- Triggered when no modal is open (`hud->dialog.kind == REALMRUN_HUD_MODAL_NONE`) on a human turn by
  `REALMRUN_HUD_ACT_OPEN_PEACE` (`'P'` key or controller `Y` button).
- Scans foreign sides `m` in ascending order `1 <= m < fs->session.game.side_count` (`m != current_side`)
  and collects `hud->dialog.eligible_targets[0 .. eligible_count - 1]` where:
  1. `fs->session.game.sides[m].active != 0`
  2. `realmrun_diplo_relation_of(&fs->session.diplomacy, current_side, m) == REALMRUN_DIPLO_WAR`
  3. `realmrun_diplo_peace_offer_pending(&fs->session.diplomacy, current_side, m) == 0`
- **If `eligible_count == 0`:**
  Does not open a modal; sets `hud->no_war_targets_notice = 1`, marks the HUD strip dirty, and returns
  `*out_res = REALMRUN_HUD_RES_REDRAW` (strip renders `"NO TARGETS AT WAR"`).
- **If `eligible_count >= 1`:**
  Opens `hud->dialog.kind = REALMRUN_HUD_MODAL_OFFER_PEACE`, sets `eligible_index = 0`,
  `target_side = eligible_targets[0]`, `selected_button = 0` (`[ SEND ]`), marks the dialog rect dirty,
  and returns `*out_res = REALMRUN_HUD_RES_REDRAW`.

#### Exact Ire & Band Computation
For the currently selected target side `m = hud->dialog.target_side`:
1. **Disposition Direction (`d(target_side -> current_side)`):**
   ```c
   int ire = realmrun_diplo_disposition(&fs->session.diplomacy, m, current_side);
   ```
   This reads **target side `m`'s disposition (ire) toward `current_side`** (`disp[m][current_side]`,
   clamped `0..100`), matching the recipient side's attitude when evaluating peace. *(Showing
   `d(target -> current)` vs `d(current -> target)` is a documented realmrun-own choice **(?)**, pinned
   to `d(target_side -> current_side)`.)*
2. **Band Index (Vanilla `realmrun_diplo_band` Unless Codepatch `F-03`):**
   ```c
   int band = realmrun_diplo_report_band(fs->session.codepatch, ire);
   ```
   When `fs->session.codepatch` is `NULL` or `REALMRUN_CODEPATCH_F03` is off, this returns
   `realmrun_diplo_band(ire)` (`<5, <10, <15, <20, <30, <40, <60, <90, >=90` $\rightarrow$ `0..8`).
   When `REALMRUN_CODEPATCH_F03` is enabled, band `0` requires `ire == 0` (`ire 1..4` map to band `1`).
3. **Band Label:**
   ```c
   const char *label = realmrun_diplo_report_band_label(band);
   ```
   Rendered in uppercase by the 5×7 font as `"SIDE %d (%s)"` (e.g. `"SIDE 2 (HOSTILE)"`).

#### Outgoing Dialog Geometry & Interaction
- **Bounding Box:** `x = 180`, `y = 160`, `w = 280`, `h = 140` (`REALMRUN_HUD_OFFER_MODAL_RECT`).
- **Navigation & Actions:**
  - `REALMRUN_HUD_ACT_LEFT` / `REALMRUN_HUD_ACT_RIGHT`: cycle `eligible_index` modulo `eligible_count`,
    updating `hud->dialog.target_side = hud->dialog.eligible_targets[hud->dialog.eligible_index]` and
    marking the dialog rect dirty (`REALMRUN_HUD_RES_REDRAW`).
  - `REALMRUN_HUD_ACT_UP` / `REALMRUN_HUD_ACT_DOWN`: toggle `selected_button` (`0` = `"[ SEND ]"`,
    `1` = `"[ CANCEL ]"`), marking the dialog rect dirty (`REALMRUN_HUD_RES_REDRAW`).
  - `REALMRUN_HUD_ACT_CONFIRM`:
    - If `selected_button == 0` (`[ SEND ]`): calls
      `realmrun_diplo_offer_peace(&fs->session.diplomacy, current_side, hud->dialog.target_side)`,
      closes the dialog (`kind = REALMRUN_HUD_MODAL_NONE`), marks dialog + strip rects dirty, and
      outputs `REALMRUN_HUD_RES_PEACE_OFFERED`.
    - If `selected_button == 1` (`[ CANCEL ]`): closes the dialog (`kind = REALMRUN_HUD_MODAL_NONE`),
      marks the dialog rect dirty, and outputs `REALMRUN_HUD_RES_REDRAW`.
  - `REALMRUN_HUD_ACT_BACK`: same as `[ CANCEL ]` (`REALMRUN_HUD_RES_REDRAW`).

### 4.4 Input Mapping Table (Keyboard Keys & Raw Controller Buttons)

In keeping with `src/platform/sdl_loop.c` (T-M6-05a), HUD actions are driven directly from **keyboard
keys** (`SDL_Keycode` / `realmrun_key` in `src/core/controller.h`) and **raw controller buttons**
(`SDL_GameControllerButton` / `realmrun_ctrl_button` in `src/core/controller.h`), **not** from
`realmrun_ctrl_action`. Routing gameplay input through the two-layer `realmrun_ctrl_state` action
mapper and `realmrun_seats_route` seat manager remains deferred to **T-M4-06** (**(?)**).

The single unambiguous input table for `sdl_loop.c` and the pure-C11 translation helpers
`realmrun_hud_key_action` / `realmrun_hud_button_action` is:

| Keyboard (`SDL_Keycode` / `realmrun_key`) | Raw Controller (`SDL_GameControllerButton` / `realmrun_ctrl_button`) | When Modal Open (`blocks_map_input == 1`) | When No Modal Open (`blocks_map_input == 0`) |
|---|---|---|---|
| `SDLK_RETURN`, `SDLK_KP_ENTER` / `REALMRUN_KEY_ENTER` | — | `REALMRUN_HUD_ACT_CONFIRM` | `REALMRUN_HUD_ACT_END_TURN` |
| — | `SDL_CONTROLLER_BUTTON_A` / `REALMRUN_CBTN_A` | `REALMRUN_HUD_ACT_CONFIRM` | `REALMRUN_HUD_ACT_NONE` (no-op) |
| `SDLK_SPACE` / `REALMRUN_KEY_SPACE` | `SDL_CONTROLLER_BUTTON_START` / `REALMRUN_CBTN_START` | `REALMRUN_HUD_ACT_NONE` (ignored in modal) | `REALMRUN_HUD_ACT_END_TURN` |
| `SDLK_ESCAPE` / `REALMRUN_KEY_ESC` | — | `REALMRUN_HUD_ACT_BACK` (closes modal; does **not** quit loop) | Quits SDL loop (`running = 0` in `sdl_loop.c`; `REALMRUN_HUD_ACT_BACK` in helper) |
| — | `SDL_CONTROLLER_BUTTON_B` / `REALMRUN_CBTN_B` | `REALMRUN_HUD_ACT_BACK` (closes modal) | `REALMRUN_HUD_ACT_NONE` (no-op) |
| `SDLK_LEFT` / `REALMRUN_KEY_LEFT` | `SDL_CONTROLLER_BUTTON_DPAD_LEFT` / `REALMRUN_CBTN_DPAD_LEFT` | `REALMRUN_HUD_ACT_LEFT` (modal focus / target cycle) | Map scroll left (`sx = -SESSION_SCROLL_STEP` in `sdl_loop.c`) |
| `SDLK_RIGHT` / `REALMRUN_KEY_RIGHT` | `SDL_CONTROLLER_BUTTON_DPAD_RIGHT` / `REALMRUN_CBTN_DPAD_RIGHT` | `REALMRUN_HUD_ACT_RIGHT` (modal focus / target cycle) | Map scroll right (`sx = +SESSION_SCROLL_STEP` in `sdl_loop.c`) |
| `SDLK_UP` / `REALMRUN_KEY_UP` | `SDL_CONTROLLER_BUTTON_DPAD_UP` / `REALMRUN_CBTN_DPAD_UP` | `REALMRUN_HUD_ACT_UP` (button focus toggle) | Map scroll up (`sy = -SESSION_SCROLL_STEP` in `sdl_loop.c`) |
| `SDLK_DOWN` / `REALMRUN_KEY_DOWN` | `SDL_CONTROLLER_BUTTON_DPAD_DOWN` / `REALMRUN_CBTN_DPAD_DOWN` | `REALMRUN_HUD_ACT_DOWN` (button focus toggle) | Map scroll down (`sy = +SESSION_SCROLL_STEP` in `sdl_loop.c`) |
| `SDLK_TAB` / `REALMRUN_KEY_TAB` | — | `REALMRUN_HUD_ACT_UP` (button focus toggle) | `REALMRUN_HUD_ACT_NONE` (no-op) |
| `SDLK_p` / `'P'` (`'p'`) | `SDL_CONTROLLER_BUTTON_Y` / `REALMRUN_CBTN_Y` | `REALMRUN_HUD_ACT_NONE` (ignored in modal) | `REALMRUN_HUD_ACT_OPEN_PEACE` |
| `SDLK_EQUALS`, `SDLK_PLUS`, `SDLK_MINUS` | `RIGHTSHOULDER` (`RB`), `LEFTSHOULDER` (`LB`) | Ignored (blocked while modal open) | Map zoom `+1` / `-1` in `sdl_loop.c` |

**Action Handling Rules in `realmrun_hud_apply_action`:**
- When `hud->dialog.kind == REALMRUN_HUD_MODAL_INCOMING_PEACE`:
  - `LEFT`, `RIGHT`, `UP`, `DOWN`: toggle `hud->dialog.selected_button ^= 1`, mark modal rect dirty,
    return `REALMRUN_HUD_RES_REDRAW`.
  - `CONFIRM`: execute Accept (`selected_button == 0`) or Decline (`selected_button == 1`).
  - `BACK`: execute Decline.
  - `END_TURN`, `OPEN_PEACE`, `NONE`: ignored (`*out_res = REALMRUN_HUD_RES_NONE`, 0 dirty rects).
- When `hud->dialog.kind == REALMRUN_HUD_MODAL_OFFER_PEACE`:
  - `LEFT`: `eligible_index = (eligible_index + eligible_count - 1) % eligible_count`, update
    `target_side`, mark modal rect dirty, return `REALMRUN_HUD_RES_REDRAW`.
  - `RIGHT`: `eligible_index = (eligible_index + 1) % eligible_count`, update `target_side`, mark modal
    rect dirty, return `REALMRUN_HUD_RES_REDRAW`.
  - `UP`, `DOWN`: toggle `hud->dialog.selected_button ^= 1`, mark modal rect dirty, return
    `REALMRUN_HUD_RES_REDRAW`.
  - `CONFIRM`: execute Send (`selected_button == 0`) or Cancel (`selected_button == 1`).
  - `BACK`: execute Cancel.
  - `END_TURN`, `OPEN_PEACE`, `NONE`: ignored (`*out_res = REALMRUN_HUD_RES_NONE`, 0 dirty rects).
- When `hud->dialog.kind == REALMRUN_HUD_MODAL_NONE`:
  - `OPEN_PEACE`: open Offer Peace dialog (or set `no_war_targets_notice = 1`), return
    `REALMRUN_HUD_RES_REDRAW`.
  - `END_TURN`: return `*out_res = REALMRUN_HUD_RES_END_TURN` (caller invokes
    `realmrun_frontend_session_end_turn(fs)` and `realmrun_hud_sync(hud, fs)`).
  - All other actions (`CONFIRM`, `BACK`, `LEFT`, `RIGHT`, `UP`, `DOWN`, `NONE`): return
    `*out_res = REALMRUN_HUD_RES_NONE` (0 dirty rects).

---

## 5. Pure-C11 No-SDL View-Model API (`src/ui/hud.h`)

The implementation session (T-M6-05c) will create `src/ui/hud.h` and `src/ui/hud.c` in `realmrun_ui`
with the following public interface:

```c
/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_UI_HUD_H
#define REALMRUN_UI_HUD_H

#include <stddef.h>
#include <stdint.h>
#include "../core/controller.h"
#include "../core/error.h"
#include "../core/frontend_session.h"
#include "../core/redraw.h"
#include "diplo_report.h"

#define REALMRUN_HUD_FB_W 640
#define REALMRUN_HUD_FB_H 480
#define REALMRUN_HUD_STRIP_H 20

/* Abstract UI action for keyboard or raw controller buttons. */
typedef enum {
    REALMRUN_HUD_ACT_NONE = 0,
    REALMRUN_HUD_ACT_CONFIRM,
    REALMRUN_HUD_ACT_BACK,
    REALMRUN_HUD_ACT_LEFT,
    REALMRUN_HUD_ACT_RIGHT,
    REALMRUN_HUD_ACT_UP,
    REALMRUN_HUD_ACT_DOWN,
    REALMRUN_HUD_ACT_OPEN_PEACE,
    REALMRUN_HUD_ACT_END_TURN
} realmrun_hud_action;

/* Result / intent returned to caller from realmrun_hud_apply_action. */
typedef enum {
    REALMRUN_HUD_RES_NONE = 0,
    REALMRUN_HUD_RES_REDRAW,
    REALMRUN_HUD_RES_END_TURN,
    REALMRUN_HUD_RES_PEACE_ACCEPTED,
    REALMRUN_HUD_RES_PEACE_OFFERED
} realmrun_hud_result;

/* Modal peace dialog state. */
typedef enum {
    REALMRUN_HUD_MODAL_NONE = 0,
    REALMRUN_HUD_MODAL_INCOMING_PEACE,
    REALMRUN_HUD_MODAL_OFFER_PEACE
} realmrun_hud_modal_kind;

typedef struct {
    realmrun_hud_modal_kind kind;
    int target_side;          /* offering side (INCOMING) or recipient side (OFFER) */
    int selected_button;      /* 0 = Accept/Send, 1 = Decline/Cancel */
    int eligible_targets[REALMRUN_GAME_MAX_SIDES];
    int eligible_count;
    int eligible_index;
} realmrun_hud_peace_dialog;

/* Configuration for HUD initialization. Zero-initialization is safe:
 * - ink == bg falls back to ink = 255, bg = 0 (or bg = ink ^ 255u if bg != 0)
 * - ink == frame falls back to frame = ink ^ 255u (like realmrun_seat_overlay_init)
 * - all-zero side_colour[0..7] falls back to { 1, 2, 3, 4, 5, 6, 7, 8 }
 * - map_dst_x / map_dst_y default to (0, 0). */
typedef struct {
    uint8_t ink;              /* foreground mark/text index; 0 with bg==0 -> 255 */
    uint8_t frame;            /* border/outline index; equal to ink -> ink ^ 255u */
    uint8_t bg;               /* strip & modal background fill index; default 0 */
    uint8_t side_colour[REALMRUN_GAME_MAX_SIDES]; /* palette index per side 0..7 */
    int map_dst_x;            /* framebuffer X origin of map viewport (0 today) */
    int map_dst_y;            /* framebuffer Y origin of map viewport (0 today) */
    realmrun_redraw *redraw;  /* optional dirty-rect sink (D-016) */
} realmrun_hud_config;

/* HUD view-model state. */
typedef struct {
    /* Cached session state for dirty tracking */
    int synced;
    int turn;
    int current_side;
    int32_t gold;
    int is_ai;
    int peace_pending;
    int no_war_targets_notice;

    /* Per-turn bitmask of sides (bit s = 1u << s) whose incoming peace offer
     * was declined by current_side this turn; cleared when turn or current_side
     * changes. */
    uint8_t declined_peace_mask;

    /* Selected stack tracking */
    int selected_stack_index;
    uint16_t selected_stack_x;
    uint16_t selected_stack_y;

    /* Palette indices & viewport offset */
    uint8_t ink;
    uint8_t frame;
    uint8_t bg;
    uint8_t side_colour[REALMRUN_GAME_MAX_SIDES];
    int map_dst_x;
    int map_dst_y;

    /* Active modal dialog */
    realmrun_hud_peace_dialog dialog;

    /* Redraw integration */
    realmrun_redraw *redraw;  /* borrowed dirty-rect scheduler */
    uint64_t marks;           /* count of dirty rects emitted (for tests) */
} realmrun_hud_view_model;

/* Initialize view-model with zero-init-safe defaults (cfg may be NULL). */
void realmrun_hud_init(realmrun_hud_view_model *hud, const realmrun_hud_config *cfg);

/* Synchronize HUD with current session state (strip fields + incoming peace
 * offer modal queue for human sides).
 * Returns 1 if any visible HUD property changed (and marks dirty rects), 0 otherwise. */
int realmrun_hud_sync(realmrun_hud_view_model *hud, const realmrun_frontend_session *fs);

/* Select a live stack to highlight (-1 or invalid/dead slot to clear selection).
 * Uses `fs` (may be NULL if only clearing without dirty projection) to project
 * old and new tile rectangles and emit dirty rects to `hud->redraw`. */
void realmrun_hud_select_stack(realmrun_hud_view_model *hud,
                               const realmrun_frontend_session *fs,
                               int stack_index);

/* Translate a keyboard key (`REALMRUN_KEY_*` or ASCII code from controller.h)
 * or raw controller button (`realmrun_ctrl_button`) into a `realmrun_hud_action`
 * according to the current modal state (`realmrun_hud_blocks_map_input(hud)`). */
realmrun_hud_action realmrun_hud_key_action(const realmrun_hud_view_model *hud, int key);
realmrun_hud_action realmrun_hud_button_action(const realmrun_hud_view_model *hud,
                                               realmrun_ctrl_button btn);

/* Apply an abstract UI action. Writes resulting intent into `out_res` (if non-NULL). */
realmrun_err realmrun_hud_apply_action(realmrun_hud_view_model *hud,
                                       realmrun_frontend_session *fs,
                                       realmrun_hud_action act,
                                       realmrun_hud_result *out_res);

/* Returns 1 if a modal dialog is currently open (blocking map scroll/zoom/quit), 0 otherwise. */
int realmrun_hud_blocks_map_input(const realmrun_hud_view_model *hud);

/* Render HUD overlays (visible stack markers over the map viewport, top 640x20
 * strip, and active modal dialog) into the 8bpp indexed framebuffer.
 * `pitch`: bytes per row (0 means `fb_w`). Allocates nothing. */
void realmrun_hud_render(const realmrun_hud_view_model *hud,
                         const realmrun_frontend_session *fs,
                         uint8_t *fb, int fb_w, int fb_h, int pitch);

#endif /* REALMRUN_UI_HUD_H */
```

---

## 6. Headless Test Checklist (`tests/test_hud.c`)

The implementation of T-M6-05c must be accompanied by headless unit tests in
`tests/test_hud.c` (linked against `realmrun_ui`) on synthetic fixtures:

1. **Config & Zero-Init Safe Defaults:**
   - [ ] `realmrun_hud_init(&hud, NULL)` and zero-initialized `realmrun_hud_config cfg = {0}` both
         resolve `ink = 255`, `bg = 0`, `frame = 0`, `map_dst_x = 0`, `map_dst_y = 0`, and non-zero
         default `side_colour[0..7] = { 1, 2, 3, 4, 5, 6, 7, 8 }`.
   - [ ] Explicit colliding config `ink == bg` or `ink == frame` adjusts `bg` / `frame` via `^ 255u` so
         marks and text never vanish into the background.
2. **Turn Lifecycle & Strip State:**
   - [ ] `realmrun_frontend_session_open` (fresh init) begins turn 1 for the starting side immediately
         (fog revealed, stack move points refreshed, turn-1 city income credited).
   - [ ] `realmrun_frontend_session_end_turn` runs AI for AI sides, ends the turn, and immediately calls
         `realmrun_game_begin_turn` for the newly active side; `save -> --load -> save` remains
         byte-identical.
   - [ ] Strip formatting of round 1, round 42, round 999, and positive/zero/negative treasury balances.
   - [ ] Human vs AI indicator matches `fs->ai_mask` for sides `1..7`: human sides render `"SIDE %d H"`
         with the procedural icon shape (`0` square, `1` triangle up, `2` diamond, `3` circle, `4` plus,
         `5` X); AI sides render `"SIDE %d AI"` with no human seat icon.
3. **Live Stack Markers, Move Points & Fog Suppression:**
   - [ ] Only slots with `used != 0 && count >= 1` are drawn; newly spawned empty slots (`used == 1, count == 0`)
         are ignored.
   - [ ] Movement bar reflects `realmrun_stack_move_points(stack) > 0` vs `== 0`.
   - [ ] Active stacks project to exact pixel coordinates `(px, py)` using `fs->view` and
         `(hud->map_dst_x, hud->map_dst_y)` under zoom 8, 16, 24; stacks outside the viewport are culled.
   - [ ] Friendly stacks (`stack->side == viewer`) are always drawn; foreign stacks are drawn iff
         `realmrun_fog_visible(&game->fog, viewer, stack->x, stack->y) == 1`.
   - [ ] `realmrun_hud_select_stack(hud, fs, idx)` updates `selected_stack_index` and emits dirty rects
         for the previous and newly selected tile footprints.
4. **Incoming Peace-Offer Modal Queue & Per-Turn Decline Mask:**
   - [ ] When multiple foreign sides have `peace_offer_pending(s, current_side) == 1` at a human side's
         turn start, the modal queues them in ascending side order (`s = 1..7`).
   - [ ] `realmrun_hud_blocks_map_input` returns `1` while the modal is open.
   - [ ] Confirming `[ ACCEPT ]` calls `realmrun_diplo_accept_peace`, sets relation to `PEACE`, and
         advances to the next pending offer (or closes the modal if none remain).
   - [ ] Confirming `[ DECLINE ]` or pressing `BACK` records `declined_peace_mask |= (1u << s)` so a
         subsequent `realmrun_hud_sync` on the **same** turn does not re-open side `s`'s modal, while
         advancing to the next queued offer; advancing to a new turn clears `declined_peace_mask`.
5. **Outgoing Peace Offer Dialog & Band Computation:**
   - [ ] `REALMRUN_HUD_ACT_OPEN_PEACE` enumerates only active foreign sides at `WAR` without an
         existing outgoing offer from `current_side`.
   - [ ] Target label uses `ire = realmrun_diplo_disposition(&fs->session.diplomacy, target_side, current_side)`
         and `band = realmrun_diplo_report_band(fs->session.codepatch, ire)` (vanilla `realmrun_diplo_band`
         when `F-03` is off, `ire == 0` edge when `F-03` is on), rendering all 9 band labels (including
         `"Belligerent"` and `"Resentful"`) case-folded to uppercase.
   - [ ] Confirming `[ SEND ]` calls `realmrun_diplo_offer_peace(st, current_side, target_side)` and
         closes the dialog.
6. **Event-Driven Redraw (D-016, D-019) & Input Translation Helpers:**
   - [ ] Repeated `realmrun_hud_sync` with unchanged session state emits **0 dirty rects**.
   - [ ] `realmrun_hud_key_action` and `realmrun_hud_button_action` match the key/button table:
         `REALMRUN_KEY_ENTER` maps to `CONFIRM` when a modal is open and `END_TURN` otherwise;
         `REALMRUN_KEY_SPACE` and `REALMRUN_CBTN_START` map to `END_TURN` only when no modal is open
         (`NONE` in a modal); `REALMRUN_KEY_ESC` and `REALMRUN_CBTN_B` map to `BACK`; `REALMRUN_CBTN_A`
         maps to `CONFIRM` in a modal and `NONE` otherwise; `'P'` / `REALMRUN_CBTN_Y` map to
         `OPEN_PEACE` when no modal is open.

---

## 7. Open Questions & Parameter Table

All items marked **(?)** in this specification:

| Ref | Topic | Default / Provisional Choice for T-M6-05c | Open Question (?) |
|---|---|---|---|
| **(?) Q1** | Viewport layout | Strip overlays `y = 0..19` over 640×480 map (`map_dst_x = 0, map_dst_y = 0`) | Should the map viewport default to `640×460` at `map_dst_y = 20` so top-row tiles are never covered? |
| **(?) Q2** | Side colours & seat icons | Provisional `side_colour[0..7] = {1..8}`; human icon indexed by `side` (`1..7`), AI shows `AI` text only | Reconcile side palette indices with `SIDES` metadata (S-M3-02/S-M4-01d) and bind icons to `realmrun_seats` `player 1..6` in **T-M4-06**. |
| **(?) Q3** | Turn-begin save boundary | `frontend_session` runs `begin_turn` at turn start (fresh `open` and after `end_turn`); `--load` keeps loaded state as-is | Should `RRGS`/`RRSV` carry an explicit `turn_begun` bit so pre-`begin_turn` CLI saves (`realmrun-scn`) and mid-turn front-end saves are interchangeable? |
| **(?) Q4** | Peace decline persistence | Per-turn `declined_peace_mask` in `realmrun_hud_view_model`; offer stays in `diplomacy.h` | Should `src/core/diplomacy.h` gain `realmrun_diplo_reject_peace` to clear `peace_offered[s][m]` permanently on decline? |
| **(?) Q5** | Outgoing peace ire direction | Displays `d(target_side -> current_side)` via `realmrun_diplo_report_band` | Should the offer dialog display `d(target -> current)`, `d(current -> target)`, or both? |
| **(?) Q6** | Co-op allied fog & ghost stacks | Strictly per-side `realmrun_fog_visible`; no ghost markers on explored-fogged tiles | Do allied human sides share sight in couch co-op, and should explored tiles show last-known markers? |
| **(?) Q7** | Controller action & seat routing | Direct key + `realmrun_ctrl_button` table (matching `sdl_loop.c`) | Wire `realmrun_ctrl_state` two-layer action mapping and `realmrun_seats_route` active-seat isolation in **T-M4-06**. |
| **(?) Q8** | TURN.PCX banner art | Opaque blit at measured `(20, 53)` over the D-017 band; deterministic nearest-index LUT; hardcoded `picts/turn.pcx` path | Transparency key of ragged edges, three `cls = 19` text anchors, RES `Sec 18` → Section-0 `picts\` order/index mapping, "original look" parity — all gated on L3-Proton-Compare. |
