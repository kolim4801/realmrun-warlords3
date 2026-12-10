/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "campaign_game.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rul.h"

/* --- little-endian helpers (shared shape with campaign.c / game.c) -------- */

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t get_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint32_t get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_u64le(uint8_t *p, uint64_t v)
{
    put_u32le(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_u32le(p + 4, (uint32_t)(v >> 32));
}

static uint64_t get_u64le(const uint8_t *p)
{
    return (uint64_t)get_u32le(p) | ((uint64_t)get_u32le(p + 4) << 32);
}

/* ======================================================================== */
/* Scenario directory resolution                                            */
/* ======================================================================== */

/* Resolves the current episode's scenario directory to a REAL case-correct
 * filesystem path for realmrun_scenario_open. The campaign VFS indexes files,
 * not directories, so we resolve the scenario's required MAP.DAT through the
 * case-insensitive VFS and strip the trailing "/MAP.DAT" - an absent MAP.DAT
 * (no such scenario dir, or a dir that could not host a game) therefore reads as
 * NOT_FOUND, which is the right outcome for "episode cannot start". */
static realmrun_err resolve_scenario_dir(const realmrun_campaign_game *cg,
                                         const char *code,
                                         char *out_dir, size_t out_size)
{
    char req[1024];
    int n = snprintf(req, sizeof(req), "%s/%s/MAP.DAT", cg->scenario_root, code);
    if (n < 0 || (size_t)n >= sizeof(req)) return REALMRUN_E_INVALID;

    char real[1024];
    realmrun_err e = realmrun_vfs_resolve(cg->vfs, req, real, sizeof(real));
    if (e != REALMRUN_OK) return e;

    char *slash = strrchr(real, '/');
    if (!slash || slash == real) return REALMRUN_E_INVALID;
    *slash = '\0';

    size_t dn = strlen(real);
    if (dn + 1 > out_size) return REALMRUN_E_INVALID;
    memcpy(out_dir, real, dn + 1);
    return REALMRUN_OK;
}

/* Typed-loads Rules<i>.ini into cg->rules. When the file is absent or malformed,
 * an empty document is loaded so every rules slot is the neutral MISSING
 * placeholder (never left as uninitialised memory that could read as OK). */
static void load_episode_rules(realmrun_campaign_game *cg, int i)
{
    memset(&cg->campaign_rules, 0, sizeof(cg->campaign_rules));
    cg->rules_present = 0;

    unsigned char *buf = NULL;
    size_t blen = 0;
    int have_file = 0;
    int rul_ok = 0;
    int camp_ok = 0;

    if (cg->sidecars.has_rules) {
        char name[64];
        int n = snprintf(name, sizeof(name), "Rules%d.ini", i);
        if (n > 0 && (size_t)n < sizeof(name) &&
            realmrun_vfs_read_file(cg->vfs, name, &buf, &blen) == REALMRUN_OK) {
            have_file = 1;
        }
    }

    realmrun_rul_doc doc;
    int line = 0;
    if (have_file &&
        realmrun_rul_parse((const char *)buf, blen, &doc, &line) == REALMRUN_OK) {
        realmrun_rules_load(&doc, &cg->rules);
        realmrun_rul_free(&doc);
        rul_ok = 1;
    }
    if (!rul_ok) {
        realmrun_rul_doc empty;
        if (realmrun_rul_parse("", 0, &empty, &line) == REALMRUN_OK) {
            realmrun_rules_load(&empty, &cg->rules);
            realmrun_rul_free(&empty);
        }
    }

    if (have_file &&
        realmrun_campaign_rules_parse(buf, blen, &cg->campaign_rules) == REALMRUN_OK)
        camp_ok = 1;
    cg->rules_present = (rul_ok || camp_ok) ? 1 : 0;
    free(buf);
}

/* Parses the MEASURED REWARD<i>.DAT shape (18 B = 9 x u16 LE, S-M6-01a) into
 * cg->reward. Absent / short / oversized files leave reward absent (present=0):
 * the box-index -> bonus-kind mapping is (?) and no value is ever guessed. */
static void load_episode_reward(realmrun_campaign_game *cg, int i)
{
    memset(&cg->reward, 0, sizeof(cg->reward));
    if (!cg->sidecars.has_reward) return;

    char name[64];
    int n = snprintf(name, sizeof(name), "REWARD%d.DAT", i);
    if (n <= 0 || (size_t)n >= sizeof(name)) return;

    unsigned char *buf = NULL;
    size_t blen = 0;
    if (realmrun_vfs_read_file(cg->vfs, name, &buf, &blen) != REALMRUN_OK)
        return;
    if (blen == 2u * REALMRUN_CAMPAIGN_REWARD_BOXES) { /* fixed 18 B (S-M6-01a); other sizes stay absent */
        for (int k = 0; k < REALMRUN_CAMPAIGN_REWARD_BOXES; k++)
            cg->reward.box[k] = get_u16le(buf + 2u * (size_t)k);
        cg->reward.present = 1;
    }
    free(buf);
}

/* Captures the carry-over roster from the still-live episode game. Called by
 * advance() BEFORE end_episode() frees the game (P2-CAMPAIGN-FLOW: the old
 * flow freed the game first, making any carry-over read impossible).
 * With an in-game winner >= 1 the WINNING side carries (the player keeps their
 * heroes, editor model S-M6-01a); without one (the force-win smoke path) every
 * active side carries. Which heroes the original selects is (?) - our own
 * documented semantics, never a guessed original rule. */
static int carry_key_for_gs(int gs, const int *gs_to_slot)
{
    if (gs_to_slot && gs >= 1 && gs < REALMRUN_GAME_MAX_SIDES &&
        gs_to_slot[gs] >= 0 && gs_to_slot[gs] < REALMRUN_SIDES_COUNT)
        return gs_to_slot[gs] == 0 ? REALMRUN_SIDES_COUNT : gs_to_slot[gs];
    return gs;
}

static void capture_carry_into_mapped(realmrun_campaign_carry *carry, const realmrun_game *g,
                                      const realmrun_campaign_reward *reward,
                                      const int *gs_to_slot)
{
    int winner = realmrun_game_winner(g);

    /* The banked REWARD boxes accumulate across advances (heroes/treasury are
     * per-episode snapshots); survive the reset below. */
    uint16_t bank[REALMRUN_CAMPAIGN_REWARD_BOXES];
    uint8_t bank_sides = carry->reward_sides; /* earners survive the reset */
    memcpy(bank, carry->reward_boxes, sizeof(bank));

    memset(carry, 0, sizeof(*carry));
    memcpy(carry->reward_boxes, bank, sizeof(bank));
    carry->reward_sides = bank_sides;
    for (size_t h = 0; h < g->hero_count && carry->hero_count < REALMRUN_CAMPAIGN_CARRY_HEROES; h++) {
        const realmrun_hero *src = &g->heroes[h];
        int side = g->hero_sides ? g->hero_sides[h] : 1;
        if (!src->name[0] || side < 1 || side >= g->side_count ||
            side >= REALMRUN_GAME_MAX_SIDES) continue;
        if (winner >= 1 ? (side != winner) : (!g->sides[side].active)) continue;

        realmrun_campaign_carry_hero *dst = &carry->heroes[carry->hero_count++];
        snprintf(dst->name, sizeof(dst->name), "%s", src->name);
        dst->side              = carry_key_for_gs(side, gs_to_slot);
        dst->xp                = src->xp;
        dst->level             = src->level;
        dst->ap                = src->ap;
        dst->ap_granted_level  = src->ap_granted_level;
        /* P2-CAMPAIGN-CARRY-EXT: tiers + spell book travel with the AP pool,
         * so spent AP always matches purchased abilities after a resume. */
        memcpy(dst->skill_learned, src->skill_learned, sizeof(dst->skill_learned));
        dst->learned_skill_count = (uint8_t)(src->learned_skill_count <= REALMRUN_HERO_LEVELS
                                             ? src->learned_skill_count : REALMRUN_HERO_LEVELS);
        dst->spell_count = (uint8_t)(src->spell_count <= REALMRUN_HERO_MAX_SPELLS
                                     ? src->spell_count : REALMRUN_HERO_MAX_SPELLS);
        for (int s = 0; s < REALMRUN_HERO_MAX_SPELLS; s++)
            snprintf(dst->spellbook[s], sizeof(dst->spellbook[s]), "%s", src->spellbook[s]);
        dst->items             = src->items; /* full satchel struct copy (incl. EffectSlots) */
    }

    for (int gs = 1; gs < g->side_count && gs < REALMRUN_GAME_MAX_SIDES; gs++) {
        int key = carry_key_for_gs(gs, gs_to_slot);
        if (winner >= 1 ? (gs == winner) : g->sides[gs].active)
            carry->treasury[key] = g->sides[gs].treasury;
    }

    /* P2-CAMPAIGN-REWARD-APPLY: record EXACTLY who earned the banked boxes
     * (the winner, or every active side on the force-win smoke path) - the
     * treasury/hero markers alone would drop the reward of a winner with no
     * gold and no carried hero. Bits accumulate across advances. */
    for (int gs = 1; gs < g->side_count && gs < REALMRUN_GAME_MAX_SIDES; gs++) {
        int key = carry_key_for_gs(gs, gs_to_slot);
        if (winner >= 1 ? (gs == winner) : g->sides[gs].active)
            carry->reward_sides |= (uint8_t)(1u << (key - 1));
    }

    /* Bank the episode's parsed REWARD boxes cumulatively (?) for a future
     * unit-bonus layer (see campaign_game.h sidecar note). */
    if (reward && reward->present) {
        for (int k = 0; k < REALMRUN_CAMPAIGN_REWARD_BOXES; k++) {
            unsigned v = (unsigned)carry->reward_boxes[k] + (unsigned)reward->box[k];
            carry->reward_boxes[k] = (uint16_t)(v > 0xFFFFu ? 0xFFFFu : v);
        }
    }
}

/* int8 saturating add: the per-kind bonus magnitudes are tiny editor values;
 * saturation only guards a pathological repeated-apply overflow. */
static int8_t sat8(int v)
{
    return v > 127 ? 127 : (v < -128 ? -128 : (int8_t)v);
}

/* Applies the carry-over roster onto a freshly built episode game: heroes in
 * the caller's pool match by NAME (the pool is caller-owned and stable across
 * episodes - the roster identity), restoring xp/level/AP/grant-watermark, the
 * learned skill tiers + spell book (P2-CAMPAIGN-CARRY-EXT; only onto .HER-bound
 * heroes so a classless pool hero never carries tiers it cannot have - its
 * captured tiers are all-zero anyway) and the item satchel. .ITM-bound satchel
 * items are re-bound through the destination game's itm_records catalog when
 * the carried index is in range, so artifacts keep authoritative EffectSlots
 * across an episode/campaign change (a stale catalog falls back to the carried
 * slots, which RRCP v3 round-trips); carried treasuries stack on top of
 * cfg->start_treasury. */
static void carry_apply_mapped(realmrun_game *g, const realmrun_campaign_carry *carry,
                               const int *gs_to_slot)
{
    for (size_t h = 0; g->heroes && h < g->hero_count; h++) {
        realmrun_hero *dst = &g->heroes[h];
        if (!dst->name[0]) continue;
        for (int c = 0; c < carry->hero_count; c++) {
            const realmrun_campaign_carry_hero *src = &carry->heroes[c];
            if (strcmp(dst->name, src->name) != 0) continue;
            /* Snapshot the pool hero: the carry is applied atomically and a
             * mismatched/hostile blob (tiers this hero's .HER cannot have, a
             * LEARN_SPELL tier without its spell) rolls the whole hero back
             * instead of leaving an invalid state behind. */
            realmrun_hero backup = *dst;
            dst->xp               = src->xp;
            dst->level            = src->level;
            dst->ap               = src->ap;
            dst->ap_granted_level = src->ap_granted_level;
            if (dst->has_class) {
                memcpy(dst->skill_learned, src->skill_learned,
                       sizeof(dst->skill_learned));
                dst->learned_skill_count = src->learned_skill_count;
                dst->spell_count = src->spell_count;
                for (int s = 0; s < REALMRUN_HERO_MAX_SPELLS; s++)
                    snprintf(dst->spellbook[s], sizeof(dst->spellbook[s]),
                             "%s", src->spellbook[s]);
            }
            dst->items = src->items;
            if (g->itm_records && g->itm_count > 0) {
                for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
                    realmrun_item *it = &dst->items.slots[s];
                    if (!it->occupied || !it->has_itm) continue;
                    if (it->itm_index >= 0 && (size_t)it->itm_index < g->itm_count)
                        (void)realmrun_item_rebind_itm(it,
                                                       &g->itm_records[it->itm_index]);
                }
            }
            if (!realmrun_hero_invariants_ok(dst)) *dst = backup;
            break;
        }
    }
    for (int gs = 1; gs < g->side_count && gs < REALMRUN_GAME_MAX_SIDES; gs++) {
        int key = carry_key_for_gs(gs, gs_to_slot);
        if (carry->treasury[key] != 0) {
            int64_t sum = (int64_t)g->sides[gs].treasury + (int64_t)carry->treasury[key];
            g->sides[gs].treasury = (int32_t)(sum > INT32_MAX ? INT32_MAX : (sum < INT32_MIN ? INT32_MIN : sum));
        }
    }

    /* P2-CAMPAIGN-REWARD-APPLY: the banked REWARD boxes land on the game's
     * per-side unit-bonus layer (game.h realmrun_side_unit_bonus).
     * S-M6-01a + P3-REWARD-MEASURE (2026-11-16, shipped-original evidence):
     * the Campaign Editor docs enumerate exactly five bonus kinds with the
     * magnitudes below VERIFIED (+1 strength, +1 hits, +1 view, +2 movement,
     * -1 turn production time) and state that a box VALUE counts how many
     * separate unit types can be rewarded with that bonus, granted to "the
     * human player" upon successfully completing the episode (not to every
     * earning side). Still (?) because the GUI measurement was blocked
     * (Wine prefix refused under the agent sandbox; the Frontier install
     * ships no separate editor exe; the Claw SSH route rejected all keys):
     * the box-INDEX -> kind order for all NINE u16 boxes (the shipped
     * DRAKDUM campaign populates boxes 5..8 too: REWARD0 = 2,1,2,0,0,1,1,0,0
     * / REWARD1 = 3,2,4,1,0,1,2,1,0 / REWARD2 = 4,1,2,3,5,2,2,2,1, values
     * 0..5, so boxes 5..8 encode kinds beyond the five documented ones) and
     * WHICH unit types a count selects (editor doc: the reward screen lets
     * the human pick; selection rule unmeasured). Provisional, never a
     * guessed original rule: boxes 0..4 map onto the five documented kinds,
     * only box PRESENCE is consumed (magnitude once - per-unit-type stacking
     * waits for the measurement), and the boxes apply to exactly the sides
     * this carry captured. Repeated carries stack, saturating at the int8
     * band. */
    int earned_key[REALMRUN_SIDES_COUNT + 1] = {0};
    if (carry->reward_sides) { /* v4: the capture-time earners are exact */
        for (int key = 1; key <= REALMRUN_SIDES_COUNT; key++)
            if (carry->reward_sides & (1u << (key - 1))) earned_key[key] = 1;
    } else { /* pre-v4 blob fallback: the heuristic markers */
        for (int c = 0; c < carry->hero_count; c++) {
            int sd = carry->heroes[c].side;
            if (sd >= 1 && sd <= REALMRUN_SIDES_COUNT) earned_key[sd] = 1;
        }
        for (int key = 1; key <= REALMRUN_SIDES_COUNT; key++)
            if (carry->treasury[key] != 0) earned_key[key] = 1;
    }
    for (int gs = 1; gs < g->side_count && gs < REALMRUN_GAME_MAX_SIDES; gs++) {
        int key = carry_key_for_gs(gs, gs_to_slot);
        if (!earned_key[key]) continue;
        realmrun_side_unit_bonus *b = &g->sides[gs].unit_bonus;
        if (carry->reward_boxes[0]) b->strength   = sat8(b->strength + 1);
        if (carry->reward_boxes[1]) b->hits       = sat8(b->hits + 1);
        if (carry->reward_boxes[2]) b->view       = sat8(b->view + 1);
        if (carry->reward_boxes[3]) b->move       = sat8(b->move + 2);
        if (carry->reward_boxes[4]) b->production = sat8(b->production - 1);
    }
}

