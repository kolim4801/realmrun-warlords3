<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# RRSV v1 — realmrun's own save container

**This is NOT a Warlords format.** It is realmrun's own versioned, little-endian,
integrity-checked save blob (`src/core/savegame.{c,h}`, task **T-M6-02a**). The
original `.SAV` format stays **(?)** — unmeasured, gated on an owner-made Proton
save (S-M6-01 SAV half, BACKLOG 20); optional SAV *import* is a separate future
task and is **not** attempted here (MASTER-PLAN M6: "own format acceptable, SAV
import optional").

RRSV is a **section container**: it bundles the complete reachable realmrun
runtime state into one blob and gives every section an individual SHA-256
digest (our own `sha256.{c,h}`, FIPS 180-4), so a corrupt byte anywhere is
detected. All integers are little-endian with explicit field encoding (no struct
dumps), so a blob is byte-identical across x86_64 and arm64 (verified by the
qemu-aarch64 CI).

## Layout

```
offset  size  field
0       4     magic = "RRSV"
4       2     version (u16, = 1)
6       2     section_count (u16, 0..16)
8       …     section table: section_count × 42-byte entries
…       …     section payloads, concatenated in canonical order
```

Each **section-table entry** (42 bytes):

```
0   2   type   (u16; see below)
2   4   offset (u32; from the start of the blob to the payload)
6   4   length (u32; payload bytes)
10  32  digest (SHA-256 of the payload bytes)
```

### Sections

| type | name      | payload | present |
|------|-----------|---------|---------|
| 1 | `GAME`      | `realmrun_game_save` stores sides, turn, RNG, fog, cities, and stacks. The **RRGS v14** format stores six fog planes (`6 * side_count * stride` bytes in order `explored`, `visible`, `own_explored`, `own_visible`, `spell_vis` for reveal-spell/sage sight, and `legacy_vis` for unattributed sight migrated from older saves), followed by the row-major `fog.ally_matrix` (`side_count * side_count` bytes, each `0` or `1`). The v14 loader deterministically rebuilds combined visibility from clipped `own_vis` (`own_visible`), saved single-turn `spell_vis` and `legacy_vis` (cleared on the next `begin_turn`), and allied `own_vis` via `fog.ally_matrix`. This keeps combined visibility consistent with its backing planes and preserves byte-identical allied sight on round-trips wherever allied `own_vis` supports it, even when `cfg->sight` shrinks. The format also stores per-side `active` (a byte containing only `0` or `1`), per-side `applied_move_bonus` (`i8`), `unit_move_types` (1 byte per unit with the resolved move type in bits 0–6 and `spent_zero_cap` in bit 7, `0x80`), 16-byte vector-transit queue entries carrying unit `blessed`, `medal_rank`, `strength_delta`, `hits_delta`, and byte 15 `retry_turns` (`0..8`, formerly reserved `0`), and a trailing scenario `terrain_blob` (`u16 length` + bytes). It retains read compatibility with shipped RRGS v1-v10 saves (unreleased draft versions 11-13 return REALMRUN_E_UNSUPPORTED). The caller supplies the map at load. | **always** |
| 2 | `CODEPATCH` | `u8 master` + `u8 group[REALMRUN_CODEPATCH_GROUP_COUNT]` — the W3CP fix-switch config the game ran under | optional |
| 3 | `CAMPAIGN`  | the opaque **RRCP** blob that `realmrun_campaign_game_progress_save` produces (campaign code + episode count + current) | optional |
| 4 | `HEROES`    | `u16 count` + `count` hero records | optional |
| 5 | `QUESTS`    | `u16 count` + `count` per-side quest records | optional |
| 6 | `DIPLOMACY` | the opaque **RRDP** blob that `realmrun_diplo_save` produces (per-pair relation / alliance offers / treachery-bribe-razed counters / bias / cached ire) | optional |
| 7 | `SEATS`     | the opaque **RRST** v1 blob that `realmrun_seats_save` produces (20-byte header with `side_count`, `inactive_mode`, `hotseat_mode`, `active`, `phase`, `turn`, `camera_x`, `camera_y`, `ai_side` (`int8_t`, acting AI side in `PHASE_AI`, `-1` otherwise) + 3 reserved zero bytes, followed by `side_count × 112`-byte side records with `seat->side` mapping, `eliminated` on both human and AI sides, side names/colours/capital coords; **never** device instance IDs, GUIDs, or serials) | optional |
| 8 | `HERO_STATE` | the opaque **RRHR** v1 blob (`REALMRUN_HERO_SAVE_VERSION = 1`) that `realmrun_heroes_save` produces (8-byte header + `count × 594`-byte hero records persisting `.HER` class reference `her_id`/`her_index`, `xp`, `level`, `ap`, `ap_granted_level`, learned skill mask, `spellbook[10]`, and 4 × 100-byte item slots with `.ITM` reference `id`/`itm_index` and 2 × 16-byte `EffectSlot`s; **never** raw pointers) | optional |
| 9 | `FRONTEND`  | The opaque **RRFS** v2 fixed-size frontend blob (`frontend_blob_encode` / `frontend_blob_validate` / `frontend_blob_apply` in `src/core/frontend_session.c`). Legacy v1 blobs contain the searched-ruin bitmap (`u32[8]`), per-side quest map targets (`kind`/`x`/`y`/`goal`/`name[24]` for either 8 sides × 8 slots or 9 sides × 8 slots), ground items (64 × 106-byte records with `x`, `y`, `used`, `icon_idx` and the 100-byte item shape below, with unused records encoded as zero bytes), and the scenario options `hidden_map`/`opt_diplomacy_off`/`opt_quests_off`, without site arrays. Version 2 always writes `REALMRUN_GAME_MAX_SIDES` (9 sides × 8 slots, side slots 0..8) and appends four 256-byte per-site runtime arrays in order: `site_razed`, `site_owner`, `site_used_turn`, and `site_visited_mask`. Both 8-side and 9-side v1 blobs remain readable (8-side v1 loads with side 8 quest targets zeroed; both load with all four site arrays zeroed). A load that supplies no destination **skips** the section (opt-out, like DIPLOMACY). | optional |

Pre-v14 RRGS saves (v1..v10) did not serialize per-unit move types. For non-hero
units in naval stacks, the loader infers native warships from usable `cfg->arms`
metadata when `!cfg->lookup`. Otherwise, units default to embarked `LAND` to
preserve pre-v14 debark compatibility without stranding embarked armies or
breaking legacy save upgrades. Heroes in naval stacks migrate as embarked `LAND` or `FLYING`
units without ARM metadata. The loader splits mixed naval stacks into ship and
embarked stacks.

Sections are emitted in ascending type order, so a canonical current-version
save round-trips **byte-identically** (legacy format upgrades and visibility
clipping are normalized on load and re-saved in current format). The `GAME`, `CAMPAIGN`, `DIPLOMACY`, `SEATS`, `HERO_STATE` and `FRONTEND` payloads delegate to
the existing module codecs (RRGS / RRCP / RRDP / RRST / RRHR / RRFS) — RRSV only owns the container,
the digests and the legacy `HEROES` / `QUESTS` records. Adding an optional section does **not**
bump the container version: an older save simply omits it and loads unchanged.

Since the 2026-11-15 completeness audit, every `realmrun_session_save` also
carries the per-side `QUESTS` section (the game embeds its quest slots, so they
round-trip with the core session), and the frontend glue saves/loads through
`realmrun_session_save_with_frontend` / `realmrun_session_load_with_frontend`
so section 9 rides along (see `tests/test_frontend_session.c`, the
completeness-audit round-trip block).

#### Legacy `HEROES` record (type 4, fixed 293 bytes)

```
char name[REALMRUN_HERO_NAME+1]   (33)
i64  xp
i32  level
i32  inventory.count
REALMRUN_ITEM_SLOTS × item record:
    char name[REALMRUN_ITEM_NAME+1]  (33)
    char id  [REALMRUN_ITEM_ID+1]    (17)
    u16  value
    i64  combat_bonus
    u8   occupied
```

**Item state is carried inside the hero record** (item.h's satchel is embedded
in hero.h), so there is deliberately **no separate item section**.

#### Versioned `HERO_STATE` section (`REALMRUN_SAVEGAME_SEC_HERO_STATE = 8`, `RRHR` v1)

`HERO_STATE` (`src/core/hero.{c,h}`, `REALMRUN_HERO_SAVE_VERSION = 1`) persists the full
S-M5-04 hero class binding, AP pool, learned skills, spell book, and item `EffectSlot`
state by stable reference (`.HER` stem / catalog index, `.ITM` id / catalog index) —
**never by pointer**. Old saves that omit `SEC_HERO_STATE` (or carry only type 4 `HEROES`)
load exactly as before.

Header (8 bytes):

```
offset  size  field
0       4     magic = "RRHR"
4       2     version (u16, = 1 = REALMRUN_HERO_SAVE_VERSION)
6       2     count   (u16, 0..REALMRUN_HERO_SAVE_MAX_HEROES = 256)
```

Followed by `count × 594`-byte hero records:

```
offset  size  field
0       33    char name[REALMRUN_HERO_NAME+1] (canonical NUL-padded)
33      10    char her_id[REALMRUN_HER_ID+1]  (8.3 .HER stem, canonical NUL-padded)
43      1     u8   has_class (0 or 1)
44      4     i32  her_index (-1 if stem-only/unbound, else 0..her_count-1)
48      8     i64  xp (>= 0)
56      4     i32  level (1..REALMRUN_HERO_MAX_LEVEL = 1..10)
60      4     i32  ap (>= 0)
64      4     i32  ap_granted_level (1..10, >= level)
68      1     u8   learned_skill_count (0..REALMRUN_HERO_LEVELS = 0..10)
69      10    u8   skill_learned[10] (each 0 or 1)
79      1     u8   spell_count (0..REALMRUN_HERO_MAX_SPELLS = 0..10)
80      110   char spellbook[10][REALMRUN_EFFECT_REF_LEN+1] (10 × 11 B, canonical NUL-padded 8.3 stems)
190     4     i32  items.count (0..REALMRUN_ITEM_SLOTS = 0..4)
194     400   REALMRUN_ITEM_SLOTS (4) × 100-byte item records:
              +0   u8   occupied (0 or 1)
              +1   u8   has_itm (0 or 1)
              +2   u8   effect_count (0..REALMRUN_ITM_EFFECT_SLOTS = 0..2)
              +3   u8   reserved (= 0)
              +4   i32  itm_index (-1 if stem-only/unbound, else 0..itm_count-1)
              +8   char name[REALMRUN_ITEM_NAME+1] (33 B, canonical NUL-padded)
              +41  char id[REALMRUN_ITEM_ID+1]     (17 B, canonical NUL-padded)
              +58  u16  value
              +60  i64  combat_bonus
              +68  REALMRUN_ITM_EFFECT_SLOTS (2) × 16-byte EffectSlot:
                   +0 u16 effect_code
                   +2 u16 param1
                   +4 u16 param2
                   +6 char ref_code[10] (NUL-stopped up to 10 chars, canonical zero-padded after first NUL)
```

**Rebind & invariant validation on load (`realmrun_heroes_validate` / `realmrun_heroes_load`):**
- **Class rebind without reset (`realmrun_hero_rebind_her`):** when `has_class == 1`, the loader resolves the hero's `.HER` record from `dst->her_records[0..dst->her_count-1]` (or `dst->cfg->her_records`) by `her_index` (`0 <= her_index < her_count`, requiring `her_id` to match the catalog record) or by case-insensitive `her_id` stem lookup when `her_index == -1`. It then calls `realmrun_hero_rebind_her` to repopulate the 10-level `.HER` tables (`male_titles`, `female_titles`, `starting_ap`, `xp_thresholds`, `ap_grants`, `class_skills`, `skill_ap_costs`) **without** mutating `h.name` or `h.her_id`, **without** re-granting `starting_ap`/`ap_grants`, and **without** resetting `ap`, `ap_granted_level`, `skill_learned`, or `spellbook`.
- **Unknown `.HER` stem handling:** if `has_class == 1` and `her_id` cannot be resolved in `her_records` (or `her_records` is NULL/empty, `her_index` is out of range `< -1` or `>= her_count`, or `her_id` is empty/mismatches `her_records[her_index]`), validation fails atomically with `REALMRUN_E_INVALID` before any destination is touched (never silently downgrading a class-bound hero to classless).
- **Item rebind & validation (`realmrun_item_bind_itm` / `realmrun_item_invariants_ok`):** occupied item slots with `has_itm == 0` must have `itm_index == -1` on the wire (rejecting `has_itm == 0 && itm_index >= 0` with `REALMRUN_E_INVALID`); occupied slots with `has_itm == 1` and `itm_index >= 0` require `0 <= itm_index < itm_count`, matching `id` (requiring non-empty `id` when `cat_itm->id` is non-empty), and identical decoded `EffectSlot`s; slots with `has_itm == 1` and `itm_index == -1` require at least one of `id` or `name` to be non-empty (`realmrun_item_invariants_ok`) and resolve `id`/`name` against `itm_records` when a catalog is supplied (requiring `id` to match `found_itm->id` and identical decoded `EffectSlot`s, rejecting unknown `.ITM` stems with `REALMRUN_E_INVALID`). Rebinding validates against the catalog record without overwriting the deserialized `it->name`, `it->id`, or `it->value`. Unoccupied slots must be all-zero with `itm_index == -1`.
- **Section destination & precedence (`realmrun_savegame_load`):** a present `SEC_HERO_STATE` with `count > 0` requires a non-NULL destination buffer (`dst->hero_state != NULL || dst->heroes != NULL`), returning `REALMRUN_E_OVERRUN` when both are NULL (even if `dst->hero_state_cap > 0`) or when `count` exceeds the destination capacity. When both `SEC_HEROES` (type 4) and `SEC_HERO_STATE` (type 8) are present in the same save and share a single destination buffer (`dst->hero_state == NULL` with `dst->heroes != NULL`, or `dst->hero_state == dst->heroes`), `SEC_HERO_STATE` supersedes `SEC_HEROES` and sets both `*dst->hero_count` and `*dst->hero_state_count` to the `SEC_HERO_STATE` count; when separate `dst->heroes` and `dst->hero_state` buffers are supplied, each section is restored into its respective buffer and count.
- **Hero invariants (`realmrun_hero_invariants_ok`):** validates `xp >= 0`, `level` in `1..10` matching `xp_thresholds` (when `level == ap_granted_level`), `level <= ap_granted_level <= 10`, `learned_skill_count == popcount(skill_learned)`, no empty `.HER` slot marked learned, non-empty tier purchase ordering, `spell_count <= REALMRUN_HERO_MAX_SPELLS` (`10`) with unique valid 8.3 stems and every learned `LEARN_SPELL` (`effect_code == 20`) stem present in `spellbook`, and exact AP accounting (`ap + sum(learned skill_ap_costs) == starting_ap + sum_{L=2..ap_granted_level} ap_grants[L-2]`). Any violation rejects the entire save atomically with `REALMRUN_E_INVALID`.

#### Per-side quest record (fixed 128 bytes)

```
i32 block_until
i32 last_take_turn
REALMRUN_QUEST_SLOTS × quest record:
    u8  active
    u8  type
    u8  difficulty
    i32 hero
    i32 taken_turn
    i32 progress
```

`long` fields (`xp`, `combat_bonus`) are stored as signed 64-bit; realmrun's
targets are LP64 (x86_64, arm64), so no value is lost.

## Load contract

Load (`realmrun_savegame_load`) is **fully bounds-checked** and **atomic**:
every section is validated — magic, version, table bounds, per-section digest,
field ranges, caller capacity — **before any destination is written**, and the
only other fallible commit (the game load, which allocates fog or may reject a
map mismatch) runs after a roll-back-protected campaign commit, so a failure
never leaves a destination half-mutated.

When loading via `realmrun_session_load` (or `realmrun_frontend_session_open` with `load_path`):
- If `SEATS` (`SEC_SEATS`) is present, load is pure deserialisation + validation
  (`realmrun_seats_invariants_ok` + `realmrun_seats_with_game_invariants_ok`)
  and **never** modifies loaded `SEC_SEATS` fields (`explicit_ai_mask` on
  `realmrun_frontend_session_open(load_path)` is ignored when `SEC_SEATS` is
  present, deriving `fs->ai_mask` from the loaded `SEC_SEATS` instead): slot `0`
  (`NEUTRAL`) must be `REALMRUN_SIDE_UNUSED` and not eliminated; every active game side
  (`1..game.side_count-1`) must fall within `0..seats.side_count-1`, be
  non-unused and non-eliminated (`seats.side_count < active_game_side + 1` or
  `game.current >= seats.side_count` is rejected); inactive game sides must be
  either `REALMRUN_SIDE_UNUSED` (with `eliminated == 0`) or marked
  `eliminated == 1` (for both eliminated `HUMAN` and eliminated `AI` sides, with
  `instance == REALMRUN_INSTANCE_NONE` on eliminated human seats);
  `seats.turn == game.turn` is required in every phase (including `DEFEAT`);
  `seats.active`, `seats.ai_side`, and `seats.phase` must agree with
  `game.current` (`BANNER`/`MODALS`/`PLAYING` require
  `seats.active == game.current` and `seats.ai_side == -1` on a live human side;
  `AI` requires `seats.active == -1` and `seats.ai_side == game.current` on a
  live AI `game.current`; `DEFEAT` requires `seats.active == -1`,
  `seats.ai_side == -1`, at least one human seat configured
  (`human_count >= 1`), zero live humans, and `game.current` pointing to an
  active AI side when any player side is active or `game.current == -1` when
  all player sides `1..side_count-1` have been eliminated/resigned); and
  deserialized `SEC_SEATS` fields are committed verbatim without post-load
  resync/overwrites so `save -> load -> save` is byte-identical.
- If `SEATS` is absent (legacy save) and a `realmrun_seats` manager is attached,
  the manager is resynced from `GAME`: `side_count` grows to at least
  `game.side_count`, stale `defeat` / `eliminated` flags on active game sides
  are cleared, 0-based `prefill` human pads or humans on inactive scenario
  sides are mapped onto active empire sides in order (with slot `0` and inactive
  scenario sides marked `REALMRUN_SIDE_UNUSED`), capitals are refreshed from
  `GAME`, previously eliminated KMT/controller seat bindings are restored (`KMT`
  ready, disconnected controller flagged/paused), at least one active player
  side is ensured human when no human seat exists on `1..side_count-1`, and the
  current turn/phase is begun for `game.current`.

Distinct error codes:

| code | meaning |
|------|---------|
| `REALMRUN_E_INVALID`     | bad args / bad magic / unknown or duplicate section / **digest mismatch (corrupt)** / out-of-range field / map mismatch / missing `GAME` |
| `REALMRUN_E_TRUNCATED`   | blob ends before the header, the table, or a declared section |
| `REALMRUN_E_UNSUPPORTED` | container version newer than this build |
| `REALMRUN_E_OVERRUN`     | blob larger than `REALMRUN_SAVEGAME_MAX_BYTES`, or a hero/quest section with more records than the caller made room for |
| `REALMRUN_E_NOMEM`       | fog allocation failed during the game load |

## Spec-open / design choices (logged to HANDOFF-LOG)

- **Hero / quest / diplomacy state is free-standing.** The turn-loop
  `realmrun_game` does not yet *own* heroes, quests or the diplomacy state (they
  are separate fixed structs built by the hero/quest/diplomacy modules), so RRSV
  carries them as **optional caller-supplied** sections rather than reaching
  through the game. Where that state eventually attaches to the running game is a
  **(?)** wiring question for a later slice; the container already round-trips it
  so no format change is needed when it lands. The `DIPLOMACY` section is decoded
  by `realmrun_diplo_load` into a **local temporary** during validation, so a
  malformed blob fails the whole load with every destination unchanged (the
  all-or-nothing load contract); the trivially-copyable state is then committed
  with an infallible struct copy.
- **Digest, not CRC.** The task allowed either; we reuse the existing SHA-256 so
  there is no new checksum code and the integrity check is collision-resistant.
- RRSV is independent of the original `.SAV` and will not change when the SAV
  half of S-M6-01 is measured — SAV import, if built, becomes a converter *into*
  this format.
