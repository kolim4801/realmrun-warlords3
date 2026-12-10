/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "combat.h"

#include <string.h>

#include "codepatch_units.h" /* W3CP F-11 hits-cap clamp at the ARM adapter */
#include "combat_effects.h"  /* W3CP F-04 special-effects pipeline in resolve */

/* ===========================================================================
 * NEUTRAL PLACEHOLDER MAGNITUDES - (?) per FORMATS §"Rules semantics (S-M5-01)"
 * ===========================================================================
 * S-M5-01 proves the combat modifier SET and its clamps but leaves every number
 * and the hit/kill rule (?). The constants below are deliberately small and
 * obviously synthetic - NOT guessed original values (clean-room, LEGAL.md §3).
 * Replace them with the measured formulas at L3 Proton+Frontier parity; the
 * pipeline/clamp wiring around them does not change. */

/* (?) flat strength delta for a matching terrain-bonus token. */
#define REALMRUN_COMBAT_PH_TERRAIN_BONUS 1
/* (?) flat strength delta for a hero in the stack. */
#define REALMRUN_COMBAT_PH_HERO_BONUS 1
/* Measured (S-P3-COMBAT-MEASURE-GUI, 2026-11-17, owner-install edtext.tex):
 * "Each point of poison gives you a 4% chance of poisoning any enemies you
 * come into contact with, dropping their Strength by 1." — a landed Poison
 * permanently drops the target's STRENGTH by 1 (one-off, floored at 1), NOT
 * a per-round hit tick; Disease drops HITS by 1 (combat_effects.c). */
#define REALMRUN_COMBAT_PH_POISON_STR 1
/* (?) strength delta per medal rank (rank 0..4 -> +0..+4): the shipped
 * edtext.tex medal body is EMPTY, so only the dice gates are measured
 * (award_medals below); the rank bonus magnitude stays (?). */
#define REALMRUN_COMBAT_PH_MEDAL_STR 1

/* The (?) ability-vs-ability bonus matrix (P2-COMBAT-ABILITIES). S-M5-01 proves
 * abilities interact in combat but not the table; these neutral rows are the
 * documented placeholder choice (HANDOFF-LOG): an unanswered `fly` or `archery`
 * token is worth +1, and `archery` adds a further +1 against a flying foe (the
 * archer shoots it out of the air). Rows are additive; a NULL foe_tok row means
 * "self has it, foe does not".
 *
 * P3-COMBAT-MEASURE DATA survey (2026-11-17, 206 shipped .ARM records of the
 * owner Frontier install, hash list gamedata/rea/S-P3-COMBAT-TOKEN-input-hashes
 * .sha256.txt): the 4x9-B sub-slots @0xb2 carry ONLY terrain-bonus tokens
 * (hills/forest/marsh/desert/ice/dungeon/woods/desertdk, mixed case), the
 * ability token `Fly` (also `FLY` — case-insensitive matching below is
 * mandatory and confirmed by data), and the explicit filler `None` (which must
 * never match a row or terrain, and cannot via ci_eq). NO shipped sub-slot
 * carries `archery`, `poison`, `disease`, `paralyz*`, `curse` or `assassin`,
 * so the archery rows stay dead-on-shipped-data (?) placeholders and the
 * special-effect tokens can only reach a unit through hero/item/spell wiring
 * (game.c: spell 31 -> "fly").
 *
 * S-P3-COMBAT-MEASURE-GUI (2026-11-17): the measured Flying semantics is NOT
 * a strength row at all — the owner-install edtext.tex body for Flying is
 * "No Terrain Bonus": a flyer simply never collects the terrain bonus (see
 * mod_terrain). The old unanswered-fly +1 morale row is therefore removed;
 * the part-1 "Fly"/"FLY" carrier measurement stays valid for token match. */
static const struct combat_ab_row {
    const char *self_tok;
    const char *foe_tok; /* NULL = unanswered */
    int bonus;
} combat_ab_matrix[] = {
    {"archery", NULL, 1},  /* unanswered archery (?) — no shipped .ARM carrier (measured) */
    {"archery", "fly", 1}, /* ranged answer to a flying foe (?) — no shipped .ARM carrier */
};

/* Case-insensitive ASCII compare of two NUL-terminated tokens (no locale, no
 * strings.h dependency - keeps the core portable and deterministic). */
static int ci_prefix(const char *a, const char *b)
{
    for (; *b; a++, b++) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return 1;
}

static int ci_eq(const char *a, const char *b)
{
    return strlen(a) == strlen(b) && ci_prefix(a, b);
}

static int ascii_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int ascii_alnum(char c)
{
    return ascii_alpha(c) || (c >= '0' && c <= '9');
}