void realmrun_campaign_carry_apply(realmrun_game *g, const realmrun_campaign_carry *carry)
{
    carry_apply_mapped(g, carry, NULL);
}

/* ======================================================================== */
/* Lifecycle                                                                */
/* ======================================================================== */

realmrun_err realmrun_campaign_game_init(realmrun_campaign_game *cg,
                                         const realmrun_campaign *campaign,
                                         const realmrun_vfs *vfs,
                                         const char *scenario_root)
{
    if (!cg || !campaign || !vfs) return REALMRUN_E_INVALID;
    memset(cg, 0, sizeof(*cg));

    const char *root = (scenario_root && scenario_root[0]) ? scenario_root : "SCENARIO";
    size_t rn = strlen(root);
    if (rn + 1 > sizeof(cg->scenario_root)) return REALMRUN_E_INVALID;
    memcpy(cg->scenario_root, root, rn + 1);

    cg->campaign = campaign;
    cg->vfs = vfs;
    realmrun_campaign_progress_init(&cg->progress, campaign);
    return REALMRUN_OK;
}

realmrun_err realmrun_campaign_game_start_episode(realmrun_campaign_game *cg,
                                                  const realmrun_game_config *cfg)
{
    if (!cg || !cfg || !cg->campaign || !cg->vfs) return REALMRUN_E_INVALID;
    if (cg->episode_active) return REALMRUN_E_INVALID;

    for (int gs = 0; gs < REALMRUN_GAME_MAX_SIDES; gs++)
        cg->gs_to_slot[gs] = -1;
    cg->have_slot_map = 0;

    int i = realmrun_campaign_current(&cg->progress);
    if (i < 0) return REALMRUN_E_OVERRUN; /* finished */

    const char *code = realmrun_campaign_scenario_code(cg->campaign, i);
    if (!code || !code[0]) return REALMRUN_E_INVALID;

    char dir[1024];
    realmrun_err e = resolve_scenario_dir(cg, code, dir, sizeof(dir));
    if (e != REALMRUN_OK) return e;

    realmrun_scenario *scn = NULL;
    e = realmrun_scenario_open(&scn, dir);
    if (e != REALMRUN_OK) return e;

    /* Per-episode sidecars live at the campaign-dir root (= the VFS root), so the
     * campaign-root prefix is empty (matches realmrun-campaign --list). */
    realmrun_campaign_sidecars_detect(cg->vfs, "", i, &cg->sidecars);
    load_episode_rules(cg, i);
    load_episode_reward(cg, i);

    const realmrun_sides *sides = realmrun_scenario_sides(scn);
    int act[REALMRUN_SIDES_COUNT];
    int act_count = 0;
    int last_ai_idx = -1;
    for (int s = 0; s < REALMRUN_SIDES_COUNT; s++) {
        int s_act = sides ? realmrun_sides_active(sides, s) : 0;
        int active = s_act;
        int is_human = 0;
        if (cg->campaign_rules.loaded) {
            char role = cg->campaign_rules.slots[s].role;
            active = ((!sides || s_act) &&
                      (role == 'H' || role == 'W' || role == 'L' || role == 'K')) ||
                     (role == '*' && s_act);
            is_human = role == 'H';
        }
        if (active) {
            if (!is_human) last_ai_idx = act_count;
            act[act_count++] = s;
        }
    }

    const int max_empires = REALMRUN_GAME_MAX_SIDES - 1;
    if (!cg->campaign_rules.loaded &&
        act_count <= max_empires && (act_count == 0 || act[0] != 0)) {
        e = realmrun_game_init(&cg->game, scn, cfg);
    } else {
        int slot_to_gs[REALMRUN_SIDES_COUNT];
        for (int s = 0; s < REALMRUN_SIDES_COUNT; s++)
            slot_to_gs[s] = -1;
        int gs = 1;
        for (int a = 0; a < act_count && gs <= max_empires; a++) {
            if (act_count > max_empires && a == last_ai_idx) continue;
            slot_to_gs[act[a]] = gs;
            cg->gs_to_slot[gs++] = act[a];
        }
        cg->have_slot_map = 1;
        e = realmrun_game_init_mapped(&cg->game, scn, cfg, slot_to_gs);
    }
    if (e != REALMRUN_OK) {
        realmrun_campaign_game_end_episode(cg);
        realmrun_scenario_close(scn);
        return e;
    }

    /* P2-CAMPAIGN-FLOW: re-apply the roster carried out of the previous
     * episode (heroes/items/boni) onto the freshly built game. */
    carry_apply_mapped(&cg->game, &cg->carry,
                       cg->have_slot_map ? cg->gs_to_slot : NULL);

    cg->scenario = scn;
    cg->episode_active = 1;
    return REALMRUN_OK;
}

