/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_GAME_H
#define REALMRUN_GAME_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "scenario.h"
#include "city.h"
#include "codepatch.h"       /* W3CP fix switches (F-14 upkeep / F-18 site income) */
#include "codepatch_misc.h"  /* W3CP F-19/F-20 sage map size, prod time, reward pts */
#include "codepatch_units.h" /* W3CP F-11/F-12 unit/hero hits & strong neutral fill */
#include "stack.h"
#include "fog.h"
#include "movement.h" /* realmrun_move_cost_table: embark/debark cost lookups */
#include "rng.h"
#include "combat.h"          /* live stack-vs-stack attack bridge (T-M6-03b) */
#include "hero.h"            /* hero active effects, AP skill learning, XP awards */
#include "quest.h"           /* W3CP F-15/F-16/F-17 per-side quest state & dice */
#include "ruin.h"            /* ruin sage map reveal, ally budgets, quest rules */
#include "spell.h"           /* W3CP F-05/F-06 .SPL spell casting & amplification */

/* Game state + hotseat turn loop (T-M4-05, docs/FORMATS.md §"Movement, city and
 * side fields (S-M4-01d)"). Pure C11, no SDL. One caller-owned realmrun_game
 * holds every runtime table (cities, stacks, fog, per-side treasury) built from
 * a parsed scenario (scenario.h). The only heap allocation is the fog layer, made
 * once in realmrun_game_init and released by realmrun_game_free; the turn loop
 * itself allocates nothing.
 *
 * Sides. Side ids are 0..7 (SIDES slots). Side 0 is NEUTRAL — it owns neutral
 * cities, never takes a turn and never wins. The PLAYERS are the active SIDES
 * slots 1..7 (first-record-byte-nonzero, S-M4-01). They play in ascending-id
 * hotseat order. (The CITY owner byte proves 0 = neutral; the exact slot↔owner
 * offset stays (?) in S-M4-01d, so this "0 = neutral, players are the nonzero
 * owners" mapping is a documented engine choice, not a measured fact.)
 *
 * Economy/production. Begin-turn credits the current side's treasury with the
 * sum of its cities' income (@167, scaled by city level when W3CP F-13 is on),
 * subtracts upkeep on the armies it already holds (per-army upkeep from the
 * injected realmrun_upkeep_lookup, the ARM-derived @0x9e table or the neutral
 * placeholder; scaled +1/16 per city when F-14 is on), credits special-site
 * income (F-18, injected site list), then ticks each of
 * its cities' production, and on a delivery charges the army type's gold cost (the
 * (?) cost/turns come from the injected realmrun_unit_lookup, neutral placeholder
 * by default — never an original number) and spawns the unit into a stack via
 * city.h (with the F-13 level move bonus). A delivery the treasury cannot afford
 * is HELD (retried next turn); this treasury-gated, pay-on-delivery rule is a
 * neutral engine model, not an original Warlords rule. The W3CP fixes are gated by
 * the injected realmrun_codepatch (NULL => all vanilla); codepatch_fixes=off gives
 * vanilla behaviour exactly (D-011).
 *
 * Victory. Default = last side standing: a side with no cities AND no stacks is
 * eliminated; when one player remains it wins. Alternatively a declarative
 * realmrun_victory_cond selects a built-in condition (turn limit, gold, city
 * share, victory points); a pluggable realmrun_victory_fn still overrides
 * everything (condition formulas with the original game stay (?) in S-M4-01d).
 *
 * Determinism. Seeded by rng.h; all iteration is in fixed index order, so a seed
 * + a scenario fully determine the run. Save/restore uses our own versioned
 * binary format (NOT an original format; documented in docs/ARCHITECTURE.md). */

#define REALMRUN_GAME_MAX_SIDES 9 /* SIDES slots 0..8; 0 = neutral */

/* Per-side unit-bonus layer (P2-CAMPAIGN-REWARD-APPLY): additive combat
 * strength / max-hits / fog-view / move / production-time deltas a campaign
 * banks per side from the measured REWARD<i>.DAT completion boxes (the
 * campaign carry applies them, campaign_game.h). All five campaign-editor
 * bonus kinds (+1 strength/hits/view, +2 move, -1 production time) ride ONE
 * struct so the measured box-index -> kind mapping can drop in without engine
 * churn; the per-unit-type SELECTION the box values count stays (?) until a
 * Proton measurement (S-M6-01a). Vanilla games run all-zero (no change). */
typedef struct {
    int8_t strength;   /* + combat strength of the side's units (floor 0)      */
    int8_t hits;       /* + combat max hits (F-11 clamp)                       */
    int8_t view;       /* + fog sight radius of the side's stacks              */
    int8_t move;       /* + per-turn unit move points (turn refresh)           */
    int8_t production; /* + build-turns delta (editor grants -1; floor 1 turn) */
} realmrun_side_unit_bonus;

typedef struct {
    int     active;   /* 1 if this side is still in the game (players only) */
    int32_t treasury; /* gold */
    int32_t mana;     /* (?) per-side mana pool for hero spell casting (S-M5-04); persisted in RRGS v2 */
    /* Banked campaign REWARD-box bonuses (see realmrun_side_unit_bonus above);
     * persisted since RRGS v8. */
    realmrun_side_unit_bonus unit_bonus;
    int8_t applied_move_bonus;
} realmrun_side_state;

/* ------------------------------------------------------------------ */
/* W3CP F-14 (upkeep) — per-army upkeep lookup (the (?) numbers, injected)   */
/* ------------------------------------------------------------------ */

/* Per-army upkeep in gold/turn, keyed by the opaque unit `kind` tag, resolved
 * in this order (realmrun_upkeep_for_kind):
 *   1. an injected realmrun_upkeep_lookup (cfg->upkeep) overrides everything;
 *   2. otherwise, when .ARM records are attached (g->arms) and no custom
 *      g->lookup re-maps kinds, a kind < REALMRUN_GAME_HERO_KIND_BASE indexes
 *      its ARM record and the upkeep comes from realmrun_upkeep_from_arm (the
 *      measured @0x9e upkeep-candidate byte);
 *   3. otherwise the NEUTRAL placeholder realmrun_upkeep_neutral (flat
 *      REALMRUN_UPKEEP_GOLD) -- vanilla slot-index kinds, hero kinds and
 *      no-ARM games.
 * The exact original per-army upkeep numbers stay (?) in the measured data
 * (S-M4-01d / S-M1-02b): realmrun_upkeep_neutral is never an original number
 * and the @0x9e label is a documented candidate, not a confirmed fact. Vanilla
 * already has per-army upkeep incl. the manual-stated garrison discount
 * (garrisoned armies cost 1/3 -- see realmrun_upkeep_garrison_third, the (?)
 * rounding documented there); F-14 only SCALES the total (see
 * realmrun_game_upkeep_scaled). */
typedef uint16_t (*realmrun_upkeep_lookup)(uint8_t kind, void *user);

/* Neutral placeholder: every army costs REALMRUN_UPKEEP_GOLD per turn. Invented,
 * NOT an original value. `user` is ignored. */
uint16_t realmrun_upkeep_neutral(uint8_t kind, void *user);
#define REALMRUN_UPKEEP_GOLD 1u

/* Data-driven per-army upkeep from a measured .ARM record: stat byte 5
 * (@0x9e, REALMRUN_ARM_STAT_UPKEEP; measured 1..16 and correlating +0.80 with
 * the gold cost @0xe2 -- FORMATS §ARM's documented upkeep / gold-per-turn
 * candidate). Returns that byte when it lies in the measured 1..16 range,
 * else the neutral placeholder (NULL / short record / out-of-range byte: no
 * data, never an invented number). The byte's exact label stays (?). */
uint16_t realmrun_upkeep_from_arm(const realmrun_arm *arm);

