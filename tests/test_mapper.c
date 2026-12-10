/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp/setenv under strict POSIX */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/mapper.h"

/* ---------------------------------------------------------------- tokens */

static void chk_token(realmrun_map_in_kind kind, int index, int mask, int half,
                      int invert, const char *want)
{
    realmrun_map_input in;
    memset(&in, 0, sizeof in);
    in.kind = kind;
    in.index = index;
    in.hat_mask = mask;
    in.axis_half = half;
    in.axis_invert = invert;
    char buf[16];
    CHECK(realmrun_map_input_token(&in, buf, sizeof buf) == REALMRUN_OK);
    CHECK(strcmp(buf, want) == 0);
}

static void test_input_tokens(void)
{
    chk_token(REALMRUN_MAP_IN_BUTTON, 0, 0, 0, 0, "b0");
    chk_token(REALMRUN_MAP_IN_BUTTON, 11, 0, 0, 0, "b11");
    chk_token(REALMRUN_MAP_IN_HAT, 0, 1, 0, 0, "h0.1");   /* up */
    chk_token(REALMRUN_MAP_IN_HAT, 0, 2, 0, 0, "h0.2");   /* right */
    chk_token(REALMRUN_MAP_IN_HAT, 0, 4, 0, 0, "h0.4");   /* down */
    chk_token(REALMRUN_MAP_IN_HAT, 0, 8, 0, 0, "h0.8");   /* left */
    chk_token(REALMRUN_MAP_IN_AXIS, 2, 0, 0, 0, "a2");    /* full axis */
    chk_token(REALMRUN_MAP_IN_AXIS, 4, 0, +1, 0, "+a4");  /* positive half */
    chk_token(REALMRUN_MAP_IN_AXIS, 4, 0, -1, 0, "-a4");  /* negative half */
    chk_token(REALMRUN_MAP_IN_AXIS, 1, 0, 0, 1, "a1~");   /* inverted full */
    chk_token(REALMRUN_MAP_IN_AXIS, 0, 0, +1, 1, "+a0~"); /* inverted half */

    /* malformed descriptors */
    realmrun_map_input bad;
    char buf[16];
    memset(&bad, 0, sizeof bad);
    bad.kind = REALMRUN_MAP_IN_NONE;
    CHECK(realmrun_map_input_token(&bad, buf, sizeof buf) == REALMRUN_E_INVALID);
    memset(&bad, 0, sizeof bad);
    bad.kind = REALMRUN_MAP_IN_BUTTON;
    bad.index = -1;
    CHECK(realmrun_map_input_token(&bad, buf, sizeof buf) == REALMRUN_E_INVALID);
    memset(&bad, 0, sizeof bad);
    bad.kind = REALMRUN_MAP_IN_HAT;
    bad.index = 0;
    bad.hat_mask = 0;   /* a hat needs a direction */
    CHECK(realmrun_map_input_token(&bad, buf, sizeof buf) == REALMRUN_E_INVALID);
}

/* Regression (review P1 sdl_mapper.c:49): axis polarity is taken relative to
 * the resting value, so a trigger resting at the negative extreme maps as a
 * normal (positive, non-inverted) press rather than an inverted one. */
static void test_axis_classify(void)
{
    const int thr = 20000;
    realmrun_map_input in;

    /* trigger resting at -32768, pressed toward +: full axis, NOT inverted */
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_TRIGGER, 4, 32767, -32768, thr, &in) == 1);
    CHECK(in.kind == REALMRUN_MAP_IN_AXIS && in.index == 4);
    CHECK(in.axis_half == 0 && in.axis_invert == 0);

    /* that same trigger *at rest* is within the deadzone around rest: ignored */
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_TRIGGER, 4, -32768, -32768, thr, &in) == 0);
    /* and a half-pressed trigger (still below rest+threshold) is ignored */
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_TRIGGER, 4, -20000, -32768, thr, &in) == 0);

    /* centred stick axis: + travel -> full axis not inverted; - travel -> inverted */
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_AXIS, 0, 32000, 0, thr, &in) == 1);
    CHECK(in.axis_half == 0 && in.axis_invert == 0);
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_AXIS, 0, -32000, 0, thr, &in) == 1);
    CHECK(in.axis_half == 0 && in.axis_invert == 1);

    /* a button/dpad output takes a half axis, sign from travel away from rest */
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_BUTTON, 2, 30000, 0, thr, &in) == 1);
    CHECK(in.axis_half == +1 && in.axis_invert == 0);
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_DPAD, 2, -30000, 0, thr, &in) == 1);
    CHECK(in.axis_half == -1 && in.axis_invert == 0);

    /* jitter near centre is ignored, and bad args fail closed */
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_AXIS, 0, 100, 0, thr, &in) == 0);
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_AXIS, -1, 32000, 0, thr, &in) == 0);
    CHECK(realmrun_map_axis_classify(REALMRUN_MAP_ELEM_AXIS, 0, 32000, 0, 0, &in) == 0);
}

