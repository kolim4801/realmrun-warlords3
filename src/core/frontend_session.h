/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_FRONTEND_SESSION_H
#define REALMRUN_FRONTEND_SESSION_H

#include "game.h"
#include <stddef.h>
#include <stdint.h>

#include "bmp.h"
#include "error.h"
#include "gamedata.h"   /* record pools attached to the game (audit item 2) */
#include "hero.h"       /* per-side hero + 4-slot item satchel (T-M5-03) */
#include "map_render.h"
#include "movement.h"   /* realmrun_path_scratch */
#include "ruin_search.h" /* searched-once ruin state (W3CP audit item 12) */
#include "scenario.h"
#include "session.h"

/* Incomplete campaign carry-over (campaign_game.h), borrowed via
 * realmrun_frontend_opts.campaign_carry below (P2-CAMPAIGN-REWARD-AI-OPEN). */
struct realmrun_campaign_carry;

/* SDL-FREE front-end session glue (T-M6-05a), pure C11, no SDL, unit-testable
 * headless. This is the policy half of the playable SDL front-end: it owns a
 * scenario handle + a live realmrun_session (diplomacy on) and the scrollable
 * map viewport over it, and exposes exactly the four operations the SDL loop
 * drives from input/quit:
 *
 *   - open   : open a scenario directory, init the session (or load a save) and
 *              build the map scene + display palette + an AI path scratch;
 *   - render : draw the current map viewport into the caller's 8-bit indexed
 *              framebuffer via the existing src/core/map_render path (allocates
 *              nothing — D-019 per-frame budget);
 *   - step   : the "end turn" action — run the AI for the current side (when it
 *              is an AI side) then end the turn, advancing to the next side;
 *   - save   : serialise the session to a file (the --save-on-quit path).
 *
 * Scroll/zoom mutators mirror the map-viewer (tools/mapview_main.c) so the SDL
 * loop stays a thin reader. Everything SDL-specific (window, texture, event
 * pump, controller device) lives in src/platform/sdl_loop.c; this module never
 * touches a display. The only heap use is at open (scenario buffers, minimap
 * decode, one AI scratch block) and it is released by _close; render/step/scroll
 * allocate nothing.
 *
 * The display palette is the STRAT_L/S embedded palette when the scenario ships
 * one (its indices share the framebuffer palette with the TERRCOL ramps), else a
 * deterministic synthetic spread — the same choice the map-viewer makes. */

/* Bound on a --load save blob read at open (16 MiB). A scenario save is far
 * smaller; the cap only stops a pathological/hostile file from being slurped
 * whole. A file larger than this is rejected with REALMRUN_E_INVALID. */
#define REALMRUN_FRONTEND_LOAD_MAX (16u * 1024u * 1024u)

/* Launch inputs for a front-end session. Zero-initialise, then set at least
 * `scenario_dir`. `load_path` NULL => a fresh session_init; non-NULL => load
 * that save over the opened scenario's map. */
typedef struct {
    const char *scenario_dir;   /* required: a Warlords III scenario directory */
    const char *load_path;      /* optional: a session save to load (<=16 MiB) */
    uint64_t    seed;           /* game RNG seed (session_init path) */
    realmrun_victory_cond victory_cond; /* P1-VICTORY built-in condition; zeroed = default */
    int32_t     start_treasury; /* per-player starting gold (session_init path) */
    unsigned    tile_px;        /* initial zoom (pixels/tile); 0 => default 8 */
    int         ai_difficulty;  /* difficulty passed to session_ai_turn */
    unsigned    ai_mask;        /* bit s set => side s plays via the AI on step;
                                 * 0 (when have_ai_mask 0) => every player side (1..7) is AI;
                                 * ignored on load_path when the save contains SEC_SEATS */
    int         have_ai_mask;   /* 1 when ai_mask was explicitly provided (even if 0);
                                 * ignored on load_path when the save contains SEC_SEATS */
    realmrun_seats *seats;      /* optional borrowed seat manager (T-M4-06; NULL => detached) */
    /* Optional game-data root (T-M5-05 audit item 2): when data_dir is set on a
     * NEW game (load_path NULL), the session opens a VFS over it, loads every
     * ARMY/HERO/SPELL/ITEMS record + the rules file (rules_name, e.g.
     * "Default.rul"/"Frontier.rul"; NULL = none) and attaches them to the game
     * config, so the audited W3CP behaviours (F-11 hero hits, F-12 strong
     * neutrals, F-05/F-06/F-07 spells, F-20 build turns) run on the user's own
     * data. Missing files degrade to the neutral placeholders (gamedata.h). */
    const char *data_dir;
    const char *overlay_dir;    /* optional VFS overlay root; NULL = no overlay */
    const char *rules_name;
    /* Optional initial codepatch configuration for a new game (12-wire3a).
     * When NULL, realmrun_frontend_session_open initialises fs->codepatch from
     * realmrun_codepatch_defaults. Loaded saves (load_path != NULL) keep their
     * stored codepatch behaviour. */
    const realmrun_codepatch *codepatch;

    const realmrun_newgame_setup *setup; /* optional SIDES.DAT new-game setup (T-M4-06 slice 2;
                                          * ignored when load_path != NULL) */
    int         hidden_map;        /* 1 => unexplored tiles shrouded in black (Hidden Map / Psycho) */
    int         opt_diplomacy_off; /* 1 => Diplomacy disabled from Setup options */
    int         opt_quests_off;    /* 1 => Hero Quests disabled from Setup options */
    /* Optional borrowed campaign carry-over (P2-CAMPAIGN-REWARD-AI-OPEN): when
     * set on a NEW game (load_path NULL), _open applies it onto the session's
     * game via realmrun_campaign_carry_apply BEFORE the automatic opening AI
     * turns (and before scene build), so the AI plays with the carried reward
     * layer / treasury / heroes in place. A loaded save (load_path != NULL)
     * already carries its applied layer (RRGS v8) and never re-applies (a
     * second apply would double-grant rewards + movement). NULL => no carry. */
    const struct realmrun_campaign_carry *campaign_carry;
    int skip_opening_ai; /* 1 => defer opening AI turns (e.g. before .SAV import) */
} realmrun_frontend_opts;

