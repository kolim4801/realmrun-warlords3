/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "diplomacy.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* T-M5-04a: vanilla per-pair diplomatic state + the FORMATS §"Disposition
 * update" sum. Pure C11, no SDL, no heap. See diplomacy.h for the (?) register
 * and the W3CP (12b) forward-compatibility note. */

/* ------------------------------------------------------------------ */
/* bounds helpers                                                      */
/* ------------------------------------------------------------------ */

static int diplo_valid(const realmrun_diplo_state *st, int id)
{
    return st && id >= 0 && id < st->side_count && id < REALMRUN_DIPLO_MAX_SIDES;
}

/* Clamp a term result (computed in long long so the multiply never overflows)
 * into [-TERM_LIMIT, +TERM_LIMIT] before it enters the sum. See the header note
 * on REALMRUN_DIPLO_TERM_LIMIT. */
static int diplo_term_clamp(long long v)
{
    if (v < -REALMRUN_DIPLO_TERM_LIMIT) {
        return -REALMRUN_DIPLO_TERM_LIMIT;
    }
    if (v > REALMRUN_DIPLO_TERM_LIMIT) {
        return REALMRUN_DIPLO_TERM_LIMIT;
    }
    return (int)v;
}

/* ------------------------------------------------------------------ */
/* lifecycle + transitions                                             */
/* ------------------------------------------------------------------ */

void realmrun_diplo_init(realmrun_diplo_state *st, int side_count)
{
    if (!st) {
        return;
    }
    if (side_count < 1) {
        side_count = 1;
    }
    if (side_count > REALMRUN_DIPLO_MAX_SIDES) {
        side_count = REALMRUN_DIPLO_MAX_SIDES;
    }
    for (int a = 0; a < REALMRUN_DIPLO_MAX_SIDES; a++) {
        for (int b = 0; b < REALMRUN_DIPLO_MAX_SIDES; b++) {
            st->relation[a][b] = REALMRUN_DIPLO_PEACE;
            st->offered[a][b]  = 0;
            st->peace_offered[a][b] = 0;
            st->treachery[a][b] = 0;
            st->bribe[a][b]    = 0;
            st->razed[a][b]    = 0;
            st->bias[a][b]     = 0;
            st->disp[a][b]     = 0;
        }
    }
    st->side_count = side_count;
    st->direction  = REALMRUN_DIPLO_DIR_VANILLA;
}

void realmrun_diplo_set_direction(realmrun_diplo_state *st, realmrun_diplo_direction dir)
{
    if (!st || (dir != REALMRUN_DIPLO_DIR_VANILLA && dir != REALMRUN_DIPLO_DIR_CORRECTED)) {
        return;
    }
    st->direction = dir;
}

realmrun_diplo_relation realmrun_diplo_relation_of(const realmrun_diplo_state *st, int a, int b)
{
    if (!diplo_valid(st, a) || !diplo_valid(st, b)) {
        return REALMRUN_DIPLO_PEACE;
    }
    return (realmrun_diplo_relation)st->relation[a][b];
}

int realmrun_diplo_offer_pending(const realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m)) {
        return 0;
    }
    return st->offered[s][m] != 0;
}

int realmrun_diplo_peace_offer_pending(const realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m)) {
        return 0;
    }
    return st->peace_offered[s][m] != 0;
}

/* Set a symmetric relation and clear both directional offers (alliance AND
 * peace, T-M6-03e). */
static void diplo_set_relation(realmrun_diplo_state *st, int a, int b, realmrun_diplo_relation rel)
{
    if (!diplo_valid(st, a) || !diplo_valid(st, b) || a == b) {
        return;
    }
    st->relation[a][b] = (unsigned char)rel;
    st->relation[b][a] = (unsigned char)rel;
    st->offered[a][b]  = 0;
    st->offered[b][a]  = 0;
    st->peace_offered[a][b] = 0;
    st->peace_offered[b][a] = 0;
}

void realmrun_diplo_declare_war(realmrun_diplo_state *st, int a, int b)
{
    diplo_set_relation(st, a, b, REALMRUN_DIPLO_WAR);
}

