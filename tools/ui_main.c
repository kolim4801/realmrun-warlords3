/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
/* realmrun-ui FILE [SCREEN X Y] - parse a SAGE "[SAGE40]" UI resource file's
 * layout-tree tail (T-M3-03) and print the screen-blob chain: one line per
 * screen with its node count and a per-class-code tally, then (optionally)
 * hit-test the point (X,Y) on screen SCREEN and print the winning node. No SDL;
 * reads the file directly. For owner L2 runs over the real game files.
 *
 * NOTE: the real inline-payload framing is (?) in S-M3-01b, so this CLI uses the
 * default 44-byte node stride (no payload consumed). On a real file that will
 * mis-align wherever a node carries inline text, so the node counts are a
 * heuristic lower bound until T-M3-04 resolves the framing vs Proton. */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/error.h"
#include "../src/core/sage_res.h"
#include "../src/core/seats.h"
#include "../src/ui/ui.h"
#include "../src/ui/font.h"
#include "../src/ui/menu.h"
#include "../src/ui/setup_screen.h"
#include "../src/ui/credits_screen.h"
#include "../src/ui/diplo_report.h"
#include "../src/ui/victory_view.h"
#include "../src/core/diplomacy.h"
#include "../src/core/codepatch.h"

static int read_whole_file(const char *path, unsigned char **out_data, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return -1; }
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return -1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long size = ftell(f);
    if (size < 0 || (size_t)size > (64u * 1024u * 1024u) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    unsigned char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) { free(buf); return -1; }
    *out_data = buf;
    *out_len = (size_t)size;
    return 0;
}

static void print_class_tally(const realmrun_ui *ui, const realmrun_ui_screen *scr)
{
    /* Small, bounded histogram over the stable class alphabet plus an "other"
     * bucket; keyed by class code 0..63 (the heuristic node-scan window). */
    size_t tally[64];
    size_t other = 0;
    memset(tally, 0, sizeof(tally));
    for (int jj = 0; jj < scr->node_count; jj++) {
        uint32_t c = ui->nodes[scr->node_begin + jj].class_code;
        if (c < 64) tally[c]++;
        else other++;
    }
    int first = 1;
    for (unsigned c = 0; c < 64; c++) {
        if (!tally[c]) continue;
        printf("%s%u(%zu)", first ? "" : " ", c, tally[c]);
        first = 0;
    }
    if (other) printf("%s>=64(%zu)", first ? "" : " ", other);
    if (first && !other) printf("(none)");
}

static int dump_file(const char *path, int want_hit, int screen_n, int hx, int hy)
{
    unsigned char *data = NULL;
    size_t len = 0;
    if (read_whole_file(path, &data, &len) != 0) {
        fprintf(stderr, "realmrun-ui: cannot read '%s'\n", path);
        return 1;
    }

    realmrun_sage_res res;
    realmrun_err e = realmrun_sage_res_parse(data, len, &res);
    printf("%s:\n", path);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        free(data);
        return 1;
    }

    realmrun_ui *ui = malloc(sizeof(*ui));
    if (!ui) {
        fprintf(stderr, "realmrun-ui: out of memory\n");
        free(data);
        return 1;
    }
    realmrun_ui_build(ui, &res, NULL); /* default: 44-byte stride (framing (?)) */

    printf("  screens: %zu%s\n", ui->screen_count,
           ui->truncated ? " (truncated: pool full)" : "");
    for (size_t s = 0; s < ui->screen_count; s++) {
        const realmrun_ui_screen *scr = &ui->screens[s];
        printf("    [%zu] section #%zu  blob=%zu B @0x%zx  nodes=%d  classes: ",
               s, scr->section_index, scr->blob_len, scr->blob_off, scr->node_count);
        print_class_tally(ui, scr);
        printf("\n");
    }

    if (want_hit) {
        if (screen_n < 0 || (size_t)screen_n >= ui->screen_count) {
            printf("  hit-test: screen %d out of range (have %zu)\n",
                   screen_n, ui->screen_count);
        } else {
            const realmrun_ui_screen *scr = &ui->screens[screen_n];
            int hit = realmrun_ui_hit(ui, scr, hx, hy);
            int cx = hx, cy = hy;
            realmrun_ui_clamp_point(&cx, &cy);
            if (hit >= 0) {
                const realmrun_ui_node *n = &ui->nodes[hit];
                printf("  hit-test screen %d at (%d,%d)->(%d,%d): node %d "
                       "class=%u id=%u depth=%d rect=(%d,%d,%d,%d)\n",
                       screen_n, hx, hy, cx, cy, hit, n->class_code, n->id,
                       n->depth, n->clamped.x, n->clamped.y, n->clamped.w, n->clamped.h);
            } else {
                printf("  hit-test screen %d at (%d,%d)->(%d,%d): no node\n",
                       screen_n, hx, hy, cx, cy);
            }
        }
    }

    free(ui);
    free(data);
    return 0;
}