static const char *arm_ability_token(const char *slot)
{
    static const struct {
        const char *alias;
        const char *canonical;
    } abilities[] = {
        {"first strike", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"firststr", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"first str", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"first_str", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"first-str", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"first st", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"1st str", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"1ststr", REALMRUN_COMBAT_EFFECT_FIRSTSTR},
        {"regenerate", REALMRUN_COMBAT_EFFECT_REGEN},
        {"regenerat", REALMRUN_COMBAT_EFFECT_REGEN},
        {"regenera", REALMRUN_COMBAT_EFFECT_REGEN},
        {"regen", REALMRUN_COMBAT_EFFECT_REGEN},
        {"ambush", REALMRUN_COMBAT_EFFECT_AMBUSH},
        {"slayer", REALMRUN_COMBAT_EFFECT_SLAYER},
        {"shield", REALMRUN_COMBAT_EFFECT_SHIELD},
        {"immune", REALMRUN_COMBAT_EFFECT_IMMUNE},
        {"drain", REALMRUN_COMBAT_EFFECT_DRAIN},
        {"resist", REALMRUN_COMBAT_EFFECT_RESIST},
    };
    const char *start = slot;
    while (*start == ' ' || *start == '\t') start++;
    for (size_t i = 0; i < sizeof(abilities) / sizeof(abilities[0]); i++) {
        size_t len = strlen(abilities[i].alias);
        if (ci_prefix(start, abilities[i].alias) && !ascii_alpha(start[len]))
            return abilities[i].canonical;
    }
    return slot;
}

static const char *canonical_race_from_text(const char *text)
{
    static const struct {
        const char *keyword;
        const char *race;
    } races[] = {
        {"dragon", "dragon"},
        {"demon", "demon"}, {"devil", "demon"},
        {"undead", "undead"}, {"vampire", "undead"},
        {"lich", "undead"}, {"wraith", "undead"},
        {"elf", "elf"}, {"elven", "elf"},
        {"highelf", "elf"}, {"darkelf", "elf"}, {"delf", "elf"},
        {"monster", "monster"}, {"human", "human"},
    };
    static const char *const race_title_suffixes[] = {
        "slayer", "hunter", "killer", "bane",
    };
    while (*text) {
        if (!ascii_alnum(*text)) {
            text++;
            continue;
        }
        const char *start = text;
        while (ascii_alnum(*text)) text++;
        size_t len = (size_t)(text - start);
        for (size_t i = 0; i < sizeof(races) / sizeof(races[0]); i++) {
            if (strlen(races[i].keyword) != len || !ci_prefix(start, races[i].keyword))
                continue;

            const char *next = text;
            while (*next && !ascii_alnum(*next)) next++;
            const char *end = next;
            while (ascii_alnum(*end)) end++;
            size_t next_len = (size_t)(end - next);
            size_t j = 0;
            for (; j < sizeof(race_title_suffixes) / sizeof(race_title_suffixes[0]); j++) {
                if (strlen(race_title_suffixes[j]) == next_len
                    && ci_prefix(next, race_title_suffixes[j]))
                    break;
            }
            if (j == sizeof(race_title_suffixes) / sizeof(race_title_suffixes[0]))
                return races[i].race;
            break;
        }
    }
    return NULL;
}

/* --------------------------- construction -------------------------------- */

void realmrun_combat_stack_init(realmrun_combat_stack *s)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
}

realmrun_combat_unit realmrun_combat_unit_make(const char *name, int strength, int hits,
                                               int is_hero)
{
    realmrun_combat_unit u;
    memset(&u, 0, sizeof(u));
    if (name) {
        size_t n = strlen(name);
        if (n > sizeof(u.name) - 1) n = sizeof(u.name) - 1;
        memcpy(u.name, name, n);
        u.name[n] = '\0';
    }
    u.strength = strength < 0 ? 0 : strength;
    u.hits = hits;
    u.hits_left = hits;
    u.is_hero = is_hero ? 1 : 0;
    u.alive = hits > 0 ? 1 : 0;
    u.token_count = 0;
    return u;
}

realmrun_combat_unit realmrun_combat_unit_make_cfg(const char *name, int strength,
                                                   int hits, int is_hero,
                                                   const realmrun_codepatch *cfg)
{
    int hp = hits;
    if (hp > 0) {
        if (is_hero) hp = realmrun_codepatch_hero_base_hits(cfg, hp);
        int max_hp = realmrun_codepatch_max_hits(cfg);
        hp = realmrun_codepatch_clamp_hits(cfg, hp);
        if (hp > max_hp) hp = max_hp;
    }
    return realmrun_combat_unit_make(name, strength, hp, is_hero);
}