realmrun_game *realmrun_campaign_game_current(realmrun_campaign_game *cg)
{
    if (!cg || !cg->episode_active) return NULL;
    return &cg->game;
}

int realmrun_campaign_game_episode_winner(const realmrun_campaign_game *cg)
{
    if (!cg || !cg->episode_active) return -1;
    return realmrun_game_winner(&cg->game);
}

void realmrun_campaign_game_end_episode(realmrun_campaign_game *cg)
{
    if (!cg) return;
    /* Free the game first (it borrows the scenario's map), then the scenario. */
    realmrun_game_free(&cg->game);
    if (cg->scenario) {
        realmrun_scenario_close(cg->scenario);
        cg->scenario = NULL;
    }
    cg->episode_active = 0;
    for (int gs = 0; gs < REALMRUN_GAME_MAX_SIDES; gs++)
        cg->gs_to_slot[gs] = -1;
    cg->have_slot_map = 0;
    cg->rules_present = 0;
    memset(&cg->sidecars, 0, sizeof(cg->sidecars));
    memset(&cg->rules, 0, sizeof(cg->rules));
    memset(&cg->campaign_rules, 0, sizeof(cg->campaign_rules));
    memset(&cg->reward, 0, sizeof(cg->reward));
}

realmrun_err realmrun_campaign_game_advance(realmrun_campaign_game *cg)
{
    if (!cg) return REALMRUN_E_INVALID;
    /* P2-CAMPAIGN-FLOW: capture the carry-over roster from the still-live
     * game BEFORE end_episode frees it (heroes/items/treasury/reward boxes). */
    if (cg->episode_active)
        capture_carry_into_mapped(&cg->carry, &cg->game, &cg->reward,
                                  cg->have_slot_map ? cg->gs_to_slot : NULL);
    realmrun_campaign_game_end_episode(cg);
    return realmrun_campaign_advance(&cg->progress);
}

