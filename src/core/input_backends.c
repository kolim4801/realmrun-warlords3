/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input_backends.h"

#include <ctype.h>
#include <stdio.h>
#include <limits.h>
#include <string.h>

/* Canonical token per class; indexed by realmrun_input_class. */
static const char *const CLASS_NAMES[REALMRUN_INPUT_CLASS_COUNT] = {
    "controller",
    "touch",
    "mouse",
    "keyboard",
    "pen",
    "joystick",
};

const char *realmrun_input_class_name(realmrun_input_class cls)
{
    if (cls < 0 || cls >= REALMRUN_INPUT_CLASS_COUNT) return NULL;
    return CLASS_NAMES[cls];
}

/* Case-insensitive compare of a length-bounded token against a NUL string. */
static int token_ieq(const char *tok, size_t len, const char *name)
{
    for (size_t i = 0; i < len; i++) {
        if (!name[i]) return 0;
        if (tolower((unsigned char)tok[i]) != tolower((unsigned char)name[i])) return 0;
    }
    return name[len] == '\0';
}

int realmrun_input_class_from_name(const char *name, size_t len)
{
    if (!name) return -1;
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++) {
        if (token_ieq(name, len, CLASS_NAMES[c])) return c;
    }
    return -1;
}

realmrun_device_kind realmrun_input_class_device_kind(realmrun_input_class cls)
{
    switch (cls) {
    case REALMRUN_INPUT_CONTROLLER:
    case REALMRUN_INPUT_JOYSTICK:
        return REALMRUN_DEV_CONTROLLER;
    case REALMRUN_INPUT_TOUCH:
    case REALMRUN_INPUT_MOUSE:
    case REALMRUN_INPUT_KEYBOARD:
    case REALMRUN_INPUT_PEN:
        return REALMRUN_DEV_KMT;
    default:
        return REALMRUN_DEV_NONE;
    }
}

static void clear_error(realmrun_input_error *err, int line)
{
    if (!err) return;
    err->line = line;
    err->column = 0;
    err->token[0] = '\0';
    err->message[0] = '\0';
}

/* Record a token-specific error: copy the (possibly over-long) token truncated,
 * set the 1-based column and a message. */
static void set_token_error(realmrun_input_error *err, int line, int column,
                            const char *tok, size_t len, const char *what)
{
    if (!err) return;
    err->line = line;
    err->column = column;

    size_t n = len;
    if (n >= sizeof(err->token)) n = sizeof(err->token) - 1;
    memcpy(err->token, tok, n);
    err->token[n] = '\0';

    snprintf(err->message, sizeof(err->message), "%s '%s'", what, err->token);
}

realmrun_err realmrun_input_parse(const char *value, size_t len, int line,
                                  realmrun_input_set *out, realmrun_input_error *err)
{
    clear_error(err, line);
    if (!value || !out) {
        if (err) snprintf(err->message, sizeof(err->message), "missing input value");
        return REALMRUN_E_INVALID;
    }
    memset(out, 0, sizeof(*out));

    /* An empty or all-whitespace value selects nothing: at least one class. */
    {
        size_t ts = 0, te = len;
        while (ts < te && (value[ts] == ' ' || value[ts] == '\t')) ts++;
        while (te > ts && (value[te - 1] == ' ' || value[te - 1] == '\t')) te--;
        if (ts == te) {
            if (err)
                snprintf(err->message, sizeof(err->message),
                         "input= must list at least one class");
            return REALMRUN_E_INVALID;
        }
    }

    /* Walk the comma-separated fields. End-of-string ends the final field; a
     * trailing comma therefore yields one empty field, caught below. */
    size_t i = 0;
    for (;;) {
        size_t field_start = i;
        while (i < len && value[i] != ',') i++;
        size_t field_end = i;

        /* Trim surrounding whitespace. */
        size_t ts = field_start, te = field_end;
        while (ts < te && (value[ts] == ' ' || value[ts] == '\t')) ts++;
        while (te > ts && (value[te - 1] == ' ' || value[te - 1] == '\t')) te--;

        if (ts == te) {
            /* Empty field: a stray, leading or trailing comma. */
            if (err) {
                err->line = line;
                err->column = (int)field_start + 1;
                err->token[0] = '\0';
                snprintf(err->message, sizeof(err->message),
                         "empty input class (stray comma)");
            }
            return REALMRUN_E_INVALID;
        }

        int cls = realmrun_input_class_from_name(value + ts, te - ts);
        if (cls < 0) {
            set_token_error(err, line, (int)ts + 1, value + ts, te - ts,
                            "unknown input class");
            return REALMRUN_E_INVALID;
        }

        out->selected[cls] = 1;  /* duplicates are idempotent */

        if (i < len) { i++; continue; }  /* consumed a comma, next field */
        break;                           /* end of value */
    }

    return REALMRUN_OK;
}