/* Manual-stated garrison discount (Warlords III manual: garrisoned armies
 * cost 1/3): a stack standing on a city tile owned by its OWN side pays 1/3
 * of its per-army upkeep sum (as resolved by realmrun_upkeep_for_kind -- ARM
 * @0x9e table, injected hook or neutral placeholder alike). realmrun applies
 * the third to the STACK total rounded to nearest ((n + 1) / 3; thirds can
 * never tie at .5) -- the original rounding is not in the measured data
 * ((?), S-M4-01d), an engine choice. Pure helper; begin-turn upkeep folds
 * the garrisoned stacks' thirds into base_upkeep BEFORE F-14 scaling (see
 * realmrun_game_upkeep_scaled), so the discount composes with the fix. */
int32_t realmrun_upkeep_garrison_third(int32_t stack_upkeep_total);
#define REALMRUN_UPKEEP_GARRISON_DENOM 3

/* F-14: total per-turn upkeep from a side's `base_upkeep` (the sum of its armies'
 * per-army upkeep) under `cfg`. W3CP adds +1/16 of the base per city owned
 * (x (1 + cities/16)) when F-14 is active; returns `base_upkeep` unchanged
 * (vanilla) when it is not (`cfg` NULL or the fix off). The scaling rounding is
 * spec-open (?): realmrun rounds the extra term HALF UP in one place
 * (upkeep_city_scale in game.c); see HANDOFF-LOG. */
int32_t realmrun_game_upkeep_scaled(int32_t base_upkeep, int city_count,
                                    const realmrun_codepatch *cfg);

/* ------------------------------------------------------------------ */
/* W3CP F-18 (sites-income) — minimal injected special-site model            */
/* ------------------------------------------------------------------ */

/* No original SITE income table exists in the measured data (S-M4-01d leaves site
 * income (?)), so sites are injected as a borrowed list -- each a gold-site type
 * plus the side that owns it -- and the per-turn gold per type comes from
 * realmrun_site_income. The site-name -> type mapping is spec-open (?) ([M]/cfg). */
typedef enum {
    REALMRUN_SITE_PORT = 0, /* gold site */
    REALMRUN_SITE_TROVE,
    REALMRUN_SITE_FIELD,
    REALMRUN_SITE_MINE,
    REALMRUN_SITE_TYPE_COUNT,
} realmrun_site_type;

typedef struct {
    int                side; /* owning side; income credited to it each begin-turn */
    realmrun_site_type type;
} realmrun_site;

/* F-18: per-turn gold a gold-site of `type` yields under `cfg`. The reimplemented
 * W3CP values (ports 10, troves 20, fields 30, mines 50 gp/turn) when F-18 is
 * active; a NEUTRAL placeholder (REALMRUN_SITE_VANILLA_GOLD -- the "small" vanilla
 * income the spec marks (?)) otherwise. Out-of-range `type` -> 0. */
int32_t realmrun_site_income(realmrun_site_type type, const realmrun_codepatch *cfg);
#define REALMRUN_SITE_VANILLA_GOLD 2 /* placeholder: vanilla site income is (?) */

/* F-18: the stables special-site movement bonus under `cfg` -- +4 move when F-18
 * is active, +2 (vanilla) otherwise (both spec-stated). Pure helper; the move
 * model (src/core/movement / combat) consumes it, not wired into the turn loop. */
uint16_t realmrun_stables_move_bonus(const realmrun_codepatch *cfg);
#define REALMRUN_STABLES_MOVE_VANILLA 2u
#define REALMRUN_STABLES_MOVE_W3CP    4u

typedef struct realmrun_game realmrun_game;

/* Resolve a live stack unit's per-army upkeep under `g` following the F-14
 * chain above (injected hook -> ARM-derived -> neutral; an injected hook also
 * overrides hero kinds). Hero kinds >= REALMRUN_GAME_HERO_KIND_BASE otherwise
 * take the neutral placeholder ((?) hero per-turn upkeep; .HER carries no cost
 * field). Pure lookup, no state. */
uint16_t realmrun_upkeep_for_kind(const realmrun_game *g, uint8_t kind);

/* Victory hook: return the winning side id (>=1), or -1 if the game continues.
 * Called after each end-turn elimination pass. */
typedef int (*realmrun_victory_fn)(const realmrun_game *g, void *user);
/* Built-in alternative victory conditions (P1-VICTORY). The original scenario
 * victory definitions are not in the measured data, so parameter defaults and
 * the tie-break order are realmrun-own engine choices (documented (?)); the
 * condition kinds mirror the Warlords III setup options. */
typedef enum {
    REALMRUN_VICTORY_LAST_SIDE = 0, /* default: sole surviving side wins */
    REALMRUN_VICTORY_TURN_LIMIT,    /* turn > turn_limit: best side wins */
    REALMRUN_VICTORY_GOLD,          /* treasury >= gold_amount */
    REALMRUN_VICTORY_CITIES_PCT,    /* owns >= cities_pct % of all cities */
    REALMRUN_VICTORY_POINTS,        /* victory points >= points_amount */
} realmrun_victory_type;

typedef struct {
    realmrun_victory_type type; /* REALMRUN_VICTORY_*; 0 == last-side default */
    int turn_limit;             /* TURN_LIMIT: game ends once turn > limit */
    int gold_amount;            /* GOLD: target treasury */
    int cities_pct;             /* CITIES_PCT: target share, 1..100 */
    int points_amount;          /* POINTS: target victory points */
} realmrun_victory_cond;

/* The built-in evaluator that game init/load install unless cfg->victory
 * overrides it. `user` is &realmrun_game.victory_cond (NULL tolerated: falls
 * back to the game copy). */
int realmrun_victory_builtin(const realmrun_game *g, void *user);


/* --- city-conquest journal (W3CP F-08 wiring, "Warlords III Code Patch by
 * trixy") -----------------------------------------------------------
 *
 * Every realmrun_game_capture_city appends one record to a small bounded ring
 * journal in the game so the UI layer can raise the Victory view the original
 * shows after a conquered-city battle (BACKLOG 12g / FORMATS §S-M5-W3CP F-08;
 * the F-08 gate itself lives in src/ui/victory_view.h -- it only decides whether
 * the extra city-level line is shown). The journal is RUNTIME-ONLY feedback
 * state: it is deliberately NOT serialised into the RRGS save blob (saving
 * mid-view and reloading simply has no pending view -- documented realmrun
 * choice, no save-format change). */

#define REALMRUN_GAME_CONQUESTS_MAX 8

/* One recorded city conquest. Plain values only: the city NAME stays in the
 * city table (realmrun_city.name) and is read by index, never copied here. */
typedef struct {
    int     seq;        /* monotonic 1-based journal sequence (0 = none yet) */
    int     city_index; /* index into realmrun_game.cities */
    int     prev_owner; /* owner before the capture (0 = neutral) */
    int     new_owner;  /* capturing side id (0 = neutral razing) */
    uint8_t level;      /* city level tier at capture time (0..3) */
    int     turn;       /* round number when the capture happened */
    int     by_side;    /* the side whose turn it was (acting side) */
} realmrun_conquest;

/* Unit `kind` values >= REALMRUN_GAME_HERO_KIND_BASE index `her_records[kind -
 * REALMRUN_GAME_HERO_KIND_BASE]` when building combat stacks. */
#define REALMRUN_GAME_HERO_KIND_BASE REALMRUN_STACK_HERO_KIND_BASE

/* Optional hook mapping a live stack unit's `kind` tag to a combat unit under
 * `cfg` (F-11 unit max hits / hero base hits, F-04 ability tokens). */
typedef void (*realmrun_combat_unit_lookup)(uint8_t kind,
                                            const realmrun_codepatch *cfg,
                                            realmrun_combat_unit *out,
                                            void *user);

