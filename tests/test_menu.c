/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ui/menu.h"
#include "../src/ui/font.h"
#include "../src/core/codepatch.h"

/* T-M3-04a menu flow: navigation (main -> options / scenario -> back), the back
 * stack, focus (pad/keyboard) + pointer routing, the scenario list fed from a
 * synthetic name set, and the options model bound to real settings keys with a
 * toggle round-trip. Pure C11, no SDL, no game bytes. */

static void test_defaults_and_main(void)
{
    realmrun_menu m;
    realmrun_menu_init(&m);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_MAIN);
    CHECK(realmrun_menu_item_count(&m) == 3);
    CHECK(realmrun_menu_focus(&m) == 0);
    CHECK(realmrun_menu_selected_scenario(&m) == -1);

    char label[64], value[64];
    realmrun_menu_item_text(&m, 0, label, sizeof(label), value, sizeof(value));
    CHECK(strcmp(label, "New Game") == 0 && value[0] == '\0');
    realmrun_menu_item_text(&m, 2, label, sizeof(label), value, sizeof(value));
    CHECK(strcmp(label, "Quit") == 0);

    /* Focus wraps both ways. */
    realmrun_menu_focus_next(&m); CHECK(realmrun_menu_focus(&m) == 1);
    realmrun_menu_focus_next(&m); CHECK(realmrun_menu_focus(&m) == 2);
    realmrun_menu_focus_next(&m); CHECK(realmrun_menu_focus(&m) == 0);
    realmrun_menu_focus_prev(&m); CHECK(realmrun_menu_focus(&m) == 2);

    /* Back at the root main menu is a no-op (caller decides quit vs ignore). */
    CHECK(realmrun_menu_back(&m) == REALMRUN_MENU_RESULT_NONE);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_MAIN);

    /* Quit is the third row. */
    m.focus = 2;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_QUIT);
}

static void test_options(void)
{
    realmrun_menu m;
    realmrun_menu_init(&m);

    /* Main -> Options. */
    m.focus = 1;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_NAV);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_OPTIONS);
    CHECK(realmrun_menu_item_count(&m) == REALMRUN_MENU_OPT_COUNT + 1); /* + Back */

    /* Keys bound to the settings inventory. */
    CHECK(strcmp(realmrun_menu_option_key(REALMRUN_MENU_OPT_CODEPATCH), "codepatch_fixes") == 0);
    CHECK(strcmp(realmrun_menu_option_key(REALMRUN_MENU_OPT_SCALE), "scale") == 0);

    /* codepatch_fixes defaults on (the real codepatch master default). */
    char v[32];
    realmrun_menu_option_value(&m.options, REALMRUN_MENU_OPT_CODEPATCH, v, sizeof(v));
    CHECK(strcmp(v, "on") == 0);
    CHECK(m.options.codepatch.master == 1);

    /* Activating the codepatch row toggles the real master switch. */
    m.focus = REALMRUN_MENU_OPT_CODEPATCH;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_OPTION);
    CHECK(m.options.codepatch.master == 0);
    realmrun_menu_option_value(&m.options, REALMRUN_MENU_OPT_CODEPATCH, v, sizeof(v));
    CHECK(strcmp(v, "off") == 0);

    /* scale cycles nearest <-> integer. */
    m.focus = REALMRUN_MENU_OPT_SCALE;
    realmrun_menu_option_value(&m.options, REALMRUN_MENU_OPT_SCALE, v, sizeof(v));
    CHECK(strcmp(v, "nearest") == 0);
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_OPTION);
    realmrun_menu_option_value(&m.options, REALMRUN_MENU_OPT_SCALE, v, sizeof(v));
    CHECK(strcmp(v, "integer") == 0);

    /* Back row returns to the main menu via the back stack. */
    m.focus = REALMRUN_MENU_OPT_COUNT;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_NAV);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_MAIN);
}

/* Toggling every option an even number of times restores the defaults: a plain
 * round-trip of the whole options model. */
