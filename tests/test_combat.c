/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/combat.h"
#include "../src/core/combat_effects.h" /* REALMRUN_COMBAT_EFFECT_* tokens */
#include "../src/core/records.h"
#include "../src/core/rng.h"
#include "../src/core/rul.h"
#include "../src/core/rules.h"

/* A fixed event buffer big enough for any battle these fixtures can produce. */
#define EVCAP 512

static long zero_mod_fn(const realmrun_combat_modifier *self, const realmrun_combat_ctx *ctx)
{
    (void)self;
    (void)ctx;
    return 0;
}

static void put_str(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = '\0';
}

/* Run a battle on fresh copies of the two stacks so the caller's masters are
 * never mutated (resolve resets hits_left/alive on entry, but copying keeps
 * each call fully independent). Returns the outcome; fills counts/rounds. */
static realmrun_combat_outcome run(const realmrun_combat_stack *a_master,
                                   const realmrun_combat_stack *d_master,
                                   const realmrun_combat_env *env, const realmrun_rules *rules,
                                   uint64_t seed, realmrun_combat_result *out)
{
    realmrun_combat_stack a = *a_master, d = *d_master;
    realmrun_rng rng;
    realmrun_rng_seed(&rng, seed);
    realmrun_combat_result res;
    realmrun_err e = realmrun_combat_resolve(&a, &d, env, rules, &rng, NULL, 0, NULL, &res);
    CHECK(e == REALMRUN_OK);
    if (out) *out = res;
    return res.outcome;
}

/* Direct rule construction for the P2-COMBAT-ABILITIES tests: an integer
 * percent chance key / an inclusive [min,max] clamp band, both marked OK. */
static void set_pct(realmrun_rule *r, int pct)
{
    r->shape = REALMRUN_RULE_SHAPE_INTEGER;
    r->status = REALMRUN_RULE_OK;
    r->v.integer = pct;
}

static void set_band(realmrun_rule *r, long lo, long hi)
{
    r->shape = REALMRUN_RULE_SHAPE_RANGE;
    r->status = REALMRUN_RULE_OK;
    r->v.range.min = lo;
    r->v.range.max = hi;
}

static void test_paralyzed_opening_strike(void)
{
    realmrun_rules rules = {0};
    set_pct(&rules.combat.baseparalyzationchance, 100);
    set_pct(&rules.combat.baseacidchance, 100);
    set_pct(&rules.combat.baselightningchance, 100);
    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);

    realmrun_combat_stack a = {
        .units = {realmrun_combat_unit_make("Archer", 1, 3, 0)}, .count = 1
    };
    realmrun_combat_stack d = {
        .units = {realmrun_combat_unit_make("Stunner", 1, 1, 0),
                  realmrun_combat_unit_make("Reserve", 1, 1, 0)}, .count = 2
    };
    realmrun_combat_unit_add_token(&a.units[0], REALMRUN_COMBAT_EFFECT_FIRSTSTR);
    realmrun_combat_unit_add_token(&a.units[0], REALMRUN_COMBAT_EFFECT_LIGHTNING);
    realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_FIRSTSTR);
    realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_PARALYZE);
    realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_ACID);

    /* The stunner wins the first contested roll. Lightning retaliation kills
     * it on the same strike that leaves the archer paralyzed at one hit. */
    realmrun_rng rng;
    realmrun_rng_seed(&rng, 1);
    realmrun_combat_event events[3] = {0};
    realmrun_combat_log log = {events, 3, 0, 0};
    realmrun_combat_result res = {0};
    CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, &rules, &cfg, &rng,
                                     NULL, 0, &log, &res) == REALMRUN_OK);
    CHECK(log.count == 2 && !log.overflowed);
    CHECK(events[0].defender_unit == 0 && !events[0].attacker_hit);
    CHECK(events[0].hits_left == 1 && !d.units[0].alive);
    CHECK(events[1].defender_unit == 1 && !events[1].attacker_hit);
    CHECK(events[1].hits_left == 0 && d.units[1].hits_left == 1);
    CHECK(a.units[0].paralyzed_ever == 1 && a.units[0].paralyzed == 0);
    CHECK(res.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
}