#define REALMRUN_FRONTEND_MAX_GROUND_ITEMS 64
#define REALMRUN_FRONTEND_MAX_SITES 256
#define REALMRUN_FRONTEND_MAX_RUIN_ITEMS   64
#define REALMRUN_FRONTEND_HEROES_PER_SIDE  5
#define REALMRUN_FRONTEND_HERO_POOL        40 /* 8 sides x 5 slots */

typedef struct {
    int           used;
    uint16_t      x, y;
    uint8_t       icon_idx; /* ITEMS.PCX 0..31 sprite index */
    realmrun_item item;
} realmrun_ground_item;

typedef struct {
    int           used;
    int           ruin_index; /* -1 if unmatched */
    uint8_t       icon_idx;
    realmrun_item item;
} realmrun_ruin_item_slot;

/* Pending "Hero Offers to Join!" turn-start hire offer (Default.rul [HEROES] &
 * [ALLIES]: FirstHeroCost / NextHeroCost, FirstHeroChance / NextHeroChance,
 * BonusHeroesIfNoneTurn, NewHeroAllies). */
typedef struct {
    int      pending;       /* 1 if an offer awaits the human side */
    int      side;          /* 1..7 */
    int      her_index;     /* 0..her_count-1 in gamedata->hers (-1 fallback) */
    int      female;        /* 0 = male (*M.PCX), 1 = female (*F.PCX) */
    int32_t  cost;          /* gold hiring fee */
    int      ally_count;    /* retinue allies joining with hero (0..4) */
    char     name[REALMRUN_HERO_NAME + 1];
    char     class_name[36];
} realmrun_hero_offer;

/* Caller-owned aggregate. Zero-initialise before _open; free with _close. All
 * fields are owned/borrowed by this struct and must not be poked directly by the
 * platform layer except through the accessors below. The struct carries a tag
 * so the SDL loop can forward-declare it (sdl_loop.h) without this header. */
/* Gameplay SFX event ids (P0-WIRE-SFX). The SDL layer maps each to one
 * lazily-loaded `sounds/<name>.wav` (?) - native placeholder names, the
 * original sound-set mapping is unmeasured (LEGAL.md clean-room: documented
 * (?) instead of guessing original file data); a missing file is a silent
 * no-op. */
typedef enum {
    REALMRUN_SFX_COMBAT = 0,     /* a battle was resolved */
    REALMRUN_SFX_RUIN_SEARCH,    /* a ruin search was applied */
    REALMRUN_SFX_CITY_CAPTURE,   /* a city changed owner */
    REALMRUN_SFX_QUEST_DONE,     /* a hero quest was completed */
    REALMRUN_SFX_LEVELUP,        /* a hero reached a new level */
    REALMRUN_SFX_COMBAT_ATT_HIT,
    REALMRUN_SFX_COMBAT_DEF_HIT,
    REALMRUN_SFX_COMBAT_ATT_DEAD,
    REALMRUN_SFX_COMBAT_DEF_DEAD,
    REALMRUN_SFX_MOVE_LAND,
    REALMRUN_SFX_MOVE_WATER,
    REALMRUN_SFX_RUIN_OK,
    REALMRUN_SFX_RUIN_DIE,
    REALMRUN_SFX_SPELL_CAST,
    REALMRUN_SFX_SPELL_DISPEL,
    REALMRUN_SFX_SPELL_BANISH,
    REALMRUN_SFX_SPELL_SHATTER,
    REALMRUN_SFX_CITY_RAZE,
    REALMRUN_SFX_TURN_START,
    REALMRUN_SFX_TURN_END,
    REALMRUN_SFX_UI_CLICK,
    REALMRUN_SFX_VICTORY,
    REALMRUN_SFX_DEFEAT,
    REALMRUN_SFX_COUNT
} realmrun_sfx_event;

