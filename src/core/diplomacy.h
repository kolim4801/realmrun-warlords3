/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_DIPLOMACY_H
#define REALMRUN_DIPLOMACY_H

#include <stddef.h> /* size_t (save/load, T-M5-04c) */
#include <stdint.h> /* uint8_t (save/load, T-M5-04c) */

#include "codepatch.h" /* W3CP F-01/F-02 gate param on the update entry (12b) */
#include "error.h"     /* realmrun_err (save/load, T-M5-04c) */

/* Per-pair diplomatic state + the disposition ("ire") update (T-M5-04a + 12b,
 * the diplomacy half of MASTER-PLAN T-M5-04). Pure C11, no SDL,
 * NO heap: every table is a fixed-size member of a caller-owned struct. The
 * module is deterministic (pure integer arithmetic, no RNG) and depends on no
 * other runtime table -- in particular NOT on game.{c,h}: every input that
 * comes from the map (visible linked cities, city preferences, per-side hero
 * and army counts) is passed in through a caller-filled snapshot, so the model
 * stays a leaf that game/AI/UI can drive without a back-dependency.
 *
 * ====================== VANILLA + W3CP F-01 / F-02 =======================
 * The disposition update defaults to the VANILLA (buggy) point of view when
 * `cfg` is NULL or `diplomacy-bugs` is disabled: the six F-01 direction-bug
 * terms (treachery, bribery, razing, hero-count, army-count, permanent bias)
 * are read from the WRONG side (observer, subject), exactly as FORMATS
 * §"Disposition update" describes the original bug.
 *
 * When W3CP F-01/F-02 ("Warlords III Code Patch by trixy", group
 * `diplomacy-bugs`, BACKLOG 12b) is enabled via `cfg` (or when
 * `realmrun_diplo_set_direction` selects `REALMRUN_DIPLO_DIR_CORRECTED` for
 * F-01 direction), the update applies:
 *   - F-01: corrected (subject, observer) indexing for direct treachery,
 *     third-party treachery (weighted by observer's relation to the third
 *     side), immediate bribery (-floor(bribe / 50)), city razing, stronger
 *     hero/army counts, and permanent bias i8(bias_word[observer][subject] &
 *     0xFF), plus full-table recomputation across all ordered pairs.
 *   - F-02: cumulative bribery u16(bribe[subject][observer]) folds into
 *     observer's permanent bias toward subject (-1 per 1000 gp), tracking
 *     already-applied steps in the high byte of bias_word[observer][subject]
 *     (stored bitwise-inverted ~steps when the signed low byte is negative).
 *
 * Spells are the OTHER half of T-M5-04 and stay blocked: the SPL format is
 * unspecified, so no spell code exists in this slice.
 *
 * ============================ (?) ITEMS ==================================
 * FORMATS §"Disposition update" is a paraphrase of [R] technical.md and marks
 * several things (?). Each is a NAMED parameter / documented default here, never
 * a guessed original value (clean-room, LEGAL.md §3/§4), and is logged as a
 * question in docs/research/HANDOFF-LOG.md:
 *   - start value of the sum               -> REALMRUN_DIPLO_START_DEFAULT (0)
 *   - the /50 vs /13 bribery divisor cond.  -> realmrun_diplo_term_bribery divisor
 *                                              arg; the update uses /50
 *   - city-relation semantics ("linked", a
 *     city "preferring" a side, dead-pref)  -> the caller fills the snapshot
 *                                              counts; this module only weights
 *   - per-term direction (the F-01 bug:
 *     which side's ire toward which side a
 *     term changes)                         -> gated by REALMRUN_CODEPATCH_F01
 *                                              on `cfg` (or st->direction).
 * The SHAPE that is real: the term list and its coefficients, the 0..100 clamp,
 * and the 9 Diplomatic-Report ire bands, all from the FORMATS prose. */

/* SIDES slots 0..8 (0 = neutral). Mirrors REALMRUN_GAME_MAX_SIDES, but kept as
 * diplomacy's own constant so the module does not include game.{c,h}. */
