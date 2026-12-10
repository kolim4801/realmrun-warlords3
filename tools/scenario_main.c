/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
/* realmrun-scn DIR - open a Warlords III scenario directory and print the map
 * dimensions, placement counts, active side count, per-file presence and
 * validation status. No SDL2; resolves files through the case-insensitive VFS
 * (T-M4-02). Meant for the owner's L2 conformance runs over real scenario
 * directories ("counts match"). */
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../src/core/ai.h"
#include "../src/core/error.h"
#include "../src/core/game.h"
#include "../src/core/movement.h"
#include "../src/core/preset.h"
#include "../src/core/gamedata.h"
#include "../src/core/randmap.h"
#include "../src/core/scenario.h"
#include "../src/core/session.h"

static const char *status_text(const realmrun_scenario *scn, realmrun_scn_file f)
{
    if (!realmrun_scenario_present(scn, f)) return "absent";
    realmrun_err e = realmrun_scenario_status(scn, f);
    return e == REALMRUN_OK ? "ok" : realmrun_strerror(e);
}

static int dump_scenario(const char *dir)
{
    realmrun_scenario *scn = NULL;
    realmrun_err e = realmrun_scenario_open(&scn, dir);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: cannot open '%s': %s\n", dir, realmrun_strerror(e));
        return 1;
    }

    const realmrun_map *m = realmrun_scenario_map(scn);
    printf("%s:\n", dir);
    printf("  map            %u x %u tiles (rowStride %u, %u in-map tiles)\n",
           m->width, m->height, m->row_stride, (unsigned)m->width * m->height);

    const realmrun_placement_table *cities = realmrun_scenario_cities(scn);
    const realmrun_placement_table *ruins = realmrun_scenario_ruins(scn);
    const realmrun_placement_table *sites = realmrun_scenario_sites(scn);
    const realmrun_sides *sides = realmrun_scenario_sides(scn);

    if (cities) printf("  cities         %u\n", cities->count);
    else        printf("  cities         (CITY.DAT %s)\n", status_text(scn, REALMRUN_SCN_CITY));
    if (ruins)  printf("  ruins          %u\n", ruins->count);
    else        printf("  ruins          (RUIN.DAT %s)\n", status_text(scn, REALMRUN_SCN_RUIN));
    if (sites)  printf("  sites          %u\n", sites->count);
    else        printf("  sites          (SITE.DAT %s)\n", status_text(scn, REALMRUN_SCN_SITE));
    if (sides)  printf("  sides (active) %d\n", realmrun_sides_active_count(sides));
    else        printf("  sides (active) (SIDES.DAT %s)\n", status_text(scn, REALMRUN_SCN_SIDES));

    printf("  files:\n");
    int all_required_ok = 1;
    for (int i = 0; i < REALMRUN_SCN_FILE_COUNT; i++) {
        realmrun_scn_file f = (realmrun_scn_file)i;
        printf("    %-13s %s\n", realmrun_scenario_file_name(f), status_text(scn, f));
        /* Optional files (AREA/WORLD) absent is fine; everything present must
         * have validated for an overall "counts match". */
        if (realmrun_scenario_present(scn, f) &&
            realmrun_scenario_status(scn, f) != REALMRUN_OK)
            all_required_ok = 0;
    }

    printf("  validation: %s\n", all_required_ok ? "counts match" : "MISMATCH");
    realmrun_scenario_close(scn);
    return all_required_ok ? 0 : 1;
}

static int parse_move_type(const char *s, realmrun_move_type *out)
{
    if (!s || !strcmp(s, "land"))                      { *out = REALMRUN_MOVE_LAND;   return 1; }
    if (!strcmp(s, "naval") || !strcmp(s, "swim"))     { *out = REALMRUN_MOVE_NAVAL;  return 1; }
    if (!strcmp(s, "flying") || !strcmp(s, "fly"))     { *out = REALMRUN_MOVE_FLYING; return 1; }
    return 0;
}

/* Headless path query over a scenario map: least-cost route for a move type,
 * using the NEUTRAL placeholder cost table (the original per-terrain cost cells
 * stay (?) in S-M4-01d, so this is a reachability/structure check, not L3
 * parity). Prints the tile sequence and total cost. */