void realmrun_combat_unit_add_token(realmrun_combat_unit *u, const char *tok)
{
    if (!u || !tok || tok[0] == '\0') return;
    if (u->token_count >= REALMRUN_COMBAT_MAX_TOKENS) return;
    char *dst = u->tokens[u->token_count];
    size_t n = strlen(tok);
    if (n > REALMRUN_COMBAT_TOKEN_LEN - 1) n = REALMRUN_COMBAT_TOKEN_LEN - 1;
    memcpy(dst, tok, n);
    dst[n] = '\0';
    u->token_count++;
}

int realmrun_combat_unit_has_token(const realmrun_combat_unit *u, const char *tok)
{
    if (!u || !tok) return 0;
    if ((u->granted_fly && ci_eq(tok, "fly")) ||
        (u->granted_shield && ci_eq(tok, REALMRUN_COMBAT_EFFECT_SHIELD))) return 1;
    for (int i = 0; i < u->token_count; i++)
        if (ci_eq(u->tokens[i], tok)) return 1;
    return 0;
}

int realmrun_combat_unit_token_points(const realmrun_combat_unit *u, const char *tok)
{
    if (!u || !tok) return 0;
    int n = 0;
    for (int i = 0; i < u->token_count; i++)
        if (ci_eq(u->tokens[i], tok)) n++;
    return n;
}

realmrun_err realmrun_combat_stack_add(realmrun_combat_stack *s, realmrun_combat_unit u)
{
    if (!s) return REALMRUN_E_INVALID;
    if (s->count >= REALMRUN_COMBAT_MAX_UNITS) return REALMRUN_E_OVERRUN;
    s->units[s->count++] = u;
    return REALMRUN_OK;
}

static int unit_precedes(const realmrun_combat_unit *a, const realmrun_combat_unit *b)
{
    if (!!a->is_hero != !!b->is_hero) return !a->is_hero;
    if (a->strength != b->strength) return a->strength < b->strength;
    return a->hits < b->hits;
}

void realmrun_combat_sort_w3dlr(realmrun_combat_stack *s, uint8_t *out_perm)
{
    if (!s || s->count < 1) return;
    if (out_perm) out_perm[0] = 0;
    for (int i = 1; i < s->count; i++) {
        realmrun_combat_unit unit = s->units[i];
        int j = i;
        while (j > 0 && unit_precedes(&unit, &s->units[j - 1])) {
            s->units[j] = s->units[j - 1];
            if (out_perm) out_perm[j] = out_perm[j - 1];
            j--;
        }
        s->units[j] = unit;
        if (out_perm) out_perm[j] = (uint8_t)i;
    }
}

realmrun_err realmrun_combat_unit_from_arm(const realmrun_arm *arm, int is_hero,
                                           const realmrun_codepatch *cfg,
                                           realmrun_combat_unit *out)
{
    if (!arm || !out) return REALMRUN_E_INVALID;
    /* The ability block spans 4 × 9-B sub-slots ending at 0xd6; the record must
     * be long enough to hold it. Decoded ARM records are always 252 B, but
     * guard anyway so no slot read goes out of bounds. */
    size_t need = (size_t)REALMRUN_COMBAT_ARM_ABILITY_OFF
                  + (size_t)REALMRUN_COMBAT_MAX_TOKENS * REALMRUN_COMBAT_TOKEN_LEN;
    if (arm->raw_len < need) return REALMRUN_E_INVALID;

    int strength = arm->stats[REALMRUN_COMBAT_ARM_STRENGTH_IDX];
    int hits = arm->stats[REALMRUN_COMBAT_ARM_HITS_IDX];
    /* W3CP F-11: transform hero base hits when `is_hero` is set, and clamp hits
     * to the raised cap at creation when the fix is on; off/NULL leaves the ARM
     * value untouched (vanilla, no cap in the base model). */
    if (is_hero)
        hits = realmrun_codepatch_hero_base_hits(cfg, hits);
    if (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F11)) {
        int max_hp = realmrun_codepatch_max_hits(cfg);
        hits = realmrun_codepatch_clamp_hits(cfg, hits);
        if (hits > max_hp) hits = max_hp;
    }
    *out = realmrun_combat_unit_make(arm->name, strength, hits, is_hero);
    const char *norm = canonical_race_from_text(arm->type_name);
    const char *race = norm ? norm : arm->type_name;
    for (size_t i = 0; i < sizeof(out->race) - 1 && race[i]; i++)
        out->race[i] = race[i];

    /* Read each 9-B ability/terrain sub-slot: stop at the first NUL WITHIN the
     * slot and never scan across a boundary (post-NUL bytes are uninitialised
     * host memory, S-M1-02b). Empty slots are skipped. */
    for (int i = 0; i < REALMRUN_COMBAT_MAX_TOKENS; i++) {
        const uint8_t *slot =
            arm->raw + REALMRUN_COMBAT_ARM_ABILITY_OFF + (size_t)i * REALMRUN_COMBAT_TOKEN_LEN;
        char tok[REALMRUN_COMBAT_TOKEN_LEN + 1];
        size_t n = 0;
        while (n < REALMRUN_COMBAT_TOKEN_LEN && slot[n] != 0) {
            tok[n] = (char)slot[n];
            n++;
        }
        tok[n] = '\0';
        realmrun_combat_unit_add_token(out, arm_ability_token(tok));
    }
    return REALMRUN_OK;
}