#define REALMRUN_DIPLO_MAX_SIDES 9

/* (?) Start value of the recomputed disposition sum (FORMATS marks it (?)).
 * The documented default is 0 ("0 = no ire"); the real base awaits trixy Q1. */
#define REALMRUN_DIPLO_START_DEFAULT 0

/* Disposition is clamped to this inclusive range after the sum. */
#define REALMRUN_DIPLO_MIN 0
#define REALMRUN_DIPLO_MAX 100

/* Bribery divisor: FORMATS says "bribe amount / 50 (or / 13 under a condition
 * (?))". The condition is unknown, so the vanilla update uses the /50 default;
 * the alternate is exposed for when trixy Q1 names the condition (12b). */
#define REALMRUN_DIPLO_BRIBE_DIV_DEFAULT 50
#define REALMRUN_DIPLO_BRIBE_DIV_ALT     13

/* Per-term saturation bound. Every term helper clamps its result into
 * [-REALMRUN_DIPLO_TERM_LIMIT, +REALMRUN_DIPLO_TERM_LIMIT] before it enters the
 * running sum, so no single term can overflow its multiply or the accumulator no
 * matter how large a counter / bias / snapshot count feeds it. This is safe
 * because the bound (10^7) is far beyond any realistic term, so positive and
 * negative terms (e.g. a large negative bias) still cancel exactly before the
 * final 0..100 clamp; ~30 terms x 10^7 also stays well inside int. */
#define REALMRUN_DIPLO_TERM_LIMIT 10000000

/* Number of Diplomatic-Report ire bands (FORMATS: 9 mood texts). This module
 * returns only the band INDEX 0..8 (best..worst); the mood strings are UI/F-03
 * and are never reproduced here (no original strings, LEGAL.md §3/§4). */
#define REALMRUN_DIPLO_BAND_COUNT 9

/* Pairwise relation between two sides. Symmetric (relation(a,b)==relation(b,a)).
 * PEACE is the reset default. */
typedef enum {
    REALMRUN_DIPLO_PEACE = 0,
    REALMRUN_DIPLO_WAR,
    REALMRUN_DIPLO_ALLIED,
} realmrun_diplo_relation;

/* Point of view the disposition update applies the six F-01 direction-bug terms
 * (treachery, bribery, razing, hero-count, army-count, permanent bias) from.
 * VANILLA (the default, set by realmrun_diplo_init) reproduces the FORMATS
 * §"Disposition update" bug: those terms are read from the WRONG side -- the
 * traitor's/briber's/razer's own ire toward its victim changes (d(S->M) uses the
 * misdeeds S did TO M), and M's own permanent bias is used instead of S's.
 * CORRECTED is the W3CP F-01 reading: each term applied from the side that
 * suffered it (M's misdeeds toward S raise S's ire; S's bias toward M is used).
 * FORMATS pins the treachery/bribery/bias direction; the hero/army/razing and
 * third-party-treachery vanilla direction is the mirror reading, marked (?).
 * This flag is NOT wired to `cfg` -- that is 12b, blocked on trixy Q1. */
typedef enum {
    REALMRUN_DIPLO_DIR_VANILLA = 0,
    REALMRUN_DIPLO_DIR_CORRECTED,
} realmrun_diplo_direction;

/* The mutable diplomatic state the module owns. Caller-allocated (stack/static);
 * no pointers, so it is trivially copyable and serialisable by the caller.
 * Indices are side ids 0..side_count-1. Relation and the event counters are the
 * authoritative state; `disp` caches the last computed d(S->M). */