int realmrun_input_is_selected(const realmrun_input_set *set, realmrun_input_class cls)
{
    if (!set || cls < 0 || cls >= REALMRUN_INPUT_CLASS_COUNT) return 0;
    return set->selected[cls] != 0;
}

/* Guard engaged iff no *selected* class has a present device. Only selected
 * classes count, so a hotplugged-but-unselected device never lifts the guard
 * ("controller hotplug relevant only when selected"). */
static void recompute_guard(realmrun_input_backends *bk)
{
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++) {
        if (bk->set.selected[c] && bk->present[c] > 0) {
            bk->guard = 0;
            return;
        }
    }
    bk->guard = 1;
}

void realmrun_input_backends_init(realmrun_input_backends *bk, const realmrun_input_set *set)
{
    if (!bk) return;
    memset(bk, 0, sizeof(*bk));
    if (set) bk->set = *set;
    recompute_guard(bk);
}

void realmrun_input_set_present(realmrun_input_backends *bk, realmrun_input_class cls, int count)
{
    if (!bk || cls < 0 || cls >= REALMRUN_INPUT_CLASS_COUNT) return;
    bk->present[cls] = count < 0 ? 0 : count;
    recompute_guard(bk);
}

void realmrun_input_device_added(realmrun_input_backends *bk, realmrun_input_class cls)
{
    if (!bk || cls < 0 || cls >= REALMRUN_INPUT_CLASS_COUNT) return;
    if (bk->present[cls] < INT_MAX) bk->present[cls]++;
    recompute_guard(bk);
}

void realmrun_input_device_removed(realmrun_input_backends *bk, realmrun_input_class cls)
{
    if (!bk || cls < 0 || cls >= REALMRUN_INPUT_CLASS_COUNT) return;
    if (bk->present[cls] > 0) bk->present[cls]--;
    recompute_guard(bk);
}

int realmrun_input_guard_engaged(const realmrun_input_backends *bk)
{
    return bk ? bk->guard : 0;
}

int realmrun_input_accepts(const realmrun_input_backends *bk, realmrun_input_class cls,
                           realmrun_input_screen screen)
{
    if (!bk || cls < 0 || cls >= REALMRUN_INPUT_CLASS_COUNT) return 0;

    if (bk->set.selected[cls]) return 1;  /* selected backends always deliver */

    /* Unselected: only touch/mouse/keyboard can ever be re-enabled, and only
     * touch/mouse have a UI-screen fallback outside the guard (ARCHITECTURE). */
    switch (cls) {
    case REALMRUN_INPUT_TOUCH:
    case REALMRUN_INPUT_MOUSE:
        if (bk->guard) return 1;                      /* full fallback everywhere */
        return screen == REALMRUN_INPUT_SCREEN_UI;    /* UI-only, never on the map */
    case REALMRUN_INPUT_KEYBOARD:
        return bk->guard ? 1 : 0;                     /* fallback only under guard */
    default:                                          /* controller/pen/joystick */
        return 0;
    }
}
