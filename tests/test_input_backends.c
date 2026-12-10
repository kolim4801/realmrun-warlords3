/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/input_backends.h"

/* Parse a value with no line context; returns the set by value. */
static realmrun_input_set parse_ok(const char *value)
{
    realmrun_input_set set;
    realmrun_input_error err;
    realmrun_err e = realmrun_input_parse(value, strlen(value), 7, &set, &err);
    CHECK(e == REALMRUN_OK);
    return set;
}

static realmrun_err parse_err(const char *value, realmrun_input_error *err)
{
    realmrun_input_set set;
    return realmrun_input_parse(value, strlen(value), 42, &set, err);
}

static void test_class_names(void)
{
    CHECK(strcmp(realmrun_input_class_name(REALMRUN_INPUT_CONTROLLER), "controller") == 0);
    CHECK(strcmp(realmrun_input_class_name(REALMRUN_INPUT_JOYSTICK), "joystick") == 0);
    CHECK(realmrun_input_class_name(REALMRUN_INPUT_CLASS_COUNT) == NULL);
    CHECK(realmrun_input_class_name(-1) == NULL);

    CHECK(realmrun_input_class_from_name("mouse", 5) == REALMRUN_INPUT_MOUSE);
    CHECK(realmrun_input_class_from_name("pen", 3) == REALMRUN_INPUT_PEN);
    /* Case-insensitive. */
    CHECK(realmrun_input_class_from_name("KEYBOARD", 8) == REALMRUN_INPUT_KEYBOARD);
    /* Length-bounded: a prefix of a longer name must not match. */
    CHECK(realmrun_input_class_from_name("mous", 4) == -1);
    CHECK(realmrun_input_class_from_name("mousey", 6) == -1);
    CHECK(realmrun_input_class_from_name("gamepad", 7) == -1);
}

static void test_class_device_kind(void)
{
    /* Natural mapping onto seats.h device kinds, no seat behaviour change. */
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_CONTROLLER) == REALMRUN_DEV_CONTROLLER);
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_JOYSTICK) == REALMRUN_DEV_CONTROLLER);
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_TOUCH) == REALMRUN_DEV_KMT);
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_MOUSE) == REALMRUN_DEV_KMT);
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_KEYBOARD) == REALMRUN_DEV_KMT);
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_PEN) == REALMRUN_DEV_KMT);
    CHECK(realmrun_input_class_device_kind(REALMRUN_INPUT_CLASS_COUNT) == REALMRUN_DEV_NONE);
}

static void test_parse_valid(void)
{
    /* The preset default (settings-inventory §realmrun preset). */
    realmrun_input_set set = parse_ok("controller,touch,mouse,keyboard");
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_CONTROLLER));
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_TOUCH));
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_MOUSE));
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_KEYBOARD));
    CHECK(!realmrun_input_is_selected(&set, REALMRUN_INPUT_PEN));
    CHECK(!realmrun_input_is_selected(&set, REALMRUN_INPUT_JOYSTICK));

    /* Single class, and the other detected classes. */
    set = parse_ok("controller");
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_CONTROLLER));
    CHECK(!realmrun_input_is_selected(&set, REALMRUN_INPUT_MOUSE));

    set = parse_ok("pen,joystick");
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_PEN));
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_JOYSTICK));

    /* Surrounding whitespace around tokens is trimmed. */
    set = parse_ok("  controller ,\ttouch  ");
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_CONTROLLER));
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_TOUCH));

    /* Duplicates are idempotent. */
    set = parse_ok("mouse,mouse,mouse");
    CHECK(realmrun_input_is_selected(&set, REALMRUN_INPUT_MOUSE));
}

static void test_parse_invalid(void)
{
    realmrun_input_error err;

    /* Unknown class: line-numbered error, token echoed. */
    CHECK(parse_err("controller,gamepad", &err) == REALMRUN_E_INVALID);
    CHECK(err.line == 42);
    CHECK(strcmp(err.token, "gamepad") == 0);
    CHECK(err.column == 12);             /* 1-based offset of "gamepad" */
    CHECK(err.message[0] != '\0');

    /* 'auto' is NOT documented as an input= value -> rejected as unknown. */
    CHECK(parse_err("auto", &err) == REALMRUN_E_INVALID);
    CHECK(strcmp(err.token, "auto") == 0);

    /* Empty value / all whitespace. */
    CHECK(parse_err("", &err) == REALMRUN_E_INVALID);
    CHECK(parse_err("   ", &err) == REALMRUN_E_INVALID);

    /* Stray / leading / trailing commas. */
    CHECK(parse_err("controller,,touch", &err) == REALMRUN_E_INVALID);
    CHECK(parse_err(",controller", &err) == REALMRUN_E_INVALID);
    CHECK(parse_err("controller,", &err) == REALMRUN_E_INVALID);

    /* NULL err is tolerated. */
    CHECK(parse_err("bogus", NULL) == REALMRUN_E_INVALID);

    /* An over-long unknown token is truncated into err.token, no overflow. */
    CHECK(parse_err("thisisaverylongunknownclass", &err) == REALMRUN_E_INVALID);
    CHECK(strlen(err.token) < REALMRUN_INPUT_CLASS_NAME_MAX);
}