/* Regression: zero-resting triggers need a half axis so SDL reports zero at
 * rest. Extreme-resting triggers still need the full range and its polarity. */
static void test_trigger_ranges(void)
{
    static const struct {
        int rest, pressed, half, invert;
        const char *mapping;
    } cases[] = {
        { 0, 32767, +1, 0, "G,Pad,lefttrigger:+a4,righttrigger:+a5,platform:Linux," },
        { 0, -32768, -1, 0, "G,Pad,lefttrigger:-a4,righttrigger:-a5,platform:Linux," },
        { -32768, 32767, 0, 0, "G,Pad,lefttrigger:a4,righttrigger:a5,platform:Linux," },
        { 32767, -32768, 0, 1, "G,Pad,lefttrigger:a4~,righttrigger:a5~,platform:Linux," },
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        realmrun_map_wizard w;
        realmrun_map_wizard_begin(&w, "G", "Pad");
        int axis = 4;
        while (!realmrun_map_wizard_done(&w)) {
            const realmrun_map_element *e = realmrun_map_wizard_current(&w);
            if (e->kind != REALMRUN_MAP_ELEM_TRIGGER) {
                realmrun_map_wizard_skip(&w);
                continue;
            }
            realmrun_map_input in = { 0 };
            CHECK(realmrun_map_axis_classify(e->kind, axis, cases[i].rest,
                                             cases[i].rest, 20000, &in) == 0);
            CHECK(realmrun_map_axis_classify(e->kind, axis, cases[i].pressed,
                                             cases[i].rest, 20000, &in) == 1);
            CHECK(in.kind == REALMRUN_MAP_IN_AXIS && in.index == axis);
            CHECK(in.axis_half == cases[i].half && in.axis_invert == cases[i].invert);
            CHECK(realmrun_map_wizard_capture(&w, &in) == REALMRUN_MAP_CAP_OK);
            axis++;
        }
        char buf[REALMRUN_MAP_STRING_CAP];
        CHECK(realmrun_map_wizard_build(&w, buf, sizeof buf, NULL) == REALMRUN_OK);
        CHECK(strcmp(buf, cases[i].mapping) == 0);
    }
}

/* ---------------------------------------------------------------- wizard */

/* An input appropriate to element `i`, with a distinct physical index so the
 * capture never trips the duplicate guard. */
static realmrun_map_input input_for(int i)
{
    const realmrun_map_element *e = realmrun_map_element_at(i);
    realmrun_map_input in;
    memset(&in, 0, sizeof in);
    in.index = i;
    switch (e->kind) {
    case REALMRUN_MAP_ELEM_BUTTON:  in.kind = REALMRUN_MAP_IN_BUTTON; break;
    case REALMRUN_MAP_ELEM_DPAD:    in.kind = REALMRUN_MAP_IN_HAT; in.hat_mask = 1; break;
    case REALMRUN_MAP_ELEM_AXIS:    in.kind = REALMRUN_MAP_IN_AXIS; break;
    case REALMRUN_MAP_ELEM_TRIGGER: in.kind = REALMRUN_MAP_IN_AXIS; break;
    }
    return in;
}

