/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "spell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/ai.h"
#include "../src/core/fog.h"
#include "../src/core/game.h"
#include "../src/core/hero.h"
#include "../src/core/scenario.h"
#include "../src/core/session.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static void write_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void write_padded_str(uint8_t *dst, size_t cap, const char *s)
{
    size_t n = 0;
    memset(dst, 0, cap);
    if (!s || cap == 0) {
        return;
    }
    while (n < cap - 1 && s[n] != '\0') {
        dst[n] = (uint8_t)s[n];
        n++;
    }
    dst[n] = 0;
}

static void write_effect_slot(uint8_t *slot_buf, uint16_t code,
                              uint16_t p1, uint16_t p2, const char *ref)
{
    memset(slot_buf, 0, REALMRUN_EFFECT_SLOT_SIZE);
    write_u16_le(slot_buf + 0x00, code);
    write_u16_le(slot_buf + 0x02, p1);
    write_u16_le(slot_buf + 0x04, p2);
    write_padded_str(slot_buf + 0x06, REALMRUN_EFFECT_REF_LEN, ref);
}

/* Synthetic 210-byte .SPL builder per docs/FORMATS.md S-M5-04 §7.1 */
static void make_synthetic_spl(uint8_t buf[REALMRUN_SPL_SIZE],
                               const char *name,
                               const char *desc,
                               uint16_t mana_cost,
                               const realmrun_effect_slot slots[4])
{
    int i;
    memset(buf, 0, REALMRUN_SPL_SIZE);
    write_padded_str(buf + 0x00, REALMRUN_SPL_NAME, name);
    write_padded_str(buf + 0x10, REALMRUN_SPL_DESC, desc);
    write_u16_le(buf + REALMRUN_SPL_MANA_OFF, mana_cost);
    for (i = 0; i < REALMRUN_SPL_EFFECT_SLOTS; i++) {
        uint8_t *s = buf + REALMRUN_SPL_EFFECTS_OFF +
                     (size_t)i * REALMRUN_EFFECT_SLOT_SIZE;
        write_effect_slot(s, slots[i].effect_code, slots[i].param1,
                          slots[i].param2, slots[i].ref_code);
    }
}

