/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_INPUT_BACKENDS_H
#define REALMRUN_INPUT_BACKENDS_H

#include <stddef.h>
#include "error.h"
#include "seats.h"

/* Input backend selection + lock-out guard (T-M2-08, D-015), pure C11, no SDL.
 *
 * The installer writes the chosen input peripherals to the preset as a comma
 * list, `input=controller,touch,mouse,keyboard` (hardware detection pre-selects
 * what it finds, the user edits it). This module is the engine-side half of
 * D-015: it parses/validates that value, decides which backend classes are
 * enabled, filters events of unselected classes, and runs the lock-out guard so
 * the UI is never unreachable. It does NOT touch SDL: the platform input layer
 * opens/closes the real backends and counts present devices, then asks here.
 *
 * Classes (ARCHITECTURE Input model, D-015): controller, touch, mouse, keyboard,
 * pen, joystick. touch/mouse (and, under the guard, keyboard) are the shared
 * fallbacks that keep menus/options reachable.
 *
 * Lock-out guard (ARCHITECTURE "Lock-out guard"):
 *   - touch and mouse are always handled in UI screens even when unselected,
 *     but never on the map;
 *   - if NO selected class has a present device (e.g. controller-only set with
 *     the pad unplugged), touch + mouse + keyboard become a full fallback for
 *     all input until a selected device appears (hotplug releases the guard).
 * Present-device counts are supplied by the caller (no SDL here); controller
 * hotplug only matters when `controller` is selected, which falls out of the
 * guard only counting selected classes. */

typedef enum {
    REALMRUN_INPUT_CONTROLLER = 0,
    REALMRUN_INPUT_TOUCH,
    REALMRUN_INPUT_MOUSE,
    REALMRUN_INPUT_KEYBOARD,
    REALMRUN_INPUT_PEN,
    REALMRUN_INPUT_JOYSTICK,
    REALMRUN_INPUT_CLASS_COUNT          /* not a class; array size */
} realmrun_input_class;

/* Longest documented token is "controller" (10) + NUL. */
#define REALMRUN_INPUT_CLASS_NAME_MAX 12
#define REALMRUN_INPUT_ERROR_MAX      96

/* UI screens (menus, options, mapper, dialogs, prompts) vs gameplay (the map).
 * The unselected touch/mouse fallback is allowed only in UI screens; the guard
 * lifts that restriction. */
typedef enum {
    REALMRUN_INPUT_SCREEN_GAME = 0,     /* gameplay / the map */
    REALMRUN_INPUT_SCREEN_UI,           /* menu, options, mapper, dialog, prompt */
} realmrun_input_screen;

/* The validated `input=` selection (which classes the installer chose). */
typedef struct {
    int selected[REALMRUN_INPUT_CLASS_COUNT];  /* 1 = class chosen in input= */
} realmrun_input_set;

/* Line-numbered parse error, in the style of realmrun_rul_parse's out_error_line
 * (src/core/rul.h): `line` is the 1-based config line of the input= setting,
 * echoed back from the caller; `column` is the 1-based offset of the offending
 * token within the value (0 if not token-specific). */
typedef struct {
    int  line;
    int  column;
    char token[REALMRUN_INPUT_CLASS_NAME_MAX]; /* offending token, "" if N/A */
    char message[REALMRUN_INPUT_ERROR_MAX];    /* human-readable, "" on success */
} realmrun_input_error;

/* Runtime backend state: the fixed selection plus the caller-supplied present
 * device counts, with the derived lock-out guard flag. */
typedef struct {
    realmrun_input_set set;
    int present[REALMRUN_INPUT_CLASS_COUNT];   /* devices present per class */
    int guard;                                 /* 1 = lock-out guard engaged */
} realmrun_input_backends;

/* --- class names ------------------------------------------------------ */

/* Canonical lowercase token, e.g. "controller". NULL for an out-of-range cls. */
const char *realmrun_input_class_name(realmrun_input_class cls);

/* Match a token (case-insensitive, `len` bytes, no surrounding whitespace) to a
 * class. Returns the class, or -1 if `name` is not a known class. */
int realmrun_input_class_from_name(const char *name, size_t len);

/* How a class binds to the seat manager's two device kinds (seats.h), so the
 * two modules agree without changing seat behaviour: controller/joystick are
 * per-seat CONTROLLER devices, touch/mouse/keyboard/pen are the shared KMT
 * pointer/key class. REALMRUN_DEV_NONE for an out-of-range cls. */
realmrun_device_kind realmrun_input_class_device_kind(realmrun_input_class cls);

/* --- parse / validate the input= value -------------------------------- */

/* Parse the value of an `input=` setting: a comma list of class tokens, with
 * optional surrounding whitespace around each token (e.g. "controller, touch").
 * `line` is the 1-based config line the setting sits on, used only to fill the
 * error. On success *out holds the selection and REALMRUN_OK is returned.
 *
 * Rejected with REALMRUN_E_INVALID (and *err filled, if non-NULL): an unknown
 * token (e.g. "gamepad", "auto"), an empty token (a stray/trailing comma) and
 * an empty value (at least one class is required). Duplicates are accepted
 * idempotently. `err` may be NULL. */
realmrun_err realmrun_input_parse(const char *value, size_t len, int line,
                                  realmrun_input_set *out, realmrun_input_error *err);

/* 1 if `cls` was chosen in input=. */
int realmrun_input_is_selected(const realmrun_input_set *set, realmrun_input_class cls);

/* --- runtime backends + guard ----------------------------------------- */

/* Initialise runtime state from a validated selection; all present counts 0
 * (so the guard starts engaged unless a selected class is marked present). */
void realmrun_input_backends_init(realmrun_input_backends *bk, const realmrun_input_set *set);

/* Set / adjust the number of present devices of a class (caller counts them, no
 * SDL here) and recompute the guard. set_present replaces the count; device_added
 * / device_removed are the hotplug deltas (removed clamps at 0). */
void realmrun_input_set_present(realmrun_input_backends *bk, realmrun_input_class cls, int count);
void realmrun_input_device_added(realmrun_input_backends *bk, realmrun_input_class cls);
void realmrun_input_device_removed(realmrun_input_backends *bk, realmrun_input_class cls);

/* 1 while the lock-out guard is engaged (no selected class has a present
 * device), so touch/mouse/keyboard are the full fallback. */
int realmrun_input_guard_engaged(const realmrun_input_backends *bk);

/* Event filter: 1 if an event of class `cls` should be delivered in `screen`,
 * 0 if it must be ignored. Selected classes are always delivered; an unselected
 * touch/mouse is delivered in UI screens only, unless the guard is engaged, in
 * which case touch/mouse/keyboard are delivered everywhere. Unselected
 * controller/pen/joystick are always ignored (the guard never re-enables them;
 * ARCHITECTURE lists only touch/mouse/keyboard as the fallback). */
int realmrun_input_accepts(const realmrun_input_backends *bk, realmrun_input_class cls,
                           realmrun_input_screen screen);

#endif
