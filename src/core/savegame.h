/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SAVEGAME_H
#define REALMRUN_SAVEGAME_H

#include <stddef.h>
#include <stdint.h>

#include "error.h"
#include "game.h"
#include "history.h"
#include "codepatch.h"
#include "campaign_game.h"
#include "diplomacy.h"
#include "hero.h"
#include "quest.h"
#include "seats.h"

/* Realmrun's own versioned, integrity-checked save container "RRSV v1"
 * (T-M6-02a, MASTER-PLAN T-M6-02 save/load — OWN format only; the optional
 * original-SAV import stays blocked on the S-M6-01 SAV half). Pure C11, no SDL.
 * The caller supplies the container output buffer and load destinations.
 *
 * This is NOT a Warlords format. It is a self-describing SECTION CONTAINER that
 * bundles the complete reachable realmrun runtime state into one blob and makes
 * every section individually integrity-checked with a SHA-256 digest (sha256.h):
 *
 *   header        : magic "RRSV", u16 version, u16 section_count
 *   section table : section_count entries, each
 *                     u16 type, u32 offset (from blob start), u32 length,
 *                     32-byte SHA-256 of the section payload
 *   payloads      : the section payloads, concatenated in canonical order
 *
 * All integers are little-endian with explicit field encoding (no struct
 * dumps), so a blob is byte-identical across x86_64 and arm64. Section payloads:
 *
 *   RRSV_SEC_GAME      the realmrun_game, carried as the opaque RRGS blob that
 *                      realmrun_game_save already produces (city/stack/fog/rng
 *                      state). ALWAYS present.
 *   RRSV_SEC_CODEPATCH the W3CP fix-switch config (codepatch.h) the game ran
 *                      under — master + per-group on/off — so the save records
 *                      which fixes were active (the game keeps only a borrowed
 *                      pointer, so game_save cannot carry it). Optional.
 *   RRSV_SEC_CAMPAIGN  the campaign-progress RRCP blob that
 *                      realmrun_campaign_game_progress_save produces. Optional.
 *   RRSV_SEC_HEROES    a count + fixed hero records (hero.h). Each hero carries
 *                      its full item satchel (item.h), so ITEM state is stored
 *                      INSIDE the hero record — there is no separate item
 *                      section. Optional. (Heroes/quests are free-standing state
 *                      the turn-loop game does not yet own; see docs/SAVEGAME.md
 *                      for the open wiring question.)
 *   RRSV_SEC_QUESTS    a count + fixed per-side quest records (quest.h).
 *                      Optional.
 *   RRSV_SEC_DIPLOMACY the per-pair diplomatic state, carried as the opaque RRDP
 *                      blob that realmrun_diplo_save already produces (relation /
 *                      alliance offers / treachery-bribe-razed counters / bias /
 *                      cached ire). Optional. (Diplomacy is free-standing state
 *                      the turn-loop game does not yet own, like heroes/quests.)
 *   RRSV_SEC_FRONTEND  the front-end layer's own runtime state (searched-ruin
 *                      bitmap, quest map targets, ground items, scenario
 *                      options), carried as an OPAQUE versioned blob the
 *                      frontend module codes/validates itself (same delegation
 *                      pattern as CAMPAIGN/DIPLOMACY/SEATS). Optional; a load
 *                      that supplies no destination simply skips the section.
 *
 * Load is fully bounds-checked and ATOMIC: every section is validated (magic,
 * version, table bounds, per-section digest, field ranges, caller capacity)
 * BEFORE any destination is written, and the only fallible commit — the game
 * load, which may allocate fog or reject a map mismatch — runs FIRST, so a
 * failure never leaves a destination half-mutated. Distinct error codes:
 *   REALMRUN_E_INVALID     bad args / bad magic / unknown section type /
 *                          duplicate section / digest mismatch (corrupt) /
 *                          out-of-range field / map mismatch / missing GAME
 *   REALMRUN_E_TRUNCATED   blob ends before the header/table/a declared section
 *   REALMRUN_E_UNSUPPORTED container version newer than this build
 *   REALMRUN_E_OVERRUN     blob larger than REALMRUN_SAVEGAME_MAX_BYTES, or a
 *                          hero/quest section with more records than the caller
 *                          made room for
 *   REALMRUN_E_NOMEM       fog allocation failed during the game load */