void realmrun_diplo_make_peace(realmrun_diplo_state *st, int a, int b)
{
    diplo_set_relation(st, a, b, REALMRUN_DIPLO_PEACE);
}

void realmrun_diplo_ally(realmrun_diplo_state *st, int a, int b)
{
    diplo_set_relation(st, a, b, REALMRUN_DIPLO_ALLIED);
}

void realmrun_diplo_offer_alliance(realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return;
    }
    st->offered[s][m] = 1;
}

void realmrun_diplo_offer_peace(realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return;
    }
    st->peace_offered[s][m] = 1;
}

void realmrun_diplo_accept_peace(realmrun_diplo_state *st, int a, int b)
{
    diplo_set_relation(st, a, b, REALMRUN_DIPLO_PEACE);
}

void realmrun_diplo_record_treachery(realmrun_diplo_state *st, int perp, int victim)
{
    if (!diplo_valid(st, perp) || !diplo_valid(st, victim) || perp == victim) {
        return;
    }
    if (st->treachery[perp][victim] < INT_MAX) { /* saturate, no signed overflow */
        st->treachery[perp][victim]++;
    }
}

void realmrun_diplo_record_bribe(realmrun_diplo_state *st, int perp, int victim, long amount)
{
    if (!diplo_valid(st, perp) || !diplo_valid(st, victim) || perp == victim || amount <= 0) {
        return;
    }
    if (st->bribe[perp][victim] > LONG_MAX - amount) { /* saturate at LONG_MAX */
        st->bribe[perp][victim] = LONG_MAX;
    } else {
        st->bribe[perp][victim] += amount;
    }
}

void realmrun_diplo_record_razing(realmrun_diplo_state *st, int perp, int victim, int cities)
{
    if (!diplo_valid(st, perp) || !diplo_valid(st, victim) || perp == victim || cities <= 0) {
        return;
    }
    if (st->razed[perp][victim] > INT_MAX - cities) { /* saturate at INT_MAX */
        st->razed[perp][victim] = INT_MAX;
    } else {
        st->razed[perp][victim] += cities;
    }
}

void realmrun_diplo_set_bias(realmrun_diplo_state *st, int s, int m, int bias)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return;
    }
    st->bias[s][m] = bias;
}

int realmrun_diplo_perm_bias(const realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return 0;
    }
    return (int)(int8_t)((unsigned int)st->bias[s][m] & 0xFFu);
}

int realmrun_diplo_bias_steps(const realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return 0;
    }
    uint16_t u16_val = (uint16_t)((unsigned int)st->bias[s][m] & 0xFFFFu);
    int8_t hi = (int8_t)((u16_val >> 8) & 0xFFu);
    return (hi < 0) ? (int)(~hi) : (int)hi;
}

/* Fold cumulative bribery u16(st->bribe[m][s]) into st->bias[s][m] under W3CP
 * F-02 ("Warlords III Code Patch by trixy", 12b). Each 1000 gp subject m paid
 * to observer s subtracts 1 from observer's signed low-byte permanent bias
 * toward subject, tracking the applied step count in the high byte (~steps
 * when the signed low byte < 0). */
static void diplo_apply_f02_bribe_bias(realmrun_diplo_state *st, int s, int m)
{
    long bribe = st->bribe[m][s];
    if (bribe < 0) bribe = 0;
    if (bribe > UINT16_MAX) bribe = UINT16_MAX;
    int new_steps = (int)(bribe / 1000L);
    uint16_t u16_val = (uint16_t)((unsigned int)st->bias[s][m] & 0xFFFFu);
    int8_t cur_bias = (int8_t)(u16_val & 0xFFu);
    int8_t hi = (int8_t)((u16_val >> 8) & 0xFFu);
    int old_steps = (hi < 0) ? (int)(~hi) : (int)hi;
    int delta_steps = new_steps - old_steps;
    int new_bias = cur_bias - delta_steps;
    if (new_bias < INT8_MIN) new_bias = INT8_MIN;
    if (new_bias > INT8_MAX) new_bias = INT8_MAX;
    uint8_t encoded_hi = (new_bias < 0) ? (uint8_t)(~new_steps) : (uint8_t)new_steps;
    uint16_t packed = (uint16_t)(((uint16_t)encoded_hi << 8) | (uint16_t)(uint8_t)new_bias);
    st->bias[s][m] = (int)(int16_t)packed;
}

