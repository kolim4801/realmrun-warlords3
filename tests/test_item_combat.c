/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P0-WIRE-ITEMS: item combat wiring tests. Synthetic .ITM records (216 B,
 * S-M4-01/S-M5-04 §4.2 layout, zeroed tails - no original bytes) covering:
 * combat_bonus derived from the GROUP strength EffectSlots (24/28) at decode
 * and bind (re-derived on re-bind of changed data, explicit caller scalars
 * win), PERSONAL_STR (8) applied bearer-only to the hero unit, the inventory
 * sum, and combat resolution applying the bonus-type slots (leadership family
 * -> its family bucket, group hits -> unit hits, group flight -> "fly") exactly once
 * per slot - group strength rides the scalar only, never both paths; and
 * (P3-EFFECT-TOKEN-ATTACH / P3-EFFECT-CODE-CENSUS) the special-effect codes
 * attaching combat_effects.h
 * ability tokens via realmrun_combat_effect_token_for_code (census-measured:
 * 42/43 stack-wide "acidrain"/"lightnin", 26/28 bearer-only "poison"/"assassin",
 * slayer 47/48 unmapped).
 * Combat stats are realmrun's own neutral placeholders (game.h), NOT original
 * numbers. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/combat.h"
#include "../src/core/game.h"
#include "../src/core/hero.h"
#include "../src/core/item.h"
#include "../src/core/map_render.h" /* REALMRUN_CELL_CLASS */
#include "../src/core/movement.h"   /* REALMRUN_MOVE_LAND */
#include "../src/core/records.h"
#include "../src/core/scenario.h"
#include "../src/core/spell.h"

/* ------------------------------------------------------------------ */
/* Synthetic record helpers                                             */
/* ------------------------------------------------------------------ */

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

/* Encode one 16-B EffectSlot at REALMRUN_ITM_EFFECTS_OFF + slot * 16:
 * code@+0, param1@+2, param2@+4, ref_code@+6 (kept empty). */
static void put_slot(uint8_t *buf, int slot, uint16_t code, uint16_t param1)
{
    size_t off = REALMRUN_ITM_EFFECTS_OFF + (size_t)slot * REALMRUN_EFFECT_SLOT_SIZE;
    put_u16le(buf, off + 0x00, code);
    put_u16le(buf, off + 0x02, param1);
    put_u16le(buf, off + 0x04, 0);
}

/* A 216-B synthetic .ITM: name "Sword", id "swd01", value 500, and the two
 * effect slots set from the given codes/params (code 0 = empty slot). */
static void build_itm(uint8_t *buf, uint16_t code0, uint16_t p10,
                      uint16_t code1, uint16_t p11)
{
    memset(buf, 0, REALMRUN_ITM_SIZE_MIN);
    memcpy(buf, "Sword", 5);
    memcpy(buf + 0xa0, "swd01", 5);
    put_u16le(buf, 0xb4, 500);
    put_slot(buf, 0, code0, p10);
    put_slot(buf, 1, code1, p11);
}

/* Decode a synthetic .ITM into `out` via the full raw-read pipeline. */
static void decode_item(uint16_t code0, uint16_t p10, uint16_t code1,
                        uint16_t p11, realmrun_item *out)
{
    uint8_t buf[REALMRUN_ITM_SIZE_MIN];
    build_itm(buf, code0, p10, code1, p11);
    CHECK(realmrun_item_read(buf, sizeof(buf), out) == REALMRUN_OK);
}

/* ------------------------------------------------------------------ */
/* Item-level derivation tests                                          */
/* ------------------------------------------------------------------ */