static int run_path(const char *dir, unsigned x1, unsigned y1,
                    unsigned x2, unsigned y2, realmrun_move_type mt)
{
    realmrun_scenario *scn = NULL;
    realmrun_err e = realmrun_scenario_open(&scn, dir);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: cannot open '%s': %s\n", dir, realmrun_strerror(e));
        return 1;
    }
    const realmrun_map *m = realmrun_scenario_map(scn);
    size_t cells = (size_t)m->width * m->height;
    realmrun_point *path = cells ? malloc(cells * sizeof(*path)) : NULL;
    if (cells && !path) {
        fprintf(stderr, "realmrun-scn: out of memory\n");
        realmrun_scenario_close(scn);
        return 1;
    }

    realmrun_move_cost_table costs;
    realmrun_move_cost_table_neutral(&costs);

    size_t len = 0;
    uint32_t cost = 0;
    e = realmrun_path_find(m, &costs, mt, x1, y1, x2, y2, 0, path, cells, &len, &cost);
    if (e == REALMRUN_OK) {
        printf("path (%u,%u)->(%u,%u) %s: %zu tiles, cost %u (neutral placeholder costs)\n",
               x1, y1, x2, y2,
               mt == REALMRUN_MOVE_LAND ? "land" : mt == REALMRUN_MOVE_NAVAL ? "naval" : "flying",
               len, cost);
        for (size_t i = 0; i < len; i++) printf("  %u,%u\n", path[i].x, path[i].y);
    } else if (e == REALMRUN_E_NOT_FOUND) {
        printf("path (%u,%u)->(%u,%u): unreachable\n", x1, y1, x2, y2);
    } else {
        fprintf(stderr, "realmrun-scn: path error: %s\n", realmrun_strerror(e));
    }
    free(path);
    realmrun_scenario_close(scn);
    return e == REALMRUN_OK ? 0 : 1;
}

/* 1 if `s` looks like an option (starts "--"), so it must not be swallowed as the
 * value of a preceding --ai-sides / --ai-difficulty. */
static int looks_like_option(const char *s)
{
    return s && s[0] == '-' && s[1] == '-';
}

/* Parse a whole token as a base-10 long: the entire string must be consumed and
 * no overflow. Returns 1 and stores the value on success, 0 on empty/garbage. */
static int parse_long_full(const char *s, long *out)
{
    if (!s || !*s) return 0;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return 0;
    *out = v;
    return 1;
}

/* Parse a comma-separated side list ("1,3,4") into a bitmask over side ids
 * 1..REALMRUN_GAME_MAX_SIDES-1. Every element is validated as a whole token and
 * range-checked; any garbage, out-of-range id, empty list or stray/trailing comma
 * fails. Returns 1 and stores the mask on success, 0 on any invalid input. */
static int parse_ai_sides(const char *list, unsigned *out_mask)
{
    unsigned mask = 0;
    if (!list || !*list) return 0;
    const char *p = list;
    while (*p) {
        errno = 0;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p || errno != 0) return 0;              /* no digit / overflow */
        if (v < 1 || v >= REALMRUN_GAME_MAX_SIDES) return 0; /* id out of range */
        mask |= (1u << v);
        p = end;
        if (*p == ',') { p++; if (!*p) return 0; }         /* reject trailing comma */
        else if (*p != '\0') return 0;                     /* garbage after the id */
    }
    *out_mask = mask;
    return 1;
}

static int save_session(const realmrun_session *session, const char *path)
{
    size_t cap = realmrun_session_save_size(session), len = 0;
    uint8_t *blob = cap ? malloc(cap) : NULL;
    if (!blob || realmrun_session_save(session, blob, cap, &len) != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: cannot serialize session\n");
        free(blob);
        return 1;
    }
    FILE *f = fopen(path, "wb");
    int failed = !f;
    if (f) {
        if (fwrite(blob, 1, len, f) != len) failed = 1;
        if (fclose(f) != 0) failed = 1;
    }
    free(blob);
    if (failed) fprintf(stderr, "realmrun-scn: cannot write save '%s'\n", path);
    return failed;
}

/* Reject a save blob bigger than this before even attempting to read it
 * (T-M6-04e): a resume file is caller/user-supplied input, not engine output. */
#define REALMRUN_SCN_LOAD_MAX_BYTES ((size_t)16 * 1024 * 1024)

/* Read `path` fully (bounded REALMRUN_SCN_LOAD_MAX_BYTES) and restore it into
 * `session` via realmrun_session_load; `patch` is caller storage that must
 * outlive the session (session_load may borrow it for a restored codepatch
 * config). Any read/size/load failure prints to stderr and returns nonzero;
 * the session is left as realmrun_session_load leaves it on error (unchanged). */
