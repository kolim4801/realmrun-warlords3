/* SPDX-License-Identifier: GPL-3.0-or-later */
/* P1-UI-WIRING headless script gates (CHECKLIST.md):
 *  1. save-slot scan: .SAV case-insensitive filter, non-saves ignored,
 *     newest-first ordering, deterministic ties, cap enforced.
 *  2. split modal FSM: simulated key script drives the pure HUD view-model
 *     (open map key 'G', adjust size, OK/CANCEL, BACK) — the frontend caller
 *     wiring for realmrun_stack_split.
 *  3. split semantics: modal split_take feeds realmrun_stack_split exactly —
 *     the LAST n units move, both stacks stay co-located, provenance
 *     survives, invalid n is rejected. */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/stack.h"
#include "../src/platform/save_slots.h"
#include "../src/ui/hud.h"
#include "test_util.h"

/* ------------------------------------------------------------------ */
/* Gate 1: save-slot scan                                             */
/* ------------------------------------------------------------------ */

static void touch_file(const char *dir, const char *name, long long mtime)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (f) { fputs("x", f); fclose(f); }
    struct timespec ts[2] = { { mtime, 0 }, { mtime, 0 } };
    if (utimensat(AT_FDCWD, path, ts, 0) != 0) {
        fprintf(stderr, "fixture mtime failed: %s\n", path);
        exit(2);
    }
}

static void unlink_tree_fixtures(const char *dir)
{
    const char *names[] = { "oldest.sav", "middle.SAV", "newest.sav",
                            "autosave.rrsv", "turn5.rrpbem", "ignored.txt",
                            "alsoignored.savx", "aaa_tie.sav" };
    char path[1024];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
}

static void test_save_slots_scan(void)
{
    static char tmpl[512];
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-uiw-XXXXXX",
             getenv("TMPDIR") ? getenv("TMPDIR") : "/srv/storage/tmp");
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;

    touch_file(dir, "oldest.sav", 1000);
    touch_file(dir, "middle.SAV", 2000);
    touch_file(dir, "newest.sav", 3000);
    touch_file(dir, "ignored.txt", 4000);   /* wrong suffix: skipped */
    touch_file(dir, "alsoignored.savx", 4000);

    realmrun_save_slot slots[REALMRUN_SAVE_SLOTS_MAX];
    int n = realmrun_save_slots_scan(dir, slots, REALMRUN_SAVE_SLOTS_MAX);
    CHECK(n == 3);
    if (n == 3) {
        CHECK(strcmp(slots[0].name, "newest.sav") == 0);
        CHECK(strcmp(slots[1].name, "middle.SAV") == 0);
        CHECK(strcmp(slots[2].name, "oldest.sav") == 0);
    }

    /* tie on mtime: name ascending, still deterministic */
    touch_file(dir, "aaa_tie.sav", 3000);
    n = realmrun_save_slots_scan(dir, slots, REALMRUN_SAVE_SLOTS_MAX);
    CHECK(n == 4);
    if (n == 4) {
        CHECK(strcmp(slots[0].name, "aaa_tie.sav") == 0);
        CHECK(strcmp(slots[1].name, "newest.sav") == 0);
    }

    /* cap: only the newest survive */
    realmrun_save_slot two[2];
    n = realmrun_save_slots_scan(dir, two, 2);
    CHECK(n == 2);
    if (n == 2) CHECK(strcmp(two[0].name, "aaa_tie.sav") == 0);

    CHECK(realmrun_save_slots_scan("/nonexistent-realmrun-dir", slots,
                                   REALMRUN_SAVE_SLOTS_MAX) == 0);
    CHECK(realmrun_save_slots_scan(NULL, slots, 4) == 0);

    /* Phase 4: .rrpbem PBEM packages and v1.3.1 .rrsv autosaves are enumerated */
    touch_file(dir, "autosave.rrsv", 4500);
    touch_file(dir, "turn5.rrpbem", 5000);
    n = realmrun_save_slots_scan(dir, slots, REALMRUN_SAVE_SLOTS_MAX);
    CHECK(n == 6);
    if (n == 6) {
        CHECK(strcmp(slots[0].name, "turn5.rrpbem") == 0);
        CHECK(strcmp(slots[1].name, "autosave.rrsv") == 0);
    }

    /* leave no fixtures behind */
    unlink_tree_fixtures(dir);
}

/* ------------------------------------------------------------------ */
/* Gate 2: split modal FSM (pure view-model, fs == NULL while a modal  */
/* is already open — the FSM block never touches the session)          */
/* ------------------------------------------------------------------ */