realmrun_err realmrun_campaign_game_win_advance(realmrun_campaign_game *cg,
                                                const realmrun_game *won)
{
    if (!cg || !won) return REALMRUN_E_INVALID;
    if (cg->episode_active) return REALMRUN_E_INVALID; /* internal episode: use advance() */
    int i = realmrun_campaign_current(&cg->progress);
    if (i < 0) return REALMRUN_E_OVERRUN;

    /* The GUI flow runs its game inside a frontend session, so no internal
     * episode is loaded here; detect + bank the finished episode's REWARD
     * boxes, capture the carry from the external won game, then advance. */
    realmrun_campaign_sidecars_detect(cg->vfs, "", i, &cg->sidecars);
    load_episode_reward(cg, i);
    capture_carry_into_mapped(&cg->carry, won, &cg->reward, NULL);
    return realmrun_campaign_advance(&cg->progress);
}

int realmrun_campaign_game_finished(const realmrun_campaign_game *cg)
{
    return cg ? realmrun_campaign_finished(&cg->progress) : 0;
}

void realmrun_campaign_game_free(realmrun_campaign_game *cg)
{
    if (!cg) return;
    realmrun_campaign_game_end_episode(cg);
    cg->campaign = NULL;
    cg->vfs = NULL;
}

/* ======================================================================== */
/* Progress blob (RRCP v1) - our own versioned format, NOT the SAV          */
/* ======================================================================== */