static void test_wizard_build_full(void)
{
    realmrun_map_wizard w;
    realmrun_map_wizard_begin(&w, "03000000de", "Test Pad");
    CHECK(w.count == realmrun_map_element_count());

    for (int i = 0; i < w.count; i++) {
        const realmrun_map_element *e = realmrun_map_wizard_current(&w);
        CHECK(e != NULL);
        realmrun_map_input in = input_for(i);
        CHECK(realmrun_map_wizard_capture(&w, &in) == REALMRUN_MAP_CAP_OK);
    }
    CHECK(realmrun_map_wizard_done(&w));
    CHECK(realmrun_map_wizard_current(&w) == NULL);

    char buf[REALMRUN_MAP_STRING_CAP];
    size_t len = 0;
    CHECK(realmrun_map_wizard_build(&w, buf, sizeof buf, &len) == REALMRUN_OK);
    CHECK(len > 0 && buf[len] == '\0');
    CHECK(strncmp(buf, "03000000de,Test Pad,", 20) == 0);
    CHECK(strstr(buf, "a:b0,") != NULL);          /* first button */
    CHECK(strstr(buf, "dpup:h11.1,") != NULL);    /* a hat */
    CHECK(strstr(buf, "leftx:a15,") != NULL);     /* a stick axis */
    CHECK(strstr(buf, "lefttrigger:a19,") != NULL);
    CHECK(strstr(buf, "platform:Linux,") != NULL);
}

static void test_wizard_skip(void)
{
    realmrun_map_wizard w;
    realmrun_map_wizard_begin(&w, "G", "Pad");

    realmrun_map_input a = input_for(0);           /* element 0 = "a" */
    CHECK(realmrun_map_wizard_capture(&w, &a) == REALMRUN_MAP_CAP_OK);
    while (!realmrun_map_wizard_done(&w))
        realmrun_map_wizard_skip(&w);              /* skip every remaining element */

    char buf[REALMRUN_MAP_STRING_CAP];
    CHECK(realmrun_map_wizard_build(&w, buf, sizeof buf, NULL) == REALMRUN_OK);
    CHECK(strstr(buf, "a:b0,") != NULL);
    CHECK(strstr(buf, "b:") == NULL);              /* "b" was skipped -> omitted */
    CHECK(strstr(buf, "platform:Linux,") != NULL);
}

static void test_wizard_back(void)
{
    realmrun_map_wizard w;
    realmrun_map_wizard_begin(&w, "G", "Pad");

    realmrun_map_input a = input_for(0), b = input_for(1);
    CHECK(realmrun_map_wizard_capture(&w, &a) == REALMRUN_MAP_CAP_OK);   /* cur 0 -> 1 */
    CHECK(realmrun_map_wizard_capture(&w, &b) == REALMRUN_MAP_CAP_OK);   /* cur 1 -> 2 */
    CHECK(w.cur == 2);

    realmrun_map_wizard_back(&w);                                        /* cur 2 -> 1, clears [1] */
    CHECK(w.cur == 1);
    CHECK(w.bind[1].kind == REALMRUN_MAP_IN_NONE);
    CHECK(strcmp(realmrun_map_wizard_current(&w)->sdl_name, "b") == 0);

    /* re-bind the element with a different input; the old "b1" is free again */
    realmrun_map_input b2;
    memset(&b2, 0, sizeof b2);
    b2.kind = REALMRUN_MAP_IN_BUTTON;
    b2.index = 5;
    CHECK(realmrun_map_wizard_capture(&w, &b2) == REALMRUN_MAP_CAP_OK);
    CHECK(w.bind[1].index == 5);

    /* back at the very first element is a no-op */
    realmrun_map_wizard w2;
    realmrun_map_wizard_begin(&w2, "G", "Pad");
    realmrun_map_wizard_back(&w2);
    CHECK(w2.cur == 0);
}