static const char *her_race_for(const realmrun_her *her)
{
    const char *race = canonical_race_from_text(her->id);
    if (race) return race;
    race = canonical_race_from_text(her->class_name);
    return race ? race : "human";
}

realmrun_err realmrun_combat_unit_from_her(const realmrun_her *her, int strength,
                                           const realmrun_codepatch *cfg,
                                           realmrun_combat_unit *out)
{
    if (!her || !out || her->raw_len < REALMRUN_HER_SIZE)
        return REALMRUN_E_INVALID;
    int base = (int)her->raw[REALMRUN_HER_OFF_BASE_HITS];
    if (base < 1) base = 1;
    int hp = her->f11_applied ? base
                              : realmrun_codepatch_hero_base_hits(cfg, base);
    int max_hp = realmrun_codepatch_max_hits(cfg);
    hp = realmrun_codepatch_clamp_hits(cfg, hp);
    if (hp > max_hp) hp = max_hp;
    if (strength <= 0) {
        int base_strength = realmrun_her_base_str(her);
        if (base_strength > 0) strength = base_strength;
    }
    *out = realmrun_combat_unit_make(her->class_name, strength, hp, 1);
    const char *race = her_race_for(her);
    size_t len = strlen(race);
    if (len >= sizeof(out->race)) len = sizeof(out->race) - 1;
    memcpy(out->race, race, len);
    out->race[len] = '\0';
    return REALMRUN_OK;
}

/* --------------------------- default pipeline ---------------------------- */

/* (?) Terrain: +bonus to a unit that carries a terrain-bonus token matching the
 * battlefield terrain — EXCEPT a flyer: the measured Flying semantics is "No
 * Terrain Bonus" (S-P3-COMBAT-MEASURE-GUI, edtext.tex). No named *Limit clamp
 * (terrain is not one of the four [COMBAT] range keys). */
static long mod_terrain(const realmrun_combat_modifier *self, const realmrun_combat_ctx *ctx)
{
    (void)self;
    if (!ctx->env || ctx->env->terrain[0] == '\0') return 0;
    if (realmrun_combat_unit_has_token(ctx->self_unit, "fly")) return 0;
    return realmrun_combat_unit_has_token(ctx->self_unit, ctx->env->terrain)
               ? REALMRUN_COMBAT_PH_TERRAIN_BONUS
               : 0;
}

/* (?) Fortify/siege family, ONE modifier so the family band applies once: the
 * defender's city defence (CITY @160, S-M4-01d, mapped through the divisor)
 * plus the stack-wide fortify-vs-siege bucket the caller summed from
 * EffectSlots, summed and clamped together by FortifySiegeLimit. */
static long mod_fortify(const realmrun_combat_modifier *self, const realmrun_combat_ctx *ctx)
{
    (void)self;
    long b = ctx->self_stack ? ctx->self_stack->bonus_fortify_siege : 0;
    if (ctx->env && ctx->env->in_city) {
        if (ctx->self_stack)
            b += ctx->is_attacker ? ctx->self_stack->bonus_siege
                                  : ctx->self_stack->bonus_fortify;
        if (!ctx->is_attacker)
            b += ctx->env->city_defence / REALMRUN_COMBAT_PH_CITY_DIVISOR;
    }
    return b;
}

static int slayer_bonus_applies(const realmrun_combat_unit *self,
                                const realmrun_combat_unit *foe)
{
    if (realmrun_combat_unit_has_token(self, REALMRUN_COMBAT_EFFECT_SLAYER))
        return 1;
    if (!foe || !foe->race[0]) return 0;

    const char *norm = canonical_race_from_text(foe->race);
    const char *race = norm ? norm : foe->race;
    return (ci_eq(race, "dragon") &&
            realmrun_combat_unit_has_token(self, REALMRUN_COMBAT_EFFECT_SLAY_DRAGON)) ||
           (ci_eq(race, "monster") &&
            realmrun_combat_unit_has_token(self, REALMRUN_COMBAT_EFFECT_SLAY_MONSTER)) ||
           ((ci_eq(race, "demon") || ci_eq(race, "undead")) &&
            realmrun_combat_unit_has_token(self, REALMRUN_COMBAT_EFFECT_SLAY_EVIL)) ||
           (ci_eq(race, "human") &&
            realmrun_combat_unit_has_token(self, REALMRUN_COMBAT_EFFECT_SLAY_HUMAN)) ||
           (ci_eq(race, "elf") &&
            realmrun_combat_unit_has_token(self, REALMRUN_COMBAT_EFFECT_SLAY_ELF));
}