/* ------------------------------------------------------------------ */
/* disposition terms (FORMATS §"Disposition update", one per clause)   */
/* ------------------------------------------------------------------ */

int realmrun_diplo_term_linked_cities(int linked)
{
    return linked > 0 ? diplo_term_clamp(linked) : 0; /* +1 each */
}

int realmrun_diplo_term_pref_dead(int cities)
{
    return cities > 0 ? diplo_term_clamp(4LL * cities) : 0; /* +4 each */
}

int realmrun_diplo_term_war(int at_war)
{
    return at_war ? 10 : 0;
}

int realmrun_diplo_term_allied(int allied)
{
    return allied ? -100 : 0;
}

int realmrun_diplo_term_alliance_offered(int offered)
{
    return offered ? -5 : 0;
}

int realmrun_diplo_term_ally_of_target(int s_allied_with_a, int s_at_war_with_a)
{
    if (s_allied_with_a) {
        return -5;
    }
    if (s_at_war_with_a) {
        return 5;
    }
    return 0;
}

int realmrun_diplo_term_treachery_direct(int count)
{
    return count > 0 ? diplo_term_clamp(10LL * count) : 0;
}

int realmrun_diplo_term_treachery_third(int count, realmrun_diplo_relation rel_target_t)
{
    int weight;
    if (count <= 0) {
        return 0;
    }
    switch (rel_target_t) {
    case REALMRUN_DIPLO_ALLIED: weight = 10; break; /* betraying an ally is worst */
    case REALMRUN_DIPLO_WAR:    weight = 1;  break;
    case REALMRUN_DIPLO_PEACE:
    default:                    weight = 5;  break;
    }
    return diplo_term_clamp((long long)weight * count);
}

int realmrun_diplo_term_bribery(long amount, int divisor)
{
    if (amount <= 0) {
        return 0;
    }
    if (divisor <= 0) {
        divisor = REALMRUN_DIPLO_BRIBE_DIV_DEFAULT;
    }
    /* amount/divisor is a long; clamp to the term range BEFORE the int cast so a
     * LONG_MAX bribe can never produce an out-of-int (UB) conversion. */
    return diplo_term_clamp(amount / divisor);
}

int realmrun_diplo_term_razing(int cities, int allied)
{
    if (cities <= 0) {
        return 0;
    }
    return diplo_term_clamp((long long)cities * (allied ? 5 : 20));
}

int realmrun_diplo_term_heroes(int hero_diff)
{
    /* +5 per hero the other side has MORE */
    return hero_diff > 0 ? diplo_term_clamp(5LL * hero_diff) : 0;
}

int realmrun_diplo_term_armies(int army_diff)
{
    /* +5 per full 5 armies more */
    return army_diff >= 5 ? diplo_term_clamp(5LL * (army_diff / 5)) : 0;
}

int realmrun_diplo_term_bias(int bias)
{
    return diplo_term_clamp(bias);
}

int realmrun_diplo_term_city_prefers_other(int cities)
{
    return cities > 0 ? diplo_term_clamp(5LL * cities) : 0;
}

int realmrun_diplo_term_city_prefers_target_other_owner(int cities)
{
    return cities > 0 ? diplo_term_clamp(5LL * cities) : 0;
}

int realmrun_diplo_term_city_pref_owner_is_ally(int cities)
{
    return cities > 0 ? diplo_term_clamp(2LL * cities) : 0;
}

int realmrun_diplo_clamp(int raw)
{
    if (raw < REALMRUN_DIPLO_MIN) {
        return REALMRUN_DIPLO_MIN;
    }
    if (raw > REALMRUN_DIPLO_MAX) {
        return REALMRUN_DIPLO_MAX;
    }
    return raw;
}

