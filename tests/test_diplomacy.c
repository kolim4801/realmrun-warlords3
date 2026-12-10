/* SPDX-License-Identifier: GPL-3.0-or-later */
/* L1 tests for the VANILLA per-pair diplomacy state + disposition update
 * (T-M5-04a, diplomacy half of MASTER-PLAN T-M5-04), reimplemented from
 * FORMATS §"Disposition update" + the ire-band row. Each term is asserted in
 * isolation, then the clamp, the allied -100 dominance, the 9 ire-band edges,
 * the state transitions, determinism and NULL-safety. All fixtures synthetic --
 * no gamedata, no original numbers (the coefficients are reimplemented from the
 * spec prose; every (?) choice is the documented default, logged in HANDOFF). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

#include "../src/core/codepatch.h"
#include "../src/core/diplomacy.h"

/* ------------------------------------------------------------------ */
/* each term alone                                                     */
/* ------------------------------------------------------------------ */

static void test_terms(void)
{
    /* linked cities: +1 each, floor at 0. */
    CHECK(realmrun_diplo_term_linked_cities(0) == 0);
    CHECK(realmrun_diplo_term_linked_cities(3) == 3);
    CHECK(realmrun_diplo_term_linked_cities(-4) == 0);

    /* preferred-side-dead cities: +4 each. */
    CHECK(realmrun_diplo_term_pref_dead(0) == 0);
    CHECK(realmrun_diplo_term_pref_dead(2) == 8);

    /* war +10, allied -100, offer -5. */
    CHECK(realmrun_diplo_term_war(1) == 10);
    CHECK(realmrun_diplo_term_war(0) == 0);
    CHECK(realmrun_diplo_term_allied(1) == -100);
    CHECK(realmrun_diplo_term_allied(0) == 0);
    CHECK(realmrun_diplo_term_alliance_offered(1) == -5);
    CHECK(realmrun_diplo_term_alliance_offered(0) == 0);

    /* per ally A of M: -5 if S also allied with A, +5 if S at war with A, else 0. */
    CHECK(realmrun_diplo_term_ally_of_target(1, 0) == -5);
    CHECK(realmrun_diplo_term_ally_of_target(0, 1) == 5);
    CHECK(realmrun_diplo_term_ally_of_target(0, 0) == 0);

    /* treachery direct +10 each. */
    CHECK(realmrun_diplo_term_treachery_direct(0) == 0);
    CHECK(realmrun_diplo_term_treachery_direct(3) == 30);
    CHECK(realmrun_diplo_term_treachery_direct(-1) == 0);

    /* treachery against a third side: +10 allied, +5 peace, +1 war, per event. */
    CHECK(realmrun_diplo_term_treachery_third(2, REALMRUN_DIPLO_ALLIED) == 20);
    CHECK(realmrun_diplo_term_treachery_third(2, REALMRUN_DIPLO_PEACE) == 10);
    CHECK(realmrun_diplo_term_treachery_third(2, REALMRUN_DIPLO_WAR) == 2);
    CHECK(realmrun_diplo_term_treachery_third(0, REALMRUN_DIPLO_ALLIED) == 0);

    /* bribery: amount/divisor, /50 default (0 or negative divisor -> default). */
    CHECK(realmrun_diplo_term_bribery(100, 50) == 2);
    CHECK(realmrun_diplo_term_bribery(149, 50) == 2); /* integer floor */
    CHECK(realmrun_diplo_term_bribery(650, REALMRUN_DIPLO_BRIBE_DIV_ALT) == 50);
    CHECK(realmrun_diplo_term_bribery(100, 0) == 2);   /* <=0 divisor -> /50 */
    CHECK(realmrun_diplo_term_bribery(0, 50) == 0);
    CHECK(realmrun_diplo_term_bribery(-500, 50) == 0);

    /* razing: +5 each if allied, +20 otherwise. */
    CHECK(realmrun_diplo_term_razing(3, 1) == 15);
    CHECK(realmrun_diplo_term_razing(3, 0) == 60);
    CHECK(realmrun_diplo_term_razing(0, 0) == 0);

    /* heroes: +5 per hero the other side has MORE (never negative). */
    CHECK(realmrun_diplo_term_heroes(2) == 10);
    CHECK(realmrun_diplo_term_heroes(0) == 0);
    CHECK(realmrun_diplo_term_heroes(-3) == 0);

    /* armies: +5 per FULL 5 armies more. */
    CHECK(realmrun_diplo_term_armies(4) == 0);
    CHECK(realmrun_diplo_term_armies(5) == 5);
    CHECK(realmrun_diplo_term_armies(12) == 10);
    CHECK(realmrun_diplo_term_armies(-7) == 0);

    /* permanent bias: added verbatim (may be negative). */
    CHECK(realmrun_diplo_term_bias(7) == 7);
    CHECK(realmrun_diplo_term_bias(-3) == -3);

    /* city preference terms. */
    CHECK(realmrun_diplo_term_city_prefers_other(2) == 10);
    CHECK(realmrun_diplo_term_city_prefers_target_other_owner(2) == 10);
    CHECK(realmrun_diplo_term_city_pref_owner_is_ally(2) == 4);
    CHECK(realmrun_diplo_term_city_prefers_other(0) == 0);
}