typedef struct realmrun_frontend_session {
    realmrun_scenario   *scn;         /* owned (realmrun_scenario_close) */
    realmrun_session     session;     /* value; freed by session_free */
    realmrun_game_config cfg;         /* borrowed codepatch points into this */
    realmrun_codepatch   codepatch;   /* storage for the init/loaded codepatch */

    realmrun_terrcol     terrcol;     /* valid when have_terrcol */
    int                  have_terrcol;
    realmrun_bmp         strat;        /* decoded minimap; .pixels NULL if absent */
    int                  have_strat;
    realmrun_map_scene   scene;        /* borrowed inputs into scn */
    realmrun_map_view    view;         /* scroll/zoom state */
    uint8_t              palette[768]; /* display palette (768 = 256*RGB) */

    /* Persistent viewport terrain cache (zero per-frame alloc; D-019). */
    uint8_t *terrain_cache;
    size_t   terrain_cache_cap;
    int      tc_valid;
    int      tc_w;
    int      tc_h;
    int      tc_sprites_hidden;
    long     tc_scroll_x;
    long     tc_scroll_y;
    unsigned tc_tile_px;
    unsigned tc_anim_tick;
    int      tc_shade_areas;
    uint64_t tc_scene_sig;
    const realmrun_map *tc_map;
    const realmrun_map_sprites *tc_sprites;

    realmrun_path_scratch scratch;     /* AI working block; .buf NULL => allocating fallback */

    /* Game-data pools (T-M5-05 audit item 2): heap-allocated at open when
     * opts->data_dir is given (new games) — the ~200 KB pool must not bloat
     * stack-allocated sessions — and the game's borrowed
     * arms/her/itm/spell tables + rules point into it; data_vfs is the VFS
     * over the data root. Both released by _close; NULL without --data. */
    realmrun_gamedata *gamedata;
    realmrun_vfs     *data_vfs;
    realmrun_map_sprites *sprites;
    struct realmrun_hero_names *hero_names;

    unsigned ai_mask;
    int      have_ai_mask;
    int      ai_difficulty;
    int      has_setup_ai_levels;               /* 1 when per-side ai_levels came from opts->setup */
    uint8_t  ai_levels[REALMRUN_GAME_MAX_SIDES]; /* per-side AI level from setup */
    int      defeated;                 /* 1 when last human side is eliminated (T-M4-06) */
    int      victory_shown_seq;        /* conquest-journal seq already shown (F-08) */
    realmrun_ruin_search_state ruin_search; /* searched-once ruins (item 12, runtime-only) */
    uint32_t ruin_seen_searched[REALMRUN_GAME_MAX_SIDES][(REALMRUN_RUIN_SEARCH_TRACKED + 31) / 32];
    uint8_t site_razed[REALMRUN_FRONTEND_MAX_SITES];
    uint8_t site_owner[REALMRUN_FRONTEND_MAX_SITES];
    uint8_t site_used_turn[REALMRUN_FRONTEND_MAX_SITES];
    uint8_t site_visited_mask[REALMRUN_FRONTEND_MAX_SITES];
    int      hidden_map;
    int      opt_diplomacy_off;
    int      opt_quests_off;
    realmrun_hero        side_heroes[REALMRUN_GAME_MAX_SIDES];
    uint8_t              side_hero_item_icons[REALMRUN_GAME_MAX_SIDES][REALMRUN_ITEM_SLOTS];
    realmrun_ground_item ground_items[REALMRUN_FRONTEND_MAX_GROUND_ITEMS];
    realmrun_ruin_item_slot ruin_items[REALMRUN_FRONTEND_MAX_RUIN_ITEMS];

    /* Live multi-hero pool (up to MaxHeroesPerSide=5 per player side, wired to
     * session.game.heroes when gamedata is loaded), join offers, level-up /
     * death notifications, temple blessings, and quest map targets: */
    realmrun_rng         hero_rng;
    realmrun_hero        hero_pool[REALMRUN_FRONTEND_HERO_POOL];
    int                  hero_sides[REALMRUN_FRONTEND_HERO_POOL];
    int                  hero_moves[REALMRUN_FRONTEND_HERO_POOL];
    uint8_t              hero_female[REALMRUN_FRONTEND_HERO_POOL];
    uint16_t             hero_last_x[REALMRUN_FRONTEND_HERO_POOL];
    uint16_t             hero_last_y[REALMRUN_FRONTEND_HERO_POOL];
    uint32_t             hero_blessed_mask[REALMRUN_FRONTEND_HERO_POOL];
    uint8_t              hero_item_icons[REALMRUN_FRONTEND_HERO_POOL][REALMRUN_ITEM_SLOTS];
    int                  side_active_hero[REALMRUN_GAME_MAX_SIDES];
    int                  side_paid_hires[REALMRUN_GAME_MAX_SIDES];
    realmrun_hero_offer  hero_offer;
    int                  pending_levelup_hero; /* -1 = none, 0..39 = pool hid, 100+s = side fallback */
    /* Per-hero level-up queue: every human hero that levels up gets its own
     * DLG_ABIL screen, one after another (original behaviour), even when
     * several heroes level up in the same battle. */
    uint8_t              levelup_pending[REALMRUN_FRONTEND_HERO_POOL];
    uint8_t              side_levelup_pending[REALMRUN_GAME_MAX_SIDES];
    int                  pending_death_side;   /* 0 = none, 1..7 = human side */
    int                  pending_death_her_index;
    int                  pending_death_female;
    int                  pending_death_dropped;
    char                 pending_death_name[REALMRUN_HERO_NAME + 1];

    uint8_t              quest_target_kind[REALMRUN_GAME_MAX_SIDES][REALMRUN_QUEST_SLOTS]; /* 0=hunt, 1=city, 2=ruin/site */
    uint16_t             quest_target_x[REALMRUN_GAME_MAX_SIDES][REALMRUN_QUEST_SLOTS];
    uint16_t             quest_target_y[REALMRUN_GAME_MAX_SIDES][REALMRUN_QUEST_SLOTS];
    uint8_t              quest_target_goal[REALMRUN_GAME_MAX_SIDES][REALMRUN_QUEST_SLOTS];
    char                 quest_target_name[REALMRUN_GAME_MAX_SIDES][REALMRUN_QUEST_SLOTS][24];
    int                  pending_quest_done_side;
    int                  pending_quest_reward_type;
    long                 pending_quest_reward_amt;
    long                 pending_quest_xp;
    char                 pending_quest_title[36];

    /* Gameplay SFX event counters (audit item P0-WIRE-SFX): core gameplay
     * (combat resolution, ruin search, city capture, quest completion, hero
     * level-up) bumps these; the SDL front-end drains them once per frame and
     * triggers the matching sound (src/platform/sdl_loop.c sfx bank). The core
     * only counts events - no audio code lives here - so the notify/poll
     * round-trip is unit-testable without SDL (tests/test_sfx_events.c). */
    uint8_t              sfx_pending[REALMRUN_SFX_COUNT];
    uint8_t              sfx_has_pos[REALMRUN_SFX_COUNT];
    int16_t              sfx_x[REALMRUN_SFX_COUNT];
    int16_t              sfx_y[REALMRUN_SFX_COUNT];

    int      opened;                   /* 1 once _open succeeded */
    int      loaded_from_save; /* 1 when opened via opts->load_path */
    int      sav_imported; /* 1 once realmrun_sav_import_to_session_ex succeeded */
    char scenario_name[64];          /* retained for save slot metadata */
} realmrun_frontend_session;