/* ---- --menu: headless menu-flow walk (T-M3-04a) ------------------------- */

static void print_screen(const realmrun_menu *m)
{
    static const char *names[] = { "MAIN", "SCENARIO", "OPTIONS" };
    realmrun_menu_screen s = realmrun_menu_screen_id(m);
    printf("  [%s] focus=%d rows=%d\n",
           s < 3 ? names[s] : "?", realmrun_menu_focus(m), realmrun_menu_item_count(m));
    int n = realmrun_menu_item_count(m);
    for (int i = 0; i < n; i++) {
        char label[REALMRUN_FONT_LINE_MAX], value[REALMRUN_MENU_NAME_MAX];
        realmrun_menu_item_text(m, i, label, sizeof(label), value, sizeof(value));
        realmrun_ui_rect r = realmrun_menu_item_rect(m, i);
        int vis = (r.w > 0 && r.h > 0);
        printf("    %c%c %-20s %-10s%s\n",
               i == realmrun_menu_focus(m) ? '>' : ' ',
               vis ? ' ' : '~', /* ~ = scrolled out of view */
               label, value[0] ? value : "",
               vis ? "" : "");
    }
    const char *credit = realmrun_menu_options_credit_line(m);
    if (credit[0])
        printf("    credit: %s\n", credit);
}

/* Scan immediate subdirectories of `dir` as scenario names; synthetic fallback
 * if `dir` is NULL or cannot be opened. Directory listing lives here (POSIX) and
 * NOT in the pure-C11 ui layer, which consumes the injected names. */
static void fill_scenarios(realmrun_menu *m, const char *dir)
{
    int added = 0;
    if (dir) {
        DIR *d = opendir(dir);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (e->d_name[0] == '.') continue; /* skip ., .., dotdirs */
                if (realmrun_menu_add_scenario(m, e->d_name) >= 0) added++;
            }
            closedir(d);
        } else {
            fprintf(stderr, "realmrun-ui: cannot open scenario dir '%s'\n", dir);
        }
    }
    if (added == 0) {
        /* Deterministic synthetic list (no game data needed). */
        static const char *demo[] = {
            "Illuria", "The Divided Realm", "Elvallie", "Marthos", "Stormheim",
            "Ruins of Ashkar", "The Long Siege", "Frontier Isles", "Darklord's Keep",
            "Giants' March"
        };
        for (size_t i = 0; i < sizeof(demo) / sizeof(demo[0]); i++)
            realmrun_menu_add_scenario(m, demo[i]);
    }
}

