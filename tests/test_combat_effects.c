/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/codepatch.h"
#include "../src/core/combat.h"
#include "../src/core/combat_effects.h"
#include "../src/core/game.h"
#include "../src/core/movement.h"
#include "../src/core/rng.h"
#include "../src/core/rules.h"
#include "../src/core/scenario.h"
#include "../src/core/spell.h" /* REALMRUN_EFFECT_* (48/49/50 raw: no enum name yet) */
#include "../src/core/session.h"

/* A rules model carrying just the two F-04 chance keys (the resolver reads only
 * these integers; everything else stays the neutral placeholder zero). */
static realmrun_rules mk_rules(int lightning_pct, int acid_pct)
{
    realmrun_rules r;
    memset(&r, 0, sizeof(r));
    r.combat.baselightningchance.shape = REALMRUN_RULE_SHAPE_INTEGER;
    r.combat.baselightningchance.status = REALMRUN_RULE_OK;
    r.combat.baselightningchance.v.integer = lightning_pct;
    r.combat.baseacidchance.shape = REALMRUN_RULE_SHAPE_INTEGER;
    r.combat.baseacidchance.status = REALMRUN_RULE_OK;
    r.combat.baseacidchance.v.integer = acid_pct;
    return r;
}

/* Set one integer-percent chance key on a rules model (P2-COMBAT-ABILITIES). */
static void set_chance(realmrun_rule *r, int pct)
{
    r->shape = REALMRUN_RULE_SHAPE_INTEGER;
    r->status = REALMRUN_RULE_OK;
    r->v.integer = pct;
}

static realmrun_combat_unit mk_unit(const char *name, const char *tok1, const char *tok2)
{
    realmrun_combat_unit u = realmrun_combat_unit_make(name, 5, 20, 0);
    if (tok1) realmrun_combat_unit_add_token(&u, tok1);
    if (tok2) realmrun_combat_unit_add_token(&u, tok2);
    return u;
}

/* Resolve one exchange on a fresh seed; returns OK result by reference. */
static realmrun_combat_effect_result resolve(const realmrun_combat_unit *s,
                                             const realmrun_combat_unit *t,
                                             const realmrun_rules *rules,
                                             const realmrun_codepatch *cp, uint64_t seed)
{
    realmrun_rng rng;
    realmrun_rng_seed(&rng, seed);
    realmrun_combat_effect_result res;
    realmrun_err e = realmrun_combat_effects_resolve(s, t, rules, cp, &rng, NULL, 0, &res);
    CHECK(e == REALMRUN_OK);
    return res;
}

typedef struct {
    realmrun_combat_unit units[2];
} fx_lookup_ctx;

