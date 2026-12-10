/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M5-03a hero + item tests. Synthetic in-test data only (no game bytes).
 * Covers: hero XP-award from the [HEROES] rules keys, the `(?)` placeholder
 * level ladder + level-up, the fixed item satchel (adapter / equip / drop /
 * transfer bounds), and the additive hero combat-bonus hook integrating with
 * the existing combat modifier pipeline (via the leadership bucket). */
#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "../src/core/ai.h"
#include "../src/core/combat.h"
#include "../src/core/hero.h"
#include "../src/core/item.h"
#include "../src/core/records.h"
#include "../src/core/rul.h"
#include "../src/core/rules.h"

/* Build a realmrun_rules from an in-memory .rul text (tests may allocate). */
static void load_rules(const char *text, realmrun_rules *out)
{
    realmrun_rul_doc doc;
    int line = -1;
    realmrun_err e = realmrun_rul_parse(text, strlen(text), &doc, &line);
    CHECK(e == REALMRUN_OK);
    CHECK(realmrun_rules_load(&doc, out) == REALMRUN_OK);
    realmrun_rul_free(&doc);
}

static void test_hero_init(void)
{
    realmrun_hero h;
    realmrun_hero_init(&h, "Sir Test");
    CHECK(strcmp(h.name, "Sir Test") == 0);
    CHECK(h.xp == 0);
    CHECK(h.level == 1);
    CHECK(h.items.count == 0);
    CHECK(realmrun_hero_combat_bonus(&h) == 0); /* level 1, no items */

    realmrun_hero_init(&h, NULL); /* NULL name = empty */
    CHECK(h.name[0] == '\0');
    realmrun_hero_init(NULL, "x"); /* no crash */
}

static void test_level_ladder(void)
{
    /* Placeholder ladder: {0,10,25,45,70,100,140,190,250,320}. */
    CHECK(realmrun_hero_level_for_xp(0) == 1);
    CHECK(realmrun_hero_level_for_xp(9) == 1);
    CHECK(realmrun_hero_level_for_xp(10) == 2);
    CHECK(realmrun_hero_level_for_xp(24) == 2);
    CHECK(realmrun_hero_level_for_xp(25) == 3);
    CHECK(realmrun_hero_level_for_xp(190) == 8);
    CHECK(realmrun_hero_level_for_xp(250) == 9);
    CHECK(realmrun_hero_level_for_xp(320) == REALMRUN_HERO_MAX_LEVEL);
    CHECK(realmrun_hero_level_for_xp(1000000) == REALMRUN_HERO_MAX_LEVEL); /* capped */
    CHECK(realmrun_hero_level_for_xp(-5) == 1);
}

static void test_gain_xp(void)
{
    realmrun_hero h;
    realmrun_hero_init(&h, "H");
    CHECK(realmrun_hero_gain_xp(&h, 9) == 0);  /* still level 1 */
    CHECK(h.level == 1);
    CHECK(realmrun_hero_gain_xp(&h, 1) == 1);  /* 10 -> level 2 */
    CHECK(h.level == 2);
    CHECK(realmrun_hero_gain_xp(&h, 60) == 3); /* xp 70 -> level 5 (jumps 2->5) */
    CHECK(h.level == 5 && h.xp == 70);

    /* Negative award clamps xp at 0 but never lowers the earned level in one
     * step below what the (now-floored) xp maps to. */
    realmrun_hero_init(&h, "H2");
    realmrun_hero_gain_xp(&h, 30); /* level 3, xp 30 */
    CHECK(h.level == 3);
    CHECK(realmrun_hero_gain_xp(&h, -1000) == 0); /* no levels gained */
    CHECK(h.xp == 0 && h.level == 1);

    CHECK(realmrun_hero_gain_xp(NULL, 5) == 0);
}

static void test_xp_awards(void)
{
    /* Only three [HEROES] XP keys present; the rest stay MISSING -> 0. */
    static const char *rul =
        "[HEROES]\n"
        "XPForEasyQuest = 5\n"
        "XPForHardQuest = 25\n"
        "XPForSearching = 3\n";
    realmrun_rules rules;
    load_rules(rul, &rules);

    CHECK(realmrun_hero_xp_for_event(&rules, REALMRUN_HERO_XP_EASY_QUEST) == 5);
    CHECK(realmrun_hero_xp_for_event(&rules, REALMRUN_HERO_XP_HARD_QUEST) == 25);
    CHECK(realmrun_hero_xp_for_event(&rules, REALMRUN_HERO_XP_SEARCHING) == 3);
    /* MISSING key -> 0 (its neutral placeholder), never a guessed value. */
    CHECK(realmrun_hero_xp_for_event(&rules, REALMRUN_HERO_XP_BLESSING) == 0);
    CHECK(realmrun_hero_xp_for_event(NULL, REALMRUN_HERO_XP_EASY_QUEST) == 0);

    realmrun_hero h;
    realmrun_hero_init(&h, "Q");
    CHECK(realmrun_hero_award(&h, &rules, REALMRUN_HERO_XP_HARD_QUEST) == 2); /* 25 -> L3 */
    CHECK(h.xp == 25 && h.level == 3);
    realmrun_hero_award(&h, &rules, REALMRUN_HERO_XP_EASY_QUEST); /* +5 -> 30, still L3 */
    CHECK(h.xp == 30 && h.level == 3);
}

/* Build a 216-B ITM buffer with junk fill, a NUL-terminated name + id, and a
 * value u16 @0xb4 (S-M1-02 recipe) so the adapter exercises stop-at-NUL. */
static void make_itm(uint8_t buf[216], const char *name, const char *id, uint16_t value)
{
    memset(buf, 0xAB, 216); /* uninitialised-host-memory junk */
    size_t n = strlen(name);
    memcpy(buf + 0x00, name, n);
    buf[0x00 + n] = 0x00; /* terminator inside the 32-B slot */
    size_t m = strlen(id);
    memcpy(buf + 0xa0, id, m);
    buf[0xa0 + m] = 0x00; /* terminator inside the 16-B slot */
    buf[0xb4] = (uint8_t)(value & 0xff);
    buf[0xb5] = (uint8_t)(value >> 8);
}

static void test_item_adapter(void)
{
    uint8_t buf[216];
    make_itm(buf, "Sword", "sword1", 1234);
    realmrun_itm itm;
    CHECK(realmrun_itm_read(buf, sizeof(buf), &itm) == REALMRUN_OK);

    realmrun_item it;
    CHECK(realmrun_item_from_itm(&itm, &it) == REALMRUN_OK);
    CHECK(strcmp(it.name, "Sword") == 0); /* stopped at NUL, junk ignored */
    CHECK(strcmp(it.id, "sword1") == 0);
    CHECK(it.value == 1234);
    CHECK(it.combat_bonus == 0); /* (?) no ITM field proven */
    CHECK(it.occupied == 1);

    CHECK(realmrun_item_from_itm(NULL, &it) == REALMRUN_E_INVALID);
    CHECK(realmrun_item_from_itm(&itm, NULL) == REALMRUN_E_INVALID);
}

static realmrun_item mk_item(const char *name, long bonus)
{
    realmrun_item it;
    memset(&it, 0, sizeof(it));
    strncpy(it.name, name, sizeof(it.name) - 1);
    it.combat_bonus = bonus;
    it.occupied = 1;
    return it;
}