/* ------------------------------------------------------------------ */
/* clamp                                                               */
/* ------------------------------------------------------------------ */

static void test_clamp(void)
{
    CHECK(realmrun_diplo_clamp(-5) == 0);
    CHECK(realmrun_diplo_clamp(0) == 0);
    CHECK(realmrun_diplo_clamp(50) == 50);
    CHECK(realmrun_diplo_clamp(100) == 100);
    CHECK(realmrun_diplo_clamp(150) == 100);
    CHECK(realmrun_diplo_clamp(-1000) == 0);
}

/* ------------------------------------------------------------------ */
/* ire bands: < 5, <10, <15, <20, <30, <40, <60, <90, >=90 (0..8)       */
/* ------------------------------------------------------------------ */

static void test_bands(void)
{
    /* interior sample per band */
    CHECK(realmrun_diplo_band(0) == 0);
    CHECK(realmrun_diplo_band(7) == 1);
    CHECK(realmrun_diplo_band(12) == 2);
    CHECK(realmrun_diplo_band(17) == 3);
    CHECK(realmrun_diplo_band(25) == 4);
    CHECK(realmrun_diplo_band(35) == 5);
    CHECK(realmrun_diplo_band(50) == 6);
    CHECK(realmrun_diplo_band(70) == 7);
    CHECK(realmrun_diplo_band(100) == 8);

    /* every band edge: just below -> lower band, at the threshold -> next. */
    CHECK(realmrun_diplo_band(4) == 0);  CHECK(realmrun_diplo_band(5) == 1);
    CHECK(realmrun_diplo_band(9) == 1);  CHECK(realmrun_diplo_band(10) == 2);
    CHECK(realmrun_diplo_band(14) == 2); CHECK(realmrun_diplo_band(15) == 3);
    CHECK(realmrun_diplo_band(19) == 3); CHECK(realmrun_diplo_band(20) == 4);
    CHECK(realmrun_diplo_band(29) == 4); CHECK(realmrun_diplo_band(30) == 5);
    CHECK(realmrun_diplo_band(39) == 5); CHECK(realmrun_diplo_band(40) == 6);
    CHECK(realmrun_diplo_band(59) == 6); CHECK(realmrun_diplo_band(60) == 7);
    CHECK(realmrun_diplo_band(89) == 7); CHECK(realmrun_diplo_band(90) == 8);

    /* out of range clamps into the end bands. */
    CHECK(realmrun_diplo_band(-10) == 0);
    CHECK(realmrun_diplo_band(999) == 8);
}

/* ------------------------------------------------------------------ */
/* state transitions                                                   */
/* ------------------------------------------------------------------ */

static void test_transitions(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);

    /* fresh = peace, no offers. */
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);

    /* declare war -> symmetric. */
    realmrun_diplo_declare_war(&st, 1, 2);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_WAR);
    CHECK(realmrun_diplo_relation_of(&st, 2, 1) == REALMRUN_DIPLO_WAR);

    /* make peace -> symmetric. */
    realmrun_diplo_make_peace(&st, 1, 2);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_relation_of(&st, 2, 1) == REALMRUN_DIPLO_PEACE);

    /* offer alliance is directional. */
    realmrun_diplo_offer_alliance(&st, 1, 2);
    CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 1);
    CHECK(realmrun_diplo_offer_pending(&st, 2, 1) == 0);

    /* ally -> symmetric allied + both offers cleared. */
    realmrun_diplo_ally(&st, 1, 2);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_ALLIED);
    CHECK(realmrun_diplo_relation_of(&st, 2, 1) == REALMRUN_DIPLO_ALLIED);
    CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);

    /* declaring war again clears a fresh pending offer both ways. */
    realmrun_diplo_make_peace(&st, 1, 2);
    realmrun_diplo_offer_alliance(&st, 1, 2);
    realmrun_diplo_offer_alliance(&st, 2, 1);
    realmrun_diplo_declare_war(&st, 1, 2);
    CHECK(realmrun_diplo_offer_pending(&st, 1, 2) == 0);
    CHECK(realmrun_diplo_offer_pending(&st, 2, 1) == 0);

    /* a==b is a no-op (never allies a side with itself). */
    realmrun_diplo_ally(&st, 3, 3);
    CHECK(realmrun_diplo_relation_of(&st, 3, 3) == REALMRUN_DIPLO_PEACE);
}