int main(void)
{
    test_paralyzed_opening_strike();

    {
        uint8_t buf[REALMRUN_HER_SIZE] = {0};
        buf[REALMRUN_HER_OFF_BASE_STR] = 4;
        realmrun_her her;
        realmrun_combat_unit out = {0};
        CHECK(realmrun_her_read(buf, sizeof(buf), &her) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_from_her(&her, 9, NULL, &out) == REALMRUN_OK);
        CHECK(out.strength == 9);
        CHECK(realmrun_combat_unit_from_her(&her, 0, NULL, &out) == REALMRUN_OK);
        CHECK(out.strength == 4);
    }

    /* ---- ARM adapter: strength@0x9a, hits@0x9c, 4 ability sub-slots, junk --- */
    {
        /* Build a 252-B ARM per the S-M1-02b + S-M5-W3CP-b fixture recipe, with
         * nonzero junk in every unused byte so the "stop at NUL within each 9-B
         * slot" rule is exercised. strength=4 at @0x9a (stats[1]), move=20 at
         * @0x9b (stats[2]), hits=22 at @0x9c (stats[3]), build_turns=2 at @0x9d. */
        uint8_t buf[REALMRUN_ARM_SIZE];
        memset(buf, 0xAA, sizeof(buf)); /* junk everywhere first */
        put_str(buf, 0x00, "Griffin");
        put_str(buf, 0x10, "A winged beast.");
        put_str(buf, 0x90, "grif");
        buf[0x99] = 10; /* stats[0] */
        buf[0x9a] = 4;  /* stats[1]: strength */
        buf[0x9b] = 20; /* stats[2]: move (must NOT be read as hits) */
        buf[0x9c] = 22; /* stats[3]: hits */
        buf[0x9d] = 2;  /* stats[4]: build_turns */
        buf[0x9e] = 3;
        buf[0x9f] = 3;
        put_str(buf, 0xa0, "monster"); /* type/race */
        put_str(buf, 0xa9, "flying");  /* class */
        /* 4 ability sub-slots @0xb2/0xbb/0xc4/0xcd - fill two, leave two as junk
         * terminated early so the reader must stop at the NUL inside each slot. */
        put_str(buf, 0xb2, "Fly");    /* mixed case -> matched case-insensitively */
        put_str(buf, 0xbb, "hills");  /* a terrain-bonus token */
        buf[0xc4] = '\0';             /* empty slot (leading NUL) -> skipped */
        /* 0xcd slot left as 0xAA junk WITH a NUL inside to bound it */
        buf[0xcd + 3] = '\0';

        realmrun_arm arm;
        CHECK(realmrun_arm_read(buf, sizeof(buf), &arm) == REALMRUN_OK);
        CHECK(REALMRUN_COMBAT_ARM_STRENGTH_IDX == 1);
        CHECK(REALMRUN_COMBAT_ARM_HITS_IDX == 3);

        realmrun_combat_unit u;
        /* NULL cfg = codepatch off = vanilla: the ARM @0x9c hits value is untouched. */
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, NULL, &u) == REALMRUN_OK);
        CHECK(strcmp(u.name, "Griffin") == 0);
        CHECK(u.strength == 4);
        CHECK(u.hits == 22);
        CHECK(u.hits_left == 22);
        CHECK(u.alive == 1);
        CHECK(u.is_hero == 0);

        /* W3CP F-11 (`hp`) on: @0x9c hits clamped to 7; master-off / group-off
         * leaves @0x9c unclamped (22). */
        realmrun_codepatch cp_on, cp_moff, cp_hpoff;
        realmrun_codepatch_defaults(&cp_on);
        cp_moff = cp_on;
        cp_moff.master = 0;
        cp_hpoff = cp_on;
        cp_hpoff.group[REALMRUN_CODEPATCH_G_HP] = 0;
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &cp_on, &u) == REALMRUN_OK);
        CHECK(u.strength == 4);
        CHECK(u.hits == 7);
        CHECK(u.hits_left == 7);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &cp_moff, &u) == REALMRUN_OK);
        CHECK(u.hits == 22);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, &cp_hpoff, &u) == REALMRUN_OK);
        CHECK(u.hits == 22);
        /* `fly` matched despite the stored "Fly"; terrain token present too. */
        CHECK(realmrun_combat_unit_has_token(&u, "fly"));
        CHECK(realmrun_combat_unit_has_token(&u, "FLY"));
        CHECK(realmrun_combat_unit_has_token(&u, "hills"));
        /* The 0xAA junk-slot token must NOT equal a 9-char run of 0xAA: it was
         * cut at the NUL we planted, so it is a short junk token, not "hills"
         * and not empty-skipped (3 junk bytes before NUL). We only assert the
         * meaningful tokens are present and the junk never produced a known one. */
        CHECK(!realmrun_combat_unit_has_token(&u, "none"));

        /* NULL / too-short record rejected. */
        CHECK(realmrun_combat_unit_from_arm(NULL, 0, NULL, &u) == REALMRUN_E_INVALID);
        realmrun_arm shortrec;
        memset(&shortrec, 0, sizeof(shortrec));
        shortrec.raw_len = 0x10; /* shorter than the ability block */
        CHECK(realmrun_combat_unit_from_arm(&shortrec, 0, NULL, &u) == REALMRUN_E_INVALID);
    }

    /* ---- determinism: same seed => identical result; stacks not consumed ---- */
    {
        realmrun_combat_stack a, d;
        realmrun_combat_stack_init(&a);
        realmrun_combat_stack_init(&d);
        realmrun_combat_stack_add(&a, realmrun_combat_unit_make("A1", 5, 20, 0));
        realmrun_combat_stack_add(&a, realmrun_combat_unit_make("A2", 4, 18, 0));
        realmrun_combat_stack_add(&d, realmrun_combat_unit_make("D1", 4, 20, 0));
        realmrun_combat_stack_add(&d, realmrun_combat_unit_make("D2", 4, 18, 0));

        realmrun_combat_result r1, r2;
        realmrun_combat_outcome o1 = run(&a, &d, NULL, NULL, 777, &r1);
        realmrun_combat_outcome o2 = run(&a, &d, NULL, NULL, 777, &r2);
        CHECK(o1 == o2);
        CHECK(r1.rounds == r2.rounds);
        CHECK(r1.attacker_survivors == r2.attacker_survivors);
        CHECK(r1.defender_survivors == r2.defender_survivors);
        /* winner keeps >=1 unit, loser 0; rounds within [min-hits, total-hits]. */
        CHECK((r1.attacker_survivors > 0) != (r1.defender_survivors > 0));
        CHECK(r1.rounds >= 1 && r1.rounds <= 20 + 18 + 20 + 18);

        /* Different seed may differ, but must still be internally consistent. */
        realmrun_combat_result r3;
        run(&a, &d, NULL, NULL, 778, &r3);
        CHECK((r3.attacker_survivors > 0) != (r3.defender_survivors > 0));
    }

    /* ---- statistical sanity: strong army beats weak army most of the time --- */
    {
        realmrun_combat_stack strong, weak;
        realmrun_combat_stack_init(&strong);
        realmrun_combat_stack_init(&weak);
        realmrun_combat_stack_add(&strong, realmrun_combat_unit_make("S1", 9, 40, 0));
        realmrun_combat_stack_add(&strong, realmrun_combat_unit_make("S2", 8, 40, 0));
        realmrun_combat_stack_add(&weak, realmrun_combat_unit_make("W1", 2, 14, 0));
        realmrun_combat_stack_add(&weak, realmrun_combat_unit_make("W2", 1, 13, 0));

        int wins = 0;
        const int N = 400;
        for (int s = 0; s < N; s++) {
            realmrun_combat_result r;
            if (run(&strong, &weak, NULL, NULL, (uint64_t)(s * 2654435761u + 1), &r) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                wins++;
        }
        /* The contested-draw hit rule is strength-proportional (ea of ea+ed),
         * so the strong side should dominate even with zero bonus modifiers.
         * Loose bound (not an L3-parity figure): > 90%. */
        CHECK(wins > N * 9 / 10);
    }

    /* ---- modifier order & clamps: a wired FinalBonusLimit caps the bonus ---- */
    {
        /* Pipeline order: terrain, fortify (city defence + stack bucket under
         * ONE family clamp), morale (stack bucket + ability matrix under ONE
         * family clamp), leadership, medal — the three stack families each
         * clamp under their OWN *Limit band exactly once
         * (P2-COMBAT-ABILITIES / P0-WIRE-ITEMS review). */
        realmrun_combat_modifier mods[8];
        size_t n = realmrun_combat_default_modifiers(NULL, mods, 8);
        CHECK(n == 5);
        CHECK(strcmp(mods[0].name, "terrain") == 0);
        CHECK(strcmp(mods[1].name, "fortify") == 0);
        CHECK(strcmp(mods[2].name, "morale") == 0);
        CHECK(strcmp(mods[3].name, "leadership") == 0);
        CHECK(strcmp(mods[4].name, "medal") == 0);

        /* Build rules whose FinalBonusLimit clamps to [0,0] (neutral loader
         * placeholder) so ALL bonuses are forced to 0: a hero stack then wins no
         * more often than its raw strength warrants. Compare hero-vs-plain with
         * and without the clamp by swapping rules in/out. */
        realmrun_rules rules;
        realmrun_rul_doc empty;
        /* Parse an empty doc -> every key MISSING -> placeholders (range [0,0]). */
        int line = 0;
        CHECK(realmrun_rul_parse("", 0, &empty, &line) == REALMRUN_OK);
        realmrun_rules_load(&empty, &rules);
        realmrun_rul_free(&empty);

        realmrun_combat_stack hero_stack, plain;
        realmrun_combat_stack_init(&hero_stack);
        realmrun_combat_stack_init(&plain);
        /* A single hero vs a single plain unit, equal base strength/hits. */
        realmrun_combat_stack_add(&hero_stack, realmrun_combat_unit_make("H", 5, 30, 1));
        hero_stack.bonus_leadership_chaos = 50; /* clamped away by [0,0] final */
        realmrun_combat_stack_add(&plain, realmrun_combat_unit_make("P", 5, 30, 0));

        int clamped_wins = 0, free_wins = 0;
        const int N = 300;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 40503u + 7);
            realmrun_combat_result rc, rf;
            /* With rules -> FinalBonusLimit [0,0] kills the hero/stack bonus. */
            if (run(&hero_stack, &plain, NULL, &rules, seed, &rc) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                clamped_wins++;
            /* Without rules -> no clamp -> hero + leadership bucket apply fully. */
            if (run(&hero_stack, &plain, NULL, NULL, seed, &rf) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                free_wins++;
        }
        /* Clamped: ~even (equal effective strength). Unclamped: the big bonus
         * makes the hero near-certain to win. The gap proves both the pipeline
         * feeds the bonus AND the FinalBonusLimit clamp is honoured. */
        CHECK(clamped_wins < N * 7 / 10);
        CHECK(free_wins > clamped_wins);
        CHECK(free_wins > N * 9 / 10);
    }

    /* ---- terrain modifier: a matching terrain token tips an even fight ------ */
    {
        realmrun_combat_stack a, d;
        realmrun_combat_stack_init(&a);
        realmrun_combat_stack_init(&d);
        /* Low base strength makes the +1 terrain bonus a decisive per-strike
         * shift (0.50 -> 0.60), so the statistical gap is large vs the noise. */
        realmrun_combat_unit au = realmrun_combat_unit_make("Ranger", 2, 18, 0);
        realmrun_combat_unit_add_token(&au, "forest");
        realmrun_combat_stack_add(&a, au);
        realmrun_combat_stack_add(&d, realmrun_combat_unit_make("Guard", 2, 18, 0));

        realmrun_combat_env open = {"", 0, 0};
        realmrun_combat_env forest = {"forest", 0, 0};
        int open_wins = 0, forest_wins = 0;
        const int N = 400;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 2246822519u + 3);
            realmrun_combat_result r;
            if (run(&a, &d, &open, NULL, seed, &r) == REALMRUN_COMBAT_ATTACKER_WINS) open_wins++;
            if (run(&a, &d, &forest, NULL, seed, &r) == REALMRUN_COMBAT_ATTACKER_WINS)
                forest_wins++;
        }
        CHECK(forest_wins > open_wins); /* the terrain bonus helps the holder */
    }

    /* ---- family isolation: a closed leadership band must not eat morale ---- */
    {
        /* P0-WIRE-ITEMS review: the families live in separate buckets, so a
         * [0,0] LeadershipChaosLimit kills ONLY the leadership bucket while a
         * wide-open MoraleFearLimit lets the morale bucket through (all under
         * a wide FinalBonusLimit). Under the old pooled stack_bonus the single
         * leadership clamp would have eaten both. */
        realmrun_rules rules;
        memset(&rules, 0, sizeof(rules));
        set_band(&rules.combat.moralefearlimit, -99, 99);
        set_band(&rules.combat.leadershipchaoslimit, 0, 0);
        set_band(&rules.combat.fortifysiegelimit, -99, 99);
        set_band(&rules.combat.finalbonuslimit, -99, 99);

        realmrun_combat_stack morale, leader, plain;
        realmrun_combat_stack_init(&morale);
        realmrun_combat_stack_init(&leader);
        realmrun_combat_stack_init(&plain);
        realmrun_combat_stack_add(&morale, realmrun_combat_unit_make("M", 5, 30, 0));
        morale.bonus_morale_fear = 50; /* survives its open band */
        realmrun_combat_stack_add(&leader, realmrun_combat_unit_make("L", 5, 30, 0));
        leader.bonus_leadership_chaos = 50; /* clamped to 0 by [0,0] */
        realmrun_combat_stack_add(&plain, realmrun_combat_unit_make("P", 5, 30, 0));

        int morale_wins = 0, leader_wins = 0;
        const int N = 300;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 97u + 11);
            realmrun_combat_result rm, rl;
            if (run(&morale, &plain, NULL, &rules, seed, &rm) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                morale_wins++;
            if (run(&leader, &plain, NULL, &rules, seed, &rl) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                leader_wins++;
        }
        CHECK(morale_wins > N * 9 / 10); /* bonus applied -> dominates */
        CHECK(leader_wins < N * 7 / 10); /* bonus clamped away -> ~even */

        /* Combined-family clamp regression (deterministic, at the modifier
         * level): morale bucket +1 AND an unanswered archery row (+1) share
         * ONE MoraleFearLimit clamp, so the summed family delta 2 clamps to
         * the [0,1] band — under the old per-mod clamps each contribution
         * would separately pass and sum to 2. Same for the fortify family
         * (city defence +1 at defence 100 plus bucket +1). */
        realmrun_rules cap1;
        memset(&cap1, 0, sizeof(cap1));
        set_band(&cap1.combat.moralefearlimit, 0, 1);
        set_band(&cap1.combat.leadershipchaoslimit, -99, 99);
        set_band(&cap1.combat.fortifysiegelimit, 0, 1);
        set_band(&cap1.combat.finalbonuslimit, -99, 99);
        realmrun_combat_modifier mmods[8];
        size_t mn = realmrun_combat_default_modifiers(&cap1, mmods, 8);
        CHECK(mn == 5);
        realmrun_combat_unit mx = realmrun_combat_unit_make("M", 1, 1, 0);
        realmrun_combat_unit_add_token(&mx, "archery");
        realmrun_combat_stack ms;
        realmrun_combat_stack_init(&ms);
        realmrun_combat_stack_add(&ms, mx);
        ms.bonus_morale_fear = 1;
        realmrun_combat_unit mf = realmrun_combat_unit_make("F", 1, 1, 0);
        realmrun_combat_ctx mctx = {&ms.units[0], &ms, &mf, NULL, 1, NULL, &cap1};
        long mdelta = mmods[2].fn(&mmods[2], &mctx);
        CHECK(mdelta == 2); /* bucket 1 + unanswered archery 1, pre-clamp */
        CHECK(realmrun_rules_clamp(mmods[2].clamp, mdelta) == 1); /* ONE clamp */
        realmrun_combat_env city = {"", 1, 100};
        ms.bonus_fortify_siege = 1;
        realmrun_combat_ctx fctx = {&ms.units[0], &ms, &mf, NULL, 0, &city, &cap1};
        long fdelta = mmods[1].fn(&mmods[1], &fctx);
        CHECK(fdelta == 2); /* bucket 1 + city defence 100/100, pre-clamp */
        CHECK(realmrun_rules_clamp(mmods[1].clamp, fdelta) == 1); /* ONE clamp */

        /* Poison measured semantics (S-P3-COMBAT-MEASURE-GUI, 2026-11-17):
         * a landed poison permanently drops the target's STRENGTH by 1
         * (floored at 1) — there is NO per-round hit tick anymore. Setup:
         * spider (9 str, 3 HP, poison) vs viper (1 str, 1 HP, poison) at 100%
         * poison. Invariants on every seed: exactly one stack survives, a
         * poisoned spider survivor has strictly lost strength, and its hits
         * are only ever touched by strikes (>= 1, no tick drain). */
        realmrun_rules pr;
        memset(&pr, 0, sizeof(pr));
        set_pct(&pr.combat.basepoisonchance, 100);
        realmrun_combat_stack sk, vi;
        realmrun_combat_stack_init(&sk);
        realmrun_combat_stack_init(&vi);
        realmrun_combat_unit spider = realmrun_combat_unit_make("S", 9, 3, 0);
        realmrun_combat_unit_add_token(&spider, REALMRUN_COMBAT_EFFECT_POISON);
        realmrun_combat_stack_add(&sk, spider);
        realmrun_combat_unit vg = realmrun_combat_unit_make("V", 1, 1, 0);
        realmrun_combat_unit_add_token(&vg, REALMRUN_COMBAT_EFFECT_POISON);
        realmrun_combat_stack_add(&vi, vg);
        int poisoned_finish = 0;
        for (uint64_t s = 1; s <= 400; s++) {
            /* Resolve inline (run() hides the battle copies) so the spider's
             * own post-battle state is assertable. */
            realmrun_combat_stack sc = sk, vc = vi;
            realmrun_rng srng;
            realmrun_rng_seed(&srng, s);
            realmrun_combat_result r;
            CHECK(realmrun_combat_resolve(&sc, &vc, NULL, &pr, &srng, NULL, 0,
                                          NULL, &r) == REALMRUN_OK);
            /* Invariant on every seed: exactly one stack has survivors. */
            CHECK((r.attacker_survivors > 0) != (r.defender_survivors > 0));
            /* The poisoned spider survivor: strength strictly dropped by the
             * one-off poisons (9 -> <9, floored at 1), hits never ticked. */
            if (r.outcome == REALMRUN_COMBAT_ATTACKER_WINS &&
                sc.units[0].poisoned == 1) {
                CHECK(sc.units[0].strength >= 1 && sc.units[0].strength < 9);
                CHECK(sc.units[0].hits_left >= 1);
                poisoned_finish++;
            }
        }
        CHECK(poisoned_finish > 0);
    }

    /* ---- ability matrix: unanswered archery tips an even fight ------------- */
    {
        realmrun_combat_stack a, d;
        realmrun_combat_stack_init(&a);
        realmrun_combat_stack_init(&d);
        realmrun_combat_unit archer = realmrun_combat_unit_make("Archer", 2, 18, 0);
        realmrun_combat_unit_add_token(&archer, "archery");
        realmrun_combat_stack_add(&a, archer);
        realmrun_combat_stack_add(&d, realmrun_combat_unit_make("Guard", 2, 18, 0));

        int archer_wins = 0;
        const int N = 400;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 2246822519u + 5);
            realmrun_combat_result r;
            if (run(&a, &d, NULL, NULL, seed, &r) == REALMRUN_COMBAT_ATTACKER_WINS)
                archer_wins++;
        }
        /* Equal units with no token sit at ~50%; the +1 matrix row is decisive
         * at strength 2 (2/4 -> 3/5 per strike). */
        CHECK(archer_wins > N * 3 / 5);

        /* Mutual possession cancels the unanswered row: archer vs archer on
         * equal stats must stay ~even (no side gains the matrix bonus). */
        realmrun_combat_stack a2, d2m;
        realmrun_combat_stack_init(&a2);
        realmrun_combat_stack_init(&d2m);
        realmrun_combat_unit mirror = realmrun_combat_unit_make("Archer2", 2, 18, 0);
        realmrun_combat_unit_add_token(&mirror, "archery");
        realmrun_combat_stack_add(&a2, archer);
        realmrun_combat_stack_add(&d2m, mirror);
        int mirror_wins = 0;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 2246822519u + 5);
            realmrun_combat_result r;
            if (run(&a2, &d2m, NULL, NULL, seed, &r) == REALMRUN_COMBAT_ATTACKER_WINS)
                mirror_wins++;
        }
        CHECK(mirror_wins > N * 2 / 5 && mirror_wins < N * 3 / 5);
    }

    /* ---- P3-COMBAT-MEASURE: shipped .ARM vocabulary conventions ----------- */
    {
        /* 2026-11-17 DATA survey (206 shipped .ARM records, Frontier install):
         * sub-slots carry ONLY terrain tokens (mixed case), the ability token
         * stored as `Fly` AND `FLY`, and the explicit filler `None`. Lock the
         * conventions: the uppercase FLY carrier still MATCHES its token, but
         * since the S-P3-COMBAT-MEASURE-GUI edtext body for Flying is "No
         * Terrain Bonus" there is no fly strength row anymore — the fight
         * stays ~even; a mixed-case terrain token must match its battlefield
         * terrain, and the `None` filler must stay inert. */
        realmrun_combat_stack a, d;
        realmrun_combat_stack_init(&a);
        realmrun_combat_stack_init(&d);
        realmrun_combat_unit flier = realmrun_combat_unit_make("Wraith", 2, 18, 0);
        realmrun_combat_unit_add_token(&flier, "FLY");
        realmrun_combat_stack_add(&a, flier);
        realmrun_combat_stack_add(&d, realmrun_combat_unit_make("Guard", 2, 18, 0));

        int fly_wins = 0;
        const int N = 400;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 2246822519u + 7);
            realmrun_combat_result r;
            if (run(&a, &d, NULL, NULL, seed, &r) == REALMRUN_COMBAT_ATTACKER_WINS)
                fly_wins++;
        }
        /* No fly matrix row anymore (measured "No Terrain Bonus"): the FLY
         * carrier matches but gains nothing — 2 vs 2 stays ~even. */
        CHECK(fly_wins > N * 2 / 5 && fly_wins < N * 3 / 5);

        /* `None` filler + mixed-case terrain: neither yields any bonus on open
         * ground, and the mixed-case token only fires on its own terrain. */
        realmrun_combat_stack p, q;
        realmrun_combat_stack_init(&p);
        realmrun_combat_stack_init(&q);
        realmrun_combat_unit marsh = realmrun_combat_unit_make("Lizard", 2, 18, 0);
        realmrun_combat_unit_add_token(&marsh, "None");
        realmrun_combat_unit_add_token(&marsh, "Marsh");
        realmrun_combat_stack_add(&p, marsh);
        realmrun_combat_stack_add(&q, realmrun_combat_unit_make("Guard", 2, 18, 0));

        int none_wins = 0;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 2246822519u + 7);
            realmrun_combat_result r;
            if (run(&p, &q, NULL, NULL, seed, &r) == REALMRUN_COMBAT_ATTACKER_WINS)
                none_wins++;
        }
        /* Open ground: the `None` filler must not act as any ability/terrain
         * row — the fight stays ~even (2 vs 2). */
        CHECK(none_wins > N * 2 / 5 && none_wins < N * 3 / 5);
    }

    /* ---- status effects: poison/paralysis/disease/curse in the resolver ---- */
    {
        /* All four Base*Chance keys at 100% so every landed strike applies its
         * status deterministically; open clamps so no bonus interference. */
        realmrun_rules fx;
        memset(&fx, 0, sizeof(fx));
        set_pct(&fx.combat.basepoisonchance, 100);
        set_pct(&fx.combat.basediseasechance, 100);
        set_pct(&fx.combat.baseparalyzationchance, 100);
        set_pct(&fx.combat.basecursechance, 100);
        set_band(&fx.combat.moralefearlimit, -99, 99);
        set_band(&fx.combat.leadershipchaoslimit, -99, 99);
        set_band(&fx.combat.fortifysiegelimit, -99, 99);
        set_band(&fx.combat.finalbonuslimit, -99, 99);

        /* Paralysis at 100%: once the paralyser lands one strike the foe is
         * frozen every following round (each landed strike re-paralyzes), so
         * the foe can win only by never losing a strike first. */
        realmrun_combat_stack par, plain;
        realmrun_combat_stack_init(&par);
        realmrun_combat_stack_init(&plain);
        realmrun_combat_unit p = realmrun_combat_unit_make("Stunner", 5, 20, 0);
        realmrun_combat_unit_add_token(&p, REALMRUN_COMBAT_EFFECT_PARALYZE);
        realmrun_combat_stack_add(&par, p);
        realmrun_combat_stack_add(&plain, realmrun_combat_unit_make("Foe", 5, 20, 0));
        int par_wins = 0;
        const int N = 200;
        for (int s = 0; s < N; s++) {
            realmrun_combat_result r;
            if (run(&par, &plain, NULL, &fx, (uint64_t)(s * 31 + 1), &r) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                par_wins++;
        }
        CHECK(par_wins > N * 19 / 20);

        /* The landed-once marker outlives the battle for the strategic fold
         * (game.c realmrun_game_unit_apply_battle): whenever the paralyser
         * wins, the foe died from >=1 landed strikes and, at 100% chance,
         * carries paralyzed_ever; the paralyser itself is never marked (the
         * foe holds no paralyze token). Resolved on local copies (callers
         * fight on copied masters) so the markers are observable. */
        realmrun_combat_stack pa = par, pd = plain;
        realmrun_rng prng;
        realmrun_rng_seed(&prng, 99);
        realmrun_combat_result pr;
        CHECK(realmrun_combat_resolve(&pa, &pd, NULL, &fx, &prng, NULL, 0, NULL,
                                      &pr) == REALMRUN_OK);
        if (pr.outcome == REALMRUN_COMBAT_ATTACKER_WINS)
            CHECK(pd.units[0].paralyzed_ever == 1);
        CHECK(pa.units[0].paralyzed_ever == 0);

        /* Poison at 100% vs no-token baseline on the same seeds: each landed
         * strike permanently drops the foe's strength by 1 (measured), so the
         * poisoner must strictly win more often. */
        realmrun_combat_stack poi, base;
        realmrun_combat_stack_init(&poi);
        realmrun_combat_stack_init(&base);
        realmrun_combat_unit pz = realmrun_combat_unit_make("Spider", 5, 20, 0);
        realmrun_combat_unit_add_token(&pz, REALMRUN_COMBAT_EFFECT_POISON);
        realmrun_combat_stack_add(&poi, pz);
        realmrun_combat_stack_add(&base, realmrun_combat_unit_make("B", 5, 20, 0));
        realmrun_combat_stack d2;
        realmrun_combat_stack_init(&d2);
        realmrun_combat_stack_add(&d2, realmrun_combat_unit_make("Foe", 5, 20, 0));
        int poi_wins = 0, base_wins = 0;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 131 + 7);
            realmrun_combat_result rp, rb;
            if (run(&poi, &d2, NULL, &fx, seed, &rp) == REALMRUN_COMBAT_ATTACKER_WINS)
                poi_wins++;
            if (run(&base, &d2, NULL, &fx, seed, &rb) == REALMRUN_COMBAT_ATTACKER_WINS)
                base_wins++;
        }
        CHECK(poi_wins > base_wins);

        /* Disease at 100% (measured: "dropping their Hits by 1"): each landed
         * strike costs the foe an extra hit, so disease strictly beats the
         * no-token baseline. */
        realmrun_combat_stack dis;
        realmrun_combat_stack_init(&dis);
        realmrun_combat_unit dz = realmrun_combat_unit_make("Rat", 5, 20, 0);
        realmrun_combat_unit_add_token(&dz, REALMRUN_COMBAT_EFFECT_DISEASE);
        realmrun_combat_stack_add(&dis, dz);
        int dis_wins = 0;
        for (int s = 0; s < N; s++) {
            uint64_t seed = (uint64_t)(s * 131 + 7);
            realmrun_combat_result rd;
            if (run(&dis, &d2, NULL, &fx, seed, &rd) == REALMRUN_COMBAT_ATTACKER_WINS)
                dis_wins++;
        }
        CHECK(dis_wins > base_wins);

        /* P3-STRATEGIC-POISON-DISEASE: the resolver also ACCUMULATES the
         * permanent drops for the live-unit fold (one step per landed
         * effect). At 100% chance a battle cannot end without the winner
         * landing a strike, so the poisoned/diseased side carries >=1 step;
         * the no-token foe carries none of the other effect. */
        {
            realmrun_combat_stack pga = poi, pgd = d2;
            realmrun_rng pgrng;
            realmrun_rng_seed(&pgrng, 4242);
            realmrun_combat_result pgr;
            CHECK(realmrun_combat_resolve(&pga, &pgd, NULL, &fx, &pgrng, NULL,
                                          0, NULL, &pgr) == REALMRUN_OK);
            CHECK(pga.units[0].poison_str_lost + pgd.units[0].poison_str_lost >= 1);
            CHECK(pga.units[0].disease_hits_lost == 0 &&
                  pgd.units[0].disease_hits_lost == 0);

            realmrun_combat_stack dga = dis, dgd = d2;
            realmrun_rng dgrng;
            realmrun_rng_seed(&dgrng, 4242);
            realmrun_combat_result dgr;
            CHECK(realmrun_combat_resolve(&dga, &dgd, NULL, &fx, &dgrng, NULL,
                                          0, NULL, &dgr) == REALMRUN_OK);
            CHECK(dga.units[0].disease_hits_lost + dgd.units[0].disease_hits_lost >= 1);
        }

        /* Curse at 100% (measured scope, S-P3-COMBAT-MEASURE-GUI: "permanently
         * removing a medal & blessing"): a landed curse strips one medal rank
         * from the foe; the foe's combat bonuses are NOT voided anymore. */
        realmrun_combat_stack curs, medal;
        realmrun_combat_stack_init(&curs);
        realmrun_combat_stack_init(&medal);
        realmrun_combat_unit cz = realmrun_combat_unit_make("Witch", 5, 20, 0);
        realmrun_combat_unit_add_token(&cz, REALMRUN_COMBAT_EFFECT_CURSE);
        realmrun_combat_stack_add(&curs, cz);
        realmrun_combat_unit pv = realmrun_combat_unit_make("Pal", 5, 20, 0);
        pv.medal_rank = 2;
        pv.medal_eligible = 0; /* award_medals must not re-raise the rank */
        realmrun_combat_stack_add(&medal, pv);
        int stripped = 0;
        for (int s = 0; s < N; s++) {
            /* Resolve inline so the foe's post-battle state is assertable. */
            realmrun_combat_stack mc = medal;
            realmrun_rng srng;
            realmrun_rng_seed(&srng, (uint64_t)(s * 17 + 3));
            realmrun_combat_result rc;
            CHECK(realmrun_combat_resolve(&curs, &mc, NULL, &fx, &srng, NULL, 0,
                                          NULL, &rc) == REALMRUN_OK);
            CHECK(mc.units[0].medal_rank <= 2);
            if (mc.units[0].cursed) {
                CHECK(mc.units[0].medal_rank < 2); /* a rank was stripped */
                stripped++;
            }
        }
        CHECK(stripped > 0);
    }

    /* ---- assassination: a landed roll vs a hero kills it outright ---------- */
    {
        realmrun_rules ar;
        memset(&ar, 0, sizeof(ar));
        set_pct(&ar.combat.baseassassinationchance, 100);

        /* The hero needs 5 strikes to kill the assassin (5 HP) but ONE landed
         * assassin strike is lethal, so the assassin almost always wins. */
        realmrun_combat_stack killer, hero;
        realmrun_combat_stack_init(&killer);
        realmrun_combat_stack_init(&hero);
        realmrun_combat_unit k = realmrun_combat_unit_make("Shade", 9, 5, 0);
        realmrun_combat_unit_add_token(&k, REALMRUN_COMBAT_EFFECT_ASSASSIN);
        realmrun_combat_stack_add(&killer, k);
        realmrun_combat_stack_add(&hero, realmrun_combat_unit_make("Lord", 9, 40, 1));

        int kills = 0;
        const int N = 200;
        for (int s = 0; s < N; s++) {
            realmrun_combat_result r;
            if (run(&killer, &hero, NULL, &ar, (uint64_t)(s * 7 + 2), &r) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                kills++;
        }
        CHECK(kills > N * 9 / 10);
    }

    /* ---- medals: post-battle promotion roll, deterministic per seed -------- */
    {
        realmrun_rules mr;
        memset(&mr, 0, sizeof(mr));
        set_pct(&mr.combat.basemedalchance, 100);
        set_pct(&mr.combat.medaldice1, 100);
        set_pct(&mr.combat.medaldice2, 100);
        set_pct(&mr.combat.medaldice3, 100);
        set_pct(&mr.combat.medaldice4, 100);

        /* Winner (eligible) is promoted exactly one rank per battle; the dead
         * loser gets nothing; an ineligible winner gets nothing; a rerun on
         * the same seed reproduces the promotion (rolls draw after outcome). */
        realmrun_combat_stack w, l;
        realmrun_combat_stack_init(&w);
        realmrun_combat_stack_init(&l);
        realmrun_combat_unit wu = realmrun_combat_unit_make("Vet", 9, 30, 0);
        wu.medal_eligible = 1;
        realmrun_combat_stack_add(&w, wu);
        realmrun_combat_unit lu = realmrun_combat_unit_make("Mook", 1, 1, 0);
        lu.medal_eligible = 1;
        realmrun_combat_stack_add(&l, lu);

        realmrun_combat_stack wc = w;
        realmrun_combat_stack lc = l;
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 42);
        realmrun_combat_result res;
        CHECK(realmrun_combat_resolve(&wc, &lc, NULL, &mr, &rng, NULL, 0, NULL,
                                      &res) == REALMRUN_OK);
        CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
        CHECK(res.medals_awarded == 1);
        CHECK(wc.units[0].medal_rank == 1);
        CHECK(lc.units[0].medal_rank == 0); /* dead units are never promoted */

        /* Determinism: same seed, identical medal outcome. */
        realmrun_combat_stack wc2 = w, lc2 = l;
        realmrun_rng rng2;
        realmrun_rng_seed(&rng2, 42);
        realmrun_combat_result res2;
        CHECK(realmrun_combat_resolve(&wc2, &lc2, NULL, &mr, &rng2, NULL, 0, NULL,
                                      &res2) == REALMRUN_OK);
        CHECK(res2.medals_awarded == 1 && wc2.units[0].medal_rank == 1);

        /* Ineligible winners draw no medal; zero-chance rules award nothing. */
        realmrun_combat_stack wc3 = w, lc3 = l;
        wc3.units[0].medal_eligible = 0;
        realmrun_rng rng3;
        realmrun_rng_seed(&rng3, 42);
        realmrun_combat_result res3;
        CHECK(realmrun_combat_resolve(&wc3, &lc3, NULL, &mr, &rng3, NULL, 0, NULL,
                                      &res3) == REALMRUN_OK);
        CHECK(res3.medals_awarded == 0 && wc3.units[0].medal_rank == 0);

        realmrun_combat_stack wc4 = w, lc4 = l;
        realmrun_rng rng4;
        realmrun_rng_seed(&rng4, 42);
        realmrun_combat_result res4;
        CHECK(realmrun_combat_resolve(&wc4, &lc4, NULL, NULL, &rng4, NULL, 0,
                                      NULL, &res4) == REALMRUN_OK);
        CHECK(res4.medals_awarded == 0 && wc4.units[0].medal_rank == 0);

        /* Mid chances REALLY draw from the stream (no 0/100 short-circuit):
         * across seeds some battles promote and others skip, and a rerun on
         * the same seed reproduces the exact promotions (draw order is fixed:
         * BaseMedalChance first, then the MedalDice gate of the next rank). */
        realmrun_rules mrm;
        memset(&mrm, 0, sizeof(mrm));
        set_pct(&mrm.combat.basemedalchance, 50);
        set_pct(&mrm.combat.medaldice1, 50);
        int any_promoted = 0, any_skipped = 0;
        for (int s = 0; s < 60; s++) {
            realmrun_combat_stack w1 = w, l1 = l;
            realmrun_rng r1;
            realmrun_rng_seed(&r1, (uint64_t)(s * 37 + 5));
            realmrun_combat_result q1;
            CHECK(realmrun_combat_resolve(&w1, &l1, NULL, &mrm, &r1, NULL, 0,
                                          NULL, &q1) == REALMRUN_OK);
            realmrun_combat_stack w2 = w, l2 = l;
            realmrun_rng r2;
            realmrun_rng_seed(&r2, (uint64_t)(s * 37 + 5));
            realmrun_combat_result q2;
            CHECK(realmrun_combat_resolve(&w2, &l2, NULL, &mrm, &r2, NULL, 0,
                                          NULL, &q2) == REALMRUN_OK);
            CHECK(q1.medals_awarded == q2.medals_awarded);
            CHECK(w1.units[0].medal_rank == w2.units[0].medal_rank);
            if (q1.medals_awarded == 1) any_promoted++; else any_skipped++;
        }
        CHECK(any_promoted > 0 && any_skipped > 0);

        /* Medal rank feeds the matrix: an ineligible-but-ranked veteran (rank 2
         * caller input, never reset) beats an equal plain unit on equal seeds. */
        realmrun_combat_stack vet, plain;
        realmrun_combat_stack_init(&vet);
        realmrun_combat_stack_init(&plain);
        realmrun_combat_unit vu = realmrun_combat_unit_make("V", 3, 20, 0);
        vu.medal_rank = 2; /* +2 strength via the medal modifier (?) */
        realmrun_combat_stack_add(&vet, vu);
        realmrun_combat_stack_add(&plain, realmrun_combat_unit_make("P", 3, 20, 0));
        int vet_wins = 0;
        const int N = 300;
        for (int s = 0; s < N; s++) {
            realmrun_combat_result r;
            if (run(&vet, &plain, NULL, NULL, (uint64_t)(s * 613 + 9), &r) ==
                REALMRUN_COMBAT_ATTACKER_WINS)
                vet_wins++;
        }
        CHECK(vet_wins > N * 3 / 5);
    }

    /* ---- log buffer: fills with strikes; overflow is graceful -------------- */
    {
        realmrun_combat_stack a, d;
        realmrun_combat_stack_init(&a);
        realmrun_combat_stack_init(&d);
        realmrun_combat_stack_add(&a, realmrun_combat_unit_make("A", 5, 40, 0));
        realmrun_combat_stack_add(&d, realmrun_combat_unit_make("D", 5, 40, 0));

        /* Big buffer: captures every strike; count matches the result rounds. */
        realmrun_combat_event big[EVCAP];
        realmrun_combat_log blog = {big, EVCAP, 0, 0};
        realmrun_combat_stack a1 = a, d1 = d;
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 5);
        realmrun_combat_result res;
        CHECK(realmrun_combat_resolve(&a1, &d1, NULL, NULL, &rng, NULL, 0, &blog, &res) ==
              REALMRUN_OK);
        CHECK(blog.overflowed == 0);
        CHECK(blog.count == res.rounds);
        CHECK(res.rounds >= 40); /* two 40-hit units -> at least 40 strikes */
        /* Events are 1-based consecutive rounds and never exceed cap. */
        for (size_t i = 0; i < blog.count; i++) CHECK(big[i].round == (uint16_t)(i + 1));

        /* Tiny buffer: same battle, resolves fully but records only `cap`. */
        realmrun_combat_event tiny[3];
        realmrun_combat_log tlog = {tiny, 3, 0, 0};
        realmrun_combat_stack a2 = a, d2 = d;
        realmrun_rng rng2;
        realmrun_rng_seed(&rng2, 5);
        realmrun_combat_result res2;
        CHECK(realmrun_combat_resolve(&a2, &d2, NULL, NULL, &rng2, NULL, 0, &tlog, &res2) ==
              REALMRUN_OK);
        CHECK(tlog.count == 3);
        CHECK(tlog.overflowed == 1);
        CHECK(res2.rounds == res.rounds);           /* same battle, same length */
        CHECK(res2.outcome == res.outcome);
        /* The recorded prefix matches the big-buffer prefix exactly. */
        for (size_t i = 0; i < 3; i++) {
            CHECK(tiny[i].round == big[i].round);
            CHECK(tiny[i].attacker_hit == big[i].attacker_hit);
            CHECK(tiny[i].hits_left == big[i].hits_left);
        }
    }

    /* ---- edge cases: empty stacks & NULL args rejected --------------------- */
    {
        realmrun_combat_stack a, d;
        realmrun_combat_stack_init(&a);
        realmrun_combat_stack_init(&d);
        realmrun_combat_stack_add(&a, realmrun_combat_unit_make("A", 5, 10, 0));
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 1);
        realmrun_combat_result res;
        /* defender empty */
        CHECK(realmrun_combat_resolve(&a, &d, NULL, NULL, &rng, NULL, 0, NULL, &res) ==
              REALMRUN_E_INVALID);
        /* NULL rng / result */
        CHECK(realmrun_combat_resolve(&a, &d, NULL, NULL, NULL, NULL, 0, NULL, &res) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_combat_resolve(&a, &a, NULL, NULL, &rng, NULL, 0, NULL, NULL) ==
              REALMRUN_E_INVALID);

        /* stack add cap: 9th unit refused (REALMRUN_COMBAT_MAX_UNITS == 8). */
        realmrun_combat_stack full;
        realmrun_combat_stack_init(&full);
        for (int i = 0; i < REALMRUN_COMBAT_MAX_UNITS; i++)
            CHECK(realmrun_combat_stack_add(&full, realmrun_combat_unit_make("x", 1, 1, 0)) ==
                  REALMRUN_OK);
        CHECK(realmrun_combat_stack_add(&full, realmrun_combat_unit_make("x", 1, 1, 0)) ==
              REALMRUN_E_OVERRUN);
        CHECK(realmrun_combat_stack_add(NULL, realmrun_combat_unit_make("x", 1, 1, 0)) ==
              REALMRUN_E_INVALID);
    }

    /* ---- token helper: cap respected, NULL/empty ignored ------------------- */
    {
        realmrun_combat_unit u = realmrun_combat_unit_make("T", 1, 1, 0);
        realmrun_combat_unit_add_token(&u, "a");
        realmrun_combat_unit_add_token(&u, "b");
        realmrun_combat_unit_add_token(&u, "c");
        realmrun_combat_unit_add_token(&u, "d");
        realmrun_combat_unit_add_token(&u, "e"); /* 5th -> dropped (cap 4) */
        realmrun_combat_unit_add_token(&u, NULL);
        realmrun_combat_unit_add_token(&u, "");
        CHECK(u.token_count == REALMRUN_COMBAT_MAX_TOKENS);
        CHECK(realmrun_combat_unit_has_token(&u, "A"));
        CHECK(realmrun_combat_unit_has_token(&u, "d"));
        CHECK(!realmrun_combat_unit_has_token(&u, "e"));
        CHECK(!realmrun_combat_unit_has_token(&u, ""));
    }

    /* W3DLR sorts armies by strength and puts heroes at the back. */
    {
        realmrun_combat_stack s = {0};
        CHECK(realmrun_combat_stack_add(&s, realmrun_combat_unit_make("Hero", 3, 1, 1)) ==
              REALMRUN_OK);
        CHECK(realmrun_combat_stack_add(&s, realmrun_combat_unit_make("Strong", 8, 1, 0)) ==
              REALMRUN_OK);
        CHECK(realmrun_combat_stack_add(&s, realmrun_combat_unit_make("Weak", 2, 1, 0)) ==
              REALMRUN_OK);
        CHECK(realmrun_combat_stack_add(&s, realmrun_combat_unit_make("Army", 4, 1, 0)) ==
              REALMRUN_OK);
        const int strength[] = {2, 4, 8, 3};
        const uint8_t expected_perm[] = {2, 3, 1, 0};
        uint8_t perm[4];
        realmrun_combat_sort_w3dlr(&s, perm);
        CHECK(s.count == 4);
        for (int i = 0; i < 4; i++) {
            CHECK(s.units[i].strength == strength[i]);
            CHECK(s.units[i].is_hero == (i == 3));
            CHECK(perm[i] == expected_perm[i]);
        }
    }

    /* Compare each ability to a token-free control on the same seeds. */
    {
        enum { TRIALS = 1024 };
        const char *const tokens[] = {
            REALMRUN_COMBAT_EFFECT_SLAYER, REALMRUN_COMBAT_EFFECT_SHIELD
        };
        const realmrun_combat_stack plain = {
            .units = {realmrun_combat_unit_make("Army", 3, 3, 0)}, .count = 1
        };
        for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
            int wins[2] = {0};
            for (int enabled = 0; enabled < 2; enabled++) {
                for (uint64_t seed = 1; seed <= TRIALS; seed++) {
                    realmrun_combat_stack a = plain, d = plain;
                    if (enabled) realmrun_combat_unit_add_token(&a.units[0], tokens[i]);
                    realmrun_rng rng;
                    realmrun_rng_seed(&rng, seed);
                    realmrun_combat_result res = {0};
                    CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, NULL, NULL, &rng,
                                                     NULL, 0, NULL, &res) == REALMRUN_OK);
                    wins[enabled] += res.outcome == REALMRUN_COMBAT_ATTACKER_WINS;
                }
            }
            CHECK(wins[1] > wins[0] + TRIALS / 16);
        }
    }

    /* Compare each racial Slayer against matched and unmatched foes. */
    {
        const struct {
            const char *token;
            const char *race;
            int matches;
        } cases[] = {
            {REALMRUN_COMBAT_EFFECT_SLAY_DRAGON, "Dragon", 1},
            {REALMRUN_COMBAT_EFFECT_SLAY_DRAGON, "Human", 0},
            {REALMRUN_COMBAT_EFFECT_SLAY_EVIL, "Undead", 1},
            {REALMRUN_COMBAT_EFFECT_SLAY_EVIL, "Demon", 1},
            {REALMRUN_COMBAT_EFFECT_SLAY_EVIL, "Human", 0},
            {REALMRUN_COMBAT_EFFECT_SLAY_MONSTER, "mOnStEr", 1},
            {REALMRUN_COMBAT_EFFECT_SLAY_HUMAN, "Human", 1},
            {REALMRUN_COMBAT_EFFECT_SLAY_ELF, "Elf", 1},
        };
        const realmrun_combat_stack plain = {
            .units = {realmrun_combat_unit_make("Army", 3, 3, 0)}, .count = 1
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            int wins[2] = {0};
            for (int enabled = 0; enabled < 2; enabled++) {
                for (uint64_t seed = 1; seed <= 1024; seed++) {
                    realmrun_combat_stack a = plain, d = plain;
                    strcpy(d.units[0].race, cases[i].race);
                    if (enabled)
                        realmrun_combat_unit_add_token(&a.units[0], cases[i].token);
                    realmrun_rng rng;
                    realmrun_rng_seed(&rng, seed);
                    realmrun_combat_result res = {0};
                    CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, NULL, NULL, &rng,
                                                     NULL, 0, NULL, &res) == REALMRUN_OK);
                    wins[enabled] += res.outcome == REALMRUN_COMBAT_ATTACKER_WINS;
                }
            }
            if (cases[i].matches)
                CHECK(wins[1] > wins[0]);
            else
                CHECK(wins[1] == wins[0]);
        }
    }

    /* Each guaranteed effect lands on the control and is blocked by immunity. */
    {
        realmrun_rules rules = {0};
        set_pct(&rules.combat.baselightningchance, 100);
        set_pct(&rules.combat.baseacidchance, 100);
        set_pct(&rules.combat.basepoisonchance, 100);
        set_pct(&rules.combat.baseparalyzationchance, 100);
        set_pct(&rules.combat.baseassassinationchance, 100);
        const char *const tokens[] = {
            REALMRUN_COMBAT_EFFECT_LIGHTNING, REALMRUN_COMBAT_EFFECT_ACID,
            REALMRUN_COMBAT_EFFECT_POISON, REALMRUN_COMBAT_EFFECT_PARALYZE,
            REALMRUN_COMBAT_EFFECT_ASSASSIN
        };
        realmrun_combat_unit plain = realmrun_combat_unit_make("Target", 3, 4, 0);
        realmrun_combat_unit immune = plain;
        realmrun_combat_unit_add_token(&immune, REALMRUN_COMBAT_EFFECT_IMMUNE);
        for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
            realmrun_combat_unit striker = realmrun_combat_unit_make("Striker", 3, 4, 0);
            realmrun_combat_unit_add_token(&striker, tokens[i]);
            realmrun_combat_effect_result control = {0}, blocked = {0};
            realmrun_rng rng;
            realmrun_rng_seed(&rng, 1);
            CHECK(realmrun_combat_effects_resolve(&striker, &plain, &rules, NULL, &rng,
                                                  NULL, 0, &control) == REALMRUN_OK);
            const int landed[] = {control.lightning_landed, control.acid_landed,
                                  control.poison_landed, control.paralysis_landed,
                                  control.assassinated};
            CHECK(landed[i] == 1);
            realmrun_rng_seed(&rng, 1);
            CHECK(realmrun_combat_effects_resolve(&striker, &immune, &rules, NULL, &rng,
                                                  NULL, 0, &blocked) == REALMRUN_OK);
            CHECK(blocked.lightning_landed == 0);
            CHECK(blocked.acid_landed == 0);
            CHECK(blocked.poison_landed == 0);
            CHECK(blocked.paralysis_landed == 0);
            CHECK(blocked.assassinated == 0);
            CHECK(blocked.target_hits == 0);
        }
    }

    /* A missed opening blow gives neither side damage and consumes its roll. */
    {
        const char *const tokens[] = {
            REALMRUN_COMBAT_EFFECT_FIRSTSTR, REALMRUN_COMBAT_EFFECT_AMBUSH
        };
        const realmrun_combat_stack plain = {
            .units = {realmrun_combat_unit_make("Army", 1, 1, 0)}, .count = 1
        };
        for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
            int opening_kills = 0, wins_after_miss = 0;
            for (uint64_t seed = 1; seed <= 64; seed++) {
                realmrun_rng expected, rng;
                realmrun_rng_seed(&expected, seed);
                realmrun_rng_seed(&rng, seed);
                int opening_hit = realmrun_rng_uniform(&expected, 1, 2) == 1;
                int attacker_hit = opening_hit ||
                    realmrun_rng_uniform(&expected, 1, 2) == 1;
                realmrun_combat_stack a = plain, d = plain;
                realmrun_combat_unit_add_token(&a.units[0], tokens[i]);
                realmrun_combat_event event = {0};
                realmrun_combat_log log = {&event, 1, 0, 0};
                realmrun_combat_result res = {0};
                CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, NULL, NULL, &rng,
                                                 NULL, 0, &log, &res) == REALMRUN_OK);
                CHECK(log.count == 1);
                CHECK(log.overflowed == 0);
                CHECK(res.rounds == 1);
                CHECK(event.attacker_hit == attacker_hit);
                CHECK(event.hits_left == 0);
                CHECK(a.units[0].hits_left == attacker_hit);
                opening_kills += opening_hit && event.attacker_hit;
                wins_after_miss += !opening_hit && event.attacker_hit;
            }
            CHECK(opening_kills > 0);
            CHECK(wins_after_miss > 0);
        }
    }

    /* Two incoming hits followed by two landed hits leave room for healing. */
    {
        uint64_t seed;
        for (seed = 1; seed <= 256; seed++) {
            realmrun_rng rng;
            realmrun_rng_seed(&rng, seed);
            if (realmrun_rng_uniform(&rng, 1, 2) == 2 &&
                realmrun_rng_uniform(&rng, 1, 2) == 2 &&
                realmrun_rng_uniform(&rng, 1, 2) == 1 &&
                realmrun_rng_uniform(&rng, 1, 2) == 1)
                break;
        }
        CHECK(seed <= 256);
        const char *const tokens[] = {
            NULL, REALMRUN_COMBAT_EFFECT_DRAIN, REALMRUN_COMBAT_EFFECT_REGEN
        };
        const int remaining_hp[] = {1, 3, 2};
        for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
            realmrun_combat_stack a = {
                .units = {realmrun_combat_unit_make("Attacker", 1, 3, 0)}, .count = 1
            };
            realmrun_combat_stack d = {
                .units = {realmrun_combat_unit_make("Defender", 1, 2, 0)}, .count = 1
            };
            realmrun_combat_unit_add_token(&a.units[0], tokens[i]);
            realmrun_rng rng;
            realmrun_rng_seed(&rng, seed);
            realmrun_combat_result res = {0};
            CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, NULL, NULL, &rng,
                                             NULL, 0, NULL, &res) == REALMRUN_OK);
            CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
            CHECK(res.rounds == 4);
            CHECK(a.units[0].hits_left == remaining_hp[i]);
        }
    }

    /* Check each family's signed contribution directly on both sides. */
    {
        realmrun_combat_stack a = {
            .bonus_fortify = 7, .bonus_siege = 3,
            .penalty_chaos = 2, .penalty_fear = 4,
            .bonus_leadership_chaos = 5, .bonus_morale_fear = 6
        };
        realmrun_combat_stack d = {
            .bonus_fortify = 9, .bonus_siege = 8,
            .bonus_leadership_chaos = 5, .bonus_morale_fear = 6
        };
        realmrun_combat_env env = {0};
        realmrun_combat_ctx ca = {&a.units[0], &a, &d.units[0], &d, 1, &env, NULL};
        realmrun_combat_ctx cd = {&d.units[0], &d, &a.units[0], &a, 0, &env, NULL};
        realmrun_combat_modifier mods[8];
        size_t n = realmrun_combat_default_modifiers(NULL, mods, 8);
        int checked = 0;
        for (size_t i = 0; i < n; i++) {
            const realmrun_combat_modifier *mod = &mods[i];
            if (strcmp(mod->name, "fortify") == 0) {
                CHECK(mod->fn(mod, &ca) == 0);
                CHECK(mod->fn(mod, &cd) == 0);
                env.in_city = 1;
                CHECK(mod->fn(mod, &ca) == 3);
                CHECK(mod->fn(mod, &cd) == 9);
                checked |= 1;
            } else if (strcmp(mod->name, "leadership") == 0) {
                CHECK(mod->fn(mod, &ca) == 5);
                CHECK(mod->fn(mod, &cd) == 3);
                checked |= 2;
            } else if (strcmp(mod->name, "morale") == 0) {
                CHECK(mod->fn(mod, &ca) == 6);
                CHECK(mod->fn(mod, &cd) == 2);
                checked |= 4;
            }
        }
        CHECK(checked == 7);
    }

    {
        realmrun_combat_stack a = {
            .units = {realmrun_combat_unit_make("Attacker", 1, 4, 0)}, .count = 1
        };
        realmrun_combat_stack d = {
            .units = {realmrun_combat_unit_make("Defender", 1, 4, 0)}, .count = 1
        };
        realmrun_combat_unit_add_token(&a.units[0], REALMRUN_COMBAT_EFFECT_DRAIN);
        realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_DRAIN);
        realmrun_rng rng;
        realmrun_rng_seed(&rng, 1);
        realmrun_combat_result res = {0};
        CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, NULL, NULL, &rng,
                                         NULL, 0, NULL, &res) == REALMRUN_OK);
        CHECK(res.rounds > 0 && res.rounds <= 264);
    }

    {
        uint8_t buf[REALMRUN_ARM_SIZE] = {0};
        put_str(buf, 0xa0, "Elven");
        memcpy(buf + 0xb2, "First Str", REALMRUN_COMBAT_TOKEN_LEN);
        put_str(buf, 0xbb, "Regenera");
        put_str(buf, 0xc4, "noresist");
        put_str(buf, 0xcd, "Resist2");
        realmrun_arm arm = {0};
        realmrun_combat_unit u = {0};
        CHECK(realmrun_arm_read(buf, sizeof(buf), &arm) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, NULL, &u) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_has_token(&u, REALMRUN_COMBAT_EFFECT_FIRSTSTR));
        CHECK(realmrun_combat_unit_has_token(&u, REALMRUN_COMBAT_EFFECT_REGEN));
        CHECK(strcmp(u.tokens[2], "noresist") == 0);
        CHECK(strcmp(u.tokens[3], REALMRUN_COMBAT_EFFECT_RESIST) == 0);
        CHECK(strcmp(u.race, "elf") == 0);

        realmrun_combat_unit slayer = realmrun_combat_unit_make("Slayer", 2, 1, 0);
        realmrun_combat_unit_add_token(&slayer, REALMRUN_COMBAT_EFFECT_SLAY_ELF);
        realmrun_combat_ctx ctx = {&slayer, NULL, &u, NULL, 1, NULL, NULL};
        realmrun_combat_modifier mods[8];
        size_t n_mods = realmrun_combat_default_modifiers(NULL, mods,
                                                         sizeof(mods) / sizeof(mods[0]));
        int morale_checked = 0;
        for (size_t i = 0; i < n_mods; i++) {
            if (strcmp(mods[i].name, "morale") == 0) {
                CHECK(mods[i].fn(&mods[i], &ctx) == 2);
                morale_checked = 1;
                break;
            }
        }
        CHECK(morale_checked);
    }

    /* With morale omitted, Slayer and Shield have no effect. */
    {
        const realmrun_combat_modifier mods[] = {{"zero", zero_mod_fn, NULL, NULL}};
        realmrun_combat_stack plain = {
            .units = {realmrun_combat_unit_make("Army", 3, 3, 0)}, .count = 1
        };
        realmrun_combat_stack enhanced = plain, foe_plain = plain, foe_enhanced = plain;
        realmrun_combat_unit_add_token(&enhanced.units[0], REALMRUN_COMBAT_EFFECT_SLAYER);
        realmrun_combat_unit_add_token(&enhanced.units[0], REALMRUN_COMBAT_EFFECT_SHIELD);

        realmrun_rng rng;
        realmrun_combat_result plain_res = {0}, enhanced_res = {0};
        realmrun_rng_seed(&rng, 1);
        CHECK(realmrun_combat_resolve_cfg(&plain, &foe_plain, NULL, NULL, NULL, &rng,
                                         mods, 1, NULL, &plain_res) == REALMRUN_OK);
        realmrun_rng_seed(&rng, 1);
        CHECK(realmrun_combat_resolve_cfg(&enhanced, &foe_enhanced, NULL, NULL, NULL, &rng,
                                         mods, 1, NULL, &enhanced_res) == REALMRUN_OK);
        CHECK(plain_res.outcome == enhanced_res.outcome);
        CHECK(plain_res.rounds == enhanced_res.rounds);
        CHECK(plain.units[0].hits_left == enhanced.units[0].hits_left);
        CHECK(foe_plain.units[0].hits_left == foe_enhanced.units[0].hits_left);
    }

    {
        static const struct {
            const char *name;
            const char *race;
            const char *description;
        } cases[] = {
            {"Paladin", "human", "Selfless dragon-slayer defending himself"},
            {"Vampire", "undead", ""},
            {"High Elf", "elf", ""},
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            uint8_t buf[REALMRUN_HER_SIZE] = {0};
            put_str(buf, 0, cases[i].name);
            put_str(buf, 0x40, cases[i].description);
            realmrun_her her = {0};
            realmrun_combat_unit out = {0};
            CHECK(realmrun_her_read(buf, sizeof(buf), &her) == REALMRUN_OK);
            CHECK(realmrun_combat_unit_from_her(&her, 2, NULL, &out) == REALMRUN_OK);
            CHECK(strcmp(out.race, cases[i].race) == 0);
        }
    }

    {
        realmrun_rules rules = {0};
        set_pct(&rules.combat.baseparalyzationchance, 100);
        set_pct(&rules.combat.baseacidchance, 100);
        set_pct(&rules.combat.baselightningchance, 100);
        realmrun_codepatch cfg;
        realmrun_codepatch_defaults(&cfg);

        int defender_wins = 0;
        /* Trial zero checks the decisive matchup with seed 1. */
        for (uint64_t trial = 0; trial <= 256; trial++) {
            int decisive = trial == 0;
            /* Acid triggers lightning retaliation and costs one extra hit. */
            realmrun_combat_stack a = {
                .units = {realmrun_combat_unit_make("Attacker", decisive ? 100 : 2, 4, 0)},
                .count = 1
            };
            realmrun_combat_stack d = {
                .units = {realmrun_combat_unit_make("Stunner", 10000, 1, 0),
                          realmrun_combat_unit_make("FirstStriker", decisive ? 1 : 2, 1, 0)},
                .count = 2
            };
            realmrun_combat_unit_add_token(&a.units[0], REALMRUN_COMBAT_EFFECT_LIGHTNING);
            realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_PARALYZE);
            realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_ACID);
            realmrun_combat_unit_add_token(&d.units[1], REALMRUN_COMBAT_EFFECT_FIRSTSTR);

            realmrun_rng rng;
            realmrun_rng_seed(&rng, decisive ? 1 : trial);
            realmrun_combat_event events[3] = {0};
            realmrun_combat_log log = {events, 3, 0, 0};
            realmrun_combat_result res = {0};
            CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, &rules, &cfg, &rng,
                                             NULL, 0, &log, &res) == REALMRUN_OK);
            CHECK(log.count > 0);
            if (!decisive && events[0].attacker_hit) continue;

            CHECK(log.count == 3 && !log.overflowed);
            CHECK(events[0].round == 1 && events[0].defender_unit == 0);
            CHECK(!events[0].attacker_hit);
            CHECK(events[0].hits_left == 2 && !d.units[0].alive);
            CHECK(events[1].round == 2 && events[1].defender_unit == 1);
            CHECK(!events[1].attacker_hit && events[1].hits_left == 1);
            CHECK(a.units[0].paralyzed_ever == 1 && a.units[0].paralyzed == 0);
            CHECK(res.rounds == 3);
            CHECK(events[2].round == 3 && events[2].defender_unit == 1);
            if (decisive) {
                CHECK(events[2].attacker_hit);
                CHECK(res.outcome == REALMRUN_COMBAT_ATTACKER_WINS);
                CHECK(a.units[0].hits_left == 1);
            } else if (res.outcome == REALMRUN_COMBAT_DEFENDER_WINS) {
                defender_wins++;
            }
        }
        /* Round three is contested after the round-two blow consumes paralysis. */
        CHECK(defender_wins >= 80 && defender_wins <= 176);
    }

    {
        uint8_t buf[REALMRUN_ARM_SIZE] = {0};
        realmrun_arm arm = {0};
        realmrun_combat_unit u = {0};
        put_str(buf, 0xb2, "regenergy");
        CHECK(realmrun_arm_read(buf, sizeof(buf), &arm) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, NULL, &u) == REALMRUN_OK);
        CHECK(!realmrun_combat_unit_has_token(&u, REALMRUN_COMBAT_EFFECT_REGEN));
        put_str(buf, 0xb2, "Regenera");
        CHECK(realmrun_arm_read(buf, sizeof(buf), &arm) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, NULL, &u) == REALMRUN_OK);
        const char *const innate[] = {"Regenera", "Hills", "Forest", "Marsh"};
        for (size_t i = 0; i < sizeof(innate) / sizeof(innate[0]); i++)
            put_str(buf, 0xb2 + 9 * i, innate[i]);
        CHECK(realmrun_arm_read(buf, sizeof(buf), &arm) == REALMRUN_OK);
        CHECK(realmrun_combat_unit_from_arm(&arm, 0, NULL, &u) == REALMRUN_OK);
        u.granted_fly = u.granted_shield = 1;
        CHECK(u.token_count == 4);
        for (int i = 0; i < 4; i++) CHECK(strcmp(u.tokens[i], i == 0 ? REALMRUN_COMBAT_EFFECT_REGEN : innate[i]) == 0);
        CHECK(realmrun_combat_unit_has_token(&u, "fly"));
        CHECK(realmrun_combat_unit_has_token(&u, REALMRUN_COMBAT_EFFECT_SHIELD));
        CHECK(realmrun_combat_unit_has_token(&u, REALMRUN_COMBAT_EFFECT_REGEN));
    }

    {
        realmrun_her paladin = {
            .raw_len = REALMRUN_HER_SIZE, .class_name = "Dragon Slayer", .id = "paladin"
        };
        realmrun_her elf = {
            .raw_len = REALMRUN_HER_SIZE, .class_name = "Dragon", .id = "elf"
        };
        realmrun_combat_unit out = {0};
        CHECK(realmrun_combat_unit_from_her(&paladin, 2, NULL, &out) == REALMRUN_OK);
        CHECK(strcmp(out.race, "human") == 0);
        CHECK(realmrun_combat_unit_from_her(&elf, 2, NULL, &out) == REALMRUN_OK);
        CHECK(strcmp(out.race, "elf") == 0);
    }

    {
        realmrun_rules rules = {0};
        set_pct(&rules.combat.baseparalyzationchance, 100);
        set_pct(&rules.combat.baseacidchance, 100);
        set_pct(&rules.combat.baselightningchance, 100);
        realmrun_codepatch cfg;
        realmrun_codepatch_defaults(&cfg);
        realmrun_combat_stack a = {
            .units = {realmrun_combat_unit_make("Attacker", 2, 3, 0)}, .count = 1
        };
        realmrun_combat_stack d = {
            .units = {realmrun_combat_unit_make("Stunner", 10000, 1, 0),
                      realmrun_combat_unit_make("FirstStriker", 2, 1, 0)}, .count = 2
        };
        realmrun_combat_unit_add_token(&a.units[0], REALMRUN_COMBAT_EFFECT_LIGHTNING);
        realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_PARALYZE);
        realmrun_combat_unit_add_token(&d.units[0], REALMRUN_COMBAT_EFFECT_ACID);
        realmrun_combat_unit_add_token(&d.units[1], REALMRUN_COMBAT_EFFECT_FIRSTSTR);

        /* Lightning kills the stunner in round one. The next blow is unopposed. */
        realmrun_rng rng, expected;
        realmrun_rng_seed(&rng, 1);
        expected = rng;
        CHECK(realmrun_rng_uniform(&expected, 1, 10002) > 2);
        realmrun_combat_result res = {0};
        CHECK(realmrun_combat_resolve_cfg(&a, &d, NULL, &rules, &cfg, &rng,
                                         NULL, 0, NULL, &res) == REALMRUN_OK);
        CHECK(res.rounds == 2 && res.outcome == REALMRUN_COMBAT_DEFENDER_WINS);
        CHECK(!d.units[0].alive && a.units[0].paralyzed_ever == 1);
        CHECK(memcmp(rng.s, expected.s, sizeof(rng.s)) == 0);
    }

    TEST_EXIT();
}