static void fx_combat_lookup(uint8_t kind, const realmrun_codepatch *cfg,
                             realmrun_combat_unit *out, void *user)
{
    (void)cfg;
    const fx_lookup_ctx *ctx = (const fx_lookup_ctx *)user;
    *out = ctx->units[kind & 1u];
}

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void write_file(const char *dir, const char *name, const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_fx_scn(char *dir_out)
{
    char tmpl[] = "/tmp/realmrun-cpfx-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    const unsigned W = 8, H = 8, stride = 8;
    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, W);
    put_u16le(mapbuf, 2, H);
    put_u16le(mapbuf, 4, stride);
    put_u16le(mapbuf, 6, 3);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    write_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + 2 * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, 2);
    for (int i = 0; i < 2; i++) {
        uint8_t *r = city + 2 + (size_t)i * REALMRUN_CITY_STRIDE;
        memcpy(r, i == 0 ? "One" : "Two", 3);
        put_u16le(r, REALMRUN_CITY_X, (uint16_t)(i == 0 ? 1 : 6));
        put_u16le(r, REALMRUN_CITY_Y, (uint16_t)(i == 0 ? 1 : 6));
        r[REALMRUN_CITY_OFF_DEFENCE] = 100;
        r[REALMRUN_CITY_OFF_LEVEL]   = 2;
        r[REALMRUN_CITY_OFF_INCOME]  = 10;
        r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)(i + 1);
        memcpy(r + REALMRUN_CITY_OFF_PROD, "unit", 4);
    }
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1;
    sides[2 * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fx_scn(realmrun_scenario *scn, const char *dir)
{
    realmrun_scenario_close(scn);
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

int main(void)
{
    realmrun_codepatch on, master_off, group_off;
    realmrun_codepatch_defaults(&on);        /* master on, F-04 group on */
    realmrun_codepatch_defaults(&master_off);
    master_off.master = 0;                   /* advanced off-switch */
    realmrun_codepatch_defaults(&group_off);
    group_off.group[REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS] = 0;

    /* ---- P3-EFFECT-TOKEN-ATTACH / P3-EFFECT-CODE-CENSUS: code -> token ----- */
    {
        int group = -1;
        /* Evil Eye slot order: 26/27/40/33 = poison/disease/paralysis/curse,
         * all bearer-only (edtext ships no group variants for them). */
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_ENEMY_CURSE, &group),
                     REALMRUN_COMBAT_EFFECT_POISON) == 0);
        CHECK(group == 0);
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_ENEMY_MOVE_PENALTY, &group),
                     REALMRUN_COMBAT_EFFECT_DISEASE) == 0);
        CHECK(group == 0);
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_ENEMY_SLOW, &group),
                     REALMRUN_COMBAT_EFFECT_PARALYZE) == 0);
        CHECK(group == 0);
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_ENEMY_DISEASE, &group),
                     REALMRUN_COMBAT_EFFECT_CURSE) == 0);
        CHECK(group == 0);
        /* 28 = assassin (Thief .HER [28/7], Wrath of Kali), bearer-only. */
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_GROUP_DICE, &group),
                     REALMRUN_COMBAT_EFFECT_ASSASSIN) == 0);
        CHECK(group == 0);
        /* census-corrected group rows: 42 acid (was disease), 43 lightnin,
         * 52 warding (Song of Life / Fortifying Ward / Warding Helm). */
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_GROUP_DISEASE_ATTACK, &group),
                     REALMRUN_COMBAT_EFFECT_ACID) == 0);
        CHECK(group == 1);
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK, &group),
                     REALMRUN_COMBAT_EFFECT_LIGHTNING) == 0);
        CHECK(group == 1);
        CHECK(strcmp(realmrun_combat_effect_token_for_code(
                         REALMRUN_EFFECT_GROUP_WALLS, &group),
                     REALMRUN_COMBAT_EFFECT_WARDING) == 0);
        CHECK(group == 1);
        /* slayer family / unmeasured / non-effect codes: no token, group
         * zeroed — 44..51 are race-crit slayers (47 Humanslayer per Reaper,
         * critstrk, Vampire/Barbarian .HER), NOT status-effect codes. */
        const uint16_t unmapped[] = {
            REALMRUN_EFFECT_NONE, 38, 39, 44, 45, 46,
            REALMRUN_EFFECT_PERSONAL_CRIT, 48, 49, 50,
            REALMRUN_EFFECT_GROUP_PROT, REALMRUN_EFFECT_PERSONAL_FLIGHT,
            REALMRUN_EFFECT_GROUP_FLIGHT /* fly is NOT an effect-token code */
        };
        for (size_t i = 0; i < sizeof(unmapped) / sizeof(unmapped[0]); i++) {
            group = -1;
            CHECK(realmrun_combat_effect_token_for_code(unmapped[i], &group) ==
                  NULL);
            CHECK(group == 0);
        }
        CHECK(realmrun_combat_effect_token_for_code(42, NULL) != NULL);
    }

    /* ---- the F-04 gate: on only when master AND group on; NULL == vanilla --- */
    {
        CHECK(realmrun_combat_effects_fix_on(&on) == 1);
        CHECK(realmrun_combat_effects_fix_on(&master_off) == 0);
        CHECK(realmrun_combat_effects_fix_on(&group_off) == 0);
        CHECK(realmrun_combat_effects_fix_on(NULL) == 0);
    }

    /* ---- default pipeline: three callbacks --------------------------------- */
    {
        realmrun_combat_effect_mod mods[4];
        size_t n = realmrun_combat_effects_default_mods(mods, 4);
        CHECK(n == 3);
        CHECK(strcmp(mods[0].name, "acid-lightning") == 0);
        CHECK(strcmp(mods[1].name, "status-effects") == 0);
        CHECK(strcmp(mods[2].name, "assassination") == 0);
        CHECK(mods[0].fn != NULL && mods[1].fn != NULL && mods[2].fn != NULL);
        CHECK(realmrun_combat_effects_default_mods(NULL, 4) == 0);
        CHECK(realmrun_combat_effects_default_mods(mods, 0) == 0);
        /* Partial caps return what fits. */
        CHECK(realmrun_combat_effects_default_mods(mods, 2) == 2);
        CHECK(realmrun_combat_effects_default_mods(mods, 1) == 1);
    }

    /* ---- P2-COMBAT-ABILITIES: the four status effects roll & flag ---------- */
    {
        realmrun_combat_unit s = mk_unit("Hex", REALMRUN_COMBAT_EFFECT_POISON,
                                         REALMRUN_COMBAT_EFFECT_DISEASE);
        realmrun_combat_unit_add_token(&s, REALMRUN_COMBAT_EFFECT_PARALYZE);
        realmrun_combat_unit_add_token(&s, REALMRUN_COMBAT_EFFECT_CURSE);
        realmrun_combat_unit t = mk_unit("Foe", NULL, NULL);

        realmrun_rules full = mk_rules(0, 0);
        set_chance(&full.combat.basepoisonchance, 100);
        set_chance(&full.combat.basediseasechance, 100);
        set_chance(&full.combat.baseparalyzationchance, 100);
        set_chance(&full.combat.basecursechance, 100);

        realmrun_combat_effect_result f = resolve(&s, &t, &full, &on, 11);
        CHECK(f.poison_landed == 1);
        CHECK(f.disease_landed == 1);
        CHECK(f.disease_hits == 1); /* measured: Hits by 1 (S-P3-COMBAT-MEASURE-GUI) */
        CHECK(f.paralysis_landed == 1);
        CHECK(f.curse_landed == 1);
        /* Status effects deal NO direct hits (the resolver applies the flags). */
        CHECK(f.target_hits == 0 && f.striker_hits == 0);

        /* Zero chances (and NULL rules) land nothing. */
        realmrun_rules zero = mk_rules(0, 0);
        for (uint64_t seed = 0; seed < 20; seed++) {
            realmrun_combat_effect_result z = resolve(&s, &t, &zero, &on, seed);
            realmrun_combat_effect_result nz = resolve(&s, &t, NULL, &on, seed);
            CHECK(z.poison_landed == 0 && z.disease_landed == 0 &&
                  z.paralysis_landed == 0 && z.curse_landed == 0);
            CHECK(nz.poison_landed == 0 && nz.disease_landed == 0 &&
                  nz.paralysis_landed == 0 && nz.curse_landed == 0);
        }

        /* Determinism at mid chances, and every path exercised. */
        realmrun_rules mid = mk_rules(0, 0);
        set_chance(&mid.combat.basepoisonchance, 50);
        set_chance(&mid.combat.basediseasechance, 50);
        set_chance(&mid.combat.baseparalyzationchance, 50);
        set_chance(&mid.combat.basecursechance, 50);
        int any_p = 0, any_d = 0, any_pa = 0, any_c = 0;
        for (uint64_t seed = 0; seed < 64; seed++) {
            realmrun_combat_effect_result a = resolve(&s, &t, &mid, &on, seed);
            realmrun_combat_effect_result b = resolve(&s, &t, &mid, &on, seed);
            CHECK(memcmp(&a, &b, sizeof(a)) == 0);
            any_p |= a.poison_landed;
            any_d |= a.disease_landed;
            any_pa |= a.paralysis_landed;
            any_c |= a.curse_landed;
        }
        CHECK(any_p && any_d && any_pa && any_c);
    }

    /* ---- P2-COMBAT-ABILITIES: assassination kills ANY army (measured) ------ */
    {
        realmrun_combat_unit s = mk_unit("Shade", REALMRUN_COMBAT_EFFECT_ASSASSIN,
                                         NULL);
        realmrun_combat_unit hero = realmrun_combat_unit_make("Lord", 9, 40, 1);
        realmrun_combat_unit grunt = realmrun_combat_unit_make("Grunt", 9, 40, 0);

        realmrun_rules full = mk_rules(0, 0);
        set_chance(&full.combat.baseassassinationchance, 100);

        /* Hero target: instant kill (target_hits covers all remaining hits). */
        realmrun_combat_effect_result f = resolve(&s, &hero, &full, &on, 5);
        CHECK(f.assassinated == 1);
        CHECK(f.target_hits == hero.hits_left);

        /* Non-hero target: killed too — measured (S-P3-COMBAT-MEASURE-GUI,
         * edtext.tex): "killing an army outright in combat. This is a good
         * way for weak units to kill Dragons." */
        realmrun_combat_effect_result g = resolve(&s, &grunt, &full, &on, 5);
        CHECK(g.assassinated == 1);
        CHECK(g.target_hits == grunt.hits_left);

        /* Zero chance / NULL rules / no token: nothing. */
        realmrun_rules zero = mk_rules(0, 0);
        realmrun_combat_effect_result z = resolve(&s, &hero, &zero, &on, 5);
        realmrun_combat_effect_result nz = resolve(&s, &hero, NULL, &on, 5);
        realmrun_combat_effect_result nt = resolve(&grunt, &hero, &full, &on, 5);
        CHECK(z.assassinated == 0 && nz.assassinated == 0 && nt.assassinated == 0);
    }

    /* ---- P3-COMBAT-STRATEGIC-EFFECTS: Warding 1:1 vs Assassination -------- */
    {
        realmrun_combat_unit s1 = mk_unit("Shade", REALMRUN_COMBAT_EFFECT_ASSASSIN,
                                          NULL);
        realmrun_combat_unit s2 = mk_unit("Master",
                                          REALMRUN_COMBAT_EFFECT_ASSASSIN,
                                          REALMRUN_COMBAT_EFFECT_ASSASSIN);
        realmrun_combat_unit ward1 = mk_unit("Adept",
                                             REALMRUN_COMBAT_EFFECT_WARDING, NULL);
        realmrun_combat_unit ward2 = mk_unit("Warden",
                                             REALMRUN_COMBAT_EFFECT_WARDING,
                                             REALMRUN_COMBAT_EFFECT_WARDING);

        realmrun_rules full = mk_rules(0, 0);
        set_chance(&full.combat.baseassassinationchance, 100);

        /* 1 Assassination point vs 1 Warding point: fully warded, never
         * killed (any seed — a certain kill without the Warding). */
        for (uint64_t seed = 0; seed < 8; seed++) {
            realmrun_combat_effect_result w = resolve(&s1, &ward1, &full, &on, seed);
            CHECK(w.assassinated == 0);
            CHECK(w.target_hits == 0);
        }

        /* 2 Assassination points vs 1 Warding point: one point gets through
         * (100% base => certain kill). */
        realmrun_combat_effect_result p2 = resolve(&s2, &ward1, &full, &on, 5);
        CHECK(p2.assassinated == 1);
        CHECK(p2.target_hits == ward1.hits_left);

        /* 1 Assassination point vs 2 Warding points: still fully warded. */
        realmrun_combat_effect_result pw = resolve(&s1, &ward2, &full, &on, 5);
        CHECK(pw.assassinated == 0 && pw.target_hits == 0);

        /* Ungated vanilla behaviour: the pairing works with the codepatch
         * fully off too (measured original abilities, not a W3CP fix). */
        realmrun_combat_effect_result v = resolve(&s1, &ward1, &full, NULL, 5);
        CHECK(v.assassinated == 0);

        /* Points scale the chance: 2 points at 30% base roll at ~60% vs ~30%
         * for 1 point, over 512 seeds (bounds well outside each other). */
        realmrun_rules thirty = mk_rules(0, 0);
        set_chance(&thirty.combat.baseassassinationchance, 30);
        int k1 = 0, k2c = 0;
        for (uint64_t seed = 0; seed < 512; seed++) {
            realmrun_combat_unit plain = realmrun_combat_unit_make("Militia", 5, 20, 0);
            realmrun_combat_effect_result a = resolve(&s1, &plain, &thirty, &on, seed);
            realmrun_combat_effect_result b = resolve(&s2, &plain, &thirty, &on, seed);
            k1 += a.assassinated;
            k2c += b.assassinated;
        }
        CHECK(k1 > 100 && k1 < 210);   /* ~30% */
        CHECK(k2c > 230 && k2c < 390); /* ~60% */
    }

    /* ---- Warding blocks the attacker's Lightning ONLY with the fix on ------ */
    {
        realmrun_combat_unit s = mk_unit("Storm", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_combat_unit t = mk_unit("Guard", REALMRUN_COMBAT_EFFECT_WARDING, NULL);
        realmrun_rules r = mk_rules(100, 0); /* Lightning certain, no Acid */

        /* fix on: Warding blocks -> no hit lands on the target. */
        realmrun_combat_effect_result f = resolve(&s, &t, &r, &on, 1);
        CHECK(f.lightning_rolled == 1);
        CHECK(f.lightning_warded == 1);
        CHECK(f.lightning_landed == 0);
        CHECK(f.target_hits == 0);

        /* vanilla (group off, master off, NULL): Warding ignored -> hit lands. */
        const realmrun_codepatch *vanilla[] = {&group_off, &master_off, NULL};
        for (size_t i = 0; i < 3; i++) {
            realmrun_combat_effect_result v = resolve(&s, &t, &r, vanilla[i], 1);
            CHECK(v.lightning_rolled == 1);
            CHECK(v.lightning_warded == 0);
            CHECK(v.lightning_landed == 1);
            CHECK(v.target_hits == 1);
        }
    }

    /* ---- acid-hit army strikes back with Lightning ONLY with the fix on ---- */
    {
        realmrun_combat_unit s = mk_unit("Ooze", REALMRUN_COMBAT_EFFECT_ACID, NULL);
        realmrun_combat_unit t = mk_unit("Djinn", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_rules r = mk_rules(100, 100); /* both certain */

        /* fix on: acid lands AND the target retaliates with its Lightning. */
        realmrun_combat_effect_result f = resolve(&s, &t, &r, &on, 2);
        CHECK(f.acid_landed == 1);
        CHECK(f.target_hits == 1);        /* the acid hit */
        CHECK(f.retaliation_rolled == 1);
        CHECK(f.retaliation_landed == 1);
        CHECK(f.striker_hits == 1);       /* the strike-back */

        /* vanilla: acid lands but NO strike-back. */
        const realmrun_codepatch *vanilla[] = {&group_off, &master_off, NULL};
        for (size_t i = 0; i < 3; i++) {
            realmrun_combat_effect_result v = resolve(&s, &t, &r, vanilla[i], 2);
            CHECK(v.acid_landed == 1);
            CHECK(v.target_hits == 1);
            CHECK(v.retaliation_rolled == 0);
            CHECK(v.retaliation_landed == 0);
            CHECK(v.striker_hits == 0);
        }
    }

    /* ---- retaliation needs an acid hit first (no acid -> no strike-back) ---- */
    {
        /* Striker has only Lightning (no Acid); target has Lightning. Fix on.
         * No acid lands, so there is no acid-triggered retaliation; only the
         * attacker's own Lightning resolves. */
        realmrun_combat_unit s = mk_unit("Storm", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_combat_unit t = mk_unit("Djinn", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_rules r = mk_rules(100, 100);
        realmrun_combat_effect_result f = resolve(&s, &t, &r, &on, 3);
        CHECK(f.lightning_landed == 1); /* target has no Warding */
        CHECK(f.acid_landed == 0);
        CHECK(f.retaliation_rolled == 0);
        CHECK(f.striker_hits == 0);
    }

    /* ---- strike-back is itself blocked by the striker's Warding (F-04) ------ */
    {
        realmrun_combat_unit s =
            mk_unit("Ooze", REALMRUN_COMBAT_EFFECT_ACID, REALMRUN_COMBAT_EFFECT_WARDING);
        realmrun_combat_unit t = mk_unit("Djinn", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_rules r = mk_rules(100, 100);
        realmrun_combat_effect_result f = resolve(&s, &t, &r, &on, 4);
        CHECK(f.acid_landed == 1);
        CHECK(f.retaliation_rolled == 1);
        CHECK(f.retaliation_warded == 1); /* the striker warded the strike-back */
        CHECK(f.retaliation_landed == 0);
        CHECK(f.striker_hits == 0);
    }

    /* ---- chance 0 never fires; chance 100 always fires (no-draw edges) ------ */
    {
        realmrun_combat_unit s =
            mk_unit("Both", REALMRUN_COMBAT_EFFECT_LIGHTNING, REALMRUN_COMBAT_EFFECT_ACID);
        realmrun_combat_unit t = mk_unit("Plain", NULL, NULL);

        realmrun_rules zero = mk_rules(0, 0);
        realmrun_rules full = mk_rules(100, 100);
        /* A NULL rules model behaves exactly like 0/0 (no chance). */
        for (uint64_t seed = 0; seed < 50; seed++) {
            realmrun_combat_effect_result z = resolve(&s, &t, &zero, &on, seed);
            CHECK(z.lightning_rolled == 0 && z.acid_landed == 0 && z.target_hits == 0);
            realmrun_combat_effect_result nz = resolve(&s, &t, NULL, &on, seed);
            CHECK(nz.lightning_rolled == 0 && nz.acid_landed == 0 && nz.target_hits == 0);

            realmrun_combat_effect_result fu = resolve(&s, &t, &full, &on, seed);
            CHECK(fu.lightning_landed == 1 && fu.acid_landed == 1);
            CHECK(fu.target_hits == 2); /* lightning + acid, target has no Warding */
        }
    }

    /* ---- determinism: same seed + inputs => identical exchange ------------- */
    {
        realmrun_combat_unit s =
            mk_unit("Both", REALMRUN_COMBAT_EFFECT_LIGHTNING, REALMRUN_COMBAT_EFFECT_ACID);
        realmrun_combat_unit t = mk_unit("Djinn", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_rules r = mk_rules(50, 50); /* mid chances so rolls actually draw */

        int any_light = 0, any_acid = 0, any_retal = 0;
        for (uint64_t seed = 0; seed < 64; seed++) {
            realmrun_combat_effect_result a = resolve(&s, &t, &r, &on, seed);
            realmrun_combat_effect_result b = resolve(&s, &t, &r, &on, seed);
            CHECK(memcmp(&a, &b, sizeof(a)) == 0);
            any_light |= a.lightning_rolled;
            any_acid |= a.acid_landed;
            any_retal |= a.retaliation_rolled;
        }
        /* Over 64 seeds at 50% the mid-chance paths are all exercised. */
        CHECK(any_light && any_acid && any_retal);
    }

    /* ---- E_INVALID on NULL striker / target / rng / out -------------------- */
    {
        realmrun_combat_unit u = mk_unit("U", REALMRUN_COMBAT_EFFECT_LIGHTNING, NULL);
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 9);
        realmrun_combat_effect_result res;
        CHECK(realmrun_combat_effects_resolve(NULL, &u, NULL, &on, &rng, NULL, 0, &res) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_combat_effects_resolve(&u, NULL, NULL, &on, &rng, NULL, 0, &res) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_combat_effects_resolve(&u, &u, NULL, &on, NULL, NULL, 0, &res) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_combat_effects_resolve(&u, &u, NULL, &on, &rng, NULL, 0, NULL) ==
              REALMRUN_E_INVALID);
    }

    /* ---- T-M5-05 L1/L3 game-loop wiring: combat.c + game.c + session.c ----- */
    {
        /* (A) Acid-hit target retaliates with Lightning ONLY when F-04 is active:
         *     Attacker "Ooze" (strength 19, 1 HP, "acidrain") vs
         *     Defender "Djinn" (strength 1, 3 HP, "lightnin") with 100% chances.
         *     On strike 1 where Ooze wins the normal roll:
         *     - Normal hit reduces Djinn 3 -> 2 HP;
         *     - Acid hit reduces Djinn 2 -> 1 HP;
         *     - Under vanilla (NULL, master_off, group_off): no retaliation, Ooze
         *       stays at 1 HP and wins the battle (`attacker_won == 1`).
         *     - Under F-04 (&on): Djinn retaliates with Lightning (`striker_hits = 1`),
         *       killing the 1-HP Ooze while Djinn still has 1 HP (`attacker_won == 0`). */
        realmrun_rules r_both = mk_rules(100, 100);
        fx_lookup_ctx ctx_retal;
        memset(&ctx_retal, 0, sizeof(ctx_retal));
        ctx_retal.units[0] = realmrun_combat_unit_make("Ooze", 19, 1, 0);
        realmrun_combat_unit_add_token(&ctx_retal.units[0],
                                       REALMRUN_COMBAT_EFFECT_ACID);
        ctx_retal.units[1] = realmrun_combat_unit_make("Djinn", 1, 3, 0);
        realmrun_combat_unit_add_token(&ctx_retal.units[1],
                                       REALMRUN_COMBAT_EFFECT_LIGHTNING);

        char dir[1024];
        realmrun_scenario *scn = open_fx_scn(dir);

        const realmrun_codepatch *cfgs[4] = { NULL, &master_off, &group_off, &on };
        for (int ci = 0; ci < 4; ci++) {
            /* L1: realmrun_combat_resolve_cfg directly */
            realmrun_combat_stack sa = { { ctx_retal.units[0] }, 1, 0 };
            realmrun_combat_stack sd = { { ctx_retal.units[1] }, 1, 0 };
            realmrun_rng rng;
            realmrun_rng_seed(&rng, 7);
            realmrun_combat_result cr;
            CHECK(realmrun_combat_resolve_cfg(&sa, &sd, NULL, &r_both, cfgs[ci],
                                              &rng, NULL, 0, NULL, &cr) == REALMRUN_OK);
            if (ci < 3) {
                CHECK(cr.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                CHECK(cr.attacker_survivors == 1 && cr.defender_survivors == 0);
            } else {
                CHECK(cr.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
                CHECK(cr.attacker_survivors == 0 && cr.defender_survivors == 1);
            }

            /* L3: realmrun_session_attack -> realmrun_game_attack -> realmrun_combat_resolve_cfg */
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed               = 7;
            gcfg.start_treasury     = 100;
            gcfg.codepatch          = cfgs[ci];
            gcfg.rules              = &r_both;
            gcfg.combat_lookup      = fx_combat_lookup;
            gcfg.combat_lookup_user = &ctx_retal;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            realmrun_unit ua = { 10, 10, 0, 0, 0, 0, 0, 0 };
            realmrun_unit ud = { 10, 10, 1, 0, 0, 0, 0, 0 };
            int ia = realmrun_stack_spawn(&sess.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id = realmrun_stack_spawn(&sess.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, ia), ua) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, id), ud) == REALMRUN_OK);
            realmrun_game_attack_result res;
            realmrun_game_refresh_side_fog(&sess.game, 1);
            CHECK(realmrun_session_attack(&sess, ia, 3, 2, &res) == REALMRUN_OK);
            if (ci < 3) {
                CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
            } else {
                CHECK(res.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
            }
            realmrun_session_free(&sess);
        }

        /* (B) Warding blocks attacker's Lightning ONLY when F-04 is active:
         *     Attacker "Storm" (strength 10, 1 HP, "lightnin") vs
         *     Defender "Guard" (strength 10, 2 HP, "warding"), BaseLightningChance = 100.
         *     On a seed where Storm wins strike 1 and Guard wins strike 2:
         *     - Under vanilla (NULL, master_off, group_off): strike 1 deals 1 normal
         *       hit + 1 unwarded Lightning hit = 2 hits -> Guard dies immediately
         *       (`REALMRUN_COMBAT_ATTACKER_WINS`).
         *     - Under F-04 (&on): Guard's Warding blocks the Lightning hit on strike 1
         *       (Guard stays at 1 HP), then Guard wins strike 2 and kills Storm
         *       (`REALMRUN_COMBAT_DEFENDER_WINS`). */
        realmrun_rules r_light = mk_rules(100, 0);
        fx_lookup_ctx ctx_ward;
        memset(&ctx_ward, 0, sizeof(ctx_ward));
        ctx_ward.units[0] = realmrun_combat_unit_make("Storm", 10, 1, 0);
        realmrun_combat_unit_add_token(&ctx_ward.units[0],
                                       REALMRUN_COMBAT_EFFECT_LIGHTNING);
        ctx_ward.units[1] = realmrun_combat_unit_make("Guard", 10, 2, 0);
        realmrun_combat_unit_add_token(&ctx_ward.units[1],
                                       REALMRUN_COMBAT_EFFECT_WARDING);

        uint64_t ward_seed = 0;
        for (uint64_t s = 1; s < 200; s++) {
            realmrun_combat_stack sa1 = { { ctx_ward.units[0] }, 1, 0 };
            realmrun_combat_stack sd1 = { { ctx_ward.units[1] }, 1, 0 };
            realmrun_combat_stack sa2 = { { ctx_ward.units[0] }, 1, 0 };
            realmrun_combat_stack sd2 = { { ctx_ward.units[1] }, 1, 0 };
            realmrun_rng r1, r2;
            realmrun_rng_seed(&r1, s);
            realmrun_rng_seed(&r2, s);
            realmrun_combat_result cr_van, cr_on;
            CHECK(realmrun_combat_resolve_cfg(&sa1, &sd1, NULL, &r_light, NULL,
                                              &r1, NULL, 0, NULL, &cr_van) == REALMRUN_OK);
            CHECK(realmrun_combat_resolve_cfg(&sa2, &sd2, NULL, &r_light, &on,
                                              &r2, NULL, 0, NULL, &cr_on) == REALMRUN_OK);
            if (cr_van.outcome == REALMRUN_COMBAT_ATTACKER_WINS &&
                cr_on.outcome == REALMRUN_COMBAT_DEFENDER_WINS) {
                ward_seed = s;
                break;
            }
        }
        CHECK(ward_seed != 0);

        for (int ci = 0; ci < 4; ci++) {
            realmrun_game_config gcfg;
            memset(&gcfg, 0, sizeof(gcfg));
            gcfg.seed               = ward_seed;
            gcfg.start_treasury     = 100;
            gcfg.codepatch          = cfgs[ci];
            gcfg.rules              = &r_light;
            gcfg.combat_lookup      = fx_combat_lookup;
            gcfg.combat_lookup_user = &ctx_ward;

            realmrun_session sess;
            memset(&sess, 0, sizeof(sess));
            CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
            realmrun_unit ua = { 10, 10, 0, 0, 0, 0, 0, 0 };
            realmrun_unit ud = { 10, 10, 1, 0, 0, 0, 0, 0 };
            int ia = realmrun_stack_spawn(&sess.game.stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            int id = realmrun_stack_spawn(&sess.game.stacks, 2, 3, 2, REALMRUN_MOVE_LAND);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, ia), ua) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(realmrun_stack_at(&sess.game.stacks, id), ud) == REALMRUN_OK);
            realmrun_game_attack_result res;
            realmrun_game_refresh_side_fog(&sess.game, 1);
            CHECK(realmrun_session_attack(&sess, ia, 3, 2, &res) == REALMRUN_OK);
            if (ci < 3) {
                CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
            } else {
                CHECK(res.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
            }
            realmrun_session_free(&sess);
        }

        cleanup_fx_scn(scn, dir);
    }

    TEST_EXIT();
}
