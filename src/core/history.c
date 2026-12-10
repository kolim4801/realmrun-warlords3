/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "history.h"

#include <string.h>

static const uint8_t HT_MAGIC[4] = {'R', 'R', 'H', 'T'};

#define HT_HEADER_BYTES 10
#define HT_V1_MAX_SIDES 8
#define HT_SAMPLE_BYTES_FOR(ns) (2 + (size_t)(ns) * (2 + 2 + 4 + 4))
#define HT_SAMPLE_BYTES HT_SAMPLE_BYTES_FOR(REALMRUN_GAME_MAX_SIDES)

static void ht_w16(uint8_t *p, size_t *pos, uint16_t v)
{
    p[(*pos)++] = (uint8_t)(v & 0xFFu);
    p[(*pos)++] = (uint8_t)(v >> 8);
}

static void ht_w32(uint8_t *p, size_t *pos, uint32_t v)
{
    ht_w16(p, pos, (uint16_t)(v & 0xFFFFu));
    ht_w16(p, pos, (uint16_t)(v >> 16));
}

static uint16_t ht_r16(const uint8_t *p, size_t *pos)
{
    uint16_t v = (uint16_t)p[*pos] | ((uint16_t)p[*pos + 1] << 8);
    *pos += 2;
    return v;
}

static uint32_t ht_r32(const uint8_t *p, size_t *pos)
{
    uint32_t lo = ht_r16(p, pos);
    uint32_t hi = ht_r16(p, pos);
    return lo | (hi << 16);
}

void realmrun_history_init(realmrun_history *h, int side_count)
{
    if (!h) return;
    memset(h, 0, sizeof(*h));
    if (side_count < 1) side_count = 1;
    if (side_count > REALMRUN_GAME_MAX_SIDES)
        side_count = REALMRUN_GAME_MAX_SIDES;
    h->side_count = (uint16_t)side_count;
}

void realmrun_history_record(realmrun_history *h, const realmrun_game *g)
{
    if (!h || !g || g->turn <= 0) return;

    int sc = g->side_count;
    if (sc < 1) sc = 1;
    if (sc > REALMRUN_GAME_MAX_SIDES) sc = REALMRUN_GAME_MAX_SIDES;
    if (h->side_count == 0) h->side_count = (uint16_t)sc;

    realmrun_history_sample smp;
    memset(&smp, 0, sizeof(smp));
    smp.turn = (uint16_t)(g->turn > 0xFFFF ? 0xFFFF : g->turn);

    for (int ci = 0; ci < g->cities.count; ci++) {
        int s = g->cities.cities[ci].side;
        if (s >= 1 && s < sc && smp.cities[s] < 0xFFFFu)
            smp.cities[s]++;
    }
    for (int si = 0; si < REALMRUN_STACK_POOL; si++) {
        const realmrun_stack *st = &g->stacks.stacks[si];
        if (!st->used || st->count <= 0) continue;
        int s = st->side;
        if (s >= 1 && s < sc) {
            uint32_t sum = (uint32_t)smp.armies[s] + (uint32_t)st->count;
            smp.armies[s] = (uint16_t)(sum > 0xFFFFu ? 0xFFFFu : sum);
        }
    }
    for (int s = 1; s < sc; s++) {
        if (!g->sides[s].active && smp.cities[s] == 0 && smp.armies[s] == 0) {
            smp.gold[s] = 0;
            smp.score[s] = 0;
            continue;
        }
        int32_t tr = g->sides[s].treasury;
        smp.gold[s] = tr;
        int32_t gpts = tr / 10;
        if (gpts < 0) gpts = 0;
        if (gpts > 5000) gpts = 5000;
        smp.score[s] = (uint32_t)smp.cities[s] * 100u +
                       (uint32_t)smp.armies[s] * 10u +
                       (uint32_t)gpts;
    }

    if (h->count > 0 && h->count <= REALMRUN_HISTORY_MAX_TURNS &&
        h->samples[h->count - 1].turn == smp.turn) {
        h->samples[h->count - 1] = smp;
        return;
    }
    if (h->count >= REALMRUN_HISTORY_MAX_TURNS) {
        memmove(&h->samples[1], &h->samples[2],
                (size_t)(REALMRUN_HISTORY_MAX_TURNS - 2) * sizeof(h->samples[0]));
        h->samples[REALMRUN_HISTORY_MAX_TURNS - 1] = smp;
        h->count = REALMRUN_HISTORY_MAX_TURNS;
        return;
    }
    h->samples[h->count++] = smp;
}