static void test_options_roundtrip(void)
{
    realmrun_menu_options def, o;
    realmrun_menu_options_defaults(&def);
    o = def;
    for (int i = 0; i < REALMRUN_MENU_OPT_COUNT; i++)
        realmrun_menu_option_activate(&o, (realmrun_menu_opt)i);
    /* All flipped: differs from defaults. */
    CHECK(o.codepatch.master != def.codepatch.master);
    CHECK(o.scale_integer != def.scale_integer);
    CHECK(o.music_on != def.music_on);
    CHECK(o.pause_when_hidden != def.pause_when_hidden);
    for (int i = 0; i < REALMRUN_MENU_OPT_COUNT; i++)
        realmrun_menu_option_activate(&o, (realmrun_menu_opt)i);
    CHECK(memcmp(&o, &def, sizeof(o)) == 0);

    /* The codepatch master binds to the real module: serialise after a toggle
     * and re-parse onto fresh defaults reproduces the off state. */
    realmrun_menu_options t;
    realmrun_menu_options_defaults(&t);
    realmrun_menu_option_activate(&t, REALMRUN_MENU_OPT_CODEPATCH); /* master -> off */
    char buf[REALMRUN_CODEPATCH_SERIAL_CAP];
    CHECK(realmrun_codepatch_serialize(&t.codepatch, buf, sizeof(buf), NULL) == REALMRUN_OK);
    realmrun_codepatch rp;
    realmrun_codepatch_defaults(&rp);
    CHECK(realmrun_codepatch_parse(&rp, buf, strlen(buf), NULL) == REALMRUN_OK);
    CHECK(rp.master == 0);
}

static void test_scenarios(void)
{
    realmrun_menu m;
    realmrun_menu_init(&m);

    CHECK(realmrun_menu_add_scenario(&m, "") == -1);   /* empty name rejected */
    char nm[REALMRUN_MENU_NAME_MAX];
    for (int i = 0; i < 20; i++) {
        snprintf(nm, sizeof(nm), "scen%02d", i);
        CHECK(realmrun_menu_add_scenario(&m, nm) == i);
    }
    CHECK(m.scenario_count == 20);
    CHECK(strcmp(realmrun_menu_scenario_name(&m, 5), "scen05") == 0);
    CHECK(realmrun_menu_scenario_name(&m, 99)[0] == '\0');

    /* Main -> Scenario select. */
    m.focus = 0;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_NAV);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_SCENARIO);
    CHECK(realmrun_menu_item_count(&m) == 21); /* 20 + Back */
    CHECK(m.scenario_top == 0);

    /* Row 0 is visible; a row past the window is scrolled off (empty rect). */
    CHECK(realmrun_menu_item_rect(&m, 0).h > 0);
    CHECK(realmrun_menu_item_rect(&m, 19).h == 0);
    /* The Back row (index 20) is always visible. */
    CHECK(realmrun_menu_item_rect(&m, 20).h > 0);

    /* Scrolling: focusing row 15 brings it into the window. */
    m.focus = 0;
    for (int i = 0; i < 15; i++) realmrun_menu_focus_next(&m);
    CHECK(realmrun_menu_focus(&m) == 15);
    CHECK(m.scenario_top <= 15 && 15 < m.scenario_top + REALMRUN_MENU_VISIBLE);
    CHECK(realmrun_menu_item_rect(&m, 15).h > 0);

    /* Wrapping down from the last row (Back = 20) lands on 0 and resets scroll. */
    m.focus = 20;
    realmrun_menu_focus_next(&m);
    CHECK(realmrun_menu_focus(&m) == 0);
    CHECK(m.scenario_top == 0);

    /* Selecting a scenario reports it. */
    m.focus = 7;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_SCENARIO);
    CHECK(realmrun_menu_selected_scenario(&m) == 7);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_SCENARIO); /* stays on screen */

    /* Back row -> main menu. */
    m.focus = 20;
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_NAV);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_MAIN);
}