typedef struct {
    int side_count;                                                   /* 1..MAX */
    /* Point of view for the six F-01 direction-bug terms (default VANILLA). */
    realmrun_diplo_direction direction;
    /* relation[a][b]: symmetric war/peace/allied. */
    unsigned char relation[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* offered[s][m]: 1 iff s has offered m an alliance (DIRECTIONAL). */
    unsigned char offered[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* peace_offered[s][m]: 1 iff s has offered m peace (DIRECTIONAL). T-M6-03e:
     * realmrun's OWN AI-peace state, no original-AI parity (S-M6-02 open). Set by
     * realmrun_diplo_offer_peace; cleared both ways by realmrun_diplo_accept_peace,
     * realmrun_diplo_make_peace, realmrun_diplo_declare_war and realmrun_diplo_ally
     * (the same relation-set helper that already clears `offered`). */
    unsigned char peace_offered[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* --- event counters (FORMATS "treachery/bribe/razing/bias" terms) --- */
    /* treachery[p][v]: # treacheries side p committed against side v. */
    int  treachery[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* bribe[p][v]: total gp side p has bribed side v (cumulative). */
    long bribe[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* razed[p][v]: # of v's cities razed by p. */
    int  razed[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* bias[s][m]: permanent bias added directly to d(S->M). */
    int  bias[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* disp[s][m]: last d(S->M) computed by realmrun_diplo_update_pair. */
    int  disp[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
} realmrun_diplo_state;

/* Map-derived inputs for an update, filled by the caller (so diplomacy never
 * reads the map / game tables). Indexed by side id. The per-pair matrices are
 * [s][m]; the per-side arrays are [side]. Every count's precise meaning is a
 * FORMATS city-relation (?) -- this module only weights whatever the caller
 * counted. All-zero is a valid (no map influence) snapshot. */
typedef struct {
    int side_count;                                     /* 1..MAX */
    int hero_count[REALMRUN_DIPLO_MAX_SIDES];           /* heroes each side has */
    int army_count[REALMRUN_DIPLO_MAX_SIDES];           /* armies each side has */
    /* +1 each: visible foreign cities linked to one of m's cities, owned by s. */
    int linked_cities[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* +4 each: visible cities owned by s whose preferred side is dead. */
    int cities_pref_dead[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* +5 each: a city prefers another side (not its owner). */
    int cities_prefer_other[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* +5 each: a city preferring m but owned by someone other than m. */
    int cities_prefer_target_other_owner[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
    /* +2 each: a city whose preferred owner is an ally of m. */
    int cities_pref_owner_is_target_ally[REALMRUN_DIPLO_MAX_SIDES][REALMRUN_DIPLO_MAX_SIDES];
} realmrun_diplo_snapshot;

/* ====================================================================== */
/* State lifecycle + transitions                                          */
/* ====================================================================== */

/* Reset `st` to a clean scenario of `side_count` sides (clamped 1..MAX): every
 * pair at PEACE, no alliance offers, all counters/bias/disp zero. NULL-safe. */
void realmrun_diplo_init(realmrun_diplo_state *st, int side_count);

/* Select the disposition-update point of view for the six F-01 direction-bug
 * terms (see realmrun_diplo_direction). realmrun_diplo_init resets this to
 * VANILLA. NULL-safe; an out-of-enum value is ignored (keeps the current one). */
void realmrun_diplo_set_direction(realmrun_diplo_state *st, realmrun_diplo_direction dir);

/* Relation query. Out-of-range ids or NULL -> REALMRUN_DIPLO_PEACE. */
realmrun_diplo_relation realmrun_diplo_relation_of(const realmrun_diplo_state *st, int a, int b);

/* 1 iff s has an outstanding alliance offer to m (directional). */
int realmrun_diplo_offer_pending(const realmrun_diplo_state *st, int s, int m);

/* 1 iff s has an outstanding PEACE offer to m (directional, T-M6-03e). */
int realmrun_diplo_peace_offer_pending(const realmrun_diplo_state *st, int s, int m);

/* Transitions. Each is symmetric in the relation table (a,b and b,a) and a
 * no-op on NULL / out-of-range / a==b. declare_war and make_peace clear any
 * pending alliance AND peace offer BOTH ways; ally sets ALLIED both ways and
 * clears both kinds of offer too; offer_alliance sets the directional alliance
 * offer s->m only. */
void realmrun_diplo_declare_war(realmrun_diplo_state *st, int a, int b);
void realmrun_diplo_make_peace(realmrun_diplo_state *st, int a, int b);
void realmrun_diplo_ally(realmrun_diplo_state *st, int a, int b);
void realmrun_diplo_offer_alliance(realmrun_diplo_state *st, int s, int m);

/* T-M6-03e: s offers m peace -- sets the directional peace_offered[s][m] only,
 * independent of the current relation (the caller, e.g. the AI policy in
 * ai.h, decides when offering makes sense -- typically while s and m are at
 * WAR). A no-op on NULL / out-of-range / s==m. */
void realmrun_diplo_offer_peace(realmrun_diplo_state *st, int s, int m);

/* T-M6-03e: accept a peace offer between a and b -- sets relation(a,b) = PEACE
 * exactly like realmrun_diplo_make_peace (which also clears both directions of
 * `peace_offered` and `offered`). Provided as a named alias so AI-policy
 * callers read as "accepting an offer" rather than "making peace"; a no-op on
 * NULL / out-of-range / a==b. Does not require an offer to have been pending. */
void realmrun_diplo_accept_peace(realmrun_diplo_state *st, int a, int b);

/* Event recorders (accumulate the counters the disposition update reads). Each
 * is a no-op on NULL / out-of-range / p==v. Amounts/counts <= 0 are ignored. */
void realmrun_diplo_record_treachery(realmrun_diplo_state *st, int perp, int victim);
void realmrun_diplo_record_bribe(realmrun_diplo_state *st, int perp, int victim, long amount);
void realmrun_diplo_record_razing(realmrun_diplo_state *st, int perp, int victim, int cities);
/* Set the permanent bias word bias[s][m] for observer s toward subject m.
 * Under W3CP F-01/F-02 ("Warlords III Code Patch by trixy", 12b), the signed
 * low byte i8(bias[s][m] & 0xFF) is the permanent bias added to d(S->M), and
 * the high byte stores the already-applied bribery step count (~steps when the
 * signed low byte is negative). */
void realmrun_diplo_set_bias(realmrun_diplo_state *st, int s, int m, int bias);

/* Signed low byte i8(st->bias[s][m] & 0xFF) for observer s toward subject m.
 * Returns 0 on NULL `st`, out-of-range ids, or s==m. */
int realmrun_diplo_perm_bias(const realmrun_diplo_state *st, int s, int m);

/* Decoded bribery step count from the high byte of st->bias[s][m] (~hi when
 * signed high byte < 0, else hi). Returns 0 on NULL `st`, out-of-range, or s==m. */
int realmrun_diplo_bias_steps(const realmrun_diplo_state *st, int s, int m);

/* ====================================================================== */
/* Disposition terms -- one documented helper per FORMATS clause, so each    */
/* can be asserted in isolation. All are pure and side-effect free; inputs   */
/* are explicit scalars (the caller/update supplies the counts and flags).   */
/* Return the signed contribution to the d(S->M) sum.                        */
/* ====================================================================== */

/* "+1 per visible foreign city linked to one of M's cities" (city-relation (?)). */
int realmrun_diplo_term_linked_cities(int linked);
/* "+4 to the owner of each visible city whose preferred side is dead". */
int realmrun_diplo_term_pref_dead(int cities);
/* "S at war with M +10". */
int realmrun_diplo_term_war(int at_war);
/* "allied -100" (dominates the clamp; FORMATS "allied -100"). */
int realmrun_diplo_term_allied(int allied);
/* "S offered M an alliance -5". */
int realmrun_diplo_term_alliance_offered(int offered);
/* Per ally A of M: "-5 if S is also allied with A, +5 if S is at war with A". */
int realmrun_diplo_term_ally_of_target(int s_allied_with_a, int s_at_war_with_a);
/* "+10 per treachery against M" (direct, M the party; direction (?)). */
int realmrun_diplo_term_treachery_direct(int count);
/* Per treachery against a third side T: "+10 if M allied with T, +5 at peace,
 * +1 at war" -- `rel_target_t` is M's relation to T. */
int realmrun_diplo_term_treachery_third(int count, realmrun_diplo_relation rel_target_t);
/* "bribe amount / divisor" (FORMATS /50, or /13 under a condition (?)). A
 * divisor <= 0 is treated as the /50 default. */
int realmrun_diplo_term_bribery(long amount, int divisor);
/* "+5 per razed city if allied, +20 otherwise". */
int realmrun_diplo_term_razing(int cities, int allied);
/* "+5 per hero the other side has more". `hero_diff` = M's heroes - S's. */
int realmrun_diplo_term_heroes(int hero_diff);
/* "+5 per 5 armies more". `army_diff` = M's armies - S's. */
int realmrun_diplo_term_armies(int army_diff);
/* "permanent bias added". */
int realmrun_diplo_term_bias(int bias);
/* "+5 if a city prefers another side". */
int realmrun_diplo_term_city_prefers_other(int cities);
/* "+5 for a city preferring M owned by someone else". */
int realmrun_diplo_term_city_prefers_target_other_owner(int cities);
/* "+2 for a city whose preferred owner is M's ally". */
int realmrun_diplo_term_city_pref_owner_is_ally(int cities);

/* Clamp a raw disposition sum into [MIN, MAX]. */
int realmrun_diplo_clamp(int raw);

/* ====================================================================== */
/* Update entry + band lookup                                             */
/* ====================================================================== */

/* Recompute the disposition d(S->M) from `st` + the caller's map `snap`, store it
 * in st->disp[s][m], and return it (clamped 0..100). `snap` may be NULL (no map
 * influence -- state/relation terms only).
 *
 * `cfg` gates W3CP F-01/F-02 ("Warlords III Code Patch by trixy", 12b):
 *   - When `cfg` enables REALMRUN_CODEPATCH_F01 (or st->direction is CORRECTED),
 *     the six direction-bug terms use corrected (subject, observer) indexing and
 *     third-party treachery weights by observer's relation st->relation[s][t].
 *   - When `cfg` enables REALMRUN_CODEPATCH_F02, cumulative bribery
 *     u16(st->bribe[m][s]) folds into st->bias[s][m] (-1 per 1000 gp) before the
 *     permanent bias term is read.
 *   - When `cfg` is NULL or `diplomacy-bugs` is off (and st->direction is
 *     VANILLA), vanilla inverted indexing is used and permanent bias is untouched
 *     by bribery.
 *
 * NULL `st`, out-of-range ids, or s==m -> returns 0 and stores nothing. */
int realmrun_diplo_update_pair(realmrun_diplo_state *st, const realmrun_diplo_snapshot *snap,
                               int s, int m, const realmrun_codepatch *cfg);

/* Convenience: recompute every ordered pair (s != m) into st->disp via
 * realmrun_diplo_update_pair. NOTE this is a pure full-table recompute; it does
 * NOT model the vanilla F-01 "values lag because a side only updates on its own
 * turn" timing bug (that is a scheduling concern for the game/AI caller). */
void realmrun_diplo_update_all(realmrun_diplo_state *st, const realmrun_diplo_snapshot *snap,
                               const realmrun_codepatch *cfg);

/* Last-computed d(S->M) from st->disp (does not recompute). Out-of-range / NULL
 * / s==m -> 0. */
int realmrun_diplo_disposition(const realmrun_diplo_state *st, int s, int m);

/* Diplomatic-Report ire band index 0..8 for a disposition value, from the
 * FORMATS bands < 5, <10, <15, <20, <30, <40, <60, <90, >=90 (best..worst).
 * Values below MIN clamp to band 0; at/above 90 -> band 8. Index only, no text. */
int realmrun_diplo_band(int ire);

/* ====================================================================== */
/* State persistence (T-M5-04c) -- realmrun's OWN versioned save blob      */
/* ====================================================================== */
/*
 * Serialise the whole realmrun_diplo_state into a self-describing, versioned,
 * little-endian blob tagged with a realmrun-OWN magic + version byte. This is
 * NOT the original SAV (that stays blocked); it is realmrun's private format,
 * and it is NOT yet wired into game.c / savegame.c (the turn-loop game owns
 * game.c; the savegame container section is the next slice -- see BACKLOG 19 /
 * HANDOFF-LOG). Pure C11, no heap.
 *
 * The blob stores side_count, direction, and every per-pair field the state
 * holds -- relation, outstanding alliance offer, the treachery/bribe/razed
 * counters, permanent bias, the cached disposition ("ire") and (version >= 2,
 * T-M6-03e) the outstanding peace offer -- for the active side_count x
 * side_count block only. Slots >= side_count are always zero after
 * realmrun_diplo_init and are re-zeroed on load, so the omitted region needs no
 * encoding and the round-trip stays exact:
 *   - save -> load -> save is byte-identical, and
 *   - a loaded state reproduces realmrun_diplo_disposition for every pair.
 *
 * All integers are little-endian with explicit per-field encoding (no struct
 * dumps), so a blob is byte-identical across x86_64 and arm64. Layout:
 *   magic "RRDP"(4) + version u8(1) + side_count u8(1) + direction u8(1),
 *   then, for the side_count x side_count block in row-major (s,m) order, the
 *   relation(u8), offer(u8), treachery(i32), bribe(i64), razed(i32), bias(i32)
 *   and disposition(i32) planes, each plane contiguous, and -- ONLY when the
 *   blob's version is >= 2 -- a trailing peace_offer(u8) plane. realmrun_diplo_save
 *   always writes the CURRENT version (2), so every fresh save carries that
 *   plane; realmrun_diplo_load still accepts a version-1 blob with no such
 *   plane and leaves every peace_offered slot 0 (no offers), so pre-T-M6-03e
 *   saves keep loading unchanged.
 *
 * Load decodes into a LOCAL temporary and validates it fully BEFORE touching
 * `st`, so on ANY error the destination is left unchanged. Strict validation:
 *   REALMRUN_E_INVALID     NULL st/buf, bad magic, version 0, side_count out of
 *                          [1, REALMRUN_DIPLO_MAX_SIDES], a direction/relation
 *                          enum out of range, an offer or peace-offer byte not
 *                          0/1, a counter below 0 (outside its [0, saturating]
 *                          range), a bribe beyond LONG_MAX, a disposition
 *                          outside [MIN, MAX], or trailing bytes past the
 *                          declared blob
 *   REALMRUN_E_TRUNCATED   blob ends before the format says it should
 *   REALMRUN_E_UNSUPPORTED blob version newer than this build
 *   REALMRUN_E_OVERRUN     cap < realmrun_diplo_save_size(st) on save */

#define REALMRUN_DIPLO_SAVE_VERSION 2

/* Exact byte size a save of `st` occupies. 0 on NULL `st` or a side_count
 * outside [1, REALMRUN_DIPLO_MAX_SIDES]. */
size_t realmrun_diplo_save_size(const realmrun_diplo_state *st);

/* Serialise `st` into `buf` (capacity `cap`); *out_len (if non-NULL) gets the
 * bytes written. REALMRUN_E_INVALID on NULL st/buf or an out-of-range
 * side_count; REALMRUN_E_OVERRUN if cap < realmrun_diplo_save_size(st). */
realmrun_err realmrun_diplo_save(const realmrun_diplo_state *st,
                                 uint8_t *buf, size_t cap, size_t *out_len);

/* Restore a blob produced by realmrun_diplo_save into `st`. Decodes into a
 * local temporary and only commits on full success, so on ANY error `st` is
 * left unchanged. Error codes as in the block comment above. */
realmrun_err realmrun_diplo_load(realmrun_diplo_state *st,
                                 const uint8_t *buf, size_t len);

#endif