/* SFX event bus (P0-WIRE-SFX): notify bumps the per-event counter (saturating
 * at 255, so a drained frame never wraps), poll returns the pending count and
 * clears it. Both tolerate NULL sessions and out-of-range event ids. */
void realmrun_frontend_notify_sfx(realmrun_frontend_session *fs,
                                  realmrun_sfx_event ev);
void realmrun_frontend_notify_sfx_at(realmrun_frontend_session *fs,
                                     realmrun_sfx_event ev, unsigned x, unsigned y);
unsigned realmrun_frontend_poll_sfx(realmrun_frontend_session *fs,
                                    realmrun_sfx_event ev);
unsigned realmrun_frontend_poll_sfx_at(realmrun_frontend_session *fs,
                                       realmrun_sfx_event ev, int *out_has_pos,
                                       int *out_x, int *out_y);

/* --- city-conquest Victory view feed (W3CP F-08, "Warlords III Code Patch by
 * trixy") -----------------------------------------------------
 *
 * The game's runtime conquest journal (realmrun_conquest, game.h) feeds the
 * Victory view (src/ui/victory_view.h). This pure query/ack pair keeps the
 * frontend SDL-free and unit-testable: the HUD polls pending_conquest at sync
 * time and acknowledges the journal sequence once the player closes the view.
 * Only captures by a HUMAN-controlled side surface (an AI side's conquests
 * during its auto-advanced turn must not interrupt hotseat play). */

typedef struct {
    int         seq;        /* journal sequence (monotonic, matches realmrun_conquest) */
    int         city_index; /* index into the game's city table */
    int         prev_owner; /* owner before the capture (0 = neutral) */
    int         new_owner;  /* capturing side id */
    uint8_t     level;      /* city level tier at capture time (0..3) */
    const char *city_name;  /* BORROWED from the city table; valid until the
                             * next session mutation; never NULL ("" fallback) */
} realmrun_frontend_conquest;