static int load_session(realmrun_session *session, const realmrun_map *map,
                        const realmrun_game_config *cfg, realmrun_codepatch *patch,
                        const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "realmrun-scn: cannot read save '%s'\n", path);
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        fprintf(stderr, "realmrun-scn: cannot read save '%s'\n", path);
        return 1;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        fprintf(stderr, "realmrun-scn: cannot read save '%s'\n", path);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        fprintf(stderr, "realmrun-scn: cannot read save '%s'\n", path);
        return 1;
    }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        fprintf(stderr, "realmrun-scn: cannot read save '%s'\n", path);
        return 1;
    }
    if ((size_t)size > REALMRUN_SCN_LOAD_MAX_BYTES) {
        fclose(f);
        fprintf(stderr, "realmrun-scn: save '%s' is too large (> %zu bytes)\n",
                path, REALMRUN_SCN_LOAD_MAX_BYTES);
        return 1;
    }
    uint8_t *blob = (size_t)size ? malloc((size_t)size) : NULL;
    if ((size_t)size && !blob) {
        fclose(f);
        fprintf(stderr, "realmrun-scn: out of memory\n");
        return 1;
    }
    size_t got = (size_t)size ? fread(blob, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) {
        free(blob);
        fprintf(stderr, "realmrun-scn: cannot read save '%s'\n", path);
        return 1;
    }
    realmrun_err e = realmrun_session_load(session, blob, (size_t)size, map, cfg, patch);
    free(blob);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: cannot load save '%s': %s\n", path, realmrun_strerror(e));
        return 1;
    }
    return 0;
}

/* Read a whole file into a malloc'd buffer (the tool may use the heap; the
 * preset reader itself does not). Returns 0 on success. */
static int read_whole_file(const char *path, char **out_data, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return -1; }
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return -1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long size = ftell(f);
    if (size < 0 || (size_t)size > (4u * 1024u * 1024u) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) { free(buf); return -1; }
    *out_data = buf;
    *out_len = (size_t)size;
    return 0;
}

static int load_preset_file(const char *path, realmrun_preset *out)
{
    char *data = NULL;
    size_t len = 0;
    if (read_whole_file(path, &data, &len) != 0) {
        fprintf(stderr, "realmrun-scn: cannot read preset '%s'\n", path);
        return 1;
    }

    realmrun_preset_error err;
    realmrun_err e = realmrun_preset_parse(data, len, out, &err);
    free(data);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: preset error");
        if (err.line > 0) fprintf(stderr, " at line %d", err.line);
        fprintf(stderr, ": %s\n", err.message[0] ? err.message : realmrun_strerror(e));
        return 1;
    }

    /* Unknown keys: warn but continue. */
    if (out->warn_count > 0) {
        for (int i = 0; i < out->warn_stored; i++)
            fprintf(stderr, "realmrun-scn: warning: unknown preset key '%s'\n", out->warn[i]);
        if (out->warn_count > out->warn_stored)
            fprintf(stderr, "realmrun-scn: warning: %d more unknown key(s)\n",
                    out->warn_count - out->warn_stored);
    }
    return 0;
}

/* Headless turn-loop simulation (T-M4-05 + T-M6-03a). With no AI sides each side
 * just ends its turn (income, production delivery, turn order, victory under the
 * NEUTRAL placeholder production costs). Sides in `ai_mask` instead play
 * themselves with realmrun's own baseline AI (T-M6-03a, difficulty `ai_diff`,
 * neutral placeholder movement costs) between begin- and end-turn; their per-turn
 * action count is appended to the summary line. `n` = side-turns. `load_path`
 * (T-M6-04e, requires diplomacy) resumes the session from a prior --save blob
 * right after session_init, before the turn loop runs; `load_path` and
 * `save_path` may name the same file. `preset_path` (12-wire3a) overrides the
 * default codepatch configuration when starting a simulation. `data_dir` +
 * `rules_name` (T-M5-05 audit item 2) attach the user's own ARMY/HERO/SPELL/
 * ITEMS records and one .rul over a VFS so the W3CP-wired behaviours run on
 * real data (gamedata.h; best-effort, missing files keep placeholders). */