static void test_satchel(void)
{
    realmrun_inventory inv;
    realmrun_inventory_init(&inv);
    CHECK(inv.count == 0);
    CHECK(realmrun_inventory_at(&inv, 0) == NULL);

    /* Equip up to the cap, then overflow is refused. */
    int slot = -1;
    for (int i = 0; i < REALMRUN_ITEM_SLOTS; i++) {
        realmrun_item it = mk_item("ring", i + 1);
        CHECK(realmrun_item_equip(&inv, &it, &slot) == REALMRUN_OK);
        CHECK(slot == i);
    }
    CHECK(inv.count == REALMRUN_ITEM_SLOTS);
    realmrun_item extra = mk_item("ring", 99);
    CHECK(realmrun_item_equip(&inv, &extra, &slot) == REALMRUN_E_OVERRUN);
    CHECK(inv.count == REALMRUN_ITEM_SLOTS); /* unchanged */

    /* combat_bonus sum = 1+2+3+4. */
    CHECK(realmrun_inventory_combat_bonus(&inv) == (long)(1 + 2 + 3 + 4));

    /* Drop frees a slot (bounds + empty checks). */
    realmrun_item dropped;
    CHECK(realmrun_item_drop(&inv, 1, &dropped) == REALMRUN_OK);
    CHECK(dropped.combat_bonus == 2);
    CHECK(inv.count == REALMRUN_ITEM_SLOTS - 1);
    CHECK(realmrun_inventory_at(&inv, 1) == NULL);
    CHECK(realmrun_item_drop(&inv, 1, NULL) == REALMRUN_E_NOT_FOUND); /* already empty */
    CHECK(realmrun_item_drop(&inv, -1, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_item_drop(&inv, REALMRUN_ITEM_SLOTS, NULL) == REALMRUN_E_INVALID);

    /* Equip refills the freed slot. */
    realmrun_item it = mk_item("amulet", 7);
    CHECK(realmrun_item_equip(&inv, &it, &slot) == REALMRUN_OK);
    CHECK(slot == 1);
}

static void test_transfer(void)
{
    realmrun_inventory a, b;
    realmrun_inventory_init(&a);
    realmrun_inventory_init(&b);
    realmrun_item it = mk_item("gem", 5);
    CHECK(realmrun_item_equip(&a, &it, NULL) == REALMRUN_OK);

    int dst = -1;
    CHECK(realmrun_item_transfer(&a, 0, &b, &dst) == REALMRUN_OK);
    CHECK(dst == 0);
    CHECK(a.count == 0 && b.count == 1);
    CHECK(realmrun_inventory_at(&a, 0) == NULL);
    CHECK(strcmp(realmrun_inventory_at(&b, 0)->name, "gem") == 0);

    /* Empty source / bad slot / same satchel refused. */
    CHECK(realmrun_item_transfer(&a, 0, &b, NULL) == REALMRUN_E_NOT_FOUND);
    CHECK(realmrun_item_transfer(&b, -1, &a, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_item_transfer(&b, 0, &b, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_item_transfer(NULL, 0, &a, NULL) == REALMRUN_E_INVALID);

    /* Full destination -> nothing moves. */
    realmrun_inventory full;
    realmrun_inventory_init(&full);
    for (int i = 0; i < REALMRUN_ITEM_SLOTS; i++) {
        realmrun_item x = mk_item("x", i);
        realmrun_item_equip(&full, &x, NULL);
    }
    CHECK(realmrun_item_transfer(&b, 0, &full, NULL) == REALMRUN_E_OVERRUN);
    CHECK(b.count == 1); /* source untouched */
    CHECK(full.count == REALMRUN_ITEM_SLOTS);
}

static void test_combat_bonus_components(void)
{
    realmrun_hero h;
    realmrun_hero_init(&h, "Lord");
    realmrun_hero_gain_xp(&h, 25); /* level 3 -> (3-1)*PH = 2 */
    CHECK(realmrun_hero_combat_bonus(&h) == 2 * REALMRUN_HERO_PH_LEVEL_BONUS);

    realmrun_item sword = mk_item("sword", 4);
    realmrun_item ring = mk_item("ring", 1);
    realmrun_item_equip(&h.items, &sword, NULL);
    realmrun_item_equip(&h.items, &ring, NULL);
    CHECK(realmrun_hero_combat_bonus(&h) == 2 * REALMRUN_HERO_PH_LEVEL_BONUS + 5);
}

/* The hero combat bonus is designed to be summed into a battling stack's
 * bonus_leadership_chaos bucket (combat.h), which the default leadership/hero
 * modifier adds into every duel under its own *Limit band. This proves the
 * hook plugs into the existing pipeline additively: a large hero bonus must
 * raise the attacker's win rate across seeds. */
static int attacker_wins_over_seeds(long leadership_bonus, int n_seeds)
{
    int wins = 0;
    for (int seed = 0; seed < n_seeds; seed++) {
        realmrun_combat_stack atk, def;
        realmrun_combat_stack_init(&atk);
        realmrun_combat_stack_init(&def);
        realmrun_combat_stack_add(&atk, realmrun_combat_unit_make("a", 3, 4, 1 /*hero*/));
        realmrun_combat_stack_add(&def, realmrun_combat_unit_make("d", 3, 4, 0));
        atk.bonus_leadership_chaos = leadership_bonus; /* <-- hero hook feeds this */

        realmrun_rng rng;
        realmrun_rng_seed(&rng, (uint64_t)seed);
        realmrun_combat_result res;
        /* rules NULL = no clamps, so the additive bonus passes through. */
        CHECK(realmrun_combat_resolve(&atk, &def, NULL, NULL, &rng, NULL, 0, NULL, &res) ==
              REALMRUN_OK);
        if (res.outcome == REALMRUN_COMBAT_ATTACKER_WINS) wins++;
    }
    return wins;
}

static void test_combat_integration(void)
{
    const int N = 200;
    int base = attacker_wins_over_seeds(0, N);
    realmrun_hero h;
    realmrun_hero_init(&h, "Champion");
    realmrun_hero_gain_xp(&h, 190); /* max level */
    realmrun_item blade = mk_item("blade", 20);
    realmrun_item_equip(&h.items, &blade, NULL);
    long bonus = realmrun_hero_combat_bonus(&h);
    CHECK(bonus > 0);
    int boosted = attacker_wins_over_seeds(bonus, N);
    /* Additive leadership/item bonus must help the attacker. */
    CHECK(boosted > base);
}

static void write_u16_le(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xffu);
    dst[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void pack_effect_slot(uint8_t out[REALMRUN_EFFECT_SLOT_SIZE],
                             uint16_t code, uint16_t p1, uint16_t p2,
                             const char *ref, uint8_t junk_fill)
{
    memset(out, junk_fill, REALMRUN_EFFECT_SLOT_SIZE);
    write_u16_le(out + 0x00, code);
    write_u16_le(out + 0x02, p1);
    write_u16_le(out + 0x04, p2);
    if (ref) {
        size_t n = strlen(ref);
        if (n > REALMRUN_EFFECT_REF_LEN) n = REALMRUN_EFFECT_REF_LEN;
        memcpy(out + 0x06, ref, n);
        if (n < REALMRUN_EFFECT_REF_LEN) {
            out[0x06 + n] = 0x00; /* NUL before trailing junk_fill bytes */
        }
    } else {
        out[0x06] = 0x00;
    }
}

static void write_nul_slot(uint8_t *dst, size_t slot_len,
                           const char *s, uint8_t junk_fill)
{
    memset(dst, junk_fill, slot_len);
    size_t n = s ? strlen(s) : 0;
    if (n >= slot_len) n = slot_len - 1;
    if (n > 0) memcpy(dst, s, n);
    dst[n] = 0x00;
}

static void test_item_effects_and_bounds(void)
{
    /* 1. 216-B synthetic .ITM with 2 active EffectSlots (@0xb8, @0xc8). */
    uint8_t buf216[REALMRUN_ITM_SIZE_MIN];
    make_itm(buf216, "Twin Ring", "itm_twin", 450);
    pack_effect_slot(buf216 + REALMRUN_ITM_EFFECTS_OFF,
                     REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "", 0xCC);
    pack_effect_slot(buf216 + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                     REALMRUN_EFFECT_GROUP_MOVE, 4, 0, "", 0xDD);

    realmrun_itm itm;
    CHECK(realmrun_itm_read(buf216, sizeof(buf216), &itm) == REALMRUN_OK);
    realmrun_item it;
    CHECK(realmrun_item_from_itm(&itm, &it) == REALMRUN_OK);
    CHECK(strcmp(it.name, "Twin Ring") == 0);
    CHECK(strcmp(it.id, "itm_twin") == 0);
    CHECK(it.value == 450);
    CHECK(it.combat_bonus == 0); /* P0-WIRE-ITEMS: 8 is bearer-scoped (not the scalar); no 24/28 slot */
    CHECK(it.occupied == 1);
    CHECK(it.effect_count == 2);
    CHECK(it.effects[0].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(it.effects[0].param1 == 2 && it.effects[0].param2 == 0);
    CHECK(it.effects[0].ref_code[0] == '\0');
    CHECK(it.effects[1].effect_code == REALMRUN_EFFECT_GROUP_MOVE);
    CHECK(it.effects[1].param1 == 4 && it.effects[1].param2 == 0);
    CHECK(it.effects[1].ref_code[0] == '\0');

    /* Direct raw-buffer reader produces identical result. */
    realmrun_item it_direct;
    CHECK(realmrun_item_read(buf216, sizeof(buf216), &it_direct) == REALMRUN_OK);
    CHECK(it_direct.effect_count == 2);
    CHECK(it_direct.effects[0].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(it_direct.effects[1].effect_code == REALMRUN_EFFECT_GROUP_MOVE);

    /* Slot accessors and active-effect filter. */
    const realmrun_effect_slot *s0 = realmrun_item_effect_at(&it, 0);
    const realmrun_effect_slot *s1 = realmrun_item_effect_at(&it, 1);
    CHECK(s0 != NULL && s0->effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(s1 != NULL && s1->effect_code == REALMRUN_EFFECT_GROUP_MOVE);
    CHECK(realmrun_item_effect_at(&it, -1) == NULL);
    CHECK(realmrun_item_effect_at(&it, 2) == NULL);
    CHECK(realmrun_item_effect_at(NULL, 0) == NULL);

    realmrun_effect_slot active[2];
    CHECK(realmrun_item_active_effects(&it, active, 2) == 2);
    CHECK(active[0].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(active[1].effect_code == REALMRUN_EFFECT_GROUP_MOVE);
    CHECK(realmrun_item_active_effects(&it, NULL, 0) == 2);
    memset(active, 0, sizeof(active));
    CHECK(realmrun_item_active_effects(&it, active, 1) == 2);
    CHECK(active[0].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(active[1].effect_code == 0);
    CHECK(realmrun_item_active_effects(NULL, active, 2) == 0);

    /* 2. 218-B synthetic .ITM with 1 active slot (@0xb8) + 1 empty slot (@0xc8). */
    uint8_t buf218[REALMRUN_ITM_SIZE_MAX];
    memcpy(buf218, buf216, REALMRUN_ITM_SIZE_MIN);
    buf218[216] = 0x00;
    buf218[217] = 0x00;
    pack_effect_slot(buf218 + REALMRUN_ITM_EFFECTS_OFF,
                     REALMRUN_EFFECT_PERSONAL_FLIGHT, 0, 0, "", 0xEE);
    pack_effect_slot(buf218 + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                     REALMRUN_EFFECT_NONE, 0, 0, "", 0xFF);
    CHECK(realmrun_item_read(buf218, sizeof(buf218), &it) == REALMRUN_OK);
    CHECK(it.effect_count == 1);
    CHECK(it.effects[0].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT);
    CHECK(it.effects[1].effect_code == REALMRUN_EFFECT_NONE);
    CHECK(it.effects[1].param1 == 0 && it.effects[1].param2 == 0);
    CHECK(it.effects[1].ref_code[0] == '\0');
    CHECK(realmrun_item_effect_at(&it, 0) != NULL &&
          realmrun_item_effect_at(&it, 0)->effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT);
    CHECK(realmrun_item_effect_at(&it, 1) == NULL);
    memset(active, 0, sizeof(active));
    CHECK(realmrun_item_active_effects(&it, active, 2) == 1);
    CHECK(active[0].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT);
    CHECK(active[1].effect_code == REALMRUN_EFFECT_NONE);

    /* 3. Both slots empty (effect_code == 0). */
    pack_effect_slot(buf216 + REALMRUN_ITM_EFFECTS_OFF,
                     REALMRUN_EFFECT_NONE, 0, 0, "", 0xAA);
    pack_effect_slot(buf216 + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                     REALMRUN_EFFECT_NONE, 0, 0, "", 0xBB);
    CHECK(realmrun_item_read(buf216, sizeof(buf216), &it) == REALMRUN_OK);
    CHECK(it.effect_count == 0);
    CHECK(realmrun_item_effect_at(&it, 0) == NULL);
    CHECK(realmrun_item_effect_at(&it, 1) == NULL);
    CHECK(realmrun_item_active_effects(&it, active, 2) == 0);

    /* 4. Truncated and invalid .ITM inputs. */
    CHECK(realmrun_item_read(NULL, 216, &it) == REALMRUN_E_INVALID);
    CHECK(realmrun_item_read(buf216, 216, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_item_read(buf216, 0, &it) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_item_read(buf216, REALMRUN_ITM_EFFECTS_OFF, &it) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_item_read(buf216, REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE, &it) ==
          REALMRUN_E_TRUNCATED);
    CHECK(realmrun_item_read(buf216, REALMRUN_ITM_SIZE_MIN - 1, &it) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_item_read(buf218, REALMRUN_ITM_SIZE_MAX + 1, &it) == REALMRUN_E_INVALID);

    static const size_t k_short_lens[] = { 0, 0xb7, 0xb8, 0xc7, 0xc8, 0xd7 };
    for (size_t i = 0; i < sizeof(k_short_lens) / sizeof(k_short_lens[0]); i++) {
        realmrun_itm short_itm = itm;
        short_itm.raw_len = k_short_lens[i];
        CHECK(realmrun_item_from_itm(&short_itm, &it) == REALMRUN_E_TRUNCATED);
    }
    realmrun_itm over_itm = itm;
    over_itm.raw_len = REALMRUN_ITM_SIZE_MAX + 1;
    CHECK(realmrun_item_from_itm(&over_itm, &it) == REALMRUN_E_INVALID);
}

/* Build a synthetic 1380-B .HER record with invented titles, thresholds,
 * AP grants, class skills/spells (including edge levels 1 & 10 and an empty
 * EffectSlot at level 7), and AP costs. */
static void make_synthetic_her(uint8_t buf[REALMRUN_HER_SIZE])
{
    memset(buf, 0xA5, REALMRUN_HER_SIZE);
    memset(buf + REALMRUN_HER_TITLE_PAD0_OFF, 0x00, REALMRUN_HER_TITLE_LEN);
    memset(buf + REALMRUN_HER_TITLE_PAD1_OFF, 0x00, 35);

    write_nul_slot(buf + 0x00, 32, "Synthetic Class", 0xB1);
    write_nul_slot(buf + 0x20, 32, "Synthetic Class", 0xB2);
    write_nul_slot(buf + 0x40, 128, "Synthetic hero class description.", 0xB3);
    write_nul_slot(buf + 0xc0, 9, "synhero", 0xB4);
    write_nul_slot(buf + 0xc9, 9, "synheroM", 0xB5);
    write_nul_slot(buf + 0xd2, 9, "synheroF", 0xB6);

    static const char *const k_male[REALMRUN_HERO_LEVELS] = {
        "RankM1", "RankM2", "RankM3", "RankM4", "RankM5",
        "RankM6", "RankM7", "RankM8", "RankM9", "RankM10"
    };
    static const char *const k_female[REALMRUN_HERO_LEVELS] = {
        "RankF1", "RankF2", "RankF3", "RankF4", "RankF5",
        "RankF6", "RankF7", "RankF8", "RankF9", "RankF10"
    };
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        write_nul_slot(buf + REALMRUN_HER_MALE_TITLES_OFF + (size_t)i * 32u,
                       32, k_male[i], 0xC0);
        write_nul_slot(buf + REALMRUN_HER_FEMALE_TITLES_OFF + (size_t)i * 32u,
                       32, k_female[i], 0xD0);
    }

    /* starting_ap (?) @0x3d2 = 4 (synthetic). */
    write_u16_le(buf + REALMRUN_HER_STARTING_AP_OFF, 4);

    /* 8 ascending synthetic thresholds + 2 trailing 0s @0x3d4. */
    static const uint16_t k_xp[REALMRUN_HERO_LEVELS] = {
        15, 35, 65, 105, 155, 215, 285, 365, 0, 0
    };
    /* Synthetic AP grants @0x3e8 ([0..8] > 0, [9] == 0). */
    static const uint16_t k_ap[REALMRUN_HERO_LEVELS] = {
        1, 2, 2, 3, 3, 4, 4, 5, 6, 0
    };
    /* Synthetic AP costs @0x49c (1..4). */
    static const uint16_t k_cost[REALMRUN_HERO_LEVELS] = {
        1, 1, 2, 2, 2, 3, 1, 3, 3, 4
    };
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        write_u16_le(buf + REALMRUN_HER_XP_THRESH_OFF + (size_t)i * 2u, k_xp[i]);
        write_u16_le(buf + REALMRUN_HER_AP_GRANTS_OFF + (size_t)i * 2u, k_ap[i]);
        write_u16_le(buf + REALMRUN_HER_AP_COSTS_OFF + (size_t)i * 2u, k_cost[i]);
    }

    /* 10 class_skills EffectSlots @0x3fc..0x49b:
     * - level 1 (slot 0): LEADERSHIP (+1)
     * - level 2 (slot 1): PERSONAL_MOVE (+4)
     * - level 3 (slot 2): LEARN_SPELL "spl_tst1"
     * - level 4 (slot 3): PERSONAL_STR (+2)
     * - level 5 (slot 4): ENGINEERING (2)
     * - level 6 (slot 5): LEARN_SPELL "SPL_SUM1"
     * - level 7 (slot 6): NONE (empty EffectSlot to test empty slot handling)
     * - level 8 (slot 7): PERSONAL_HITS (+1)
     * - level 9 (slot 8): GROUP_WALLS (+1)
     * - level 10 (slot 9): LEARN_SPELL "spl_top9" */
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 0u * 16u,
                     REALMRUN_EFFECT_LEADERSHIP, 1, 0, "", 0xE0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 1u * 16u,
                     REALMRUN_EFFECT_PERSONAL_MOVE, 4, 0, "", 0xE1);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 2u * 16u,
                     REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "spl_tst1", 0xE2);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 3u * 16u,
                     REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "", 0xE3);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 4u * 16u,
                     REALMRUN_EFFECT_ENGINEERING, 2, 0, "", 0xE4);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 5u * 16u,
                     REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "SPL_SUM1", 0xE5);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 6u * 16u,
                     REALMRUN_EFFECT_NONE, 0, 0, "", 0xE6);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 7u * 16u,
                     REALMRUN_EFFECT_PERSONAL_HITS, 1, 0, "", 0xE7);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 8u * 16u,
                     REALMRUN_EFFECT_GROUP_WALLS, 1, 0, "", 0xE8);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 9u * 16u,
                     REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "spl_top9", 0xE9);
}