typedef struct {
    uint64_t             seed;           /* rng seed */
    int32_t              start_treasury; /* per-player starting gold (placeholder) */
    realmrun_unit_lookup lookup;         /* production cost/turns; NULL => arms or neutral */
    void                *lookup_user;
    unsigned             sight;          /* shared fog reveal radius override; 0 => per-move-type `sights` */
    const realmrun_fog_sight_table *sights; /* borrowed per-move-type sight table; NULL => neutral (?) */
    realmrun_victory_fn  victory;        /* NULL => built-in victory_cond evaluator */
    void                *victory_user;
    realmrun_victory_cond victory_cond;  /* built-in condition; zeroed = last-side */
    const realmrun_codepatch *codepatch; /* W3CP fix switches; NULL => all vanilla */
    realmrun_upkeep_lookup upkeep;       /* per-army upkeep; NULL => ARM-derived table, else neutral */
    void                *upkeep_user;
    const realmrun_site *sites;          /* borrowed special-site list (F-18); NULL => none */
    int                  site_count;     /* entries in `sites` */
    const realmrun_rules *rules;         /* borrowed .rul rules (F-04 combat, F-19 sage); NULL => none */
    const realmrun_arm  *arms;           /* borrowed .ARM records (F-11/F-12/F-20); NULL => placeholder */
    size_t               arm_count;
    const realmrun_her  *her_records;    /* borrowed .HER records (F-11 hero hits); NULL => placeholder */
    size_t               her_count;
    const realmrun_itm  *itm_records;    /* borrowed .ITM records (item rebind on load); NULL => none */
    size_t               itm_count;
    realmrun_combat_unit_lookup combat_lookup; /* optional kind->combat_unit hook */
    void                *combat_lookup_user;
    int                  strong_neutrals;/* 1 => fill neutral city garrisons at init (F-12); 0 => off */
    realmrun_codepatch_strength_fn neutral_strength; /* optional slot->strength for F-12 */
    void                *neutral_strength_user;
    /* Optional borrowed hero/spell pools for W3CP 12-wire2 ("Warlords III Code
     * Patch by trixy": F-05/F-06/F-07/F-15/F-16/F-17). NULL/0 => vanilla no-op: */
    realmrun_hero       *heroes;             /* borrowed mutable hero pool [0..hero_count-1]; NULL => none */
    size_t               hero_count;
    const int           *hero_sides;         /* optional side owner (1..7) per hero_id [0..hero_count-1]; NULL => side 1 */
    int                 *hero_moves;         /* optional current move allowance per hero_id [0..hero_count-1] for F-07; NULL => 0 */
    const uint16_t      *hero_warding_bits;  /* optional packed warding bits per hero_id [0..hero_count-1] for F-07; NULL => 0 */
    int                  ai_skill_min_weight;/* optional min F-07 randomized weight threshold for AI hero skill learning (default 0) */
    const realmrun_spl  *spells;             /* borrowed .SPL records [0..spell_count-1] for F-05/F-06/F-07; NULL => none */
    const char   *const *spell_stems;        /* optional 8.3 stems parallel to spells[0..spell_count-1]; NULL => match spl.name */
    size_t               spell_count;
    int32_t              start_mana;         /* initial mana for each active player side (default 0) */
    const uint8_t       *terrain_blob;
    size_t               terrain_len;
} realmrun_game_config;

#define REALMRUN_VECTOR_QUEUE_MAX 64
#define REALMRUN_VECTOR_RETRY_MAX 8u

typedef struct {
    uint8_t  active;
    uint8_t  side;
    uint8_t  kind;
    uint8_t  hits_bonus;
    uint8_t  move_type;
    uint8_t  turns_left;
    uint8_t  blessed;
    uint8_t  medal_rank;
    int8_t   strength_delta;
    int8_t   hits_delta;
    uint8_t  retry_turns;
    uint16_t move_max;
    uint16_t src_city;
    uint16_t dst_city;
} realmrun_vector_transit;

struct realmrun_game {
    int                 side_count; /* includes neutral side 0 */
    realmrun_side_state sides[REALMRUN_GAME_MAX_SIDES];
    int                 turn;       /* round number, 1-based */
    int                 current;    /* current player side id, or -1 if none left */

    realmrun_rng        rng;
    realmrun_city_table cities;
    realmrun_stack_pool stacks;
    realmrun_fog        fog;        /* owned allocation */
    uint8_t            *spell_vis;
    /* Unshared sight expires on the owning side's turn start, elimination, or alliance sync. */
    uint8_t            *legacy_vis;

    const realmrun_map *map;        /* borrowed (from the scenario / caller) */
    uint8_t terrain_blob[REALMRUN_TERRAIN_SIZE];
    size_t  terrain_len;
    realmrun_vector_transit vector_queue[REALMRUN_VECTOR_QUEUE_MAX];

    realmrun_unit_lookup lookup;
    void                *lookup_user;
    unsigned             sight;          /* shared override; 0 => per-move-type sights below */
    realmrun_fog_sight_table sights;     /* per-move-type reveal radii (raw copy, fog.h (?)) */
    int                  sights_explicit;
    realmrun_victory_fn  victory;
    void                *victory_user;
    realmrun_victory_cond victory_cond;  /* persisted (RRGS v5); user of the built-in */

    const realmrun_codepatch *codepatch;  /* borrowed; NULL => all fixes vanilla */
    realmrun_upkeep_lookup upkeep;        /* borrowed; NULL => ARM-derived table, else neutral */
    void                *upkeep_user;
    const realmrun_site *sites;           /* borrowed site list; NULL => none */
    int                  site_count;
    const realmrun_rules *rules;          /* borrowed .rul rules; NULL => none */
    const realmrun_arm  *arms;            /* borrowed .ARM table; NULL => none */
    size_t               arm_count;
    const realmrun_her  *her_records;     /* borrowed .HER table; NULL => none */
    size_t               her_count;
    const realmrun_itm  *itm_records;     /* borrowed .ITM table; NULL => none */
    size_t               itm_count;
    realmrun_combat_unit_lookup combat_lookup;
    void                *combat_lookup_user;
    int                  strong_neutrals;
    realmrun_codepatch_strength_fn neutral_strength;
    void                *neutral_strength_user;
    /* Per-side quests & optional hero/spell pools (12-wire2, "Warlords III Code
     * Patch by trixy": F-05/F-06/F-07/F-15/F-16/F-17). Note: quests and the
     * borrowed hero/spell pools still ride the RRSV v1 sections (SEC_QUESTS /
     * SEC_HEROES / SEC_HERO_STATE); RRGS persists only side mana, the unit
     * hits bonus and the stack summoned mark (see
     * REALMRUN_GAME_SAVE_VERSION above). */
    realmrun_quest_side  quests[REALMRUN_GAME_MAX_SIDES];
    realmrun_hero       *heroes;
    size_t               hero_count;
    const int           *hero_sides;
    int                 *hero_moves;
    const uint16_t      *hero_warding_bits;
    int                  ai_skill_min_weight;
    const realmrun_spl  *spells;
    const char   *const *spell_stems;
    size_t               spell_count;
    int                  setup_applied; /* 1 once newgame_setup_apply_game or game_load ran */
    /* City-conquest journal (W3CP F-08 feed, runtime-only -- never saved). */
    realmrun_conquest    conquests[REALMRUN_GAME_CONQUESTS_MAX]; /* ring */
    int                  conquest_head;   /* next write slot, 0..MAX-1 */
    int                  conquest_seq;    /* monotonic sequence, 0 = none */
};

/* Build a game from a parsed scenario: city table from CITY.DAT, players from the
 * active SIDES slots 1..8, fog over the map W×H, rng from cfg->seed, each player's
 * treasury = cfg->start_treasury. `current` is set to the lowest-id active player
 * and `turn` to 1; the first turn is NOT begun (the caller drives the loop).
 *
 * REALMRUN_E_INVALID on bad args / a scenario with no map, cities or sides / no
 * active player; REALMRUN_E_NOMEM if the fog layer cannot be allocated; a CITY
 * parse error otherwise. On failure nothing is allocated. */