static int run_turns(const char *dir, int n, unsigned ai_mask, int ai_diff,
                     int diplomacy, const char *save_path, const char *load_path,
                     const char *preset_path, const char *data_dir,
                     const char *rules_name)
{
    realmrun_codepatch patch;
    if (preset_path) {
        realmrun_preset p;
        if (load_preset_file(preset_path, &p) != 0)
            return 1;
        realmrun_preset_codepatch(&p, &patch);
    } else {
        realmrun_codepatch_defaults(&patch);
    }

    realmrun_scenario *scn = NULL;
    realmrun_err e = realmrun_scenario_open(&scn, dir);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: cannot open '%s': %s\n", dir, realmrun_strerror(e));
        return 1;
    }

    realmrun_session *session = diplomacy ? calloc(1, sizeof(*session)) : NULL;
    realmrun_game *g = diplomacy ? (session ? &session->game : NULL) : calloc(1, sizeof(*g));
    if (!g) { realmrun_scenario_close(scn); return 1; }

    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 1;
    cfg.start_treasury = 100; /* placeholder starting gold (not an original value) */
    cfg.codepatch = &patch;
    /* cfg.lookup NULL => neutral placeholder production; cfg.victory NULL => last-side */

    /* --data DIR [--rules NAME] (T-M5-05 audit item 2): attach the user's own
     * record pools + rules so the W3CP-wired paths (F-11/F-12/F-05/F-06/F-07/
     * F-20) run on real data; both outlive the game below. */
    realmrun_vfs *data_vfs = NULL;
    realmrun_gamedata gd;
    memset(&gd, 0, sizeof(gd));
    if (data_dir) {
        if (realmrun_vfs_open(&data_vfs, data_dir, NULL, NULL) == REALMRUN_OK) {
            (void)realmrun_gamedata_load(&gd, data_vfs, rules_name);
            printf("  data: %zu ARM, %zu HER, %zu SPL, %zu ITM, rules %s\n",
                   gd.arm_count, gd.her_count, gd.spl_count, gd.itm_count,
                   gd.has_rules ? "loaded" : "placeholder");
        } else {
            fprintf(stderr, "realmrun-scn: --data: cannot index '%s'\n", data_dir);
        }
    }
    realmrun_gamedata_cfg(&gd, &cfg, &patch);

    e = diplomacy ? realmrun_session_init(session, scn, &cfg)
                  : realmrun_game_init(g, scn, &cfg);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-scn: cannot start game: %s\n", realmrun_strerror(e));
        if (data_vfs) realmrun_vfs_close(data_vfs);
        if (diplomacy) free(session);
        else free(g);
        realmrun_scenario_close(scn);
        return 1;
    }

    /* --load (T-M6-04e): resume from a prior --save blob before any turn runs.
     * `patch` outlives the session below (freed only at the end of this
     * function), as realmrun_session_load requires when it restores a saved
     * codepatch config into caller storage. */
    if (load_path && load_session(session, realmrun_scenario_map(scn), &cfg, &patch, load_path) != 0) {
        realmrun_session_free(session);
        free(session);
        realmrun_scenario_close(scn);
        if (data_vfs) realmrun_vfs_close(data_vfs); /* leak fix: --load path */
        return 1;
    }

    /* One path scratch for every AI turn, allocated once here (a tool may use the
     * heap) and sized for the map and the neutral placeholder costs the AI uses
     * over all move types, so the shipped AI turns themselves allocate nothing.
     * If sizing/allocation fails the AI falls back to its own allocating finder. */
    realmrun_path_scratch sc = { NULL, 0 };
    if (ai_mask && g->map) {
        realmrun_move_cost_table neutral;
        realmrun_move_cost_table_neutral(&neutral);
        uint32_t ms = 0;
        for (int mt = 0; mt < REALMRUN_MOVE_TYPE_COUNT; mt++) {
            uint32_t v = realmrun_move_cost_table_max_step(&neutral, (realmrun_move_type)mt);
            if (v > ms) ms = v;
        }
        size_t cells = (size_t)g->map->width * g->map->height;
        size_t need = realmrun_path_scratch_bytes(cells, ms);
        void *buf = need ? malloc(need) : NULL;
        if (buf) { sc.buf = buf; sc.size = need; }
    }

    printf("%s: headless simulation, %d side-turns (neutral placeholder production%s)\n",
           dir, n, ai_mask ? ", AI sides play themselves" : "");
    int winner = -1;
    for (int step = 0; step < n && winner < 0 && g->current >= 0; step++) {
        realmrun_game_begin_turn(g);
        int side = g->current;
        int is_ai = (side >= 1 && side < REALMRUN_GAME_MAX_SIDES) && (ai_mask & (1u << side));
        realmrun_ai_report rep;
        memset(&rep, 0, sizeof(rep));
        if (is_ai) {
            /* neutral placeholder costs; the shared scratch keeps the turn heap-free */
            if (diplomacy) {
                realmrun_session_ai_turn(session, ai_diff, NULL, sc.buf ? &sc : NULL, &rep);
            } else {
                realmrun_ai_config ai = {0};
                ai.difficulty = ai_diff;
                ai.path_scratch = sc.buf ? &sc : NULL;
                realmrun_ai_take_turn(g, side, &ai, &g->rng, &rep);
            }
        }
        printf("  round %d side %d: treasury %d, cities %d, stacks %d",
               g->turn, side, g->sides[side].treasury,
               realmrun_game_side_city_count(g, side),
               realmrun_game_side_stack_count(g, side));
        if (is_ai)
            printf(", ai_actions %d (prod %d, moved %d, captured %d, blocked %d, attacks %d)",
                   realmrun_ai_report_actions(&rep), rep.production_selected,
                   rep.stacks_moved, rep.cities_captured, rep.blocked, rep.attacks);
        if (diplomacy) {
            int wars = 0;
            for (int a = 1; a < session->diplomacy.side_count; a++)
                for (int b = a + 1; b < session->diplomacy.side_count; b++)
                    if (realmrun_diplo_relation_of(&session->diplomacy, a, b) == REALMRUN_DIPLO_WAR)
                        wars++;
            printf(", wars %d", wars);
        }
        printf("\n");
        winner = diplomacy ? realmrun_session_end_turn(session) : realmrun_game_end_turn(g);
    }
    if (winner >= 0) printf("  winner: side %d\n", winner);
    else             printf("  no winner after %d side-turns\n", n);

    int rc = save_path ? save_session(session, save_path) : 0;
    free(sc.buf);
    if (diplomacy) {
        realmrun_session_free(session);
        free(session);
    } else {
        realmrun_game_free(g);
        free(g);
    }
    if (data_vfs) realmrun_vfs_close(data_vfs);
    realmrun_scenario_close(scn);
    return rc;
}