static void test_wizard_duplicate(void)
{
    realmrun_map_wizard w;
    realmrun_map_wizard_begin(&w, "G", "Pad");

    realmrun_map_input btn3;
    memset(&btn3, 0, sizeof btn3);
    btn3.kind = REALMRUN_MAP_IN_BUTTON;
    btn3.index = 3;
    CHECK(realmrun_map_wizard_capture(&w, &btn3) == REALMRUN_MAP_CAP_OK);  /* a <- b3 */
    CHECK(w.cur == 1);

    /* same physical button for "b" is refused and does not advance */
    CHECK(realmrun_map_wizard_capture(&w, &btn3) == REALMRUN_MAP_CAP_DUPLICATE);
    CHECK(w.cur == 1);
    CHECK(strcmp(realmrun_map_wizard_current(&w)->sdl_name, "b") == 0);

    /* a different button is accepted */
    realmrun_map_input btn4 = btn3;
    btn4.index = 4;
    CHECK(realmrun_map_wizard_capture(&w, &btn4) == REALMRUN_MAP_CAP_OK);
    CHECK(w.cur == 2);
}

static void test_wizard_cancel(void)
{
    realmrun_map_wizard w;
    realmrun_map_wizard_begin(&w, "G", "Pad");
    realmrun_map_input a = input_for(0);
    CHECK(realmrun_map_wizard_capture(&w, &a) == REALMRUN_MAP_CAP_OK);

    realmrun_map_wizard_cancel(&w);
    CHECK(w.cancelled == 1);
    CHECK(realmrun_map_wizard_current(&w) == NULL);
    CHECK(realmrun_map_wizard_capture(&w, &a) == REALMRUN_MAP_CAP_DONE);

    char buf[REALMRUN_MAP_STRING_CAP];
    CHECK(realmrun_map_wizard_build(&w, buf, sizeof buf, NULL) == REALMRUN_E_INVALID);
}

/* ------------------------------------------------------ action rebinding */

static realmrun_ctrl_binding key(int k, unsigned mods)
{
    realmrun_ctrl_binding b;
    b.kind = REALMRUN_CA_KEY;
    b.key = k;
    b.mods = mods;
    return b;
}

static void test_rebind_base_conflict(void)
{
    /* claw-default base: B = Esc, X = Tab. Rebinding X to Esc clashes with B. */
    realmrun_ctrl_layout lay;
    realmrun_ctrl_layout_reset(&lay);

    realmrun_ctrl_binding esc = key(REALMRUN_KEY_ESC, 0);
    int conflict = -1;

    /* REFUSE leaves the layout untouched */
    CHECK(realmrun_map_rebind(&lay, 0, REALMRUN_CBTN_X, &esc,
                              REALMRUN_REBIND_REFUSE, &conflict) == REALMRUN_E_INVALID);
    CHECK(conflict == REALMRUN_CBTN_B);
    CHECK(lay.layers[0].buttons[REALMRUN_CBTN_X].key == REALMRUN_KEY_TAB);

    /* SWAP: X takes Esc, B takes X's old action (Tab) */
    CHECK(realmrun_map_rebind(&lay, 0, REALMRUN_CBTN_X, &esc,
                              REALMRUN_REBIND_SWAP, &conflict) == REALMRUN_OK);
    CHECK(conflict == REALMRUN_CBTN_B);
    CHECK(lay.layers[0].buttons[REALMRUN_CBTN_X].key == REALMRUN_KEY_ESC);
    CHECK(lay.layers[0].buttons[REALMRUN_CBTN_B].key == REALMRUN_KEY_TAB);

    /* FORCE: allow a deliberate duplicate */
    realmrun_ctrl_layout lay2;
    realmrun_ctrl_layout_reset(&lay2);
    CHECK(realmrun_map_rebind(&lay2, 0, REALMRUN_CBTN_X, &esc,
                              REALMRUN_REBIND_FORCE, &conflict) == REALMRUN_OK);
    CHECK(conflict == REALMRUN_CBTN_B);
    CHECK(lay2.layers[0].buttons[REALMRUN_CBTN_X].key == REALMRUN_KEY_ESC);
    CHECK(lay2.layers[0].buttons[REALMRUN_CBTN_B].key == REALMRUN_KEY_ESC);

    /* no conflict: rebinding to a fresh key just applies */
    realmrun_ctrl_binding z = key('Z', 0);
    CHECK(realmrun_map_rebind(&lay2, 0, REALMRUN_CBTN_Y, &z,
                              REALMRUN_REBIND_REFUSE, &conflict) == REALMRUN_OK);
    CHECK(conflict == -1);
    CHECK(lay2.layers[0].buttons[REALMRUN_CBTN_Y].key == 'Z');
}