/* Open the scenario, start (or load) the session and build the render scene.
 * REALMRUN_E_INVALID on bad args, REALMRUN_E_NOT_FOUND for a missing scenario /
 * load file, REALMRUN_E_INVALID for a load file over REALMRUN_FRONTEND_LOAD_MAX,
 * REALMRUN_E_NOMEM on allocation failure, otherwise the scenario/session error.
 * On any failure nothing is left allocated (safe to discard `fs`). */
realmrun_err realmrun_frontend_session_open(realmrun_frontend_session *fs,
                                            const realmrun_frontend_opts *opts);

/* Release every owned resource and zero `fs` (safe on a zeroed/never-opened fs). */
void realmrun_frontend_session_close(realmrun_frontend_session *fs);

/* (Re)size the map viewport to `view_w` x `view_h` framebuffer pixels, keeping
 * the scroll clamped. Call once the platform layer knows its framebuffer size
 * (and again on a logical-size change). No-op / no alloc. */
void realmrun_frontend_session_invalidate_terrain(realmrun_frontend_session *fs);
int realmrun_frontend_session_anim_dirty_rects(const realmrun_frontend_session *fs,
    int dst_x, int dst_y, int fb_w, int fb_h, realmrun_rect *out_rects, int max_rects);

void realmrun_frontend_session_set_viewport(realmrun_frontend_session *fs,
                                            int view_w, int view_h);

/* Render the current map viewport into `fb` (fb_w x fb_h, 8-bit indexed, row
 * pitch fb_w) at offset (0,0) via realmrun_map_render. Allocates nothing. The
 * palette for `fb` is realmrun_frontend_session_palette(). No-op if fs/ fb bad. */
void realmrun_frontend_session_render(realmrun_frontend_session *fs,
                                      uint8_t *fb, int fb_w, int fb_h);

/* Render the current map viewport into `fb` (fb_w x fb_h, 8-bit indexed, row
 * pitch fb_w) at offset (dst_x, dst_y) via realmrun_map_render. */
void realmrun_frontend_session_render_at(realmrun_frontend_session *fs,
                                         uint8_t *fb, int fb_w, int fb_h,
                                         int dst_x, int dst_y);

/* The 768-byte display palette for the rendered framebuffer, or NULL if fs is
 * NULL. Stable across render calls (set at open). */
const uint8_t *realmrun_frontend_session_palette(const realmrun_frontend_session *fs);

/* Parse a comma-separated list of 1-based side numbers ("1,2,3") into an
 * ai_mask bitmask, or "none" for mask 0 (pure human hotseat). Each side number
 * must be >= 1 and < side_count (for a scenario with side_count sides,
 * 2 <= side_count <= REALMRUN_GAME_MAX_SIDES (9): player sides 1..8).
 * Returns REALMRUN_OK on success, REALMRUN_E_INVALID on any parse error
 * (NULL args, empty string, side_count out of range, non-digit, garbage,
 * trailing/leading comma, out-of-range side). */
realmrun_err realmrun_frontend_session_parse_ai_sides(const char *list,
                                                      int side_count,
                                                      unsigned *out_mask);

/* Validate an AI difficulty value (1..3 per REALMRUN_AI_DIFFICULTY_MIN..MAX).
 * Returns REALMRUN_OK if valid, REALMRUN_E_INVALID otherwise. */
realmrun_err realmrun_frontend_session_validate_ai_difficulty(int difficulty);

/* Resolve the AI difficulty used for `side`'s next realmrun_session_ai_turn:
 * the per-side setup AI level (hotseat seats / parsed setup levels) when the
 * session carries them, else fs->ai_difficulty (setup wizard / --ai-difficulty,
 * 0 => core default inside the turn). Single source for the headless turn path
 * (step_ai_side) and the graphical SDL loop (P1-AI-WIRE). */
int realmrun_frontend_session_ai_difficulty(const realmrun_frontend_session *fs,
                                            int side);

/* The side whose turn it currently is (game.current): a player id 1..7, or -1 if
 * none / fs invalid. */
int realmrun_frontend_session_current_side(const realmrun_frontend_session *fs);

/* The number of sides in the session's game (up to REALMRUN_GAME_MAX_SIDES (9)),
 * or 0 if fs is invalid / not opened. */
int realmrun_frontend_session_side_count(const realmrun_frontend_session *fs);