/* --preset FILE (T-M7-02): load + validate a realmrun launch preset and print
 * the effective config as sorted key=value lines. Unknown keys are reported as
 * warnings on stderr but are not fatal (forward compatible). Exit nonzero on a
 * read, parse or validation error. SDL front-end hookup is a follow-up. */
static int run_preset(const char *path)
{
    realmrun_preset p;
    if (load_preset_file(path, &p) != 0)
        return 1;

    /* Effective codepatch state mapped onto the codepatch config API (12a). */
    realmrun_codepatch cp;
    realmrun_preset_codepatch(&p, &cp);

    /* Sorted key=value dump. */
    printf("campaigns=%s\n", p.campaigns);
    printf("codepatch_fixes=%s\n", cp.master ? "on" : "off");
    printf("controller=%s\n", p.controller);
    printf("data=%s\n", p.data);
    printf("input=");
    int first = 1;
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++) {
        if (!realmrun_input_is_selected(&p.input, (realmrun_input_class)c)) continue;
        printf("%s%s", first ? "" : ",", realmrun_input_class_name((realmrun_input_class)c));
        first = 0;
    }
    printf("\n");
    printf("music=%s\n", p.music ? "on" : "off");
    printf("overlay=%s\n", p.overlay);
    printf("pause_when_hidden=%s\n", p.pause_when_hidden ? "on" : "off");
    printf("resolution=%dx%d\n", p.res_w, p.res_h);
    printf("rules=%s\n", p.rules);
    printf("scaling=%s\n", realmrun_preset_scaling_name(p.scaling));
    return 0;
}

/* Screen-selection -> generator mapping for --random-map: identical to the
 * sdl_loop RANDOM MAP screen rows (size/landform/water/cities cycler values),
 * so a headless run reproduces exactly what the UI would generate. */
static const struct { unsigned w, h; } k_rnd_sizes[3] = {
    { 50, 50 }, { 85, 80 }, { 112, 100 }
};
static const unsigned k_rnd_water[3] = { 15, 30, 50 };
static const unsigned k_rnd_cities[3] = { 15, 25, 35 };