static void test_rebind_shift_conflict(void)
{
    /* Shift layer: B is INHERIT -> base Esc (effective Esc); X is F2. Rebinding
     * shift X to Esc clashes with B *through* the inherited base binding. */
    realmrun_ctrl_layout lay;
    realmrun_ctrl_layout_reset(&lay);
    CHECK(lay.layers[1].buttons[REALMRUN_CBTN_B].kind == REALMRUN_CA_INHERIT);
    CHECK(lay.layers[1].buttons[REALMRUN_CBTN_X].key == REALMRUN_KEY_F2);

    realmrun_ctrl_binding esc = key(REALMRUN_KEY_ESC, 0);
    int conflict = -1;

    CHECK(realmrun_map_rebind(&lay, 1, REALMRUN_CBTN_X, &esc,
                              REALMRUN_REBIND_REFUSE, &conflict) == REALMRUN_E_INVALID);
    CHECK(conflict == REALMRUN_CBTN_B);
    CHECK(lay.layers[1].buttons[REALMRUN_CBTN_X].key == REALMRUN_KEY_F2);  /* unchanged */

    /* SWAP: X -> Esc; the clashing B gets X's old shift action (F2), stored
     * explicitly so the inherited Esc no longer collides. */
    CHECK(realmrun_map_rebind(&lay, 1, REALMRUN_CBTN_X, &esc,
                              REALMRUN_REBIND_SWAP, &conflict) == REALMRUN_OK);
    CHECK(lay.layers[1].buttons[REALMRUN_CBTN_X].key == REALMRUN_KEY_ESC);
    CHECK(lay.layers[1].buttons[REALMRUN_CBTN_B].kind == REALMRUN_CA_KEY);
    CHECK(lay.layers[1].buttons[REALMRUN_CBTN_B].key == REALMRUN_KEY_F2);
}

/* ---------------------------------------------------- profile round trip */

static void test_profile_roundtrip(void)
{
    realmrun_map_profile p;
    realmrun_map_profile_default(&p, "0300abcd");
    snprintf(p.sdl_mapping, sizeof p.sdl_mapping,
             "0300abcd,My Pad,a:b0,b:b1,leftx:a0,platform:Linux,");
    int conflict = -1;
    realmrun_ctrl_binding z = key('Z', 0);
    CHECK(realmrun_map_rebind(&p.layout, 0, REALMRUN_CBTN_Y, &z,
                              REALMRUN_REBIND_REFUSE, &conflict) == REALMRUN_OK);

    char buf[REALMRUN_MAP_FILE_CAP];
    size_t len = 0;
    CHECK(realmrun_map_profile_serialize(&p, buf, sizeof buf, &len) == REALMRUN_OK);
    CHECK(len > 0 && buf[len] == '\0');
    CHECK(strstr(buf, "sdl_mapping=0300abcd,My Pad,a:b0,") != NULL);
    CHECK(strstr(buf, "[layer0]") != NULL);
    CHECK(strstr(buf, "[layer1]") != NULL);

    realmrun_map_profile q;
    CHECK(realmrun_map_profile_deserialize(buf, len, &q) == REALMRUN_OK);
    CHECK(strcmp(q.guid, "0300abcd") == 0);
    CHECK(strcmp(q.sdl_mapping, p.sdl_mapping) == 0);
    CHECK(memcmp(&q.layout, &p.layout, sizeof q.layout) == 0);
    /* the rebind survived the round trip */
    CHECK(q.layout.layers[0].buttons[REALMRUN_CBTN_Y].key == 'Z');
}