static void test_her_progression_and_skills(void)
{
    uint8_t buf[REALMRUN_HER_SIZE];
    make_synthetic_her(buf);

    realmrun_her her;
    CHECK(realmrun_her_read(buf, sizeof(buf), &her) == REALMRUN_OK);

    realmrun_hero h;
    CHECK(realmrun_hero_from_her(&her, &h) == REALMRUN_OK);
    CHECK(strcmp(h.name, "Synthetic Class") == 0);
    CHECK(h.xp == 0 && h.level == 1);
    CHECK(h.has_class == 1);
    CHECK(h.starting_ap == 4);

    /* Direct raw-buffer reader produces the same decoded hero fields. */
    realmrun_hero h_direct;
    CHECK(realmrun_hero_read_her(buf, sizeof(buf), &h_direct) == REALMRUN_OK);
    CHECK(h_direct.has_class == 1 && h_direct.starting_ap == 4);
    CHECK(strcmp(h_direct.name, "Synthetic Class") == 0);

    /* Titles at edge levels 1 and 10 and out-of-range checks. */
    CHECK(strcmp(realmrun_hero_title_for_level(&h, 1, 0), "RankM1") == 0);
    CHECK(strcmp(realmrun_hero_title_for_level(&h, 1, 1), "RankF1") == 0);
    CHECK(strcmp(realmrun_hero_title_for_level(&h, 5, 0), "RankM5") == 0);
    CHECK(strcmp(realmrun_hero_title_for_level(&h, 10, 0), "RankM10") == 0);
    CHECK(strcmp(realmrun_hero_title_for_level(&h, 10, 1), "RankF10") == 0);
    CHECK(realmrun_hero_title_for_level(&h, 0, 0) == NULL);
    CHECK(realmrun_hero_title_for_level(&h, 11, 0) == NULL);
    CHECK(realmrun_hero_title_for_level(NULL, 1, 0) == NULL);

    /* Full 32-byte non-NUL-terminated title slots clamp at 32 chars without
     * bleeding into the adjacent slot. */
    uint8_t buf_nonul[REALMRUN_HER_SIZE];
    make_synthetic_her(buf_nonul);
    static const char k_full_m32[REALMRUN_HER_TITLE_LEN] =
        "M2345678901234567890123456789012";
    static const char k_full_f32[REALMRUN_HER_TITLE_LEN] =
        "F2345678901234567890123456789012";
    memcpy(buf_nonul + REALMRUN_HER_MALE_TITLES_OFF,
           k_full_m32, REALMRUN_HER_TITLE_LEN);
    memcpy(buf_nonul + REALMRUN_HER_FEMALE_TITLES_OFF,
           k_full_f32, REALMRUN_HER_TITLE_LEN);
    realmrun_hero h_nonul;
    CHECK(realmrun_hero_read_her(buf_nonul, sizeof(buf_nonul), &h_nonul) == REALMRUN_OK);
    const char *tm1 = realmrun_hero_title_for_level(&h_nonul, 1, 0);
    const char *tf1 = realmrun_hero_title_for_level(&h_nonul, 1, 1);
    CHECK(tm1 != NULL && strlen(tm1) == REALMRUN_HER_TITLE_LEN);
    CHECK(memcmp(tm1, k_full_m32, REALMRUN_HER_TITLE_LEN) == 0);
    CHECK(tm1[REALMRUN_HER_TITLE_LEN] == '\0');
    CHECK(tf1 != NULL && strlen(tf1) == REALMRUN_HER_TITLE_LEN);
    CHECK(memcmp(tf1, k_full_f32, REALMRUN_HER_TITLE_LEN) == 0);
    CHECK(tf1[REALMRUN_HER_TITLE_LEN] == '\0');
    CHECK(strcmp(realmrun_hero_title_for_level(&h_nonul, 2, 0), "RankM2") == 0);
    CHECK(strcmp(realmrun_hero_title_for_level(&h_nonul, 2, 1), "RankF2") == 0);

    /* AP grants: level 1 returns 0 (starting_ap stays separate on h.starting_ap);
     * levels 2..10 return ap_grants[0..8]; out-of-range / NULL return 0. */
    CHECK(realmrun_hero_ap_grant_for_level(&h, 1) == 0);
    CHECK(realmrun_hero_ap_grant_for_level(&h, 2) == 1);
    CHECK(realmrun_hero_ap_grant_for_level(&h, 3) == 2);
    CHECK(realmrun_hero_ap_grant_for_level(&h, 9) == 5);
    CHECK(realmrun_hero_ap_grant_for_level(&h, 10) == 6);
    CHECK(realmrun_hero_ap_grant_for_level(&h, 0) == 0);
    CHECK(realmrun_hero_ap_grant_for_level(&h, -1) == 0);
    CHECK(realmrun_hero_ap_grant_for_level(&h, 11) == 0);
    CHECK(realmrun_hero_ap_grant_for_level(NULL, 2) == 0);

    /* Class skill/spell accessor at edge levels 1 and 10, spell slots, empty
     * EffectSlot at level 7, and out-of-range levels. */
    uint16_t ap_cost = 99;
    const realmrun_effect_slot *sk1 = realmrun_hero_skill_for_level(&h, 1, &ap_cost);
    CHECK(sk1 != NULL);
    CHECK(sk1->effect_code == REALMRUN_EFFECT_LEADERSHIP);
    CHECK(sk1->param1 == 1 && sk1->param2 == 0);
    CHECK(sk1->ref_code[0] == '\0');
    CHECK(ap_cost == 1);

    const realmrun_effect_slot *sk3 = realmrun_hero_skill_for_level(&h, 3, &ap_cost);
    CHECK(sk3 != NULL);
    CHECK(sk3->effect_code == REALMRUN_EFFECT_LEARN_SPELL);
    CHECK(sk3->param1 == 0 && sk3->param2 == 0);
    CHECK(strcmp(sk3->ref_code, "spl_tst1") == 0);
    CHECK(ap_cost == 2);

    const realmrun_effect_slot *sk7 = realmrun_hero_skill_for_level(&h, 7, &ap_cost);
    CHECK(sk7 != NULL);
    CHECK(sk7->effect_code == REALMRUN_EFFECT_NONE);
    CHECK(sk7->param1 == 0 && sk7->param2 == 0);
    CHECK(sk7->ref_code[0] == '\0');
    CHECK(ap_cost == 1);

    const realmrun_effect_slot *sk10 = realmrun_hero_skill_for_level(&h, 10, &ap_cost);
    CHECK(sk10 != NULL);
    CHECK(sk10->effect_code == REALMRUN_EFFECT_LEARN_SPELL);
    CHECK(sk10->param1 == 0 && sk10->param2 == 0);
    CHECK(strcmp(sk10->ref_code, "spl_top9") == 0);
    CHECK(ap_cost == 4);
    CHECK(realmrun_hero_skill_for_level(&h, 10, NULL) == sk10);

    ap_cost = 77;
    CHECK(realmrun_hero_skill_for_level(&h, 0, &ap_cost) == NULL && ap_cost == 0);
    ap_cost = 77;
    CHECK(realmrun_hero_skill_for_level(&h, -1, &ap_cost) == NULL && ap_cost == 0);
    ap_cost = 77;
    CHECK(realmrun_hero_skill_for_level(&h, 11, &ap_cost) == NULL && ap_cost == 0);
    ap_cost = 77;
    CHECK(realmrun_hero_skill_for_level(NULL, 1, &ap_cost) == NULL && ap_cost == 0);

    /* XP progression using .HER xp_thresholds (with trailing 0s at [8],[9]). */
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 0) == 1);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, -10) == 1);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 14) == 1);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 15) == 2);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 35) == 3);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 365) == 9);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 9999) == 9);
    CHECK(realmrun_hero_level_for_her_xp(NULL, 100) == 1);

    /* realmrun_hero_gain_xp uses h.xp_thresholds when h.has_class == 1. */
    CHECK(realmrun_hero_gain_xp(&h, 14) == 0 && h.level == 1);
    CHECK(realmrun_hero_gain_xp(&h, 1) == 1 && h.level == 2);
    CHECK(realmrun_hero_gain_xp(&h, 350) == 7 && h.level == 9);

    /* When xp_thresholds[8] is populated, hero can reach edge level 10. */
    h.xp_thresholds[8] = 450;
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 449) == 9);
    CHECK(realmrun_hero_level_for_her_xp(h.xp_thresholds, 450) == 10);
    CHECK(realmrun_hero_gain_xp(&h, 85) == 1 && h.level == 10);

    /* 0-anchored xp_thresholds table ({0, 10, 25, ..., 0}) also works. */
    uint16_t zero_anchored[REALMRUN_HERO_LEVELS] = { 0, 10, 25, 50, 0, 0, 0, 0, 0, 0 };
    CHECK(realmrun_hero_level_for_her_xp(zero_anchored, 0) == 1);
    CHECK(realmrun_hero_level_for_her_xp(zero_anchored, 10) == 2);
    CHECK(realmrun_hero_level_for_her_xp(zero_anchored, 50) == 4);
    CHECK(realmrun_hero_level_for_her_xp(zero_anchored, 500) == 4);

    /* realmrun_hero_bind_her preserves existing hero name/xp/items and
     * recomputes h->level from the bound xp_thresholds and current xp without
     * reporting a level-up. */
    realmrun_hero custom;
    realmrun_hero_init(&custom, "Custom Hero");
    realmrun_item ring = mk_item("ring", 3);
    realmrun_item_equip(&custom.items, &ring, NULL);
    /* Before binding: xp=155 maps to level 7 on the synthetic fallback ladder
     * ({0,10,25,45,70,100,140,190,...}), whereas .HER xp_thresholds
     * ({15,35,65,105,155,215,285,365,0,0}) maps xp=155 to level 6 (idx 4 + 2). */
    CHECK(realmrun_hero_gain_xp(&custom, 155) == 6);
    CHECK(custom.xp == 155 && custom.level == 7);
    CHECK(realmrun_hero_bind_her(&custom, &her) == REALMRUN_OK);
    CHECK(strcmp(custom.name, "Custom Hero") == 0);
    CHECK(custom.xp == 155);
    CHECK(custom.level == 6);
    CHECK(custom.items.count == 1);
    CHECK(custom.has_class == 1 && custom.starting_ap == 4);
    CHECK(realmrun_hero_gain_xp(&custom, 0) == 0 && custom.level == 6);
    CHECK(realmrun_hero_gain_xp(&custom, 60) == 1 && custom.level == 7);

    /* realmrun_hero_bind_her falls back to her->class_name when h->name is
     * empty, and also recomputes level when .HER thresholds map existing XP to
     * a higher level than the synthetic ladder. */
    uint8_t buf_fast[REALMRUN_HER_SIZE];
    make_synthetic_her(buf_fast);
    write_u16_le(buf_fast + REALMRUN_HER_XP_THRESH_OFF + 0u, 5);
    write_u16_le(buf_fast + REALMRUN_HER_XP_THRESH_OFF + 2u, 15);
    write_u16_le(buf_fast + REALMRUN_HER_XP_THRESH_OFF + 4u, 20);
    realmrun_her her_fast;
    CHECK(realmrun_her_read(buf_fast, sizeof(buf_fast), &her_fast) == REALMRUN_OK);
    realmrun_hero unnamed;
    realmrun_hero_init(&unnamed, NULL);
    CHECK(unnamed.name[0] == '\0');
    CHECK(realmrun_hero_gain_xp(&unnamed, 20) == 1); /* synthetic level 2 (10..24) */
    CHECK(unnamed.xp == 20 && unnamed.level == 2);
    CHECK(realmrun_hero_bind_her(&unnamed, &her_fast) == REALMRUN_OK);
    CHECK(strcmp(unnamed.name, "Synthetic Class") == 0);
    CHECK(unnamed.xp == 20 && unnamed.level == 4); /* .HER threshold idx 2 = 20 -> L4 */
    CHECK(realmrun_hero_gain_xp(&unnamed, 0) == 0 && unnamed.level == 4);

    /* Truncated and invalid .HER inputs. */
    CHECK(realmrun_hero_from_her(NULL, &h) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_from_her(&her, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_bind_her(NULL, &her) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_bind_her(&h, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_read_her(NULL, sizeof(buf), &h) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_read_her(buf, sizeof(buf), NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_read_her(buf, 0, &h) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_hero_read_her(buf, REALMRUN_HER_SKILLS_OFF, &h) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_hero_read_her(buf, REALMRUN_HER_PROGRESSION_END - 1, &h) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_hero_read_her(buf, REALMRUN_HER_SIZE - 1, &h) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_hero_read_her(buf, REALMRUN_HER_SIZE + 1, &h) == REALMRUN_E_INVALID);

    static const size_t k_trunc_offsets[] = {
        0,
        REALMRUN_HER_MALE_TITLES_OFF,
        REALMRUN_HER_TITLE_PAD0_OFF - 1,
        REALMRUN_HER_FEMALE_TITLES_OFF,
        REALMRUN_HER_TITLE_PAD1_OFF - 1,
        REALMRUN_HER_STARTING_AP_OFF,
        REALMRUN_HER_XP_THRESH_OFF - 1,
        REALMRUN_HER_AP_GRANTS_OFF - 1,
        REALMRUN_HER_SKILLS_OFF - 1,
        REALMRUN_HER_AP_COSTS_OFF - 1,
        REALMRUN_HER_PROGRESSION_END - 1
    };
    for (size_t i = 0; i < sizeof(k_trunc_offsets) / sizeof(k_trunc_offsets[0]); i++) {
        realmrun_her short_her = her;
        short_her.raw_len = k_trunc_offsets[i];
        realmrun_hero untouched;
        realmrun_hero_init(&untouched, "KeepMe");
        CHECK(realmrun_hero_bind_her(&untouched, &short_her) == REALMRUN_E_TRUNCATED);
        CHECK(untouched.has_class == 0);
        CHECK(strcmp(untouched.name, "KeepMe") == 0);
        CHECK(realmrun_hero_from_her(&short_her, &untouched) == REALMRUN_E_TRUNCATED);
    }
}

static void test_ap_accrual_per_level(void)
{
    /* Classless hero has 0 AP and accrues 0 AP across level-ups. */
    realmrun_hero noclass;
    realmrun_hero_init(&noclass, "NoClass");
    CHECK(noclass.ap == 0 && realmrun_hero_ap(&noclass) == 0);
    CHECK(realmrun_hero_ap(NULL) == 0);
    CHECK(realmrun_hero_gain_xp(&noclass, 500) == 9);
    CHECK(noclass.level == 10);
    CHECK(noclass.ap == 0 && realmrun_hero_ap(&noclass) == 0);

    /* Class-bound hero starts with starting_ap (4) and accrues
     * realmrun_hero_ap_grant_for_level(h, lvl) on each level-up:
     * k_ap = { 1 (L2), 2 (L3), 2 (L4), 3 (L5), 3 (L6), 4 (L7), 4 (L8), 5 (L9), 6 (L10), 0 }. */
    uint8_t buf[REALMRUN_HER_SIZE];
    make_synthetic_her(buf);
    realmrun_her her;
    CHECK(realmrun_her_read(buf, sizeof(buf), &her) == REALMRUN_OK);

    realmrun_hero h;
    CHECK(realmrun_hero_from_her(&her, &h) == REALMRUN_OK);
    CHECK(h.level == 1 && h.ap == 4 && realmrun_hero_ap(&h) == 4);

    /* Sub-threshold XP (xp=14 < 15) keeps level 1 and ap=4. */
    CHECK(realmrun_hero_gain_xp(&h, 14) == 0);
    CHECK(h.level == 1 && h.ap == 4);

    /* Level 1 -> 2 (xp=15): +ap_grants[0] (1) => 5. */
    CHECK(realmrun_hero_gain_xp(&h, 1) == 1);
    CHECK(h.level == 2 && h.ap == 5 && realmrun_hero_ap(&h) == 5);

    /* Level 2 -> 3 (xp=35): +ap_grants[1] (2) => 7. */
    CHECK(realmrun_hero_gain_xp(&h, 20) == 1);
    CHECK(h.level == 3 && h.ap == 7);

    /* Multi-level jump 3 -> 6 (xp=155): +ap_grants[2..4] (2+3+3=8) => 15. */
    CHECK(realmrun_hero_gain_xp(&h, 120) == 3);
    CHECK(h.level == 6 && h.ap == 15);

    /* Multi-level jump 6 -> 9 (xp=365): +ap_grants[5..7] (4+4+5=13) => 28. */
    CHECK(realmrun_hero_gain_xp(&h, 210) == 3);
    CHECK(h.level == 9 && h.ap == 28);

    /* Populate xp_thresholds[8] = 450 and advance 9 -> 10: +ap_grants[8] (6) => 34. */
    h.xp_thresholds[8] = 450;
    CHECK(realmrun_hero_gain_xp(&h, 85) == 1);
    CHECK(h.level == 10 && h.ap == 34);

    /* Extra XP at max level 10 grants 0 levels and 0 additional AP. */
    CHECK(realmrun_hero_gain_xp(&h, 500) == 0);
    CHECK(h.level == 10 && h.ap == 34);

    /* Binding a .HER class onto a hero that already has xp=155 (level 6) seeds
     * starting_ap (4) + grants for levels 2..6 (1+2+2+3+3 = 11) = 15. */
    realmrun_hero pre_xp;
    realmrun_hero_init(&pre_xp, "PreXP");
    (void)realmrun_hero_gain_xp(&pre_xp, 155);
    CHECK(pre_xp.ap == 0);
    CHECK(realmrun_hero_bind_her(&pre_xp, &her) == REALMRUN_OK);
    CHECK(pre_xp.level == 6 && pre_xp.ap == 15 && pre_xp.ap_granted_level == 6);
    CHECK(realmrun_hero_gain_xp(&pre_xp, 60) == 1); /* L6 -> L7 (+4 AP) */
    CHECK(pre_xp.level == 7 && pre_xp.ap == 19 && pre_xp.ap_granted_level == 7);

    /* fix1: negative XP delta must not allow re-granting AP for levels already
     * granted (ap_granted_level high-water mark), while keeping the documented
     * AP accounting (starting_ap + level-up grants - spent); bind_her resets it. */
    realmrun_hero neg;
    CHECK(realmrun_hero_from_her(&her, &neg) == REALMRUN_OK);
    CHECK(neg.level == 1 && neg.ap == 4 && neg.ap_granted_level == 1);
    /* Reach L4 (xp=65): grants L2 (1) + L3 (2) + L4 (2) = +5 => ap = 9. */
    CHECK(realmrun_hero_gain_xp(&neg, 65) == 3);
    CHECK(neg.level == 4 && neg.ap == 9 && neg.ap_granted_level == 4);
    /* Spend 1 AP on tier 1 => ap = 8. */
    CHECK(realmrun_hero_learn_skill(&neg, 1) == REALMRUN_OK);
    CHECK(neg.ap == 8);
    /* Negative XP drops hero back to L1 (xp=10): 0 levels gained, ap stays 8,
     * ap_granted_level stays 4. */
    CHECK(realmrun_hero_gain_xp(&neg, -55) == 0);
    CHECK(neg.xp == 10 && neg.level == 1 && neg.ap == 8 && neg.ap_granted_level == 4);
    /* Re-climbing L1 -> L3 (xp=35) and L3 -> L4 (xp=65) must NOT re-grant AP. */
    CHECK(realmrun_hero_gain_xp(&neg, 25) == 2);
    CHECK(neg.level == 3 && neg.ap == 8 && neg.ap_granted_level == 4);
    CHECK(realmrun_hero_gain_xp(&neg, 30) == 1);
    CHECK(neg.level == 4 && neg.ap == 8 && neg.ap_granted_level == 4);
    /* Drop to L1 (xp=0) and jump across high-water mark to L6 (xp=155):
     * grants AP only for newly reached levels L5 (3) + L6 (3) = +6 => ap = 14. */
    CHECK(realmrun_hero_gain_xp(&neg, -1000) == 0);
    CHECK(neg.xp == 0 && neg.level == 1 && neg.ap == 8 && neg.ap_granted_level == 4);
    CHECK(realmrun_hero_gain_xp(&neg, 155) == 5);
    CHECK(neg.level == 6 && neg.ap == 14 && neg.ap_granted_level == 6);
    /* Drop to L2 (xp=15) and re-bind via bind_her: resets ap_granted_level to 2
     * and ap to starting_ap (4) + grant(L2=1) = 5, so climbing L2 -> L3 grants +2. */
    CHECK(realmrun_hero_gain_xp(&neg, -140) == 0);
    CHECK(neg.xp == 15 && neg.level == 2);
    CHECK(realmrun_hero_bind_her(&neg, &her) == REALMRUN_OK);
    CHECK(neg.level == 2 && neg.ap == 5 && neg.ap_granted_level == 2);
    CHECK(realmrun_hero_gain_xp(&neg, 20) == 1);
    CHECK(neg.level == 3 && neg.ap == 7 && neg.ap_granted_level == 3);
}

static void test_learn_skill_and_spellbook(void)
{
    uint8_t buf[REALMRUN_HER_SIZE];
    make_synthetic_her(buf);
    realmrun_her her;
    CHECK(realmrun_her_read(buf, sizeof(buf), &her) == REALMRUN_OK);

    realmrun_hero h;
    CHECK(realmrun_hero_from_her(&her, &h) == REALMRUN_OK);
    CHECK(h.ap == 4);

    /* Failure cases: NULL hero, classless hero, bad tier indices, out of order. */
    realmrun_hero noclass;
    realmrun_hero_init(&noclass, "NoClass");
    noclass.ap = 99;
    CHECK(realmrun_hero_learn_skill(NULL, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill(&noclass, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_skill_learned(NULL, 1) == 0);
    CHECK(realmrun_hero_skill_learned(&noclass, 1) == 0);
    CHECK(realmrun_hero_learned_skills(NULL, NULL, 0) == 0);
    CHECK(realmrun_hero_learned_skills(&noclass, NULL, 0) == 0);
    CHECK(realmrun_hero_spell_count(NULL) == 0);
    CHECK(realmrun_hero_spell_count(&noclass) == 0);
    CHECK(realmrun_hero_spell_at(NULL, 0) == NULL);
    CHECK(realmrun_hero_spell_at(&noclass, 0) == NULL);
    CHECK(realmrun_hero_knows_spell(NULL, "spl_tst1") == 0);
    CHECK(realmrun_hero_knows_spell(&noclass, "spl_tst1") == 0);
    CHECK(realmrun_hero_learned_spells(NULL, NULL, 0) == 0);
    CHECK(realmrun_hero_learned_spells(&noclass, NULL, 0) == 0);

    CHECK(realmrun_hero_learn_skill(&h, 0) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill(&h, -1) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill(&h, 11) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill(&h, 99) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_skill_learned(&h, 0) == 0);
    CHECK(realmrun_hero_skill_learned(&h, 11) == 0);

    /* Out of order: tier 2 or tier 3 cannot be learned before tier 1. */
    CHECK(realmrun_hero_learn_skill(&h, 2) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill(&h, 3) == REALMRUN_E_INVALID);
    CHECK(h.ap == 4 && h.learned_skill_count == 0);

    /* Learn tier 1 (LEADERSHIP +1, cost 1 AP) -> ap = 3. */
    CHECK(realmrun_hero_learn_skill(&h, 1) == REALMRUN_OK);
    CHECK(h.ap == 3);
    CHECK(realmrun_hero_skill_learned(&h, 1) == 1);
    CHECK(realmrun_hero_skill_learned(&h, 2) == 0);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 1);
    CHECK(realmrun_hero_spell_count(&h) == 0);

    /* Duplicate learn of tier 1 rejected; out-of-order tier 3 still rejected. */
    CHECK(realmrun_hero_learn_skill(&h, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill(&h, 3) == REALMRUN_E_INVALID);
    CHECK(h.ap == 3 && h.learned_skill_count == 1);

    /* Learn tier 2 (PERSONAL_MOVE +4, cost 1 AP) -> ap = 2. */
    CHECK(realmrun_hero_learn_skill(&h, 2) == REALMRUN_OK);
    CHECK(h.ap == 2);
    CHECK(realmrun_hero_skill_learned(&h, 2) == 1);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 2);
    CHECK(realmrun_hero_spell_count(&h) == 0);

    /* Learn tier 3 (LEARN_SPELL "spl_tst1", cost 2 AP) -> ap = 0, spell added. */
    CHECK(realmrun_hero_learn_skill(&h, 3) == REALMRUN_OK);
    CHECK(h.ap == 0);
    CHECK(realmrun_hero_skill_learned(&h, 3) == 1);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 3);
    CHECK(realmrun_hero_spell_count(&h) == 1);
    CHECK(strcmp(realmrun_hero_spell_at(&h, 0), "spl_tst1") == 0);
    CHECK(realmrun_hero_spell_at(&h, 1) == NULL);
    CHECK(realmrun_hero_knows_spell(&h, "spl_tst1") == 1);
    CHECK(realmrun_hero_knows_spell(&h, "SPL_TST1") == 1);
    CHECK(realmrun_hero_knows_spell(&h, "SPL_TST1.SPL") == 1);
    CHECK(realmrun_hero_knows_spell(&h, "SPL_SUM1") == 0);
    CHECK(realmrun_hero_knows_spell(&h, "") == 0);
    CHECK(realmrun_hero_knows_spell(&h, NULL) == 0);

    /* Insufficient AP: tier 4 costs 2 AP, hero has 0 AP -> rejected. */
    CHECK(realmrun_hero_learn_skill(&h, 4) == REALMRUN_E_INVALID);
    CHECK(h.ap == 0 && realmrun_hero_skill_learned(&h, 4) == 0);

    /* Gain 1 level (L1 -> L2, +1 AP -> ap = 1): still insufficient for tier 4 (cost 2). */
    CHECK(realmrun_hero_gain_xp(&h, 15) == 1);
    CHECK(h.level == 2 && h.ap == 1);
    CHECK(realmrun_hero_learn_skill(&h, 4) == REALMRUN_E_INVALID);
    CHECK(h.ap == 1 && realmrun_hero_skill_learned(&h, 4) == 0);

    /* Unlock L10 and gain XP to L10 (+29 AP -> ap = 30), then purchase remaining tiers. */
    h.xp_thresholds[8] = 450;
    CHECK(realmrun_hero_gain_xp(&h, 435) == 8);
    CHECK(h.level == 10 && h.ap == 30);

    CHECK(realmrun_hero_learn_skill(&h, 4) == REALMRUN_OK); /* PERSONAL_STR +2, cost 2 -> 28 */
    CHECK(realmrun_hero_learn_skill(&h, 5) == REALMRUN_OK); /* ENGINEERING 2, cost 2 -> 26 */
    CHECK(realmrun_hero_learn_skill(&h, 6) == REALMRUN_OK); /* LEARN_SPELL "SPL_SUM1", cost 3 -> 23 */
    CHECK(h.ap == 23 && realmrun_hero_spell_count(&h) == 2);

    /* Tier 7 is an empty slot (effect_code == 0): direct purchase rejected as bad tier. */
    CHECK(realmrun_hero_learn_skill(&h, 7) == REALMRUN_E_INVALID);
    CHECK(h.ap == 23 && realmrun_hero_skill_learned(&h, 7) == 0);

    /* Out of order across empty tier 7: tier 9 cannot be learned before tier 8. */
    CHECK(realmrun_hero_learn_skill(&h, 9) == REALMRUN_E_INVALID);

    /* Tier 8 (PERSONAL_HITS +1, cost 3), tier 9 (GROUP_WALLS +1, cost 3),
     * tier 10 (LEARN_SPELL "spl_top9", cost 4) succeed in order. */
    CHECK(realmrun_hero_learn_skill(&h, 8) == REALMRUN_OK);
    CHECK(realmrun_hero_learn_skill(&h, 9) == REALMRUN_OK);
    CHECK(realmrun_hero_learn_skill(&h, 10) == REALMRUN_OK);
    CHECK(h.ap == 13);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 9);
    CHECK(realmrun_hero_spell_count(&h) == 3);

    /* Verify learned skills list accessor (count-only, capped buffer, full buffer). */
    realmrun_effect_slot sk_small[2];
    CHECK(realmrun_hero_learned_skills(&h, sk_small, 2) == 9);
    CHECK(sk_small[0].effect_code == REALMRUN_EFFECT_LEADERSHIP);
    CHECK(sk_small[1].effect_code == REALMRUN_EFFECT_PERSONAL_MOVE);

    realmrun_effect_slot sk_all[REALMRUN_HERO_LEVELS];
    CHECK(realmrun_hero_learned_skills(&h, sk_all, REALMRUN_HERO_LEVELS) == 9);
    CHECK(sk_all[2].effect_code == REALMRUN_EFFECT_LEARN_SPELL);
    CHECK(strcmp(sk_all[2].ref_code, "spl_tst1") == 0);
    CHECK(sk_all[6].effect_code == REALMRUN_EFFECT_PERSONAL_HITS);
    CHECK(sk_all[8].effect_code == REALMRUN_EFFECT_LEARN_SPELL);
    CHECK(strcmp(sk_all[8].ref_code, "spl_top9") == 0);

    /* Verify learned spells list accessor (count-only, capped buffer, full buffer). */
    const char *sp_small[2] = { NULL, NULL };
    CHECK(realmrun_hero_learned_spells(&h, sp_small, 2) == 3);
    CHECK(strcmp(sp_small[0], "spl_tst1") == 0);
    CHECK(strcmp(sp_small[1], "SPL_SUM1") == 0);

    const char *sp_all[REALMRUN_HERO_MAX_SPELLS];
    CHECK(realmrun_hero_learned_spells(&h, sp_all, REALMRUN_HERO_MAX_SPELLS) == 3);
    CHECK(strcmp(sp_all[0], "spl_tst1") == 0);
    CHECK(strcmp(sp_all[1], "SPL_SUM1") == 0);
    CHECK(strcmp(sp_all[2], "spl_top9") == 0);

    /* Spell book full capacity (10 spells) and REALMRUN_E_OVERRUN check. */
    uint8_t caster_buf[REALMRUN_HER_SIZE];
    make_synthetic_her(caster_buf);
    for (int i = 0; i < REALMRUN_HERO_LEVELS; i++) {
        char stem[16];
        snprintf(stem, sizeof(stem), "SPL_C%02d", i + 1);
        pack_effect_slot(caster_buf + REALMRUN_HER_SKILLS_OFF + (size_t)i * 16u,
                         REALMRUN_EFFECT_LEARN_SPELL, 0, 0, stem, 0);
        write_u16_le(caster_buf + REALMRUN_HER_AP_COSTS_OFF + (size_t)i * 2u, 1);
    }
    realmrun_hero caster;
    CHECK(realmrun_hero_read_her(caster_buf, sizeof(caster_buf), &caster) == REALMRUN_OK);
    caster.xp_thresholds[8] = 450;
    (void)realmrun_hero_gain_xp(&caster, 450);
    for (int tier = 1; tier <= REALMRUN_HERO_LEVELS; tier++) {
        CHECK(realmrun_hero_learn_skill(&caster, tier) == REALMRUN_OK);
    }
    CHECK(realmrun_hero_spell_count(&caster) == REALMRUN_HERO_MAX_SPELLS);
    for (int i = 0; i < REALMRUN_HERO_MAX_SPELLS; i++) {
        char stem[16];
        snprintf(stem, sizeof(stem), "spl_c%02d", i + 1);
        CHECK(realmrun_hero_knows_spell(&caster, stem) == 1);
        CHECK(realmrun_hero_spell_at(&caster, (size_t)i) != NULL);
    }
    CHECK(realmrun_hero_spell_at(&caster, REALMRUN_HERO_MAX_SPELLS) == NULL);

    /* Overrun: if spell_count is already at REALMRUN_HERO_MAX_SPELLS when
     * attempting to learn a new LEARN_SPELL tier, returns REALMRUN_E_OVERRUN
     * without deducting AP or marking the tier learned. */
    realmrun_hero full_book;
    CHECK(realmrun_hero_read_her(caster_buf, sizeof(caster_buf), &full_book) == REALMRUN_OK);
    full_book.spell_count = REALMRUN_HERO_MAX_SPELLS;
    int ap_before = full_book.ap;
    CHECK(realmrun_hero_learn_skill(&full_book, 1) == REALMRUN_E_OVERRUN);
    CHECK(full_book.ap == ap_before);
    CHECK(realmrun_hero_skill_learned(&full_book, 1) == 0);

    /* fix3a: learning a LEARN_SPELL tier whose spell stem is ALREADY in the
     * hero's spellbook succeeds even when spell_count == REALMRUN_HERO_MAX_SPELLS
     * (no new spellbook slot is needed), deducting AP and marking the tier
     * learned without incrementing spell_count. */
    strncpy(full_book.spellbook[REALMRUN_HERO_MAX_SPELLS - 1], "spl_c01",
            sizeof(full_book.spellbook[0]) - 1);
    CHECK(realmrun_hero_knows_spell(&full_book, "SPL_C01") == 1);
    CHECK(realmrun_hero_learn_skill(&full_book, 1) == REALMRUN_OK);
    CHECK(full_book.ap == ap_before - 1);
    CHECK(realmrun_hero_skill_learned(&full_book, 1) == 1);
    CHECK(full_book.spell_count == REALMRUN_HERO_MAX_SPELLS);
    /* Tier 2 ("SPL_C02") is NOT in full_book.spellbook -> still REALMRUN_E_OVERRUN. */
    CHECK(realmrun_hero_learn_skill(&full_book, 2) == REALMRUN_E_OVERRUN);
    CHECK(full_book.ap == ap_before - 1);
    CHECK(realmrun_hero_skill_learned(&full_book, 2) == 0);

    /* fix3b: realmrun_hero_knows_spell, realmrun_hero_spell_at,
     * realmrun_hero_spell_count, and realmrun_hero_learned_spells clamp/guard
     * spell_count > REALMRUN_HERO_MAX_SPELLS without reading out of bounds. */
    caster.spell_count = REALMRUN_HERO_MAX_SPELLS + 5;
    CHECK(realmrun_hero_spell_count(&caster) == REALMRUN_HERO_MAX_SPELLS);
    CHECK(realmrun_hero_spell_at(&caster, REALMRUN_HERO_MAX_SPELLS - 1) != NULL);
    CHECK(strcmp(realmrun_hero_spell_at(&caster, REALMRUN_HERO_MAX_SPELLS - 1), "SPL_C10") == 0);
    CHECK(realmrun_hero_spell_at(&caster, REALMRUN_HERO_MAX_SPELLS) == NULL);
    CHECK(realmrun_hero_spell_at(&caster, REALMRUN_HERO_MAX_SPELLS + 4) == NULL);
    CHECK(realmrun_hero_knows_spell(&caster, "spl_c10") == 1);
    CHECK(realmrun_hero_knows_spell(&caster, "spl_not_there") == 0);
    const char *clamped_stems[REALMRUN_HERO_MAX_SPELLS + 2];
    CHECK(realmrun_hero_learned_spells(&caster, clamped_stems,
                                       REALMRUN_HERO_MAX_SPELLS + 2) ==
          REALMRUN_HERO_MAX_SPELLS);

    /* Duplicate LEARN_SPELL stem case-insensitive deduplication across tiers:
     * tiers 1..3 offer "spl_dup", "SPL_DUP", and "Spl_Dup" (plus "dup2.spl" /
     * "DUP2" on tiers 4..5) -> duplicate stems learn cleanly without adding
     * duplicate spellbook entries. */
    realmrun_hero dedup;
    CHECK(realmrun_hero_read_her(caster_buf, sizeof(caster_buf), &dedup) == REALMRUN_OK);
    dedup.ap = 10;
    strncpy(dedup.class_skills[0].ref_code, "spl_dup",
            sizeof(dedup.class_skills[0].ref_code) - 1);
    strncpy(dedup.class_skills[1].ref_code, "SPL_DUP",
            sizeof(dedup.class_skills[1].ref_code) - 1);
    strncpy(dedup.class_skills[2].ref_code, "Spl_Dup",
            sizeof(dedup.class_skills[2].ref_code) - 1);
    strncpy(dedup.class_skills[3].ref_code, "dup2.spl",
            sizeof(dedup.class_skills[3].ref_code) - 1);
    strncpy(dedup.class_skills[4].ref_code, "DUP2",
            sizeof(dedup.class_skills[4].ref_code) - 1);
    CHECK(realmrun_hero_learn_skill(&dedup, 1) == REALMRUN_OK);
    CHECK(realmrun_hero_spell_count(&dedup) == 1);
    CHECK(realmrun_hero_learn_skill(&dedup, 2) == REALMRUN_OK);
    CHECK(realmrun_hero_spell_count(&dedup) == 1);
    CHECK(realmrun_hero_learn_skill(&dedup, 3) == REALMRUN_OK);
    CHECK(realmrun_hero_spell_count(&dedup) == 1);
    CHECK(realmrun_hero_learn_skill(&dedup, 4) == REALMRUN_OK);
    CHECK(realmrun_hero_spell_count(&dedup) == 2);
    CHECK(realmrun_hero_learn_skill(&dedup, 5) == REALMRUN_OK);
    CHECK(realmrun_hero_spell_count(&dedup) == 2);
    CHECK(realmrun_hero_learned_skills(&dedup, NULL, 0) == 5);
    CHECK(dedup.ap == 5);

    /* fix2 + learn_skill slot validation rejection branches:
     * - ap_cost == 0 or ap_cost > 4;
     * - LEARN_SPELL (20) with param1 != 0 or param2 != 0;
     * - LEARN_SPELL (20) with empty or malformed 8.3 ref_code;
     * - non-20 effect_code with non-empty ref_code. */
    realmrun_hero bad;
    CHECK(realmrun_hero_from_her(&her, &bad) == REALMRUN_OK);
    bad.ap = 20;

    /* 1) ap_cost == 0 and ap_cost > 4 on a valid non-spell slot. */
    bad.skill_ap_costs[0] = 0;
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
    bad.skill_ap_costs[0] = 5;
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
    bad.skill_ap_costs[0] = 99;
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
    bad.skill_ap_costs[0] = 1;

    /* 2) non-20 effect_code with non-empty ref_code. */
    strncpy(bad.class_skills[0].ref_code, "spl_bad",
            sizeof(bad.class_skills[0].ref_code) - 1);
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
    bad.class_skills[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);

    /* 3) LEARN_SPELL (20) with param1 != 0 or param2 != 0. */
    bad.class_skills[0].effect_code = REALMRUN_EFFECT_LEARN_SPELL;
    strncpy(bad.class_skills[0].ref_code, "spl_ok",
            sizeof(bad.class_skills[0].ref_code) - 1);
    bad.class_skills[0].param1 = 1;
    bad.class_skills[0].param2 = 0;
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
    bad.class_skills[0].param1 = 0;
    bad.class_skills[0].param2 = 1;
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
    bad.class_skills[0].param2 = 0;

    /* 4) LEARN_SPELL (20) with empty or invalid 8.3 ref_code (fix2). */
    static const char *const k_bad_refs[] = {
        "",
        "ABCDEFGHI", /* 9-char stem > 8 */
        "BAD.EXT",   /* wrong extension */
        "A.B.SPL",   /* extra dot in stem */
        ".SPL",      /* empty stem before extension */
        "   ",       /* whitespace only */
        " SPL_OK",   /* leading space */
        "\tSPL_OK",  /* leading tab */
        "SPL BAD"    /* internal space / trailing token */
    };
    for (size_t i = 0; i < sizeof(k_bad_refs) / sizeof(k_bad_refs[0]); i++) {
        memset(bad.class_skills[0].ref_code, 0, sizeof(bad.class_skills[0].ref_code));
        strncpy(bad.class_skills[0].ref_code, k_bad_refs[i],
                sizeof(bad.class_skills[0].ref_code) - 1);
        CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_E_INVALID);
        CHECK(bad.ap == 20);
        CHECK(realmrun_hero_skill_learned(&bad, 1) == 0);
        CHECK(realmrun_hero_spell_count(&bad) == 0);
    }

    /* Restore a valid 8.3 stem and confirm tier 1 now succeeds. */
    strncpy(bad.class_skills[0].ref_code, "SPL_OK",
            sizeof(bad.class_skills[0].ref_code) - 1);
    CHECK(realmrun_hero_learn_skill(&bad, 1) == REALMRUN_OK);
    CHECK(bad.ap == 19 && realmrun_hero_spell_count(&bad) == 1);
    CHECK(realmrun_hero_knows_spell(&bad, "spl_ok") == 1);

    /* bind_her re-bind reset after purchases: re-binding `her` onto `h`
     * (which has xp=450, 9 learned skills, and 3 learned spells) resets
     * learned skills, spellbook, ap, and ap_granted_level while keeping
     * name, xp, and items. */
    realmrun_item kept_item = mk_item("helm", 2);
    CHECK(realmrun_item_equip(&h.items, &kept_item, NULL) == REALMRUN_OK);
    CHECK(h.learned_skill_count == 9 && h.spell_count == 3);
    CHECK(realmrun_hero_bind_her(&h, &her) == REALMRUN_OK);
    CHECK(h.xp == 450 && h.level == 9); /* her.xp_thresholds[8] is 0 -> L9 */
    CHECK(h.ap_granted_level == 9);
    /* starting_ap (4) + grants for L2..L9 (1+2+2+3+3+4+4+5 = 24) = 28. */
    CHECK(h.ap == 28);
    CHECK(h.learned_skill_count == 0);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 0);
    for (int tier = 1; tier <= REALMRUN_HERO_LEVELS; tier++) {
        CHECK(realmrun_hero_skill_learned(&h, tier) == 0);
    }
    CHECK(h.spell_count == 0 && realmrun_hero_spell_count(&h) == 0);
    CHECK(realmrun_hero_spell_at(&h, 0) == NULL);
    CHECK(realmrun_hero_knows_spell(&h, "spl_tst1") == 0);
    CHECK(realmrun_hero_active_effects(&h, NULL, NULL, 0) == 0);
    CHECK(h.items.count == 1);
}

