/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "../src/core/records.h"

/* Writes an ASCII string + a single NUL terminator at `off`, leaving whatever
 * (garbage) bytes were there after the terminator untouched. */
static void put_str(uint8_t *buf, size_t off, const char *s)
{
    size_t n = strlen(s);
    memcpy(buf + off, s, n);
    buf[off + n] = 0x00;
}

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

int main(void)
{
    /* ---- FLG: 7-char name, garbage in the trailing terminator slot ---- */
    {
        uint8_t buf[REALMRUN_FLG_SIZE];
        memset(buf, 0xAA, sizeof(buf)); /* uninitialised-tail simulation */
        put_str(buf, 0, "REDFLAG");     /* 7 chars, NUL at index 7 */
        /* index 8 stays 0xAA: the "garbage after the implicit terminator" case */

        realmrun_flg r;
        realmrun_err e = realmrun_flg_read(buf, sizeof(buf), &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(strcmp(r.basename, "REDFLAG") == 0);
            CHECK(r.raw_len == REALMRUN_FLG_SIZE);
            size_t rl = 0;
            const uint8_t *raw = realmrun_flg_raw(&r, &rl);
            CHECK(rl == REALMRUN_FLG_SIZE);
            CHECK(raw[8] == 0xAA); /* post-NUL garbage retained verbatim */
        }
    }

    /* ---- FLG: full 8-char name, terminator exactly at the slot end ---- */
    {
        uint8_t buf[REALMRUN_FLG_SIZE];
        memcpy(buf, "ABCDEFGH", 8);
        buf[8] = 0x00;
        realmrun_flg r;
        CHECK(realmrun_flg_read(buf, sizeof(buf), &r) == REALMRUN_OK);
        CHECK(strcmp(r.basename, "ABCDEFGH") == 0);
    }

    /* ---- FLG: wrong sizes ---- */
    {
        uint8_t buf[16] = {0};
        realmrun_flg r;
        CHECK(realmrun_flg_read(buf, 8, &r) == REALMRUN_E_TRUNCATED);  /* short */
        CHECK(realmrun_flg_read(buf, 10, &r) == REALMRUN_E_INVALID);   /* long */
        CHECK(realmrun_flg_read(NULL, 9, &r) == REALMRUN_E_INVALID);
    }

    /* ---- CIT: 4 level names, each followed by garbage within its 20-B slot ---- */
    {
        uint8_t buf[REALMRUN_CIT_SIZE];
        memset(buf, 0xAA, sizeof(buf));
        put_str(buf, 0x00, "Ruin");
        put_str(buf, 0x14, "Village");
        put_str(buf, 0x28, "Town");
        put_str(buf, 0x3c, "City");

        realmrun_cit r;
        realmrun_err e = realmrun_cit_read(buf, sizeof(buf), &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(strcmp(r.levels[0], "Ruin") == 0);
            CHECK(strcmp(r.levels[1], "Village") == 0);
            CHECK(strcmp(r.levels[2], "Town") == 0);
            CHECK(strcmp(r.levels[3], "City") == 0);
            /* the garbage after each name must not have leaked into the string */
            CHECK(strlen(r.levels[0]) == 4);
        }
        CHECK(realmrun_cit_read(buf, REALMRUN_CIT_SIZE - 1, &r) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_cit_read(buf, REALMRUN_CIT_SIZE + 1, &r) == REALMRUN_E_INVALID);
    }

    /* ---- ARM: name/id/strings/stats, garbage tails ---- */
    {
        uint8_t buf[REALMRUN_ARM_SIZE];
        memset(buf, 0xAA, sizeof(buf));
        put_str(buf, 0x00, "Pikemen");
        put_str(buf, 0x10, "A line of pikes.");
        put_str(buf, 0x90, "pike");
        for (int i = 0; i < REALMRUN_ARM_STATS; i++) buf[0x99 + i] = (uint8_t)(i + 1);
        put_str(buf, 0xa0, "Human");
        put_str(buf, 0xb2, "Fly");
        put_str(buf, 0xd6, "City");

        realmrun_arm r;
        realmrun_err e = realmrun_arm_read(buf, sizeof(buf), &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(strcmp(r.name, "Pikemen") == 0);
            CHECK(strcmp(r.description, "A line of pikes.") == 0);
            CHECK(strcmp(r.id, "pike") == 0);
            CHECK(strcmp(r.type_name, "Human") == 0);
            CHECK(strcmp(r.ability_name, "Fly") == 0);
            CHECK(strcmp(r.placement_name, "City") == 0);
            for (int i = 0; i < REALMRUN_ARM_STATS; i++) CHECK(r.stats[i] == (uint8_t)(i + 1));
            size_t rl = 0;
            const uint8_t *raw = realmrun_arm_raw(&r, &rl);
            CHECK(rl == REALMRUN_ARM_SIZE);
            CHECK(raw[REALMRUN_ARM_SIZE - 1] == 0xAA); /* reserved tail retained */
        }
        CHECK(realmrun_arm_read(buf, REALMRUN_ARM_SIZE - 2, &r) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_arm_read(buf, REALMRUN_ARM_SIZE + 2, &r) == REALMRUN_E_INVALID);
    }

    /* ---- ITM: 216 and 218 variants both accepted; value field; garbage ---- */
    {
        uint8_t buf[REALMRUN_ITM_SIZE_MAX];
        memset(buf, 0xAA, sizeof(buf));
        put_str(buf, 0x00, "Ring of Power");
        put_str(buf, 0x20, "Boosts strength.");
        put_str(buf, 0xa0, "ring01");
        put_u16le(buf, 0xb4, 2500);

        realmrun_itm r;
        /* 216-byte form */
        realmrun_err e = realmrun_itm_read(buf, REALMRUN_ITM_SIZE_MIN, &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(strcmp(r.name, "Ring of Power") == 0);
            CHECK(strcmp(r.description, "Boosts strength.") == 0);
            CHECK(strcmp(r.id, "ring01") == 0);
            CHECK(r.value == 2500);
            CHECK(r.raw_len == REALMRUN_ITM_SIZE_MIN);
        }
        /* 218-byte form: two extra trailing bytes retained, fields identical */
        e = realmrun_itm_read(buf, REALMRUN_ITM_SIZE_MAX, &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(r.value == 2500);
            CHECK(r.raw_len == REALMRUN_ITM_SIZE_MAX);
            size_t rl = 0;
            const uint8_t *raw = realmrun_itm_raw(&r, &rl);
            CHECK(rl == REALMRUN_ITM_SIZE_MAX);
            CHECK(raw[REALMRUN_ITM_SIZE_MAX - 1] == 0xAA);
        }
        /* 217-byte form (one trailing byte) also tolerated */
        CHECK(realmrun_itm_read(buf, REALMRUN_ITM_SIZE_MIN + 1, &r) == REALMRUN_OK);
        /* below 216 -> truncated, above 218 -> invalid */
        CHECK(realmrun_itm_read(buf, REALMRUN_ITM_SIZE_MIN - 1, &r) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_itm_read(buf, REALMRUN_ITM_SIZE_MAX + 1, &r) == REALMRUN_E_INVALID);
    }

    /* ---- PGS: header u16s, side name, 20 basenames with garbage tails ---- */
    {
        uint8_t buf[REALMRUN_PGS_SIZE];
        memset(buf, 0xAA, sizeof(buf));
        for (int i = 0; i < REALMRUN_PGS_HEADER_U16; i++)
            put_u16le(buf, (size_t)i * 2, (uint16_t)(i + 100));
        put_str(buf, 0x0e, "Sirians");
        for (int i = 0; i < REALMRUN_PGS_BASENAMES; i++) {
            char name[9];
            snprintf(name, sizeof(name), "unit%02d", i);
            put_str(buf, 0x2e + (size_t)i * REALMRUN_PGS_BASENAME_SLOT, name);
        }

        realmrun_pgs r;
        realmrun_err e = realmrun_pgs_read(buf, sizeof(buf), &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(strcmp(r.side_name, "Sirians") == 0);
            for (int i = 0; i < REALMRUN_PGS_HEADER_U16; i++)
                CHECK(r.header[i] == (uint16_t)(i + 100));
            CHECK(strcmp(r.basenames[0], "unit00") == 0);
            CHECK(strcmp(r.basenames[19], "unit19") == 0);
        }
        CHECK(realmrun_pgs_read(buf, REALMRUN_PGS_SIZE - 1, &r) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_pgs_read(buf, REALMRUN_PGS_SIZE + 1, &r) == REALMRUN_E_INVALID);
    }

    /* ---- HER: class names + id variants ---- */
    {
        uint8_t buf[REALMRUN_HER_SIZE];
        memset(buf, 0xAA, sizeof(buf));
        put_str(buf, 0x00, "Wizard");
        put_str(buf, 0x20, "Wizard");
        put_str(buf, 0x40, "A caster of spells.");
        put_str(buf, 0xc0, "wiz");
        put_str(buf, 0xc9, "wizM");
        put_str(buf, 0xd2, "wizF");
        CHECK(REALMRUN_HER_OFF_BASE_STR == 0xdc);
        CHECK(REALMRUN_HER_OFF_BASE_MOVE == 0xdd);
        CHECK(REALMRUN_HER_OFF_BASE_SIGHT == 0xdf);
        CHECK(REALMRUN_HER_OFF_TERRAIN == 0xe0);
        buf[REALMRUN_HER_OFF_BASE_STR] = 5;
        buf[REALMRUN_HER_OFF_BASE_MOVE] = 22;
        buf[REALMRUN_HER_OFF_BASE_SIGHT] = 4;
        put_str(buf, REALMRUN_HER_OFF_TERRAIN, "None");

        char terrain[sizeof("None") + 1];
        CHECK(realmrun_her_base_str(NULL) == 0);
        CHECK(realmrun_her_base_move(NULL) == 0);
        CHECK(realmrun_her_base_sight(NULL) == 0);
        terrain[0] = 'x';
        const char *tr = realmrun_her_terrain(NULL, terrain, sizeof(terrain));
        CHECK(tr != NULL && strcmp(tr, "") == 0);
        CHECK(terrain[0] == '\0');

        realmrun_her r;
        realmrun_err e = realmrun_her_read(buf, sizeof(buf), &r);
        CHECK(e == REALMRUN_OK);
        if (e == REALMRUN_OK) {
            CHECK(strcmp(r.class_name, "Wizard") == 0);
            CHECK(strcmp(r.class_name2, "Wizard") == 0);
            CHECK(strcmp(r.description, "A caster of spells.") == 0);
            CHECK(strcmp(r.id, "wiz") == 0);
            CHECK(strcmp(r.id_male, "wizM") == 0);
            CHECK(strcmp(r.id_female, "wizF") == 0);
            CHECK(realmrun_her_base_str(&r) == 5);
            CHECK(realmrun_her_base_move(&r) == 22);
            CHECK(realmrun_her_base_sight(&r) == 4);
            CHECK(realmrun_her_terrain(&r, terrain, sizeof(terrain)) == terrain);
            CHECK(memchr(terrain, '\0', sizeof(terrain)) != NULL && strcmp(terrain, "None") == 0);
            CHECK(realmrun_her_terrain(&r, terrain, 3) == terrain);
            CHECK(memchr(terrain, '\0', 3) != NULL && strcmp(terrain, "No") == 0);
            tr = realmrun_her_terrain(&r, NULL, sizeof(terrain));
            CHECK(tr != NULL && strcmp(tr, "") == 0);
            tr = realmrun_her_terrain(&r, terrain, 0);
            CHECK(tr != NULL && strcmp(tr, "") == 0);
            size_t rl = 0;
            const uint8_t *raw = realmrun_her_raw(&r, &rl);
            CHECK(rl == REALMRUN_HER_SIZE);
            CHECK(raw[REALMRUN_HER_SIZE - 1] == 0xAA); /* opaque table bytes retained */
        }
        CHECK(realmrun_her_read(buf, REALMRUN_HER_SIZE - 1, &r) == REALMRUN_E_TRUNCATED);
        CHECK(realmrun_her_read(buf, REALMRUN_HER_SIZE + 1, &r) == REALMRUN_E_INVALID);
    }

    TEST_EXIT();
}