static int run_menu_walk(const char *scenario_dir)
{
    realmrun_menu *m = malloc(sizeof(*m));
    if (!m) { fprintf(stderr, "realmrun-ui: out of memory\n"); return 1; }
    realmrun_menu_init(m);
    fill_scenarios(m, scenario_dir);

    /* A fixed-cell fallback font so a render pass is exercised headlessly. */
    realmrun_font_registry fonts;
    realmrun_font_registry_init(&fonts);
    realmrun_font f;
    realmrun_font_fallback(&f, 0, 8, 14);
    realmrun_font_register(&fonts, &f);
    uint8_t *fb = malloc((size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H);

    printf("menu walk (%d scenarios):\n", m->scenario_count);

    printf("- main menu:\n");
    print_screen(m);
    if (fb) realmrun_menu_render(m, fb, &fonts);

    printf("- open Options:\n");
    m->focus = 1; /* Options */
    realmrun_menu_activate(m);
    print_screen(m);

    printf("- toggle every option:\n");
    for (int i = 0; i < REALMRUN_MENU_OPT_COUNT; i++)
        realmrun_menu_option_activate(&m->options, (realmrun_menu_opt)i);
    print_screen(m);

    printf("- back to main:\n");
    realmrun_menu_back(m);
    print_screen(m);

    printf("- open Scenario select:\n");
    m->focus = 0; /* New Game */
    realmrun_menu_activate(m);
    print_screen(m);
    if (fb) realmrun_menu_render(m, fb, &fonts);

    printf("- scroll down 5 rows:\n");
    for (int i = 0; i < 5; i++) realmrun_menu_focus_next(m);
    print_screen(m);

    printf("- select focused scenario:\n");
    realmrun_menu_activate(m);
    printf("    selected #%d = '%s'\n", realmrun_menu_selected_scenario(m),
           realmrun_menu_scenario_name(m, realmrun_menu_selected_scenario(m)));

    printf("- back to main, then quit:\n");
    realmrun_menu_back(m);
    m->focus = 2; /* Quit */
    realmrun_menu_result r = realmrun_menu_activate(m);
    printf("    quit result = %s\n", r == REALMRUN_MENU_RESULT_QUIT ? "QUIT" : "?");

    free(fb);
    free(m);
    return 0;
}

/* ---- --setup: headless new-game setup dump (T-M3-05a) ------------------- */

/* Build a SIDES-side scenario, attach PADS synthetic controllers, prefill by
 * connection order and print the provisional setup listing; then drop one pad
 * to show the limit shrink + the flagged seat live. No SDL, no game data. */
static int run_setup_dump(int sides, int pads)
{
    if (sides < 1) sides = 1;
    if (sides > REALMRUN_SIDES_MAX) sides = REALMRUN_SIDES_MAX;
    if (pads < 0) pads = 0;
    if (pads > REALMRUN_PADS_MAX) pads = REALMRUN_PADS_MAX;

    realmrun_seats *m = malloc(sizeof(*m));
    if (!m) { fprintf(stderr, "realmrun-ui: out of memory\n"); return 1; }
    realmrun_seats_init(m, sides);
    for (int i = 0; i < sides; i++) {
        char name[REALMRUN_NAME_MAX];
        snprintf(name, sizeof(name), "Side %d", i + 1);
        /* allow "not used" on odd sides so the cycle ring is exercised */
        realmrun_seats_set_side_meta(m, i, name, i, (i % 2) == 1);
    }
    for (int i = 0; i < pads; i++) {
        char guid[REALMRUN_GUID_MAX], serial[REALMRUN_SERIAL_MAX];
        snprintf(guid, sizeof(guid), "GUID-%02d", i);
        snprintf(serial, sizeof(serial), "SN%02d", i);
        realmrun_seats_pad_added(m, 100 + i, guid, serial, NULL);
    }
    realmrun_seats_prefill(m, REALMRUN_AI_KNIGHT);

    realmrun_setup_screen s;
    realmrun_setup_init(&s, m, REALMRUN_AI_KNIGHT);

    char buf[4096];
    printf("new-game setup: %d sides, %d pads (prefilled)\n", sides, pads);
    realmrun_setup_debug_dump(&s, buf, sizeof(buf));
    fputs(buf, stdout);

    if (pads > 0) {
        realmrun_seats_pad_removed(m, 100 + (pads - 1));   /* unplug the last pad */
        realmrun_setup_refresh(&s);
        printf("\nafter unplugging pad %d:\n", pads - 1);
        realmrun_setup_debug_dump(&s, buf, sizeof(buf));
        fputs(buf, stdout);
    }

    free(m);
    return 0;
}

/* ---- --credits: headless credits-screen dump (BACKLOG 12l) -------------- */

/* Render the credits screen into a window of ROWS visible lines (default: the
 * whole list) and print it: the settings-screen credit line, then the visible
 * window scrolled from top to bottom, showing the clamped line offset. No SDL,
 * no game data; the rows come from the static docs/CREDITS.md-mirroring table. */
static int run_credits_dump(int rows)
{
    int total = realmrun_credits_line_count();
    if (rows <= 0) rows = total;        /* default: show everything at once */

    realmrun_credits_screen s;
    realmrun_credits_init(&s, rows);

    printf("credits: %d lines, window %d\n", total, s.visible);
    printf("settings line%s: %s\n",
           realmrun_credits_settings_shown_always() ? " (always shown)" : "",
           realmrun_credits_settings_line());

    /* Walk the window from the top to the bottom, one line-scroll at a time, so
     * both the rendered rows and the scroll clamping are visible. */
    for (;;) {
        printf("- top=%d/%d:\n", realmrun_credits_top(&s), realmrun_credits_max_top(&s));
        for (int r = 0; r < s.visible; r++) {
            const char *line = realmrun_credits_visible_line(&s, r);
            if (line[0]) printf("    %s\n", line);
        }
        if (realmrun_credits_apply(&s, REALMRUN_CREDITS_ACT_DOWN) !=
            REALMRUN_CREDITS_RESULT_SCROLL)
            break;                      /* reached the clamped bottom */
    }
    return 0;
}

/* ---- --diplo-report: headless Diplomatic Report dump (T-M5-04b) --------- */

/* Build a small SYNTHETIC diplomacy state (no game data), recompute its
 * dispositions, then render the Diplomatic Report for side 0 twice -- vanilla
 * bands and with W3CP F-03 on -- into a window of ROWS visible lines (default:
 * all rows). Side 4 is marked NON-LIVE via the live mask to show it is skipped
 * alongside the viewer. No SDL; the band labels are realmrun-own (no original
 * mood strings). */
static void dump_report_window(const realmrun_diplo_report *rep, int rows)
{
    realmrun_diplo_report_screen s;
    realmrun_diplo_report_screen_init(&s, rep, rows > 0 ? rows : rep->row_count);
    for (;;) {
        printf("  - top=%d/%d:\n",
               realmrun_diplo_report_screen_top(&s),
               realmrun_diplo_report_screen_max_top(&s));
        for (int r = 0; r < s.visible; r++) {
            char line[128];
            realmrun_diplo_report_screen_visible_line(&s, r, line, sizeof(line));
            if (line[0]) printf("      %s\n", line);
        }
        if (realmrun_diplo_report_screen_apply(&s, REALMRUN_DIPLO_REPORT_ACT_DOWN) !=
            REALMRUN_DIPLO_REPORT_RESULT_SCROLL)
            break;                      /* reached the clamped bottom */
    }
}

static int run_diplo_report(int rows)
{
    realmrun_diplo_state *st = malloc(sizeof(*st));
    realmrun_diplo_snapshot *snap = malloc(sizeof(*snap));
    if (!st || !snap) {
        fprintf(stderr, "realmrun-ui: out of memory\n");
        free(st); free(snap);
        return 1;
    }

    /* 5 sides; side 0 is the viewer. */
    realmrun_diplo_init(st, 5);
    realmrun_diplo_declare_war(st, 0, 1);       /* at war with side 1 */
    realmrun_diplo_ally(st, 0, 2);              /* allied with side 2 */
    /* side 3 stays at the PEACE default; side 4 is left non-live below. */

    /* Drive ire through PAIR-SPECIFIC linked-city counts (+1 each) so no term
     * leaks between sides: side 1 is pushed high, and side 3 gets exactly ire 3 --
     * which lands in band 0 vanilla but moves into band 1 under F-03 (the "Trust
     * only at ire 0" edge). */
    memset(snap, 0, sizeof(*snap));
    snap->side_count = 5;
    snap->linked_cities[0][1] = 40;             /* +40; with war +10 => ire 50 */
    snap->linked_cities[0][3] = 3;              /* +3 ire toward side 3 */
    realmrun_diplo_update_all(st, snap, NULL);

    /* Live mask: sides 0..3 in play, side 4 eliminated -> skipped with the self. */
    unsigned char live[REALMRUN_DIPLO_MAX_SIDES] = { 1, 1, 1, 1, 0, 0, 0, 0 };

    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);          /* master + diplomacy-mod on => F-03 */

    realmrun_diplo_report rep;

    printf("diplomatic report for side 0 (5 sides, side 4 eliminated):\n");
    printf("  ire(0->1)=%d  ire(0->2)=%d  ire(0->3)=%d\n",
           realmrun_diplo_disposition(st, 0, 1),
           realmrun_diplo_disposition(st, 0, 2),
           realmrun_diplo_disposition(st, 0, 3));
    printf("  colour eligibility (peace=blue/alliance=green): UNKNOWN (trixy Q2)\n");

    printf("vanilla bands (F-03 off):\n");
    realmrun_diplo_report_build(&rep, st, 0, live, NULL);
    dump_report_window(&rep, rows);

    printf("W3CP F-03 on (first band = ire 0 exactly):\n");
    realmrun_diplo_report_build(&rep, st, 0, live, &cfg);
    dump_report_window(&rep, rows);

    free(st);
    free(snap);
    return 0;
}