/* T-M6-03e: the directional peace-offer flag + the transitions that clear it. */
static void test_peace_offer(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);

    /* fresh = no peace offers. */
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 0);

    /* offer_peace is directional, independent of relation. */
    realmrun_diplo_declare_war(&st, 1, 2);
    realmrun_diplo_offer_peace(&st, 1, 2);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 1);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 0);
    /* an alliance offer and a peace offer are independent flags. */
    realmrun_diplo_offer_alliance(&st, 2, 1);
    CHECK(realmrun_diplo_offer_pending(&st, 2, 1) == 1);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 0);

    /* accept_peace -> PEACE both ways, clears BOTH peace offers and BOTH
     * alliance offers. */
    realmrun_diplo_accept_peace(&st, 1, 2);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_relation_of(&st, 2, 1) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 0);
    CHECK(realmrun_diplo_offer_pending(&st, 2, 1) == 0);

    /* declare_war clears a fresh pending peace offer both ways. */
    realmrun_diplo_offer_peace(&st, 1, 2);
    realmrun_diplo_offer_peace(&st, 2, 1);
    realmrun_diplo_declare_war(&st, 1, 2);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 2, 1) == 0);

    /* make_peace also clears a fresh pending peace offer both ways. */
    realmrun_diplo_offer_peace(&st, 1, 2);
    realmrun_diplo_make_peace(&st, 1, 2);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);

    /* ally clears a fresh pending peace offer both ways too. */
    realmrun_diplo_declare_war(&st, 1, 2);
    realmrun_diplo_offer_peace(&st, 1, 2);
    realmrun_diplo_ally(&st, 1, 2);
    CHECK(realmrun_diplo_relation_of(&st, 1, 2) == REALMRUN_DIPLO_ALLIED);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 2) == 0);

    /* s==m and out-of-range/NULL are no-ops. */
    realmrun_diplo_offer_peace(&st, 3, 3);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 3, 3) == 0);
    realmrun_diplo_offer_peace(&st, -1, 2);
    realmrun_diplo_offer_peace(&st, 1, 99);
    realmrun_diplo_offer_peace(NULL, 1, 2);
    realmrun_diplo_accept_peace(NULL, 1, 2);
    CHECK(realmrun_diplo_peace_offer_pending(NULL, 1, 2) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&st, -1, 2) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(&st, 1, 99) == 0);
}

/* ------------------------------------------------------------------ */
/* full update: individual terms wired into the sum                    */
/* ------------------------------------------------------------------ */

static void test_update_state_terms(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_init(&st, 4);

    /* peace, nothing else -> start value 0. */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == REALMRUN_DIPLO_START_DEFAULT);

    /* war -> +10. */
    realmrun_diplo_declare_war(&st, 1, 2);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 10);

    /* offer from S->M (-5) added onto war (+10) = 5. */
    realmrun_diplo_make_peace(&st, 1, 2);
    realmrun_diplo_declare_war(&st, 1, 2);
    /* offer is cleared by declare_war; re-offer after. */
    st.offered[1][2] = 1;
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 5);

    /* ally of M term: side 3 allied with M(2); S(1) at war with 3 -> +5. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 3, 2);
    realmrun_diplo_declare_war(&st, 1, 3);
    /* S(1)-M(2) still peace (0). ally-of-target adds +5. */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 5);
    /* now make S allied with the ally 3 -> -5 instead of +5. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 3, 2);
    realmrun_diplo_ally(&st, 1, 3);
    /* S(1)-M(2): ally-of-target -5, but 1 and 2 are not directly related.
     * 1 allied 3, 3 allied 2; 1-2 stays peace. So only the -5, clamps to 0. */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);
}

/* Each of the six F-01 direction-bug terms is asserted in BOTH directions:
 * VANILLA (default) reads the misdeed S did TO M; CORRECTED reads M's toward S. */
