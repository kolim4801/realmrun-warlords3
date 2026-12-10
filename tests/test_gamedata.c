/* SPDX-License-Identifier: GPL-3.0-or-later */
/* T-M5-05 audit item 2: game-data records loader + front-end attach tests.
 * Pure C11, synthetic fixtures written at test time (all-zero records of the
 * exact measured sizes — no game bytes). */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/codepatch.h"
#include "../src/core/frontend_session.h"
#include "../src/core/scenario.h"
#include "../src/core/gamedata.h"
#include "../src/core/vfs.h"

static void write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture setup failed: %s\n", path); exit(2); }
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

static void write_zeros(const char *dir, const char *sub, const char *name,
                        size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, sub);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/%s", dir, sub, name);
    uint8_t *buf = calloc(1, len ? len : 1);
    write_file(path, buf, len);
    free(buf);
}

static void put_u16le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0] = (uint8_t)(v & 0xFF);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void write_file_in(const char *dir, const char *name,
                          const void *buf, size_t len)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    write_file(path, buf, len);
}

/* Minimal synthetic scenario (MAP + one CITY + SIDES), the test_hud recipe. */
static void make_scenario(char *dir_out)
{
    char tmpl[] = "/tmp/realmrun-gd-scn-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) exit(2);
    strcpy(dir_out, dir);

    size_t mapfile = REALMRUN_MAP_HEADER + 8 * 8 * REALMRUN_MAP_CELL;
    uint8_t *map = calloc(1, mapfile);
    put_u16le(map, 0, 8);   /* width */
    put_u16le(map, 2, 8);   /* height */
    put_u16le(map, 4, 8);   /* stride */
    put_u16le(map, 6, 3);   /* log2 stride */
    put_u16le(map, 8, 64);  /* padded tile count */
    put_u16le(map, 10, REALMRUN_MAP_MINI_H);
    put_u16le(map, 12, REALMRUN_MAP_MINI_W);
    write_file_in(dir, "MAP.DAT", map, mapfile);
    free(map);

    uint8_t city[210];
    memset(city, 0, sizeof(city));
    city[0] = 1; /* one city */
    memcpy(city + 2, "Alpha", 5);
    put_u16le(city, 2 + 162, 1);
    put_u16le(city, 2 + 164, 1);
    city[2 + 166] = 1;   /* level */
    city[2 + 160] = 100; /* defence */
    city[2 + 167] = 5;   /* income */
    city[2 + 169] = 1;   /* owner side 1 */
    write_file_in(dir, "CITY.DAT", city, sizeof(city));

    uint8_t sides[4068];
    memset(sides, 0, sizeof(sides));
    sides[1 * 452] = 1; /* side 1 active (slot 0 unused like the hud fixture) */
    sides[2 * 452] = 1;
    write_file_in(dir, "SIDES.DAT", sides, sizeof(sides));
}

static void rm_tree(const char *dir, int subdirs)
{
    char path[1024];
    const char *subs[4] = {"ARMY", "HERO", "SPELL", "ITEMS"};
    const char *files[8] = {"MAP.DAT", "CITY.DAT", "SIDES.DAT", "Default.rul",
                            "ARMY/BAD.ARM", "ARMY/ORC.ARM", "ARMY/TROLL.ARM"};
    (void)subdirs;
    if (subdirs) {
        for (int i = 0; i < 4; i++) {
            snprintf(path, sizeof(path), "%s/%s", dir, subs[i]);
            rmdir(path);
        }
    }
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        unlink(path);
    }
    /* also best-effort the record files this test may create */
    const char *extra[6] = {"HERO/MAGE.HER", "SPELL/BOLT.SPL", "ITEMS/SWORD.ITM",
                            "HERO", "SPELL", "ITEMS"};
    for (size_t i = 0; i < sizeof(extra) / sizeof(extra[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, extra[i]);
        unlink(path);
        rmdir(path);
    }
    rmdir(dir);
}