static void test_derived_combat_bonus(void)
{
    realmrun_item it;

    /* group strength slots (24 ITEM_GROUP_BONUS) sum signed into the scalar;
     * PERSONAL_STR (8) is bearer-only and excluded (combat resolution applies
     * it to the hero's own unit) */
    decode_item(REALMRUN_EFFECT_PERSONAL_STR, 2,
                REALMRUN_EFFECT_ITEM_GROUP_BONUS, 1, &it);
    CHECK(it.combat_bonus == 1);
    CHECK(it.effect_count == 2);
    CHECK(realmrun_item_invariants_ok(&it));

    /* Only the group bonus contributes its signed delta. */
    decode_item(REALMRUN_EFFECT_ITEM_GROUP_BONUS, 0xFFFE,
                REALMRUN_EFFECT_GROUP_DICE, 5, &it);
    CHECK(it.combat_bonus == -2);
    CHECK(realmrun_item_invariants_ok(&it));

    /* a lone PERSONAL_STR slot feeds no scalar at all */
    decode_item(REALMRUN_EFFECT_PERSONAL_STR, 2, 0, 0, &it);
    CHECK(it.combat_bonus == 0);

    /* bonus-type slots (18 GROUP_HITS / 1 LEADERSHIP) do NOT feed the scalar:
     * combat resolution applies them from the slots instead */
    decode_item(REALMRUN_EFFECT_GROUP_HITS, 2,
                REALMRUN_EFFECT_LEADERSHIP, 4, &it);
    CHECK(it.combat_bonus == 0);
    CHECK(it.effect_count == 2);

    /* no effects -> 0 */
    decode_item(0, 0, 0, 0, &it);
    CHECK(it.combat_bonus == 0);
    CHECK(it.effect_count == 0);
}

static void test_bind_adopts_and_preserves(void)
{
    uint8_t buf[REALMRUN_ITM_SIZE_MIN];
    build_itm(buf, REALMRUN_EFFECT_PERSONAL_STR, 2,
              REALMRUN_EFFECT_ITEM_GROUP_BONUS, 1);
    realmrun_itm itm;
    CHECK(realmrun_itm_read(buf, sizeof(buf), &itm) == REALMRUN_OK);

    /* fresh bind adopts the derived scalar (1: only the 24 slot counts) */
    realmrun_item it;
    memset(&it, 0, sizeof(it));
    CHECK(realmrun_item_bind_itm(&it, &itm, 4) == REALMRUN_OK);
    CHECK(it.combat_bonus == 1);
    CHECK(realmrun_item_invariants_ok(&it));

    /* an explicit caller scalar (savegame round-trip, quest fallback) wins */
    realmrun_item preset;
    memset(&preset, 0, sizeof(preset));
    preset.combat_bonus = 7;
    CHECK(realmrun_item_bind_itm(&preset, &itm, 4) == REALMRUN_OK);
    CHECK(preset.combat_bonus == 7);

    /* rebind keeps an explicit scalar that differs from the derived value */
    CHECK(realmrun_item_rebind_itm(&preset, &itm) == REALMRUN_OK);
    CHECK(preset.combat_bonus == 7);

    /* rebind of CHANGED .ITM data re-derives: no stale derived scalar survives
     * (old derived 1 -> new derived 5) */
    uint8_t buf5[REALMRUN_ITM_SIZE_MIN];
    build_itm(buf5, REALMRUN_EFFECT_ITEM_GROUP_BONUS, 5, 0, 0);
    realmrun_itm itm5;
    CHECK(realmrun_itm_read(buf5, sizeof(buf5), &itm5) == REALMRUN_OK);
    CHECK(realmrun_item_rebind_itm(&it, &itm5) == REALMRUN_OK);
    CHECK(it.combat_bonus == 5);
    CHECK(realmrun_item_rebind_itm(&it, &itm) == REALMRUN_OK);
    CHECK(it.combat_bonus == 1);
}

static void test_inventory_sum(void)
{
    realmrun_inventory inv;
    realmrun_inventory_init(&inv);

    realmrun_item a, b;
    decode_item(REALMRUN_EFFECT_ITEM_GROUP_BONUS, 3, 0, 0, &a);
    decode_item(REALMRUN_EFFECT_GROUP_DICE, 2,
                REALMRUN_EFFECT_GROUP_WALLS, 4, &b);
    CHECK(realmrun_item_equip(&inv, &a, NULL) == REALMRUN_OK);
    CHECK(realmrun_item_equip(&inv, &b, NULL) == REALMRUN_OK);
    CHECK(realmrun_inventory_combat_bonus(&inv) == 3);
    CHECK(realmrun_inventory_invariants_ok(&inv));
}