/* (?) Morale/fear family, ONE modifier so the family band applies once: the
 * stack-wide morale-vs-fear bucket the caller summed from EffectSlots PLUS
 * the ability-vs-ability matrix (the matrix rides the morale band - the spec
 * names no separate ability *Limit, (?) HANDOFF-LOG), summed and clamped
 * together by MoraleFearLimit. */
static long mod_morale(const realmrun_combat_modifier *self, const realmrun_combat_ctx *ctx)
{
    (void)self;
    long b = ctx->self_stack ? ctx->self_stack->bonus_morale_fear : 0;
    if (ctx->foe_stack) b -= ctx->foe_stack->penalty_fear;
    for (size_t i = 0; i < sizeof(combat_ab_matrix) / sizeof(combat_ab_matrix[0]); i++) {
        const struct combat_ab_row *row = &combat_ab_matrix[i];
        if (!realmrun_combat_unit_has_token(ctx->self_unit, row->self_tok)) continue;
        if (row->foe_tok) {
            /* Paired row: fires only when the foe carries the paired token. */
            if (!realmrun_combat_unit_has_token(ctx->foe_unit, row->foe_tok)) continue;
        } else if (realmrun_combat_unit_has_token(ctx->foe_unit, row->self_tok)) {
            /* Unanswered row: mutual possession cancels the advantage. */
            continue;
        }
        b += row->bonus;
    }
    if (slayer_bonus_applies(ctx->self_unit, ctx->foe_unit))
        b += 2;
    if (realmrun_combat_unit_has_token(ctx->self_unit, REALMRUN_COMBAT_EFFECT_SHIELD))
        b += 1;
    return b;
}

/* (?) Leadership/chaos + hero family: the stack bucket plus the hero's own
 * presence bonus. Clamped by LeadershipChaosLimit (its own band, never the
 * morale or fortify band - P0-WIRE-ITEMS review). */
static long mod_leadership(const realmrun_combat_modifier *self, const realmrun_combat_ctx *ctx)
{
    (void)self;
    long b = 0;
    if (ctx->self_unit->is_hero) b += REALMRUN_COMBAT_PH_HERO_BONUS;
    if (ctx->self_stack) b += ctx->self_stack->bonus_leadership_chaos;
    if (ctx->foe_stack) b -= ctx->foe_stack->penalty_chaos;
    return b;
}

/* (?) Medal rank: +1 strength per rank (0..4), a plain contribution to the
 * final bonus like terrain (no named *Limit key of its own). */
static long mod_medal(const realmrun_combat_modifier *self, const realmrun_combat_ctx *ctx)
{
    (void)self;
    return (long)ctx->self_unit->medal_rank * REALMRUN_COMBAT_PH_MEDAL_STR;
}

size_t realmrun_combat_default_modifiers(const realmrun_rules *rules,
                                         realmrun_combat_modifier *out, size_t cap)
{
    if (!out) return 0;
    const realmrun_combat_modifier defs[] = {
        {"terrain", mod_terrain, NULL, NULL},
        {"fortify", mod_fortify, rules ? &rules->combat.fortifysiegelimit : NULL, NULL},
        {"morale", mod_morale, rules ? &rules->combat.moralefearlimit : NULL, NULL},
        {"leadership", mod_leadership, rules ? &rules->combat.leadershipchaoslimit : NULL, NULL},
        {"medal", mod_medal, NULL, NULL},
    };
    size_t n = sizeof(defs) / sizeof(defs[0]);
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) out[i] = defs[i];
    return n;
}

/* ------------------------------- resolve --------------------------------- */

/* Sum the pipeline's clamped deltas for one duel, then apply FinalBonusLimit. */
static int compute_bonus(const realmrun_combat_modifier *mods, size_t n,
                         const realmrun_combat_ctx *ctx)
{
    long total = 0;
    for (size_t i = 0; i < n; i++) {
        if (!mods[i].fn) continue;
        long d = mods[i].fn(&mods[i], ctx);
        if (mods[i].clamp) d = realmrun_rules_clamp(mods[i].clamp, d);
        total += d;
    }
    if (ctx->rules) total = realmrun_rules_clamp(&ctx->rules->combat.finalbonuslimit, total);
    return (int)total;
}

/* Index of the first alive unit, or -1 if the stack is destroyed. */
static int front_unit(const realmrun_combat_stack *s)
{
    for (int i = 0; i < s->count; i++)
        if (s->units[i].alive) return i;
    return -1;
}