realmrun_err realmrun_game_init(realmrun_game *g, const realmrun_scenario *scn,
                                const realmrun_game_config *cfg);

/* Campaign initialization with compact, 1-based game sides. The map gives
 * each scenario slot's game side, or -1 for an inactive scenario slot. */
realmrun_err realmrun_game_init_mapped(
    realmrun_game *g, const realmrun_scenario *scn, const realmrun_game_config *cfg,
    const int slot_to_gs[REALMRUN_SIDES_COUNT]);

/* Releases the fog allocation and zeroes the handle (safe on a zeroed handle). */
void realmrun_game_free(realmrun_game *g);

/* Begin the current side's turn: credit income, tick/deliver production, refresh
 * every current-side stack's move points, and refresh the fog (clear VISIBLE then
 * reveal around the side's cities and stacks). No-op if there is no current side. */
void realmrun_game_begin_turn(realmrun_game *g);

void realmrun_game_refresh_side_fog(realmrun_game *g, int side);

/* Chebyshev fog reveal radii (P1-FOW-SIGHT, fog.h): cities reveal with the
 * shared `cfg.sight` override or, when 0/unset, the REALMRUN_FOG_SIGHT (?)
 * placeholder; stacks reveal per their move type through the game's
 * `sights` table (?) — a nonzero shared `sight` override still wins for both.
 * Every variant falls back to REALMRUN_FOG_SIGHT on NULL so a caller can
 * never blind a side by accident. */
unsigned realmrun_game_city_sight(const realmrun_game *g);
unsigned realmrun_game_sight_for(const realmrun_game *g, int move_type);
unsigned realmrun_game_stack_sight(const realmrun_game *g,
                                   const realmrun_stack *s);
int realmrun_game_stack_visible_to(const realmrun_game *g,
                                   const realmrun_stack *s,
                                   int viewer_side, int allied);
int realmrun_game_sides_allied(const realmrun_game *g, int viewer_side, int other_side);

/* The side's unit-bonus layer (P2-CAMPAIGN-REWARD-APPLY); a shared all-zero
 * static for NULL / neutral side 0 / out-of-range ids, so callers can never
 * dereference past sides[]. Never NULL. */
const realmrun_side_unit_bonus *realmrun_game_side_bonus(const realmrun_game *g,
                                                         int side);
uint16_t realmrun_game_unit_move_allowance(const realmrun_game *g, int side,
                                           uint16_t base_move);

/* Re-derive the CURRENT side's move allowances and fog reveal from the live
 * game state (P2-CAMPAIGN-REWARD-APPLY GUI path: the frontend applies the
 * campaign carry after its session already began turn 1). Safe no-op with no
 * current side; does not touch income/production (not a turn begin). */
void realmrun_game_refresh_side_derived(realmrun_game *g);

/* End the current side's turn: run the elimination pass over all players, then
 * evaluate the victory hook. Returns the winner's side id (>=1) and leaves
 * `current` on the loser-free board if the game is decided; otherwise advances
 * `current` to the next active player (incrementing `turn` on wrap) and returns
 * -1. Returns -1 with `current` = -1 if no player remains. */
int realmrun_game_end_turn(realmrun_game *g);

/* Convenience: end the current turn and, if the game continues, begin the next.
 * Returns the winner id (>=1) or -1. */
int realmrun_game_advance(realmrun_game *g);

/* Evaluate the victory hook without changing state (>=1 winner id, or -1). */
int realmrun_game_winner(const realmrun_game *g);

/* Count the cities / stacks a side owns (players and neutral). */
int realmrun_game_side_city_count(const realmrun_game *g, int side);
int realmrun_game_side_stack_count(const realmrun_game *g, int side);
/* Victory points of `side` (REALMRUN_VICTORY_POINTS): the summed per-turn
 * income of its cities (city.h @167). realmrun-own definition -- the original
 * points formula stays (?) (S-M4-01d). */
int32_t realmrun_game_side_points(const realmrun_game *g, int side);


/* Capture city `city_index` for `new_side`: transfers ownership, resets the
 * city's production (city.h) and appends a record to the conquest journal
 * (W3CP F-08 feed, see realmrun_conquest). REALMRUN_E_INVALID on a bad index. */
realmrun_err realmrun_game_capture_city(realmrun_game *g, int city_index, int new_side);

/* Copy the most recent conquest journal record into `*out` and return 1, or
 * return 0 (leaving `*out` untouched) when no conquest has happened yet. */
int realmrun_game_last_conquest(const realmrun_game *g, realmrun_conquest *out);

/* Resolve the production unit spec for `army_tag` (at city slot `slot_hint`)
 * using the game's configured lookup (`g->lookup` when non-NULL, else `g->arms`
 * via `realmrun_unit_spec_from_arm` under `g->codepatch`, else
 * `realmrun_unit_spec_neutral`). */
void realmrun_game_unit_spec(const realmrun_game *g, const char *army_tag,
                             int slot_hint, realmrun_unit_spec *out);

/* Select production `slot` on `g->cities.cities[city_index]` using the game's
 * configured lookup (or `g->arms` via `realmrun_unit_spec_from_arm` when
 * `g->lookup` is NULL and `g->arms` is set) and `g->codepatch` (W3CP F-20
 * `arm_build_turns` and `min_production_time`). */
realmrun_err realmrun_game_select_production(realmrun_game *g, int city_index, int slot);

/* ------------------------------------------------------------------ */
/* City operations (P1-CITY-OPS): level upgrade, production-slot        */
/* purchase, vectoring, capture dispositions (FORMATS.md S-M4-02).      */
/* ------------------------------------------------------------------ */

/* (?) Fallback city-upgrade gold cost when no .rul is attached: an invented
 * placeholder, NOT the original [BUILDING] BuildLevel2 / BuildLevel3 values
 * (those live in Default.rul / Frontier.rul and are read at runtime from
 * `g->rules` whenever a rules document is attached). */
#define REALMRUN_GAME_UPGRADE_COST_FALLBACK 40

/* (?) Production-slot purchase price: a code constant outside .rul (S-M4-02
 * leaves it (?)); invented placeholder, NOT an original balance number. */
#define REALMRUN_GAME_PROD_SLOT_COST 30

/* Upgrade `g->cities.cities[city_index]` one size tier (1 -> 2 -> 3), charging
 * the OWNING side's treasury the [BUILDING] BuildLevel2 / BuildLevel3 gold
 * from `g->rules` (when that key loaded OK) or the documented invented
 * fallback above. REALMRUN_E_INVALID on a bad index, a neutral/ruin (level 0)
 * or max-tier (level 3) city, or when the owner cannot afford the upgrade
 * (treasury unchanged, no partial state). The city must belong to the
 * active current non-neutral side (`g->current`). */
realmrun_err realmrun_game_upgrade_city(realmrun_game *g, int city_index);

/* Buy a new production slot producing `army_tag` (city.h
 * realmrun_city_buy_prod_slot) after charging the owning side's treasury
 * REALMRUN_GAME_PROD_SLOT_COST. Same error contract; nothing is charged when
 * the purchase is rejected. The city must belong to the active current
 * non-neutral side (`g->current`). */
realmrun_err realmrun_game_buy_prod_slot(realmrun_game *g, int city_index,
                                         const char *army_tag);

/* Vector city `city_index`'s production to `dest_index` (both must belong to
 * the same non-neutral side); `dest_index` < 0 clears the route. The vectored
 * delivery itself happens in realmrun_game_begin_turn. The source city must
 * belong to the active current non-neutral side (`g->current`). */
realmrun_err realmrun_game_set_vector(realmrun_game *g, int city_index, int dest_index);