static void test_update_event_terms(void)
{
    realmrun_diplo_state st;

    /* --- treachery direct --- */
    /* VANILLA: S(1)'s own treachery toward M(2) raises d(1->2); CORRECTED ignores it. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 1, 2);
    realmrun_diplo_record_treachery(&st, 1, 2);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 20);  /* vanilla */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);   /* corrected */
    /* mirror: M(2) betrays S(1) -> CORRECTED +20, VANILLA 0. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 2, 1);
    realmrun_diplo_record_treachery(&st, 2, 1);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);   /* vanilla */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 20);  /* corrected */

    /* --- treachery vs a third side T(3): weighted by the ACTING side's relation
     * to T (vanilla acts on S, corrected on M) (?) mirror. --- */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 1, 3);                     /* S betrayed T, peace */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 5);  /* vanilla +5 */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);  /* corrected reads M's */
    /* S at war with T -> vanilla +1. */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_VANILLA);
    realmrun_diplo_declare_war(&st, 1, 3);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 1);

    /* --- bribery: VANILLA subtracts floor(bribe[S][M] / 50); CORRECTED subtracts
     * floor(bribe[M][S] / 50). Start at war (+10) so the -2 reduction is visible. --- */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);                          /* +10 */
    realmrun_diplo_record_bribe(&st, 1, 2, 130);                    /* 130/50 = 2 */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 8);  /* vanilla: 10 - 2 */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 10); /* corrected: 10 - 0 */
    realmrun_diplo_record_bribe(&st, 2, 1, 130);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 8);  /* corrected: 10 - 2 */

    /* --- razing (not allied): VANILLA reads cities S razed of M's; CORRECTED
     * reads cities M razed of S's. 2 cities -> +40. (?) mirror. --- */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_razing(&st, 1, 2, 2);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 40); /* vanilla */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);  /* corrected */

    /* --- permanent bias: VANILLA uses M's own bias[m][s]; CORRECTED uses S's
     * bias[s][m] (FORMATS pins this one). --- */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 2, 1, 15);                        /* M's bias toward S */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 15); /* vanilla uses M's */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 1, 2, 15);                        /* S's bias toward M */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);  /* vanilla ignores S's */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 15);
}

static void test_update_snapshot_terms(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_snapshot snap;
    realmrun_diplo_init(&st, 4);
    memset(&snap, 0, sizeof snap);
    snap.side_count = 4;

    /* non-directional map terms (S=1,M=2): linked +3, pref-dead +4,
     * prefer-other +5, prefer-target +5, pref-owner-ally +2 = 19. */
    snap.linked_cities[1][2] = 3;                       /* +3 */
    snap.cities_pref_dead[1][2] = 1;                    /* +4 */
    snap.cities_prefer_other[1][2] = 1;                 /* +5 */
    snap.cities_prefer_target_other_owner[1][2] = 1;    /* +5 */
    snap.cities_pref_owner_is_target_ally[1][2] = 1;    /* +2 */
    /* hero/army are F-01 direction-bug terms (?) mirror: M(2) has 2 heroes and
     * 7 armies more than S(1). */
    snap.hero_count[1] = 1; snap.hero_count[2] = 3;     /* diff +2 -> +10 */
    snap.army_count[1] = 3; snap.army_count[2] = 10;    /* diff +7 -> +5 */

    /* VANILLA d(1->2): hero/army read S-minus-M (negative -> 0); only the 19
     * non-directional terms count. */
    CHECK(realmrun_diplo_update_pair(&st, &snap, 1, 2, NULL) == 19);
    /* CORRECTED d(1->2): M outnumbers S -> +10 heroes +5 armies on top of 19. */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, &snap, 1, 2, NULL) == 19 + 10 + 5);

    /* the hero/army mirror on d(2->1) (no non-directional terms set for [2][1]):
     * VANILLA credits +10/+5 (S=2 outnumbers M=1), CORRECTED flips it to 0. */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_VANILLA);
    CHECK(realmrun_diplo_update_pair(&st, &snap, 2, 1, NULL) == 15);
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, &snap, 2, 1, NULL) == 0);
}

/* ------------------------------------------------------------------ */
/* clamp in the real update + allied -100 dominance                    */
/* ------------------------------------------------------------------ */

static void test_update_clamp_and_allied(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_snapshot snap;

    /* pile positive terms over 100 -> clamps to 100. (vanilla razing reads the
     * cities S razed of M's, so record 1->2.) */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);       /* +10 */
    realmrun_diplo_record_razing(&st, 1, 2, 10); /* +200 */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 100);

    /* allied -100 dominates: even with big positive map terms the result is 0. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 1, 2);              /* -100, and relation allied */
    memset(&snap, 0, sizeof snap);
    snap.side_count = 4;
    snap.linked_cities[1][2] = 50;               /* +50 */
    snap.cities_prefer_other[1][2] = 5;          /* +25 */
    CHECK(realmrun_diplo_update_pair(&st, &snap, 1, 2, NULL) == 0);

    /* razing WHILE allied uses the +5 (not +20) rate. -100 + 3*5 = -85 -> 0.
     * (vanilla razing reads 1->2.) */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 1, 2);
    realmrun_diplo_record_razing(&st, 1, 2, 3);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);
    /* confirm the stored value matches. */
    CHECK(realmrun_diplo_disposition(&st, 1, 2) == 0);
}

/* ------------------------------------------------------------------ */
/* overflow / UB boundaries: counters saturate, terms clamp, ire 100    */
/* ------------------------------------------------------------------ */