/* ------------------------------------------------------------------ */
/* Combat-resolution wiring (build_combat_stack applies item slots)     */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    uint16_t    x, y;
    uint8_t     defence;
    int         side;
} city_spec;

static void build_city_record(uint8_t *r, const city_spec *c)
{
    memset(r, 0, REALMRUN_CITY_STRIDE);
    if (c->name) { size_t n = strlen(c->name); memcpy(r, c->name, n); }
    put_u16le(r, REALMRUN_CITY_X, c->x);
    put_u16le(r, REALMRUN_CITY_Y, c->y);
    r[REALMRUN_CITY_OFF_DEFENCE] = c->defence;
    r[REALMRUN_CITY_OFF_LEVEL]   = 2;
    r[REALMRUN_CITY_OFF_INCOME]  = 5;
    r[REALMRUN_CITY_OFF_STYLE]   = 0;
    r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)c->side;
    memcpy(r + REALMRUN_CITY_OFF_PROD, "foot", 4);
}

static void write_file(const char *dir, const char *name,
                       const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

/* Minimal synthetic scenario (mirrors tests/test_game_attack.c). Scratch dir
 * policy: honor TMPDIR, else the server canonical /srv/storage/tmp when
 * writable, else /tmp as a last resort (macOS portability). */
static realmrun_scenario *open_fixture(char *dir_out)
{
    const char *base = getenv("TMPDIR");
    if (!base || !base[0] || access(base, W_OK) != 0) {
        base = (access("/srv/storage/tmp", W_OK) == 0) ? "/srv/storage/tmp"
                                                       : "/tmp";
    }
    char tmpl[1024];
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-itmcmb-XXXXXX", base);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    unsigned W = 6, H = 6, stride = 8;
    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    put_u16le(mapbuf, 0, (uint16_t)W);
    put_u16le(mapbuf, 2, (uint16_t)H);
    put_u16le(mapbuf, 4, (uint16_t)stride);
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;
    put_u16le(mapbuf, 6, log2s);
    put_u16le(mapbuf, 8, (uint16_t)(stride * H));
    put_u16le(mapbuf, 10, REALMRUN_MAP_MINI_H);
    put_u16le(mapbuf, 12, REALMRUN_MAP_MINI_W);
    write_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    const city_spec cs[] = {
        {"Home", 0, 0, 100, 1},
        {"Tgt",  2, 2, 100, REALMRUN_SIDE_NEUTRAL},
    };
    size_t clen = 2 + 2 * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    put_u16le(city, 0, 2);
    for (int i = 0; i < 2; i++)
        build_city_record(city + 2 + (size_t)i * REALMRUN_CITY_STRIDE, &cs[i]);
    write_file(dir, "CITY.DAT", city, clen);
    free(city);

    const int active[] = {1, 2};
    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    for (int i = 0; i < 2; i++)
        sides[active[i] * REALMRUN_SIDES_RECORD] = 1;
    write_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    CHECK(realmrun_scenario_open(&scn, dir) == REALMRUN_OK);
    return scn;
}

static void cleanup_fixture(const char *dir)
{
    const char *names[] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT"};
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

/* Build a combat stack for a side-1 stack at (0,0): one hero unit
 * (kind 0x80 -> hero 0, level 1 so no per-level bonus, no .HER class) and one
 * regular unit, with `item` equipped in the hero's satchel. */
static void hero_stack_with_item(realmrun_game *g, realmrun_hero *h,
                                 const realmrun_item *item,
                                 realmrun_combat_stack *out)
{
    realmrun_inventory_init(&h->items);
    h->level = 1; /* level_bonus = (1-1) * REALMRUN_HERO_PH_LEVEL_BONUS = 0 */
    h->has_class = 0;
    if (item) CHECK(realmrun_item_equip(&h->items, item, NULL) == REALMRUN_OK);

    g->heroes = h;
    g->hero_count = 1;
    static int hero_side = 1;
    g->hero_sides = &hero_side;

    int idx = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(idx >= 0);
    realmrun_stack *s = realmrun_stack_at(&g->stacks, idx);
    realmrun_unit hu = {0};
    hu.move_points = 2;
    hu.move_max = 2;
    hu.kind = (uint8_t)REALMRUN_GAME_HERO_KIND_BASE;
    CHECK(realmrun_stack_add_unit(s, hu) == REALMRUN_OK);
    realmrun_unit ru = {0};
    ru.move_points = 2;
    ru.move_max = 2;
    ru.kind = 0;
    CHECK(realmrun_stack_add_unit(s, ru) == REALMRUN_OK);

    realmrun_game_build_combat_stack(g, s, out);
}

static void test_combat_applies_item_slots(void)
{
    char dir[1024];
    realmrun_scenario *scn = open_fixture(dir);
    if (!scn) return;

    realmrun_game *g = calloc(1, sizeof(*g));
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 7;
    cfg.start_treasury = 100;
    CHECK(realmrun_game_init(g, scn, &cfg) == REALMRUN_OK);

    realmrun_hero h;
    realmrun_item item;
    realmrun_combat_stack cs;
    realmrun_stack *s;

    /* PERSONAL_STR (8): bearer-only - bumps the hero unit's own strength,
     * never a family bucket or the regular unit */
    decode_item(REALMRUN_EFFECT_PERSONAL_STR, 2, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(cs.bonus_leadership_chaos == 0 && cs.bonus_morale_fear == 0);
    CHECK(cs.units[0].strength == REALMRUN_GAME_UNIT_STRENGTH + 2);
    CHECK(cs.units[1].strength == REALMRUN_GAME_UNIT_STRENGTH);
    CHECK(cs.units[0].hits == REALMRUN_GAME_UNIT_HITS);
    s = realmrun_stack_at(&g->stacks, 0);
    realmrun_stack_free(&g->stacks, 0); (void)s;

    /* negative PERSONAL_STR (cursed): bearer strength floored at 0 */
    decode_item(REALMRUN_EFFECT_PERSONAL_STR, 0xFFFE, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(cs.bonus_leadership_chaos == 0 && cs.bonus_morale_fear == 0);
    CHECK(cs.units[0].strength == 0);
    realmrun_stack_free(&g->stacks, 0);

    /* group strength (24): rides the combat_bonus scalar only -> the
     * leadership family bucket, never re-applied from the slot (no double
     * count) */
    decode_item(REALMRUN_EFFECT_ITEM_GROUP_BONUS, 2, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(cs.bonus_leadership_chaos == 2);
    CHECK(cs.units[0].strength == REALMRUN_GAME_UNIT_STRENGTH);
    CHECK(cs.units[0].hits == REALMRUN_GAME_UNIT_HITS);
    realmrun_stack_free(&g->stacks, 0);

    /* bonus-type slot (5 MORALE): applied from the EffectSlot in combat
     * resolution (g->rules == NULL -> unclamped delta) into ITS family
     * bucket, not the leadership one */
    decode_item(REALMRUN_EFFECT_MORALE, 4, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(cs.bonus_morale_fear == 4);
    CHECK(cs.bonus_leadership_chaos == 0);
    realmrun_stack_free(&g->stacks, 0);

    /* mixed item: slot0 PERSONAL_STR (bearer unit) + slot1 MORALE (stack) ->
     * each counts exactly once, in its own channel */
    decode_item(REALMRUN_EFFECT_PERSONAL_STR, 2,
                REALMRUN_EFFECT_MORALE, 4, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(cs.bonus_morale_fear == 4);
    CHECK(cs.units[0].strength == REALMRUN_GAME_UNIT_STRENGTH + 2);
    realmrun_stack_free(&g->stacks, 0);

    /* group hits (18): every unit's hits (and hits_left) raised by param1 */
    decode_item(REALMRUN_EFFECT_GROUP_HITS, 2, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(cs.bonus_leadership_chaos == 0 && cs.bonus_morale_fear == 0);
    CHECK(cs.units[0].hits == REALMRUN_GAME_UNIT_HITS + 2);
    CHECK(cs.units[0].hits_left == REALMRUN_GAME_UNIT_HITS + 2);
    CHECK(cs.units[1].hits == REALMRUN_GAME_UNIT_HITS + 2);
    realmrun_stack_free(&g->stacks, 0);

    /* group flight (31): every unit gains the "fly" token */
    decode_item(REALMRUN_EFFECT_GROUP_FLIGHT, 0, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_has_token(&cs.units[0], "fly"));
    CHECK(realmrun_combat_unit_has_token(&cs.units[1], "fly"));
    realmrun_stack_free(&g->stacks, 0);

    /* P3-EFFECT-TOKEN-ATTACH: group lightning attack (43) -> every unit
     * carries the "lightnin" ability token exactly once (one point), so the
     * resolver's BaseLightningChance roll fires for the whole stack */
    decode_item(REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK, 1, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "lightnin") == 1);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "lightnin") == 1);
    realmrun_stack_free(&g->stacks, 0);

    /* group acid (42, census-corrected from the old disease reading) ->
     * stack-wide "acidrain" token */
    decode_item(REALMRUN_EFFECT_GROUP_DISEASE_ATTACK, 1, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "acidrain") == 1);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "acidrain") == 1);
    realmrun_stack_free(&g->stacks, 0);

    /* personal assassination (28, the census-measured carrier — Thief .HER
     * [28/7]): bearer-only — the hero unit carries the "assassin" point,
     * the regular unit never does */
    decode_item(REALMRUN_EFFECT_GROUP_DICE, 0, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "assassin") == 1);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "assassin") == 0);
    realmrun_stack_free(&g->stacks, 0);

    /* personal poison (26, Gauntlet of Death carrier): bearer-only */
    decode_item(REALMRUN_EFFECT_ENEMY_CURSE, 1, 0, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "poison") == 1);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "poison") == 0);
    realmrun_stack_free(&g->stacks, 0);

    /* mixed item: slot0 28 (bearer assassin) + slot1 43 (stack lightnin) —
     * both attach once each through their own scope; the bearer's second
     * token slot proves the two never collide */
    decode_item(REALMRUN_EFFECT_GROUP_DICE, 0,
                REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK, 1, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "assassin") == 1);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "lightnin") == 1);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "assassin") == 0);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "lightnin") == 1);
    realmrun_stack_free(&g->stacks, 0);

    /* unmapped codes attach NOTHING: 47 and 48 are SLAYER family codes
     * (race-specific crits — 47 Humanslayer per the census; no slayer token
     * exists yet), so every token slot stays empty */
    decode_item(REALMRUN_EFFECT_PERSONAL_CRIT, 0, 48, 0, &item);
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, &item, &cs);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "assassin") == 0);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "poison") == 0);
    CHECK(realmrun_combat_unit_token_points(&cs.units[0], "paralyza") == 0);
    CHECK(realmrun_combat_unit_token_points(&cs.units[1], "disease") == 0);
    realmrun_stack_free(&g->stacks, 0);

    /* no item: baseline buckets 0, hits untouched */
    memset(&h, 0, sizeof(h));
    hero_stack_with_item(g, &h, NULL, &cs);
    CHECK(cs.bonus_leadership_chaos == 0 && cs.bonus_morale_fear == 0);
    CHECK(cs.units[0].hits == REALMRUN_GAME_UNIT_HITS);
    realmrun_stack_free(&g->stacks, 0);

    realmrun_game_free(g); /* releases the fog layer from game_init */
    free(g);
    realmrun_scenario_close(scn);
    cleanup_fixture(dir);
}

int main(void)
{
    test_derived_combat_bonus();
    test_bind_adopts_and_preserves();
    test_inventory_sum();
    test_combat_applies_item_slots();
    TEST_EXIT();
}