size_t realmrun_history_save_size(const realmrun_history *h)
{
    if (!h) return 0;
    if (h->count > REALMRUN_HISTORY_MAX_TURNS) return 0;
    if (h->side_count < 1 || h->side_count > REALMRUN_GAME_MAX_SIDES) return 0;
    return (size_t)HT_HEADER_BYTES + (size_t)h->count * (size_t)HT_SAMPLE_BYTES;
}

realmrun_err realmrun_history_save(const realmrun_history *h, uint8_t *buf,
                                   size_t cap, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!h || !buf) return REALMRUN_E_INVALID;
    size_t need = realmrun_history_save_size(h);
    if (need == 0) return REALMRUN_E_INVALID;
    if (cap < need) return REALMRUN_E_OVERRUN;

    size_t pos = 0;
    memcpy(buf, HT_MAGIC, 4);
    pos = 4;
    ht_w16(buf, &pos, REALMRUN_HISTORY_VERSION);
    ht_w16(buf, &pos, h->side_count);
    ht_w16(buf, &pos, h->count);

    for (uint16_t i = 0; i < h->count; i++) {
        const realmrun_history_sample *smp = &h->samples[i];
        ht_w16(buf, &pos, smp->turn);
        for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
            ht_w16(buf, &pos, smp->cities[s]);
        for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
            ht_w16(buf, &pos, smp->armies[s]);
        for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
            ht_w32(buf, &pos, (uint32_t)smp->gold[s]);
        for (int s = 0; s < REALMRUN_GAME_MAX_SIDES; s++)
            ht_w32(buf, &pos, smp->score[s]);
    }
    if (out_len) *out_len = pos;
    return REALMRUN_OK;
}

realmrun_err realmrun_history_load(realmrun_history *h, const uint8_t *buf,
                                   size_t len)
{
    if (!h || !buf) return REALMRUN_E_INVALID;
    if (len < HT_HEADER_BYTES) return REALMRUN_E_TRUNCATED;
    if (memcmp(buf, HT_MAGIC, 4) != 0) return REALMRUN_E_INVALID;

    size_t pos = 4;
    uint16_t ver = ht_r16(buf, &pos);
    /* Accept legacy v1 (8- or 9-side) and current v2. */
    if (ver > REALMRUN_HISTORY_VERSION) return REALMRUN_E_UNSUPPORTED;
    if (ver == 0) return REALMRUN_E_INVALID;

    uint16_t side_count = ht_r16(buf, &pos);
    uint16_t count = ht_r16(buf, &pos);
    if (side_count < 1 || side_count > REALMRUN_GAME_MAX_SIDES)
        return REALMRUN_E_INVALID;
    if (count > REALMRUN_HISTORY_MAX_TURNS)
        return REALMRUN_E_INVALID;

    int ns = REALMRUN_GAME_MAX_SIDES;
    if (ver == 1) {
        size_t exp8 = (size_t)HT_HEADER_BYTES + (size_t)count * HT_SAMPLE_BYTES_FOR(HT_V1_MAX_SIDES);
        size_t exp9 = (size_t)HT_HEADER_BYTES + (size_t)count * HT_SAMPLE_BYTES_FOR(REALMRUN_GAME_MAX_SIDES);
        if (side_count <= HT_V1_MAX_SIDES && len == exp8) {
            ns = HT_V1_MAX_SIDES;
        } else if (len == exp9) {
            ns = REALMRUN_GAME_MAX_SIDES;
        } else {
            size_t min_exp = side_count <= HT_V1_MAX_SIDES ? exp8 : exp9;
            return len < min_exp ? REALMRUN_E_TRUNCATED : REALMRUN_E_INVALID;
        }
    } else {
        size_t expected = (size_t)HT_HEADER_BYTES + (size_t)count * HT_SAMPLE_BYTES_FOR(ns);
        if (len < expected) return REALMRUN_E_TRUNCATED;
        if (len != expected) return REALMRUN_E_INVALID;
    }

    realmrun_history tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.side_count = side_count;
    tmp.count = count;

    for (uint16_t i = 0; i < count; i++) {
        realmrun_history_sample *smp = &tmp.samples[i];
        smp->turn = ht_r16(buf, &pos);
        for (int s = 0; s < ns; s++)
            smp->cities[s] = ht_r16(buf, &pos);
        for (int s = 0; s < ns; s++)
            smp->armies[s] = ht_r16(buf, &pos);
        for (int s = 0; s < ns; s++)
            smp->gold[s] = (int32_t)ht_r32(buf, &pos);
        for (int s = 0; s < ns; s++)
            smp->score[s] = ht_r32(buf, &pos);
    }

    *h = tmp;
    return REALMRUN_OK;
}