static void test_profile_file_roundtrip(void)
{
    realmrun_map_profile p;
    realmrun_map_profile_default(&p, "0300file");
    snprintf(p.sdl_mapping, sizeof p.sdl_mapping, "0300file,FP,a:b0,platform:Linux,");

    const char *path = "test_mapper_profile.tmp";
    CHECK(realmrun_map_profile_save_file(&p, path) == REALMRUN_OK);

    realmrun_map_profile q;
    CHECK(realmrun_map_profile_load_file(path, &q) == REALMRUN_OK);
    CHECK(strcmp(q.guid, "0300file") == 0);
    CHECK(strcmp(q.sdl_mapping, p.sdl_mapping) == 0);
    CHECK(memcmp(&q.layout, &p.layout, sizeof q.layout) == 0);
    remove(path);
}

static void test_profile_reset(void)
{
    realmrun_map_profile p;
    realmrun_map_profile_default(&p, "resetme");
    snprintf(p.sdl_mapping, sizeof p.sdl_mapping, "resetme,R,a:b0,platform:Linux,");
    int conflict = -1;
    realmrun_ctrl_binding z = key('Z', 0);
    CHECK(realmrun_map_rebind(&p.layout, 0, REALMRUN_CBTN_Y, &z,
                              REALMRUN_REBIND_FORCE, &conflict) == REALMRUN_OK);

    realmrun_map_profile_reset(&p);
    CHECK(p.sdl_mapping[0] == '\0');
    CHECK(p.extra[0] == '\0');

    realmrun_ctrl_layout def;
    realmrun_ctrl_layout_reset(&def);
    CHECK(memcmp(&p.layout, &def, sizeof def) == 0);   /* back to claw-default */
}

static void test_profile_missing_and_corrupt(void)
{
    /* missing file -> claw-default + NOT_FOUND */
    realmrun_map_profile q;
    CHECK(realmrun_map_profile_load_file("no_such_mapper_file.tmp", &q)
          == REALMRUN_E_NOT_FOUND);
    realmrun_ctrl_layout def;
    realmrun_ctrl_layout_reset(&def);
    CHECK(memcmp(&q.layout, &def, sizeof def) == 0);

    /* corrupt layout body (unknown action token) is tolerated: the top-level
     * keys still parse and the layout falls back to claw-default. */
    const char *corrupt = "version=1\nguid=gc\nsdl_mapping=X\n[layer0]\na=teleport\n";
    realmrun_map_profile c;
    CHECK(realmrun_map_profile_deserialize(corrupt, strlen(corrupt), &c) == REALMRUN_OK);
    CHECK(strcmp(c.guid, "gc") == 0);
    CHECK(memcmp(&c.layout, &def, sizeof def) == 0);

    /* total garbage does not crash and yields a usable default profile */
    const char *junk = "\x01\x02 not a profile\n@@@@\n";
    realmrun_map_profile j;
    CHECK(realmrun_map_profile_deserialize(junk, strlen(junk), &j) == REALMRUN_OK);
    CHECK(memcmp(&j.layout, &def, sizeof def) == 0);
}

static void test_profile_unknown_keys_preserved(void)
{
    realmrun_map_profile p;
    realmrun_map_profile_default(&p, "keepkeys");

    char buf[REALMRUN_MAP_FILE_CAP];
    CHECK(realmrun_map_profile_serialize(&p, buf, sizeof buf, NULL) == REALMRUN_OK);

    /* inject a forward-compat key ahead of the [layer0] section */
    char text[REALMRUN_MAP_FILE_CAP];
    char *body = strstr(buf, "[layer0]");
    CHECK(body != NULL);
    size_t head = (size_t)(body - buf);
    memcpy(text, buf, head);
    int w = snprintf(text + head, sizeof text - head, "future_knob=42\n%s", body);
    CHECK(w > 0);
    size_t tlen = head + (size_t)w;

    realmrun_map_profile q;
    CHECK(realmrun_map_profile_deserialize(text, tlen, &q) == REALMRUN_OK);
    CHECK(strstr(q.extra, "future_knob=42") != NULL);

    /* a re-save keeps the unknown key */
    char out[REALMRUN_MAP_FILE_CAP];
    CHECK(realmrun_map_profile_serialize(&q, out, sizeof out, NULL) == REALMRUN_OK);
    CHECK(strstr(out, "future_knob=42") != NULL);
}