/* The "end turn" action:
 * - The current side's turn is already begun (at open for a fresh scenario, or
 *   immediately after the preceding realmrun_session_end_turn).
 * - Without an explicit AI mask (opts->have_ai_mask 0, i.e. no --ai-sides),
 *   steps exactly one side per call (no auto-advance).
 * - With an explicit AI mask (opts->have_ai_mask 1): after stepping the current
 *   side, consecutive AI sides are stepped automatically
 *   (realmrun_session_ai_turn -> realmrun_session_end_turn ->
 *   realmrun_game_begin_turn for the newly active side) until the current
 *   side is human, with a hard bound of at most one step per side per call
 *   (tracked via a stepped bitmask, stopping before any side is stepped a
 *   second time even if a side is eliminated mid-round).
 * Returns the winning side id (>=1) when the game is decided, or -1 if it
 * continues / fs invalid / no side. */
int realmrun_frontend_session_end_turn(realmrun_frontend_session *fs);

/* Scroll the viewport by (dx,dy) framebuffer pixels (clamped). Returns 1 if the
 * scroll actually changed (so the platform marks the frame dirty), else 0. */
int realmrun_frontend_session_scroll(realmrun_frontend_session *fs, int dx, int dy);

/* Zoom by `delta` pixels/tile (clamped to >=1), keeping the centre tile.
 * Returns 1 if the zoom changed (mark dirty), else 0. */
int realmrun_frontend_session_zoom(realmrun_frontend_session *fs, int delta);

/* Serialise the session to a newly heap-allocated RRSV blob (including
 * section 9 frontend state). Caller owns *out_buf and frees it with free(). */
realmrun_err realmrun_frontend_session_save_blob(const realmrun_frontend_session *fs,
                                                 uint8_t **out_buf,
                                                 size_t *out_len);

/* Restore an RRSV blob (including optional section 9 frontend state) into an
 * already-opened session atomically (validates section 9 before loading). */
realmrun_err realmrun_frontend_session_load_blob(realmrun_frontend_session *fs,
                                                 const uint8_t *blob,
                                                 size_t len);

/* Serialise the session to `path` (the --save-on-quit blob). REALMRUN_E_INVALID
 * on bad args / an invalid session, REALMRUN_E_IO if the file cannot be written,
 * REALMRUN_E_NOMEM on allocation failure. */
realmrun_err realmrun_frontend_session_save_file(const realmrun_frontend_session *fs,
                                                 const char *path);

/* --- hotseat turn-flow hooks (T-M4-06, S-M4-02) ----------------------- */

/* Attach (or, with NULL, detach) a borrowed `realmrun_seats` manager to `fs`.
 * Convention: `seats->sides[s]` maps 1:1 to `fs->session.game.sides[s]`
 * (`0..side_count-1`), with slot 0 (`REALMRUN_SIDE_NEUTRAL`) unused
 * (`REALMRUN_SIDE_UNUSED`) and player sides at `1..side_count-1`. When attached
 * to an opened session, derives `fs->ai_mask` from `seats`, syncs side capitals,
 * activates the current human side's seat, centers the map viewport on its
 * capital, and raises the turn hand-over banner. */
void realmrun_frontend_session_attach_seats(realmrun_frontend_session *fs,
                                            realmrun_seats *seats);

int realmrun_frontend_session_banner_up(const realmrun_frontend_session *fs);
int realmrun_frontend_session_modals_up(const realmrun_frontend_session *fs);
int realmrun_frontend_session_sprites_hidden(const realmrun_frontend_session *fs);
int realmrun_frontend_session_stack_palette_hidden(const realmrun_frontend_session *fs);
int realmrun_frontend_session_is_paused(const realmrun_frontend_session *fs);
int realmrun_frontend_session_is_defeated(const realmrun_frontend_session *fs);

/* Confirm input for the hotseat turn flow: if the hand-over banner is up,
 * dismisses it (restoring tactical sprites/stack palette) and raises start-of-turn
 * modals; else if start-of-turn modals are up, dismisses them into active play.
 * Blocked while paused due to controller disconnect. Returns 1 on transition. */
int realmrun_frontend_session_confirm(realmrun_frontend_session *fs);

/* Resign the current human side (S-M4-02 §7): razes its cities to rubble, removes
 * its stacks, marks the side and seat eliminated, and either enters the defeat
 * state (when the last human side is eliminated) or advances the turn (stepping
 * any AI sides in between and activating + raising the hand-over banner for the
 * next live human side). */
realmrun_err realmrun_frontend_session_resign(realmrun_frontend_session *fs);

/* --- city-conquest Victory view feed (W3CP F-08) ------------------------- */

/* Copy the newest not-yet-shown conquest by a HUMAN-controlled side into `*out`
 * (city_name borrows the city table) and return 1, or return 0 (leaving `*out`
 * untouched) when nothing is pending: no conquest yet, the journal sequence was
 * already acknowledged, or the latest capture was by an AI/neutral side. */
int realmrun_frontend_session_pending_conquest(const realmrun_frontend_session *fs,
                                               realmrun_frontend_conquest *out);