#define REALMRUN_GAME_REBUILD_COST 200
#define REALMRUN_GAME_WALL_UPGRADE_COST 100
/* Rebuild a razed city for REALMRUN_GAME_REBUILD_COST gold (requires a
 * friendly non-naval stack on the 2x2 footprint and no visible blocker; an
 * unseen foreign stack on a fogged footprint tile causes a paid fizzle that
 * spends the rebuild cost and leaves the ruin razed, never a free probe). */
realmrun_err realmrun_game_rebuild_city(realmrun_game *g, int city_index, int side);
realmrun_err realmrun_game_upgrade_walls(realmrun_game *g, int city_index);
/* Low-level transit-queue primitive used by realmrun_game_begin_turn and
 * exercised directly by test_save_vector_queue and test_vector_transit.
 * It accepts caller-supplied (u, turns) for distinct, unrazed src_city and
 * dst_city with the same active player owner. The caller handles g->current,
 * production timers, and gold deduction. Queued naval transit requires terrain
 * metadata and navigable adjacent water at both ports. With no lookup override,
 * the queued move type must match the unit's g->arms record when available.
 *
 * In `realmrun_game_begin_turn`, naval production
 * enforces the same port-water checks whenever terrain metadata is attached;
 * when no terrain blob is attached (`terrain_len == 0`, e.g. legacy pre-v14
 * saves or terrainless unit tests), no water mask exists, so naval production
 * uses immediate pre-v14 city-footprint delivery on `vdest ? vdest : c`
 * (`test_naval_production_without_terrain`). */
realmrun_err realmrun_game_enqueue_vector(realmrun_game *g, int src_city, int dst_city,
                                          realmrun_unit u, int move_type, uint8_t turns);

/* As realmrun_game_capture_city, but with the S-M4-02 capture disposition:
 * PILLAGE applies the city income penalty; SACK additionally grants the new
 * owner a one-time gold windfall (city.h realmrun_city_sack) added to their
 * treasury. `out_windfall` (optional) receives the sack gold granted (0 for
 * occupy/pillage). The conquest journal records the transfer in all cases. */
realmrun_err realmrun_game_capture_city_disposition(realmrun_game *g, int city_index,
                                                    int new_side,
                                                    realmrun_capture_disposition disp,
                                                    int32_t *out_windfall);

/* W3CP F-12 (`neutrals`, "Warlords III Code Patch by trixy"): populate neutral
 * cities' initial garrisons when `g->strong_neutrals` is enabled (called
 * automatically by `realmrun_game_init` when `cfg->strong_neutrals != 0`).
 * Uses `realmrun_codepatch_strong_neutral_target` (`2/4/6` vanilla vs `3/6/10`
 * W3CP for city levels `1..3`) and `realmrun_codepatch_strong_neutral_fill`
 * over `g->rng`. Returns the total number of neutral units spawned. */
int realmrun_game_fill_strong_neutrals(realmrun_game *g);

/* Build the combat unit corresponding to a live stack unit of `kind` under
 * `g->codepatch` (W3CP F-11 `realmrun_codepatch_max_hits`,
 * `realmrun_codepatch_hero_base_hits`, `realmrun_codepatch_clamp_hits`). */
/* W3CP F-13 (group `city`, "Warlords III Code Patch by trixy"): as
 * realmrun_game_combat_unit_for_kind, but for a LIVE stack unit -- the
 * kind's combat unit plus the unit's F-13 produced-army hits bonus (level-3
 * city delivery), clamped by realmrun_spell_clamp_unit_hits. Vanilla (bonus 0,
 * F-13 inactive, or NULL cfg): identical to realmrun_game_combat_unit_for_kind. */
void realmrun_game_combat_unit_for_unit(const realmrun_game *g,
                                        const realmrun_unit *u,
                                        realmrun_combat_unit *out);
void realmrun_game_combat_unit_for_kind(const realmrun_game *g, uint8_t kind,
                                        realmrun_combat_unit *out);

/* W3CP F-19 (`map-view`, "Warlords III Code Patch by trixy"): reveal fog of
 * war for `side` around `(x, y)` using `realmrun_ruin_sage_radius(g->rules,
 * g->codepatch)` (which resolves `RuinSageMapSize` via
 * `realmrun_codepatch_sage_map_size`). Writes the applied radius to
 * `*out_radius` when non-NULL. */
realmrun_err realmrun_game_sage_reveal(realmrun_game *g, int side,
                                       unsigned x, unsigned y,
                                       unsigned *out_radius);

/* W3CP F-20 (`production-time`, "Warlords III Code Patch by trixy"): internal
 * ruin-resolution helper that spawns ally/mercenary reward units for `side` at
 * the searching hero's tile `(x, y)` from the point budget
 * `realmrun_codepatch_reward_points(g->codepatch, difficulty, reward_col)`
 * divided by `unit_point_cost` (clamped to `REALMRUN_STACK_MAX_UNITS`). Returns
 * the number of units spawned (0 if the tile is blocked or impassable; -1 on
 * invalid arguments including out-of-range difficulty/reward_col). Not a
 * player-targetable fog probe. */
int realmrun_game_spawn_reward_allies(realmrun_game *g, int side,
                                      unsigned x, unsigned y,
                                      int difficulty, int reward_col,
                                      int unit_point_cost);

/* ------------------------------------------------------------------ */
/* Quests + Hero active effects & spell casting (12-wire2: W3CP         */
/* "Warlords III Code Patch by trixy" F-05, F-06, F-15, F-16, F-17)     */
/* ------------------------------------------------------------------ */

/* Map a stack unit's `kind` tag (`>= REALMRUN_GAME_HERO_KIND_BASE`) to its
 * hero index `0 .. (int)g->hero_count - 1` when `g->heroes` is attached, or
 * -1 if `kind` is a regular unit / out of range / `g->heroes` is NULL. */
int realmrun_game_unit_hero_id(const realmrun_game *g, uint8_t kind);

/* Borrowed pointer to quest slot `slot` (`0..REALMRUN_QUEST_SLOTS-1`) of player
 * `side` (`1..7`), or NULL if out of range / `g` is NULL. */
realmrun_quest *realmrun_game_quest_at(realmrun_game *g, int side, int slot);
const realmrun_quest *realmrun_game_quest_at_const(const realmrun_game *g,
                                                   int side, int slot);

/* Minimal deterministic game-turn quest offer/take hook (FORMATS §S-M5-W3CP
 * F-15 `quest-penalty`, §S-M5-W3CP-b Q6; full quest offer UI / target site
 * placement remain `(?)`):
 *   - Validates `side` (`1..7`, active) and `hero_id >= 0` (plus
 *     `hero_id < g->hero_count` and owned by `side` when `g->heroes` is
 *     attached);
 *   - When `g->rules` is non-NULL, checks `realmrun_quest_enabled(g->rules,
 *     difficulty)` (`EnableEasyQuests` / `EnableAverageQuests` /
 *     `EnableHardQuests`), returning `REALMRUN_QUEST_TAKE_BLOCKED` if disabled;
 *   - Calls `realmrun_quest_take(&g->quests[side], type, difficulty, hero_id,
 *     g->turn, g->codepatch, out_slot)`, enforcing the F-15 one-quest-per-turn
 *     per-side limit (`REALMRUN_QUEST_TAKE_LIMIT`) and cancel-penalty window
 *     (`REALMRUN_QUEST_TAKE_BLOCKED`). */
realmrun_quest_take_result
realmrun_game_quest_take(realmrun_game *g, int side, realmrun_quest_type type,
                         realmrun_quest_difficulty difficulty, int hero_id,
                         int *out_slot);