static void test_active_effects_and_f06_amplification(void);

/* Original level-up rules: a hero may buy ANY affordable unlearned slot of
 * its 10-slot class table in any order, and unspent AP is banked across
 * levels so an expensive (up to 4 AP) slot can be bought later. The AI uses
 * the same free-order rule instead of being stuck behind tier 1. */
static void make_free_order_hero(realmrun_hero *h)
{
    static const uint16_t xp[REALMRUN_HERO_LEVELS] = {
        10, 25, 50, 85, 130, 185, 250, 325, 0, 0
    };
    static const uint16_t codes[REALMRUN_HERO_LEVELS] = {
        REALMRUN_EFFECT_PERSONAL_STR,  /* t1: cost 4 */
        REALMRUN_EFFECT_PERSONAL_MOVE, /* t2: cost 1 */
        REALMRUN_EFFECT_LEADERSHIP,    /* t3: cost 1 */
        REALMRUN_EFFECT_LEARN_SPELL,   /* t4: cost 3 */
        REALMRUN_EFFECT_SIEGE,         /* t5: cost 2 */
        REALMRUN_EFFECT_MORALE,        /* t6: cost 2 */
        REALMRUN_EFFECT_FORTIFY,       /* t7: cost 2 */
        REALMRUN_EFFECT_INCOME,        /* t8: cost 3 */
        REALMRUN_EFFECT_GROUP_MOVE,    /* t9: cost 4 */
        REALMRUN_EFFECT_PERSONAL_COMBAT /* t10: cost 4 */
    };
    static const uint16_t costs[REALMRUN_HERO_LEVELS] = {
        4, 1, 1, 3, 2, 2, 2, 3, 4, 4
    };
    realmrun_hero_init(h, "Free Order");
    h->has_class = 1;
    h->her_index = -1;
    snprintf(h->her_id, sizeof(h->her_id), "tstcls");
    h->starting_ap = 3;
    h->ap = 3;
    h->ap_granted_level = 1;
    for (int t = 0; t < REALMRUN_HERO_LEVELS; t++) {
        h->xp_thresholds[t] = xp[t];
        h->ap_grants[t] = (t < REALMRUN_HERO_LEVELS - 1) ? 2u : 0u;
        h->class_skills[t].effect_code = codes[t];
        h->class_skills[t].param1 =
            (codes[t] == REALMRUN_EFFECT_LEARN_SPELL) ? 0u : 2u;
        if (codes[t] == REALMRUN_EFFECT_LEARN_SPELL)
            snprintf(h->class_skills[t].ref_code,
                     sizeof(h->class_skills[t].ref_code), "SPL_TST1");
        h->skill_ap_costs[t] = costs[t];
    }
    CHECK(realmrun_hero_invariants_ok(h));
}