/* Acknowledge every journal sequence up to the current one (the player closed
 * the Victory view). No-op on an unopened fs. */
void realmrun_frontend_session_ack_conquest(realmrun_frontend_session *fs);

/* --- Hero satchel & overland dropped item bags (ITEMS.PCX / .ITM) -------- */

/* Extract the 0..31 ITEMS.PCX icon index from a decoded `.ITM` record
 * (`(u16_le(itm->raw + 0xb0) / 4u) % 32u`; falls back to 10 = sword). */
uint8_t realmrun_itm_icon_index(const realmrun_itm *itm);

/* Place `item` into an overland leather pouch on tile `(x, y)`. Returns 1 on
 * success, 0 if bad args or the ground-item pool is full. */
int realmrun_frontend_drop_ground_item(realmrun_frontend_session *fs,
                                       unsigned x, unsigned y,
                                       const realmrun_item *item,
                                       uint8_t icon_idx);

/* Deterministically draw a `.ITM` artifact (or synthetic fallback when no
 * `.ITM` pool is loaded) using `fs->session.game.rng`, equip it into `side`'s
 * hero satchel, or drop it onto `(x, y)` if all 4 satchel slots are full.
 * Returns 1 on success, populating optional `out_item`, `out_icon`, and
 * `out_dropped` (1 if dropped on ground, 0 if equipped). */
int realmrun_frontend_grant_random_item(realmrun_frontend_session *fs,
                                        int side, unsigned x, unsigned y,
                                        realmrun_item *out_item,
                                        uint8_t *out_icon,
                                        int *out_dropped);

/* Drop item `slot` (0..3) from `side`'s hero satchel onto overland tile
 * `(x, y)`. Returns 1 on success, 0 if empty/invalid or ground pool full. */
int realmrun_frontend_drop_hero_item(realmrun_frontend_session *fs,
                                     int side, int slot,
                                     unsigned x, unsigned y);

/* Drop all occupied items from `side`'s hero satchel onto overland tile
 * `(x, y)` (e.g. when the side's hero/commander stack perishes). Returns the
 * number of items dropped. */
int realmrun_frontend_drop_all_hero_items(realmrun_frontend_session *fs,
                                          int side, unsigned x, unsigned y);

/* Check whether a ground item bag rests at `(x, y)` (1 if yes, 0 otherwise). */
int realmrun_frontend_has_ground_item_at(const realmrun_frontend_session *fs,
                                         unsigned x, unsigned y);

/* Pick up one ground item at `(x, y)` into `side`'s hero satchel if `side` has
 * a free slot (`count < REALMRUN_ITEM_SLOTS`). Returns 1 on pickup (populating
 * optional `out_item` and `out_icon`), 0 if none present or satchel is full. */
int realmrun_frontend_pickup_ground_item(realmrun_frontend_session *fs,
                                         int side, unsigned x, unsigned y,
                                         realmrun_item *out_item,
                                         uint8_t *out_icon);

/* Claim any predetermined ITEM.INI (flag & 0x100) artifact stored in
 * `ruin_index` when searching a ruin. Returns number of items granted/dropped,
 * populating `out_first_*` for the first item claimed. */
int realmrun_frontend_claim_ruin_items(realmrun_frontend_session *fs,
                                       int ruin_index, int side,
                                       unsigned x, unsigned y,
                                       realmrun_item *out_first_item,
                                       uint8_t *out_first_icon,
                                       int *out_first_dropped);

/* --- Hero roster, hiring ("Hero Offers to Join"), level-up, quests & spells */

int realmrun_frontend_side_hero_count(const realmrun_frontend_session *fs,
                                      int side);

int realmrun_frontend_hero_for_stack(const realmrun_frontend_session *fs,
                                     int stack_index);

realmrun_hero *realmrun_frontend_active_hero(realmrun_frontend_session *fs,
                                             int side, int *out_hid,
                                             int *out_female);

const realmrun_hero *realmrun_frontend_active_hero_const(
    const realmrun_frontend_session *fs, int side, int *out_hid,
    int *out_female);

const uint8_t *realmrun_frontend_active_hero_icons_const(
    const realmrun_frontend_session *fs, int side);

int realmrun_frontend_cycle_active_hero(realmrun_frontend_session *fs,
                                        int side, int dir);

void realmrun_frontend_focus_stack_hero(realmrun_frontend_session *fs,
                                        int stack_index);

void realmrun_frontend_sync_heroes(realmrun_frontend_session *fs);

void realmrun_frontend_mark_ruin_seen_searched(realmrun_frontend_session *fs, int side, int ruin_index);
void realmrun_frontend_sync_visible_ruins(realmrun_frontend_session *fs, int side);
int realmrun_frontend_ruin_seen_searched(const realmrun_frontend_session *fs, int side, int ruin_index);
int realmrun_frontend_name_has_sage(const char *name);