static const uint8_t RRCP_MAGIC[4] = {'R', 'R', 'C', 'P'};

/* v1 fixed prefix: magic(4) + version u16(2) + code slot(9) + count u16(2) +
 * current u16(2). v2 appends the variable-length carry-over roster; v3 extends
 * the per-hero records with skill tiers / spell book and the per-item
 * EffectSlots. */
#define RRCP_BLOB_SIZE (4 + 2 + REALMRUN_CAMPAIGN_CODE + 2 + 2)

/* One fixed-size EffectSlot: effect_code u16 + param1 u16 + param2 u16 +
 * ref_code len u8 + bytes. */
#define RRCP_SLOT_SIZE (2 + 2 + 2 + 1 + REALMRUN_EFFECT_REF_LEN)

/* Worst-case v3 tail: hero_count u16; per hero: side u8 + name len u8 + bytes +
 * xp i64 + level i32 + ap i32 + ap_granted_level i32 + skill_learned[10] +
 * learned_skill_count u8 + spell_count u8 + per spell (len u8 + bytes) +
 * item count u8 + per occupied item: name len u8 + bytes + id len u8 + bytes +
 * value u16 + combat_bonus i64 + has_itm u8 + itm_index i32 + effect_count u8 +
 * both EffectSlots (fixed x2); then treasury i32 x9 and the banked reward
 * boxes u16 x9. */
#define RRCP_CARRY_ITEM_MAX \
    (1 + REALMRUN_ITEM_NAME + 1 + 1 + REALMRUN_ITEM_ID + 1 + 2 + 8 + 1 + 4 + \
     1 + REALMRUN_ITM_EFFECT_SLOTS * RRCP_SLOT_SIZE)
#define RRCP_CARRY_SPELL_MAX (1 + REALMRUN_EFFECT_REF_LEN)
#define RRCP_CARRY_HERO_MAX \
    (1 + 1 + REALMRUN_HERO_NAME + 8 + 4 + 4 + 4 + REALMRUN_HERO_LEVELS + 1 + 1 + \
     REALMRUN_HERO_MAX_SPELLS * RRCP_CARRY_SPELL_MAX + \
     1 + REALMRUN_ITEM_SLOTS * RRCP_CARRY_ITEM_MAX)
#define RRCP_V2_MAX \
    (RRCP_BLOB_SIZE + 2 + REALMRUN_CAMPAIGN_CARRY_HEROES * RRCP_CARRY_HERO_MAX + \
     (REALMRUN_SIDES_COUNT + 1) * 4 + REALMRUN_CAMPAIGN_REWARD_BOXES * 2 + \
     1) /* v4: the carry reward_sides bitmask */

size_t realmrun_campaign_game_progress_size(void)
{
    return RRCP_V2_MAX;
}