/* ------------------------------------------------------------------ */
/* update entry + band lookup                                          */
/* ------------------------------------------------------------------ */

int realmrun_diplo_update_pair(realmrun_diplo_state *st, const realmrun_diplo_snapshot *snap,
                               int s, int m, const realmrun_codepatch *cfg)
{
    long long sum = REALMRUN_DIPLO_START_DEFAULT; /* accumulate wide: cannot overflow */
    realmrun_diplo_relation rel_sm;
    int f01, f02, corrected;
    /* The six F-01 direction-bug terms read the misdeed from side `p` against
     * side `v`. VANILLA (buggy): p=S, v=M -- S's own misdeeds toward M change
     * d(S->M). CORRECTED (W3CP F-01, "Warlords III Code Patch by trixy"):
     * p=M, v=S -- M's misdeeds toward S do. */
    int p, v;

    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return 0;
    }

    f01 = (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F01));
    f02 = (cfg && realmrun_codepatch_enabled(cfg, REALMRUN_CODEPATCH_F02));
    corrected = f01 || (st->direction == REALMRUN_DIPLO_DIR_CORRECTED);
    p = corrected ? m : s;
    v = corrected ? s : m;

    if (f02) {
        diplo_apply_f02_bribe_bias(st, s, m);
    }

    rel_sm = (realmrun_diplo_relation)st->relation[s][m];

    /* --- relation / state terms (owned by this module) --- */
    sum += realmrun_diplo_term_war(rel_sm == REALMRUN_DIPLO_WAR);
    sum += realmrun_diplo_term_allied(rel_sm == REALMRUN_DIPLO_ALLIED);
    sum += realmrun_diplo_term_alliance_offered(st->offered[s][m]);

    /* per ally A of M (A != s, m): -5 if S also allied with A, +5 if at war. */
    for (int a = 0; a < st->side_count; a++) {
        if (a == s || a == m) {
            continue;
        }
        if ((realmrun_diplo_relation)st->relation[a][m] != REALMRUN_DIPLO_ALLIED) {
            continue;
        }
        sum += realmrun_diplo_term_ally_of_target(
            (realmrun_diplo_relation)st->relation[s][a] == REALMRUN_DIPLO_ALLIED,
            (realmrun_diplo_relation)st->relation[s][a] == REALMRUN_DIPLO_WAR);
    }

    /* --- event-counter terms (the six F-01 direction-bug terms; p=perp, v=victim) --- */
    /* direct treachery (p against v) + per third side T treachery (p against T),
     * weighted by observer S's relation to T (st->relation[s][t]). */
    sum += realmrun_diplo_term_treachery_direct(st->treachery[p][v]);
    for (int t = 0; t < st->side_count; t++) {
        if (t == s || t == m) {
            continue;
        }
        sum += realmrun_diplo_term_treachery_third(
            st->treachery[p][t], (realmrun_diplo_relation)st->relation[s][t]);
    }

    /* bribery: p's bribes to v reduce ire by floor(bribe / 50). */
    sum -= realmrun_diplo_term_bribery(st->bribe[p][v], REALMRUN_DIPLO_BRIBE_DIV_DEFAULT);

    /* razing: p razed v's cities; +5 each if allied else +20 (allied check is the
     * symmetric S-M relation either way). */
    sum += realmrun_diplo_term_razing(st->razed[p][v], rel_sm == REALMRUN_DIPLO_ALLIED);

    /* permanent bias: vanilla uses M's bias[m][s]; corrected (F-01) uses
     * observer S's signed low byte i8(bias[s][m] & 0xFF). */
    sum += realmrun_diplo_term_bias(
        corrected ? realmrun_diplo_perm_bias(st, s, m) : st->bias[m][s]);

    /* --- map-derived terms (from the caller snapshot) --- */
    if (snap) {
        int sok = (s < snap->side_count && s < REALMRUN_DIPLO_MAX_SIDES);
        int mok = (m < snap->side_count && m < REALMRUN_DIPLO_MAX_SIDES);
        if (sok && mok) {
            sum += realmrun_diplo_term_linked_cities(snap->linked_cities[s][m]);
            sum += realmrun_diplo_term_pref_dead(snap->cities_pref_dead[s][m]);
            /* hero/army counts are F-01 direction-bug terms: corrected credits
             * the victim v the perp p outnumbers (p-v); vanilla mirrors it. The
             * long long diff cannot overflow (int - int). FORMATS does not pin
             * this direction -- mirror default (?). */
            sum += realmrun_diplo_term_heroes(
                diplo_term_clamp((long long)snap->hero_count[p] - snap->hero_count[v]));
            sum += realmrun_diplo_term_armies(
                diplo_term_clamp((long long)snap->army_count[p] - snap->army_count[v]));
            sum += realmrun_diplo_term_city_prefers_other(snap->cities_prefer_other[s][m]);
            sum += realmrun_diplo_term_city_prefers_target_other_owner(
                snap->cities_prefer_target_other_owner[s][m]);
            sum += realmrun_diplo_term_city_pref_owner_is_ally(
                snap->cities_pref_owner_is_target_ally[s][m]);
        }
    }

    /* pin to 0..100 in long long before narrowing (exact for any term count). */
    if (sum < 0) {
        sum = 0;
    } else if (sum > 100) {
        sum = 100;
    }
    st->disp[s][m] = realmrun_diplo_clamp((int)sum);
    return st->disp[s][m];
}