static void test_overflow_saturation(void)
{
    realmrun_diplo_state st;
    realmrun_diplo_snapshot snap;

    /* bribe total saturates at LONG_MAX (no signed overflow); the /50 term then
     * clamps and subtracts from sum, clamping ire at 0 without underflow. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);
    realmrun_diplo_record_bribe(&st, 1, 2, LONG_MAX);
    realmrun_diplo_record_bribe(&st, 1, 2, 1);     /* LONG_MAX + 1 -> stays LONG_MAX */
    CHECK(st.bribe[1][2] == LONG_MAX);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 0);

    /* razed counter saturates at INT_MAX; the term then clamps. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_razing(&st, 1, 2, INT_MAX);
    realmrun_diplo_record_razing(&st, 1, 2, 1);    /* INT_MAX + 1 -> stays INT_MAX */
    CHECK(st.razed[1][2] == INT_MAX);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 100);

    /* treachery counter increment is guarded (no signed overflow at INT_MAX). */
    realmrun_diplo_init(&st, 4);
    st.treachery[1][2] = INT_MAX;
    realmrun_diplo_record_treachery(&st, 1, 2);    /* stays INT_MAX */
    CHECK(st.treachery[1][2] == INT_MAX);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 100);

    /* review fix: realistic terms cancel exactly before the final clamp:
     * 150 direct treacheries (+1500) and M's bias -1000 -> clamp(500) = 100,
     * and bias -1495 -> 5. */
    realmrun_diplo_init(&st, 4);
    for (int i = 0; i < 150; i++) {
        realmrun_diplo_record_treachery(&st, 1, 2);
    }
    realmrun_diplo_set_bias(&st, 2, 1, -1000);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 100);
    realmrun_diplo_set_bias(&st, 2, 1, -1495);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 5);

    /* huge permanent bias -> the term clamps (vanilla uses M's bias[2][1]). */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 2, 1, INT_MAX);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 100);

    /* huge snapshot counts: the hero/army diff is taken wide and every term
     * clamps, so neither direction overflows -> ire 100. */
    realmrun_diplo_init(&st, 4);
    memset(&snap, 0, sizeof snap);
    snap.side_count = 4;
    snap.hero_count[1] = INT_MIN; snap.hero_count[2] = INT_MAX;  /* diff can't fit int */
    snap.army_count[1] = INT_MIN; snap.army_count[2] = INT_MAX;
    snap.linked_cities[1][2] = INT_MAX;
    snap.cities_pref_dead[1][2] = INT_MAX;
    CHECK(realmrun_diplo_update_pair(&st, &snap, 1, 2, NULL) == 100); /* vanilla */
    realmrun_diplo_set_direction(&st, REALMRUN_DIPLO_DIR_CORRECTED);
    CHECK(realmrun_diplo_update_pair(&st, &snap, 1, 2, NULL) == 100); /* corrected */
}

/* ------------------------------------------------------------------ */
/* W3CP F-01 / F-02 (12b, "Warlords III Code Patch by trixy")          */
/* ------------------------------------------------------------------ */