static int count_alive(const realmrun_combat_stack *s)
{
    int n = 0;
    for (int i = 0; i < s->count; i++)
        if (s->units[i].alive) n++;
    return n;
}

static int has_opening_strike(const realmrun_combat_unit *u)
{
    return realmrun_combat_unit_has_token(u, REALMRUN_COMBAT_EFFECT_FIRSTSTR)
        || realmrun_combat_unit_has_token(u, REALMRUN_COMBAT_EFFECT_AMBUSH);
}

static void regenerate_after_win(realmrun_combat_unit *winner)
{
    if (winner->alive && winner->hits_left < winner->hits
        && realmrun_combat_unit_has_token(winner, REALMRUN_COMBAT_EFFECT_REGEN))
        winner->hits_left++;
}

static void log_event(realmrun_combat_log *log, const realmrun_combat_event *ev)
{
    if (!log) return;
    if (log->count >= log->cap) {
        log->overflowed = 1;
        return;
    }
    log->events[log->count++] = *ev;
}

/* Medal roll: for each surviving eligible unit below rank 4, roll
 * BaseMedalChance, then a percent roll against the MedalDice gate of the
 * NEXT rank (MedalDice1 for rank 0). Measured shipped values
 * (S-P3-COMBAT-MEASURE-GUI, 2026-11-17: Default.rul == Frontier.rul
 * [COMBAT]): BaseMedalChance=20, MedalDice1..4 = 30/26/22/18 — serial gates,
 * combined per-victory advance chance 6.0/5.2/4.4/3.6%; medals only for
 * regulars (MedalsForRegulars=On, Mercs/Allies Off). What a rank is worth
 * beyond the (?) +1/row stays unmeasured (the shipped edtext.tex medal body
 * is empty). Draws happen strictly AFTER the outcome is decided, so they
 * never feed back into the battle; a NULL/zero-chance rules model draws
 * nothing. Returns the number of promotions awarded. */
static int award_medals(realmrun_combat_stack *s, const realmrun_rules *rules,
                        realmrun_rng *rng)
{
    if (!s || !rules || !rng) return 0;
    int awarded = 0;
    for (int i = 0; i < s->count; i++) {
        realmrun_combat_unit *u = &s->units[i];
        if (!u->alive || !u->medal_eligible || u->medal_rank >= 4) continue;
        if (!realmrun_rng_percent(rng, (int)rules->combat.basemedalchance.v.integer))
            continue;
        int gate;
        switch (u->medal_rank) {
        case 0: gate = (int)rules->combat.medaldice1.v.integer; break;
        case 1: gate = (int)rules->combat.medaldice2.v.integer; break;
        case 2: gate = (int)rules->combat.medaldice3.v.integer; break;
        default: gate = (int)rules->combat.medaldice4.v.integer; break;
        }
        if (realmrun_rng_percent(rng, gate)) {
            u->medal_rank++;
            awarded++;
        }
    }
    return awarded;
}

#define REALMRUN_COMBAT_DRAIN_PAIR_CAP 256u