/* The generator's own file set incl. the RANDMAP.TXT provenance marker (see
 * randmap.c): --random-map may only run into an absent/empty directory or one
 * proven to be a previous generation (marker present, nothing but known
 * regular files). Writing opens fixed names with "wb", so anything else (a
 * real scenario, a planted symlink) must be rejected, not truncated. */
static const char *const k_rnd_files[13] = {
    "MAP.DAT", "CITY.DAT", "RUIN.DAT", "SITE.DAT", "TERRAIN.DAT",
    "TERRCOL.DAT", "ITEM.DAT", "MISC.DAT", "SIDES.DAT", "SCENARIO.DAT",
    "STRAT_L.BMP", "STRAT_S.BMP", "RANDMAP.TXT"
};

static int random_map_dir_clean(const char *dir)
{
    struct stat st;
    /* lstat("link/") resolves the symlink, so trailing separators are
     * stripped first — a directory symlink must never pass as destination. */
    char dpath[1024];
    size_t dn = strlen(dir);
    while (dn > 1 && dir[dn - 1] == '/') dn--;
    if (dn == 0 || dn >= sizeof(dpath)) return 0;
    memcpy(dpath, dir, dn);
    dpath[dn] = '\0';
    if (lstat(dpath, &st) != 0)
        return errno == ENOENT; /* fail closed: only confirmed absence passes */
    if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) return 0;
    DIR *d = opendir(dpath);
    if (!d) return 0; /* exists but not enumerable: contents unverified */
    struct dirent *de;
    int ok = 1, marker = 0, entries = 0;
    for (;;) {
        errno = 0;
        de = readdir(d);
        if (!de) {
            if (errno != 0) ok = 0; /* I/O error: contents unverified */
            break;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        entries++;
        char path[1024];
        if (snprintf(path, sizeof(path), "%s/%s", dpath, de->d_name) >=
            (int)sizeof(path)) { ok = 0; break; }
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink > 1) {
            ok = 0; /* vanishing, non-regular (symlink/subdir) or hard-linked
                     * (truncating "wb" would corrupt the linked twin too) */
            break;
        }
        if (!strcmp(de->d_name, "RANDMAP.TXT")) { marker = 1; continue; }
        int known = 0;
        for (size_t i = 0; i < sizeof(k_rnd_files) / sizeof(k_rnd_files[0]); i++)
            if (strcmp(de->d_name, k_rnd_files[i]) == 0) { known = 1; break; }
        if (!known) { ok = 0; break; } /* foreign files: not ours to write */
    }
    closedir(d);
    /* non-empty directories need the generator's own provenance marker */
    return ok && (entries == 0 || marker);
}

/* Parse "SIZE,LANDFORM,WATER,CITIES,SIDES,SEED" (the six RANDOM MAP screen
 * rows, all base-10). Strict: six whole fields, each range-checked, no
 * trailing garbage. Returns 1 on success. */
static int parse_random_map_spec(const char *spec, realmrun_randmap_opts *out)
{
    long f[6];
    const char *p = spec;
    for (int i = 0; i < 6; i++) {
        errno = 0;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p || errno != 0) return 0;
        f[i] = v;
        p = end;
        if (i < 5) {
            if (*p != ',') return 0;
            p++;
        }
    }
    if (*p != '\0') return 0;
    if (f[0] < 0 || f[0] > 2) return 0;                 /* size cycler 0..2   */
    if (f[1] < 0 || f[1] > REALMRUN_RANDMAP_HIGHLANDS) return 0;
    if (f[2] < 0 || f[2] > 2) return 0;                 /* water cycler 0..2  */
    if (f[3] < 0 || f[3] > 2) return 0;                 /* cities cycler 0..2 */
    if (f[4] < 2 || f[4] > 7) return 0;                 /* sides 2..7         */
    if (f[5] < 0 || f[5] > (long)0xffffffffL) return 0; /* seed               */
    memset(out, 0, sizeof(*out));
    out->width = k_rnd_sizes[f[0]].w;
    out->height = k_rnd_sizes[f[0]].h;
    out->landform = (int)f[1];
    out->water_pct = k_rnd_water[f[2]];
    out->cities = k_rnd_cities[f[3]];
    out->sides = (int)f[4];
    out->seed = (uint32_t)f[5];
    return 1;
}