/* 1. Binary parser, enum table (fix1), & size / invariant validation */
static int test_binary_parser_and_invariants(void)
{
    uint8_t raw[REALMRUN_SPL_SIZE + 8];
    realmrun_spl spl;
    size_t raw_len = 0;
    const uint8_t *raw_ptr;
    realmrun_effect_slot slots[4];

    /* fix1: verify enum values match docs/FORMATS.md §3 table */
    CHECK(REALMRUN_EFFECT_NONE                   == 0);
    CHECK(REALMRUN_EFFECT_LEADERSHIP             == 1);
    CHECK(REALMRUN_EFFECT_CHAOS                  == 2);
    CHECK(REALMRUN_EFFECT_FORTIFY                == 3);
    CHECK(REALMRUN_EFFECT_FEAR                   == 4);
    CHECK(REALMRUN_EFFECT_MORALE                 == 5);
    CHECK(REALMRUN_EFFECT_SIEGE                  == 6);
    CHECK(REALMRUN_EFFECT_PERSONAL_MOVE          == 7);
    CHECK(REALMRUN_EFFECT_PERSONAL_STR           == 8);
    CHECK(REALMRUN_EFFECT_PATHFINDER             == 9);
    CHECK(REALMRUN_EFFECT_INCOME                 == 11);
    CHECK(REALMRUN_EFFECT_ENGINEERING            == 12);
    CHECK(REALMRUN_EFFECT_PERSONAL_FLIGHT        == 13);
    CHECK(REALMRUN_EFFECT_PERSONAL_HITS          == 14);
    CHECK(REALMRUN_EFFECT_INVISIBILITY           == 16);
    CHECK(REALMRUN_EFFECT_GROUP_MOVE             == 17);
    CHECK(REALMRUN_EFFECT_GROUP_HITS             == 18);
    CHECK(REALMRUN_EFFECT_LEARN_SPELL            == 20);
    CHECK(REALMRUN_EFFECT_SUMMON_ARMY            == 22);
    CHECK(REALMRUN_EFFECT_PERSONAL_RESIST        == 23);
    CHECK(REALMRUN_EFFECT_ITEM_GROUP_BONUS       == 24);
    CHECK(REALMRUN_EFFECT_BLESS                  == 25);
    CHECK(REALMRUN_EFFECT_ENEMY_CURSE            == 26);
    CHECK(REALMRUN_EFFECT_ENEMY_MOVE_PENALTY     == 27);
    CHECK(REALMRUN_EFFECT_GROUP_DICE             == 28);
    CHECK(REALMRUN_EFFECT_REVEAL_MAP             == 29);
    CHECK(REALMRUN_EFFECT_PERSONAL_COMBAT        == 30);
    CHECK(REALMRUN_EFFECT_GROUP_FLIGHT           == 31);
    CHECK(REALMRUN_EFFECT_PERSONAL_STRIKE        == 32);
    CHECK(REALMRUN_EFFECT_ENEMY_DISEASE          == 33);
    CHECK(REALMRUN_EFFECT_TELEPORT               == 35);
    CHECK(REALMRUN_EFFECT_CREATE_ITEM            == 36);
    CHECK(REALMRUN_EFFECT_COMBAT_MOD_38          == 38);
    CHECK(REALMRUN_EFFECT_COMBAT_MOD_39          == 39);
    CHECK(REALMRUN_EFFECT_ENEMY_SLOW             == 40);
    CHECK(REALMRUN_EFFECT_GROUP_DISEASE_ATTACK   == 42);
    CHECK(REALMRUN_EFFECT_GROUP_LIGHTNING_ATTACK == 43);
    CHECK(REALMRUN_EFFECT_PERSONAL_CRIT          == 47);
    CHECK(REALMRUN_EFFECT_GROUP_SHIELD           == 48);
    CHECK(REALMRUN_EFFECT_GROUP_REGEN            == 49);
    CHECK(REALMRUN_EFFECT_GROUP_IMMUNE           == 50);
    CHECK(REALMRUN_EFFECT_GROUP_PROT             == 51);
    CHECK(REALMRUN_EFFECT_GROUP_WALLS            == 52);
    CHECK(REALMRUN_EFFECT_GROUP_UNDEAD           == 53);
    CHECK(REALMRUN_EFFECT_LIFE_DRAIN             == 54);
    CHECK(REALMRUN_EFFECT_MANA_DRAIN             == 56);
    CHECK(REALMRUN_EFFECT_BANISH_SUMMONS         == 58);
    CHECK(REALMRUN_EFFECT_SHATTER_ITEM           == 59);
    CHECK(REALMRUN_EFFECT_DISPEL                 == 60);

    memset(slots, 0, sizeof(slots));
    /* Fixture A (§7.1): Multi-slot buff spell with empty slots */
    slots[0].effect_code = REALMRUN_EFFECT_GROUP_MOVE;   /* 17 */
    slots[0].param1      = 1;
    slots[1].effect_code = REALMRUN_EFFECT_GROUP_FLIGHT; /* 31 */
    slots[1].param1      = 4;

    memset(raw, 0, sizeof(raw));
    make_synthetic_spl(raw, "TestAura", "Synthetic test buff spell.", 6, slots);

    /* Size checks: < 210 -> E_TRUNCATED, > 210 -> E_INVALID, NULL -> E_INVALID */
    CHECK(realmrun_spl_read(NULL, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, NULL) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spl_read(raw, 0, &spl) == REALMRUN_E_TRUNCATED);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE - 1, &spl) ==
          REALMRUN_E_TRUNCATED);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE + 1, &spl) ==
          REALMRUN_E_INVALID);

    /* Valid Fixture A */
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    CHECK(strcmp(spl.name, "TestAura") == 0);
    CHECK(strcmp(spl.description, "Synthetic test buff spell.") == 0);
    CHECK(spl.mana_cost == 6);
    CHECK(spl.effect_count == 2);
    CHECK(spl.invariant_flags == REALMRUN_SPL_INV_OK);
    CHECK(spl.effects[0].effect_code == 17);
    CHECK(spl.effects[0].param1 == 1);
    CHECK(spl.effects[0].param2 == 0);
    CHECK(spl.effects[0].ref_code[0] == '\0');
    CHECK(spl.effects[1].effect_code == 31);
    CHECK(spl.effects[1].param1 == 4);
    CHECK(spl.effects[2].effect_code == 0);
    CHECK(spl.effects[3].effect_code == 0);

    raw_ptr = realmrun_spl_raw(&spl, &raw_len);
    CHECK(raw_ptr != NULL);
    CHECK(raw_len == REALMRUN_SPL_SIZE);
    CHECK(memcmp(raw_ptr, raw, REALMRUN_SPL_SIZE) == 0);
    CHECK(realmrun_spl_raw(NULL, &raw_len) == NULL);
    CHECK(raw_len == 0);

    /* Fixture B (§7.1): Summon spell */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY; /* 22 */
    slots[0].param1      = 1;
    slots[0].param2      = 3;
    memcpy(slots[0].ref_code, "UNT_GOAT", 9);
    make_synthetic_spl(raw, "CallGoats", "Summons 1 to 3 mountain goats.",
                       10, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    CHECK(spl.mana_cost == 10);
    CHECK(spl.effect_count == 1);
    CHECK(spl.effects[0].effect_code == 22);
    CHECK(spl.effects[0].param1 == 1);
    CHECK(spl.effects[0].param2 == 3);
    CHECK(strcmp(spl.effects[0].ref_code, "UNT_GOAT") == 0);

    /* Fixture C (§7.1): Instant map-reveal spell */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_REVEAL_MAP; /* 29 */
    slots[0].param1      = 12;
    slots[0].param2      = 4;
    make_synthetic_spl(raw, "FarSight", "Reveals map tiles and ruins.",
                       8, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    CHECK(spl.effects[0].effect_code == 29);
    CHECK(spl.effects[0].param1 == 12);
    CHECK(spl.effects[0].param2 == 4);

    /* Invariant 1: mana_cost == 0 rejected in strict, flagged in lenient */
    make_synthetic_spl(raw, "ZeroMana", "Bad mana.", 0, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_ZERO_MANA) != 0);
    CHECK(realmrun_spl_read_lenient(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_OK);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_ZERO_MANA) != 0);

    /* Invariant 2: slot 0 empty */
    memset(slots, 0, sizeof(slots));
    make_synthetic_spl(raw, "NoEffect", "All slots empty.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_SLOT0_EMPTY) != 0);

    /* Invariant 3: non-contiguous slot packing (slot 1 empty, slot 2 active) */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = 17;
    slots[0].param1      = 1;
    slots[2].effect_code = 31;
    slots[2].param1      = 2;
    make_synthetic_spl(raw, "GapSlots", "Hole at slot 1.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_NON_CONTIGUOUS) != 0);

    /* Invariant 4: dirty empty slot (effect_code == 0 with param1 != 0) */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = 17;
    slots[0].param1      = 1;
    slots[1].effect_code = 0;
    slots[1].param1      = 99;
    make_synthetic_spl(raw, "DirtyEmpty", "Dirty slot 1.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_DIRTY_EMPTY_SLOT) != 0);

    /* Invariant 5: param2 != 0 on non-22/29 effect code */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = 17;
    slots[0].param1      = 1;
    slots[0].param2      = 2;
    make_synthetic_spl(raw, "BadParam2", "Unexpected param2.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_UNEXPECTED_PARAM2) != 0);

    /* Invariant 6: ref_code on non-22, or missing ref_code on 22 */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = 17;
    slots[0].param1      = 1;
    memcpy(slots[0].ref_code, "UNT_GOAT", 9);
    make_synthetic_spl(raw, "BadRef1", "Ref on non-summon.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_UNEXPECTED_REF) != 0);

    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = 22;
    slots[0].param1      = 1;
    make_synthetic_spl(raw, "BadRef2", "Missing ref on summon.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) ==
          REALMRUN_E_INVALID);
    CHECK((spl.invariant_flags & REALMRUN_SPL_INV_UNEXPECTED_REF) != 0);

    return 0;
}

/* 2. String truncation with post-NUL writer-memory garbage (§7.1, §7.2) */
static int test_string_truncation_with_garbage(void)
{
    uint8_t raw[REALMRUN_SPL_SIZE];
    realmrun_effect_slot slots[4];
    realmrun_spl spl;

    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    slots[0].param1      = 2;
    slots[0].param2      = 4;
    memcpy(slots[0].ref_code, "UNT_GOAT", 9);

    make_synthetic_spl(raw, "TestAura", "Short desc", 6, slots);

    /* Inject post-NUL sentinel bytes per §7.1 */
    raw[0x09] = 0xDE;
    raw[0x0A] = 0xAD;
    raw[0x0B] = 0xBE;
    raw[0x0C] = 0xEF;
    memset(raw + 0x1B, 0xCC, 0x8F - 0x1B + 1);
    /* Post-NUL garbage in slot 0 ref_code (+0x0F) and slot 1 empty ref_code */
    raw[REALMRUN_SPL_EFFECTS_OFF + 0x0F] = 0xFE;
    raw[REALMRUN_SPL_EFFECTS_OFF + 0x10 + 0x07] = 0xAB;
    raw[REALMRUN_SPL_EFFECTS_OFF + 0x10 + 0x0F] = 0xCD;

    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    CHECK(strcmp(spl.name, "TestAura") == 0);
    CHECK(strlen(spl.name) == 8);
    CHECK(strcmp(spl.description, "Short desc") == 0);
    CHECK(strlen(spl.description) == 10);
    CHECK(strcmp(spl.effects[0].ref_code, "UNT_GOAT") == 0);
    CHECK(spl.effects[1].ref_code[0] == '\0');

    return 0;
}

/* 3. Case-insensitive stem resolution & eddata/Spell.lst (§1.2, fix7) */
static int test_stem_and_spell_lst(void)
{
    const char *lst_text = "SPL_TST1\r\nSPL_SUM1\r\n  spl_rev1.spl \n";
    const char *long_tok = "ABCDEFGHIJKLMNOP.SPL\n";
    const char *long_raw = "123456789012345\n";
    const char *nine_stem = "ABCDEFGHI\n";
    const char *nine_ext  = "ABCDEFGHI.SPL\n";
    const char *eight_ext = "ABCDEFGH.SPL\n";
    realmrun_spell_lst lst;
    char path[REALMRUN_SPELL_PATH_MAX];

    CHECK(realmrun_spell_lst_parse(lst_text, strlen(lst_text), &lst) ==
          REALMRUN_OK);
    CHECK(lst.count == 3);
    CHECK(strcmp(lst.stems[0], "SPL_TST1") == 0);
    CHECK(strcmp(lst.stems[1], "SPL_SUM1") == 0);
    CHECK(strcmp(lst.stems[2], "SPL_REV1") == 0);

    CHECK(realmrun_spell_lst_find(&lst, "spl_tst1") == 0);
    CHECK(realmrun_spell_lst_find(&lst, "SPL_SUM1.SPL") == 1);
    CHECK(realmrun_spell_lst_find(&lst, "Spl_Rev1") == 2);
    CHECK(realmrun_spell_lst_find(&lst, "SPL_NONE") == -1);

    CHECK(realmrun_spell_stem_equals("spl_tst1", "SPL_TST1") == 1);
    CHECK(realmrun_spell_stem_equals("spl_tst1.spl", "SPL_TST1") == 1);
    CHECK(realmrun_spell_stem_equals("unt_goat.arm", "UNT_GOAT") == 1);
    CHECK(realmrun_spell_stem_equals("SPL_TST1", "SPL_TST2") == 0);

    /* fix7: reject tokens longer than buffer and stems > REALMRUN_SPELL_STEM_MAX (8) */
    CHECK(realmrun_spell_lst_parse(long_tok, strlen(long_tok), &lst) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spell_lst_parse(long_raw, strlen(long_raw), &lst) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spell_lst_parse(nine_stem, strlen(nine_stem), &lst) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spell_lst_parse(nine_ext, strlen(nine_ext), &lst) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spell_lst_parse(eight_ext, strlen(eight_ext), &lst) ==
          REALMRUN_OK);
    CHECK(lst.count == 1);
    CHECK(strcmp(lst.stems[0], "ABCDEFGH") == 0);

    /* fix7: stem_core_len rejects trailing non-whitespace garbage and >8 stems */
    CHECK(realmrun_spell_stem_equals("SPL_TST1   ", "SPL_TST1") == 1);
    CHECK(realmrun_spell_stem_equals("SPL_TST1 garbage", "SPL_TST1") == 0);
    CHECK(realmrun_spell_stem_equals("SPL_TST1.SPL extra", "SPL_TST1") == 0);
    CHECK(realmrun_spell_stem_equals("ABCDEFGHI", "ABCDEFGHI") == 0);
    CHECK(realmrun_spell_stem_equals("ABCDEFGHI.SPL", "ABCDEFGHI") == 0);
    CHECK(realmrun_spell_stem_equals("SPL.TST1", "SPL.TST1") == 0);
    CHECK(realmrun_spell_lst_find(&lst, "ABCDEFGH trailing") == -1);
    CHECK(realmrun_spell_build_spl_path("SPL_TST1 junk", path, sizeof(path)) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spell_build_spl_path("ABCDEFGHI", path, sizeof(path)) ==
          REALMRUN_E_INVALID);
    CHECK(realmrun_spell_build_arm_path("ABCDEFGHI.ARM", path, sizeof(path)) ==
          REALMRUN_E_INVALID);

    CHECK(realmrun_spell_build_spl_path("spl_tst1", path, sizeof(path)) ==
          REALMRUN_OK);
    CHECK(strcmp(path, "SPELL/SPL_TST1.SPL") == 0);

    CHECK(realmrun_spell_build_arm_path("unt_goat", path, sizeof(path)) ==
          REALMRUN_OK);
    CHECK(strcmp(path, "ARMY/UNT_GOAT.ARM") == 0);

    /* Small buffer -> E_OVERRUN */
    CHECK(realmrun_spell_build_spl_path("spl_tst1", path, 8) ==
          REALMRUN_E_OVERRUN);

    return 0;
}

/* 4. Shared EffectSlot decoder (.HER & .ITM) + hero spell learning (§4, fix6) */
static int test_hero_and_item_shared_decoder(void)
{
    uint8_t itm_buf[REALMRUN_ITM_SIZE_MIN];
    realmrun_itm itm;
    realmrun_effect_slot itm_slots[REALMRUN_ITM_EFFECT_SLOTS];

    uint8_t her_buf[REALMRUN_HER_SIZE];
    uint8_t bad_buf[REALMRUN_HER_SIZE];
    realmrun_her her;
    realmrun_her bad_her;
    realmrun_her_progression prog;
    realmrun_her_spell_offer offers[REALMRUN_HER_SKILL_SLOTS];
    size_t offer_count = 0;
    realmrun_her_learn_result learn;
    int ap_pool;
    int i;

    /* .ITM EffectSlots at 0xB8..0xD7 */
    memset(itm_buf, 0, sizeof(itm_buf));
    write_padded_str(itm_buf + 0x00, REALMRUN_ITM_NAME, "RingOfMight");
    write_effect_slot(itm_buf + REALMRUN_ITM_EFFECTS_OFF,
                      REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "");
    write_effect_slot(itm_buf + REALMRUN_ITM_EFFECTS_OFF + 16,
                      REALMRUN_EFFECT_PERSONAL_FLIGHT, 0, 0, "");

    CHECK(realmrun_itm_read(itm_buf, sizeof(itm_buf), &itm) == REALMRUN_OK);
    CHECK(realmrun_itm_decode_effects(&itm, itm_slots) == REALMRUN_OK);
    CHECK(itm_slots[0].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(itm_slots[0].param1 == 2);
    CHECK(itm_slots[1].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT);
    CHECK(itm_slots[1].param1 == 0);

    /* .HER progression block at 0x3D2..0x4AF (§4.1, §7.1) */
    memset(her_buf, 0, sizeof(her_buf));
    write_padded_str(her_buf + 0x00, REALMRUN_HER_NAME, "Archmage");
    write_u16_le(her_buf + REALMRUN_HER_STARTING_AP_OFF, 4);
    for (i = 0; i < REALMRUN_HER_SKILL_SLOTS; i++) {
        write_u16_le(her_buf + REALMRUN_HER_XP_THRESH_OFF + (size_t)i * 2u,
                     (uint16_t)((i + 1) * 10));
        write_u16_le(her_buf + REALMRUN_HER_AP_GRANTS_OFF + (size_t)i * 2u,
                     3);
    }
    /* Slot 0: learn spell SPL_TST1 (cost 2 AP)
     * Slot 1: passive Personal Strength +1 (effect_code 8, cost 1 AP)
     * Slot 2: learn spell SPL_SUM1 (cost 4 AP) */
    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 0 * 16,
                      REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "SPL_TST1");
    write_u16_le(her_buf + REALMRUN_HER_AP_COSTS_OFF + 0 * 2, 2);

    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 1 * 16,
                      REALMRUN_EFFECT_PERSONAL_STR, 1, 0, "");
    write_u16_le(her_buf + REALMRUN_HER_AP_COSTS_OFF + 1 * 2, 1);

    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 2 * 16,
                      REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "SPL_SUM1");
    write_u16_le(her_buf + REALMRUN_HER_AP_COSTS_OFF + 2 * 2, 4);

    CHECK(realmrun_her_read(her_buf, sizeof(her_buf), &her) == REALMRUN_OK);
    CHECK(realmrun_her_decode_progression(&her, &prog) == REALMRUN_OK);
    CHECK(prog.starting_ap == 4);
    CHECK(prog.xp_thresholds[0] == 10);
    CHECK(prog.ap_grants[0] == 3);
    CHECK(prog.skills[0].effect_code == 20);
    CHECK(strcmp(prog.skills[0].ref_code, "SPL_TST1") == 0);
    CHECK(prog.skills[1].effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(prog.skills[1].param1 == 1);

    /* List spells offered by hero class: only effect_code == 20 slots */
    CHECK(realmrun_her_list_spells(&her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_OK);
    CHECK(offer_count == 2);
    CHECK(offers[0].slot_index == 0);
    CHECK(offers[0].tier_level == 1);
    CHECK(offers[0].ap_cost == 2);
    CHECK(strcmp(offers[0].spl_stem, "SPL_TST1") == 0);
    CHECK(offers[1].slot_index == 2);
    CHECK(offers[1].tier_level == 3);
    CHECK(offers[1].ap_cost == 4);
    CHECK(strcmp(offers[1].spl_stem, "SPL_SUM1") == 0);

    /* Spend AP to learn spell slot 0 (cost 2) and passive slot 1 (cost 1) */
    ap_pool = (int)prog.starting_ap; /* 4 AP */
    CHECK(realmrun_her_learn_slot(&her, 0, &ap_pool, &learn) == REALMRUN_OK);
    CHECK(learn.is_spell == 1);
    CHECK(learn.ap_spent == 2);
    CHECK(strcmp(learn.spl_stem, "SPL_TST1") == 0);
    CHECK(ap_pool == 2);

    /* Insufficient AP for slot 2 (costs 4 AP, only 2 AP left) */
    CHECK(realmrun_her_learn_slot(&her, 2, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);
    CHECK(ap_pool == 2);

    /* Learn passive slot 1 (costs 1 AP) */
    CHECK(realmrun_her_learn_slot(&her, 1, &ap_pool, &learn) == REALMRUN_OK);
    CHECK(learn.is_spell == 0);
    CHECK(learn.effect_code == REALMRUN_EFFECT_PERSONAL_STR);
    CHECK(learn.param1 == 1);
    CHECK(learn.ap_spent == 1);
    CHECK(ap_pool == 1);

    /* fix6: list_spells and learn_slot share the same .HER slot invariants */
    /* (a) effect 20 with ap_cost == 0 rejected by both */
    memcpy(bad_buf, her_buf, sizeof(bad_buf));
    write_u16_le(bad_buf + REALMRUN_HER_AP_COSTS_OFF + 0 * 2, 0);
    CHECK(realmrun_her_read(bad_buf, sizeof(bad_buf), &bad_her) == REALMRUN_OK);
    CHECK(realmrun_her_list_spells(&bad_her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_E_INVALID);
    ap_pool = 10;
    CHECK(realmrun_her_learn_slot(&bad_her, 0, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);
    CHECK(ap_pool == 10);

    /* (b) effect 20 with ap_cost == 5 (> 4) rejected by both */
    memcpy(bad_buf, her_buf, sizeof(bad_buf));
    write_u16_le(bad_buf + REALMRUN_HER_AP_COSTS_OFF + 0 * 2, 5);
    CHECK(realmrun_her_read(bad_buf, sizeof(bad_buf), &bad_her) == REALMRUN_OK);
    CHECK(realmrun_her_list_spells(&bad_her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_E_INVALID);
    ap_pool = 10;
    CHECK(realmrun_her_learn_slot(&bad_her, 0, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);
    CHECK(ap_pool == 10);

    /* (c) effect 20 with empty ref_code rejected by both */
    memcpy(bad_buf, her_buf, sizeof(bad_buf));
    write_effect_slot(bad_buf + REALMRUN_HER_SKILLS_OFF + 0 * 16,
                      REALMRUN_EFFECT_LEARN_SPELL, 0, 0, "");
    CHECK(realmrun_her_read(bad_buf, sizeof(bad_buf), &bad_her) == REALMRUN_OK);
    CHECK(realmrun_her_list_spells(&bad_her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_E_INVALID);
    ap_pool = 10;
    CHECK(realmrun_her_learn_slot(&bad_her, 0, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);

    /* (d) effect 20 with non-zero param1 rejected by both */
    memcpy(bad_buf, her_buf, sizeof(bad_buf));
    write_effect_slot(bad_buf + REALMRUN_HER_SKILLS_OFF + 0 * 16,
                      REALMRUN_EFFECT_LEARN_SPELL, 1, 0, "SPL_TST1");
    CHECK(realmrun_her_read(bad_buf, sizeof(bad_buf), &bad_her) == REALMRUN_OK);
    CHECK(realmrun_her_list_spells(&bad_her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_E_INVALID);
    ap_pool = 10;
    CHECK(realmrun_her_learn_slot(&bad_her, 0, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);

    /* (e) non-20 active slot with non-empty ref_code rejected by both */
    memcpy(bad_buf, her_buf, sizeof(bad_buf));
    write_effect_slot(bad_buf + REALMRUN_HER_SKILLS_OFF + 1 * 16,
                      REALMRUN_EFFECT_PERSONAL_STR, 1, 0, "SPL_LEAK");
    CHECK(realmrun_her_read(bad_buf, sizeof(bad_buf), &bad_her) == REALMRUN_OK);
    CHECK(realmrun_her_list_spells(&bad_her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_E_INVALID);
    ap_pool = 10;
    CHECK(realmrun_her_learn_slot(&bad_her, 1, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);
    CHECK(ap_pool == 10);

    /* (f) non-20 active slot with ap_cost == 5 (> 4) rejected by both */
    memcpy(bad_buf, her_buf, sizeof(bad_buf));
    write_u16_le(bad_buf + REALMRUN_HER_AP_COSTS_OFF + 1 * 2, 5);
    CHECK(realmrun_her_read(bad_buf, sizeof(bad_buf), &bad_her) == REALMRUN_OK);
    CHECK(realmrun_her_list_spells(&bad_her, offers, REALMRUN_HER_SKILL_SLOTS,
                                   &offer_count) == REALMRUN_E_INVALID);
    ap_pool = 10;
    CHECK(realmrun_her_learn_slot(&bad_her, 1, &ap_pool, &learn) ==
          REALMRUN_E_INVALID);
    CHECK(ap_pool == 10);

    return 0;
}

/* 5 & 6. Mana check/deduction, dispatch, clamps, summons, flags (fix2,4,5,8) */
static int test_cast_dispatch_and_clamps(void)
{
    uint8_t raw[REALMRUN_SPL_SIZE];
    realmrun_effect_slot slots[4];
    realmrun_spl spl;
    realmrun_spell_cast_result res;
    realmrun_rules rules;
    realmrun_rules rules_bad_fbl;
    realmrun_codepatch cfg;
    realmrun_rng rng;
    int mana;
    int i;

    memset(&rules, 0, sizeof(rules));
    rules.combat.finalbonuslimit.shape       = REALMRUN_RULE_SHAPE_RANGE;
    rules.combat.finalbonuslimit.status      = REALMRUN_RULE_OK;
    rules.combat.finalbonuslimit.v.range.min = -5;
    rules.combat.finalbonuslimit.v.range.max = 20;
    rules.combat.leadershipchaoslimit.shape       = REALMRUN_RULE_SHAPE_RANGE;
    rules.combat.leadershipchaoslimit.status      = REALMRUN_RULE_OK;
    rules.combat.leadershipchaoslimit.v.range.min = -3;
    rules.combat.leadershipchaoslimit.v.range.max = 5;
    rules.combat.moralefearlimit.shape       = REALMRUN_RULE_SHAPE_RANGE;
    rules.combat.moralefearlimit.status      = REALMRUN_RULE_OK;
    rules.combat.moralefearlimit.v.range.min = -2;
    rules.combat.moralefearlimit.v.range.max = 5;
    rules.combat.fortifysiegelimit.shape       = REALMRUN_RULE_SHAPE_RANGE;
    rules.combat.fortifysiegelimit.status      = REALMRUN_RULE_OK;
    rules.combat.fortifysiegelimit.v.range.min = -4;
    rules.combat.fortifysiegelimit.v.range.max = 5;

    memset(&rules_bad_fbl, 0, sizeof(rules_bad_fbl));
    rules_bad_fbl.combat.finalbonuslimit.status = REALMRUN_RULE_MISSING;

    memset(&cfg, 0, sizeof(cfg)); /* all off (vanilla) */
    realmrun_rng_seed(&rng, 0x12345678ULL);

    /* Scope classification across Personal / Group / Enemy / Instant / Passive */
    CHECK(realmrun_spell_classify_effect(0) == REALMRUN_SPELL_SCOPE_NONE);
    CHECK(realmrun_spell_classify_effect(7) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(8) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(9) == REALMRUN_SPELL_SCOPE_PERSONAL);
    /* fix4: 11 (income), 12 (engineering), 16 (invisibility) are active scopes */
    CHECK(realmrun_spell_classify_effect(11) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(12) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(13) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(14) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(16) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(23) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(30) == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(realmrun_spell_classify_effect(32) == REALMRUN_SPELL_SCOPE_PERSONAL);

    CHECK(realmrun_spell_classify_effect(17) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(18) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(24) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(28) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(31) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(38) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(39) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(42) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(43) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(51) == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(realmrun_spell_classify_effect(52) == REALMRUN_SPELL_SCOPE_GROUP);

    CHECK(realmrun_spell_classify_effect(2) == REALMRUN_SPELL_SCOPE_ENEMY);
    CHECK(realmrun_spell_classify_effect(4) == REALMRUN_SPELL_SCOPE_ENEMY);
    CHECK(realmrun_spell_classify_effect(26) == REALMRUN_SPELL_SCOPE_ENEMY);
    CHECK(realmrun_spell_classify_effect(27) == REALMRUN_SPELL_SCOPE_ENEMY);
    CHECK(realmrun_spell_classify_effect(33) == REALMRUN_SPELL_SCOPE_ENEMY);
    CHECK(realmrun_spell_classify_effect(40) == REALMRUN_SPELL_SCOPE_ENEMY);

    CHECK(realmrun_spell_classify_effect(22) == REALMRUN_SPELL_SCOPE_INSTANT);
    CHECK(realmrun_spell_classify_effect(29) == REALMRUN_SPELL_SCOPE_INSTANT);
    CHECK(realmrun_spell_classify_effect(35) == REALMRUN_SPELL_SCOPE_INSTANT);
    CHECK(realmrun_spell_classify_effect(36) == REALMRUN_SPELL_SCOPE_INSTANT);
    CHECK(realmrun_spell_classify_effect(58) == REALMRUN_SPELL_SCOPE_INSTANT);
    CHECK(realmrun_spell_classify_effect(59) == REALMRUN_SPELL_SCOPE_INSTANT);
    CHECK(realmrun_spell_classify_effect(60) == REALMRUN_SPELL_SCOPE_INSTANT);

    CHECK(realmrun_spell_classify_effect(15) == REALMRUN_SPELL_SCOPE_PASSIVE);
    CHECK(realmrun_spell_classify_effect(20) == REALMRUN_SPELL_SCOPE_PASSIVE);

    /* Multi-effect spell: Personal Str (8), Group Hits (18), Enemy Curse (26) */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_PERSONAL_STR; /* 8 */
    slots[0].param1      = 2;
    slots[1].effect_code = REALMRUN_EFFECT_GROUP_HITS;   /* 18 */
    slots[1].param1      = 3;
    slots[2].effect_code = REALMRUN_EFFECT_ENEMY_CURSE;  /* 26 */
    slots[2].param1      = 4;
    make_synthetic_spl(raw, "TriCast", "Three-scope test.", 8, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);

    /* Insufficient mana (< 8): rejected, mana untouched */
    mana = 7;
    CHECK(realmrun_spell_cast(&spl, &mana, 1, &rules, &cfg, &rng, &res) ==
          REALMRUN_E_INVALID);
    CHECK(mana == 7);
    CHECK(res.mana_insufficient == 1);

    /* Sufficient mana (20) at vanilla caster level 6 (multiplier x2) */
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 6, &rules, &cfg, &rng, &res) ==
          REALMRUN_OK);
    CHECK(mana == 12);
    CHECK(res.mana_spent == 8);
    CHECK(res.mana_remaining == 12);
    CHECK(res.slot_count == 3);
    CHECK(res.personal_count == 1);
    CHECK(res.group_count == 1);
    CHECK(res.enemy_count == 1);
    CHECK(res.instant_count == 0);
    CHECK(res.has_banish == 0);
    CHECK(res.has_shatter == 0);
    CHECK(res.has_dispel == 0);

    /* Slot 0: Personal Str 2 * 2 = +4 */
    CHECK(res.slots[0].scope == REALMRUN_SPELL_SCOPE_PERSONAL);
    CHECK(res.slots[0].multiplier == 2);
    CHECK(res.slots[0].amp_param1 == 4);
    CHECK(res.slots[0].signed_delta == 4);
    CHECK(res.slots[0].clamped_delta == 4);

    /* Slot 1: Group Hits 3 * 2 = 6, clamped to vanilla max_hits 4 */
    CHECK(res.slots[1].scope == REALMRUN_SPELL_SCOPE_GROUP);
    CHECK(res.slots[1].amp_param1 == 6);
    CHECK(res.slots[1].clamped_delta == 4);

    /* Master/group toggle matrix for F-11 (hp cap):
     * (0,0)->4, (1,0)->4, (0,1)->4, (1,1)->7, NULL->4 */
    cfg.master = 0;
    cfg.group[REALMRUN_CODEPATCH_G_HP] = 0;
    CHECK(realmrun_spell_clamp_unit_hits(&cfg, 6) == 4);
    cfg.master = 1;
    cfg.group[REALMRUN_CODEPATCH_G_HP] = 0;
    CHECK(realmrun_spell_clamp_unit_hits(&cfg, 6) == 4);
    cfg.master = 0;
    cfg.group[REALMRUN_CODEPATCH_G_HP] = 1;
    CHECK(realmrun_spell_clamp_unit_hits(&cfg, 6) == 4);
    cfg.master = 1;
    cfg.group[REALMRUN_CODEPATCH_G_HP] = 1;
    CHECK(realmrun_spell_clamp_unit_hits(&cfg, 6) == 6);
    CHECK(realmrun_spell_clamp_unit_hits(&cfg, 9) == 7);
    CHECK(realmrun_spell_clamp_unit_hits(NULL, 6) == 4);

    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 6, &rules, &cfg, &rng, &res) ==
          REALMRUN_OK);
    CHECK(res.slots[1].clamped_delta == 6);

    /* Slot 2: Enemy Curse 4 * 2 = -8, clamped by final_bonus_limit [-5, 20] */
    CHECK(res.slots[2].scope == REALMRUN_SPELL_SCOPE_ENEMY);
    CHECK(res.slots[2].signed_delta == -8);
    CHECK(res.slots[2].clamped_delta == -5);

    /* Direct unit strength clamp helper */
    CHECK(realmrun_spell_clamp_unit_strength(&rules, 0) == 1);
    CHECK(realmrun_spell_clamp_unit_strength(&rules, 12) ==
          REALMRUN_SPELL_MAX_UNIT_STRENGTH);

    /* fix2: movement effects (7 personal move, 17 group move) are NEVER clamped
     * by finalbonuslimit or REALMRUN_SPELL_MAX_UNIT_STRENGTH (9).
     * Strength effects (8, 24, 28) ARE clamped by finalbonuslimit when status
     * is OK, and fall back to REALMRUN_SPELL_MAX_UNIT_STRENGTH (9) when rules
     * is NULL or finalbonuslimit.status != REALMRUN_RULE_OK. */
    CHECK(realmrun_spell_clamp_combat_delta(
              NULL, REALMRUN_EFFECT_PERSONAL_MOVE, 25) == 25);
    CHECK(realmrun_spell_clamp_combat_delta(
              NULL, REALMRUN_EFFECT_GROUP_MOVE, 25) == 25);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_PERSONAL_MOVE, 25) == 25);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_GROUP_MOVE, 25) == 25);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules_bad_fbl, REALMRUN_EFFECT_PERSONAL_MOVE, 25) == 25);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules_bad_fbl, REALMRUN_EFFECT_GROUP_MOVE, 25) == 25);

    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_PERSONAL_STR, 15) == 15);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_PERSONAL_STR, 25) == 20);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_ITEM_GROUP_BONUS, 25) == 20);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_GROUP_DICE, 25) == 25);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules, REALMRUN_EFFECT_GROUP_WALLS, 25) == 25);

    CHECK(realmrun_spell_clamp_combat_delta(
              NULL, REALMRUN_EFFECT_PERSONAL_STR, 15) ==
          REALMRUN_SPELL_MAX_UNIT_STRENGTH);
    CHECK(realmrun_spell_clamp_combat_delta(
              NULL, REALMRUN_EFFECT_ITEM_GROUP_BONUS, 15) ==
          REALMRUN_SPELL_MAX_UNIT_STRENGTH);
    CHECK(realmrun_spell_clamp_combat_delta(
              NULL, REALMRUN_EFFECT_GROUP_DICE, 15) == 15);

    CHECK(realmrun_spell_clamp_combat_delta(
              &rules_bad_fbl, REALMRUN_EFFECT_PERSONAL_STR, 15) ==
          REALMRUN_SPELL_MAX_UNIT_STRENGTH);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules_bad_fbl, REALMRUN_EFFECT_ITEM_GROUP_BONUS, 15) ==
          REALMRUN_SPELL_MAX_UNIT_STRENGTH);
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules_bad_fbl, REALMRUN_EFFECT_GROUP_DICE, 15) == 15);
    rules_bad_fbl.combat.finalbonuslimit.status = REALMRUN_RULE_WRONGSHAPE;
    CHECK(realmrun_spell_clamp_combat_delta(
              &rules_bad_fbl, REALMRUN_EFFECT_PERSONAL_STR, 15) ==
          REALMRUN_SPELL_MAX_UNIT_STRENGTH);

    /* Cast a spell with movement, strength and Assassin at level 9 (x3). */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_PERSONAL_MOVE; /* 7: 8*3 = 24 */
    slots[0].param1      = 8;
    slots[1].effect_code = REALMRUN_EFFECT_GROUP_MOVE;    /* 17: 8*3 = 24 */
    slots[1].param1      = 8;
    slots[2].effect_code = REALMRUN_EFFECT_PERSONAL_STR;  /* 8: 5*3 = 15 */
    slots[2].param1      = 5;
    slots[3].effect_code = REALMRUN_EFFECT_GROUP_DICE;    /* 28: 8*3 = 24 */
    slots[3].param1      = 8;
    make_synthetic_spl(raw, "MoveVsStr", "Move & str clamp test.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);

    /* With rules (finalbonuslimit max 20): movement and Assassin stay at 24. */
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 9, &rules, NULL, NULL, &res) ==
          REALMRUN_OK);
    CHECK(res.slots[0].clamped_delta == 24);
    CHECK(res.slots[1].clamped_delta == 24);
    CHECK(res.slots[2].clamped_delta == 15);
    CHECK(res.slots[3].clamped_delta == 24);

    /* With rules_bad_fbl (status != OK): move stays 24, str falls back to 9 */
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 9, &rules_bad_fbl, NULL, NULL,
                              &res) == REALMRUN_OK);
    CHECK(res.slots[0].clamped_delta == 24);
    CHECK(res.slots[1].clamped_delta == 24);
    CHECK(res.slots[2].clamped_delta == REALMRUN_SPELL_MAX_UNIT_STRENGTH);
    CHECK(res.slots[3].clamped_delta == 24);

    /* With rules == NULL: move stays 24, str falls back to 9 */
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 9, NULL, NULL, NULL, &res) ==
          REALMRUN_OK);
    CHECK(res.slots[0].clamped_delta == 24);
    CHECK(res.slots[1].clamped_delta == 24);
    CHECK(res.slots[2].clamped_delta == REALMRUN_SPELL_MAX_UNIT_STRENGTH);
    CHECK(res.slots[3].clamped_delta == 24);

    /* Summon spell range (param1..param2) and fixed count (param2 == 0) */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    slots[0].param1      = 2;
    slots[0].param2      = 5;
    memcpy(slots[0].ref_code, "UNT_GOAT", 9);
    make_synthetic_spl(raw, "CallGoats", "Summon 2..5.", 10, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);

    for (i = 0; i < 20; i++) {
        mana = 15;
        CHECK(realmrun_spell_cast(&spl, &mana, 1, &rules, NULL, &rng, &res) ==
              REALMRUN_OK);
        CHECK(res.has_summon == 1);
        CHECK(res.summon_count == 1);
        CHECK(res.summon_min == 2);
        CHECK(res.summon_max == 5);
        CHECK(res.summon_rolled >= 2 && res.summon_rolled <= 5);
        CHECK(strcmp(res.summon_arm_stem, "UNT_GOAT") == 0);
        CHECK(res.summons[0].slot_index == 0);
        CHECK(res.summons[0].min == 2);
        CHECK(res.summons[0].max == 5);
        CHECK(res.summons[0].rolled == res.summon_rolled);
        CHECK(strcmp(res.summons[0].arm_stem, "UNT_GOAT") == 0);
    }

    /* Fixed summon count when param2 == 0 */
    slots[0].param1 = 3;
    slots[0].param2 = 0;
    make_synthetic_spl(raw, "CallFixed", "Summon 3.", 10, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    mana = 15;
    CHECK(realmrun_spell_cast(&spl, &mana, 1, &rules, NULL, &rng, &res) ==
          REALMRUN_OK);
    CHECK(res.summon_min == 3);
    CHECK(res.summon_max == 3);
    CHECK(res.summon_rolled == 3);

    /* fix5: multiple effect 22 summon slots must not overwrite each other */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    slots[0].param1      = 1;
    slots[0].param2      = 2;
    memcpy(slots[0].ref_code, "UNT_GOAT", 9);
    slots[1].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    slots[1].param1      = 3;
    slots[1].param2      = 3;
    memcpy(slots[1].ref_code, "UNT_WOLF", 9);
    slots[2].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    slots[2].param1      = 4;
    slots[2].param2      = 6;
    memcpy(slots[2].ref_code, "UNT_BEAR", 9);
    slots[3].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    slots[3].param1      = 2;
    slots[3].param2      = 0;
    memcpy(slots[3].ref_code, "UNT_HAWK", 9);
    make_synthetic_spl(raw, "QuadSummon", "Four summons.", 12, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 1, &rules, NULL, &rng, &res) ==
          REALMRUN_OK);
    CHECK(res.has_summon == 1);
    CHECK(res.summon_count == 4);
    CHECK(strcmp(res.summons[0].arm_stem, "UNT_GOAT") == 0);
    CHECK(res.summons[0].slot_index == 0);
    CHECK(res.summons[0].min == 1 && res.summons[0].max == 2);
    CHECK(res.summons[0].rolled >= 1 && res.summons[0].rolled <= 2);
    CHECK(strcmp(res.summons[1].arm_stem, "UNT_WOLF") == 0);
    CHECK(res.summons[1].slot_index == 1);
    CHECK(res.summons[1].min == 3 && res.summons[1].max == 3);
    CHECK(res.summons[1].rolled == 3);
    CHECK(strcmp(res.summons[2].arm_stem, "UNT_BEAR") == 0);
    CHECK(res.summons[2].slot_index == 2);
    CHECK(res.summons[2].min == 4 && res.summons[2].max == 6);
    CHECK(res.summons[2].rolled >= 4 && res.summons[2].rolled <= 6);
    CHECK(strcmp(res.summons[3].arm_stem, "UNT_HAWK") == 0);
    CHECK(res.summons[3].slot_index == 3);
    CHECK(res.summons[3].min == 2 && res.summons[3].max == 2);
    CHECK(res.summons[3].rolled == 2);
    CHECK(strcmp(res.slots[0].ref_code, "UNT_GOAT") == 0);
    CHECK(strcmp(res.slots[1].ref_code, "UNT_WOLF") == 0);
    CHECK(strcmp(res.slots[2].ref_code, "UNT_BEAR") == 0);
    CHECK(strcmp(res.slots[3].ref_code, "UNT_HAWK") == 0);

    /* fix5: has_banish / has_shatter / has_dispel distinguish param1 == 0 casts */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_BANISH_SUMMONS; /* 58 */
    slots[0].param1      = 0;
    slots[1].effect_code = REALMRUN_EFFECT_SHATTER_ITEM;   /* 59 */
    slots[1].param1      = 0;
    slots[2].effect_code = REALMRUN_EFFECT_DISPEL;         /* 60 */
    slots[2].param1      = 0;
    make_synthetic_spl(raw, "PurgeZero", "Zero-param instants.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    mana = 10;
    CHECK(realmrun_spell_cast(&spl, &mana, 1, &rules, NULL, NULL, &res) ==
          REALMRUN_OK);
    CHECK(res.has_banish == 1);
    CHECK(res.banish_range == 0);
    CHECK(res.has_shatter == 1);
    CHECK(res.shatter_range == 0);
    CHECK(res.has_dispel == 1);
    CHECK(res.dispel_range == 0);

    /* fix8: uint16 amplification in spell_cast clamps to UINT16_MAX */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_REVEAL_MAP; /* 29 */
    slots[0].param1      = 30000;
    slots[0].param2      = 40000;
    make_synthetic_spl(raw, "HugeReveal", "Overflow clamp test.", 5, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);
    mana = 10;
    CHECK(realmrun_spell_cast(&spl, &mana, 9, &rules, NULL, NULL, &res) ==
          REALMRUN_OK);
    CHECK(res.slots[0].multiplier == 3);
    CHECK(res.slots[0].amp_param1 == UINT16_MAX);
    CHECK(res.slots[0].amp_param2 == UINT16_MAX);
    CHECK(res.reveal_radius == UINT16_MAX);
    CHECK(res.reveal_ruins == UINT16_MAX);

    return 0;
}