/* Cancel active quest `slot` of `side` on `g->turn` (F-15 `quest-penalty`):
 * blocks new quest takes on `side` for 1 turn when F-15 is active vs vanilla
 * `realmrun_quest_cancel_penalty_turns(difficulty)` (`2/3/4` turns for
 * Easy/Average/Hard). Writes the applied penalty turn count to
 * `*out_penalty_turns` when non-NULL. */
realmrun_err realmrun_game_quest_cancel(realmrun_game *g, int side, int slot,
                                        int *out_penalty_turns);

/* Advance progress on active quest `slot` of `side` for `active_hero_id`
 * (when `g->heroes` is attached, `active_hero_id` must be in
 * `0 .. g->hero_count - 1` and owned by `side`; F-16 `quest-communism`:
 * vanilla requires `quest.hero == active_hero_id`; F-16 allows any hero of
 * `side` and rebinds `quest.hero = active_hero_id`). */
realmrun_err realmrun_game_quest_advance(realmrun_game *g, int side, int slot,
                                         int active_hero_id);

/* Complete active quest `slot` of `side` with `active_hero_id` (when
 * `g->heroes` is attached, `active_hero_id` must be in `0 .. g->hero_count - 1`
 * and owned by `side`; F-16 `quest-communism` ownership + F-17 `quests` reward
 * dice over `g->rng`):
 *   - Rolls the reward via `realmrun_quest_complete` (F-17 gold Easy
 *     `1d100+100` vs `1d400+200`, gold Average `1d200+300` vs `1d600+600`;
 *     hunt Average `1d5+5` vs `1d10+10`, hunt Hard `1d6+11` vs `1d20+20`);
 *   - Credits `REALMRUN_QUEST_TYPE_GOLD` `reward.amount` to
 *     `g->sides[side].treasury`;
 *   - When `g->rules` and `g->heroes` are attached, awards
 *     `realmrun_quest_xp(g->rules, difficulty)` XP to
 *     `g->heroes[active_hero_id]` (always owned by `side`) via
 *     `realmrun_hero_gain_xp`. */
realmrun_err realmrun_game_quest_complete(realmrun_game *g, int side, int slot,
                                          int active_hero_id,
                                          realmrun_quest_reward *out_reward);

/* Fail active quest `slot` of `side` without cancel penalty. */
realmrun_err realmrun_game_quest_fail(realmrun_game *g, int side, int slot);

/* Notify `side`'s quest table that `dead_hero_id` died (F-16 `quest-communism`:
 * vanilla fails every active quest bound to `dead_hero_id`; F-16 preserves all
 * quests for surviving heroes of `side`). Returns the number of quests failed.
 * Also called automatically from `realmrun_game_attack` when a hero unit dies. */
int realmrun_game_quest_hero_died(realmrun_game *g, int side, int dead_hero_id);

/* Query the `n d m + k` reward dice for `(type, difficulty)` under
 * `g->codepatch` (F-17 `quests`). Returns 1 if priced, 0 if unpriced (`(?)`). */
int realmrun_game_quest_reward_dice(const realmrun_game *g,
                                    realmrun_quest_type type,
                                    realmrun_quest_difficulty difficulty,
                                    long *out_n, long *out_m, long *out_k);

/* Query learned active `.HER` effects for `g->heroes[hero_id]` amplified by
 * `g->codepatch` (W3CP F-06 `spells`: thresholds `3/8` general, `8`-only for
 * hits `14/18/54`, `1x` for summon `22`, vs vanilla `6/9`). */
size_t realmrun_game_hero_active_effects(const realmrun_game *g, int hero_id,
                                         realmrun_effect_slot *out_slots,
                                         size_t cap);

/* Rescale an array of sustained spell-origin active effect slots from
 * `old_level` to `new_level` (1-based `1..10`) under `g->codepatch` (W3CP F-06
 * `spells`, `floor(old * M(new) / M(old))`). Uses the `.SPL` helper `M`
 * (`realmrun_spell_rescale_active_slot`, where only `18`/`54` skip the lower
 * threshold `3`) consistently with `realmrun_spell_cast`; `.HER`-specific row
 * 14 (`PERSONAL_HITS`) single-threshold handling stays in
 * `realmrun_hero_active_effects` / `realmrun_game_hero_active_effects`
 * (FORMATS §S-M5-04 row 14). */
realmrun_err realmrun_game_rescale_active_effects(const realmrun_game *g,
                                                  realmrun_effect_slot *slots,
                                                  size_t count,
                                                  int old_level, int new_level);

/* Cast `spl` for `side` by `hero_id` (`0 .. g->hero_count - 1` when `g->heroes`
 * is attached, or a 1-based caster level `1..10` when `g->heroes` is NULL) at
 * overland tile `(target_x, target_y)` under `g->codepatch` (W3CP F-06
 * `spells`):
 *   - Requires `spl->mana_cost >= 1` for all spells (matching `realmrun_spell_cast` /
 *     `REALMRUN_SPL_INV_ZERO_MANA` in spell.c), deducts `spl->mana_cost` from
 *     `g->sides[side].mana` and resolves amplified
 *     slots via `realmrun_spell_cast` (`g->rules`, `g->codepatch`, `&g->rng` in
 *     `realmrun_game_cast_spell` or caller-supplied `rng` in
 *     `realmrun_game_cast_spell_rng`, where `rng == NULL` takes the
 *     deterministic no-draw path);
 *   - Summon (`has_summon`, code `22`): spawns `summons[k].rolled` army units
 *     for `side` on `(target_x, target_y)` (resolving `arm_stem` in `g->arms`
 *     when attached; F-06 keeps summon multiplier `1x` at all levels vs vanilla
 *     `2x`/`3x` at levels `6`/`9`);
 *     Static zero-max summon slots (`summons[k].max <= 0`) skip validation;
 *     every positive-max slot (`max > 0`) validates target legality, naval vs
 *     non-naval compatibility, and worst-case (`max`) tile/pool capacity
 *     deterministically before inspecting `rolled` (so failed casts preserve
 *     mana and RNG without leaking pending rolls; tests/test_spell.c).
 *   - Map reveal (`has_reveal`, code `29`): reveals fog for `side` around
 *     `(target_x, target_y)` with amplified `reveal_radius`;
 *   - Personal Move (7) adds caster MP (first live `side` stack's first unit
 *     when no hero pool is attached, matching Teleport's caster rule); Group
 *     Move (17) adds the haste increase;
 *   - Teleport (`has_teleport`, code `35`): relocates the caster's stack
 *     (the `side` stack carrying the hero unit; first live `side` stack when
 *     no hero pool is attached (?)) to `(target_x, target_y)`, refills every
 *     unit's move points to its effective movement allowance (including side
 *     move bonuses and haste/slow/penalty enchantments), clears
 *     `spent_zero_cap` (full fresh refill semantics so later same-turn move
 *     bonuses apply normally; 0-MP units still cannot move without gaining MP,
 *     tested in tests/test_spell.c), and reveals fog around the destination
 *     (the stack's per-move-type sight radius, fog.h (?));
 *     Targeting the caster stack's current tile `(tp->x, tp->y)` is rejected
 *     with `REALMRUN_E_INVALID`, preserving mana, RNG, and movement with no
 *     in-place movement refill (see tests/test_spell.c).
 *   - Create item (`has_create_item`, code `36`): equips a uniform random
 *     `g->itm_records` pick (rolled via `rng` when non-NULL; index 0 on the
 *     deterministic no-draw path) into the caster hero's satchel - skipped
 *     when no hero pool / `g->itm_records` / free slot exists;
 *   - Banish removes summons, Shatter drops the first item, and Dispel clears
 *     buffs and caps MP. Each targets visible enemies in range. */
realmrun_err realmrun_game_cast_spell(realmrun_game *g, int side, int hero_id,
                                      const realmrun_spl *spl,
                                      unsigned target_x, unsigned target_y,
                                      realmrun_spell_cast_result *out);