static void test_original_free_order_and_ap_banking(void)
{
    realmrun_hero h;
    make_free_order_hero(&h);
    CHECK(h.level == 1 && h.ap == 3);

    /* Level 1, 3 AP: tier 1 (4 AP) is unaffordable, but tier 3 can be bought
     * straight away without touching tiers 1 and 2. */
    CHECK(realmrun_hero_learn_skill_free(&h, 1) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_learn_skill_free(&h, 3) == REALMRUN_OK);
    CHECK(h.ap == 2);
    CHECK(realmrun_hero_skill_learned(&h, 1) == 0);
    CHECK(realmrun_hero_skill_learned(&h, 2) == 0);
    CHECK(realmrun_hero_skill_learned(&h, 3) == 1);

    /* The spell slot (tier 4, 3 AP) is too expensive now: nothing is spent,
     * the remaining 2 AP stay banked. */
    CHECK(realmrun_hero_learn_skill_free(&h, 4) == REALMRUN_E_INVALID);
    CHECK(h.ap == 2 && h.spell_count == 0);
    CHECK(realmrun_hero_invariants_ok(&h));

    /* Level-up to 2 grants +2 AP on top of the banked 2 -> 4 AP, enough for
     * the 4-AP tier 1 that was out of reach at level 1. */
    CHECK(realmrun_hero_gain_xp(&h, 10) == 1);
    CHECK(h.level == 2 && h.ap == 4);
    CHECK(realmrun_hero_learn_skill_free(&h, 1) == REALMRUN_OK);
    CHECK(h.ap == 0);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 2);
    CHECK(realmrun_hero_invariants_ok(&h));

    /* Level 3 (+2 AP): skip tier 2 again and save toward the 3-AP spell. */
    CHECK(realmrun_hero_gain_xp(&h, 15) == 1);
    CHECK(h.level == 3 && h.ap == 2);
    CHECK(realmrun_hero_learn_skill_free(&h, 4) == REALMRUN_E_INVALID);
    CHECK(realmrun_hero_gain_xp(&h, 25) == 1); /* level 4: 4 AP banked */
    CHECK(h.level == 4 && h.ap == 4);
    CHECK(realmrun_hero_learn_skill_free(&h, 4) == REALMRUN_OK);
    CHECK(h.ap == 1);
    CHECK(realmrun_hero_knows_spell(&h, "spl_tst1") == 1);
    CHECK(realmrun_hero_skill_learned(&h, 2) == 0); /* still never forced */
    CHECK(realmrun_hero_invariants_ok(&h));

    /* A learned slot cannot be bought twice. */
    CHECK(realmrun_hero_learn_skill_free(&h, 3) == REALMRUN_E_INVALID);
    CHECK(h.ap == 1);

    /* The legacy strict helper still enforces sequential order. */
    realmrun_hero strict;
    make_free_order_hero(&strict);
    CHECK(realmrun_hero_learn_skill(&strict, 3) == REALMRUN_E_INVALID);
    CHECK(strict.ap == 3);

    /* AI: tier 1 costs 4 AP (unaffordable at 3 AP). A sequential AI would be
     * stuck and learn nothing; the free-order AI buys affordable tiers 2 and
     * 3 and banks the leftover AP. */
    realmrun_hero ai;
    make_free_order_hero(&ai);
    CHECK(realmrun_ai_hero_next_tier(&ai) == 1);
    int w = -1;
    int pick = realmrun_ai_hero_best_affordable_tier(&ai, 14, 0u, NULL, NULL, 0,
                                                     NULL, NULL, &w);
    CHECK(pick == 2 || pick == 3);
    CHECK(w > 0);
    int learned = realmrun_ai_hero_learn_skills(&ai, 14, 0u, 0, NULL, NULL, 0,
                                                NULL, NULL);
    CHECK(learned == 2);
    CHECK(realmrun_hero_skill_learned(&ai, 1) == 0);
    CHECK(realmrun_hero_skill_learned(&ai, 2) == 1);
    CHECK(realmrun_hero_skill_learned(&ai, 3) == 1);
    CHECK(ai.ap == 1);
    CHECK(realmrun_hero_invariants_ok(&ai));

    /* Nothing affordable -> 0, AP untouched. */
    realmrun_hero broke;
    make_free_order_hero(&broke);
    broke.ap = 0;
    broke.starting_ap = 0;
    CHECK(realmrun_ai_hero_best_affordable_tier(&broke, 14, 0u, NULL, NULL, 0,
                                                NULL, NULL, &w) == 0);
    CHECK(w == 0);
    CHECK(realmrun_ai_hero_learn_skills(&broke, 14, 0u, 0, NULL, NULL, 0,
                                        NULL, NULL) == 0);
}