/* Roll a turn-start hero hire offer for `side` (pass `force != 0` to bypass
 * probability/gold gates in tests or guaranteed events). For AI sides, auto-
 * hires when affordable; for human sides, populates `fs->hero_offer`.
 * Returns 1 if an offer was queued or auto-hired, 0 otherwise. */
int realmrun_frontend_roll_hero_offer(realmrun_frontend_session *fs,
                                      int side, int force);

int realmrun_frontend_accept_hero_offer(realmrun_frontend_session *fs,
                                        int *out_hid);

void realmrun_frontend_decline_hero_offer(realmrun_frontend_session *fs);

/* Award `xp` to the hero leading `stack_index` (or `side`'s active hero if
 * `stack_index < 0`). Queues `fs->pending_levelup_hero` on human level-up (or
 * auto-learns tiers on AI level-up). Returns levels gained. */
int realmrun_frontend_award_side_hero_xp(realmrun_frontend_session *fs,
                                         int side, int stack_index, long xp);

/* Level-up queue. `realmrun_frontend_pending_levelup_for_side` returns the
 * hero that should be shown in `side`'s Level-Up screen next: the current
 * `pending_levelup_hero` if it belongs to `side`, else the first queued hero
 * of `side` (pool hid 0..39), `100 + side` for the side-mirror fallback, or -1
 * when nothing is queued for `side`. `realmrun_frontend_finish_levelup`
 * removes that entry and advances `pending_levelup_hero` to the next queued
 * hero (same side first), or -1 when the queue is empty. */
int realmrun_frontend_pending_levelup_for_side(const realmrun_frontend_session *fs,
                                               int side);
void realmrun_frontend_finish_levelup(realmrun_frontend_session *fs, int side);

/* Spend AP to learn 1-based `tier` (`1..10`) on `side`'s active/leveling hero,
 * applying any immediate movement-bonus effect to their live map unit. */
realmrun_err realmrun_frontend_learn_hero_skill(realmrun_frontend_session *fs,
                                                int side, int tier);

/* Human-readable label for a `.HER` / `.ITM` / `.SPL` EffectSlot (e.g.
 * `"LEADERSHIP +1"`, `"SPELL: HEAL"`, `"INCOME +25G"`). */
const char *realmrun_frontend_format_effect_slot(
    const realmrun_frontend_session *fs, const realmrun_effect_slot *slot,
    int caster_level, char *buf, size_t cap);

/* Step hook when `side`'s `stack_index` arrives on `(x, y)`: checks Temple /
 * Shrine blessings (`XPForBlessing`) and Quest target completion. Returns 1 if
 * a temple blessing or quest completion occurred. */
int realmrun_frontend_check_step_events(realmrun_frontend_session *fs,
                                        int side, int stack_index,
                                        unsigned x, unsigned y,
                                        long *out_blessed_xp);

/* Find `side`'s active quest slot (`0..REALMRUN_QUEST_SLOTS-1`), or `-1`. */
int realmrun_frontend_active_quest_slot(const realmrun_frontend_session *fs,
                                        int side);

/* Take a new quest of `diff` for `side`'s active hero, binding a live map
 * target (enemy/neutral city, unsearched ruin, or battle hunt). Returns 1 on
 * success. */
int realmrun_frontend_take_quest_for_side(realmrun_frontend_session *fs,
                                          int side,
                                          realmrun_quest_difficulty diff,
                                          int *out_slot);

int realmrun_frontend_cancel_side_quest(realmrun_frontend_session *fs,
                                        int side, int *out_penalty_turns);

/* Advance / complete any active HUNT or city-capture quest on `side` after
 * winning a battle at `(battle_x, battle_y)`. Returns 1 if completed. */
int realmrun_frontend_on_battle_won(realmrun_frontend_session *fs,
                                    int side, int stack_index,
                                    unsigned battle_x, unsigned battle_y);
int realmrun_frontend_on_battle_won_ex(realmrun_frontend_session *fs,
                                       int side, int stack_index,
                                       unsigned battle_x, unsigned battle_y,
                                       int is_defence);

/* Cast `spell_idx` (`0..spell_count-1` in the active hero's spellbook) at
 * `(target_x, target_y)` for `side`. */
realmrun_err realmrun_frontend_cast_hero_spell(realmrun_frontend_session *fs,
                                               int side, size_t spell_idx,
                                               unsigned target_x,
                                               unsigned target_y,
                                               realmrun_spell_cast_result *out);

int realmrun_frontend_raze_site(realmrun_frontend_session *fs, int site_index, int side);

int realmrun_frontend_companion_hero_on_tile(const realmrun_frontend_session *fs,
                                             int side, int hid);
int realmrun_frontend_trade_hero_item(realmrun_frontend_session *fs,
                                      int side, int src_hid, int slot, int dst_hid);
#endif