static void test_unselected_ignored(void)
{
    /* controller + mouse selected; touch/keyboard/pen/joystick are not. */
    realmrun_input_set set = parse_ok("controller,mouse");
    realmrun_input_backends bk;
    realmrun_input_backends_init(&bk, &set);
    /* A present controller keeps the guard off, so only the selection matters. */
    realmrun_input_set_present(&bk, REALMRUN_INPUT_CONTROLLER, 1);
    CHECK(!realmrun_input_guard_engaged(&bk));

    /* Selected classes deliver everywhere. */
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_CONTROLLER, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_MOUSE, REALMRUN_INPUT_SCREEN_GAME));

    /* Unselected pen/joystick/keyboard are ignored even in the UI (no guard). */
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_PEN, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_PEN, REALMRUN_INPUT_SCREEN_UI));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_JOYSTICK, REALMRUN_INPUT_SCREEN_UI));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_KEYBOARD, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_KEYBOARD, REALMRUN_INPUT_SCREEN_UI));
}

static void test_unselected_touch_ui_fallback(void)
{
    /* controller-only, but a pad is present so the guard is OFF. Touch is not
     * selected: it still reaches UI screens, but never the map (ARCHITECTURE). */
    realmrun_input_set set = parse_ok("controller");
    realmrun_input_backends bk;
    realmrun_input_backends_init(&bk, &set);
    realmrun_input_set_present(&bk, REALMRUN_INPUT_CONTROLLER, 1);
    CHECK(!realmrun_input_guard_engaged(&bk));

    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_UI));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_MOUSE, REALMRUN_INPUT_SCREEN_UI));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_MOUSE, REALMRUN_INPUT_SCREEN_GAME));
    /* Keyboard has no UI-only fallback outside the guard. */
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_KEYBOARD, REALMRUN_INPUT_SCREEN_UI));
}

static void test_guard_engage_and_release(void)
{
    /* Controller-only set, no pad present -> guard engages. */
    realmrun_input_set set = parse_ok("controller");
    realmrun_input_backends bk;
    realmrun_input_backends_init(&bk, &set);
    CHECK(realmrun_input_guard_engaged(&bk));   /* starts with 0 devices present */

    /* Under the guard touch/mouse/keyboard are a full fallback, everywhere. */
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_MOUSE, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_KEYBOARD, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_UI));
    /* ...but the guard never re-enables pen/joystick. */
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_PEN, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_JOYSTICK, REALMRUN_INPUT_SCREEN_GAME));

    /* Hotplug of the selected controller releases the guard. */
    realmrun_input_device_added(&bk, REALMRUN_INPUT_CONTROLLER);
    CHECK(!realmrun_input_guard_engaged(&bk));
    /* Fallback withdraws from the map; touch keeps its UI fallback. */
    CHECK(!realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_GAME));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_UI));

    /* Unplug again -> guard re-engages. */
    realmrun_input_device_removed(&bk, REALMRUN_INPUT_CONTROLLER);
    CHECK(realmrun_input_guard_engaged(&bk));
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_GAME));
}

static void test_guard_ignores_unselected_hotplug(void)
{
    /* controller-only; a controller is NOT present, but a joystick (unselected)
     * is. The guard must stay engaged: an unselected device is not usable, so
     * "controller hotplug relevant only when selected" holds. */
    realmrun_input_set set = parse_ok("controller");
    realmrun_input_backends bk;
    realmrun_input_backends_init(&bk, &set);
    realmrun_input_device_added(&bk, REALMRUN_INPUT_JOYSTICK);   /* unselected */
    CHECK(realmrun_input_guard_engaged(&bk));
    realmrun_input_device_added(&bk, REALMRUN_INPUT_CONTROLLER); /* selected */
    CHECK(!realmrun_input_guard_engaged(&bk));
}

static void test_options_reachable_by_touch(void)
{
    /* The key D-015 promise: the options/UI screen is reachable by touch/mouse
     * in every configuration, so the user can never be locked out. */
    const char *configs[] = {
        "controller",                       /* guard engages with no pad */
        "controller,keyboard",
        "joystick",
        "controller,touch,mouse,keyboard",  /* preset default */
        "pen",
    };
    for (size_t i = 0; i < sizeof(configs) / sizeof(configs[0]); i++) {
        realmrun_input_set set = parse_ok(configs[i]);
        realmrun_input_backends bk;
        realmrun_input_backends_init(&bk, &set);
        /* No device present yet (worst case: fresh boot, nothing detected). */
        CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_UI));
        CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_MOUSE, REALMRUN_INPUT_SCREEN_UI));
    }
}

static void test_shared_selected_keeps_guard_off(void)
{
    /* With touch selected and a touch device present, the guard is off even
     * though no controller is attached: a selected shared class counts. */
    realmrun_input_set set = parse_ok("controller,touch");
    realmrun_input_backends bk;
    realmrun_input_backends_init(&bk, &set);
    realmrun_input_set_present(&bk, REALMRUN_INPUT_TOUCH, 1);
    CHECK(!realmrun_input_guard_engaged(&bk));
    /* Selected touch delivers on the map too. */
    CHECK(realmrun_input_accepts(&bk, REALMRUN_INPUT_TOUCH, REALMRUN_INPUT_SCREEN_GAME));
}

int main(void)
{
    test_class_names();
    test_class_device_kind();
    test_parse_valid();
    test_parse_invalid();
    test_unselected_ignored();
    test_unselected_touch_ui_fallback();
    test_guard_engage_and_release();
    test_guard_ignores_unselected_hotplug();
    test_options_reachable_by_touch();
    test_shared_selected_keeps_guard_off();
    TEST_EXIT();
}