#define REALMRUN_SAVEGAME_VERSION 1

/* Section type ids (stable across the v1 format). */
typedef enum {
    REALMRUN_SAVEGAME_SEC_GAME       = 1,
    REALMRUN_SAVEGAME_SEC_CODEPATCH  = 2,
    REALMRUN_SAVEGAME_SEC_CAMPAIGN   = 3,
    REALMRUN_SAVEGAME_SEC_HEROES     = 4,
    REALMRUN_SAVEGAME_SEC_QUESTS     = 5,
    REALMRUN_SAVEGAME_SEC_DIPLOMACY  = 6,
    REALMRUN_SAVEGAME_SEC_SEATS      = 7,
    REALMRUN_SAVEGAME_SEC_HERO_STATE = 8,
    REALMRUN_SAVEGAME_SEC_FRONTEND   = 9,
    REALMRUN_SAVEGAME_SEC_HISTORY    = 10,
    REALMRUN_SAVEGAME_SEC_META       = 11,
} realmrun_savegame_section;

typedef struct realmrun_save_meta {
    int32_t turn;
    int32_t active_side;
    int64_t saved_unix;
    char scenario[64];
    char empire[64];
} realmrun_save_meta;

/* Encode a 152-byte RRMT v1 record. The caller frees the returned buffer. */
realmrun_err realmrun_save_meta_encode(const realmrun_save_meta *m,
                                       uint8_t **out_buf, size_t *out_len);
realmrun_err realmrun_save_meta_decode(const uint8_t *buf, size_t len,
                                       realmrun_save_meta *out);

/* Read slot metadata without loading game state. Legacy v1 saves supply the
 * turn and side from the RRGS header, the file mtime, and empty names. */
realmrun_err realmrun_savegame_peek_meta(const char *path, realmrun_save_meta *out);

#define REALMRUN_SAVEGAME_SEC_HERO_ITEMS REALMRUN_SAVEGAME_SEC_HERO_STATE
#define REALMRUN_SAVEGAME_SEC_HERO_CLASS REALMRUN_SAVEGAME_SEC_HERO_STATE
#define REALMRUN_SAVEGAME_SEC_HERO_DATA  REALMRUN_SAVEGAME_SEC_HERO_STATE

/* Guard rails. A blob larger than MAX_BYTES is rejected up front (E_OVERRUN);
 * the section-count / hero / quest caps bound the table and the two array
 * sections so a hostile count can never overflow a size computation. */
#define REALMRUN_SAVEGAME_MAX_BYTES    (16u * 1024u * 1024u)
#define REALMRUN_SAVEGAME_MAX_SECTIONS 16
#define REALMRUN_SAVEGAME_MAX_HEROES   256
#define REALMRUN_SAVEGAME_MAX_QUESTS   REALMRUN_GAME_MAX_SIDES
#define REALMRUN_SAVEGAME_MAX_FRONTEND (64u * 1024u)

/* What a save carries. `game` is REQUIRED; every other field is optional and
 * omits its section when left NULL / zero. `codepatch` falls back to
 * game->codepatch when NULL (both NULL => no codepatch section). */
typedef struct {
    const realmrun_game          *game;
    const realmrun_codepatch     *codepatch;
    const realmrun_campaign_game *campaign;
    const realmrun_hero          *heroes;
    int                           hero_count;
    const realmrun_quest_side    *quests;
    int                           quest_count;
    const realmrun_diplo_state   *diplomacy;
    const realmrun_seats         *seats;
    const realmrun_hero          *hero_state;
    int                           hero_state_count;
    const uint8_t                *frontend;     /* opaque section 9 payload */
    size_t                        frontend_len; /* 0 / NULL => no section */
    const realmrun_history       *history;      /* optional turn-by-turn history */
    const realmrun_save_meta     *meta;
} realmrun_savegame;