/* 7. W3CP F-05 (`spell-weighing-bug`) AI valuation (§5.2, S-M5-W3CP-b Q4) */
static int test_w3cp_f05_ai_valuation(void)
{
    uint8_t raw1[REALMRUN_SPL_SIZE];
    uint8_t raw2[REALMRUN_SPL_SIZE];
    realmrun_effect_slot slots1[4];
    realmrun_effect_slot slots2[4];
    realmrun_spl spl_1slot;
    realmrun_spl spl_2slot;
    realmrun_codepatch cfg;

    /* spl_1slot: 1 active slot + 3 empty slots */
    memset(slots1, 0, sizeof(slots1));
    slots1[0].effect_code = REALMRUN_EFFECT_GROUP_MOVE;
    slots1[0].param1      = 2;
    make_synthetic_spl(raw1, "OneSlot", "1 active + 3 empty.", 6, slots1);
    CHECK(realmrun_spl_read(raw1, REALMRUN_SPL_SIZE, &spl_1slot) ==
          REALMRUN_OK);

    /* spl_2slot: 2 active slots (whose active weights sum to the same active
     * total as spl_1slot: 20+0 + 20+0 == 40 == 20 + 2*10) + 2 empty slots */
    memset(slots2, 0, sizeof(slots2));
    slots2[0].effect_code = REALMRUN_EFFECT_PERSONAL_FLIGHT;
    slots2[0].param1      = 0;
    slots2[1].effect_code = REALMRUN_EFFECT_GROUP_FLIGHT;
    slots2[1].param1      = 0;
    make_synthetic_spl(raw2, "TwoSlots", "2 active + 2 empty.", 6, slots2);
    CHECK(realmrun_spl_read(raw2, REALMRUN_SPL_SIZE, &spl_2slot) ==
          REALMRUN_OK);

    /* Full master/group toggle matrix for F-05:
     * NULL, (0,0), (1,0), (0,1) -> vanilla empty-slot weight;
     * (1,1) -> 0 empty-slot weight. */
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[1], NULL) ==
          REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT);

    memset(&cfg, 0, sizeof(cfg));
    cfg.master = 0;
    cfg.group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG] = 0;
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[1], &cfg) ==
          REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT);
    CHECK(realmrun_spell_ai_weight(&spl_1slot, &cfg) ==
          realmrun_spell_ai_weight(&spl_2slot, &cfg) +
          REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT);

    cfg.master = 1;
    cfg.group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG] = 0;
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[1], &cfg) ==
          REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT);

    cfg.master = 0;
    cfg.group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG] = 1;
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[1], &cfg) ==
          REALMRUN_SPELL_AI_EMPTY_VANILLA_WEIGHT);

    /* Enable W3CP F-05 (`spell-weighing-bug`): (1, 1) */
    cfg.master = 1;
    cfg.group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG] = 1;
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[1], &cfg) == 0);
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[2], &cfg) == 0);
    CHECK(realmrun_spell_ai_slot_weight(&spl_1slot.effects[3], &cfg) == 0);
    CHECK(realmrun_spell_ai_weight(&spl_1slot, &cfg) ==
          realmrun_spell_ai_slot_weight(&spl_1slot.effects[0], &cfg));
    CHECK(realmrun_spell_ai_weight(&spl_1slot, &cfg) ==
          realmrun_spell_ai_weight(&spl_2slot, &cfg));

    return 0;
}

/* 8. W3CP F-06 (`spells`) amplification, rescaling, & cast (fix3, fix8) */
static int test_w3cp_f06_amplification_and_rescaling(void)
{
    uint8_t raw[REALMRUN_SPL_SIZE];
    realmrun_effect_slot slots[4];
    realmrun_spl spl;
    realmrun_spell_cast_result res;
    realmrun_codepatch cfg;
    realmrun_effect_slot slot;
    int mana;
    int lvl;

    memset(&cfg, 0, sizeof(cfg));

    /* --- Master/group toggle matrix for F-06 at level 3 (vanilla=1, F-06=2) --- */
    CHECK(realmrun_spell_amp_multiplier(
              NULL, 3, REALMRUN_EFFECT_GROUP_MOVE) == 1);
    cfg.master = 0;
    cfg.group[REALMRUN_CODEPATCH_G_SPELLS] = 0;
    CHECK(realmrun_spell_amp_multiplier(
              &cfg, 3, REALMRUN_EFFECT_GROUP_MOVE) == 1);
    cfg.master = 1;
    cfg.group[REALMRUN_CODEPATCH_G_SPELLS] = 0;
    CHECK(realmrun_spell_amp_multiplier(
              &cfg, 3, REALMRUN_EFFECT_GROUP_MOVE) == 1);
    cfg.master = 0;
    cfg.group[REALMRUN_CODEPATCH_G_SPELLS] = 1;
    CHECK(realmrun_spell_amp_multiplier(
              &cfg, 3, REALMRUN_EFFECT_GROUP_MOVE) == 1);

    memset(&cfg, 0, sizeof(cfg));

    /* --- Vanilla (cfg == NULL or F-06 off): thresholds at levels 6 and 9 --- */
    for (lvl = 1; lvl <= 10; lvl++) {
        int expected = (lvl >= 9) ? 3 : ((lvl >= 6) ? 2 : 1);
        CHECK(realmrun_spell_amp_multiplier(
                  NULL, lvl, REALMRUN_EFFECT_GROUP_MOVE) == expected);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_GROUP_MOVE) == expected);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_PERSONAL_HITS) == expected);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_GROUP_HITS) == expected);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_SUMMON_ARMY) == expected);
        CHECK(realmrun_spell_amp_multiplier_0based(
                  &cfg, lvl - 1, REALMRUN_EFFECT_GROUP_MOVE) == expected);
        CHECK(realmrun_spell_amp_higher_threshold_only(&cfg, lvl) == expected);
    }

    /* --- Vanilla (cfg == NULL and F-06 off) rescale tests --- */
    /* Level-up 5 -> 6 (M: 1 -> 2), 6 -> 9 (M: 2 -> 3), 1 -> 9 (M: 1 -> 3) */
    CHECK(realmrun_spell_rescale_active_value(
              NULL, 4, 5, 6, REALMRUN_EFFECT_GROUP_MOVE) == 8);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 4, 5, 6, REALMRUN_EFFECT_GROUP_MOVE) == 8);
    CHECK(realmrun_spell_rescale_active_value(
              NULL, 8, 6, 9, REALMRUN_EFFECT_GROUP_MOVE) == 12);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 8, 6, 9, REALMRUN_EFFECT_GROUP_MOVE) == 12);
    CHECK(realmrun_spell_rescale_active_value(
              NULL, 4, 1, 9, REALMRUN_EFFECT_GROUP_MOVE) == 12);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 4, 1, 9, REALMRUN_EFFECT_GROUP_MOVE) == 12);
    /* Vanilla level-down 9 -> 6 (M: 3 -> 2), 6 -> 5 (M: 2 -> 1), 9 -> 1 (3 -> 1) */
    CHECK(realmrun_spell_rescale_active_value(
              NULL, 12, 9, 6, REALMRUN_EFFECT_GROUP_MOVE) == 8);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 12, 9, 6, REALMRUN_EFFECT_GROUP_MOVE) == 8);
    CHECK(realmrun_spell_rescale_active_value(
              NULL, 8, 6, 5, REALMRUN_EFFECT_GROUP_MOVE) == 4);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 8, 6, 5, REALMRUN_EFFECT_GROUP_MOVE) == 4);
    CHECK(realmrun_spell_rescale_active_value(
              NULL, 12, 9, 1, REALMRUN_EFFECT_GROUP_MOVE) == 4);

    /* --- W3CP F-06 enabled: thresholds at levels 3 (0-based 2) and 8 (7) --- */
    cfg.master = 1;
    cfg.group[REALMRUN_CODEPATCH_G_SPELLS] = 1;

    for (lvl = 1; lvl <= 10; lvl++) {
        int exp_general = (lvl >= 8) ? 3 : ((lvl >= 3) ? 2 : 1);
        int exp_hits    = (lvl >= 8) ? 2 : 1;

        /* General active effects (including 14 personal hits per fix3!) */
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_GROUP_MOVE) == exp_general);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_GROUP_FLIGHT) == exp_general);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_PERSONAL_HITS) == exp_general);
        CHECK(realmrun_spell_amp_multiplier_0based(
                  &cfg, lvl - 1, REALMRUN_EFFECT_GROUP_MOVE) == exp_general);

        /* fix3: Hits-increase set is 18 and 54 ONLY (amplify only at level 8) */
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_GROUP_HITS) == exp_hits);
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_LIFE_DRAIN) == exp_hits);

        /* Summon (22): M = 1 at all levels per W3CP-b Q3 [P], and higher-
         * threshold-only helper returns 1 (1..7) / 2 (8..10) per [R]/[B] */
        CHECK(realmrun_spell_amp_multiplier(
                  &cfg, lvl, REALMRUN_EFFECT_SUMMON_ARMY) == 1);
        CHECK(realmrun_spell_amp_higher_threshold_only(&cfg, lvl) == exp_hits);
    }

    /* --- Level-up & level-down rescaling: floor(old * M(new) / M(old)) --- */
    /* Single-level step 2 -> 3 (M: 1 -> 2): base 3 becomes 6 */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 3, 2, 3, REALMRUN_EFFECT_GROUP_MOVE) == 6);
    /* Single-level step 7 -> 8 (M: 2 -> 3): 6 * 3 / 2 = 9 */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 6, 7, 8, REALMRUN_EFFECT_GROUP_MOVE) == 9);
    /* Multi-level jump 1 -> 8 (M: 1 -> 3): 3 * 3 / 1 = 9 */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 3, 1, 8, REALMRUN_EFFECT_GROUP_MOVE) == 9);
    /* Non-threshold transition 3 -> 7 (M: 2 -> 2): unchanged */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 6, 3, 7, REALMRUN_EFFECT_GROUP_MOVE) == 6);
    /* Level-down transitions:
     * 8 -> 7 (M: 3 -> 2), 3 -> 2 (M: 2 -> 1), 2 -> 1 (M: 1 -> 1), 8 -> 2 (3 -> 1) */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 9, 8, 7, REALMRUN_EFFECT_GROUP_MOVE) == 6);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 6, 3, 2, REALMRUN_EFFECT_GROUP_MOVE) == 3);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 3, 2, 1, REALMRUN_EFFECT_GROUP_MOVE) == 3);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 9, 8, 2, REALMRUN_EFFECT_GROUP_MOVE) == 3);

    /* Non-exact floor division cases:
     * M: 2 -> 3 (7 -> 8): floor(5 * 3 / 2) = 7, floor(1 * 3 / 2) = 1
     * M: 3 -> 2 (8 -> 7): floor(5 * 2 / 3) = 3, floor(4 * 2 / 3) = 2, floor(1 * 2 / 3) = 0
     * M: 2 -> 1 (3 -> 2): floor(5 * 1 / 2) = 2, floor(1 * 1 / 2) = 0
     * M: 3 -> 1 (8 -> 2): floor(5 * 1 / 3) = 1, floor(8 * 1 / 3) = 2 */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 5, 7, 8, REALMRUN_EFFECT_GROUP_MOVE) == 7);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 1, 7, 8, REALMRUN_EFFECT_GROUP_MOVE) == 1);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 5, 8, 7, REALMRUN_EFFECT_GROUP_MOVE) == 3);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 4, 8, 7, REALMRUN_EFFECT_GROUP_MOVE) == 2);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 1, 8, 7, REALMRUN_EFFECT_GROUP_MOVE) == 0);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 5, 3, 2, REALMRUN_EFFECT_GROUP_MOVE) == 2);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 1, 3, 2, REALMRUN_EFFECT_GROUP_MOVE) == 0);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 5, 8, 2, REALMRUN_EFFECT_GROUP_MOVE) == 1);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 8, 8, 2, REALMRUN_EFFECT_GROUP_MOVE) == 2);

    /* Hits-increase (18) across 2 -> 3 (M: 1 -> 1), 7 -> 8 (M: 1 -> 2),
     * and level-down 8 -> 7 (M: 2 -> 1) */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 2, 2, 3, REALMRUN_EFFECT_GROUP_HITS) == 2);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 2, 7, 8, REALMRUN_EFFECT_GROUP_HITS) == 4);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 4, 8, 7, REALMRUN_EFFECT_GROUP_HITS) == 2);
    /* Personal hits (14) rescales at 2 -> 3 (M: 1 -> 2) per fix3 */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 2, 2, 3, REALMRUN_EFFECT_PERSONAL_HITS) == 4);

    /* Full slot rescaling rescales both param1 and param2 */
    memset(&slot, 0, sizeof(slot));
    slot.effect_code = REALMRUN_EFFECT_REVEAL_MAP;
    slot.param1      = 12;
    slot.param2      = 4;
    CHECK(realmrun_spell_rescale_active_slot(&cfg, &slot, 2, 3) == REALMRUN_OK);
    CHECK(slot.param1 == 24);
    CHECK(slot.param2 == 8);
    CHECK(realmrun_spell_rescale_active_slot(&cfg, &slot, 3, 8) == REALMRUN_OK);
    CHECK(slot.param1 == 36);
    CHECK(slot.param2 == 12);
    CHECK(realmrun_spell_rescale_active_slot(&cfg, &slot, 8, 3) == REALMRUN_OK);
    CHECK(slot.param1 == 24);
    CHECK(slot.param2 == 8);
    CHECK(realmrun_spell_rescale_active_slot(&cfg, &slot, 3, 2) == REALMRUN_OK);
    CHECK(slot.param1 == 12);
    CHECK(slot.param2 == 4);

    /* fix8: rescale clamps uint16 overflow to UINT16_MAX instead of wrapping */
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 40000, 1, 3, REALMRUN_EFFECT_GROUP_MOVE) == UINT16_MAX);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 30000, 1, 8, REALMRUN_EFFECT_GROUP_MOVE) == UINT16_MAX);
    CHECK(realmrun_spell_rescale_active_value(
              &cfg, 45000, 3, 8, REALMRUN_EFFECT_GROUP_MOVE) == UINT16_MAX);
    slot.effect_code = REALMRUN_EFFECT_REVEAL_MAP;
    slot.param1      = 40000;
    slot.param2      = 50000;
    CHECK(realmrun_spell_rescale_active_slot(&cfg, &slot, 1, 3) == REALMRUN_OK);
    CHECK(slot.param1 == UINT16_MAX);
    CHECK(slot.param2 == UINT16_MAX);

    /* --- Cast with F-06 on (verifying general, hits 18/54, personal hits 14, summon 22) --- */
    memset(slots, 0, sizeof(slots));
    slots[0].effect_code = REALMRUN_EFFECT_GROUP_MOVE;    /* 17: general 1/2/3 */
    slots[0].param1      = 3;
    slots[1].effect_code = REALMRUN_EFFECT_PERSONAL_HITS; /* 14: general 1/2/3 (fix3) */
    slots[1].param1      = 1;
    slots[2].effect_code = REALMRUN_EFFECT_GROUP_HITS;    /* 18: hits 1/1/2 (fix3) */
    slots[2].param1      = 2;
    slots[3].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;   /* 22: summon 1/1/1 */
    slots[3].param1      = 2;
    slots[3].param2      = 4;
    memcpy(slots[3].ref_code, "UNT_GOAT", 9);
    make_synthetic_spl(raw, "F06Cast", "Cast with F-06 on.", 6, slots);
    CHECK(realmrun_spl_read(raw, REALMRUN_SPL_SIZE, &spl) == REALMRUN_OK);

    /* At caster level 3 under F-06:
     * slot 0 (17) -> x2 (6), slot 1 (14) -> x2 (2), slot 2 (18) -> x1 (2),
     * slot 3 (22) -> x1 (min=2, max=4) */
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 3, NULL, &cfg, NULL, &res) ==
          REALMRUN_OK);
    CHECK(res.slots[0].multiplier == 2 && res.slots[0].amp_param1 == 6);
    CHECK(res.slots[1].multiplier == 2 && res.slots[1].amp_param1 == 2);
    CHECK(res.slots[2].multiplier == 1 && res.slots[2].amp_param1 == 2);
    CHECK(res.slots[3].multiplier == 1);
    CHECK(res.summons[0].min == 2 && res.summons[0].max == 4);

    /* At caster level 8 under F-06:
     * slot 0 (17) -> x3 (9), slot 1 (14) -> x3 (3), slot 2 (18) -> x2 (4),
     * slot 3 (22) -> x1 (min=2, max=4) */
    mana = 20;
    CHECK(realmrun_spell_cast(&spl, &mana, 8, NULL, &cfg, NULL, &res) ==
          REALMRUN_OK);
    CHECK(res.slots[0].multiplier == 3 && res.slots[0].amp_param1 == 9);
    CHECK(res.slots[1].multiplier == 3 && res.slots[1].amp_param1 == 3);
    CHECK(res.slots[2].multiplier == 2 && res.slots[2].amp_param1 == 4);
    CHECK(res.slots[3].multiplier == 1);
    CHECK(res.summons[0].min == 2 && res.summons[0].max == 4);

    return 0;
}

/* 9. T-M5-05 12-wire2: W3CP F-05 (`spell-weighing-bug`) & F-06 (`spells`)
 *    game-loop wiring (`ai.c`, `game.c`, `hero.c`) */