static void test_profile_xdg_save_load(void)
{
    char tmpl[] = "/tmp/realmrun_mapper_xdgXXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir)
        return;
    setenv("XDG_CONFIG_HOME", dir, 1);

    realmrun_map_profile p;
    realmrun_map_profile_default(&p, "0300xdg");
    snprintf(p.sdl_mapping, sizeof p.sdl_mapping, "0300xdg,XDG,a:b0,platform:Linux,");
    CHECK(realmrun_map_profile_save(&p) == REALMRUN_OK);   /* creates controllers/ */

    realmrun_map_profile q;
    CHECK(realmrun_map_profile_load("0300xdg", &q) == REALMRUN_OK);
    CHECK(strcmp(q.guid, "0300xdg") == 0);
    CHECK(strcmp(q.sdl_mapping, p.sdl_mapping) == 0);

    /* reset == remove the override file; a later load falls back to default */
    CHECK(realmrun_map_profile_remove("0300xdg") == REALMRUN_OK);
    realmrun_map_profile r;
    CHECK(realmrun_map_profile_load("0300xdg", &r) == REALMRUN_E_NOT_FOUND);
    realmrun_ctrl_layout def;
    realmrun_ctrl_layout_reset(&def);
    CHECK(memcmp(&r.layout, &def, sizeof def) == 0);

    /* clean up the temp tree */
    char path[REALMRUN_MAP_PATH_MAX];
    snprintf(path, sizeof path, "%s/realmrun/controllers", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/realmrun", dir);
    rmdir(path);
    rmdir(dir);
}

/* Regression (review P2 mapper.c:565): save must create the config *base* and
 * every missing ancestor, not just realmrun/controllers under an existing base.
 * A fresh account / brand-new $XDG_CONFIG_HOME has no base directory yet. */
static void test_profile_xdg_nested_base(void)
{
    char tmpl[] = "/tmp/realmrun_mapper_baseXXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL);
    if (!root)
        return;

    /* point XDG at a *non-existent* nested path under the temp root */
    char xdg[128];
    snprintf(xdg, sizeof xdg, "%s/no/such/base", root);
    setenv("XDG_CONFIG_HOME", xdg, 1);

    realmrun_map_profile p;
    realmrun_map_profile_default(&p, "0300deep");
    snprintf(p.sdl_mapping, sizeof p.sdl_mapping, "0300deep,Deep,a:b0,platform:Linux,");
    CHECK(realmrun_map_profile_save(&p) == REALMRUN_OK);   /* must mkdir -p the base */

    realmrun_map_profile q;
    CHECK(realmrun_map_profile_load("0300deep", &q) == REALMRUN_OK);
    CHECK(strcmp(q.sdl_mapping, p.sdl_mapping) == 0);

    /* tear the created tree down */
    char path[192];
    snprintf(path, sizeof path, "%s/realmrun/controllers/0300deep.toml", xdg); remove(path);
    snprintf(path, sizeof path, "%s/realmrun/controllers", xdg); rmdir(path);
    snprintf(path, sizeof path, "%s/realmrun", xdg); rmdir(path);
    snprintf(path, sizeof path, "%s/no/such/base", root); rmdir(path);
    snprintf(path, sizeof path, "%s/no/such", root); rmdir(path);
    snprintf(path, sizeof path, "%s/no", root); rmdir(path);
    rmdir(root);
}

int main(void)
{
    test_input_tokens();
    test_axis_classify();
    test_trigger_ranges();
    test_wizard_build_full();
    test_wizard_skip();
    test_wizard_back();
    test_wizard_duplicate();
    test_wizard_cancel();
    test_rebind_base_conflict();
    test_rebind_shift_conflict();
    test_profile_roundtrip();
    test_profile_file_roundtrip();
    test_profile_reset();
    test_profile_missing_and_corrupt();
    test_profile_unknown_keys_preserved();
    test_profile_xdg_save_load();
    test_profile_xdg_nested_base();
    TEST_EXIT();
}