void realmrun_diplo_update_all(realmrun_diplo_state *st, const realmrun_diplo_snapshot *snap,
                               const realmrun_codepatch *cfg)
{
    if (!st) {
        return;
    }
    for (int s = 0; s < st->side_count; s++) {
        for (int m = 0; m < st->side_count; m++) {
            if (s != m) {
                (void)realmrun_diplo_update_pair(st, snap, s, m, cfg);
            }
        }
    }
}

int realmrun_diplo_disposition(const realmrun_diplo_state *st, int s, int m)
{
    if (!diplo_valid(st, s) || !diplo_valid(st, m) || s == m) {
        return 0;
    }
    return st->disp[s][m];
}

int realmrun_diplo_band(int ire)
{
    /* FORMATS bands: < 5, <10, <15, <20, <30, <40, <60, <90, >=90. */
    static const int upper[REALMRUN_DIPLO_BAND_COUNT - 1] = { 5, 10, 15, 20, 30, 40, 60, 90 };
    for (int i = 0; i < REALMRUN_DIPLO_BAND_COUNT - 1; i++) {
        if (ire < upper[i]) {
            return i;
        }
    }
    return REALMRUN_DIPLO_BAND_COUNT - 1; /* >= 90 */
}

/* ------------------------------------------------------------------ */
/* state persistence (T-M5-04c) -- realmrun's own versioned save blob  */
/* ------------------------------------------------------------------ */

/* realmrun-own magic (NOT the original SAV). See diplomacy.h for the layout. */
static const uint8_t DIPLO_MAGIC[4] = {'R', 'R', 'D', 'P'};

/* header = magic(4) + version(1) + side_count(1) + direction(1). */
#define DIPLO_SAVE_HEADER 7u
/* per-pair bytes: relation(1) offer(1) treachery(4) bribe(8) razed(4) bias(4)
 * disp(4) peace_offer(1, version >= 2, T-M6-03e). realmrun_diplo_save always
 * emits the current version, so this is the save-side (and v2 load-side) total;
 * a v1 blob omits the trailing peace_offer plane (see realmrun_diplo_load). */
#define DIPLO_PAIR_BYTES  (1u + 1u + 4u + 8u + 4u + 4u + 4u + 1u)

static int diplo_side_count_ok(int n)
{
    return n >= 1 && n <= REALMRUN_DIPLO_MAX_SIDES;
}