static void write_spl_file(const char *dir, const char *name,
                           const uint8_t *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static realmrun_scenario *open_spell_scn(char *dir_out, unsigned W, unsigned H)
{
    char tmpl[] = "/tmp/realmrun-spell-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) return NULL;
    strcpy(dir_out, dir);

    unsigned stride = 1;
    while (stride < W) stride <<= 1;
    uint16_t log2s = 0;
    while ((1u << log2s) < stride) log2s++;

    size_t mapfile = REALMRUN_MAP_HEADER + (size_t)stride * H * REALMRUN_MAP_CELL;
    uint8_t *mapbuf = calloc(1, mapfile);
    write_u16_le(mapbuf + 0, (uint16_t)W);
    write_u16_le(mapbuf + 2, (uint16_t)H);
    write_u16_le(mapbuf + 4, (uint16_t)stride);
    write_u16_le(mapbuf + 6, log2s);
    write_u16_le(mapbuf + 8, (uint16_t)(stride * H));
    write_u16_le(mapbuf + 10, REALMRUN_MAP_MINI_H);
    write_u16_le(mapbuf + 12, REALMRUN_MAP_MINI_W);
    write_spl_file(dir, "MAP.DAT", mapbuf, mapfile);
    free(mapbuf);

    size_t clen = 2 + 2 * REALMRUN_CITY_STRIDE;
    uint8_t *city = calloc(1, clen);
    write_u16_le(city + 0, 2);
    for (int i = 0; i < 2; i++) {
        uint8_t *r = city + 2 + (size_t)i * REALMRUN_CITY_STRIDE;
        memcpy(r, i == 0 ? "One" : "Two", 3);
        write_u16_le(r + REALMRUN_CITY_X, (uint16_t)(i == 0 ? 1 : (W - 2)));
        write_u16_le(r + REALMRUN_CITY_Y, (uint16_t)(i == 0 ? 1 : (H - 2)));
        r[REALMRUN_CITY_OFF_DEFENCE] = 100;
        r[REALMRUN_CITY_OFF_LEVEL]   = 2;
        r[REALMRUN_CITY_OFF_INCOME]  = 0;
        r[REALMRUN_CITY_OFF_OWNER]   = (uint8_t)(i + 1);
        memcpy(r + REALMRUN_CITY_OFF_PROD, "sct1", 4);
    }
    write_spl_file(dir, "CITY.DAT", city, clen);
    free(city);

    uint8_t sides[REALMRUN_SIDES_SIZE];
    memset(sides, 0, sizeof(sides));
    sides[1 * REALMRUN_SIDES_RECORD] = 1;
    sides[2 * REALMRUN_SIDES_RECORD] = 1;
    write_spl_file(dir, "SIDES.DAT", sides, sizeof(sides));

    realmrun_scenario *scn = NULL;
    if (realmrun_scenario_open(&scn, dir) != REALMRUN_OK) return NULL;
    return scn;
}

static void cleanup_spell_scn(realmrun_scenario *scn, const char *dir)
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

static int test_w3cp_f05_f06_game_loop_wiring(void)
{
    char dir[1024];
    realmrun_scenario *scn = open_spell_scn(dir, 16, 16);
    CHECK(scn != NULL);

    realmrun_codepatch on, moff, off_f05, off_f06;
    realmrun_codepatch_defaults(&on);
    moff = on;
    moff.master = 0;
    off_f05 = on;
    off_f05.group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG] = 0;
    off_f06 = on;
    off_f06.group[REALMRUN_CODEPATCH_G_SPELLS] = 0;

    /* ----------------------------------------------------------------
     * 1. F-05 (`spell-weighing-bug`) in `realmrun_ai_pick_spell`,
     *    `realmrun_ai_cast_best_spell`, and `realmrun_session_ai_turn`:
     *    - spells[0] ("OneSlot", stem "ONE_SLT", mana 6):
     *      1 active slot (GROUP_MOVE, param1=3 -> active weight 20 + 30 = 50)
     *      + 3 empty slots (vanilla +30 -> total 80; F-05 +0 -> total 50).
     *    - spells[1] ("ThreeFlight", stem "THR_FLT", mana 6):
     *      3 active slots (PERSONAL_FLIGHT 0, GROUP_FLIGHT 0, INVISIBILITY 0
     *      -> active weight 20 + 20 + 20 = 60) + 1 empty slot
     *      (vanilla +10 -> total 70; F-05 +0 -> total 60).
     *    Under vanilla (NULL, &moff, &off_f05), spells[0] (80) beats spells[1] (70)
     *    because its 3 empty slots contribute 30!
     *    Under F-05 ON (&on), empty slots weigh 0, so spells[1] (60) beats spells[0] (50)!
     * ---------------------------------------------------------------- */
    uint8_t raw0[REALMRUN_SPL_SIZE], raw1[REALMRUN_SPL_SIZE];
    realmrun_effect_slot s0[4], s1[4];
    memset(s0, 0, sizeof(s0));
    memset(s1, 0, sizeof(s1));
    s0[0].effect_code = REALMRUN_EFFECT_GROUP_MOVE;
    s0[0].param1      = 3;
    s1[0].effect_code = REALMRUN_EFFECT_PERSONAL_FLIGHT;
    s1[1].effect_code = REALMRUN_EFFECT_GROUP_FLIGHT;
    s1[2].effect_code = REALMRUN_EFFECT_INVISIBILITY;
    make_synthetic_spl(raw0, "OneSlot", "1 active + 3 empty.", 6, s0);
    make_synthetic_spl(raw1, "ThreeFlight", "3 active + 1 empty.", 6, s1);

    realmrun_spl book[2];
    CHECK(realmrun_spl_read(raw0, REALMRUN_SPL_SIZE, &book[0]) == REALMRUN_OK);
    CHECK(realmrun_spl_read(raw1, REALMRUN_SPL_SIZE, &book[1]) == REALMRUN_OK);
    const char *stems[2] = { "ONE_SLT", "THR_FLT" };

    const realmrun_codepatch *f05_cfgs[4] = { NULL, &moff, &off_f05, &on };
    for (int ci = 0; ci < 4; ci++) {
        const realmrun_codepatch *cp = f05_cfgs[ci];
        int w = 0;
        int picked = realmrun_ai_pick_spell(NULL, book, stems, 2, 6, cp, &w);
        if (ci < 3) {
            CHECK(picked == 0);
            CHECK(w == 80);
        } else {
            CHECK(picked == 1);
            CHECK(w == 60);
        }

        /* Now verify `realmrun_session_ai_turn` / `realmrun_ai_take_turn` casts
         * the F-05 winning spell on side 1's stack at (1, 1)!
         * - When spells[0] ("OneSlot", GROUP_MOVE +3) is cast in vanilla,
         *   the stack's move_points increase from 10 to 13 (or 16 if F-06 is on
         *   at level >= 3; here hero is level 1 so 1x = +3 -> 13) before moving.
         * - When spells[1] ("ThreeFlight", move bonus 0) is cast under F-05 ON,
         *   `realmrun_ai_cast_best_spell` picks index 1 (`THR_FLT`)! */
        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 1;
        gcfg.start_treasury = 500;
        gcfg.start_mana     = 6;
        gcfg.codepatch      = cp;
        gcfg.spells         = book;
        gcfg.spell_stems    = stems;
        gcfg.spell_count    = 2;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);

        int cast_idx = -1;
        realmrun_spell_cast_result cres;
        CHECK(realmrun_ai_cast_best_spell(
                  &sess.game, 1, 1, 1, 1, &cast_idx, &cres) == REALMRUN_OK);
        CHECK(sess.game.sides[1].mana == 0);
        if (ci < 3) {
            CHECK(cast_idx == 0);
            CHECK(cres.slots[0].effect_code == REALMRUN_EFFECT_GROUP_MOVE);
        } else {
            CHECK(cast_idx == 1);
            CHECK(cres.slots[0].effect_code == REALMRUN_EFFECT_PERSONAL_FLIGHT);
        }
        realmrun_session_free(&sess);
    }

    /* ----------------------------------------------------------------
     * 2. F-06 (`spells`) overland casting (`realmrun_game_cast_spell`):
     *    (a) At caster level 3 (lower W3CP threshold):
     *        Spell with REVEAL_MAP (29, param1=2) + GROUP_MOVE (17, param1=3):
     *        - Vanilla (NULL, &moff, &off_f06): M(3) = 1 -> reveal_radius = 2,
     *          stack move_points +3 (10 -> 13).
     *        - F-06 ON (&on): M(3) = 2 -> reveal_radius = 4,
     *          stack move_points +6 (10 -> 16), fog visible at (8+4, 8) = (12, 8)!
     *    (b) Summon spell (`REALMRUN_EFFECT_SUMMON_ARMY` 22, param1=2, param2=2,
     *        ref="sct1") at caster level 6 and level 9:
     *        - Vanilla (NULL, &moff, &off_f06): M(6) = 2 -> spawns 4 units;
     *          M(9) = 3 -> spawns 6 units!
     *        - F-06 ON (&on): M = 1 at all levels -> spawns 2 units at level 6
     *          and 2 units at level 9!
     * ---------------------------------------------------------------- */
    uint8_t raw_rev[REALMRUN_SPL_SIZE], raw_sum[REALMRUN_SPL_SIZE];
    realmrun_effect_slot s_rev[4], s_sum[4];
    memset(s_rev, 0, sizeof(s_rev));
    memset(s_sum, 0, sizeof(s_sum));
    s_rev[0].effect_code = REALMRUN_EFFECT_REVEAL_MAP;
    s_rev[0].param1      = 2;
    s_rev[1].effect_code = REALMRUN_EFFECT_GROUP_MOVE;
    s_rev[1].param1      = 3;
    make_synthetic_spl(raw_rev, "ScoutMarch", "Reveal + move.", 5, s_rev);

    s_sum[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    s_sum[0].param1      = 2;
    s_sum[0].param2      = 2;
    memcpy(s_sum[0].ref_code, "sct1", 5);
    make_synthetic_spl(raw_sum, "SummonSct", "Summon 2 scouts.", 5, s_sum);

    realmrun_spl spl_rev, spl_sum;
    CHECK(realmrun_spl_read(raw_rev, REALMRUN_SPL_SIZE, &spl_rev) == REALMRUN_OK);
    CHECK(realmrun_spl_read(raw_sum, REALMRUN_SPL_SIZE, &spl_sum) == REALMRUN_OK);

    const realmrun_codepatch *f06_cfgs[4] = { NULL, &moff, &off_f06, &on };
    for (int ci = 0; ci < 4; ci++) {
        const realmrun_codepatch *cp = f06_cfgs[ci];
        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 123;
        gcfg.start_treasury = 500;
        gcfg.start_mana     = 50;
        gcfg.codepatch      = cp;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        /* Place a 1-unit stack for side 1 at (8, 8) with move_points = 10. */
        realmrun_unit u0 = { 10, 10, 0, 0, 0, 0, 0, 0 };
        int st_idx = realmrun_stack_spawn(&g->stacks, 1, 8, 8, 0);
        CHECK(st_idx >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, st_idx), u0) ==
              REALMRUN_OK);

        /* Cast `spl_rev` at caster level 3 on (8, 8). */
        realmrun_spell_cast_result res_rev;
        CHECK(realmrun_game_cast_spell(g, 1, 3, &spl_rev, 8, 8, &res_rev) ==
              REALMRUN_OK);
        if (ci < 3) {
            CHECK(res_rev.reveal_radius == 2);
            CHECK(realmrun_fog_visible(&g->fog, 1, 10, 8) == 1);
            CHECK(realmrun_fog_visible(&g->fog, 1, 12, 8) == 0);
            CHECK(realmrun_stack_at_const(&g->stacks, st_idx)->units[0].move_points == 13);
        } else {
            CHECK(res_rev.reveal_radius == 4);
            CHECK(realmrun_fog_visible(&g->fog, 1, 10, 8) == 1);
            CHECK(realmrun_fog_visible(&g->fog, 1, 12, 8) == 1);
            CHECK(realmrun_stack_at_const(&g->stacks, st_idx)->units[0].move_points == 16);
        }

        /* Cast `spl_sum` at caster level 6 on (4, 4) and level 9 on (5, 5). */
        realmrun_spell_cast_result res_sum6, res_sum9;
        CHECK(realmrun_game_cast_spell(g, 1, 6, &spl_sum, 4, 4, &res_sum6) ==
              REALMRUN_OK);
        CHECK(realmrun_game_cast_spell(g, 1, 9, &spl_sum, 5, 5, &res_sum9) ==
              REALMRUN_OK);

        int count_4_4 = 0, count_5_5 = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
            if (!st || st->side != 1) continue;
            if (st->x == 4 && st->y == 4) count_4_4 += st->count;
            if (st->x == 5 && st->y == 5) count_5_5 += st->count;
        }
        if (ci < 3) {
            /* Vanilla: summons amplify 2x at level 6 (4 units) and 3x at level 9 (6 units) */
            CHECK(res_sum6.summon_rolled == 4 && count_4_4 == 4);
            CHECK(res_sum9.summon_rolled == 6 && count_5_5 == 6);
        } else {
            /* F-06 ON: summons stay 1x at all levels (2 units at lvl 6 and lvl 9) */
            CHECK(res_sum6.summon_rolled == 2 && count_4_4 == 2);
            CHECK(res_sum9.summon_rolled == 2 && count_5_5 == 2);
        }

        realmrun_session_free(&sess);
    }

    /* ----------------------------------------------------------------
     * 2b. Instant spell-effect consumption (P0-WIRE-SPELLS): Teleport 35,
     *     Create Item 36, Banish 58, Shatter 59, Dispel 60 and Bless 25 get
     *     real gameplay effects in `realmrun_game_cast_spell`:
     *     - Teleport relocates the caster hero's stack to the target tile
     *       and refills its move points (3/10 -> at (4,4) with 10/10);
     *     - Create Item equips a uniform random .ITM catalog record into
     *       the caster hero's satchel (two casts -> two items);
     *     - Banish frees summoned foreign stacks within 8 tiles (summoned
     *       via the effect-22 path in 2b), leaves a 9-tile-distant summon
     *       and non-summoned enemy stacks alone;
     *     - Shatter drops the carried item of an enemy hero in range;
     *     - Dispel clamps foreign move buffs (20/10) back to move_max and
     *       never touches the casting side's own stacks;
     *     - Bless (P2-BLESS-SPELL) sets the temple's per-unit army-blessing
     *       flag on the side's stack at the target tile: +1 combat strength
     *       per blessed unit (REALMRUN_GAME_BLESS_STRENGTH), idempotent
     *       re-cast, RRGS v6 round-trip persistence.
     * ---------------------------------------------------------------- */
    uint8_t raw_fx[7][REALMRUN_SPL_SIZE];
    realmrun_effect_slot s_fx[4];
    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_TELEPORT;
    make_synthetic_spl(raw_fx[0], "BlinkArmy", "Teleport stack.", 5, s_fx);

    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_CREATE_ITEM;
    make_synthetic_spl(raw_fx[1], "ForgeRing", "Create item.", 5, s_fx);

    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_CREATE_ITEM;
    make_synthetic_spl(raw_fx[2], "ForgeAny", "Create any item.", 5, s_fx);

    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_BANISH_SUMMONS;
    s_fx[0].param1      = 8;
    make_synthetic_spl(raw_fx[3], "Banish", "Banish summons.", 5, s_fx);

    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_SHATTER_ITEM;
    s_fx[0].param1      = 8;
    make_synthetic_spl(raw_fx[4], "Shatter", "Shatter item.", 5, s_fx);

    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_DISPEL;
    s_fx[0].param1      = 8;
    make_synthetic_spl(raw_fx[5], "Dispel", "Dispel buffs.", 5, s_fx);

    memset(s_fx, 0, sizeof(s_fx));
    s_fx[0].effect_code = REALMRUN_EFFECT_BLESS;
    make_synthetic_spl(raw_fx[6], "Bless", "Bless army.", 5, s_fx);

    realmrun_spl spl_fx[7];
    for (int i = 0; i < 7; i++)
        CHECK(realmrun_spl_read(raw_fx[i], REALMRUN_SPL_SIZE,
                                &spl_fx[i]) == REALMRUN_OK);

    /* Synthetic 2-record .ITM catalog: "rngmgt" (1 effect) + "crow01". */
    realmrun_itm itms[2];
    uint8_t itm_a[REALMRUN_ITM_SIZE_MIN], itm_b[REALMRUN_ITM_SIZE_MIN];
    memset(itm_a, 0, sizeof(itm_a));
    write_padded_str(itm_a + 0x00, REALMRUN_ITM_NAME, "RingOfMight");
    write_padded_str(itm_a + 0xa0, REALMRUN_ITM_ID, "rngmgt");
    write_effect_slot(itm_a + REALMRUN_ITM_EFFECTS_OFF,
                      REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "");
    CHECK(realmrun_itm_read(itm_a, sizeof(itm_a), &itms[0]) == REALMRUN_OK);
    memset(itm_b, 0, sizeof(itm_b));
    write_padded_str(itm_b + 0x00, REALMRUN_ITM_NAME, "FoeCrown");
    write_padded_str(itm_b + 0xa0, REALMRUN_ITM_ID, "crow01");
    CHECK(realmrun_itm_read(itm_b, sizeof(itm_b), &itms[1]) == REALMRUN_OK);

    realmrun_hero heroes[2];
    realmrun_hero_init(&heroes[0], "Caster");
    realmrun_hero_init(&heroes[1], "FoeHero");
    int fx_hsides[2] = { 1, 2 };

    realmrun_game_config gcfg_fx;
    memset(&gcfg_fx, 0, sizeof(gcfg_fx));
    gcfg_fx.seed           = 7;
    gcfg_fx.start_treasury = 100;
    gcfg_fx.start_mana     = 100;
    gcfg_fx.heroes         = heroes;
    gcfg_fx.hero_count     = 2;
    gcfg_fx.hero_sides     = fx_hsides;
    gcfg_fx.itm_records    = itms;
    gcfg_fx.itm_count      = 2;

    realmrun_session sess_fx;
    memset(&sess_fx, 0, sizeof(sess_fx));
    CHECK(realmrun_session_init(&sess_fx, scn, &gcfg_fx) == REALMRUN_OK);
    realmrun_game *g = &sess_fx.game;

    /* Caster hero 0 stack at (8,8), partially moved (3 of 10). */
    realmrun_unit cu = { 3, 10, REALMRUN_GAME_HERO_KIND_BASE + 0, 0, 0, 0, 0, 0 };
    int caster_idx = realmrun_stack_spawn(&g->stacks, 1, 8, 8, 0);
    CHECK(caster_idx >= 0);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, caster_idx),
                                  cu) == REALMRUN_OK);

    /* Enemy hero 1 stack at (6,6), carrying the "crow01" crown. */
    realmrun_item crown;
    CHECK(realmrun_item_from_itm(&itms[1], &crown) == REALMRUN_OK);
    CHECK(realmrun_item_equip(&g->heroes[1].items, &crown, NULL) ==
          REALMRUN_OK);
    realmrun_unit fu = { 10, 10, REALMRUN_GAME_HERO_KIND_BASE + 1, 0, 0, 0, 0, 0 };
    int foe_idx = realmrun_stack_spawn(&g->stacks, 2, 6, 6, 0);
    CHECK(foe_idx >= 0);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, foe_idx),
                                  fu) == REALMRUN_OK);

    /* Enemy move-buffed stack at (7,7): 20 move points of 10 allowed. */
    realmrun_unit bu = {.move_points = 20, .move_max = 10};
    int buff_idx = realmrun_stack_spawn(&g->stacks, 2, 7, 7, 0);
    CHECK(buff_idx >= 0);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, buff_idx),
                                  bu) == REALMRUN_OK);

    realmrun_spell_cast_result res_fx;

    int mana_before = g->sides[1].mana;
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[0], 8, 8, &res_fx) ==
          REALMRUN_E_INVALID);
    CHECK(g->sides[1].mana == mana_before);
    CHECK(realmrun_stack_at_const(&g->stacks, caster_idx)->units[0].move_points == 3);

    /* Teleport: caster stack moves (8,8) -> (4,4), move refilled to 10. */
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[0], 4, 4, &res_fx) ==
          REALMRUN_OK);
    CHECK(res_fx.has_teleport == 1);
    {
        const realmrun_stack *ts =
            realmrun_stack_at_const(&g->stacks, caster_idx);
        CHECK(ts != NULL && ts->x == 4 && ts->y == 4);
        CHECK(ts->units[0].move_points == 10);
    }

    /* Create item: a uniform catalog roll lands in the caster satchel
     * (slots carry no ref per the originals - SPL UNEXPECTED_REF). */
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[1], 4, 4, &res_fx) ==
          REALMRUN_OK);
    CHECK(res_fx.has_create_item == 1);
    CHECK(g->heroes[0].items.count == 1);
    CHECK(strcmp(g->heroes[0].items.slots[0].name, "RingOfMight") == 0 ||
          strcmp(g->heroes[0].items.slots[0].name, "FoeCrown") == 0);

    /* Create item again: second roll equips a second item. */
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[2], 4, 4, &res_fx) ==
          REALMRUN_OK);
    CHECK(g->heroes[0].items.count == 2);

    /* Side 2 summons at (5,5) (in banish range) and (14,14) (9 tiles out). */
    g->current = 2;
    CHECK(realmrun_game_cast_spell(g, 2, 1, &spl_sum, 5, 5, NULL) ==
          REALMRUN_OK);
    CHECK(realmrun_game_cast_spell(g, 2, 1, &spl_sum, 14, 14, NULL) ==
          REALMRUN_OK);
    int summ_near = -1, summ_far = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (!st || st->side != 2 || !st->summoned) continue;
        if (st->x == 5 && st->y == 5) summ_near = i;
        if (st->x == 14 && st->y == 14) summ_far = i;
    }
    CHECK(summ_near >= 0 && summ_far >= 0);

    /* Banish: near summon freed; far summon, foe stack and buffed stack
     * (all foreign, in range but not summoned / out of range) survive. */
    g->current = 1;
    realmrun_fog_reveal(&g->fog, 1, 5, 5, 0);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[3], 5, 5, &res_fx) ==
          REALMRUN_OK);
    CHECK(res_fx.has_banish == 1 && res_fx.banish_range == 8);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_near) == NULL);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_far) != NULL);
    CHECK(realmrun_stack_at_const(&g->stacks, foe_idx) != NULL);

    /* Splitting a summoned stack preserves the provenance: both halves
     * stay banishable (second banish at (14,14) frees them together). */
    int far_split = realmrun_stack_split(&g->stacks, summ_far, 1);
    CHECK(far_split >= 0);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_far)->summoned == 1);
    CHECK(realmrun_stack_at_const(&g->stacks, far_split)->summoned == 1);
    realmrun_fog_reveal(&g->fog, 1, 14, 14, 0);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[3], 14, 14, &res_fx) ==
          REALMRUN_OK);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_far) == NULL);
    CHECK(realmrun_stack_at_const(&g->stacks, far_split) == NULL);

    /* Provenance (review follow-up): a regular unit joining a summoned
     * stack through ANY plain realmrun_stack_add_unit path (city
     * production, hero hire, ruin allies) clears the mark centrally -
     * the mixed stack is no longer banishable. */
    g->current = 2;
    CHECK(realmrun_game_cast_spell(g, 2, 1, &spl_sum, 9, 9, NULL) ==
          REALMRUN_OK);
    int summ_mix = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (st && st->side == 2 && st->x == 9 && st->y == 9) summ_mix = i;
    }
    CHECK(summ_mix >= 0);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_mix)->summoned == 1);
    realmrun_unit reg = { 10, 10, 0, 0, 0, 0, 0, 0 };
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, summ_mix),
                                  reg) == REALMRUN_OK);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_mix)->summoned == 0);
    g->current = 1;
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[3], 9, 9, &res_fx) ==
          REALMRUN_OK);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_mix) != NULL);

    /* Merge: summoned + regular stack -> mixed provenance, not
     * banishable either. */
    g->current = 2;
    CHECK(realmrun_game_cast_spell(g, 2, 1, &spl_sum, 10, 10, NULL) ==
          REALMRUN_OK);
    int summ_mrg = -1;
    for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
        const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
        if (st && st->side == 2 && st->x == 10 && st->y == 10) summ_mrg = i;
    }
    CHECK(summ_mrg >= 0);
    int reg_idx = realmrun_stack_spawn(&g->stacks, 2, 10, 10, 0);
    CHECK(reg_idx >= 0);
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, reg_idx),
                                  reg) == REALMRUN_OK);
    CHECK(realmrun_stack_merge(&g->stacks, summ_mrg, reg_idx) ==
          REALMRUN_OK);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_mrg)->summoned == 0);
    g->current = 1;
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[3], 10, 10, &res_fx) ==
          REALMRUN_OK);
    CHECK(realmrun_stack_at_const(&g->stacks, summ_mrg) != NULL);

    /* Shatter: the enemy hero's carried crown is destroyed. */
    realmrun_fog_reveal(&g->fog, 1, 6, 6, 0);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[4], 6, 6, &res_fx) ==
          REALMRUN_OK);
    CHECK(res_fx.has_shatter == 1 && res_fx.shatter_range == 8);
    CHECK(g->heroes[1].items.count == 0);

    /* Shatter finds items behind drop-holes: equip two crowns, drop slot
     * 0 (hole), the second cast must still destroy the slot-1 item. */
    CHECK(realmrun_item_equip(&g->heroes[1].items, &crown, NULL) ==
          REALMRUN_OK);
    CHECK(realmrun_item_equip(&g->heroes[1].items, &crown, NULL) ==
          REALMRUN_OK);
    CHECK(realmrun_item_drop(&g->heroes[1].items, 0, NULL) == REALMRUN_OK);
    CHECK(g->heroes[1].items.count == 1);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[4], 6, 6, &res_fx) ==
          REALMRUN_OK);
    CHECK(g->heroes[1].items.count == 0);

    /* Dispel: foreign buff clamped 20 -> 10; the caster side's own stack
     * (buffed to 12 of 10 at (4,4), 3 tiles from the target) keeps it. */
    realmrun_stack_at(&g->stacks, caster_idx)->units[0].move_points = 12;
    realmrun_fog_reveal(&g->fog, 1, 7, 7, 0);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[5], 7, 7, &res_fx) ==
          REALMRUN_OK);
    CHECK(res_fx.has_dispel == 1 && res_fx.dispel_range == 8);
    CHECK(realmrun_stack_at_const(&g->stacks, buff_idx)->units[0]
              .move_points == 10);
    CHECK(realmrun_stack_at_const(&g->stacks, caster_idx)->units[0]
              .move_points == 12);

    /* Bless (P2-BLESS-SPELL): effect 25 sets the same per-unit army-blessing
     * flag a temple visit sets - every unit of the side's stack on the
     * target tile is blessed, foreign stacks stay untouched, a re-bless is
     * an idempotent refresh, and the flag resolves as
     * +REALMRUN_GAME_BLESS_STRENGTH combat strength. */
    realmrun_unit army = { 10, 10, 0, 0, 0, 0, 0, 0 };
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, caster_idx),
                                  army) == REALMRUN_OK);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[6], 4, 4, &res_fx) ==
          REALMRUN_OK);
    CHECK(res_fx.group_count >= 1);
    {
        const realmrun_stack *bs =
            realmrun_stack_at_const(&g->stacks, caster_idx);
        CHECK(bs != NULL && bs->count == 2);
        CHECK(bs->units[0].blessed == 1 && bs->units[1].blessed == 1);
    }
    CHECK(realmrun_stack_at_const(&g->stacks, foe_idx)->units[0].blessed == 0);
    CHECK(realmrun_stack_at_const(&g->stacks, buff_idx)->units[0].blessed == 0);

    /* Combat resolution: the blessed regular unit fights with +1 strength
     * over its plain twin (Bless FinalBonusLimit band, rules-clamped). */
    {
        realmrun_combat_unit cb_plain, cb_bless;
        realmrun_unit plain = army; /* unblessed twin, blessed stays 0 */
        realmrun_game_combat_unit_for_unit(g, &plain, &cb_plain);
        realmrun_game_combat_unit_for_unit(
            g, &realmrun_stack_at_const(&g->stacks, caster_idx)->units[1],
            &cb_bless);
        CHECK(cb_bless.strength ==
              cb_plain.strength + REALMRUN_GAME_BLESS_STRENGTH);
    }

    /* Re-bless: idempotent, flags stay set. */
    CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_fx[6], 4, 4, &res_fx) ==
          REALMRUN_OK);
    CHECK(realmrun_stack_at_const(&g->stacks, caster_idx)->units[0].blessed ==
          1);

    /* RRGS v6 round-trip: the spell-set blessing persists per unit. */
    {
        size_t bsz = realmrun_game_save_size(g);
        uint8_t *blob = malloc(bsz);
        size_t blen = 0;
        CHECK(realmrun_game_save(g, blob, bsz, &blen) == REALMRUN_OK);
        realmrun_game *g2 = calloc(1, sizeof(*g2));
        CHECK(g2 != NULL);
        CHECK(realmrun_game_load(g2, blob, blen, realmrun_scenario_map(scn),
                                 &gcfg_fx) == REALMRUN_OK);
        int bidx = -1;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *st = realmrun_stack_at_const(&g2->stacks, i);
            if (st && st->side == 1 && st->x == 4 && st->y == 4) bidx = i;
        }
        CHECK(bidx >= 0);
        CHECK(realmrun_stack_at_const(&g2->stacks, bidx)->count == 2);
        CHECK(realmrun_stack_at_const(&g2->stacks, bidx)->units[0].blessed ==
              1);
        CHECK(realmrun_stack_at_const(&g2->stacks, bidx)->units[1].blessed ==
              1);
        realmrun_game_free(g2);
        free(g2);
        free(blob);
    }

    realmrun_session_free(&sess_fx);

    /* ----------------------------------------------------------------
     * 3. F-06 (`spells`) hero active effects in `realmrun_game_begin_turn`,
     *    `realmrun_game_combat_unit_for_kind`, `realmrun_game_hero_active_effects`,
     *    and `realmrun_game_rescale_active_effects`:
     *    Build a .HER class with 4 passive skills (all cost 1 AP, starting_ap = 4):
     *      slot 0: INCOME        (11), param1 = 20
     *      slot 1: PERSONAL_STR  ( 8), param1 = 2
     *      slot 2: PERSONAL_HITS (14), param1 = 1
     *      slot 3: GROUP_HITS    (18), param1 = 1
     *    Thresholds: lvl 2 at 100 XP, lvl 3 at 200 XP, ..., lvl 8 at 700 XP.
     * ---------------------------------------------------------------- */
    uint8_t her_buf[REALMRUN_HER_SIZE];
    memset(her_buf, 0, sizeof(her_buf));
    memcpy(her_buf + 0x00, "Paladin", 7);
    her_buf[REALMRUN_HER_OFF_BASE_HITS] = 2;
    write_u16_le(her_buf + REALMRUN_HER_STARTING_AP_OFF, 4);
    for (int i = 0; i < 8; i++) {
        write_u16_le(her_buf + REALMRUN_HER_XP_THRESH_OFF + (size_t)i * 2,
                     (uint16_t)((i + 1) * 100));
        write_u16_le(her_buf + REALMRUN_HER_AP_GRANTS_OFF + (size_t)i * 2, 1);
    }
    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 0 * 16,
                      REALMRUN_EFFECT_INCOME, 20, 0, "");
    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 1 * 16,
                      REALMRUN_EFFECT_PERSONAL_STR, 2, 0, "");
    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 2 * 16,
                      REALMRUN_EFFECT_PERSONAL_HITS, 1, 0, "");
    write_effect_slot(her_buf + REALMRUN_HER_SKILLS_OFF + 3 * 16,
                      REALMRUN_EFFECT_GROUP_HITS, 1, 0, "");
    for (int i = 0; i < 4; i++) {
        write_u16_le(her_buf + REALMRUN_HER_AP_COSTS_OFF + (size_t)i * 2, 1);
    }

    realmrun_her her_pal;
    CHECK(realmrun_her_read(her_buf, sizeof(her_buf), &her_pal) == REALMRUN_OK);

    for (int ci = 0; ci < 4; ci++) {
        const realmrun_codepatch *cp = f06_cfgs[ci];
        realmrun_hero hero;
        CHECK(realmrun_hero_from_her(&her_pal, &hero) == REALMRUN_OK);
        for (int t = 1; t <= 4; t++)
            CHECK(realmrun_hero_learn_skill(&hero, t) == REALMRUN_OK);

        /* Advance hero to level 3 (200 XP). */
        CHECK(realmrun_hero_gain_xp(&hero, 200) == 2);
        CHECK(hero.level == 3);
        int hsides[1] = { 1 };

        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed           = 1;
        gcfg.start_treasury = 100;
        gcfg.codepatch      = cp;
        gcfg.her_records    = &her_pal;
        gcfg.her_count      = 1;
        gcfg.heroes         = &hero;
        gcfg.hero_count     = 1;
        gcfg.hero_sides     = hsides;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        /* Verify `realmrun_game_hero_active_effects` & `realmrun_game_begin_turn`
         * at level 3:
         * - Vanilla (ci < 3): M(3) = 1 -> income +20 (treasury 100 -> 120),
         *   personal_str +2 (1 -> 3), personal_hits +1 (2 -> 3).
         * - F-06 ON (ci == 3): M_general(3) = 2, M_hits(3) = 1 ->
         *   income +40 (treasury 100 -> 140), personal_str +4 (1 -> 5),
         *   personal_hits +1 (base 3 under F-11 + 1 = 4)! */
        realmrun_effect_slot act[4];
        CHECK(realmrun_game_hero_active_effects(g, 0, act, 4) == 4);
        realmrun_game_begin_turn(g);
        realmrun_combat_unit cu;
        realmrun_game_combat_unit_for_kind(
            g, (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + 0), &cu);
        int base_h = realmrun_her_base_hits(&her_pal, cp);
        if (ci < 3) {
            CHECK(act[0].param1 == 20 && act[1].param1 == 2);
            CHECK(act[2].param1 == 1  && act[3].param1 == 1);
            CHECK(g->sides[1].treasury == 120);
            CHECK(cu.strength == 1 + 2);
            CHECK(cu.hits == base_h + 1);
        } else {
            CHECK(act[0].param1 == 40 && act[1].param1 == 4);
            CHECK(act[2].param1 == 1  && act[3].param1 == 1);
            CHECK(g->sides[1].treasury == 140);
            CHECK(cu.strength == 1 + 4);
            CHECK(cu.hits == base_h + 1); /* 1x personal_hits at lvl 3 */
        }

        /* Advance `hero` to level 8 (700 XP total, +500 XP) and verify `.HER`
         * active effects via `realmrun_game_hero_active_effects`:
         * - Vanilla at level 8: M(8) = 2 -> income 40, str 4, hits 2.
         * - F-06 ON at level 8: M_general(8) = 3 -> income 60, str 6;
         *   `.HER` row 14 (`PERSONAL_HITS`) & `GROUP_HITS` use single threshold
         *   8 -> personal_hits 2, group_hits 2! */
        CHECK(realmrun_hero_gain_xp(&hero, 500) == 5);
        CHECK(hero.level == 8);
        CHECK(realmrun_game_hero_active_effects(g, 0, act, 4) == 4);
        realmrun_game_combat_unit_for_kind(
            g, (uint8_t)(REALMRUN_GAME_HERO_KIND_BASE + 0), &cu);
        if (ci < 3) {
            CHECK(act[0].param1 == 40 && act[1].param1 == 4);
            CHECK(act[2].param1 == 2  && act[3].param1 == 2);
            CHECK(cu.strength == 1 + 4);
            CHECK(cu.hits == realmrun_spell_clamp_unit_hits(cp, base_h + 2));
        } else {
            CHECK(act[0].param1 == 60 && act[1].param1 == 6);
            CHECK(act[2].param1 == 2  && act[3].param1 == 2);
            CHECK(cu.strength == 1 + 6);
            CHECK(cu.hits == realmrun_spell_clamp_unit_hits(cp, base_h + 2));
        }

        /* Fix 2: `realmrun_game_rescale_active_effects` rescales spell-origin
         * active effects using the `.SPL` helper `M` (only `18`/`54` skip the
         * lower threshold `3`) consistently with `realmrun_spell_cast`:
         * Cast a `.SPL` with PERSONAL_HITS (`14`, param1=1) and GROUP_HITS
         * (`18`, param1=1) at L3, rescale L3 -> L8, verify it matches casting
         * at L8, and rescale L8 -> L3 round-tripping back to L3! */
        uint8_t raw_hits[REALMRUN_SPL_SIZE];
        realmrun_effect_slot s_hits[4];
        memset(s_hits, 0, sizeof(s_hits));
        s_hits[0].effect_code = REALMRUN_EFFECT_PERSONAL_HITS;
        s_hits[0].param1      = 1;
        s_hits[1].effect_code = REALMRUN_EFFECT_GROUP_HITS;
        s_hits[1].param1      = 1;
        make_synthetic_spl(raw_hits, "Vitality", "Hits buff.", 2, s_hits);
        realmrun_spl spl_hits;
        CHECK(realmrun_spl_read(raw_hits, sizeof(raw_hits), &spl_hits) ==
              REALMRUN_OK);

        int mana_pool = 100;
        realmrun_spell_cast_result cast_l3, cast_l8;
        CHECK(realmrun_spell_cast(&spl_hits, &mana_pool, 3, NULL, cp, NULL,
                                  &cast_l3) == REALMRUN_OK);
        CHECK(realmrun_spell_cast(&spl_hits, &mana_pool, 8, NULL, cp, NULL,
                                  &cast_l8) == REALMRUN_OK);

        realmrun_effect_slot spell_act[2];
        memset(spell_act, 0, sizeof(spell_act));
        spell_act[0].effect_code = REALMRUN_EFFECT_PERSONAL_HITS;
        spell_act[0].param1      = cast_l3.slots[0].amp_param1;
        spell_act[1].effect_code = REALMRUN_EFFECT_GROUP_HITS;
        spell_act[1].param1      = cast_l3.slots[1].amp_param1;

        if (ci < 3) {
            /* Vanilla: L3 -> 1, L8 -> 2 for both 14 and 18 */
            CHECK(spell_act[0].param1 == 1 && spell_act[1].param1 == 1);
        } else {
            /* F-06 ON (.SPL M): L3 -> 2 for 14 (general), 1 for 18 (8-only) */
            CHECK(spell_act[0].param1 == 2 && spell_act[1].param1 == 1);
        }

        CHECK(realmrun_game_rescale_active_effects(g, spell_act, 2, 3, 8) ==
              REALMRUN_OK);
        CHECK(spell_act[0].param1 == cast_l8.slots[0].amp_param1);
        CHECK(spell_act[1].param1 == cast_l8.slots[1].amp_param1);
        if (ci < 3) {
            CHECK(spell_act[0].param1 == 2 && spell_act[1].param1 == 2);
        } else {
            CHECK(spell_act[0].param1 == 3 && spell_act[1].param1 == 2);
        }

        /* Round-trip L8 -> L3 restores exact L3 cast values for effect 14 & 18 */
        CHECK(realmrun_game_rescale_active_effects(g, spell_act, 2, 8, 3) ==
              REALMRUN_OK);
        CHECK(spell_act[0].param1 == cast_l3.slots[0].amp_param1);
        CHECK(spell_act[1].param1 == cast_l3.slots[1].amp_param1);

        realmrun_session_free(&sess);
    }

    /* ----------------------------------------------------------------
     * 4. Fix 3: `realmrun_game_cast_spell` class-bound hero spellbook
     *    ownership checks (no bypass for `spell_count == 0` or NULL stem,
     *    fallback to `spl->name`, and safe `==` lookup over `g->spells`):
     * ---------------------------------------------------------------- */
    uint8_t raw_sct[REALMRUN_SPL_SIZE];
    make_synthetic_spl(raw_sct, "SCT_MRCH", "Reveal + move.", 5, s_rev);
    realmrun_spl spl_sct;
    CHECK(realmrun_spl_read(raw_sct, sizeof(raw_sct), &spl_sct) == REALMRUN_OK);

    for (int ci = 0; ci < 2; ci++) {
        const realmrun_codepatch *cp = (ci == 0) ? NULL : &on;
        realmrun_hero h_cast;
        CHECK(realmrun_hero_from_her(&her_pal, &h_cast) == REALMRUN_OK);
        CHECK(h_cast.has_class == 1 && h_cast.spell_count == 0);
        int hsides[1] = { 1 };
        const char *null_stems[1] = { NULL };

        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed        = 11;
        gcfg.start_mana  = 50;
        gcfg.codepatch   = cp;
        gcfg.heroes      = &h_cast;
        gcfg.hero_count  = 1;
        gcfg.hero_sides  = hsides;
        gcfg.spells      = &spl_sct;
        gcfg.spell_stems = null_stems;
        gcfg.spell_count = 1;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        int h0_si = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
        CHECK(h0_si >= 0);
        CHECK(realmrun_stack_add_unit(
                  realmrun_stack_at(&g->stacks, h0_si),
                  (realmrun_unit){ .move_points = 10, .move_max = 10,
                                   .kind = REALMRUN_GAME_HERO_KIND_BASE }) ==
              REALMRUN_OK);

        /* Class-bound hero with 0 spells cannot cast (&g->spells[0] or standalone). */
        CHECK(realmrun_game_cast_spell(g, 1, 0, &g->spells[0], 4, 4, NULL) ==
              REALMRUN_E_INVALID);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_sum, 4, 4, NULL) ==
              REALMRUN_E_INVALID);
        CHECK(g->sides[1].mana == 50);

        /* Hero learns a different spell ("OTHR_SPL"): still cannot cast
         * `g->spells[0]` (whose stem is NULL -> falls back to `spl_sct.name`
         * "SCT_MRCH"). */
        snprintf(h_cast.spellbook[0], sizeof(h_cast.spellbook[0]), "OTHR_SPL");
        h_cast.spell_count = 1;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &g->spells[0], 4, 4, NULL) ==
              REALMRUN_E_INVALID);

        /* Once hero knows "SCT_MRCH" (`spl_sct.name`), NULL stem falls back to
         * `spl->name` and casting succeeds for both `&g->spells[0]` and a
         * standalone copy `spl_sct`! */
        snprintf(h_cast.spellbook[0], sizeof(h_cast.spellbook[0]), "SCT_MRCH");
        CHECK(realmrun_game_cast_spell(g, 1, 0, &g->spells[0], 4, 4, NULL) ==
              REALMRUN_OK);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &spl_sct, 4, 4, NULL) ==
              REALMRUN_OK);
        CHECK(g->sides[1].mana == 40);
        realmrun_stack_free(&g->stacks, h0_si);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &g->spells[0], 4, 4, NULL) ==
              REALMRUN_E_INVALID);
        CHECK(g->sides[1].mana == 40);

        realmrun_session_free(&sess);
    }

    /* ----------------------------------------------------------------
     * 5. Fix 5: `realmrun_ai_take_turn` inactive side full no-op (checked
     *    before step 1b) and AI spell casting using the `rng` passed to
     *    `realmrun_ai_take_turn` (`NULL` = no draws / deterministic path):
     * ---------------------------------------------------------------- */
    uint8_t raw_rng_sum[REALMRUN_SPL_SIZE];
    realmrun_effect_slot s_rng_sum[4];
    memset(s_rng_sum, 0, sizeof(s_rng_sum));
    s_rng_sum[0].effect_code = REALMRUN_EFFECT_SUMMON_ARMY;
    s_rng_sum[0].param1      = 2;
    s_rng_sum[0].param2      = 5;
    memcpy(s_rng_sum[0].ref_code, "sct1", 5);
    make_synthetic_spl(raw_rng_sum, "VAR_SUM", "Summon 2..5.", 5, s_rng_sum);
    realmrun_spl spl_rng_sum;
    CHECK(realmrun_spl_read(raw_rng_sum, sizeof(raw_rng_sum), &spl_rng_sum) ==
          REALMRUN_OK);

    for (int ci = 0; ci < 2; ci++) {
        const realmrun_codepatch *cp = (ci == 0) ? NULL : &on;
        realmrun_hero h_ai;
        CHECK(realmrun_hero_from_her(&her_pal, &h_ai) == REALMRUN_OK);
        snprintf(h_ai.spellbook[0], sizeof(h_ai.spellbook[0]), "VAR_SUM");
        h_ai.spell_count = 1;
        int hsides[1] = { 1 };
        int hmoves[1] = { 12 };

        realmrun_game_config gcfg;
        memset(&gcfg, 0, sizeof(gcfg));
        gcfg.seed        = 777;
        gcfg.start_mana  = 5;
        gcfg.codepatch   = cp;
        gcfg.heroes      = &h_ai;
        gcfg.hero_count  = 1;
        gcfg.hero_sides  = hsides;
        gcfg.hero_moves  = hmoves;
        gcfg.spells      = &spl_rng_sum;
        gcfg.spell_count = 1;

        realmrun_session sess;
        memset(&sess, 0, sizeof(sess));
        CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
        realmrun_game *g = &sess.game;

        int ai_h_si = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
        CHECK(ai_h_si >= 0);
        CHECK(realmrun_stack_add_unit(
                  realmrun_stack_at(&g->stacks, ai_h_si),
                  (realmrun_unit){ .move_points = 0, .move_max = 12,
                                   .kind = REALMRUN_GAME_HERO_KIND_BASE }) ==
              REALMRUN_OK);

        /* (a) Mark side 1 inactive: `realmrun_ai_take_turn` must be a full
         *     no-op (no production selected, no hero skills learned, no mana
         *     spent, no RNG drawn). */
        g->sides[1].active = 0;
        realmrun_rng rng_before = g->rng;
        realmrun_ai_report rep;
        CHECK(realmrun_ai_take_turn(g, 1, NULL, &g->rng, &rep) == REALMRUN_OK);
        CHECK(realmrun_ai_report_actions(&rep) == 0);
        CHECK(h_ai.learned_skill_count == 0 && h_ai.ap == 4);
        CHECK(g->sides[1].mana == 5);
        CHECK(memcmp(&g->rng, &rng_before, sizeof(rng_before)) == 0);

        /* (b) Reactivate side 1 and call `realmrun_ai_take_turn` with
         *     `rng == NULL`: AI spell casting must use `rng == NULL`
         *     (deterministic `summon_min = 2` path) and NOT draw from `g->rng`! */
        g->sides[1].active = 1;
        h_ai.ap = 0; /* isolate spell casting RNG behavior */
        rng_before = g->rng;
        CHECK(realmrun_ai_take_turn(g, 1, NULL, NULL, &rep) == REALMRUN_OK);
        CHECK(g->sides[1].mana == 0);
        CHECK(memcmp(&g->rng, &rng_before, sizeof(rng_before)) == 0);

        int summoned_units = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *st = realmrun_stack_at_const(&g->stacks, i);
            if (!st || st->side != 1) continue;
            for (int u = 0; u < st->count; u++) {
                if (st->units[u].kind < REALMRUN_GAME_HERO_KIND_BASE)
                    summoned_units++;
            }
        }
        CHECK(summoned_units == 2); /* deterministic summon_min == 2 */

        /* (c) Give side 1 another 5 mana and pass an explicit separate `turn_rng`
         *     to `realmrun_ai_take_turn`: `turn_rng` advances while `g->rng`
         *     remains untouched! */
        g->sides[1].mana = 5;
        realmrun_rng turn_rng, turn_rng_before;
        realmrun_rng_seed(&turn_rng, 12345);
        turn_rng_before = turn_rng;
        CHECK(realmrun_ai_take_turn(g, 1, NULL, &turn_rng, &rep) == REALMRUN_OK);
        CHECK(g->sides[1].mana == 0);
        CHECK(memcmp(&turn_rng, &turn_rng_before, sizeof(turn_rng)) != 0);
        CHECK(memcmp(&g->rng, &rng_before, sizeof(rng_before)) == 0);

        realmrun_session_free(&sess);
    }

    cleanup_spell_scn(scn, dir);
    return 0;
}