int main(void)
{
    char data[1024], scn[1024];
    {
        char tmpl[] = "/tmp/realmrun-gd-data-XXXXXX";
        char *dd = mkdtemp(tmpl);
        CHECK(dd != NULL);
        if (!dd) exit(2);
        strcpy(data, dd);
    }

    /* --- fixtures + VFS index iteration API --------------------------- */
    write_zeros(data, "ARMY", "ORC.ARM", 252);
    write_zeros(data, "ARMY", "TROLL.ARM", 252);
    write_zeros(data, "HERO", "MAGE.HER", 1380);
    write_zeros(data, "SPELL", "BOLT.SPL", 210);
    write_zeros(data, "ITEMS", "SWORD.ITM", 216);
    {
        char path[1024];
        snprintf(path, sizeof(path), "%s/ARMY/BAD.ARM", data);
        write_file(path, "short", 5); /* corrupt: parse fails -> skipped */
        snprintf(path, sizeof(path), "%s/Default.rul", data);
        write_file(path, "[COMBAT]\n// synthetic\n", 21);
    }
    realmrun_vfs *vfs = NULL;
    CHECK(realmrun_vfs_open(&vfs, data, NULL, NULL) == REALMRUN_OK);
    size_t n = realmrun_vfs_entry_count(vfs);
    CHECK(n == 7); /* 5 records + BAD.ARM + Default.rul */
    CHECK(realmrun_vfs_entry_count(NULL) == 0);
    char req[256];
    CHECK(realmrun_vfs_entry(vfs, n, req, sizeof(req)) == REALMRUN_E_INVALID);
    CHECK(realmrun_vfs_entry(vfs, 0, NULL, 4) == REALMRUN_E_INVALID);
    int seen_orc = 0, seen_troll = 0, seen_mage = 0;
    for (size_t i = 0; i < n; i++) {
        CHECK(realmrun_vfs_entry(vfs, i, req, sizeof(req)) == REALMRUN_OK);
        if (strcmp(req, "army/orc.arm") == 0) seen_orc = 1;
        if (strcmp(req, "army/troll.arm") == 0) seen_troll = 1;
        if (strcmp(req, "hero/mage.her") == 0) seen_mage = 1;
    }
    CHECK(seen_orc && seen_troll && seen_mage);

    /* --- loader: counts, stems, lenient skips ------------------------ */
    realmrun_gamedata gd;
    CHECK(realmrun_gamedata_load(NULL, vfs, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_gamedata_load(&gd, NULL, NULL) == REALMRUN_E_INVALID);
    CHECK(realmrun_gamedata_load(&gd, vfs, "Default.rul") == REALMRUN_OK);
    CHECK(gd.loaded == 1);
    CHECK(gd.arm_count == 2);
    CHECK(gd.arm_skipped == 1);
    CHECK(gd.her_count == 1 && gd.her_skipped == 0);
    CHECK(gd.spl_count == 1 && gd.spl_skipped == 0);
    CHECK(gd.itm_count == 1 && gd.itm_skipped == 0);
    CHECK(strcmp(gd.arm_stems[0], "orc") == 0 || strcmp(gd.arm_stems[1], "orc") == 0);
    CHECK(strcmp(gd.her_stems[0], "mage") == 0);
    CHECK(strcmp(gd.spl_stems[0], "bolt") == 0);
    CHECK(strcmp(gd.itm_stems[0], "sword") == 0);
    CHECK(gd.has_rules == 1);
    CHECK(strcmp(realmrun_gamedata_spl_stem(&gd, 0), "bolt") == 0);
    CHECK(strcmp(realmrun_gamedata_spl_stem(&gd, 1), "") == 0);
    CHECK(strcmp(realmrun_gamedata_spl_stem(NULL, 0), "") == 0);

    /* rules_name NULL => no rules; a missing rules file keeps placeholders */
    realmrun_gamedata gd2;
    CHECK(realmrun_gamedata_load(&gd2, vfs, NULL) == REALMRUN_OK);
    CHECK(gd2.has_rules == 0);
    CHECK(realmrun_gamedata_load(&gd2, vfs, "NoSuch.rul") == REALMRUN_OK);
    CHECK(gd2.has_rules == 0);

    /* --- attach: pool pointers + F-12 gate ---------------------------- */
    realmrun_codepatch cp;
    realmrun_codepatch_defaults(&cp); /* F-12 on in the shipped defaults */
    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    realmrun_gamedata_cfg(&gd, &cfg, &cp);
    CHECK(cfg.arms == gd.arms && cfg.arm_count == 2);
    CHECK(cfg.her_records == gd.hers && cfg.her_count == 1);
    CHECK(cfg.itm_records == gd.itms && cfg.itm_count == 1);
    CHECK(cfg.spells == gd.spls && cfg.spell_count == 1);
    /* The game consumes spell_stems as an ARRAY OF POINTERS (ai.c reads
     * spell_stems[i]); a char[][N] reinterpreted as const char** would alias
     * wrongly, so the attach must hand over the pointer view — and reading it
     * back through the config must return the real stem strings. */
    CHECK(cfg.spell_stems == gd.spl_stem_ptrs);
    CHECK(cfg.spell_stems != NULL && cfg.spell_stems[0] != NULL);
    CHECK(strcmp(cfg.spell_stems[0], "bolt") == 0);
    CHECK(gd.spl_count < REALMRUN_GAMEDATA_SPLS_MAX
              ? gd.spl_stem_ptrs[gd.spl_count] == NULL
              : 1);
    CHECK(cfg.rules == &gd.rules);
    CHECK(cfg.strong_neutrals == 1);

    realmrun_codepatch off;
    realmrun_codepatch_defaults(&off);
    off.master = 0;
    realmrun_gamedata_cfg(&gd, &cfg, &off);
    CHECK(cfg.strong_neutrals == 0);
    realmrun_gamedata_cfg(&gd, &cfg, NULL);
    CHECK(cfg.strong_neutrals == 0);

    /* An unloaded gd attaches nothing but still refreshes the gate. */
    realmrun_gamedata empty;
    memset(&empty, 0, sizeof(empty));
    memset(&cfg, 0, sizeof(cfg));
    realmrun_gamedata_cfg(&empty, &cfg, &cp);
    CHECK(cfg.arms == NULL && cfg.spells == NULL && cfg.rules == NULL);
    CHECK(cfg.strong_neutrals == 0);
    realmrun_gamedata_cfg(NULL, &cfg, &cp);
    CHECK(cfg.strong_neutrals == 0);
    realmrun_gamedata_cfg(&gd, NULL, &cp); /* NULL cfg: no-op */

    /* --- front-end attach smoke (audit item 2 wiring) ----------------- */
    make_scenario(scn);
    {
        realmrun_frontend_opts fopts;
        memset(&fopts, 0, sizeof(fopts));
        fopts.scenario_dir = scn;
        fopts.seed = 7;
        fopts.data_dir = data;
        fopts.rules_name = "Default.rul";
        realmrun_frontend_session fs;
        memset(&fs, 0, sizeof(fs));
        CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
        CHECK(fs.gamedata != NULL); /* heap pool attached */
        CHECK(fs.session.game.arms == fs.gamedata->arms);
        CHECK(fs.session.game.arm_count == 2);
        CHECK(fs.session.game.her_count == 1);
        CHECK(fs.session.game.spell_count == 1);
        CHECK(fs.session.game.rules == &fs.gamedata->rules);
        CHECK(fs.session.game.strong_neutrals == 1); /* F-12 live */
        realmrun_frontend_session_close(&fs);
        CHECK(fs.data_vfs == NULL); /* close zeroed the handle */
        CHECK(fs.gamedata == NULL);
    }
    /* Without data_dir the placeholders stay (byte-unchanged old behaviour). */
    {
        realmrun_frontend_opts fopts;
        memset(&fopts, 0, sizeof(fopts));
        fopts.scenario_dir = scn;
        fopts.seed = 7;
        realmrun_frontend_session fs;
        memset(&fs, 0, sizeof(fs));
        CHECK(realmrun_frontend_session_open(&fs, &fopts) == REALMRUN_OK);
        CHECK(fs.session.game.arms == NULL);
        CHECK(fs.session.game.arm_count == 0);
        CHECK(fs.session.game.strong_neutrals == 0);
        realmrun_frontend_session_close(&fs);
    }

    realmrun_vfs_close(vfs);
    rm_tree(data, 1);
    rm_tree(scn, 0);
    TEST_EXIT();
}