realmrun_err realmrun_combat_resolve_cfg(realmrun_combat_stack *attacker,
                                         realmrun_combat_stack *defender,
                                         const realmrun_combat_env *env,
                                         const realmrun_rules *rules,
                                         const realmrun_codepatch *cfg,
                                         realmrun_rng *rng,
                                         const realmrun_combat_modifier *mods,
                                         size_t n_mods,
                                         realmrun_combat_log *log,
                                         realmrun_combat_result *out_result)
{
    if (!attacker || !defender || !rng || !out_result) return REALMRUN_E_INVALID;
    if (attacker->count <= 0 || defender->count <= 0) return REALMRUN_E_INVALID;

    /* Reset mutable battle state so a seed + inputs reproduce exactly. The
     * medal fields are caller INPUTS and are deliberately not reset (the
     * resolver only raises medal_rank via award_medals). */
    for (int i = 0; i < attacker->count; i++) {
        attacker->units[i].hits_left = attacker->units[i].hits;
        attacker->units[i].alive = attacker->units[i].hits > 0;
        attacker->units[i].poisoned = 0;
        attacker->units[i].paralyzed = 0;
        attacker->units[i].paralyzed_ever = 0;
        attacker->units[i].cursed = 0;
        attacker->units[i].poison_str_lost = 0;
        attacker->units[i].disease_hits_lost = 0;
    }
    for (int i = 0; i < defender->count; i++) {
        defender->units[i].hits_left = defender->units[i].hits;
        defender->units[i].alive = defender->units[i].hits > 0;
        defender->units[i].poisoned = 0;
        defender->units[i].paralyzed = 0;
        defender->units[i].paralyzed_ever = 0;
        defender->units[i].cursed = 0;
        defender->units[i].poison_str_lost = 0;
        defender->units[i].disease_hits_lost = 0;
    }

    if (log) {
        log->count = 0;
        log->overflowed = 0;
    }

    /* Default pipeline bound to `rules` when the caller passes none. */
    realmrun_combat_modifier def_mods[8];
    if (!mods || n_mods == 0) {
        n_mods = realmrun_combat_default_modifiers(rules, def_mods,
                                                   sizeof(def_mods) / sizeof(def_mods[0]));
        mods = def_mods;
    }

    /* Default special-effects pipeline (W3CP F-04 acid-lightning plus the
     * P2-COMBAT-ABILITIES status and assassination callbacks). */
    realmrun_combat_effect_mod eff_mods[4];
    size_t n_eff_mods = realmrun_combat_effects_default_mods(
        eff_mods, sizeof(eff_mods) / sizeof(eff_mods[0]));

    unsigned round = 0;
    unsigned pair_rounds = 0;
    int prev_ai = -1, prev_di = -1;
    for (;;) {
        int ai = front_unit(attacker);
        int di = front_unit(defender);
        if (ai < 0 || di < 0) break; /* a stack is destroyed */

        realmrun_combat_unit *ua = &attacker->units[ai];
        realmrun_combat_unit *ud = &defender->units[di];

        /* (?) Paralysis: a paralyzed front unit cannot strike this round, so
         * the foe lands the blow unopposed (no contested draw); the flag burns
         * for one round. Both paralyzed -> both burn the flag and the round
         * resolves contested (documented choice, HANDOFF-LOG). */
        int opening = 0;
        int a_fs = 0;
        int a_par = ua->paralyzed;
        int d_par = ud->paralyzed;
        if (prev_ai != ai || prev_di != di) {
            pair_rounds = 0;
            prev_ai = ai;
            prev_di = di;
            a_fs = !a_par && has_opening_strike(ua);
            int d_fs = !d_par && has_opening_strike(ud);
            opening = a_fs != d_fs;
        }

        int attacker_hit;
        if (a_par != d_par) {
            attacker_hit = d_par; /* only the unparalyzed side can strike */
        } else {
            realmrun_combat_ctx ca = {ua, attacker, ud, defender, 1, env, rules};
            realmrun_combat_ctx cd = {ud, defender, ua, attacker, 0, env, rules};
            /* Curse no longer suppresses the pipeline bonus: the measured
             * scope is "permanently removing a medal & blessing" (applied on
             * landing below), not voiding combat bonuses. */
            int ea = ua->strength + compute_bonus(mods, n_mods, &ca);
            int ed = ud->strength + compute_bonus(mods, n_mods, &cd);
            if (ea < 1) ea = 1; /* effective strength floors at 1 (?) */
            if (ed < 1) ed = 1;

            /* (?) hit rule: one contested draw over the combined effective
             * strength; the stronger side is proportionally likelier to land
             * the blow. The real strength->hit/kill mapping is (?) -> L3. */
            long roll = realmrun_rng_uniform(rng, 1, (long)ea + (long)ed);
            attacker_hit = roll <= ea;
        }
        if (opening && attacker_hit != a_fs) continue;

        /* Openers are evaluated only at matchup entry. A landed blow consumes
         * paralysis so an opening hit cannot also grant an unopposed hit. */
        ua->paralyzed = 0;
        ud->paralyzed = 0;

        realmrun_combat_unit *striker = attacker_hit ? ua : ud;
        realmrun_combat_unit *loser = attacker_hit ? ud : ua;
        pair_rounds++;
        loser->hits_left -= 1;
        if (pair_rounds < REALMRUN_COMBAT_DRAIN_PAIR_CAP
            && striker->hits_left > 0 && striker->hits_left < striker->hits
            && realmrun_combat_unit_has_token(striker, REALMRUN_COMBAT_EFFECT_DRAIN))
            striker->hits_left++;

        realmrun_combat_effect_result fx;
        if (realmrun_combat_effects_resolve(striker, loser, rules, cfg, rng,
                                            eff_mods, n_eff_mods, &fx) == REALMRUN_OK) {
            loser->hits_left -= fx.target_hits;
            /* Landed status effects — measured magnitudes (S-P3-COMBAT-
             * MEASURE-GUI, 2026-11-17, owner-install edtext.tex bodies +
             * Default.rul/Frontier.rul [COMBAT]):
             *   Poison   "dropping their Strength by 1" — battle-permanent
             *            one-off strength drop per landed poison, floored at
             *            1 (NOT a per-round hit tick); the accumulated drop
             *            (poison_str_lost) is folded onto the LIVE unit's
             *            strength_delta by the game layer's survivor copy
             *            (realmrun_game_unit_apply_battle, game.c), so the
             *            effect survives the copied masters.
             *   Disease  "dropping their Hits by 1" — one-off hit loss via
             *            fx.disease_hits (the death check below covers it);
             *            the accumulated loss (disease_hits_lost) folds onto
             *            the LIVE unit's hits_delta the same way.
             *   Curse    "permanently removing a medal & blessing" — strips
             *            one medal rank here; the blessing half is stripped on
             *            the LIVE unit by the game layer's survivor copy
             *            (realmrun_game_unit_apply_battle, game.c).
             *   Paralysis measured as Movement -3 on the strategic layer: the
             *            one-round combat stun flag below stays a documented
             *            local model; the paralyzed_ever marker carries the
             *            permanent move_max -3 to the surviving live unit
             *            (realmrun_game_unit_apply_battle, game.c). */
            if (fx.poison_landed) {
                loser->poisoned = 1;
                /* Permanent Str-1 marker for the live-unit fold below —
                 * ONLY the reduction actually taken: at the strength floor
                 * of 1 nothing is dropped, so no fictitious loss may ride
                 * the live carrier and swallow later bonuses. */
                if (loser->strength > 1) {
                    loser->strength -= REALMRUN_COMBAT_PH_POISON_STR;
                    if (loser->strength < 1) loser->strength = 1;
                    loser->poison_str_lost += REALMRUN_COMBAT_PH_POISON_STR;
                }
            }
            if (fx.paralysis_landed) {
                loser->paralyzed = 1;    /* one-round stun (local model) */
                loser->paralyzed_ever = 1; /* strategic Movement -3 marker */
            }
            if (fx.curse_landed) {
                loser->cursed = 1;
                if (loser->medal_rank > 0) loser->medal_rank--;
            }
            if (fx.disease_landed && fx.disease_hits > 0) {
                loser->hits_left -= fx.disease_hits;
                /* Permanent Hits-1 marker for the live-unit fold below. */
                loser->disease_hits_lost += fx.disease_hits;
            }
        }
        if (loser->hits_left <= 0) {
            loser->hits_left = 0;
            loser->alive = 0;
        }
        if (fx.striker_hits > 0) {
            striker->hits_left -= fx.striker_hits;
            if (striker->hits_left <= 0) {
                striker->hits_left = 0;
                striker->alive = 0;
                /* Preserve the single-winning-stack invariant if both stacks
                 * would reach 0 survivors on the same strike. */
                if (count_alive(attacker) == 0 && count_alive(defender) == 0) {
                    striker->hits_left = 1;
                    striker->alive = 1;
                }
            }
        }
        if (!loser->alive) regenerate_after_win(striker);
        if (!striker->alive) regenerate_after_win(loser);

        round++;
        realmrun_combat_event ev;
        ev.round = (uint16_t)(round > 0xffffu ? 0xffffu : round);
        ev.attacker_unit = (uint8_t)ai;
        ev.defender_unit = (uint8_t)di;
        ev.attacker_hit = (uint8_t)(attacker_hit ? 1 : 0);
        ev.loser_side = (uint8_t)(attacker_hit ? 1 : 0);
        ev.loser_unit = (uint8_t)(attacker_hit ? di : ai);
        ev.hits_left = (uint8_t)(loser->hits_left > 0xff ? 0xff : loser->hits_left);
        log_event(log, &ev);

        /* No per-round poison tick: the measured original Poison is a one-off
         * permanent strength drop applied where it lands (above) —
         * S-P3-COMBAT-MEASURE-GUI. The old end-of-round hit-tick model and its
         * both-stacks guard are gone with it. */
    }

    int a_alive = count_alive(attacker);
    int d_alive = count_alive(defender);
    out_result->attacker_survivors = a_alive;
    out_result->defender_survivors = d_alive;
    out_result->rounds = round;
    out_result->outcome =
        a_alive > 0 ? REALMRUN_COMBAT_ATTACKER_WINS : REALMRUN_COMBAT_DEFENDER_WINS;
    out_result->medals_awarded =
        award_medals(attacker, rules, rng) + award_medals(defender, rules, rng);
    return REALMRUN_OK;
}

realmrun_err realmrun_combat_resolve(realmrun_combat_stack *attacker,
                                     realmrun_combat_stack *defender,
                                     const realmrun_combat_env *env,
                                     const realmrun_rules *rules, realmrun_rng *rng,
                                     const realmrun_combat_modifier *mods, size_t n_mods,
                                     realmrun_combat_log *log,
                                     realmrun_combat_result *out_result)
{
    return realmrun_combat_resolve_cfg(attacker, defender, env, rules, NULL, rng,
                                       mods, n_mods, log, out_result);
}