/* ---- little-endian byte writer over a pre-sized buffer (mirrors game.c) ---- */
typedef struct { uint8_t *p; size_t pos; } diplo_wr;
static void dw8(diplo_wr *w, uint8_t v)   { w->p[w->pos++] = v; }
static void dw32(diplo_wr *w, uint32_t v) { dw8(w, (uint8_t)v); dw8(w, (uint8_t)(v >> 8));
                                            dw8(w, (uint8_t)(v >> 16)); dw8(w, (uint8_t)(v >> 24)); }
static void dw64(diplo_wr *w, uint64_t v) { dw32(w, (uint32_t)v); dw32(w, (uint32_t)(v >> 32)); }
static void dwbuf(diplo_wr *w, const void *b, size_t n) { memcpy(w->p + w->pos, b, n); w->pos += n; }

/* ---- bounded little-endian reader (mirrors game.c): err latches on short ---- */
typedef struct { const uint8_t *p; size_t len, pos; int err; } diplo_rd;
static int dr_need(diplo_rd *r, size_t n) {
    if (r->err || r->pos + n > r->len) { r->err = 1; return 0; }
    return 1;
}
static uint8_t  dr8(diplo_rd *r)  { if (!dr_need(r, 1)) return 0; return r->p[r->pos++]; }
static uint32_t dr32(diplo_rd *r) { uint32_t a = dr8(r); a |= (uint32_t)dr8(r) << 8;
                                    a |= (uint32_t)dr8(r) << 16; a |= (uint32_t)dr8(r) << 24; return a; }
static uint64_t dr64(diplo_rd *r) { uint64_t a = dr32(r); return a | ((uint64_t)dr32(r) << 32); }

size_t realmrun_diplo_save_size(const realmrun_diplo_state *st)
{
    if (!st || !diplo_side_count_ok(st->side_count)) {
        return 0;
    }
    size_t n = (size_t)st->side_count;
    return DIPLO_SAVE_HEADER + n * n * DIPLO_PAIR_BYTES;
}