size_t realmrun_campaign_game_progress_len(const realmrun_campaign_game *cg)
{
    if (!cg) return RRCP_BLOB_SIZE;
    size_t n = RRCP_BLOB_SIZE + 2;
    for (int h = 0; h < cg->carry.hero_count; h++) {
        const realmrun_campaign_carry_hero *ch = &cg->carry.heroes[h];
        n += 1 + 1 + strnlen(ch->name, REALMRUN_HERO_NAME) + 8 + 4 + 4 + 4;
        n += REALMRUN_HERO_LEVELS + 1 + 1; /* skill_learned + both counts */
        for (int s = 0; s < ch->spell_count && s < REALMRUN_HERO_MAX_SPELLS; s++)
            n += 1 + strnlen(ch->spellbook[s], REALMRUN_EFFECT_REF_LEN);
        n += 1;
        for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
            const realmrun_item *it = &ch->items.slots[s];
            if (!it->occupied) continue;
            n += 1 + strnlen(it->name, REALMRUN_ITEM_NAME)
               + 1 + strnlen(it->id, REALMRUN_ITEM_ID)
               + 2 + 8 + 1 + 4;
            n += 1; /* effect_count */
            for (int e = 0; e < REALMRUN_ITM_EFFECT_SLOTS; e++)
                n += 2 + 2 + 2 + 1 +
                     strnlen(it->effects[e].ref_code, REALMRUN_EFFECT_REF_LEN);
        }
    }
    n += (REALMRUN_SIDES_COUNT + 1) * 4 + REALMRUN_CAMPAIGN_REWARD_BOXES * 2;
    n += 1; /* v4: the carry reward_sides bitmask */
    return n;
}

/* Bounds-checked append cursor for the v2 tail (never writes past end). */
typedef struct {
    uint8_t *p;
    uint8_t *end;
    int      overflow;
} rrcp_writer;

static void rw_u8(rrcp_writer *w, uint8_t v)
{
    if (w->p < w->end) *w->p++ = v; else w->overflow = 1;
}

static void rw_u16(rrcp_writer *w, uint16_t v)
{
    if (w->end - w->p >= 2) { put_u16le(w->p, v); w->p += 2; }
    else w->overflow = 1;
}

static void rw_u32(rrcp_writer *w, uint32_t v)
{
    if (w->end - w->p >= 4) { put_u32le(w->p, v); w->p += 4; }
    else w->overflow = 1;
}

static void rw_u64(rrcp_writer *w, uint64_t v)
{
    if (w->end - w->p >= 8) { put_u64le(w->p, v); w->p += 8; }
    else w->overflow = 1;
}

static void rw_str(rrcp_writer *w, const char *s, size_t cap)
{
    size_t n = strlen(s);
    if (n > cap) n = cap;
    rw_u8(w, (uint8_t)n);
    if ((size_t)(w->end - w->p) < n) { w->overflow = 1; return; }
    memcpy(w->p, s, n);
    w->p += n;
}

static void rw_mem(rrcp_writer *w, const void *src, size_t n)
{
    if ((size_t)(w->end - w->p) < n) { w->overflow = 1; return; }
    memcpy(w->p, src, n);
    w->p += n;
}

/* One fixed-size EffectSlot: code/param1/param2 u16 + ref_code len u8 + bytes. */
static void rw_slot(rrcp_writer *w, const realmrun_effect_slot *slot)
{
    rw_u16(w, slot->effect_code);
    rw_u16(w, slot->param1);
    rw_u16(w, slot->param2);
    rw_str(w, slot->ref_code, REALMRUN_EFFECT_REF_LEN);
}

realmrun_err realmrun_campaign_game_progress_save(const realmrun_campaign_game *cg,
                                                  uint8_t *buf, size_t cap,
                                                  size_t *out_len)
{
    if (!cg || !buf) return REALMRUN_E_INVALID;
    if (cap < RRCP_BLOB_SIZE) return REALMRUN_E_OVERRUN;

    uint8_t *p = buf;
    memcpy(p, RRCP_MAGIC, 4);
    p += 4;
    put_u16le(p, REALMRUN_CAMPAIGN_GAME_SAVE_VERSION);
    p += 2;

    /* Campaign code, NUL-padded into a 9-byte slot (NUL-stopped on load, so a
     * full-width 9-char code without a terminator round-trips too). */
    memset(p, 0, REALMRUN_CAMPAIGN_CODE);
    const char *code = cg->campaign ? cg->campaign->code : "";
    size_t cn = strlen(code);
    if (cn > REALMRUN_CAMPAIGN_CODE) cn = REALMRUN_CAMPAIGN_CODE;
    memcpy(p, code, cn);
    p += REALMRUN_CAMPAIGN_CODE;

    put_u16le(p, cg->progress.count);
    p += 2;
    put_u16le(p, cg->progress.current);
    p += 2;

    /* v2/v3 tail: the carry-over roster travels with the progress. */
    rrcp_writer w = { p, buf + cap, 0 };
    rw_u16(&w, (uint16_t)cg->carry.hero_count);
    for (int h = 0; h < cg->carry.hero_count; h++) {
        const realmrun_campaign_carry_hero *ch = &cg->carry.heroes[h];
        rw_u8(&w, (uint8_t)ch->side);
        rw_str(&w, ch->name, REALMRUN_HERO_NAME);
        rw_u64(&w, (uint64_t)(int64_t)ch->xp);
        rw_u32(&w, (uint32_t)ch->level);
        rw_u32(&w, (uint32_t)ch->ap);
        rw_u32(&w, (uint32_t)ch->ap_granted_level);
        /* v3: learned tiers + spell book (kept consistent with the AP pool). */
        rw_mem(&w, ch->skill_learned, REALMRUN_HERO_LEVELS);
        rw_u8(&w, ch->learned_skill_count);
        rw_u8(&w, ch->spell_count);
        for (int s = 0; s < ch->spell_count && s < REALMRUN_HERO_MAX_SPELLS; s++)
            rw_str(&w, ch->spellbook[s], REALMRUN_EFFECT_REF_LEN);
        rw_u8(&w, (uint8_t)ch->items.count);
        for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
            const realmrun_item *it = &ch->items.slots[s];
            if (!it->occupied) continue;
            rw_str(&w, it->name, REALMRUN_ITEM_NAME);
            rw_str(&w, it->id, REALMRUN_ITEM_ID);
            rw_u16(&w, it->value);
            rw_u64(&w, (uint64_t)(int64_t)it->combat_bonus);
            rw_u8(&w, (uint8_t)it->has_itm);
            rw_u32(&w, (uint32_t)it->itm_index);
            /* v3: both EffectSlots so artifacts keep their effects across a
             * resume even when no .ITM catalog rebind is available. */
            rw_u8(&w, (uint8_t)it->effect_count);
            for (int e = 0; e < REALMRUN_ITM_EFFECT_SLOTS; e++)
                rw_slot(&w, &it->effects[e]);
        }
    }
    for (int s = 0; s <= REALMRUN_SIDES_COUNT; s++)
        rw_u32(&w, (uint32_t)cg->carry.treasury[s]);
    for (int k = 0; k < REALMRUN_CAMPAIGN_REWARD_BOXES; k++)
        rw_u16(&w, cg->carry.reward_boxes[k]);
    rw_u8(&w, cg->carry.reward_sides); /* v4: exact earning sides */

    if (w.overflow) return REALMRUN_E_OVERRUN;
    if (out_len) *out_len = (size_t)(w.p - buf);
    return REALMRUN_OK;
}