/* Hidden Summon/Teleport blockers cause a paid fizzle (>=1 mana, REALMRUN_OK)
 * after terrain and pool-capacity checks, which ignore hidden blockers.
 * Optional out reports mana_spent, mana_remaining and caster_level with zero effect flags. */
realmrun_err realmrun_game_cast_spell_rng(realmrun_game *g, int side,
                                          int hero_id,
                                          const realmrun_spl *spl,
                                          unsigned target_x, unsigned target_y,
                                          realmrun_rng *rng,
                                          realmrun_spell_cast_result *out);

/* ------------------------------------------------------------------ */
/* Live stack-vs-stack attack bridge (T-M6-03b, MASTER-PLAN T-M6-03)    */
/* ------------------------------------------------------------------ */

/* ===================== NEUTRAL PLACEHOLDER COMBAT STATS =====================
 * The live game model carries NO per-unit combat stat: a stack unit holds only
 * move points and an opaque army-type `kind` tag (stack.h / S-M4-01d leaves the
 * per-type strength/hits (?)). So the attack bridge maps EVERY live unit to a
 * combat unit (combat.h) of the fixed strength and hits below — a documented
 * clean-room engine choice, NOT an original Warlords number (LEGAL §3/§4, D-012).
 * They are deliberately uniform (one hit, strength one), so a battle's result is
 * driven by unit COUNT and the city-defence env only; when the measured per-type
 * stats land (S-M1-02b / S-M4-01d), swap this mapping for a kind->ARM lookup and
 * the resolve wiring below does not change. */
#define REALMRUN_GAME_UNIT_STRENGTH 1 /* (?) per-live-unit combat strength */
#define REALMRUN_GAME_UNIT_HITS     1 /* (?) per-live-unit combat hits      */

/* Temple/Shrine army-blessing strength bonus per blessed unit (FORMATS §3
 * row 25 "Bless / cure stack status"; exact magnitude `(?)` — a neutral
 * clean-room placeholder on the scale of the per-unit defaults above, NEVER
 * a guessed original number; clamped by [COMBAT] FinalBonusLimit via the
 * Bless branch of realmrun_spell_clamp_combat_delta). */
#define REALMRUN_GAME_BLESS_STRENGTH 1 /* (?) blessed-unit combat strength */

/* Outcome of a realmrun_game_attack, mirroring the combat result plus whether
 * the win rolled into a city capture. */
typedef struct {
    realmrun_combat_outcome outcome;            /* who won the battle */
    int                     attacker_survivors; /* attacker units left alive */
    int                     defender_survivors; /* defender units left alive */
    unsigned                rounds;             /* strikes resolved */
    int                     city_captured;      /* 1 if the vacated city was captured */
    uint8_t attacker_alive_mask; /* bitmask of pre-battle attacker unit indices that survived */
} realmrun_game_attack_result;

void realmrun_game_terrain_token_at(const realmrun_game *g, unsigned x, unsigned y, char *out, size_t cap);
/* Live stack-vs-stack attack (T-M6-03b). `attacker_stack_index` must name a live
 * stack owned by the CURRENT side that is 8-neighbour adjacent to (target_x,
 * target_y), and that target tile must be held by a FOREIGN (non-current-side,
 * incl. neutral) defending stack — on open ground or on a foreign-owned city.
 * Combat stacks are built from the two live stacks (the neutral placeholder stats
 * above), resolved deterministically with `rng` (combat.h) under the target city's
 * defence (CITY @160) when the tile is a city, and the outcome is applied to the
 * live stacks: the LOSING stack is destroyed (freed) and the winner keeps its
 * surviving units with their state intact. If the attacker wins and the target is
 * a foreign-owned city now left undefended, the attacker moves onto it and
 * captures it (realmrun_game_capture_city). No heap is used (all combat buffers
 * are automatic). `out_result`, when non-NULL, is filled (zeroed first, so it is
 * valid even on an early return).
 *
 * Everything is validated BEFORE any mutation: REALMRUN_E_INVALID (no partial
 * mutation) on a NULL game/rng, a dead/out-of-range attacker, an attacker not
 * owned by the current side, an empty attacker, a target tile off the map, a
 * non-adjacent/same target tile, or a target tile with no foreign defender.
 * REALMRUN_OK otherwise. */
/* Build a combat stack (combat.h) from a live game stack `s`, including per-unit
 * ARM/HER stats, F-13 produced hits bonus, and active hero stack/item/skill
 * bonuses (`g->heroes` + `g->codepatch`). Identical to the internal builder
 * used by `realmrun_game_attack`. */
void realmrun_game_build_combat_stack(const realmrun_game *g,
                                      const realmrun_stack *s,
                                      realmrun_combat_stack *out);

/* Fold one battle-fought combat unit's persistent aftermath onto its LIVE
 * stack unit (called by the survivor copy inside realmrun_game_attack; public
 * so tests drive it without a full battle). Measured magnitudes
 * (S-P3-COMBAT-MEASURE-GUI, owner-install edtext.tex ba53bfe8):
 *   - medal_rank: promotions/rank changes earned in battle persist;
 *   - Paralysis "dropping their Movement by 3": permanent move_max -3
 *     (floored at 1 so the army stays mobile; the floor is a (?) documented
 *     choice, the -3 is measured), with this turn's remaining move_points
 *     capped to the new rating;
 *   - Curse "permanently removing a medal & blessing": the medal half is
 *     stripped in the resolver (combat.c); the blessing half clears the live
 *     unit's blessed flag here.
 * No-op on a NULL side. */
void realmrun_game_unit_apply_battle(realmrun_unit *live,
                                     const realmrun_combat_unit *fought);

/* Callers handle diplomacy. Native fleets can win offshore. */
realmrun_err realmrun_game_attack(realmrun_game *g, int attacker_stack_index,
                                  unsigned target_x, unsigned target_y,
                                  realmrun_rng *rng,
                                  realmrun_game_attack_result *out_result);
/* Rejects allied opening defenders; chains visible defenders of the first
 * defender's side only (never bystander or allied garrisons), spending 1 MP +
 * reposition cost per battle. Reposition routing checks visible stacks only;
 * stepping onto an unseen blocker performs a paid bump (spends step MP, stays
 * put, and stops the siege without probing hidden occupancy). */
realmrun_err realmrun_game_attack_siege(realmrun_game *g, int attacker_stack_index,
                                        unsigned target_x, unsigned target_y,
                                        realmrun_rng *rng,
                                        realmrun_game_attack_result *out_result);

/* ------------------------------------------------------------------ */
/* Explicit naval embark / debark (P2-NAVAL-EMBARK-UI).                    */
/*                                                                        */
/* realmrun_game_stack_embark boards a LAND stack standing anywhere on a    */
/* city footprint (the port) onto the cheapest adjacent open, unoccupied   */
/* water tile passable under the NAVAL row of `t` (slot0 selects the       */
/* slot0 cost variant, as everywhere in movement.h): move_type becomes     */
/* NAVAL, the stack is placed on that water tile and pays its naval enter  */
/* cost. realmrun_game_stack_debark lands a NAVAL stack back onto the      */
/* cheapest unoccupied tile of a friendly/neutral city footprint          */
/* 8-neighbour adjacent to the stack (move_type back to LAND, land enter   */
/* cost paid; foreign ports are excluded - entering those is an attack;    */
/* `(?)` own tie-break: neutral quays are preferred over own-side ones,    */
/* affordability-aware - an own quay is used only when the neutral one     */
/* alone exceeds the stack's move points).                                */
/* Pier/quay selection ignores unseen enemy stacks, including invisible   */
/* enemies. If the chosen tile holds an unseen stack, both spend the step */
/* MP and return REALMRUN_OK without moving or changing move_type.        */
/* Both refuse empty/dead stacks, out-of-MP stacks and impossible         */
/* geometry: REALMRUN_E_INVALID for bad args/state, REALMRUN_E_NOT_FOUND  */
/* when no legal pier/quay tile exists. Nothing is mutated on failure.    */
/* (?) Port rules (which cities are ports, siege boarding, beach          */
/* landings) are not measured yet - see the game.c note.                  */
/* Only embarked LAND/FLYING may debark. See realmrun_game_load for migration. */
realmrun_err realmrun_game_stack_embark(realmrun_game *g,
                                        const realmrun_move_cost_table *t,
                                        int slot0, int stack_idx);