realmrun_err realmrun_diplo_save(const realmrun_diplo_state *st,
                                 uint8_t *buf, size_t cap, size_t *out_len)
{
    diplo_wr w;
    size_t need;
    int n;

    if (!st || !buf || !diplo_side_count_ok(st->side_count)) {
        return REALMRUN_E_INVALID;
    }
    need = realmrun_diplo_save_size(st);
    if (cap < need) {
        return REALMRUN_E_OVERRUN;
    }

    w.p = buf;
    w.pos = 0;
    n = st->side_count;

    dwbuf(&w, DIPLO_MAGIC, 4);
    dw8(&w, (uint8_t)REALMRUN_DIPLO_SAVE_VERSION);
    dw8(&w, (uint8_t)n);
    dw8(&w, (uint8_t)st->direction);

    /* Plane order mirrors the load reader below. Only the active block is
     * stored; slots >= side_count are always zero after init. */
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw8(&w, st->relation[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw8(&w, st->offered[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw32(&w, (uint32_t)(int32_t)st->treachery[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw64(&w, (uint64_t)(int64_t)st->bribe[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw32(&w, (uint32_t)(int32_t)st->razed[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw32(&w, (uint32_t)(int32_t)st->bias[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw32(&w, (uint32_t)(int32_t)st->disp[s][m]);
    for (int s = 0; s < n; s++)
        for (int m = 0; m < n; m++) dw8(&w, st->peace_offered[s][m]);

    if (out_len) {
        *out_len = need;
    }
    return REALMRUN_OK;
}

realmrun_err realmrun_diplo_load(realmrun_diplo_state *st,
                                 const uint8_t *buf, size_t len)
{
    diplo_rd r;
    realmrun_diplo_state tmp;
    uint8_t magic[4];
    uint8_t version, side_count, direction;
    int n;

    if (!st || !buf) {
        return REALMRUN_E_INVALID;
    }

    r.p = buf;
    r.len = len;
    r.pos = 0;
    r.err = 0;

    for (int i = 0; i < 4; i++) {
        magic[i] = dr8(&r);
    }
    if (r.err) {
        return REALMRUN_E_TRUNCATED;
    }
    if (memcmp(magic, DIPLO_MAGIC, 4) != 0) {
        return REALMRUN_E_INVALID;
    }
    version = dr8(&r);
    if (r.err) {
        return REALMRUN_E_TRUNCATED;
    }
    if (version == 0) {
        return REALMRUN_E_INVALID;
    }
    if (version > REALMRUN_DIPLO_SAVE_VERSION) {
        return REALMRUN_E_UNSUPPORTED;
    }
    side_count = dr8(&r);
    direction  = dr8(&r);
    if (r.err) {
        return REALMRUN_E_TRUNCATED;
    }
    if (!diplo_side_count_ok((int)side_count)) {
        return REALMRUN_E_INVALID;
    }
    if (direction != REALMRUN_DIPLO_DIR_VANILLA && direction != REALMRUN_DIPLO_DIR_CORRECTED) {
        return REALMRUN_E_INVALID;
    }

    /* Decode into a zeroed temporary; slots >= side_count stay zero. Nothing is
     * written to `st` until the whole blob validates. */
    realmrun_diplo_init(&tmp, (int)side_count);
    tmp.direction = (realmrun_diplo_direction)direction;
    n = (int)side_count;

    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            uint8_t v = dr8(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            if (v > REALMRUN_DIPLO_ALLIED) return REALMRUN_E_INVALID;
            tmp.relation[s][m] = v;
        }
    }
    /* relations are symmetric (war/peace/allied apply to both sides of a pair). */
    for (int s = 0; s < n; s++) {
        for (int m = s + 1; m < n; m++) {
            if (tmp.relation[s][m] != tmp.relation[m][s]) return REALMRUN_E_INVALID;
        }
    }
    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            uint8_t v = dr8(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            if (v > 1) return REALMRUN_E_INVALID;
            tmp.offered[s][m] = v;
        }
    }
    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            int32_t v = (int32_t)dr32(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            if (v < 0) return REALMRUN_E_INVALID; /* treachery saturates in [0, INT_MAX] */
            tmp.treachery[s][m] = (int)v;
        }
    }
    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            int64_t v = (int64_t)dr64(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            /* bribe saturates in [0, LONG_MAX]; reject below 0 or beyond what a
             * long can hold (guards a 32-bit long host). */
            if (v < 0 || v > (int64_t)LONG_MAX) return REALMRUN_E_INVALID;
            tmp.bribe[s][m] = (long)v;
        }
    }
    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            int32_t v = (int32_t)dr32(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            if (v < 0) return REALMRUN_E_INVALID; /* razed saturates in [0, INT_MAX] */
            tmp.razed[s][m] = (int)v;
        }
    }
    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            int32_t v = (int32_t)dr32(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            tmp.bias[s][m] = (int)v; /* bias is caller-set and may be negative */
        }
    }
    for (int s = 0; s < n; s++) {
        for (int m = 0; m < n; m++) {
            int32_t v = (int32_t)dr32(&r);
            if (r.err) return REALMRUN_E_TRUNCATED;
            /* disposition caches a clamped d(S->M): it is always [MIN, MAX]. */
            if (v < REALMRUN_DIPLO_MIN || v > REALMRUN_DIPLO_MAX) return REALMRUN_E_INVALID;
            tmp.disp[s][m] = (int)v;
        }
    }
    /* peace_offered plane: present only from version 2 (T-M6-03e). A version-1
     * blob has no such plane -- tmp.peace_offered stays all-zero from the
     * realmrun_diplo_init above, i.e. "no offers", exactly as an old save means. */
    if (version >= 2) {
        for (int s = 0; s < n; s++) {
            for (int m = 0; m < n; m++) {
                uint8_t v = dr8(&r);
                if (r.err) return REALMRUN_E_TRUNCATED;
                if (v > 1) return REALMRUN_E_INVALID;
                tmp.peace_offered[s][m] = v;
            }
        }
    }

    /* Strict: no trailing bytes past the declared block. */
    if (r.pos != len) {
        return REALMRUN_E_INVALID;
    }

    *st = tmp; /* commit: trivially copyable, no heap/pointers */
    return REALMRUN_OK;
}