static void test_active_effects_and_f06_amplification(void)
{
    /* Build a synthetic .HER covering all W3CP F-06 ("Warlords III Code Patch
     * by trixy") amplification categories, including .HER personal hits (14,
     * fix4 per FORMATS S-M5-04 §3 row 14 / §5.2 table):
     *  - tier 1: LEADERSHIP (1, general effect: param1=2, param2=0)
     *  - tier 2: PERSONAL_MOVE (7, general effect: param1=4, param2=1)
     *  - tier 3: LEARN_SPELL (20, "SPL_FIRE" - excluded from active_effects)
     *  - tier 4: GROUP_HITS (18, hits-increase: param1=1, param2=0)
     *  - tier 5: LIFE_DRAIN (54, hits-increase/crusade: param1=2, param2=0)
     *  - tier 6: SUMMON_ARMY (22, summon: param1=2, param2=4)
     *  - tier 7: PERSONAL_HITS (14, .HER personal hits: param1=3, param2=0) */
    uint8_t buf[REALMRUN_HER_SIZE];
    make_synthetic_her(buf);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 0u * 16u,
                     REALMRUN_EFFECT_LEADERSHIP, 2, 0, "", 0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 1u * 16u,
                     REALMRUN_EFFECT_PERSONAL_MOVE, 4, 1, "", 0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 2u * 16u,
                     REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "SPL_FIRE", 0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 3u * 16u,
                     REALMRUN_EFFECT_GROUP_HITS, 1, 0, "", 0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 4u * 16u,
                     REALMRUN_EFFECT_LIFE_DRAIN, 2, 0, "", 0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 5u * 16u,
                     REALMRUN_EFFECT_SUMMON_ARMY, 2, 4, "", 0);
    pack_effect_slot(buf + REALMRUN_HER_SKILLS_OFF + 6u * 16u,
                     REALMRUN_EFFECT_PERSONAL_HITS, 3, 0, "", 0);
    for (int i = 0; i < 7; i++) {
        write_u16_le(buf + REALMRUN_HER_AP_COSTS_OFF + (size_t)i * 2u, 1);
    }
    write_u16_le(buf + REALMRUN_HER_STARTING_AP_OFF, 7);

    realmrun_hero h;
    CHECK(realmrun_hero_read_her(buf, sizeof(buf), &h) == REALMRUN_OK);
    h.xp_thresholds[8] = 450; /* unlock level 10 */
    CHECK(realmrun_hero_active_effects(NULL, NULL, NULL, 0) == 0);
    CHECK(realmrun_hero_active_effects(&h, NULL, NULL, 0) == 0);

    /* Purchase tiers 1..7 at level 1 (7 AP total; tier 3 is LEARN_SPELL). */
    for (int tier = 1; tier <= 7; tier++) {
        CHECK(realmrun_hero_learn_skill(&h, tier) == REALMRUN_OK);
    }
    CHECK(h.ap == 0);
    CHECK(realmrun_hero_learned_skills(&h, NULL, 0) == 7);
    CHECK(realmrun_hero_spell_count(&h) == 1);
    CHECK(realmrun_hero_active_effects(&h, NULL, NULL, 0) == 6);

    realmrun_codepatch cp_on;
    realmrun_codepatch cp_master_off;
    realmrun_codepatch cp_group_off;
    realmrun_codepatch_defaults(&cp_on);
    realmrun_codepatch_defaults(&cp_master_off);
    cp_master_off.master = 0;
    realmrun_codepatch_defaults(&cp_group_off);
    cp_group_off.group[REALMRUN_CODEPATCH_G_SPELLS] = 0;

    realmrun_effect_slot act[REALMRUN_HERO_LEVELS];

    /* Capped buffer test (cap = 2 writes first 2 slots, returns full count 6). */
    realmrun_effect_slot act_small[2];
    CHECK(realmrun_hero_active_effects(&h, &cp_on, act_small, 2) == 6);
    CHECK(act_small[0].effect_code == REALMRUN_EFFECT_LEADERSHIP);
    CHECK(act_small[1].effect_code == REALMRUN_EFFECT_PERSONAL_MOVE);

    /* Level 1 (xp=0): both vanilla (NULL / off) and F-06 on have multiplier x1. */
    CHECK(h.level == 1);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[1].param2 == 1);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].effect_code == REALMRUN_EFFECT_PERSONAL_HITS && act[5].param1 == 3);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[1].param2 == 1);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    /* Level 2 (xp=15, boundary below W3CP threshold 3):
     *  - Vanilla: x1 for all;
     *  - W3CP F-06 on: < 3 -> still x1 for all. */
    CHECK(realmrun_hero_gain_xp(&h, 15) == 1 && h.level == 2);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[1].param2 == 1);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[1].param2 == 1);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    /* Level 3 (xp=35, W3CP lower threshold):
     *  - Vanilla (NULL / master_off / group_off): < 6 -> x1 for all;
     *  - W3CP F-06 on: >= 3 -> general (1, 7) x2; hits (14, 18, 54) x1; summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 20) == 1 && h.level == 3);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[1].param2 == 1);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    CHECK(realmrun_hero_active_effects(&h, &cp_master_off, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[5].param1 == 3);
    CHECK(realmrun_hero_active_effects(&h, &cp_group_off, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[5].param1 == 3);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    /* Level 5 (xp=105, boundary below vanilla threshold 6):
     *  - Vanilla: < 6 -> still x1 for all;
     *  - W3CP F-06 on: general x2, hits (14, 18, 54) x1, summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 70) == 2 && h.level == 5);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 2 && act[1].param1 == 4 && act[1].param2 == 1);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    /* Level 6 (xp=155, vanilla lower threshold):
     *  - Vanilla: >= 6 -> x2 for all (including 14, 18, 54, 22);
     *  - W3CP F-06 on: general x2, hits (14, 18, 54) still x1, summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 50) == 1 && h.level == 6);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 2 && act[3].param1 == 4);
    CHECK(act[4].param1 == 4 && act[4].param2 == 8);
    CHECK(act[5].param1 == 6);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    /* Level 7 (xp=215, boundary below W3CP threshold 8):
     *  - Vanilla: 6..8 -> x2 for all;
     *  - W3CP F-06 on: < 8 -> general x2, hits (14, 18, 54) still x1, summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 60) == 1 && h.level == 7);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 2 && act[3].param1 == 4);
    CHECK(act[4].param1 == 4 && act[4].param2 == 8);
    CHECK(act[5].param1 == 6);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 1 && act[3].param1 == 2);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 3);

    /* Level 8 (xp=285, W3CP upper threshold):
     *  - Vanilla: < 9 -> still x2 for all;
     *  - W3CP F-06 on: >= 8 -> general x3, hits (14, 18, 54) x2, summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 70) == 1 && h.level == 8);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 4 && act[1].param1 == 8 && act[1].param2 == 2);
    CHECK(act[2].param1 == 2 && act[3].param1 == 4);
    CHECK(act[4].param1 == 4 && act[4].param2 == 8);
    CHECK(act[5].param1 == 6);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 6 && act[1].param1 == 12 && act[1].param2 == 3);
    CHECK(act[2].param1 == 2 && act[3].param1 == 4);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 6);

    /* Level 9 (xp=365, vanilla upper threshold):
     *  - Vanilla: >= 9 -> x3 for all;
     *  - W3CP F-06 on: general x3, hits (14, 18, 54) x2, summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 80) == 1 && h.level == 9);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 6 && act[1].param1 == 12 && act[1].param2 == 3);
    CHECK(act[2].param1 == 3 && act[3].param1 == 6);
    CHECK(act[4].param1 == 6 && act[4].param2 == 12);
    CHECK(act[5].param1 == 9);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 6 && act[1].param1 == 12 && act[1].param2 == 3);
    CHECK(act[2].param1 == 2 && act[3].param1 == 4);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 6);

    /* Level 10 (xp=450, max level boundary):
     *  - Vanilla: >= 9 -> x3 for all;
     *  - W3CP F-06 on: general x3, hits (14, 18, 54) x2, summon (22) x1. */
    CHECK(realmrun_hero_gain_xp(&h, 85) == 1 && h.level == 10);
    CHECK(realmrun_hero_active_effects(&h, NULL, act, 10) == 6);
    CHECK(act[0].param1 == 6 && act[1].param1 == 12 && act[1].param2 == 3);
    CHECK(act[2].param1 == 3 && act[3].param1 == 6);
    CHECK(act[4].param1 == 6 && act[4].param2 == 12);
    CHECK(act[5].param1 == 9);

    CHECK(realmrun_hero_active_effects(&h, &cp_on, act, 10) == 6);
    CHECK(act[0].param1 == 6 && act[1].param1 == 12 && act[1].param2 == 3);
    CHECK(act[2].param1 == 2 && act[3].param1 == 4);
    CHECK(act[4].param1 == 2 && act[4].param2 == 4);
    CHECK(act[5].param1 == 6);

    /* Un-amplified learned_skills accessor keeps the base .HER slot values. */
    realmrun_effect_slot base_sk[REALMRUN_HERO_LEVELS];
    CHECK(realmrun_hero_learned_skills(&h, base_sk, REALMRUN_HERO_LEVELS) == 7);
    CHECK(base_sk[0].param1 == 2 && base_sk[1].param1 == 4 && base_sk[1].param2 == 1);
    CHECK(base_sk[3].param1 == 1 && base_sk[4].param1 == 2 && base_sk[5].param1 == 2);
    CHECK(base_sk[6].param1 == 3);
}