/* Exact byte size a save of `sv` occupies (0 on a NULL `sv` / NULL `sv->game`
 * or a hero/quest count outside [0, its cap]). */
size_t realmrun_savegame_size(const realmrun_savegame *sv);

/* Serialise `sv` into `buf` (capacity `cap`); *out_len (if non-NULL) gets the
 * bytes written. REALMRUN_E_INVALID on bad args / an out-of-range hero/quest
 * count, REALMRUN_E_OVERRUN if cap < realmrun_savegame_size(sv). */
realmrun_err realmrun_savegame_save(const realmrun_savegame *sv,
                                    uint8_t *buf, size_t cap, size_t *out_len);

/* Where a load restores each section. `game`, `map` and `cfg` are REQUIRED (the
 * map's W×H must match the saved fog grid; the non-serialisable callbacks come
 * from `cfg`, as in realmrun_game_load). The rest are optional destinations:
 *
 *  - codepatch / campaign / diplomacy / seats: restored when the section is
 *    present AND a destination is supplied; a present section with a NULL
 *    destination is skipped (the caller opted out). `campaign` is identity-checked
 *    exactly as realmrun_campaign_game_progress_load (code + count must match an
 *    attached campaign). `diplomacy` and `seats` are decoded into temporaries
 *    first, so a malformed blob fails the load with every destination unchanged.
 *    *has_codepatch / *has_campaign / *has_diplomacy / *has_seats (when non-NULL)
 *    report whether a section was restored.
 *  - heroes / quests: decoded into the caller arrays. A present section with no
 *    destination or more records than `hero_cap` / `quest_cap` is REJECTED with
 *    REALMRUN_E_OVERRUN (so restorable data is never silently dropped).
 *    *hero_count / *quest_count (when non-NULL) get the number decoded (0 when
 *    the section is absent).
 *
 * On ANY error no destination is mutated. */
typedef struct {
    realmrun_game              *game;  /* required */
    const realmrun_map         *map;   /* required; W×H must match saved fog */
    const realmrun_game_config *cfg;   /* required; re-attached callbacks */

    realmrun_codepatch         *codepatch;
    int                        *has_codepatch;

    realmrun_campaign_game     *campaign;
    int                        *has_campaign;

    realmrun_hero              *heroes;
    int                         hero_cap;
    int                        *hero_count;

    realmrun_quest_side        *quests;
    int                         quest_cap;
    int                        *quest_count;

    realmrun_diplo_state       *diplomacy;
    int                        *has_diplomacy;

    realmrun_seats             *seats;
    int                        *has_seats;

    realmrun_hero              *hero_state;
    int                         hero_state_cap;
    int                         *hero_state_count;
    int                         *has_hero_state;
    const realmrun_her         *her_records;
    size_t                      her_count;
    const realmrun_itm         *itm_records;
    size_t                      itm_count;

    uint8_t                    *frontend;      /* optional destination for the
                                                * opaque section 9 payload; NULL
                                                * => the caller opted out and a
                                                * present section is skipped */
    size_t                      frontend_cap;
    size_t                     *frontend_len;  /* bytes restored (0 when absent) */
    int                        *has_frontend;

    realmrun_history           *history;
    int                        *has_history;
    realmrun_save_meta         *meta;          /* NULL skips RRMT decoding */
    int                        *has_meta;      /* whether metadata was restored */
} realmrun_savegame_dst;

/* Restore a blob produced by realmrun_savegame_save into `dst`. Error codes as
 * documented in the file header; atomic on failure. */
realmrun_err realmrun_savegame_load(const realmrun_savegame_dst *dst,
                                    const uint8_t *buf, size_t len);

#endif