realmrun_err realmrun_campaign_game_progress_load(realmrun_campaign_game *cg,
                                                  const uint8_t *buf, size_t len)
{
    if (!cg || !buf) return REALMRUN_E_INVALID;
    if (len < RRCP_BLOB_SIZE) return REALMRUN_E_TRUNCATED;
    if (memcmp(buf, RRCP_MAGIC, 4) != 0) return REALMRUN_E_INVALID;

    const uint8_t *p = buf + 4;
    const uint8_t *end = buf + len;
    uint16_t version = get_u16le(p);
    p += 2;
    if (version > REALMRUN_CAMPAIGN_GAME_SAVE_VERSION) return REALMRUN_E_UNSUPPORTED;

    char code[REALMRUN_CAMPAIGN_CODE + 1];
    size_t k = 0;
    while (k < REALMRUN_CAMPAIGN_CODE && p[k] != 0) k++;
    memcpy(code, p, k);
    code[k] = '\0';
    p += REALMRUN_CAMPAIGN_CODE;

    uint16_t count = get_u16le(p);
    p += 2;
    uint16_t current = get_u16le(p);
    p += 2;

    if (count < 1 || count > REALMRUN_CAMPAIGN_SLOTS) return REALMRUN_E_INVALID;
    if (current > count) return REALMRUN_E_INVALID; /* current == count is "finished" */

    /* Identity: a blob must match the campaign it is being restored onto. */
    if (cg->campaign) {
        if (count != cg->campaign->episode_count) return REALMRUN_E_INVALID;
        if (strcmp(code, cg->campaign->code) != 0) return REALMRUN_E_INVALID;
    }

    realmrun_campaign_carry carry;
    memset(&carry, 0, sizeof(carry));

    if (version >= 2) {
        /* v2/v3 carry tail; every read is bounds-checked (truncation is an
         * error, never a partially-restored roster). v2 blobs restore a
         * skill-less / effect-less carry (the pre-v3 semantics). */
        int v3 = (version >= 3);
        if (end - p < 2) return REALMRUN_E_TRUNCATED;
        unsigned hc = get_u16le(p); p += 2;
        if (hc > REALMRUN_CAMPAIGN_CARRY_HEROES) return REALMRUN_E_INVALID;
        carry.hero_count = (int)hc;
        for (unsigned h = 0; h < hc; h++) {
            realmrun_campaign_carry_hero *ch = &carry.heroes[h];
            if (end - p < 1) return REALMRUN_E_TRUNCATED;
            ch->side = *p++;
            if (ch->side < 1 || ch->side > REALMRUN_SIDES_COUNT) return REALMRUN_E_INVALID;
            if (end - p < 1) return REALMRUN_E_TRUNCATED;
            unsigned nl = *p++;
            if (nl > REALMRUN_HERO_NAME || (size_t)(end - p) < nl) return REALMRUN_E_TRUNCATED;
            memcpy(ch->name, p, nl); p += nl; /* NUL-terminated by the memset */
            if (end - p < 8 + 4 + 4 + 4) return REALMRUN_E_TRUNCATED;
            ch->xp               = (long)(int64_t)get_u64le(p); p += 8;
            ch->level            = (int)get_u32le(p);           p += 4;
            ch->ap               = (int)get_u32le(p);           p += 4;
            ch->ap_granted_level = (int)get_u32le(p);           p += 4;
            if (ch->xp < 0 || ch->level < 1 || ch->level > REALMRUN_HERO_MAX_LEVEL ||
                ch->ap < 0 || ch->ap_granted_level < 1 ||
                ch->ap_granted_level > REALMRUN_HERO_MAX_LEVEL)
                return REALMRUN_E_INVALID;
            if (v3) {
                /* Learned tiers + spell book, validated like the live hero
                 * invariants (flags 0/1, count == flag sum, 8.3 stems,
                 * case-insensitively unique, empty tail slots). */
                if (end - p < REALMRUN_HERO_LEVELS + 2) return REALMRUN_E_TRUNCATED;
                memcpy(ch->skill_learned, p, REALMRUN_HERO_LEVELS);
                p += REALMRUN_HERO_LEVELS;
                ch->learned_skill_count = *p++;
                ch->spell_count = *p++;
                unsigned flags = 0;
                for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
                    if (ch->skill_learned[i] > 1) return REALMRUN_E_INVALID;
                    flags += ch->skill_learned[i];
                }
                if (ch->learned_skill_count > REALMRUN_HERO_LEVELS ||
                    flags != ch->learned_skill_count)
                    return REALMRUN_E_INVALID;
                if (ch->spell_count > REALMRUN_HERO_MAX_SPELLS) return REALMRUN_E_INVALID;
                for (unsigned s = 0; s < ch->spell_count; s++) {
                    if (end - p < 1) return REALMRUN_E_TRUNCATED;
                    unsigned sl = *p++;
                    if (sl < 1 || sl > REALMRUN_EFFECT_REF_LEN ||
                        (size_t)(end - p) < sl)
                        return REALMRUN_E_TRUNCATED;
                    memcpy(ch->spellbook[s], p, sl); p += sl; /* memset NUL-stops */
                    /* realmrun_spell_stem_equals skips leading blanks, so a
                     * stem starting with space/tab needs its own rejection
                     * (mirrors the live hero validator, hero.c spellbook). */
                    if (ch->spellbook[s][0] == ' ' || ch->spellbook[s][0] == '\t' ||
                        !realmrun_spell_stem_equals(ch->spellbook[s], ch->spellbook[s]))
                        return REALMRUN_E_INVALID;
                    for (unsigned prev = 0; prev < s; prev++)
                        if (realmrun_spell_stem_equals(ch->spellbook[prev], ch->spellbook[s]))
                            return REALMRUN_E_INVALID;
                }
            }
            if (end - p < 1) return REALMRUN_E_TRUNCATED;
            unsigned ic = *p++;
            if (ic > REALMRUN_ITEM_SLOTS) return REALMRUN_E_INVALID;
            int written = 0;
            for (int s = 0; s < REALMRUN_ITEM_SLOTS; s++) {
                realmrun_item *it = &ch->items.slots[s];
                if ((unsigned)written >= ic) break;
                if (end - p < 1) return REALMRUN_E_TRUNCATED;
                unsigned nn = *p++;
                if (nn > REALMRUN_ITEM_NAME || (size_t)(end - p) < nn) return REALMRUN_E_TRUNCATED;
                memcpy(it->name, p, nn); p += nn;
                if (end - p < 1) return REALMRUN_E_TRUNCATED;
                unsigned ni = *p++;
                if (ni > REALMRUN_ITEM_ID || (size_t)(end - p) < ni) return REALMRUN_E_TRUNCATED;
                memcpy(it->id, p, ni); p += ni;
                if (end - p < 2 + 8 + 1 + 4) return REALMRUN_E_TRUNCATED;
                it->value        = get_u16le(p);                     p += 2;
                it->combat_bonus = (long)(int64_t)get_u64le(p);      p += 8;
                it->has_itm      = *p++;
                it->itm_index    = (int)get_u32le(p);                p += 4;
                it->occupied     = 1;
                if (v3) {
                    /* Both fixed-size EffectSlots + the active count, checked
                     * through the shared item invariants (no code > MAX, no
                     * LEARN_SPELL on a .ITM, count == active slots). */
                    if (end - p < 1) return REALMRUN_E_TRUNCATED;
                    unsigned ec = *p++;
                    if (ec > REALMRUN_ITM_EFFECT_SLOTS) return REALMRUN_E_INVALID;
                    for (int e = 0; e < REALMRUN_ITM_EFFECT_SLOTS; e++) {
                        if (end - p < 2 + 2 + 2 + 1) return REALMRUN_E_TRUNCATED;
                        it->effects[e].effect_code = get_u16le(p); p += 2;
                        it->effects[e].param1      = get_u16le(p); p += 2;
                        it->effects[e].param2      = get_u16le(p); p += 2;
                        unsigned rl = *p++;
                        if (rl > REALMRUN_EFFECT_REF_LEN || (size_t)(end - p) < rl)
                            return REALMRUN_E_TRUNCATED;
                        memcpy(it->effects[e].ref_code, p, rl); p += rl;
                    }
                    it->effect_count = (size_t)ec;
                    if (!realmrun_item_invariants_ok(it)) return REALMRUN_E_INVALID;
                }
                written++;
            }
            if ((unsigned)written != ic) return REALMRUN_E_INVALID;
            ch->items.count = (int)ic;
        }
        if (end - p < (REALMRUN_SIDES_COUNT + 1) * 4 + REALMRUN_CAMPAIGN_REWARD_BOXES * 2)
            return REALMRUN_E_TRUNCATED;
        for (int s = 0; s <= REALMRUN_SIDES_COUNT; s++) {
            carry.treasury[s] = (int32_t)get_u32le(p); p += 4;
        }
        for (int b = 0; b < REALMRUN_CAMPAIGN_REWARD_BOXES; b++) {
            carry.reward_boxes[b] = get_u16le(p); p += 2;
        }
        /* v4: the exact earning sides; a pre-v4 blob leaves reward_sides 0
         * and carry_apply falls back to its heuristic markers. */
        if (version >= 4) {
            if (end - p < 1) return REALMRUN_E_TRUNCATED;
            carry.reward_sides = *p++;
        }
    }

    cg->progress.count = count;
    cg->progress.current = current;
    cg->carry = carry;
    return REALMRUN_OK;
}