static void test_hero_rebind_and_save_codec(void)
{
    uint8_t her_buf0[REALMRUN_HER_SIZE], her_buf1[REALMRUN_HER_SIZE];
    make_synthetic_her(her_buf0);
    make_synthetic_her(her_buf1);
    write_nul_slot(her_buf1 + 0x00, 32, "Second Class", 0xB1);
    write_nul_slot(her_buf1 + 0x20, 32, "Second Class", 0xB2);
    write_nul_slot(her_buf1 + 0xc0, 9, "synmage", 0xB4);
    write_u16_le(her_buf1 + REALMRUN_HER_STARTING_AP_OFF, 5);

    realmrun_her her_cat[2];
    CHECK(realmrun_her_read(her_buf0, sizeof(her_buf0), &her_cat[0]) == REALMRUN_OK);
    CHECK(realmrun_her_read(her_buf1, sizeof(her_buf1), &her_cat[1]) == REALMRUN_OK);

    uint8_t itm_buf0[REALMRUN_ITM_SIZE_MIN], itm_buf1[REALMRUN_ITM_SIZE_MIN];
    make_itm(itm_buf0, "Twin Ring", "itm_twin", 450);
    pack_effect_slot(itm_buf0 + REALMRUN_ITM_EFFECTS_OFF,
                     REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "", 0xCC);
    pack_effect_slot(itm_buf0 + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                     REALMRUN_EFFECT_GROUP_MOVE, 4, 0, "", 0xDD);
    make_itm(itm_buf1, "Flight Boots", "itm_boot", 300);
    pack_effect_slot(itm_buf1 + REALMRUN_ITM_EFFECTS_OFF,
                     REALMRUN_EFFECT_PERSONAL_FLIGHT, 0, 0, "", 0xEE);
    pack_effect_slot(itm_buf1 + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                     REALMRUN_EFFECT_NONE, 0, 0, "", 0xFF);

    realmrun_itm itm_cat[2];
    CHECK(realmrun_itm_read(itm_buf0, sizeof(itm_buf0), &itm_cat[0]) == REALMRUN_OK);
    CHECK(realmrun_itm_read(itm_buf1, sizeof(itm_buf1), &itm_cat[1]) == REALMRUN_OK);

    /* Hero 0: bound by index 0, reaches L4 (xp=65), drops to L2 (xp=20 ->
     * ap_granted_level stays 4!), learns tiers 1..3 (incl. LEARN_SPELL "spl_tst1"),
     * equips catalog item 0 and stem-only item 1. */
    realmrun_hero h[2];
    realmrun_hero_init(&h[0], "Arthos");
    CHECK(realmrun_hero_bind_her_index(&h[0], her_cat, 2, 0) == REALMRUN_OK);
    CHECK(h[0].her_index == 0 && strcmp(h[0].her_id, "synhero") == 0);
    CHECK(realmrun_hero_gain_xp(&h[0], 65) == 3); /* L1 -> L4: ap = 4 + 1 + 2 + 2 = 9 */
    CHECK(h[0].level == 4 && h[0].ap == 9 && h[0].ap_granted_level == 4);
    CHECK(realmrun_hero_learn_skill(&h[0], 1) == REALMRUN_OK); /* -1 AP -> 8 */
    CHECK(realmrun_hero_learn_skill(&h[0], 2) == REALMRUN_OK); /* -1 AP -> 7 */
    CHECK(realmrun_hero_learn_skill(&h[0], 3) == REALMRUN_OK); /* -2 AP -> 5, spell "spl_tst1" */
    CHECK(realmrun_hero_gain_xp(&h[0], -45) == 0); /* xp=20 -> L2, ap_granted_level stays 4! */
    CHECK(h[0].level == 2 && h[0].ap == 5 && h[0].ap_granted_level == 4);
    CHECK(h[0].learned_skill_count == 3 && h[0].spell_count == 1);

    realmrun_item ring, boots;
    memset(&ring, 0, sizeof(ring));
    ring.combat_bonus = 3;
    CHECK(realmrun_item_bind_itm(&ring, &itm_cat[0], 0) == REALMRUN_OK);
    CHECK(realmrun_item_from_itm(&itm_cat[1], &boots) == REALMRUN_OK);
    boots.combat_bonus = 1;
    CHECK(realmrun_item_equip(&h[0].items, &ring, NULL) == REALMRUN_OK);
    CHECK(realmrun_item_equip(&h[0].items, &boots, NULL) == REALMRUN_OK);
    CHECK(realmrun_hero_invariants_ok(&h[0]) == 1);

    /* Hero 1: bound by stem only (her_index == -1) to her_cat[1] ("synmage"). */
    CHECK(realmrun_hero_from_her(&her_cat[1], &h[1]) == REALMRUN_OK);
    CHECK(h[1].her_index == -1 && strcmp(h[1].her_id, "synmage") == 0);
    CHECK(realmrun_hero_gain_xp(&h[1], 105) == 4); /* L1 -> L5: ap = 5 + 1+2+2+3 = 13 */
    CHECK(realmrun_hero_learn_skill(&h[1], 1) == REALMRUN_OK); /* -1 -> 12 */
    CHECK(realmrun_hero_invariants_ok(&h[1]) == 1);

    /* Round-trip via RRHR v1 codec and verify byte-identical re-save. */
    size_t sz = realmrun_heroes_save_size(h, 2);
    CHECK(sz > 0);
    uint8_t *blob1 = calloc(1, sz);
    CHECK(realmrun_heroes_save(h, 2, blob1, sz) == sz);

    realmrun_hero out[2];
    int out_cnt = -1;
    CHECK(realmrun_heroes_load(blob1, sz, her_cat, 2, itm_cat, 2, out, 2, &out_cnt) ==
          REALMRUN_OK);
    CHECK(out_cnt == 2);
    CHECK(strcmp(out[0].name, "Arthos") == 0);
    CHECK(out[0].has_class == 1 && out[0].her_index == 0);
    CHECK(strcmp(out[0].her_id, "synhero") == 0);
    CHECK(out[0].xp == 20 && out[0].level == 2);
    CHECK(out[0].ap == 5 && out[0].ap_granted_level == 4);
    CHECK(out[0].learned_skill_count == 3);
    CHECK(realmrun_hero_skill_learned(&out[0], 1) == 1);
    CHECK(realmrun_hero_skill_learned(&out[0], 2) == 1);
    CHECK(realmrun_hero_skill_learned(&out[0], 3) == 1);
    CHECK(out[0].spell_count == 1 && realmrun_hero_knows_spell(&out[0], "spl_tst1") == 1);
    CHECK(out[0].items.count == 2);
    CHECK(out[0].items.slots[0].has_itm == 1 && out[0].items.slots[0].itm_index == 0);
    CHECK(out[0].items.slots[0].combat_bonus == 3 && out[0].items.slots[0].effect_count == 2);
    CHECK(out[0].items.slots[1].has_itm == 1 && out[0].items.slots[1].itm_index == -1);
    CHECK(out[0].items.slots[1].combat_bonus == 1 && out[0].items.slots[1].effect_count == 1);
    /* Re-climbing L2 -> L4 after load must NOT re-grant AP because ap_granted_level == 4! */
    realmrun_hero climb = out[0];
    CHECK(realmrun_hero_gain_xp(&climb, 45) == 2);
    CHECK(climb.level == 4 && climb.ap == 5 && climb.ap_granted_level == 4);

    uint8_t *blob2 = calloc(1, sz);
    CHECK(realmrun_heroes_save(out, 2, blob2, sz) == sz);
    CHECK(memcmp(blob1, blob2, sz) == 0);

    /* Rebind onto incompatible .HER (starting_ap = 5 vs 4 -> AP accounting mismatch)
     * fails atomically without modifying out[0]. */
    realmrun_hero snap = out[0];
    CHECK(realmrun_hero_rebind_her(&out[0], &her_cat[1]) == REALMRUN_E_INVALID);
    CHECK(memcmp(&out[0], &snap, sizeof(snap)) == 0);

    /* Finding 1 regression:
     *  - !has_itm && itm_index != -1 rejected by invariants and decode;
     *  - has_itm && itm_index == -1 && id == "" && name == "" rejected even
     *    when itm_records == NULL;
     *  - has_itm && itm_index >= 0 && id == "" rejected when catalog id != "";
     *  - bound item with empty name "", case-variant id, and modified value
     *    preserves name, id, and value across rebind and save->load->save
     *    byte-identically. */
    {
        realmrun_hero h_f1 = out[0];
        h_f1.items.slots[0].has_itm = 0;
        h_f1.items.slots[0].itm_index = 1;
        CHECK(realmrun_item_invariants_ok(&h_f1.items.slots[0]) == 0);
        size_t f1_sz = realmrun_heroes_save_size(&h_f1, 1);
        uint8_t *b_f1 = calloc(1, sz);
        uint8_t *b_f1_enc = calloc(1, sz);
        /* Encoder with (has_itm=0, itm_index=1) writes itm_index=1 into Item 0
         * while keeping every other byte valid. */
        CHECK(realmrun_heroes_save(&h_f1, 1, b_f1_enc, sz) == f1_sz);
        h_f1.items.slots[0].itm_index = -1;
        CHECK(realmrun_item_invariants_ok(&h_f1.items.slots[0]) == 1);
        CHECK(realmrun_heroes_save(&h_f1, 1, b_f1, sz) == f1_sz);

        /* Baseline b_f1 (occupied=1, has_itm=0, itm_index=-1) loads cleanly,
         * proving all other hero/spellbook/item fields in b_f1 are valid. */
        realmrun_hero dec_f1;
        int cnt_f1 = -1;
        CHECK(realmrun_heroes_load(b_f1, f1_sz, her_cat, 2, itm_cat, 2,
                                   &dec_f1, 1, &cnt_f1) == REALMRUN_OK);
        CHECK(cnt_f1 == 1 && dec_f1.items.slots[0].occupied == 1 &&
              dec_f1.items.slots[0].has_itm == 0 &&
              dec_f1.items.slots[0].itm_index == -1);

        /* Derive Item 0 wire offsets from the documented RRHR v1 constants
         * (header(8) + hero_prefix(194) = 202, itm_index at +4..+7) and verify
         * against the encoder output (`b_f1` vs `b_f1_enc` differ only at the
         * 4-byte itm_index slice). */
        const size_t item0_off =
            REALMRUN_HERO_SAVE_HDR_SIZE + REALMRUN_HERO_SAVE_ITEMS_OFF;
        const size_t itm_idx_off =
            item0_off + REALMRUN_HERO_SAVE_ITEM_ITM_INDEX_OFF;
        CHECK(b_f1[item0_off + REALMRUN_HERO_SAVE_ITEM_OCCUPIED_OFF] == 1);
        CHECK(b_f1[item0_off + REALMRUN_HERO_SAVE_ITEM_HAS_ITM_OFF] == 0);
        CHECK(memcmp(b_f1, b_f1_enc, itm_idx_off) == 0);
        CHECK(memcmp(b_f1 + itm_idx_off + 4, b_f1_enc + itm_idx_off + 4,
                     f1_sz - (itm_idx_off + 4)) == 0);
        CHECK(b_f1[itm_idx_off + 0] == 0xFF && b_f1_enc[itm_idx_off + 0] == 1);

        /* Encoder-produced (has_itm=0, itm_index=1) is rejected on load. */
        cnt_f1 = -1;
        CHECK(realmrun_heroes_load(b_f1_enc, f1_sz, her_cat, 2, itm_cat, 2,
                                   &dec_f1, 1, &cnt_f1) == REALMRUN_E_INVALID);
        CHECK(cnt_f1 == -1);

        /* Mutate ONLY itm_index of Item 0 in b_f1 to 0 (LE i32 at +4..+7):
         * because realmrun_item_invariants_ok permits itm_index == 0 when
         * !has_itm, ONLY decode_one_hero's `!it->has_itm && it->itm_index != -1`
         * check can reject this blob, proving that specific error path is hit. */
        b_f1[itm_idx_off + 0] = 0;
        b_f1[itm_idx_off + 1] = 0;
        b_f1[itm_idx_off + 2] = 0;
        b_f1[itm_idx_off + 3] = 0;
        CHECK(realmrun_heroes_load(b_f1, f1_sz, her_cat, 2, itm_cat, 2,
                                   &dec_f1, 1, &cnt_f1) == REALMRUN_E_INVALID);
        CHECK(cnt_f1 == -1);

        /* Restoring those 4 itm_index bytes to -1 makes b_f1 load cleanly again. */
        memset(b_f1 + itm_idx_off, 0xFF, 4);
        CHECK(realmrun_heroes_load(b_f1, f1_sz, her_cat, 2, itm_cat, 2,
                                   &dec_f1, 1, &cnt_f1) == REALMRUN_OK);
        CHECK(cnt_f1 == 1);
        free(b_f1_enc);

        /* has_itm=1, itm_index=-1, id="", name="" rejected even with NULL itm_cat */
        realmrun_item blank_bound;
        memset(&blank_bound, 0, sizeof(blank_bound));
        blank_bound.occupied = 1;
        blank_bound.has_itm = 1;
        blank_bound.itm_index = -1;
        CHECK(realmrun_item_invariants_ok(&blank_bound) == 0);
        h_f1 = out[0];
        h_f1.items.slots[0] = blank_bound;
        CHECK(realmrun_heroes_save(&h_f1, 1, b_f1, sz) == f1_sz);
        CHECK(realmrun_heroes_load(b_f1, f1_sz, her_cat, 2, NULL, 0,
                                   &dec_f1, 1, &cnt_f1) == REALMRUN_E_INVALID);

        /* has_itm=1, itm_index=0, id="" rejected against itm_cat[0] ("itm_twin") */
        h_f1 = out[0];
        h_f1.items.slots[0].id[0] = '\0';
        CHECK(realmrun_heroes_save(&h_f1, 1, b_f1, sz) == f1_sz);
        CHECK(realmrun_heroes_load(b_f1, f1_sz, her_cat, 2, itm_cat, 2,
                                   &dec_f1, 1, &cnt_f1) == REALMRUN_E_INVALID);
        free(b_f1);
    }

    /* Finding 2 regression:
     *  - rebind_her does not clobber empty h.name or case-variant h.her_id;
     *  - rebind_her and decode reject empty h.her_id when her_index >= 0 and
     *    catalog .HER has non-empty id/class_name. */
    {
        realmrun_hero h_f2 = out[0];
        h_f2.name[0] = '\0';
        strcpy(h_f2.her_id, "SYNHERO");
        CHECK(realmrun_hero_rebind_her(&h_f2, &her_cat[0]) == REALMRUN_OK);
        CHECK(h_f2.name[0] == '\0');
        CHECK(strcmp(h_f2.her_id, "SYNHERO") == 0);

        realmrun_hero h_empty_id = out[0];
        h_empty_id.her_id[0] = '\0';
        realmrun_hero snap_empty = h_empty_id;
        CHECK(realmrun_hero_rebind_her(&h_empty_id, &her_cat[0]) == REALMRUN_E_INVALID);
        CHECK(memcmp(&h_empty_id, &snap_empty, sizeof(snap_empty)) == 0);

        size_t sz1 = realmrun_heroes_save_size(&h_empty_id, 1);
        uint8_t *b_empty = calloc(1, sz1);
        CHECK(realmrun_heroes_save(&h_empty_id, 1, b_empty, sz1) == sz1);
        realmrun_hero dec_empty;
        int cnt_empty = -1;
        CHECK(realmrun_heroes_load(b_empty, sz1, her_cat, 2, itm_cat, 2,
                                   &dec_empty, 1, &cnt_empty) == REALMRUN_E_INVALID);
        free(b_empty);
    }

    /* Finding 1 + 2 + 3 combined byte-identical save -> load -> save round-trip:
     *  - Hero with empty name ("") and case-variant her_id ("SYNHERO");
     *  - Bound item 0 with empty name (""), case-variant id ("ITM_TWIN"),
     *    modified value (999 != 450), and 10-character EffectSlot ref_codes
     *    ("abcdef.spl" and "abcdef.arm");
     *  - Unbound item 1 with empty name ("") and 10-character ref_code. */
    {
        uint8_t itm10_buf[REALMRUN_ITM_SIZE_MIN];
        make_itm(itm10_buf, "TenCharRefItem", "itm_ten", 450);
        pack_effect_slot(itm10_buf + REALMRUN_ITM_EFFECTS_OFF,
                         REALMRUN_EFFECT_SUMMON_ARMY, 1, 2, "abcdef.spl", 0xCC);
        pack_effect_slot(itm10_buf + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                         REALMRUN_EFFECT_SUMMON_ARMY, 1, 2, "abcdef.arm", 0xDD);
        realmrun_itm itm10;
        CHECK(realmrun_itm_read(itm10_buf, sizeof(itm10_buf), &itm10) == REALMRUN_OK);

        realmrun_hero h_rt = out[0];
        h_rt.name[0] = '\0';
        strcpy(h_rt.her_id, "SYNHERO");
        realmrun_inventory_init(&h_rt.items);

        realmrun_item it_bound10;
        memset(&it_bound10, 0, sizeof(it_bound10));
        it_bound10.combat_bonus = 5;
        CHECK(realmrun_item_bind_itm(&it_bound10, &itm10, 0) == REALMRUN_OK);
        CHECK(strcmp(it_bound10.effects[0].ref_code, "abcdef.spl") == 0);
        CHECK(strcmp(it_bound10.effects[1].ref_code, "abcdef.arm") == 0);
        /* Customize bound item fields after bind: empty name, uppercase id, custom value. */
        it_bound10.name[0] = '\0';
        strcpy(it_bound10.id, "ITM_TEN");
        it_bound10.value = 999;
        /* Direct rebind_itm must also preserve empty name when has_itm == 1. */
        CHECK(realmrun_item_rebind_itm(&it_bound10, &itm10) == REALMRUN_OK);
        CHECK(it_bound10.name[0] == '\0');
        strcpy(it_bound10.id, "ITM_TEN");
        it_bound10.value = 999;

        realmrun_item it_custom10;
        memset(&it_custom10, 0, sizeof(it_custom10));
        it_custom10.occupied = 1;
        it_custom10.has_itm = 0;
        it_custom10.itm_index = -1;
        it_custom10.name[0] = '\0';
        it_custom10.value = 123;
        it_custom10.combat_bonus = 2;
        it_custom10.effect_count = 1;
        it_custom10.effects[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
        it_custom10.effects[0].param1 = 1;
        it_custom10.effects[0].param2 = 2;
        strcpy(it_custom10.effects[0].ref_code, "123456.spl");

        CHECK(realmrun_item_equip(&h_rt.items, &it_bound10, NULL) == REALMRUN_OK);
        CHECK(realmrun_item_equip(&h_rt.items, &it_custom10, NULL) == REALMRUN_OK);

        size_t rt_sz = realmrun_heroes_save_size(&h_rt, 1);
        uint8_t *rt_b1 = calloc(1, rt_sz);
        uint8_t *rt_b2 = calloc(1, rt_sz);
        CHECK(realmrun_heroes_save(&h_rt, 1, rt_b1, rt_sz) == rt_sz);

        realmrun_hero h_rt_dec;
        int rt_cnt = -1;
        CHECK(realmrun_heroes_load(rt_b1, rt_sz, her_cat, 2, &itm10, 1,
                                   &h_rt_dec, 1, &rt_cnt) == REALMRUN_OK);
        CHECK(rt_cnt == 1);
        CHECK(h_rt_dec.name[0] == '\0');
        CHECK(strcmp(h_rt_dec.her_id, "SYNHERO") == 0);
        CHECK(h_rt_dec.items.slots[0].name[0] == '\0');
        CHECK(strcmp(h_rt_dec.items.slots[0].id, "ITM_TEN") == 0);
        CHECK(h_rt_dec.items.slots[0].value == 999);
        CHECK(strcmp(h_rt_dec.items.slots[0].effects[0].ref_code, "abcdef.spl") == 0);
        CHECK(strcmp(h_rt_dec.items.slots[0].effects[1].ref_code, "abcdef.arm") == 0);
        CHECK(h_rt_dec.items.slots[1].name[0] == '\0');
        CHECK(strcmp(h_rt_dec.items.slots[1].effects[0].ref_code, "123456.spl") == 0);

        CHECK(realmrun_heroes_save(&h_rt_dec, 1, rt_b2, rt_sz) == rt_sz);
        CHECK(memcmp(rt_b1, rt_b2, rt_sz) == 0);

        free(rt_b1);
        free(rt_b2);
    }

    /* Review r2 regression: 20-char name-only bound item (empty .ITM id "",
     * 20-char .ITM name > REALMRUN_ITEM_ID(16) and <= REALMRUN_ITEM_NAME(32),
     * has_itm == 1, itm_index == -1) round-trips byte-identically across
     * save -> load -> save and rejects unknown 20-char name stems. */
    {
        uint8_t itm20_buf[REALMRUN_ITM_SIZE_MIN];
        make_itm(itm20_buf, "TwentyCharItemName20", "", 320);
        pack_effect_slot(itm20_buf + REALMRUN_ITM_EFFECTS_OFF,
                         REALMRUN_EFFECT_PERSONAL_STR, 3, 0, "", 0xCC);
        pack_effect_slot(itm20_buf + REALMRUN_ITM_EFFECTS_OFF + REALMRUN_EFFECT_SLOT_SIZE,
                         REALMRUN_EFFECT_GROUP_MOVE, 2, 0, "", 0xDD);
        realmrun_itm itm20;
        CHECK(realmrun_itm_read(itm20_buf, sizeof(itm20_buf), &itm20) == REALMRUN_OK);
        CHECK(strlen(itm20.name) == 20 && itm20.id[0] == '\0');

        realmrun_item it_name20, it_name20_upper;
        CHECK(realmrun_item_from_itm(&itm20, &it_name20) == REALMRUN_OK);
        it_name20.combat_bonus = 4;
        CHECK(it_name20.has_itm == 1 && it_name20.itm_index == -1);
        CHECK(it_name20.id[0] == '\0' && strlen(it_name20.name) == 20);
        CHECK(strcmp(it_name20.name, "TwentyCharItemName20") == 0);

        memset(&it_name20_upper, 0, sizeof(it_name20_upper));
        it_name20_upper.combat_bonus = 2;
        CHECK(realmrun_item_bind_itm(&it_name20_upper, &itm20, -1) == REALMRUN_OK);
        strcpy(it_name20_upper.name, "TWENTYCHARITEMNAME20");
        it_name20_upper.value = 888;

        realmrun_hero h_n20 = out[0];
        realmrun_inventory_init(&h_n20.items);
        CHECK(realmrun_item_equip(&h_n20.items, &it_name20, NULL) == REALMRUN_OK);
        CHECK(realmrun_item_equip(&h_n20.items, &it_name20_upper, NULL) == REALMRUN_OK);

        size_t n20_sz = realmrun_heroes_save_size(&h_n20, 1);
        uint8_t *n20_b1 = calloc(1, n20_sz);
        uint8_t *n20_b2 = calloc(1, n20_sz);
        CHECK(realmrun_heroes_save(&h_n20, 1, n20_b1, n20_sz) == n20_sz);

        realmrun_hero h_n20_dec;
        int n20_cnt = -1;
        CHECK(realmrun_heroes_load(n20_b1, n20_sz, her_cat, 2, &itm20, 1,
                                   &h_n20_dec, 1, &n20_cnt) == REALMRUN_OK);
        CHECK(n20_cnt == 1 && h_n20_dec.items.count == 2);
        CHECK(h_n20_dec.items.slots[0].has_itm == 1 &&
              h_n20_dec.items.slots[0].itm_index == -1);
        CHECK(h_n20_dec.items.slots[0].id[0] == '\0');
        CHECK(strcmp(h_n20_dec.items.slots[0].name, "TwentyCharItemName20") == 0);
        CHECK(h_n20_dec.items.slots[0].value == 320 &&
              h_n20_dec.items.slots[0].combat_bonus == 4 &&
              h_n20_dec.items.slots[0].effect_count == 2);
        CHECK(strcmp(h_n20_dec.items.slots[1].name, "TWENTYCHARITEMNAME20") == 0);
        CHECK(h_n20_dec.items.slots[1].value == 888);

        CHECK(realmrun_heroes_save(&h_n20_dec, 1, n20_b2, n20_sz) == n20_sz);
        CHECK(memcmp(n20_b1, n20_b2, n20_sz) == 0);

        /* Unknown 20-char name-only stem is rejected against the catalog. */
        strcpy(h_n20.items.slots[0].name, "UnknownTwentyChrName");
        CHECK(realmrun_heroes_save(&h_n20, 1, n20_b1, n20_sz) == n20_sz);
        n20_cnt = -1;
        CHECK(realmrun_heroes_load(n20_b1, n20_sz, her_cat, 2, &itm20, 1,
                                   &h_n20_dec, 1, &n20_cnt) == REALMRUN_E_INVALID);
        CHECK(n20_cnt == -1);

        free(n20_b1);
        free(n20_b2);
    }

    free(blob1);
    free(blob2);
}

int main(void)
{
    test_hero_init();
    test_level_ladder();
    test_gain_xp();
    test_xp_awards();
    test_item_adapter();
    test_item_effects_and_bounds();
    test_her_progression_and_skills();
    test_ap_accrual_per_level();
    test_learn_skill_and_spellbook();
    test_original_free_order_and_ap_banking();
    test_active_effects_and_f06_amplification();
    test_hero_rebind_and_save_codec();
    test_satchel();
    test_transfer();
    test_combat_bonus_components();
    test_combat_integration();
    TEST_EXIT();
}