static int spawn_live_hero_at(realmrun_game *g, int side, unsigned x, unsigned y)
{
    int si = realmrun_stack_spawn(&g->stacks, side, x, y, REALMRUN_MOVE_LAND);
    CHECK(si >= 0);
    CHECK(realmrun_stack_add_unit(
              realmrun_stack_at(&g->stacks, si),
              (realmrun_unit){ .kind = REALMRUN_GAME_HERO_KIND_BASE }) ==
          REALMRUN_OK);
    return 0;
}

static void summon_move_lookup(const char *tag, realmrun_unit_spec *out, void *user)
{
    realmrun_unit_spec_neutral(tag, out, user);
    if (tag && strcmp(tag, "SEAS") == 0) out->move_type = REALMRUN_MOVE_NAVAL;
    if (tag && strcmp(tag, "FLYS") == 0) out->move_type = REALMRUN_MOVE_FLYING;
}

static int test_group_flight_impassable_terrain(void)
{
    char dir[4096];
    realmrun_scenario *scn = open_spell_scn(dir, 8, 8);
    CHECK(scn != NULL);

    uint8_t trn[REALMRUN_TERRAIN_SIZE] = {1u}; /* Plains slot with no flying token. */
    memcpy(trn + 6u, "pln", 4u);
    realmrun_game_config cfg = {
        .start_mana = 20,
        .terrain_blob = trn,
        .terrain_len = sizeof(trn),
    };
    realmrun_session sess = {0};
    CHECK(realmrun_session_init(&sess, scn, &cfg) == REALMRUN_OK);
    realmrun_game *g = &sess.game;
    int si = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
    CHECK(si >= 0);
    realmrun_stack *st = realmrun_stack_at(&g->stacks, si);
    CHECK(st != NULL);
    CHECK(realmrun_stack_add_unit(st, (realmrun_unit){
              .move_points = 10, .move_max = 10, .kind = 1,
          }) == REALMRUN_OK);

    const realmrun_effect_slot slots[4] = {
        { .effect_code = REALMRUN_EFFECT_GROUP_FLIGHT, .param1 = 1 },
    };
    uint8_t raw[REALMRUN_SPL_SIZE];
    realmrun_spl flight;
    make_synthetic_spl(raw, "FLIGHT", "Grant group flight.", 5, slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &flight) == REALMRUN_OK);
    CHECK(realmrun_game_cast_spell(g, 1, 1, &flight, 4, 4, NULL) == REALMRUN_OK);
    CHECK((st->ench_mask & REALMRUN_ENCH_FLY) == 0);
    CHECK(st->move_type == REALMRUN_MOVE_LAND);

    size_t len = realmrun_game_save_size(g);
    uint8_t *blob = malloc(len);
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(blob != NULL && loaded != NULL);
    CHECK(realmrun_game_save(g, blob, len, NULL) == REALMRUN_OK);
    CHECK(len >= 6 && blob[4] == 14u && blob[5] == 0u);
    CHECK(realmrun_game_load(loaded, blob, len, g->map, &cfg) == REALMRUN_OK);
    realmrun_game_free(loaded);
    free(loaded);
    free(blob);
    realmrun_session_free(&sess);
    cleanup_spell_scn(scn, dir);
    return 0;
}

static int test_banish_pool_order(void)
{
    const realmrun_map map = { .width = 8, .height = 8 };
    realmrun_game *g = calloc(1, sizeof(*g));
    CHECK(g != NULL);
    g->map = &map;
    g->side_count = 4;
    g->current = 1;
    g->sight = 1;
    g->sides[1].active = g->sides[2].active = g->sides[3].active = 1;

    const realmrun_effect_slot banish_slots[4] = {
        { .effect_code = REALMRUN_EFFECT_BANISH_SUMMONS, .param1 = 2 },
    };
    const realmrun_effect_slot shatter_slots[4] = {
        { .effect_code = REALMRUN_EFFECT_SHATTER_ITEM, .param1 = 2 },
    };
    const realmrun_effect_slot dispel_slots[4] = {
        { .effect_code = REALMRUN_EFFECT_DISPEL, .param1 = 2 },
    };
    uint8_t raw[REALMRUN_SPL_SIZE];
    realmrun_spl banish, shatter, dispel;
    make_synthetic_spl(raw, "BANISH", "Banish summons.", 5, banish_slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &banish) == REALMRUN_OK);
    make_synthetic_spl(raw, "SHATTER", "Shatter item.", 5, shatter_slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &shatter) == REALMRUN_OK);
    make_synthetic_spl(raw, "DISPEL", "Remove enchantments.", 5, dispel_slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &dispel) == REALMRUN_OK);

    realmrun_hero heroes[2];
    realmrun_hero_init(&heroes[0], "Caster");
    realmrun_hero_init(&heroes[1], "Ally");
    int hero_sides[] = { 1, 2 };
    g->heroes = heroes;
    g->hero_count = 2;
    g->hero_sides = hero_sides;

    for (int reverse = 0; reverse < 2; reverse++) {
        realmrun_stack_pool_init(&g->stacks);
        CHECK(realmrun_fog_init(&g->fog, g->side_count, map.width, map.height) == REALMRUN_OK);
        const int ally_slot = reverse;
        const int enemy_slot = 1 - reverse;
        int indices[2];
        for (int i = 0; i < 2; i++) {
            indices[i] = realmrun_stack_spawn(&g->stacks, i == ally_slot ? 2 : 3,
                                             i == ally_slot ? 3 : 4, 3, REALMRUN_MOVE_LAND);
            realmrun_stack *s = realmrun_stack_at(&g->stacks, indices[i]);
            CHECK(s != NULL);
            CHECK(realmrun_stack_add_unit(s, (realmrun_unit){ .kind = 1 }) == REALMRUN_OK);
            s->summoned = 1;
        }
        CHECK(indices[0] < indices[1]);
        realmrun_stack *ally = realmrun_stack_at(&g->stacks, indices[ally_slot]);
        ally->ench_mask = REALMRUN_ENCH_SHIELD;
        CHECK(spawn_live_hero_at(g, 1, 0, 0) == 0);
        int ally_hero_slot = realmrun_stack_spawn(&g->stacks, 2, 3, 3, REALMRUN_MOVE_LAND);
        CHECK(ally_hero_slot >= 0);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, ally_hero_slot),
                                      (realmrun_unit){ .kind = REALMRUN_GAME_HERO_KIND_BASE + 1 })
              == REALMRUN_OK);
        realmrun_inventory_init(&heroes[1].items);
        const realmrun_item ring = { .name = "Ring" };
        CHECK(realmrun_item_equip(&heroes[1].items, &ring, NULL) == REALMRUN_OK);

        realmrun_game_refresh_side_fog(g, 1);
        realmrun_game_refresh_side_fog(g, 2);
        CHECK(realmrun_fog_visible(&g->fog, 1, 4, 3) == 0);
        realmrun_fog_share(&g->fog, 1, 2);
        CHECK(g->fog.ally_matrix[g->fog.side_count + 2] == 1);
        CHECK(realmrun_fog_visible(&g->fog, 1, 4, 3) == 1);

        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &shatter, 3, 3, NULL) == REALMRUN_OK);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 3, 3, NULL) == REALMRUN_OK);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &banish, 3, 3, NULL) == REALMRUN_OK);
        CHECK(ally->used && ally->summoned && ally->count == 1);
        CHECK(ally->ench_mask == REALMRUN_ENCH_SHIELD);
        const realmrun_item *carried = realmrun_inventory_at(&heroes[1].items, 0);
        CHECK(carried && strcmp(carried->name, ring.name) == 0);
        CHECK(realmrun_stack_at(&g->stacks, indices[enemy_slot]) == NULL);
        realmrun_fog_free(&g->fog);
    }
    free(g);
    return 0;
}