realmrun_err realmrun_game_stack_debark(realmrun_game *g,
                                        const realmrun_move_cost_table *t,
                                        int slot0, int stack_idx);

void realmrun_game_recompute_stack_move_type(const realmrun_game *g, realmrun_stack *s);

/* Merge and split require live stacks belonging to g->current, which must be active.
 * NULL t uses game terrain. */
realmrun_err realmrun_game_merge_stacks(realmrun_game *g,
                                        const realmrun_move_cost_table *t,
                                        int slot0, int dst, int src);

int realmrun_game_split_stack(realmrun_game *g, int idx, int n);

/* ------------------------------------------------------------------ */
/* Save / restore — our own versioned binary format (docs/ARCHITECTURE.md).  */
/* NOT a Warlords format; little-endian, byte-exact, ARM64-safe.             */
/* ------------------------------------------------------------------ */

/* RRGS v2 (2026-11-08): the per-side record gains `i32 mana` (after treasury)
 * and the per-unit stack record gains `u8 hits_bonus` (after kind) — the two
 * fields that were runtime-only in v1 (per-side spell mana, W3CP F-13
 * produced-army hits bonus). RRGS v3 (2026-11-16): the per-stack header gains
 * `u8 summoned` (after count) so the Banish (SPL effect 58) target mark
 * survives a save/load round-trip. Saves always write the current version.
 * Older blobs still load (migration, not an error): v1 sides re-hydrate with
 * the config's neutral `start_mana` default and units with `hits_bonus = 0`
 * — exactly the pre-v2 runtime behaviour — and pre-v3 stacks load with
 * `summoned = 0` (the pre-v3 runtime behaviour). Anything newer is
 * `E_UNSUPPORTED`. RRGS v9 (2026-11-17): the per-unit stack record gains
 * `i8 strength_delta` + `i8 hits_delta` (after medal_rank) — the measured
 * permanent Poison/Disease stat drops (P3-STRATEGIC-POISON-DISEASE) that
 * would otherwise be lost because live Strength/Hits are re-derived from the
 * kind->ARM lookup every battle; pre-v9 blobs load undropped (delta 0).
 * RRGS v10: per-city `u8 razed` flag after `vector_to`; pre-v10 blobs load intact (razed = 0). */
/* v11-v13 unsupported. v14 saves v1.4.0 state.
 * Six fog planes (6 * side_count * stride bytes) are followed by the
 * row-major fog.ally_matrix (side_count * side_count bytes, each 0 or 1). */
#define REALMRUN_GAME_SAVE_VERSION 14 /* v4: vector_to; v5: victory_cond; v6: blessed; v7: medal_rank; v8: side unit-bonus layer; v9: poison/disease stat drops; v10: razed */

/* Bytes a save of `g` occupies. */
size_t realmrun_game_save_size(const realmrun_game *g);

/* Serialise `g` into `buf` (capacity `cap`); *out_len gets the bytes written.
 * REALMRUN_E_INVALID if g or buf is NULL or a stack has an invalid unit count
 * or indeterminate unannotated REALMRUN_MOVE_NAVAL units. Rejects live stacks
 * in hostile non-neutral cities, opposing stack overlaps, and illegal same-side
 * naval co-locations under the merge, split, and evacuation rules.
 * REALMRUN_E_OVERRUN if cap < realmrun_game_save_size(g). Supply the map at load. */
realmrun_err realmrun_game_save(const realmrun_game *g, uint8_t *buf, size_t cap,
                                size_t *out_len);

/* Restore a game saved by realmrun_game_save into `g`, re-attaching `map` (whose
 * W×H must match the saved fog grid) and the non-serialisable callbacks from
 * `cfg` (lookup/victory/sight; seed/treasury in cfg are ignored — the rng and
 * treasuries come from the blob). Allocates a fresh fog layer. REALMRUN_E_INVALID
 * on bad magic/args/map mismatch, REALMRUN_E_TRUNCATED on a short/overrun blob,
 * REALMRUN_E_UNSUPPORTED on a newer version, REALMRUN_E_NOMEM on fog alloc.
 * Persisted RRGS v14 terrain takes precedence over cfg->terrain_blob, which is
 * validated when non-empty and supplies fallback terrain for pre-v14 or
 * terrainless saves.
 * Only own cities bypass impassable terrain on RRGS v14 save/load; non-naval stacks on impassable neutral-city tiles are rejected (tests/test_game.c:3013-3014).
 * RRGS v14+ rejects an inactive or neutral current side. RRGS v14 deterministically
 * rebuilds combined visibility from clipped own_vis, saved single-turn
 * spell_vis and legacy_vis (cleared on the next begin_turn), and allied
 * own_vis via fog.ally_matrix. This keeps combined visibility consistent
 * with its backing planes and preserves byte-identical allied sight on
 * round-trips wherever allied own_vis supports it, even when cfg->sight shrinks.
 * Load clips own_vis to loaded city/stack sight + spell_vis while preserving
 * spell_vis and legacy_vis unclipped (test_v14_reload_sight), and refreshes
 * fog for relocated/merged stacks and relocation merge recipients (without
 * expanding saved fog on stationary sight gains). Callers raising cfg->sight call realmrun_game_refresh_side_fog
 * for immediate expansion.
 * v14 load rejects contradictory stack headers and invalid NAVAL promotions,
 * reconciles non-naval LAND <-> FLYING changes from live cfg->arms, and
 * relocates stranded stacks.
 * RRGS v14+ rejects live stacks in hostile non-neutral cities, opposing stack
 * overlaps, and illegal same-side naval co-locations under the merge, split,
 * and evacuation rules. Pre-v14 loads relocate these conflicts losslessly,
 * including mixed naval stacks split during migration.
 * Load-time relocation also handles ARM movement downgrades and pre-v14
 * stranded stacks. It tries adjacent port water (for naval stacks in cities),
 * an adjacent open tile, the nearest
 * legal open or friendly co-location tile across the entire map, and map-wide
 * lossless friendly merges. If a degenerate fully-saturated map has zero legal
 * destination tiles and zero compatible friendly merge capacity anywhere on
 * the map, `realmrun_game_load` fails atomically with `REALMRUN_E_INVALID`
 * rather than silently deleting units or preserving opposing stacks on the same tile.
 * Pre-v14 saves (v1..v10) lacked `ench_mask`. Saved `FLYING` stacks preserve
 * `REALMRUN_ENCH_FLY` as needed to keep spell-flying armies loadable. RRGS v14+
 * explicitly stores `ench_mask`, so load detects ARM flight downgrades and
 * relocates stranded stacks.
 * Pre-v14 saves also lacked `own_bits` provenance. All explored tiles remain on
 * the player's map, while load conservatively seeds `own_exp` inside current
 * allowed sight to prevent sharing former allied exploration with new allies
 * (`test_save_owned_fog`).
 * Pre-v14 RRGS saves (v1..v10) did not serialize per-unit move types.
 * For non-hero naval units, infer native warships from usable cfg->arms
 * when !cfg->lookup. Otherwise default to embarked LAND to preserve pre-v14
 * debark compatibility without stranding embarked armies or breaking legacy
 * save upgrades. */
realmrun_err realmrun_game_load(realmrun_game *g, const uint8_t *buf, size_t len,
                                const realmrun_map *map,
                                const realmrun_game_config *cfg);

#endif