static void usage(void)
{
    fprintf(stderr, "usage: realmrun-scn DIR...\n");
    fprintf(stderr, "       realmrun-scn DIR --path X1 Y1 X2 Y2 [land|naval|flying]\n");
    fprintf(stderr, "       realmrun-scn --random-map SIZE,LANDFORM,WATER,CITIES,SIDES,SEED DIR"
                    " --turns N [...]\n");
    fprintf(stderr, "       realmrun-scn DIR --turns N [--ai-sides LIST] [--ai-difficulty D]"
                    " [--preset FILE] [--data DIR --rules FILE]"
                    " [--diplomacy [--load FILE] [--save FILE]]\n");
    fprintf(stderr, "       realmrun-scn --preset FILE.toml\n");
    fprintf(stderr, "  no --path: map W*H, city/ruin/site/side counts and per-file status\n");
    fprintf(stderr, "  --path:    least-cost route for a move type (neutral placeholder costs)\n");
    fprintf(stderr, "  --turns:   headless turn loop, N side-turns (end turn only unless --ai-sides)\n");
    fprintf(stderr, "  --ai-sides:    comma-separated side ids (1..7) played by the baseline AI\n");
    fprintf(stderr, "  --ai-difficulty: AI difficulty 1..3 (default 1; own heuristics only)\n");
    fprintf(stderr, "  --diplomacy: session simulation; append war-pair count (default off)\n");
    fprintf(stderr, "  --load: resume session from a prior save blob before running N turns;"
                    " requires --diplomacy\n");
    fprintf(stderr, "  --save: write final session blob; requires --diplomacy"
                    " (may be the same file as --load)\n");
    fprintf(stderr, "  --preset:  load+validate a realmrun launch preset, print the effective config\n");
    fprintf(stderr, "  --random-map: generate a synthetic scenario from the six RANDOM MAP screen\n"
                    "              selections into DIR (fresh/empty), then run the --turns flow on it\n");
    fprintf(stderr, "  --data:    game-data root: attach ARMY/HERO/SPELL/ITEMS records (W3CP wiring live)\n");
    fprintf(stderr, "  --rules:   rules file inside --data (e.g. Default.rul; default none)\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(); return 2; }

    /* --preset FILE (additive; no scenario dir needed) */
    if (!strcmp(argv[1], "--preset")) {
        if (argc != 3) { usage(); return 2; }
        return run_preset(argv[2]);
    }

    /* --random-map SPEC DIR --turns N [...] (P2-RANDOMMAP-PLAY): the headless
     * PLAY MAP flow — the six RANDOM MAP screen selections generate a
     * synthetic scenario into DIR, then the normal --turns session runs on
     * it. Shift SPEC+flag out of argv so DIR --turns parsing is unchanged. */
    const char *random_spec = NULL;
    if (!strcmp(argv[1], "--random-map")) {
        if (argc < 6 || strcmp(argv[4], "--turns") != 0) { usage(); return 2; }
        random_spec = argv[2];
        memmove(&argv[1], &argv[3], (size_t)(argc - 3) * sizeof(argv[0]));
        argc -= 2;
    }

    /* DIR --turns N [--ai-sides LIST] [--ai-difficulty D] */
    if (argc >= 3 && !strcmp(argv[2], "--turns")) {
        if (argc < 4) { usage(); return 2; }
        long n = 0;
        if (!parse_long_full(argv[3], &n) || n > INT_MAX) { usage(); return 2; }
        if (n < 0) n = 0;
        int diplomacy = 0;
        const char *save_path = NULL;
        const char *load_path = NULL;
        const char *preset_path = NULL;
        const char *data_dir = NULL;
        const char *rules_name = NULL;
        unsigned ai_mask = 0;
        int ai_diff = REALMRUN_AI_DIFFICULTY_MIN;
        for (int i = 4; i < argc; i++) {
            if (!strcmp(argv[i], "--ai-sides")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1])) {
                    fprintf(stderr, "realmrun-scn: --ai-sides needs a comma-separated"
                                    " side list (ids 1..%d)\n", REALMRUN_GAME_MAX_SIDES - 1);
                    usage();
                    return 2;
                }
                if (!parse_ai_sides(argv[++i], &ai_mask)) {
                    fprintf(stderr, "realmrun-scn: --ai-sides: invalid side list '%s'"
                                    " (ids 1..%d)\n", argv[i], REALMRUN_GAME_MAX_SIDES - 1);
                    usage();
                    return 2;
                }
            } else if (!strcmp(argv[i], "--ai-difficulty")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1])) {
                    fprintf(stderr, "realmrun-scn: --ai-difficulty needs a value %d..%d\n",
                            REALMRUN_AI_DIFFICULTY_MIN, REALMRUN_AI_DIFFICULTY_MAX);
                    usage();
                    return 2;
                }
                long d = 0;
                i++;
                if (!parse_long_full(argv[i], &d) ||
                    d < REALMRUN_AI_DIFFICULTY_MIN || d > REALMRUN_AI_DIFFICULTY_MAX) {
                    fprintf(stderr, "realmrun-scn: --ai-difficulty: expected integer %d..%d,"
                                    " got '%s'\n", REALMRUN_AI_DIFFICULTY_MIN,
                            REALMRUN_AI_DIFFICULTY_MAX, argv[i]);
                    usage();
                    return 2;
                }
                ai_diff = (int)d; /* range-checked above, before narrowing */
            } else if (!strcmp(argv[i], "--diplomacy")) {
                diplomacy = 1;
            } else if (!strcmp(argv[i], "--save")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1]) || !*argv[i + 1]) {
                    usage(); return 2;
                }
                save_path = argv[++i];
            } else if (!strcmp(argv[i], "--load")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1]) || !*argv[i + 1]) {
                    usage(); return 2;
                }
                load_path = argv[++i];
            } else if (!strcmp(argv[i], "--preset")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1]) || !*argv[i + 1]) {
                    usage(); return 2;
                }
                preset_path = argv[++i];
            } else if (!strcmp(argv[i], "--data")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1]) || !*argv[i + 1]) {
                    usage(); return 2;
                }
                data_dir = argv[++i];
            } else if (!strcmp(argv[i], "--rules")) {
                if (i + 1 >= argc || looks_like_option(argv[i + 1]) || !*argv[i + 1]) {
                    usage(); return 2;
                }
                rules_name = argv[++i];
            } else {
                usage();
                return 2;
            }
        }
        if ((save_path || load_path) && !diplomacy) { usage(); return 2; }
        if (random_spec) {
            realmrun_randmap_opts ro;
            if (!parse_random_map_spec(random_spec, &ro)) {
                fprintf(stderr, "realmrun-scn: --random-map: expected"
                                " SIZE,LANDFORM,WATER,CITIES,SIDES,SEED, got '%s'\n",
                        random_spec);
                usage();
                return 2;
            }
            if (!random_map_dir_clean(argv[1])) {
                fprintf(stderr, "realmrun-scn: --random-map: '%s' is not a fresh"
                                " directory (only a previous generation may be"
                                " regenerated in place)\n", argv[1]);
                return 1;
            }
            realmrun_err re = realmrun_randmap_generate(&ro, argv[1]);
            if (re != REALMRUN_OK) {
                fprintf(stderr, "realmrun-scn: --random-map: %s\n", realmrun_strerror(re));
                return 1;
            }
            printf("  random map: %ux%u landform %d, water %u%%, %u cities, %d sides, seed %u\n",
                   ro.width, ro.height, ro.landform, ro.water_pct, ro.cities,
                   ro.sides, ro.seed);
        }
        return run_turns(argv[1], (int)n, ai_mask, ai_diff, diplomacy,
                         save_path, load_path, preset_path, data_dir, rules_name);
    }

    /* DIR --path X1 Y1 X2 Y2 [movetype] */
    if (argc >= 3 && !strcmp(argv[2], "--path")) {
        if (argc < 7 || argc > 8) { usage(); return 2; }
        realmrun_move_type mt = REALMRUN_MOVE_LAND;
        if (argc >= 8 && !parse_move_type(argv[7], &mt)) {
            fprintf(stderr, "realmrun-scn: unknown move type '%s'\n", argv[7]);
            usage();
            return 2;
        }
        return run_path(argv[1], (unsigned)strtoul(argv[3], NULL, 10),
                        (unsigned)strtoul(argv[4], NULL, 10),
                        (unsigned)strtoul(argv[5], NULL, 10),
                        (unsigned)strtoul(argv[6], NULL, 10), mt);
    }

    int rc = 0;
    for (int i = 1; i < argc; i++)
        if (dump_scenario(argv[i]) != 0) rc = 1;
    return rc;
}