/* ---- --victory-view: headless city-conquest Victory view dump (T-M5-05) --- */

/* Build a SYNTHETIC conquest (no game data) and render the Victory view twice --
 * vanilla and with W3CP F-08 (print-conquered-city) on -- so the extra city-level
 * line only F-08 adds is visible. No SDL; the line wording is realmrun-own (no
 * original Victory-view strings). */
static void dump_victory_view(const realmrun_victory_view *v)
{
    int n = realmrun_victory_view_line_count(v);
    for (int i = 0; i < n; i++)
        printf("    %s\n", realmrun_victory_view_line_text(v, i));
}

static int run_victory_view(void)
{
    /* A level-3 city taken from a neutral garrison by side 2. */
    realmrun_victory_conquest c = {
        .city_index = 12,
        .city_name  = "Stormwatch",
        .new_owner  = 2,
        .prev_owner = REALMRUN_SIDE_NEUTRAL,
        .level      = 3,
    };

    realmrun_codepatch cfg;
    realmrun_codepatch_defaults(&cfg);          /* master + print-conquered-city on */

    realmrun_victory_view v;

    printf("victory view for a conquered city (index %d, level %u):\n",
           c.city_index, (unsigned)c.level);

    printf("vanilla (F-08 off, no city level):\n");
    realmrun_victory_view_build(&v, &c, NULL);
    dump_victory_view(&v);

    printf("W3CP F-08 on (adds the city-level line):\n");
    realmrun_victory_view_build(&v, &c, &cfg);
    dump_victory_view(&v);

    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--victory-view") == 0) {
        if (argc != 2) {
            fprintf(stderr, "usage: realmrun-ui --victory-view\n");
            return 2;
        }
        return run_victory_view();
    }
    if (argc >= 2 && strcmp(argv[1], "--diplo-report") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: realmrun-ui --diplo-report [ROWS]\n");
            return 2;
        }
        return run_diplo_report(argc == 3 ? atoi(argv[2]) : 0);
    }
    if (argc >= 2 && strcmp(argv[1], "--credits") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: realmrun-ui --credits [ROWS]\n");
            return 2;
        }
        return run_credits_dump(argc == 3 ? atoi(argv[2]) : 0);
    }
    if (argc >= 2 && strcmp(argv[1], "--setup") == 0) {
        if (argc != 4) {
            fprintf(stderr, "usage: realmrun-ui --setup SIDES PADS\n");
            return 2;
        }
        return run_setup_dump(atoi(argv[2]), atoi(argv[3]));
    }
    if (argc >= 2 && strcmp(argv[1], "--menu") == 0) {
        if (argc > 3) {
            fprintf(stderr, "usage: realmrun-ui --menu [SCENARIO_DIR]\n");
            return 2;
        }
        return run_menu_walk(argc == 3 ? argv[2] : NULL);
    }
    if (argc != 2 && argc != 5) {
        fprintf(stderr, "usage: realmrun-ui FILE [SCREEN X Y]\n");
        fprintf(stderr, "       realmrun-ui --menu [SCENARIO_DIR]\n");
        fprintf(stderr, "       realmrun-ui --setup SIDES PADS\n");
        fprintf(stderr, "       realmrun-ui --credits [ROWS]\n");
        fprintf(stderr, "       realmrun-ui --diplo-report [ROWS]\n");
        fprintf(stderr, "       realmrun-ui --victory-view\n");
        fprintf(stderr, "  lists UI screens + per-class node counts; with SCREEN X Y,\n");
        fprintf(stderr, "  hit-tests the point (X,Y) on screen SCREEN (640x480 space);\n");
        fprintf(stderr, "  --menu runs a headless menu-flow walk (no SDL);\n");
        fprintf(stderr, "  --setup dumps the new-game setup model for SIDES sides, PADS pads;\n");
        fprintf(stderr, "  --credits renders the credits screen (ROWS visible lines, default all);\n");
        fprintf(stderr, "  --diplo-report renders the Diplomatic Report for a synthetic state;\n");
        fprintf(stderr, "  --victory-view renders the city-conquest Victory view (vanilla + F-08)\n");
        return 2;
    }
    if (argc == 5) {
        int n = atoi(argv[2]);
        int x = atoi(argv[3]);
        int y = atoi(argv[4]);
        return dump_file(argv[1], 1, n, x, y);
    }
    return dump_file(argv[1], 0, 0, 0, 0);
}
