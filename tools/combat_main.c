/* SPDX-License-Identifier: GPL-3.0-or-later */
/* realmrun-combat [--battle] [--seed N] [--terrain TOK] [--city D] - run a
 * deterministic synthetic battle (T-M5-02b) and print the event log + result.
 *
 * Uses the combat resolver's default modifier pipeline with NEUTRAL PLACEHOLDER
 * formulas (every magnitude is (?), see src/core/combat.h) and no loaded rules,
 * so no [COMBAT] clamps apply. This is a worked example / eyeball check for the
 * resolver skeleton, NOT an L3-parity battle. All units are synthetic; the tool
 * reads no game data. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/combat.h"
#include "../src/core/rng.h"

#define MAX_EVENTS 256

static void build_demo(realmrun_combat_stack *atk, realmrun_combat_stack *def,
                       const char *terrain)
{
    realmrun_combat_stack_init(atk);
    realmrun_combat_stack_init(def);

    /* Attacker: a strong hero + a flyer (holds the `fly` ability token). */
    realmrun_combat_unit hero = realmrun_combat_unit_make("Hero", 6, 28, 1);
    realmrun_combat_unit flyer = realmrun_combat_unit_make("Griffin", 4, 20, 0);
    realmrun_combat_unit_add_token(&flyer, "fly");
    if (terrain && terrain[0]) realmrun_combat_unit_add_token(&flyer, terrain);
    realmrun_combat_stack_add(atk, hero);
    realmrun_combat_stack_add(atk, flyer);

    /* Defender: two plain infantry, one with the battlefield terrain token. */
    realmrun_combat_unit a = realmrun_combat_unit_make("Pikemen", 4, 22, 0);
    realmrun_combat_unit b = realmrun_combat_unit_make("Militia", 3, 18, 0);
    if (terrain && terrain[0]) realmrun_combat_unit_add_token(&a, terrain);
    realmrun_combat_stack_add(def, a);
    realmrun_combat_stack_add(def, b);
}

int main(int argc, char **argv)
{
    uint64_t seed = 1;
    const char *terrain = "";
    int in_city = 0, city_def = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--battle") == 0) {
            continue; /* default mode; accepted for the documented spelling */
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--terrain") == 0 && i + 1 < argc) {
            terrain = argv[++i];
        } else if (strcmp(argv[i], "--city") == 0 && i + 1 < argc) {
            in_city = 1;
            city_def = atoi(argv[++i]);
        } else {
            fprintf(stderr,
                    "usage: realmrun-combat [--battle] [--seed N] [--terrain TOK] [--city D]\n");
            return 2;
        }
    }

    realmrun_combat_stack atk, def;
    build_demo(&atk, &def, terrain);

    realmrun_combat_env env;
    memset(&env, 0, sizeof(env));
    if (terrain[0]) {
        size_t n = strlen(terrain);
        if (n > sizeof(env.terrain) - 1) n = sizeof(env.terrain) - 1;
        memcpy(env.terrain, terrain, n);
        env.terrain[n] = '\0';
    }
    env.in_city = in_city;
    env.city_defence = city_def;

    realmrun_rng rng;
    realmrun_rng_seed(&rng, seed);

    realmrun_combat_event events[MAX_EVENTS];
    realmrun_combat_log log = {events, MAX_EVENTS, 0, 0};
    realmrun_combat_result res;

    realmrun_err e = realmrun_combat_resolve(&atk, &def, &env, NULL, &rng, NULL, 0, &log, &res);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-combat: resolve failed (%s)\n", realmrun_strerror(e));
        return 1;
    }

    printf("battle: seed=%llu terrain=%s%s (placeholder formulas, no .rul clamps)\n",
           (unsigned long long)seed, terrain[0] ? terrain : "(open)",
           in_city ? " [city]" : "");
    for (size_t i = 0; i < log.count; i++) {
        const realmrun_combat_event *ev = &events[i];
        const realmrun_combat_stack *ls = ev->loser_side ? &def : &atk;
        const char *lname = ls->units[ev->loser_unit].name;
        printf("  r%-3u A#%u vs D#%u -> %s loses a hit: %s now %u\n", ev->round,
               ev->attacker_unit, ev->defender_unit,
               ev->loser_side ? "defender" : "attacker", lname[0] ? lname : "?",
               ev->hits_left);
    }
    if (log.overflowed) printf("  ... (log buffer full; later strikes resolved but not shown)\n");

    printf("result: %s in %u rounds; survivors A=%d D=%d\n",
           res.outcome == REALMRUN_COMBAT_ATTACKER_WINS ? "ATTACKER wins" : "DEFENDER wins",
           res.rounds, res.attacker_survivors, res.defender_survivors);
    return 0;
}