static void test_add_scenario_full(void)
{
    realmrun_menu m;
    realmrun_menu_init(&m);
    for (int i = 0; i < REALMRUN_MENU_MAX_SCENARIOS; i++)
        CHECK(realmrun_menu_add_scenario(&m, "x") == i);
    CHECK(realmrun_menu_add_scenario(&m, "overflow") == -1);
    CHECK(m.scenario_count == REALMRUN_MENU_MAX_SCENARIOS);
}

static void test_pointer(void)
{
    realmrun_menu m;
    realmrun_menu_init(&m);

    /* Hit the centre of the "Options" row (index 1). */
    realmrun_ui_rect r = realmrun_menu_item_rect(&m, 1);
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    CHECK(realmrun_menu_hit(&m, cx, cy) == 1);

    /* A MOVE sets focus but does not activate. */
    CHECK(realmrun_menu_pointer(&m, REALMRUN_UI_PTR_MOVE, cx, cy) == REALMRUN_MENU_RESULT_NONE);
    CHECK(realmrun_menu_focus(&m) == 1);

    /* A click (UP) on the row activates it -> navigates to Options. */
    CHECK(realmrun_menu_pointer(&m, REALMRUN_UI_PTR_UP, cx, cy) == REALMRUN_MENU_RESULT_NAV);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_OPTIONS);

    /* A click on empty space is a no-op. */
    CHECK(realmrun_menu_hit(&m, 1, 1) == -1);
    CHECK(realmrun_menu_pointer(&m, REALMRUN_UI_PTR_UP, 1, 1) == REALMRUN_MENU_RESULT_NONE);
}

static void test_render(void)
{
    realmrun_menu m;
    realmrun_menu_init(&m);

    realmrun_font_registry fonts;
    realmrun_font_registry_init(&fonts);
    realmrun_font f;
    realmrun_font_fallback(&f, 0, 8, 12);
    realmrun_font_register(&fonts, &f);

    uint8_t *fb = calloc((size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H, 1);
    CHECK(fb != NULL);
    if (!fb) return;

    realmrun_menu_render(&m, fb, &fonts);
    /* Something was drawn (title border + rows): at least one non-bg pixel. */
    int any = 0;
    for (size_t i = 0; i < (size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H; i++)
        if (fb[i] != 0) { any = 1; break; }
    CHECK(any == 1);

    /*Rendering with no font set still draws the boxes and never crashes. */
    realmrun_menu_render(&m, fb, NULL);

    /* 12-wire3a: OPTIONS screen credit line ("Warlords III Code Patch by trixy")
     * is exposed and rendered regardless of whether codepatch.master is on or off. */
    CHECK(strcmp(realmrun_menu_options_credit_line(&m), "") == 0);
    CHECK(strcmp(realmrun_menu_options_credit_line(NULL), "") == 0);
    realmrun_menu_focus_next(&m); /* Options */
    CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_NAV);
    CHECK(realmrun_menu_screen_id(&m) == REALMRUN_MENU_OPTIONS);
    CHECK(strstr(realmrun_menu_options_credit_line(&m),
                 "Warlords III Code Patch by trixy") != NULL);

    for (int toggle = 0; toggle < 2; toggle++) {
        if (toggle == 1) {
            CHECK(realmrun_menu_activate(&m) == REALMRUN_MENU_RESULT_OPTION);
            CHECK(realmrun_menu_opts(&m)->codepatch.master == 0);
            CHECK(strstr(realmrun_menu_options_credit_line(&m),
                         "Warlords III Code Patch by trixy") != NULL);
        }
        realmrun_menu_render(&m, fb, &fonts);
        int credit_pixels = 0;
        int credit_y = 132 + 5 * 34 + 12;
        for (int y = credit_y; y < credit_y + 30; y++)
            for (int x = 40; x < REALMRUN_UI_CANVAS_W - 40; x++)
                if (fb[(size_t)y * REALMRUN_UI_CANVAS_W + x] != 0)
                    credit_pixels++;
        CHECK(credit_pixels > 0);
    }

    free(fb);
}

int main(void)
{
    test_defaults_and_main();
    test_options();
    test_options_roundtrip();
    test_scenarios();
    test_add_scenario_full();
    test_pointer();
    test_render();
    TEST_EXIT();
}