static int test_mana_regen_and_enchantments(void)
{
    char dir[4096];
    realmrun_scenario *scn = open_spell_scn(dir, 8, 8);
    CHECK(scn != NULL);

    uint8_t raw[REALMRUN_SPL_SIZE];
    const realmrun_effect_slot flight_slots[4] = {
        { .effect_code = REALMRUN_EFFECT_GROUP_FLIGHT, .param1 = 1 },
        { .effect_code = REALMRUN_EFFECT_GROUP_MOVE, .param1 = 2 },
    };
    const realmrun_effect_slot dispel_slots[4] = {
        { .effect_code = REALMRUN_EFFECT_DISPEL, .param1 = 4 },
    };
    const realmrun_effect_slot shield_slots[4] = {
        { .effect_code = REALMRUN_EFFECT_GROUP_WALLS, .param1 = 1 },
    };
    realmrun_spl flight, dispel, shield;
    make_synthetic_spl(raw, "FLIGHT", "Grant flight and haste.", 5, flight_slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &flight) == REALMRUN_OK);
    make_synthetic_spl(raw, "DISPEL", "Remove enchantments.", 5, dispel_slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &dispel) == REALMRUN_OK);
    make_synthetic_spl(raw, "SHIELD", "Shield the stack.", 5, shield_slots);
    CHECK(realmrun_spl_read(raw, sizeof(raw), &shield) == REALMRUN_OK);

    realmrun_hero h_caster, h_dispeller;
    realmrun_hero_init(&h_caster, "Paladin");
    realmrun_hero_set_synthetic_class(&h_caster);
    h_caster.has_class = 1;
    h_caster.spell_count = 1;
    snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "FLIGHT");
    h_dispeller = h_caster;
    snprintf(h_dispeller.spellbook[0], sizeof(h_dispeller.spellbook[0]), "DISPEL");
    int caster_side[] = { 1 };
    int dispeller_side[] = { 2 };
    realmrun_game_config gcfg = {
        .seed = 777,
        .start_mana = 20,
        .heroes = &h_caster,
        .hero_count = 1,
        .hero_sides = caster_side,
        .spells = &flight,
        .spell_count = 1,
    };
    realmrun_session sess = {0};
    CHECK(realmrun_session_init(&sess, scn, &gcfg) == REALMRUN_OK);
    realmrun_game *g = &sess.game;
    int own_cities = realmrun_game_side_city_count(g, 1);
    if (own_cities == 0) {
        g->cities.cities[0].side = 1;
        g->cities.cities[0].razed = 0;
        own_cities = 1;
    }
    g->current = 1;
    int hero_si = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
    CHECK(hero_si >= 0);
    realmrun_unit u_hero = {
        .move_points = 10, .move_max = 10, .kind = REALMRUN_GAME_HERO_KIND_BASE,
    };
    CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, hero_si), u_hero) ==
          REALMRUN_OK);
    int32_t mana_before = g->sides[1].mana;
    realmrun_game_begin_turn(g);
    CHECK(g->sides[1].mana == mana_before + own_cities + 2);
    realmrun_stack_free(&g->stacks, hero_si);
    mana_before = g->sides[1].mana;
    realmrun_game_begin_turn(g);
    CHECK(g->sides[1].mana == mana_before + own_cities);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &g->spells[0], 4, 4, NULL) ==
          REALMRUN_E_INVALID);
    CHECK(spawn_live_hero_at(g, 1, 0, 7) == 0);
    CHECK(spawn_live_hero_at(g, 2, 7, 7) == 0);

    int si = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
    CHECK(si >= 0);
    realmrun_stack *st = realmrun_stack_at(&g->stacks, si);
    CHECK(st != NULL);
    realmrun_unit u = { .move_points = 10, .move_max = 10, .kind = 1 };
    CHECK(realmrun_stack_add_unit(st, u) == REALMRUN_OK);
    realmrun_spl personal_flight = flight;
    personal_flight.effect_count = 1;
    personal_flight.effects[0].effect_code = REALMRUN_EFFECT_PERSONAL_FLIGHT;
    memset(&personal_flight.effects[1], 0, sizeof(personal_flight.effects[1]));
    CHECK(realmrun_game_cast_spell(g, 1, 0, &personal_flight, 4, 4, NULL) ==
          REALMRUN_OK);
    CHECK((st->ench_mask & REALMRUN_ENCH_FLY) == 0);
    CHECK(st->move_type == REALMRUN_MOVE_LAND);
    int ni = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_NAVAL);
    CHECK(ni >= 0);
    realmrun_stack *ship = realmrun_stack_at(&g->stacks, ni);
    CHECK(realmrun_stack_add_unit(ship, u) == REALMRUN_OK);
    ship->unit_move_types[0] = REALMRUN_MOVE_LAND;
    g->sights.radius[REALMRUN_MOVE_LAND] = 1;
    g->sights.radius[REALMRUN_MOVE_FLYING] = 3;
    realmrun_fog_begin_turn(&g->fog, 1);
    realmrun_fog_reveal(&g->fog, 1, 4, 4, 1);
    CHECK(realmrun_fog_visible(&g->fog, 1, 7, 4) == 0);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &g->spells[0], 4, 4, NULL) ==
          REALMRUN_OK);
    CHECK(realmrun_fog_visible(&g->fog, 1, 7, 4) == 1);
    CHECK(ship->move_type == REALMRUN_MOVE_NAVAL);
    CHECK((ship->ench_mask & REALMRUN_ENCH_FLY) == 0);
    CHECK((st->ench_mask & (REALMRUN_ENCH_FLY | REALMRUN_ENCH_HASTE)) ==
          (REALMRUN_ENCH_FLY | REALMRUN_ENCH_HASTE));
    CHECK(realmrun_ench_haste_bonus(st->ench_mask) == 2u);
    CHECK(st->move_type == REALMRUN_MOVE_FLYING);
    realmrun_combat_stack combat;
    realmrun_game_build_combat_stack(g, st, &combat);
    CHECK(combat.count == 1);
    CHECK(realmrun_combat_unit_has_token(&combat.units[0], "fly"));
    realmrun_game_begin_turn(g);
    CHECK(realmrun_stack_move_points(st) == u.move_max + 2u);

    CHECK(g->arms == NULL && g->arm_count == 0);
    int fi = realmrun_stack_spawn(&g->stacks, 1, 5, 5, REALMRUN_MOVE_FLYING);
    CHECK(fi >= 0);
    realmrun_stack *flyer = realmrun_stack_at(&g->stacks, fi);
    CHECK(flyer != NULL);
    CHECK(realmrun_stack_add_unit(flyer, u) == REALMRUN_OK);
    CHECK(realmrun_game_cast_spell(g, 1, 0, &flight, 5, 5, NULL) == REALMRUN_OK);
    CHECK((flyer->ench_mask & REALMRUN_ENCH_FLY) != 0);

    g->heroes = &h_dispeller;
    g->hero_sides = dispeller_side;
    g->current = 2;
    realmrun_fog_reveal(&g->fog, 2, 4, 4, 1);
    CHECK(realmrun_game_cast_spell(g, 2, 0, &dispel, 4, 4, NULL) ==
          REALMRUN_OK);
    CHECK(st->ench_mask == 0);
    CHECK(st->move_type == REALMRUN_MOVE_LAND);
    CHECK(flyer->ench_mask == 0);
    CHECK(flyer->move_type == REALMRUN_MOVE_FLYING);
    CHECK(ship->ench_mask == 0);
    CHECK(ship->move_type == REALMRUN_MOVE_NAVAL);
    realmrun_stack_free(&g->stacks, ni); /* clear synthetic LAND+NAVAL overlap on (4,4) before RRGS v14 save */

    g->heroes = &h_caster;
    g->hero_sides = caster_side;
    snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SHIELD");
    g->current = 1;
    CHECK(realmrun_game_cast_spell(g, 1, 0, &shield, 4, 4, NULL) ==
          REALMRUN_OK);
    CHECK(st->ench_mask == REALMRUN_ENCH_SHIELD);
    size_t len = realmrun_game_save_size(g);
    uint8_t *blob = malloc(len);
    CHECK(blob != NULL);
    CHECK(realmrun_game_save(g, blob, len, NULL) == REALMRUN_OK);
    CHECK(len >= 6 && blob[4] == REALMRUN_GAME_SAVE_VERSION && blob[5] == 0);
    realmrun_game *loaded = calloc(1, sizeof(*loaded));
    CHECK(loaded != NULL);
    CHECK(realmrun_game_load(loaded, blob, len, g->map, &gcfg) == REALMRUN_OK);
    const realmrun_stack *loaded_st = realmrun_stack_at_const(&loaded->stacks, si);
    CHECK(loaded_st != NULL && loaded_st->ench_mask == REALMRUN_ENCH_SHIELD);

    realmrun_game_free(loaded);
    free(loaded);
    free(blob);
    {
        uint8_t trn[REALMRUN_TERRAIN_SIZE] = {0};
        trn[0] = 2u; /* count = 2: slot 0=pln, slot 1=wtr */
        memcpy(trn + 6u, "pln", 4u);
        memcpy(trn + 15u, "wtr", 4u);
        memcpy(trn + 434u, "nvl", 4u);
        memcpy(trn + 443u, "fly", 4u);
        memset(trn + 448u, 0xFFu, 20u);

        uint8_t cells[12 * REALMRUN_MAP_CELL] = {0};
        cells[(1u * 4u + 1u) * REALMRUN_MAP_CELL] = 1u; /* water at (1,1) */
        const realmrun_map reloc_map = {
            .width = 3u, .height = 3u, .row_stride = 4u, .log2_stride = 2u,
            .padded_tiles = 12u, .cells = cells, .cell_bytes = sizeof(cells),
        };
        const realmrun_map *orig_map = g->map;
        realmrun_city_table orig_cities = g->cities;
        g->map = &reloc_map;
        g->cities.count = 0;
        memcpy(g->terrain_blob, trn, sizeof(trn));
        g->terrain_len = sizeof(trn);

        int ri = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_LAND);
        CHECK(ri >= 0);
        realmrun_stack *rs = realmrun_stack_at(&g->stacks, ri);
        CHECK(rs != NULL);
        CHECK(realmrun_stack_add_unit(rs, u) == REALMRUN_OK);
        rs->ench_mask = REALMRUN_ENCH_FLY;
        realmrun_game_recompute_stack_move_type(g, rs);
        CHECK(rs->move_type == REALMRUN_MOVE_FLYING);

        g->heroes = &h_dispeller;
        g->hero_sides = dispeller_side;
        g->sides[2].mana = 20;
        g->current = 2;
        realmrun_fog_reveal(&g->fog, 2, 1, 1, 1);
        CHECK(realmrun_game_cast_spell(g, 2, 0, &dispel, 1, 1, NULL) == REALMRUN_OK);
        CHECK(rs->used && rs->count == 1);
        CHECK(rs->ench_mask == 0u && rs->move_type == REALMRUN_MOVE_LAND);
        CHECK(!(rs->x == 1u && rs->y == 1u));
        CHECK(cells[((size_t)rs->y * 4u + (size_t)rs->x) * REALMRUN_MAP_CELL] == 0u);

        rs->ench_mask = REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW |
                        REALMRUN_ENCH_FLY | REALMRUN_ENCH_FEAR |
                        REALMRUN_ENCH_CHAOS;
        g->sides[2].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 2, 0, &dispel, rs->x, rs->y, NULL) == REALMRUN_OK);
        CHECK(rs->ench_mask == (REALMRUN_ENCH_CURSE | REALMRUN_ENCH_SLOW));

        g->map = orig_map;
        {
            const realmrun_effect_slot inv_slots[4] = {
                { .effect_code = REALMRUN_EFFECT_INVISIBILITY, .param1 = 0 },
            };
            realmrun_spl inv;
            make_synthetic_spl(raw, "INVIS", "Conceal stack.", 5, inv_slots);
            CHECK(realmrun_spl_read(raw, sizeof(raw), &inv) == REALMRUN_OK);
            realmrun_stack_pool_init(&g->stacks);
            realmrun_fog_begin_turn(&g->fog, 1);
            realmrun_fog_reveal(&g->fog, 1, 4, 4, 0);
            CHECK(spawn_live_hero_at(g, 2, 7, 7) == 0);
            int s2i = realmrun_stack_spawn(&g->stacks, 2, 4, 4, REALMRUN_MOVE_LAND);
            int sp1i = realmrun_stack_spawn(&g->stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
            realmrun_stack *s2 = realmrun_stack_at(&g->stacks, s2i);
            realmrun_stack *sp1 = realmrun_stack_at(&g->stacks, sp1i);
            for (int k = 0; k < 4; k++) CHECK(realmrun_stack_add_unit(s2, u) == REALMRUN_OK);
            CHECK(realmrun_stack_add_unit(sp1, u) == REALMRUN_OK);
            CHECK(realmrun_game_stack_visible_to(g, s2, 1, 0) == 1);
            snprintf(h_dispeller.spellbook[0], sizeof(h_dispeller.spellbook[0]), "INVIS");
            g->current = 2; g->sides[2].mana = 20;
            CHECK(realmrun_game_cast_spell(g, 2, 0, &inv, 4, 4, NULL) == REALMRUN_OK);
            CHECK((s2->ench_mask & REALMRUN_ENCH_INVISIBLE) != 0u);
            CHECK(realmrun_game_stack_visible_to(g, s2, 1, 0) == 0);
            CHECK(realmrun_game_stack_visible_to(g, s2, 1, 1) == 1);
            CHECK(realmrun_game_stack_visible_to(g, s2, 2, 0) == 1);
            int empty_s1 = realmrun_stack_spawn(&g->stacks, 1, 3, 3, REALMRUN_MOVE_LAND);
            CHECK(empty_s1 >= 0);
            CHECK(realmrun_game_stack_visible_to(g, s2, 1, 0) == 0);
            realmrun_stack_free(&g->stacks, empty_s1);
            realmrun_stack_set_pos(sp1, 3, 3);
            CHECK(realmrun_game_stack_visible_to(g, s2, 1, 0) == 1);
            CHECK(realmrun_game_attack(g, s2i, 3, 3, &g->rng, NULL) == REALMRUN_OK);
            CHECK((s2->used == 0) || (s2->ench_mask & REALMRUN_ENCH_INVISIBLE) == 0u);
        }
        g->cities = orig_cities;
        g->heroes = &h_caster;
        g->hero_sides = caster_side;
        CHECK(spawn_live_hero_at(g, 1, 0, 7) == 0);
        const realmrun_effect_slot pen_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_ENEMY_MOVE_PENALTY, .param1 = 3 },
        };
        const realmrun_effect_slot slow_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_ENEMY_SLOW, .param1 = 0 },
        };
        realmrun_spl pen_spl, slow_spl;
        make_synthetic_spl(raw, "MPEN", "Move penalty 3.", 5, pen_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &pen_spl) == REALMRUN_OK);
        make_synthetic_spl(raw, "SLOW", "Halve move points.", 5, slow_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &slow_spl) == REALMRUN_OK);

        realmrun_unit fast_u = { .move_points = 12, .move_max = 12, .kind = 1 };
        int pi = realmrun_stack_spawn(&g->stacks, 2, 5, 1, REALMRUN_MOVE_LAND);
        int wi = realmrun_stack_spawn(&g->stacks, 2, 5, 2, REALMRUN_MOVE_LAND);
        realmrun_stack *ps = realmrun_stack_at(&g->stacks, pi);
        realmrun_stack *ws = realmrun_stack_at(&g->stacks, wi);
        CHECK(ps != NULL && ws != NULL);
        CHECK(realmrun_stack_add_unit(ps, fast_u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(ws, fast_u) == REALMRUN_OK);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "MPEN");
        g->sides[1].mana = 20;
        g->current = 1;
        realmrun_fog_begin_turn(&g->fog, 1);
        CHECK(realmrun_fog_visible(&g->fog, 1, 5, 1) == 0);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen_spl, 5, 1, NULL) == REALMRUN_OK);
        CHECK(realmrun_ench_move_penalty(ps->ench_mask) == 0u);
        CHECK(realmrun_stack_move_points(ps) == 12u);

        realmrun_fog_reveal(&g->fog, 1, 5, 1, 0);
        realmrun_fog_reveal(&g->fog, 1, 5, 2, 0);
        realmrun_fog_reveal(&g->fog, 1, 4, 4, 0);
        int inv_i = realmrun_stack_spawn(&g->stacks, 2, 4, 4, REALMRUN_MOVE_LAND);
        realmrun_stack *inv_s = realmrun_stack_at(&g->stacks, inv_i);
        CHECK(inv_s != NULL && realmrun_stack_add_unit(inv_s, fast_u) == REALMRUN_OK);
        inv_s->ench_mask = REALMRUN_ENCH_INVISIBLE;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen_spl, 4, 4, NULL) == REALMRUN_OK);
        CHECK(realmrun_ench_move_penalty(inv_s->ench_mask) == 0u);
        CHECK(realmrun_stack_move_points(inv_s) == 12u);
        realmrun_stack_free(&g->stacks, inv_i);

        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen_spl, 5, 1, NULL) == REALMRUN_OK);
        CHECK(realmrun_ench_move_penalty(ps->ench_mask) == 3u);
        CHECK((ps->ench_mask & REALMRUN_ENCH_SLOW) == 0u);
        CHECK(realmrun_stack_move_points(ps) == 9u);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SLOW");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &slow_spl, 5, 2, NULL) == REALMRUN_OK);
        CHECK((ws->ench_mask & REALMRUN_ENCH_SLOW) != 0u);
        CHECK(realmrun_ench_move_penalty(ws->ench_mask) == 0u);
        CHECK(realmrun_stack_move_points(ws) == 6u);

        g->current = 2;
        realmrun_game_begin_turn(g);
        CHECK(realmrun_stack_move_points(ps) == 9u);
        CHECK(realmrun_stack_move_points(ws) == 6u);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "MPEN");
        g->sides[1].mana = 20;
        g->current = 1;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen_spl, 5, 1, NULL) == REALMRUN_OK);
        CHECK(realmrun_stack_move_points(ps) == 9u);

        const realmrun_effect_slot pen5_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_ENEMY_MOVE_PENALTY, .param1 = 5 },
        };
        realmrun_spl pen5_spl;
        make_synthetic_spl(raw, "MPEN5", "Move penalty 5.", 5, pen5_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &pen5_spl) == REALMRUN_OK);
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "MPEN5");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen5_spl, 5, 1, NULL) == REALMRUN_OK);
        CHECK(realmrun_ench_move_penalty(ps->ench_mask) == 5u);
        CHECK(realmrun_stack_move_points(ps) == 7u);
        ps->ench_mask = realmrun_ench_set_move_penalty(0u, 3u);
        g->current = 2;
        realmrun_game_begin_turn(g);
        CHECK(realmrun_stack_move_points(ps) == 9u);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SLOW");
        g->sides[1].mana = 20;
        g->current = 1;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &slow_spl, 5, 2, NULL) == REALMRUN_OK);
        CHECK(realmrun_stack_move_points(ws) == 6u);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "DISPEL");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 5, 1, NULL) == REALMRUN_OK);
        CHECK(realmrun_ench_move_penalty(ps->ench_mask) == 3u);
        CHECK((ws->ench_mask & REALMRUN_ENCH_SLOW) != 0u);

        size_t plen = realmrun_game_save_size(g);
        uint8_t *pblob = malloc(plen);
        CHECK(pblob != NULL);
        CHECK(realmrun_game_save(g, pblob, plen, NULL) == REALMRUN_OK);
        realmrun_game *pload = calloc(1, sizeof(*pload));
        CHECK(pload != NULL);
        CHECK(realmrun_game_load(pload, pblob, plen, g->map, &gcfg) == REALMRUN_OK);
        const realmrun_stack *lps = realmrun_stack_at_const(&pload->stacks, pi);
        const realmrun_stack *lws = realmrun_stack_at_const(&pload->stacks, wi);
        CHECK(lps != NULL && realmrun_ench_move_penalty(lps->ench_mask) == 3u);
        CHECK(lws != NULL && (lws->ench_mask & REALMRUN_ENCH_SLOW) != 0u);
        realmrun_game_free(pload);
        free(pload);
        free(pblob);

        const realmrun_effect_slot pen2_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_ENEMY_MOVE_PENALTY, .param1 = 2 },
        };
        realmrun_spl pen2_spl;
        make_synthetic_spl(raw, "MPEN2", "Move penalty 2.", 5, pen2_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &pen2_spl) == REALMRUN_OK);

        int oai = realmrun_stack_spawn(&g->stacks, 2, 4, 4, REALMRUN_MOVE_LAND);
        int obi = realmrun_stack_spawn(&g->stacks, 2, 5, 5, REALMRUN_MOVE_LAND);
        realmrun_stack *oa = realmrun_stack_at(&g->stacks, oai);
        realmrun_stack *ob = realmrun_stack_at(&g->stacks, obi);
        CHECK(oa != NULL && ob != NULL);
        CHECK(realmrun_stack_add_unit(oa, fast_u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(ob, fast_u) == REALMRUN_OK);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "MPEN2");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen2_spl, 4, 4, NULL) == REALMRUN_OK);
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SLOW");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &slow_spl, 4, 4, NULL) == REALMRUN_OK);

        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SLOW");
        g->sides[1].mana = 20;
        realmrun_fog_reveal(&g->fog, 1, 5, 5, 0);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &slow_spl, 5, 5, NULL) == REALMRUN_OK);
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "MPEN2");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen2_spl, 5, 5, NULL) == REALMRUN_OK);

        CHECK(realmrun_stack_move_points(oa) == 5u);
        CHECK(realmrun_stack_move_points(ob) == 5u);
        g->current = 2;
        realmrun_game_begin_turn(g);
        CHECK(realmrun_stack_move_points(oa) == 5u);
        CHECK(realmrun_stack_move_points(ob) == 5u);

        int hii = realmrun_stack_spawn(&g->stacks, 2, 6, 6, REALMRUN_MOVE_LAND);
        int hsi = realmrun_stack_spawn(&g->stacks, 2, 7, 7, REALMRUN_MOVE_LAND);
        realmrun_stack *hi = realmrun_stack_at(&g->stacks, hii);
        realmrun_stack *hs = realmrun_stack_at(&g->stacks, hsi);
        CHECK(hi != NULL && hs != NULL);
        CHECK(realmrun_stack_add_unit(hi, fast_u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(hs, fast_u) == REALMRUN_OK);
        hi->ench_mask = REALMRUN_ENCH_HASTE;
        hi->units[0].move_points = 16u;
        hs->ench_mask = REALMRUN_ENCH_HASTE;
        hs->units[0].move_points = 12u;
        int unhsi = realmrun_stack_spawn(&g->stacks, 2, 3, 3, REALMRUN_MOVE_LAND);
        realmrun_stack *unhs = realmrun_stack_at(&g->stacks, unhsi);
        CHECK(unhs != NULL && realmrun_stack_add_unit(unhs, fast_u) == REALMRUN_OK);

        g->sides[2].unit_bonus.move = 2;
        g->current = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(realmrun_stack_move_points(ps) == 11u);
        CHECK(realmrun_stack_move_points(ws) == 7u);
        CHECK(realmrun_stack_move_points(oa) == 6u);
        CHECK(realmrun_stack_move_points(hi) == 18u);
        CHECK(realmrun_stack_move_points(hs) == 12u);
        CHECK(realmrun_stack_move_points(unhs) == 14u);
        realmrun_stack_spend(unhs, 2u);
        CHECK(realmrun_stack_move_points(unhs) == 12u);
        realmrun_game_refresh_side_derived(g);
        CHECK(realmrun_stack_move_points(unhs) == 12u);

        g->sides[2].unit_bonus.move = 0;
        g->sides[2].applied_move_bonus = 0;
        int dhsi = realmrun_stack_spawn(&g->stacks, 2, 1, 2, REALMRUN_MOVE_LAND);
        realmrun_stack *dhs = realmrun_stack_at(&g->stacks, dhsi);
        CHECK(dhs != NULL && realmrun_stack_add_unit(dhs, fast_u) == REALMRUN_OK);
        dhs->ench_mask = REALMRUN_ENCH_HASTE | REALMRUN_ENCH_SLOW;
        dhs->units[0].move_points = 8u;
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "DISPEL");
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 1, 2, NULL) == REALMRUN_E_INVALID && g->sides[1].mana == 20);
        g->current = 1;
        realmrun_fog_reveal(&g->fog, 1, 1, 2, 0);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 1, 2, NULL) == REALMRUN_OK);
        CHECK((dhs->ench_mask & REALMRUN_ENCH_HASTE) == 0u);
        CHECK((dhs->ench_mask & REALMRUN_ENCH_SLOW) != 0u);
        CHECK(realmrun_stack_move_points(dhs) == 6u);

        dhs->ench_mask = REALMRUN_ENCH_HASTE;
        dhs->units[0].move_points = 10u; /* fast_u move_max=12; spent 6 of 16 */
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 1, 2, NULL) == REALMRUN_OK);
        CHECK((dhs->ench_mask & REALMRUN_ENCH_HASTE) == 0u);
        CHECK(realmrun_stack_move_points(dhs) == 6u);

        dhs->ench_mask = REALMRUN_ENCH_HASTE;
        dhs->units[0].move_points = 2u; /* spent 14 > base 12 */
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 1, 2, NULL) == REALMRUN_OK);
        CHECK(realmrun_stack_move_points(dhs) == 0u);

        int zero_i = realmrun_stack_spawn(&g->stacks, 2, 1, 2, REALMRUN_MOVE_LAND);
        realmrun_stack *zero = realmrun_stack_at(&g->stacks, zero_i);
        CHECK(zero != NULL);
        realmrun_unit zero_base = { .kind = fast_u.kind, .move_points = 2u };
        CHECK(realmrun_stack_add_unit(zero, zero_base) == REALMRUN_OK);
        zero_base.move_points = 4u;
        CHECK(realmrun_stack_add_unit(zero, zero_base) == REALMRUN_OK);
        zero->ench_mask = REALMRUN_ENCH_HASTE;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel, 1, 2, NULL) == REALMRUN_OK);
        CHECK(zero->ench_mask == 0u && zero->spent_zero_cap == 1u);
        CHECK(zero->units[0].move_points == 0u && zero->units[1].move_points == 0u);
        g->current = 2;
        g->sides[2].unit_bonus.move = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(zero->units[0].move_points == 0u && zero->units[1].move_points == 2u);
        realmrun_stack_free(&g->stacks, zero_i);

        int partial_i = realmrun_stack_spawn(&g->stacks, 2, 1, 2, REALMRUN_MOVE_LAND);
        realmrun_stack *partial = realmrun_stack_at(&g->stacks, partial_i);
        CHECK(partial != NULL);
        realmrun_unit partial_u = fast_u;
        partial_u.move_points = 10u;
        CHECK(realmrun_stack_add_unit(partial, partial_u) == REALMRUN_OK);
        partial_u.move_points = 14u;
        CHECK(realmrun_stack_add_unit(partial, partial_u) == REALMRUN_OK);
        g->current = 1;
        realmrun_fog_reveal(&g->fog, 1, 1, 2, 0);
        g->sides[1].mana = 20;
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "MPEN");
        CHECK(realmrun_game_cast_spell(g, 1, 0, &pen_spl, 1, 2, NULL) == REALMRUN_OK);
        CHECK(partial->units[0].move_points == 7u && partial->units[1].move_points == 11u);
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SLOW");
        CHECK(realmrun_game_cast_spell(g, 1, 0, &slow_spl, 1, 2, NULL) == REALMRUN_OK);
        CHECK(partial->units[0].move_points == 1u && partial->units[1].move_points == 5u);
        g->current = 2;
        g->sides[2].unit_bonus.move = 4;
        realmrun_game_refresh_side_derived(g);
        CHECK(partial->units[0].move_points == 1u && partial->units[1].move_points == 6u);
        realmrun_stack_free(&g->stacks, partial_i);
        g->sides[2].unit_bonus.move = 0;
        g->sides[2].applied_move_bonus = 0;
        g->current = 1;
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "DISPEL");

        {
            size_t saved_tlen = g->terrain_len;
            g->terrain_len = 0u;
            int oob_i = realmrun_stack_spawn(&g->stacks, 2, g->map->width, 1u,
                                           REALMRUN_MOVE_LAND);
            realmrun_stack *oob = realmrun_stack_at(&g->stacks, oob_i);
            CHECK(oob != NULL && realmrun_stack_add_unit(oob, u) == REALMRUN_OK);
            oob->ench_mask = REALMRUN_ENCH_FLY;
            realmrun_game_recompute_stack_move_type(g, oob);
            CHECK(oob->move_type == REALMRUN_MOVE_FLYING);
            g->sides[1].mana = 20;
            uint8_t *saved_fog_bits = g->fog.bits;
            g->fog.bits = NULL;
            CHECK(realmrun_game_cast_spell(g, 1, 0, &dispel,
                                           g->map->width - 1u, 1u, NULL) == REALMRUN_OK);
            CHECK(oob->used && oob->move_type == REALMRUN_MOVE_LAND);
            CHECK(oob->x < g->map->width && oob->y < g->map->height);
            realmrun_stack_free(&g->stacks, oob_i);
            g->fog.bits = saved_fog_bits;
            g->terrain_len = saved_tlen;
        }

        realmrun_stack_pool_init(&g->stacks);
        g->cities.count = 0;
        g->current = 1;
        g->sights.radius[REALMRUN_MOVE_LAND] = 1;
        g->sights.radius[REALMRUN_MOVE_FLYING] = 3;
        CHECK(spawn_live_hero_at(g, 1, 0, 7) == 0);
        CHECK(spawn_live_hero_at(g, 2, 7, 7) == 0);
        int gm1 = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        int gm2 = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        realmrun_stack *g1s = realmrun_stack_at(&g->stacks, gm1);
        realmrun_stack *g2s = realmrun_stack_at(&g->stacks, gm2);
        CHECK(g1s != NULL && g2s != NULL);
        CHECK(realmrun_stack_add_unit(g1s, u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(g2s, u) == REALMRUN_OK);
        g->heroes = &h_caster;
        g->hero_sides = caster_side;
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "FLIGHT");
        g->sides[1].mana = 20;
        realmrun_fog_begin_turn(&g->fog, 1);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &flight, 4, 4, NULL) == REALMRUN_OK);
        CHECK((g1s->ench_mask & REALMRUN_ENCH_HASTE) != 0u);
        CHECK((g2s->ench_mask & REALMRUN_ENCH_HASTE) != 0u);
        CHECK(realmrun_stack_move_points(g1s) == u.move_max + 2u);
        CHECK(realmrun_stack_move_points(g2s) == u.move_max + 2u);

        realmrun_stack_free(&g->stacks, gm2);
        int lnd = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        realmrun_stack *ls2 = realmrun_stack_at(&g->stacks, lnd);
        CHECK(ls2 != NULL && realmrun_stack_add_unit(ls2, u) == REALMRUN_OK);
        realmrun_game_refresh_side_fog(g, 1);
        CHECK(realmrun_fog_visible(&g->fog, 1, 7, 4) == 1);
        CHECK(realmrun_game_merge_stacks(g, NULL, 0, gm1, lnd) == REALMRUN_OK);
        CHECK(g1s->move_type == REALMRUN_MOVE_LAND);
        CHECK(realmrun_fog_visible(&g->fog, 1, 7, 4) == 0);

        for (int cast = 0; cast < 2; cast++) {
            g->sides[1].mana = 20;
            CHECK(realmrun_game_cast_spell(g, 1, 0, &flight, 4, 4, NULL) == REALMRUN_OK);
            CHECK(realmrun_ench_haste_bonus(g1s->ench_mask) == 2u);
            CHECK(realmrun_stack_move_points(g1s) == u.move_max + 2u);
        }
        snprintf(h_dispeller.spellbook[0], sizeof(h_dispeller.spellbook[0]), "DISPEL");
        g->heroes = &h_dispeller;
        g->hero_sides = dispeller_side;
        g->sides[2].mana = 20;
        g->current = 2;
        realmrun_fog_reveal(&g->fog, 2, 4, 4, 0);
        CHECK(realmrun_game_cast_spell(g, 2, 0, &dispel, 4, 4, NULL) == REALMRUN_OK);
        CHECK(realmrun_ench_haste_bonus(g1s->ench_mask) == 0u);
        CHECK(realmrun_stack_move_points(g1s) == u.move_max);
        CHECK((g1s->ench_mask & (REALMRUN_ENCH_HASTE | REALMRUN_ENCH_HASTE_BONUS_MASK)) == 0u);

        size_t saved_terrain_len = g->terrain_len;
        g->terrain_len = sizeof(trn);
        realmrun_stack_pool_init(&g->stacks);
        CHECK(spawn_live_hero_at(g, 2, 0, 0) == 0);
        uint8_t lake_cells[40 * REALMRUN_MAP_CELL] = {0};
        for (unsigned y = 1; y <= 3; y++)
            for (unsigned x = 1; x <= 3; x++)
                lake_cells[(y * 8u + x) * REALMRUN_MAP_CELL] = 1u;
        const realmrun_map lake_map = {
            .width = 5u, .height = 5u, .row_stride = 8u, .log2_stride = 3u,
            .padded_tiles = 40u, .cells = lake_cells, .cell_bytes = sizeof(lake_cells),
        };
        g->map = &lake_map;
        ri = realmrun_stack_spawn(&g->stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
        rs = realmrun_stack_at(&g->stacks, ri);
        CHECK(rs != NULL && realmrun_stack_add_unit(rs, u) == REALMRUN_OK);
        rs->ench_mask = REALMRUN_ENCH_FLY;
        realmrun_game_recompute_stack_move_type(g, rs);
        g->sides[2].mana = 20;
        realmrun_fog_reveal(&g->fog, 2, 2, 2, 0);
        CHECK(realmrun_game_cast_spell(g, 2, 0, &dispel, 2, 2, NULL) == REALMRUN_OK);
        CHECK(rs->used == 0);

        g->map = &reloc_map;
        realmrun_stack_pool_init(&g->stacks);
        g->heroes = NULL;
        g->hero_count = 0;
        for (unsigned y = 0; y < 3; y++) {
            for (unsigned x = 0; x < 3; x++) {
                if (x == 1u && y == 1u) continue;
                int neighbor = realmrun_stack_spawn(&g->stacks, 1, x, y, REALMRUN_MOVE_LAND);
                realmrun_stack *ns = realmrun_stack_at(&g->stacks, neighbor);
                CHECK(ns != NULL && realmrun_stack_add_unit(ns, u) == REALMRUN_OK);
            }
        }
        ri = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_LAND);
        rs = realmrun_stack_at(&g->stacks, ri);
        CHECK(rs != NULL && realmrun_stack_add_unit(rs, u) == REALMRUN_OK);
        rs->ench_mask = REALMRUN_ENCH_FLY;
        realmrun_game_recompute_stack_move_type(g, rs);
        g->sides[2].mana = 20;
        realmrun_fog_reveal(&g->fog, 2, 1, 1, 0);
        CHECK(realmrun_game_cast_spell(g, 2, 1, &dispel, 1, 1, NULL) == REALMRUN_OK);
        CHECK(!rs->used);
        unsigned side_one_units = 0;
        for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
            const realmrun_stack *s = realmrun_stack_at_const(&g->stacks, i);
            if (s && s->side == 1) {
                CHECK(s->x < 3u && s->y < 3u && !(s->x == 1u && s->y == 1u));
                side_one_units += s->count;
            }
        }
        CHECK(side_one_units == 9u);

        const realmrun_side_unit_bonus saved_unit_bonus = g->sides[1].unit_bonus;
        const int8_t saved_applied_move_bonus = g->sides[1].applied_move_bonus;
        realmrun_stack_pool_init(&g->stacks);
        realmrun_stack *corner = NULL;
        for (unsigned y = 0; y < 3; y++) {
            for (unsigned x = 0; x < 3; x++) {
                if (x == 1u && y == 1u) continue;
                int neighbor = realmrun_stack_spawn(&g->stacks, 1, x, y, REALMRUN_MOVE_LAND);
                realmrun_stack *ns = realmrun_stack_at(&g->stacks, neighbor);
                CHECK(ns != NULL);
                if (x == 0u && y == 0u) corner = ns;
                unsigned count = ns == corner ? 7u : 8u;
                for (unsigned j = 0; j < count; j++)
                    CHECK(realmrun_stack_add_unit(ns, u) == REALMRUN_OK);
            }
        }
        int mix_i = realmrun_stack_spawn(&g->stacks, 1, 1, 1, REALMRUN_MOVE_LAND);
        realmrun_stack *mix_s = realmrun_stack_at(&g->stacks, mix_i);
        CHECK(mix_s != NULL && realmrun_stack_add_unit(mix_s, u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit_typed(mix_s, u, REALMRUN_MOVE_FLYING, 0) == REALMRUN_OK);
        mix_s->ench_mask = REALMRUN_ENCH_FLY;
        realmrun_game_recompute_stack_move_type(g, mix_s);
        realmrun_fog_begin_turn(&g->fog, 1);
        CHECK(realmrun_fog_visible(&g->fog, 1, 0, 0) == 0);
        g->sides[2].mana = 20;
        realmrun_fog_reveal(&g->fog, 2, 1, 1, 0);
        CHECK(realmrun_game_cast_spell(g, 2, 1, &dispel, 1, 1, NULL) == REALMRUN_OK);
        CHECK(mix_s->used == 1 && mix_s->count == 1);
        CHECK(mix_s->move_type == REALMRUN_MOVE_FLYING);
        CHECK(mix_s->unit_move_types[0] == REALMRUN_MOVE_FLYING);
        CHECK(mix_s->x == 1u && mix_s->y == 1u);
        CHECK(corner != NULL && corner->count == 8);
        CHECK(realmrun_fog_visible(&g->fog, 1, 0, 0) == 1);
        CHECK(realmrun_fog_visible(&g->fog, 1, 1, 1) == 1);
        g->map = orig_map;
        g->terrain_len = saved_terrain_len;

        const realmrun_effect_slot sum_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_SUMMON_ARMY, .param1 = 1, .param2 = 1,
              .ref_code = "foot" },
        };
        realmrun_spl sum_spl;
        make_synthetic_spl(raw, "SUMU", "Summon one unit.", 5, sum_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &sum_spl) == REALMRUN_OK);
        g->heroes = &h_caster;
        g->hero_count = 1;
        g->hero_sides = caster_side;
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SUMU");
        realmrun_stack_pool_init(&g->stacks);
        int caster_i = realmrun_stack_spawn(&g->stacks, 1, 0, 7, REALMRUN_MOVE_LAND);
        const realmrun_stack *caster_stack = realmrun_stack_at_const(&g->stacks, caster_i);
        CHECK(caster_stack != NULL);
        CHECK(realmrun_stack_add_unit(realmrun_stack_at(&g->stacks, caster_i),
              (realmrun_unit){ .kind = REALMRUN_GAME_HERO_KIND_BASE }) == REALMRUN_OK);
        realmrun_fog_begin_turn(&g->fog, 1);
        int slw_i = realmrun_stack_spawn(&g->stacks, 1, 2, 2, REALMRUN_MOVE_LAND);
        int hst_i = realmrun_stack_spawn(&g->stacks, 1, 3, 3, REALMRUN_MOVE_LAND);
        realmrun_stack *slw = realmrun_stack_at(&g->stacks, slw_i);
        realmrun_stack *hst = realmrun_stack_at(&g->stacks, hst_i);
        CHECK(slw != NULL && realmrun_stack_add_unit(slw, u) == REALMRUN_OK);
        CHECK(hst != NULL && realmrun_stack_add_unit(hst, u) == REALMRUN_OK);
        slw->ench_mask = REALMRUN_ENCH_SLOW;
        hst->ench_mask = REALMRUN_ENCH_HASTE;
        g->sides[1].unit_bonus.move = 2;
        g->sides[1].applied_move_bonus = 2;
        g->sides[1].mana = 40;
        CHECK(realmrun_fog_visible(&g->fog, 1, 3, 3) == 0);
        g->current = 1;
        CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, 2, 2, NULL) == REALMRUN_OK);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, 3, 3, NULL) == REALMRUN_OK);
        CHECK(realmrun_fog_visible(&g->fog, 1, 3, 3) == 1);
        CHECK(slw->count == 2 &&
              slw->units[1].move_points == (uint16_t)((REALMRUN_PROD_MOVE + 2u) / 2u));
        CHECK(hst->count == 2 &&
              hst->units[1].move_points == (uint16_t)(REALMRUN_PROD_MOVE + 2u + 4u));
        g->sides[1].unit_bonus = saved_unit_bonus;
        g->sides[1].applied_move_bonus = saved_applied_move_bonus;

        realmrun_spell_cast_result sres;
        const realmrun_effect_slot tp_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_TELEPORT },
        };
        realmrun_spl tp_spl;
        make_synthetic_spl(raw, "TPOR", "Teleport caster.", 5, tp_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &tp_spl) == REALMRUN_OK);
        {
            const unsigned hx = caster_stack->x, hy = caster_stack->y;

            int foreign_i = realmrun_stack_spawn(&g->stacks, 2, 5, 5, REALMRUN_MOVE_LAND);
            realmrun_stack *foreign = realmrun_stack_at(&g->stacks, foreign_i);
            CHECK(foreign != NULL && realmrun_stack_add_unit(foreign, u) == REALMRUN_OK);
            g->sides[1].mana = 40;
            realmrun_fog_reveal(&g->fog, 1, 5, 5, 0);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, 5, 5, &sres) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(sres.summon_rolled == 0);
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *stack = realmrun_stack_at_const(&g->stacks, i);
                CHECK(!stack || stack->side != 1 || stack->x != 5u || stack->y != 5u);
            }
            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "TPOR");
            CHECK(realmrun_game_cast_spell(g, 1, 0, &tp_spl, 5, 5, NULL) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(caster_stack->used && caster_stack->x == hx && caster_stack->y == hy);
            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SUMU");
            realmrun_stack_free(&g->stacks, foreign_i);

            uint8_t water_cells[12 * REALMRUN_MAP_CELL] = {0};
            for (size_t tile = 0; tile < 12u; tile++)
                water_cells[tile * REALMRUN_MAP_CELL] = 1u;
            water_cells[0] = 0u;
            const realmrun_stack saved_caster_stack = *caster_stack;
            realmrun_stack *caster_mut = realmrun_stack_at(&g->stacks, caster_i);
            CHECK(caster_mut != NULL);
            caster_mut->x = 0u; caster_mut->y = 0u;
            realmrun_map water_map = reloc_map;
            water_map.cells = water_cells;
            water_map.cell_bytes = sizeof(water_cells);
            uint8_t saved_terrain_blob[REALMRUN_TERRAIN_SIZE];
            memcpy(saved_terrain_blob, g->terrain_blob, sizeof(saved_terrain_blob));
            g->map = &water_map;
            g->terrain_len = REALMRUN_TERRAIN_SIZE;
            memcpy(g->terrain_blob, trn, REALMRUN_TERRAIN_SIZE);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, 1, 1, &sres) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(sres.summon_rolled == 0);
            for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                const realmrun_stack *stack = realmrun_stack_at_const(&g->stacks, i);
                CHECK(!stack || stack->side != 1 || stack->x != 1u || stack->y != 1u);
            }

            /* Passable summon targets still require an ARM of the matching move type. */
            realmrun_move_cost_table naval_costs;
            CHECK(realmrun_move_cost_table_from_terrain(&naval_costs, trn, sizeof(trn)));
            CHECK(realmrun_move_tile_cost_slot0(&naval_costs, REALMRUN_MOVE_NAVAL,
                                               g->map, 1, 1) != REALMRUN_COST_IMPASSABLE);
            const realmrun_arm land_arm = { .id = "FOOT" };
            realmrun_spl unresolved_sum = sum_spl;
            memcpy(unresolved_sum.effects[0].ref_code, "SEAS", sizeof("SEAS"));
            const realmrun_arm *saved_arms = g->arms;
            size_t saved_arm_count = g->arm_count;
            realmrun_unit_lookup saved_lookup = g->lookup;
            g->arms = &land_arm;
            g->arm_count = 1;
            g->lookup = summon_move_lookup;
            CHECK(realmrun_game_cast_spell(g, 1, 0, &unresolved_sum, 1, 1, NULL) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(realmrun_move_tile_cost_slot0(&naval_costs, REALMRUN_MOVE_FLYING,
                                               g->map, 1, 1) != REALMRUN_COST_IMPASSABLE);
            memcpy(unresolved_sum.effects[0].ref_code, "FLYS", sizeof("FLYS"));
            CHECK(realmrun_game_cast_spell(g, 1, 0, &unresolved_sum, 1, 1, NULL) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            g->lookup = saved_lookup;
            g->arms = saved_arms;
            g->arm_count = saved_arm_count;

            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "TPOR");
            CHECK(realmrun_game_cast_spell(g, 1, 0, &tp_spl, 1, 1, NULL) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(caster_stack->used && caster_stack->x == 0u && caster_stack->y == 0u);

            /* Without a hero, Teleport selects the first friendly stack. */
            g->heroes = NULL;
            realmrun_stack_free(&g->stacks, caster_i);
            water_cells[0] = 1u;
            int fleet_i = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_NAVAL);
            CHECK(fleet_i == caster_i);
            realmrun_stack *fleet = realmrun_stack_at(&g->stacks, fleet_i);
            CHECK(fleet && realmrun_stack_add_unit(fleet, u) == REALMRUN_OK);
            CHECK(realmrun_stack_naval_kind(fleet) == 1);
            for (int native = 0; native <= 1; native++) {
                int dest_i = realmrun_stack_spawn(&g->stacks, 1, 1, 1,
                    native ? REALMRUN_MOVE_NAVAL : REALMRUN_MOVE_LAND);
                realmrun_stack *dest = realmrun_stack_at(&g->stacks, dest_i);
                CHECK(dest != NULL);
                const int units = native ? REALMRUN_STACK_MAX_UNITS : 1;
                for (int i = 0; i < units; i++)
                    CHECK(realmrun_stack_add_unit(dest, u) == REALMRUN_OK);
                /* Land units retain their innate movement when embarked. */
                dest->move_type = REALMRUN_MOVE_NAVAL;
                CHECK(realmrun_stack_naval_kind(dest) == native);
                CHECK(realmrun_game_cast_spell(g, 1, 0, &tp_spl, 1, 1, NULL) == REALMRUN_E_INVALID);
                CHECK(g->sides[1].mana == 40);
                CHECK(fleet->used && fleet->count == 1 && fleet->x == 0u && fleet->y == 0u);
                CHECK(dest->used && dest->count == units && dest->x == 1u && dest->y == 1u);
                realmrun_stack_free(&g->stacks, dest_i);
            }
            *fleet = saved_caster_stack;
            g->heroes = &h_caster;

            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SUMU");
            g->map = orig_map;
            g->terrain_len = saved_terrain_len;
            memcpy(g->terrain_blob, saved_terrain_blob, sizeof(saved_terrain_blob));

            g->arms = &land_arm;
            g->arm_count = 1;
            g->lookup = summon_move_lookup;
            memcpy(unresolved_sum.effects[0].ref_code, "NOPE", sizeof("NOPE"));
            CHECK(realmrun_game_cast_spell(g, 1, 0, &unresolved_sum, 2, 2, NULL) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            g->lookup = saved_lookup;
            g->arms = saved_arms;
            g->arm_count = saved_arm_count;

            const unsigned cx = 4u, cy = 4u;
            const int saved_city_count = g->cities.count;
            const realmrun_city saved_city = g->cities.cities[0];
            g->cities.count = 1;
            g->cities.cities[0] = (realmrun_city){ .x = cx, .y = cy, .side = 2, .defence = 40 };
            realmrun_fog_reveal(&g->fog, 1, cx, cy, 0);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, cx, cy, &sres) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(sres.summon_rolled == 0);
            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "TPOR");
            CHECK(realmrun_game_cast_spell(g, 1, 0, &tp_spl, cx, cy, NULL) == REALMRUN_E_INVALID);
            CHECK(g->sides[1].mana == 40);
            CHECK(caster_stack->used && caster_stack->x == hx && caster_stack->y == hy);

            const realmrun_effect_slot siege_slots[4] = {
                { .effect_code = REALMRUN_EFFECT_SIEGE, .param1 = 1 },
            };
            realmrun_spl siege_spl;
            make_synthetic_spl(raw, "SIEG", "Damage enemy walls.", 5, siege_slots);
            CHECK(realmrun_spl_read(raw, sizeof(raw), &siege_spl) == REALMRUN_OK);
            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SIEG");
            realmrun_fog_begin_turn(&g->fog, 1);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &siege_spl, cx, cy, NULL) == REALMRUN_OK);
            CHECK(g->cities.cities[0].defence == 40);
            realmrun_fog_reveal(&g->fog, 1, cx, cy, 0);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &siege_spl, cx, cy, NULL) == REALMRUN_OK);
            CHECK(g->cities.cities[0].defence < 40);
            realmrun_game_refresh_side_fog(g, 1);
            g->cities.cities[0] = saved_city;
            g->cities.count = saved_city_count;
            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SUMU");
            g->sides[1].mana = 40;

            int filled[REALMRUN_STACK_POOL];
            int nf = 0;
            while (nf < REALMRUN_STACK_POOL) {
                int f_i = realmrun_stack_spawn(&g->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
                if (f_i < 0) break;
                realmrun_stack *fs = realmrun_stack_at(&g->stacks, f_i);
                CHECK(fs != NULL && realmrun_stack_add_unit(fs, u) == REALMRUN_OK);
                filled[nf++] = f_i;
            }
            CHECK(nf > 0);
            CHECK(g->sides[1].mana == 40);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, 5, 5, &sres) == REALMRUN_E_OVERRUN);
            CHECK(g->sides[1].mana == 40);
            CHECK(sres.summon_rolled == 0);
            for (int i = 0; i < nf; i++)
                realmrun_stack_free(&g->stacks, filled[i]);
        }

        realmrun_stack *tp = realmrun_stack_at(&g->stacks, caster_i);
        CHECK(tp != NULL && tp->count == 1);
        CHECK(tp->units[0].move_max == 0u && tp->units[0].move_points == 0u);
        g->sides[1].unit_bonus.move = 0;
        g->sides[1].applied_move_bonus = 0;
        tp->spent_zero_cap = 1u;
        snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "TPOR");
        realmrun_fog_reveal(&g->fog, 1, 5, 5, 0);
        CHECK(realmrun_game_cast_spell(g, 1, 0, &tp_spl, 5, 5, NULL) == REALMRUN_OK);
        CHECK(tp->x == 5u && tp->y == 5u);
        CHECK(tp->units[0].move_points == 0u && tp->spent_zero_cap == 0u);
        g->sides[1].unit_bonus.move = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(tp->units[0].move_points == 2u);
        g->sides[1].unit_bonus = saved_unit_bonus;
        g->sides[1].applied_move_bonus = saved_applied_move_bonus;

        realmrun_hero two_heroes[2] = { h_caster, h_caster };
        int two_sides[2] = { 1, 1 };
        const realmrun_effect_slot pm_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_PERSONAL_MOVE, .param1 = 3 },
        };
        realmrun_spl pm_spl;
        make_synthetic_spl(raw, "PMOV", "Personal move 3.", 5, pm_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &pm_spl) == REALMRUN_OK);
        snprintf(two_heroes[1].spellbook[0], sizeof(two_heroes[1].spellbook[0]), "PMOV");
        g->heroes = two_heroes;
        g->hero_count = 2;
        g->hero_sides = two_sides;

        realmrun_stack_pool_init(&g->stacks);
        int s_other = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        int s_caster = realmrun_stack_spawn(&g->stacks, 1, 4, 4, REALMRUN_MOVE_LAND);
        realmrun_stack *so = realmrun_stack_at(&g->stacks, s_other);
        realmrun_stack *sc = realmrun_stack_at(&g->stacks, s_caster);
        CHECK(so != NULL && sc != NULL);
        CHECK(realmrun_stack_add_unit(so, fast_u) == REALMRUN_OK);
        realmrun_unit h0u = { .move_points = 12, .move_max = 12, .kind = REALMRUN_GAME_HERO_KIND_BASE };
        realmrun_unit h1u = { .move_points = 12, .move_max = 12, .kind = REALMRUN_GAME_HERO_KIND_BASE + 1 };
        CHECK(realmrun_stack_add_unit(so, h0u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(sc, fast_u) == REALMRUN_OK);
        CHECK(realmrun_stack_add_unit(sc, h1u) == REALMRUN_OK);
        g->current = 1;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 1, &pm_spl, 4, 4, NULL) == REALMRUN_OK);
        CHECK(so->units[0].move_points == 12u);
        CHECK(so->units[1].move_points == 12u);
        CHECK(sc->units[0].move_points == 12u);
        CHECK(sc->units[1].move_points == 15u);

        g->sides[1].unit_bonus.move = 0;
        g->sides[1].applied_move_bonus = 0;
        sc->units[0] = h1u;
        sc->units[0].move_max = sc->units[0].move_points = 0;
        sc->units[1] = fast_u;
        sc->spent_zero_cap = 1u;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 1, &pm_spl, 4, 4, NULL) == REALMRUN_OK);
        CHECK(sc->units[0].move_points == 3u && sc->spent_zero_cap == 1u);
        sc->units[0].move_points = 0;
        g->sides[1].unit_bonus.move = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(sc->units[0].move_points == 0u && sc->spent_zero_cap == 0u);

        g->sides[1].unit_bonus.move = 0;
        realmrun_game_refresh_side_derived(g);
        sc->spent_zero_cap = 0u;
        sc->units[0].move_max = sc->units[0].move_points = 0;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 1, &pm_spl, 4, 4, NULL) == REALMRUN_OK);
        CHECK(sc->units[0].move_points == 3u && sc->spent_zero_cap == 0u);
        g->sides[1].unit_bonus.move = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(sc->units[0].move_points == 5u && sc->spent_zero_cap == 0u);

        g->sides[1].unit_bonus.move = 0;
        realmrun_game_refresh_side_derived(g);
        sc->spent_zero_cap = 0u;
        sc->units[0].move_points = 0;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 1, &pm_spl, 4, 4, NULL) == REALMRUN_OK);
        realmrun_stack_spend(sc, 3u);
        CHECK(sc->units[0].move_points == 0u && sc->spent_zero_cap == 1u);
        g->sides[1].unit_bonus.move = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(sc->units[0].move_points == 0u && sc->spent_zero_cap == 0u);
        g->sides[1].unit_bonus.move = 0;
        realmrun_game_refresh_side_derived(g);

        const realmrun_effect_slot gm_slots[4] = {
            { .effect_code = REALMRUN_EFFECT_GROUP_MOVE, .param1 = 3 },
        };
        realmrun_spl gm_spl;
        make_synthetic_spl(raw, "GMOV", "Group move 3.", 5, gm_slots);
        CHECK(realmrun_spl_read(raw, sizeof(raw), &gm_spl) == REALMRUN_OK);
        snprintf(two_heroes[1].spellbook[0], sizeof(two_heroes[1].spellbook[0]), "GMOV");
        sc->units[1].move_max = sc->units[1].move_points = 0;
        sc->spent_zero_cap = 1u;
        g->sides[1].mana = 20;
        CHECK(realmrun_game_cast_spell(g, 1, 1, &gm_spl, 4, 4, NULL) == REALMRUN_OK);
        unsigned nc = realmrun_ench_apply_move(0, sc->ench_mask);
        CHECK(nc > 0u && sc->units[1].move_points == nc);
        CHECK(sc->units[0].move_points == 0u && sc->spent_zero_cap == 0u);
        g->sides[1].unit_bonus.move = 2;
        realmrun_game_refresh_side_derived(g);
        CHECK(sc->units[0].move_points == 0u);
        g->sides[1].unit_bonus = saved_unit_bonus;
        g->sides[1].applied_move_bonus = saved_applied_move_bonus;

        g->heroes = &h_caster;
        g->hero_count = 1;
        g->hero_sides = caster_side;
        g->cities = orig_cities;

        {
            realmrun_city_table sv_cities = g->cities;
            g->cities.count = 0;
            realmrun_stack_pool_init(&g->stacks);
            realmrun_fog_begin_turn(&g->fog, 1);
            realmrun_fog_begin_turn(&g->fog, 2);
            realmrun_fog_share(&g->fog, 2, 1);
            g->sides[3].active = 1;
            dispeller_side[0] = 3;
            CHECK(spawn_live_hero_at(g, 1, 0, 7) == 0);
            CHECK(spawn_live_hero_at(g, 3, 7, 7) == 0);
            const int summon_slot = 2; /* First free slot after the two heroes. */

            const realmrun_effect_slot rmap_slots[4] = {
                { .effect_code = REALMRUN_EFFECT_REVEAL_MAP, .param1 = 2 },
            };
            const realmrun_effect_slot ban_slots[4] = {
                { .effect_code = REALMRUN_EFFECT_BANISH_SUMMONS, .param1 = 4 },
            };
            realmrun_spl rmap_spl;
            realmrun_spl ban_spl;
            make_synthetic_spl(raw, "RMAP", "Reveal map.", 5, rmap_slots);
            CHECK(realmrun_spl_read(raw, sizeof(raw), &rmap_spl) == REALMRUN_OK);
            make_synthetic_spl(raw, "BANISH", "Banish summons.", 5, ban_slots);
            CHECK(realmrun_spl_read(raw, sizeof(raw), &ban_spl) == REALMRUN_OK);
            h_caster.spell_count = 2;
            snprintf(h_caster.spellbook[0], sizeof(h_caster.spellbook[0]), "SUMU");
            snprintf(h_caster.spellbook[1], sizeof(h_caster.spellbook[1]), "RMAP");
            h_dispeller.spell_count = 1;
            snprintf(h_dispeller.spellbook[0], sizeof(h_dispeller.spellbook[0]), "BANISH");

            g->heroes = &h_caster;
            g->hero_count = 1;
            g->hero_sides = caster_side;
            g->sides[1].mana = 20;
            g->sides[3].mana = 20;
            CHECK(realmrun_game_cast_spell(g, 1, 0, &sum_spl, 4, 4, NULL) == REALMRUN_OK);
            const realmrun_stack *summon = realmrun_stack_at_const(&g->stacks, summon_slot);
            CHECK(summon && summon->side == 1 && summon->summoned);
            CHECK(realmrun_game_cast_spell(g, 1, 0, &rmap_spl, 4, 4, NULL) == REALMRUN_OK);
            CHECK(realmrun_fog_visible(&g->fog, 1, 4, 4) == 1 &&
                  realmrun_fog_visible(&g->fog, 2, 4, 4) == 1);
            g->heroes = &h_dispeller;
            g->hero_sides = dispeller_side;
            realmrun_fog_reveal(&g->fog, 3, 4, 4, 0);
            g->current = 3;
            CHECK(realmrun_game_cast_spell(g, 3, 0, &ban_spl, 4, 4, NULL) == REALMRUN_OK);
            CHECK(realmrun_stack_at_const(&g->stacks, summon_slot) == NULL);
            CHECK(realmrun_fog_visible(&g->fog, 1, 4, 4) == 1 &&
                  realmrun_fog_visible(&g->fog, 2, 4, 4) == 1);
            CHECK(realmrun_fog_visible(&g->fog, 1, 5, 5) == 1 &&
                  realmrun_fog_visible(&g->fog, 2, 5, 5) == 1);

            size_t reveal_save_size = realmrun_game_save_size(g);
            uint8_t *reveal_save = malloc(reveal_save_size);
            CHECK(reveal_save != NULL);
            CHECK(realmrun_game_save(g, reveal_save, reveal_save_size, NULL) == REALMRUN_OK);
            realmrun_game *rl = calloc(1, sizeof(*rl));
            CHECK(rl != NULL);
            CHECK(realmrun_game_load(rl, reveal_save, reveal_save_size, g->map, &gcfg) ==
                  REALMRUN_OK);
            free(reveal_save);
            realmrun_fog_share(&rl->fog, 2, 1);
            rl->heroes = &h_caster;
            rl->hero_count = 1;
            rl->hero_sides = caster_side;
            rl->current = 1;
            CHECK(realmrun_game_cast_spell(rl, 1, 0, &sum_spl, 4, 4, NULL) == REALMRUN_OK);
            summon = realmrun_stack_at_const(&rl->stacks, summon_slot);
            CHECK(summon && summon->side == 1 && summon->summoned);
            rl->heroes = &h_dispeller;
            rl->hero_sides = dispeller_side;
            realmrun_fog_reveal(&rl->fog, 3, 4, 4, 0);
            rl->current = 3;
            CHECK(realmrun_game_cast_spell(rl, 3, 0, &ban_spl, 4, 4, NULL) == REALMRUN_OK);
            CHECK(realmrun_stack_at_const(&rl->stacks, summon_slot) == NULL);
            CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == 1 &&
                  realmrun_fog_visible(&rl->fog, 2, 4, 4) == 1);
            CHECK(realmrun_fog_visible(&rl->fog, 1, 5, 5) == 1 &&
                  realmrun_fog_visible(&rl->fog, 2, 5, 5) == 1);

            rl->current = 1;
            realmrun_game_begin_turn(rl);
            CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == 0 &&
                  realmrun_fog_visible(&rl->fog, 2, 4, 4) == 0);
            CHECK(realmrun_fog_visible(&rl->fog, 1, 5, 5) == 0 &&
                  realmrun_fog_visible(&rl->fog, 2, 5, 5) == 0);

            rl->heroes = &h_caster;
            rl->hero_sides = caster_side;
            h_caster.spell_count = 4;
            snprintf(h_caster.spellbook[1], sizeof(h_caster.spellbook[1]), "TPOR");
            snprintf(h_caster.spellbook[2], sizeof(h_caster.spellbook[2]), "BANISH");
            snprintf(h_caster.spellbook[3], sizeof(h_caster.spellbook[3]), "DISPEL");
            realmrun_stack_pool_init(&rl->stacks);
            caster_i = realmrun_stack_spawn(&rl->stacks, 1, 0, 7, REALMRUN_MOVE_LAND);
            realmrun_stack *live_caster = realmrun_stack_at(&rl->stacks, caster_i);
            CHECK(live_caster != NULL && realmrun_stack_add_unit(live_caster, h0u) == REALMRUN_OK);
            int hidden_i = realmrun_stack_spawn(&rl->stacks, 2, 4, 4, REALMRUN_MOVE_LAND);
            realmrun_stack *hidden = realmrun_stack_at(&rl->stacks, hidden_i);
            CHECK(hidden != NULL && realmrun_stack_add_unit(hidden, u) == REALMRUN_OK);
            hidden->summoned = 1;
            realmrun_spl sum_reveal = sum_spl;
            sum_reveal.effects[1] = rmap_slots[0];
            sum_reveal.effect_count = 2;

            /* Regression coverage for the committed paid-fizzle spell rule (src/core/game.c): hidden blockers (fogged or invisible) consume full mana and return REALMRUN_OK with zero summon/teleport/reveal side effects, preventing free pre-check probing and keeping the hidden stack unrevealed. */
            for (int visible = 0; visible <= 1; visible++) {
                uint32_t mask = REALMRUN_ENCH_FEAR;
                if (visible) {
                    realmrun_fog_reveal(&rl->fog, 1, 4, 4, 0);
                    mask |= REALMRUN_ENCH_INVISIBLE;
                }
                hidden->ench_mask = mask;
                CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == visible);
                CHECK(realmrun_game_stack_visible_to(rl, hidden, 1, 0) == 0);
                const int explored = realmrun_fog_explored(&rl->fog, 1, 4, 4);

                rl->sides[1].mana = 40;
                const realmrun_spell_cast_result poisoned = {
                    .mana_spent = 99, .has_summon = 1, .has_teleport = 1, .summon_rolled = 99,
                };
                realmrun_spell_cast_result sres = poisoned;
                CHECK(realmrun_game_cast_spell(rl, 1, 0, &sum_spl, 4, 4, &sres) ==
                      REALMRUN_OK);
                CHECK(sres.mana_spent == (uint16_t)sum_spl.mana_cost);
                CHECK(sres.mana_remaining == rl->sides[1].mana);
                CHECK(sres.caster_level == h_caster.level);
                CHECK(!sres.has_summon && sres.summon_count == 0 && sres.summon_rolled == 0 &&
                      !sres.has_teleport && !sres.has_reveal && sres.reveal_radius == 0 &&
                      sres.slot_count == 0);
                CHECK(rl->sides[1].mana == 40 - sum_spl.mana_cost);
                hidden->ench_mask |= REALMRUN_ENCH_INVISIBLE;
                CHECK(realmrun_game_cast_spell(rl, 1, 0, &sum_reveal, 4, 4, &sres) ==
                      REALMRUN_OK);
                CHECK(sres.mana_spent == (uint16_t)sum_reveal.mana_cost);
                CHECK(sres.mana_remaining == rl->sides[1].mana);
                CHECK(sres.caster_level == h_caster.level);
                CHECK(!sres.has_summon && sres.summon_count == 0 && sres.summon_rolled == 0 &&
                      !sres.has_teleport && !sres.has_reveal && sres.reveal_radius == 0 &&
                      sres.slot_count == 0);
                const int after_summons = 40 - sum_spl.mana_cost - sum_reveal.mana_cost;
                CHECK(rl->sides[1].mana == after_summons);
                hidden->ench_mask = mask;
                CHECK(live_caster->used && live_caster->x == 0u && live_caster->y == 7u);
                CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == visible);
                CHECK(realmrun_fog_explored(&rl->fog, 1, 4, 4) == explored);
                CHECK(realmrun_game_stack_visible_to(rl, hidden, 1, 0) == 0);
                for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                    const realmrun_stack *stack = realmrun_stack_at_const(&rl->stacks, i);
                    CHECK(!stack || stack->side != 1 || stack->x != 4u || stack->y != 4u);
                }
                sres = poisoned;
                CHECK(realmrun_game_cast_spell(rl, 1, 0, &tp_spl, 4, 4, &sres) ==
                      REALMRUN_OK);
                CHECK(sres.mana_spent == (uint16_t)tp_spl.mana_cost);
                CHECK(sres.mana_remaining == rl->sides[1].mana);
                CHECK(sres.caster_level == h_caster.level);
                CHECK(!sres.has_summon && sres.summon_count == 0 && sres.summon_rolled == 0 &&
                      !sres.has_teleport && !sres.has_reveal && sres.reveal_radius == 0 &&
                      sres.slot_count == 0);
                CHECK(rl->sides[1].mana == after_summons - tp_spl.mana_cost);
                CHECK(live_caster->used && live_caster->x == 0u && live_caster->y == 7u);
                CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == visible);
                CHECK(realmrun_fog_explored(&rl->fog, 1, 4, 4) == explored);
                CHECK(realmrun_game_stack_visible_to(rl, hidden, 1, 0) == 0);
                for (int i = 0; i < REALMRUN_STACK_POOL; i++) {
                    const realmrun_stack *stack = realmrun_stack_at_const(&rl->stacks, i);
                    CHECK(!stack || stack->side != 1 || stack->x != 4u || stack->y != 4u);
                }

                CHECK(realmrun_game_cast_spell(rl, 1, 0, &ban_spl, 4, 4, NULL) == REALMRUN_OK);
                CHECK(hidden->used && hidden->summoned && hidden->count == 1);
                CHECK(realmrun_game_cast_spell(rl, 1, 0, &dispel, 4, 4, NULL) == REALMRUN_OK);
                CHECK(hidden->used && hidden->ench_mask == mask);
            }
            int filled[REALMRUN_STACK_POOL - 2];
            for (int i = 0; i < REALMRUN_STACK_POOL - 2; i++) {
                filled[i] = realmrun_stack_spawn(&rl->stacks, 1, 0, 0, REALMRUN_MOVE_LAND);
                realmrun_stack *filler = realmrun_stack_at(&rl->stacks, filled[i]);
                CHECK(filler != NULL && realmrun_stack_add_unit(filler, u) == REALMRUN_OK);
            }
            CHECK(realmrun_game_stack_visible_to(rl, hidden, 1, 0) == 0);
            rl->sides[1].mana = 40;
            CHECK(realmrun_game_cast_spell(rl, 1, 0, &sum_spl, 4, 4, NULL) == REALMRUN_E_OVERRUN);
            CHECK(rl->sides[1].mana == 40);
            for (int i = 0; i < REALMRUN_STACK_POOL - 2; i++)
                realmrun_stack_free(&rl->stacks, filled[i]);
            realmrun_stack_free(&rl->stacks, hidden_i);
            realmrun_fog_begin_turn(&rl->fog, 1);
            rl->cities.count = 1;
            rl->cities.cities[0] = (realmrun_city){ .x = 4, .y = 4, .side = 2, .defence = 40 };
            CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == 0);
            const int explored = realmrun_fog_explored(&rl->fog, 1, 4, 4);
            rl->sides[1].mana = 40;
            CHECK(realmrun_game_cast_spell(rl, 1, 0, &sum_spl, 4, 4, NULL) == REALMRUN_OK);
            CHECK(rl->sides[1].mana == 40 - sum_spl.mana_cost);
            CHECK(realmrun_fog_visible(&rl->fog, 1, 4, 4) == 0);
            CHECK(realmrun_fog_explored(&rl->fog, 1, 4, 4) == explored);
            for (int i = 0; i < REALMRUN_STACK_POOL; i++)
                CHECK(i == caster_i || realmrun_stack_at_const(&rl->stacks, i) == NULL);
            realmrun_game_free(rl);
            free(rl);
            g->cities = sv_cities;
            dispeller_side[0] = 2;
            h_caster.spell_count = 1;
            g->heroes = &h_caster;
            g->hero_count = 1;
            g->hero_sides = caster_side;
        }
    }
    realmrun_session_free(&sess);
    cleanup_spell_scn(scn, dir);
    return 0;
}

int main(void)
{
    if (test_binary_parser_and_invariants() != 0) {
        return 1;
    }
    if (test_string_truncation_with_garbage() != 0) {
        return 1;
    }
    if (test_stem_and_spell_lst() != 0) {
        return 1;
    }
    if (test_hero_and_item_shared_decoder() != 0) {
        return 1;
    }
    if (test_cast_dispatch_and_clamps() != 0) {
        return 1;
    }
    if (test_w3cp_f05_ai_valuation() != 0) {
        return 1;
    }
    if (test_w3cp_f06_amplification_and_rescaling() != 0) {
        return 1;
    }
    if (test_w3cp_f05_f06_game_loop_wiring() != 0) {
        return 1;
    }
    if (test_group_flight_impassable_terrain() != 0) {
        return 1;
    }
    if (test_banish_pool_order() != 0) {
        return 1;
    }
    if (test_mana_regen_and_enchantments() != 0) {
        return 1;
    }
    printf("test_spell: all checks passed\n");
    return 0;
}