static void test_w3cp_12b_f01_f02(void)
{
    realmrun_diplo_state st, st_off, st_grp;
    realmrun_diplo_snapshot snap;
    realmrun_codepatch cfg_on, cfg_master_off, cfg_grp_off;

    realmrun_codepatch_defaults(&cfg_on);
    CHECK(realmrun_codepatch_enabled(&cfg_on, REALMRUN_CODEPATCH_F01) == 1);
    CHECK(realmrun_codepatch_enabled(&cfg_on, REALMRUN_CODEPATCH_F02) == 1);

    realmrun_codepatch_defaults(&cfg_master_off);
    cfg_master_off.master = 0;
    CHECK(realmrun_codepatch_enabled(&cfg_master_off, REALMRUN_CODEPATCH_F01) == 0);
    CHECK(realmrun_codepatch_enabled(&cfg_master_off, REALMRUN_CODEPATCH_F02) == 0);

    realmrun_codepatch_defaults(&cfg_grp_off);
    cfg_grp_off.group[REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS] = 0;
    CHECK(realmrun_codepatch_enabled(&cfg_grp_off, REALMRUN_CODEPATCH_F01) == 0);
    CHECK(realmrun_codepatch_enabled(&cfg_grp_off, REALMRUN_CODEPATCH_F02) == 0);

    /* (1) cfg == NULL, codepatch_fixes == off, or codepatch.diplomacy-bugs == off
     * preserves exact vanilla inverted indexing (observer, subject) and leaves
     * permanent bias untouched by bribery. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);          /* +10 */
    realmrun_diplo_record_treachery(&st, 1, 2);     /* vanilla: +10 on d(1->2) */
    realmrun_diplo_record_bribe(&st, 2, 1, 2500);   /* subject(2) bribed observer(1) */
    realmrun_diplo_set_bias(&st, 1, 2, 7);          /* observer's bias toward subject */
    realmrun_diplo_set_bias(&st, 2, 1, 4);          /* subject's bias toward observer */
    st_off = st;
    st_grp = st;

    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, NULL) == 24);
    CHECK(realmrun_diplo_update_pair(&st_off, NULL, 1, 2, &cfg_master_off) == 24);
    CHECK(realmrun_diplo_update_pair(&st_grp, NULL, 1, 2, &cfg_grp_off) == 24);
    CHECK(st.bias[1][2] == 7 && st_off.bias[1][2] == 7 && st_grp.bias[1][2] == 7);

    /* (2) With REALMRUN_CODEPATCH_F01 enabled, subject betraying observer adds
     * +10 * treachery[subject][observer] to ire[observer][subject] while observer
     * betraying subject adds 0. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 2, 1);     /* subject(2) betrayed observer(1) */
    realmrun_diplo_record_treachery(&st, 2, 1);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 20);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 2, 1, &cfg_on) == 0);

    /* (3) Subject betraying third side `other` (3) adds +10 * count (if observer
     * is allied with other), +5 * count (peace), or +1 * count (war) to
     * ire[observer][subject], while observer betraying other adds 0. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 2, 3);
    realmrun_diplo_record_treachery(&st, 2, 3);     /* count = 2 */
    /* observer(1) at peace with other(3) -> +5 * 2 = 10 */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 10);
    /* observer(1) allied with other(3) -> +10 * 2 = 20 */
    realmrun_diplo_ally(&st, 1, 3);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 20);
    /* observer(1) at war with other(3) -> +1 * 2 = 2 */
    realmrun_diplo_declare_war(&st, 1, 3);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 2);
    /* observer(1) betraying other(3) adds 0 to ire[1][2] */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 1, 3);
    realmrun_diplo_record_treachery(&st, 1, 3);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 0);

    /* (4) Subject bribing observer reduces ire[observer][subject] by
     * floor(bribe[subject][observer] / 50) (and /13 via term helper). */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 2, 1);     /* +10 */
    realmrun_diplo_record_treachery(&st, 2, 1);     /* +10 -> 20 */
    realmrun_diplo_record_bribe(&st, 2, 1, 150);    /* -floor(150/50) = -3, <1000 so F-02 step=0 */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 17);
    /* observer bribing subject does NOT reduce observer's ire toward subject */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_treachery(&st, 2, 1);     /* +10 */
    realmrun_diplo_record_bribe(&st, 1, 2, 150);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 10);
    CHECK(realmrun_diplo_term_bribery(130, REALMRUN_DIPLO_BRIBE_DIV_ALT) == 10);

    /* (5) Subject razing observer's cities adds +5 * razed[subject][observer]
     * (allied) or +20 * razed[subject][observer] (non-allied) to ire[observer][subject]. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_razing(&st, 2, 1, 2);     /* non-allied: +40 */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 40);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 2, 1, &cfg_on) == 0);
    /* allied: -100 + 5 * 22 = +10 */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_ally(&st, 1, 2);
    realmrun_diplo_record_razing(&st, 2, 1, 22);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 10);

    /* (6) Stronger hero/army counts add +5 * (heroes[subject] - heroes[observer])
     * when heroes[subject] > heroes[observer] and
     * +5 * floor((armies[subject] - armies[observer]) / 5) when
     * armies[subject] > armies[observer]. */
    realmrun_diplo_init(&st, 4);
    memset(&snap, 0, sizeof(snap));
    snap.side_count = 4;
    snap.hero_count[1] = 1; snap.hero_count[2] = 4; /* subject has +3 heroes -> +15 */
    snap.army_count[1] = 2; snap.army_count[2] = 14;/* subject has +12 armies -> +10 */
    CHECK(realmrun_diplo_update_pair(&st, &snap, 1, 2, &cfg_on) == 25);
    CHECK(realmrun_diplo_update_pair(&st, &snap, 2, 1, &cfg_on) == 0);

    /* (7) Permanent bias reads signed i8(bias_word[observer][subject] & 0xFF). */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_declare_war(&st, 1, 2);          /* +10 */
    /* Pack an arbitrary high byte (0x0300) with signed low byte -4 (0xFC): */
    realmrun_diplo_set_bias(&st, 1, 2, (int)(int16_t)0xFCFCu);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == -4);
    /* Use F-01 direction with 0 bribes: 10 + (-4) = 6 (Wait: with F-02 on and
     * bribe=0, keep steps=0 in high byte so F-02 delta is 0: 0xFFFC has hi=-1 ->
     * old_steps=~(-1)=0, low byte=-4). */
    realmrun_diplo_set_bias(&st, 1, 2, (int)(int16_t)0xFFFCu);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == -4);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 0);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on) == 6);

    /* (8) With F-02 active, cumulative bribe[subject][observer] = 2500 records
     * 2 applied steps (floor(2500 / 1000)) in the high byte of
     * bias_word[observer][subject] (~steps when low byte < 0) and subtracts 2
     * from the signed low byte perm_bias[observer][subject]; a subsequent update
     * at bribe = 2500 applies delta_steps = 0 (idempotent), while raising to
     * 3000 subtracts 1 more. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 1, 2, 1);          /* initial perm_bias = +1, steps = 0 */
    realmrun_diplo_record_bribe(&st, 2, 1, 2500);   /* new_steps = 2 -> perm_bias = 1 - 2 = -1 */
    (void)realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == -1);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 2);
    /* low byte is -1 (< 0), so high byte stores bitwise-inverted ~2 = 0xFD */
    CHECK((((unsigned int)st.bias[1][2] >> 8) & 0xFFu) == (unsigned int)(uint8_t)(~2));

    /* Subsequent update at bribe = 2500 applies delta_steps = 0 (idempotent) */
    (void)realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == -1);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 2);

    /* Raising cumulative bribe to 3000 (+500) subtracts 1 more -> perm_bias = -2, steps = 3 */
    realmrun_diplo_record_bribe(&st, 2, 1, 500);
    CHECK(st.bribe[2][1] == 3000);
    (void)realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == -2);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 3);
    CHECK((((unsigned int)st.bias[1][2] >> 8) & 0xFFu) == (unsigned int)(uint8_t)(~3));

    /* Also verify positive low-byte encoding (when new_bias >= 0, high byte is +steps) */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 1, 2, 5);
    realmrun_diplo_record_bribe(&st, 2, 1, 2500);   /* 5 - 2 = +3 >= 0 */
    (void)realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == 3);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 2);
    CHECK((((unsigned int)st.bias[1][2] >> 8) & 0xFFu) == 2u);

    /* 66000 gp would wrap to 464 gp in 16 bits, yielding zero steps. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_record_bribe(&st, 2, 1, 65000);
    realmrun_diplo_record_bribe(&st, 2, 1, 1000);
    (void)realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 65);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == -65);

    /* Thirty more steps from -100 saturate the signed low byte. */
    realmrun_diplo_init(&st, 4);
    realmrun_diplo_set_bias(&st, 1, 2, -100);
    realmrun_diplo_record_bribe(&st, 2, 1, 30000);
    (void)realmrun_diplo_update_pair(&st, NULL, 1, 2, &cfg_on);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 2) == 30);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 2) == INT8_MIN);

    /* (9) realmrun_diplo_update_all recomputes all 8x8 ordered pairs 0..7 x 0..7
     * and clamps ire[observer][subject] to [0, 100]. */
    realmrun_diplo_init(&st, REALMRUN_DIPLO_MAX_SIDES);
    for (int s = 0; s < REALMRUN_DIPLO_MAX_SIDES; s++) {
        for (int m = 0; m < REALMRUN_DIPLO_MAX_SIDES; m++) {
            if (s == m) {
                continue;
            }
            if ((s + m) % 2 == 0) {
                /* Push raw sum > 100 via razing so it clamps at 100 */
                realmrun_diplo_record_razing(&st, m, s, 8); /* +160 -> 100 */
            } else {
                /* Push raw sum < 0 via negative permanent bias so it clamps at 0 */
                realmrun_diplo_set_bias(&st, s, m, -25);
            }
        }
    }
    realmrun_diplo_update_all(&st, NULL, &cfg_on);
    for (int s = 0; s < REALMRUN_DIPLO_MAX_SIDES; s++) {
        for (int m = 0; m < REALMRUN_DIPLO_MAX_SIDES; m++) {
            int d = realmrun_diplo_disposition(&st, s, m);
            CHECK(d >= REALMRUN_DIPLO_MIN && d <= REALMRUN_DIPLO_MAX);
            if (s == m) {
                CHECK(d == 0);
            } else if ((s + m) % 2 == 0) {
                CHECK(d == 100);
            } else {
                CHECK(d == 0);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* cfg gating (vanilla when off/NULL) + determinism                    */
/* ------------------------------------------------------------------ */

static void test_cfg_ignored_and_determinism(void)
{
    realmrun_diplo_state a, b, c;
    realmrun_codepatch cfg_on, cfg_off;

    realmrun_codepatch_defaults(&cfg_on);   /* master on, diplomacy-bugs on */
    realmrun_codepatch_defaults(&cfg_off);
    cfg_off.master = 0;

    realmrun_diplo_init(&a, 5);
    realmrun_diplo_declare_war(&a, 1, 2);
    realmrun_diplo_record_treachery(&a, 2, 1);
    realmrun_diplo_record_bribe(&a, 2, 1, 200);
    b = a;
    c = a;

    /* cfg_off and NULL both give vanilla (10); cfg_on gives F-01 corrected (10 + 10 - 4 = 16). */
    int with_on  = realmrun_diplo_update_pair(&a, NULL, 1, 2, &cfg_on);
    int with_off = realmrun_diplo_update_pair(&b, NULL, 1, 2, &cfg_off);
    int with_nul = realmrun_diplo_update_pair(&c, NULL, 1, 2, NULL);
    CHECK(with_off == 10);
    CHECK(with_off == with_nul);
    CHECK(with_on == 16);

    /* determinism: same inputs -> same output, repeatedly, and across a copy. */
    for (int i = 0; i < 100; i++) {
        CHECK(realmrun_diplo_update_pair(&b, NULL, 1, 2, NULL) == with_nul);
        CHECK(realmrun_diplo_update_pair(&a, NULL, 1, 2, &cfg_on) == with_on);
    }

    /* update_all fills the whole table deterministically and agrees with the
     * per-pair call. */
    realmrun_diplo_state all;
    all = b;
    realmrun_diplo_update_all(&all, NULL, NULL);
    CHECK(realmrun_diplo_disposition(&all, 1, 2) == with_nul);
    CHECK(realmrun_diplo_disposition(&all, 2, 1) ==
          realmrun_diplo_update_pair(&b, NULL, 2, 1, NULL));
}

/* ------------------------------------------------------------------ */
/* NULL-safety + out-of-range ids                                      */
/* ------------------------------------------------------------------ */

static void test_null_and_range(void)
{
    realmrun_diplo_state st;

    /* NULL state: every function tolerates it. */
    realmrun_diplo_init(NULL, 4);
    realmrun_diplo_declare_war(NULL, 0, 1);
    realmrun_diplo_make_peace(NULL, 0, 1);
    realmrun_diplo_ally(NULL, 0, 1);
    realmrun_diplo_offer_alliance(NULL, 0, 1);
    realmrun_diplo_offer_peace(NULL, 0, 1);
    realmrun_diplo_accept_peace(NULL, 0, 1);
    realmrun_diplo_record_treachery(NULL, 0, 1);
    realmrun_diplo_record_bribe(NULL, 0, 1, 10);
    realmrun_diplo_record_razing(NULL, 0, 1, 1);
    realmrun_diplo_set_bias(NULL, 0, 1, 5);
    realmrun_diplo_update_all(NULL, NULL, NULL);
    CHECK(realmrun_diplo_relation_of(NULL, 0, 1) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_offer_pending(NULL, 0, 1) == 0);
    CHECK(realmrun_diplo_peace_offer_pending(NULL, 0, 1) == 0);
    CHECK(realmrun_diplo_update_pair(NULL, NULL, 0, 1, NULL) == 0);
    CHECK(realmrun_diplo_disposition(NULL, 0, 1) == 0);
    CHECK(realmrun_diplo_perm_bias(NULL, 0, 1) == 0);
    CHECK(realmrun_diplo_bias_steps(NULL, 0, 1) == 0);

    /* out-of-range ids: no crash, documented returns. */
    realmrun_diplo_init(&st, 4);
    CHECK(realmrun_diplo_relation_of(&st, -1, 2) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_relation_of(&st, 2, 99) == REALMRUN_DIPLO_PEACE);
    CHECK(realmrun_diplo_update_pair(&st, NULL, 2, 2, NULL) == 0);  /* s==m */
    CHECK(realmrun_diplo_update_pair(&st, NULL, 0, 7, NULL) == 0);  /* 7 >= side_count */
    CHECK(realmrun_diplo_disposition(&st, 1, 1) == 0);
    CHECK(realmrun_diplo_perm_bias(&st, 1, 1) == 0);
    CHECK(realmrun_diplo_bias_steps(&st, 1, 1) == 0);

    /* init clamps side_count into range. */
    realmrun_diplo_init(&st, 0);
    CHECK(st.side_count == 1);
    realmrun_diplo_init(&st, 999);
    CHECK(st.side_count == REALMRUN_DIPLO_MAX_SIDES);
}

int main(void)
{
    test_terms();
    test_clamp();
    test_bands();
    test_transitions();
    test_peace_offer();
    test_update_state_terms();
    test_update_event_terms();
    test_update_snapshot_terms();
    test_update_clamp_and_allied();
    test_overflow_saturation();
    test_w3cp_12b_f01_f02();
    test_cfg_ignored_and_determinism();
    test_null_and_range();
    TEST_EXIT();
}