static void open_split_modal(realmrun_hud_view_model *hud, int max, int take)
{
    memset(hud, 0, sizeof(*hud));
    hud->dialog.kind = REALMRUN_HUD_MODAL_SPLIT;
    hud->dialog.split_max = max;
    hud->dialog.split_take = take;
    hud->dialog.selected_button = 0;
}

static void test_split_modal_fsm(void)
{
    /* 'G' opens the dialog when no modal is up; stays inert inside one */
    realmrun_hud_view_model hud;
    memset(&hud, 0, sizeof(hud));
    CHECK(realmrun_hud_key_action(&hud, 'g') == REALMRUN_HUD_ACT_OPEN_SPLIT);
    open_split_modal(&hud, 4, 1);
    CHECK(realmrun_hud_key_action(&hud, 'g') == REALMRUN_HUD_ACT_NONE);

    /* script: RIGHT RIGHT -> take 3 of 4, DOWN -> CANCEL focus, UP -> OK */
    realmrun_hud_result res = REALMRUN_HUD_RES_NONE;
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_RIGHT, &res);
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_RIGHT, &res);
    CHECK(hud.dialog.split_take == 3);
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_RIGHT, &res);
    CHECK(hud.dialog.split_take == 3); /* clamped at count-1 */
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_LEFT, &res);
    CHECK(hud.dialog.split_take == 2);
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_DOWN, &res);
    CHECK(hud.dialog.selected_button == 1);
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_UP, &res);
    CHECK(hud.dialog.selected_button == 0);

    /* CANCEL focus + confirm closes without the split result */
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_DOWN, &res);
    res = REALMRUN_HUD_RES_NONE;
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_CONFIRM, &res);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);

    /* OK focus + confirm closes and reports the split intent */
    open_split_modal(&hud, 8, 1);
    for (int i = 0; i < 6; i++)
        realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_RIGHT, &res);
    CHECK(hud.dialog.split_take == 7);
    res = REALMRUN_HUD_RES_NONE;
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_CONFIRM, &res);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(res == REALMRUN_HUD_RES_STACK_SPLIT);

    /* ESC always closes, never splits */
    open_split_modal(&hud, 4, 2);
    res = REALMRUN_HUD_RES_NONE;
    realmrun_hud_split_dialog_action(&hud, REALMRUN_HUD_ACT_BACK, &res);
    CHECK(hud.dialog.kind == REALMRUN_HUD_MODAL_NONE);
    CHECK(res == REALMRUN_HUD_RES_REDRAW);
}

/* ------------------------------------------------------------------ */
/* Gate 3: split_take -> realmrun_stack_split semantics               */
/* ------------------------------------------------------------------ */

static void test_stack_split_wiring(void)
{
    realmrun_stack_pool pool;
    memset(&pool, 0, sizeof(pool));
    int si = realmrun_stack_spawn(&pool, 1, 10, 12, 0);
    CHECK(si >= 0);
    realmrun_stack *s = realmrun_stack_at(&pool, si);
    CHECK(s != NULL);
    if (!s) return;
    for (int i = 0; i < 4; i++) {
        realmrun_unit u;
        memset(&u, 0, sizeof(u));
        u.move_points = (uint16_t)(20 + i); /* distinguishes the units */
        CHECK(realmrun_stack_add_unit_marked(s, u, 1) == REALMRUN_OK);
    }

    s->summoned = 1; /* spell-summoned stack (white-box: add path ANDs from 0) */
    CHECK(realmrun_stack_split(&pool, si, 0) == -1);
    CHECK(realmrun_stack_split(&pool, si, 4) == -1);

    /* the modal's split_take value from gate 2 maps 1:1 to `n` */
    int ni = realmrun_stack_split(&pool, si, 2);
    CHECK(ni >= 0 && ni != si);
    realmrun_stack *ns = realmrun_stack_at(&pool, ni);
    CHECK(ns != NULL);
    if (ns) {
        CHECK(ns->count == 2);
        CHECK(ns->side == 1 && ns->x == 10 && ns->y == 12);
        CHECK(ns->units[0].move_points == 22); /* LAST n units moved */
        CHECK(ns->units[1].move_points == 23);
        CHECK(ns->summoned == 1);              /* provenance survives */
    }
    realmrun_stack *src = realmrun_stack_at(&pool, si);
    CHECK(src != NULL && src->count == 2);
    if (src) {
        CHECK(src->units[0].move_points == 20);
        CHECK(src->units[1].move_points == 21);
    }
}

int main(void)
{
    test_save_slots_scan();
    test_split_modal_fsm();
    test_stack_split_wiring();
    TEST_EXIT();
}
