/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_MAPPER_H
#define REALMRUN_MAPPER_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "controller.h"   /* layout model + (de)serialiser; also pulls in seats.h (GUID_MAX) */

/* Controller mapper (T-M2-07, D-014), pure C11, no SDL.
 *
 * Three SDL-free pieces the shared mapper UI (installer `realmrun --map-controller`
 * and the in-game options screen) drives; the SDL glue that actually reads a pad
 * and calls SDL_GameControllerAddMapping lives in src/platform/sdl_mapper.c:
 *
 *   1. A guided *device-mapping wizard* for an unknown pad. It walks an ordered
 *      list of SDL GameController output elements (A, B, …, dpup, leftx, …,
 *      lefttrigger), captures one physical input per element (a joystick button,
 *      hat direction, full axis, half axis or inverted axis — the platform layer
 *      turns a raw SDL joystick event into realmrun_map_input), supports
 *      skip/back/cancel and refuses a physical input already bound to another
 *      element (duplicate), and builds a valid SDL mapping string
 *      "GUID,name,a:b0,…,platform:Linux,".
 *
 *   2. *Action rebinding* over a realmrun_ctrl_layout (controller.h) for both
 *      layers of the Claw layout (base + hold-RB shift) with conflict handling:
 *      a rebind that would duplicate another button's action in the same layer is
 *      refused (default) or swapped (the clashing button takes the old binding).
 *
 *   3. A *per-GUID profile* = the SDL mapping string + the action layout, saved
 *      as $XDG_CONFIG_HOME/realmrun/controllers/<guid>.toml, loaded on hotplug
 *      (the seat manager uses the per-GUID layout) and resettable to claw-default
 *      (which removes the override file). Our own minimal TOML-subset writer /
 *      tolerant reader (no TOML library); unknown top-level keys are preserved. */

/* ------------------------------------------------------------ dimensions */

#define REALMRUN_MAP_NAME_MAX    64    /* device name inside the mapping string */
#define REALMRUN_MAP_STRING_CAP  512   /* full SDL mapping string incl. NUL */
#define REALMRUN_MAP_EXTRA_CAP   512   /* preserved unknown profile lines */
#define REALMRUN_MAP_ELEM_MAX    24    /* >= realmrun_map_element_count() */
#define REALMRUN_MAP_PATH_MAX    1024
/* Header + guid + mapping + extras + the layout body (<= REALMRUN_CTRL_SERIAL_CAP). */
#define REALMRUN_MAP_FILE_CAP    8192

/* ------------------------------------------------------- element catalogue */

typedef enum {
    REALMRUN_MAP_ELEM_BUTTON = 0,  /* a,b,x,y,back,guide,start,l3,r3,lb,rb */
    REALMRUN_MAP_ELEM_DPAD,        /* dpup,dpdown,dpleft,dpright */
    REALMRUN_MAP_ELEM_AXIS,        /* leftx,lefty,rightx,righty */
    REALMRUN_MAP_ELEM_TRIGGER,     /* lefttrigger,righttrigger */
} realmrun_map_elem_kind;

typedef struct {
    const char *sdl_name;          /* SDL output token: "a","dpup","leftx",… */
    const char *prompt;            /* human prompt, e.g. "Press A" */
    realmrun_map_elem_kind kind;
} realmrun_map_element;

/* The ordered wizard element list (process-wide constant). */
int                         realmrun_map_element_count(void);
const realmrun_map_element *realmrun_map_element_at(int i);   /* NULL out of range */

/* ----------------------------------------------- physical input descriptor */

typedef enum {
    REALMRUN_MAP_IN_NONE = 0,
    REALMRUN_MAP_IN_BUTTON,        /* joystick button -> "bN" */
    REALMRUN_MAP_IN_HAT,           /* joystick hat    -> "hN.M" (M = 1 up/2 right/4 down/8 left) */
    REALMRUN_MAP_IN_AXIS,          /* joystick axis   -> "aN", "+aN"/"-aN", optional "~" invert */
} realmrun_map_in_kind;

typedef struct {
    realmrun_map_in_kind kind;
    int index;                     /* button / hat / axis index (>= 0) */
    int hat_mask;                  /* HAT: SDL hat bitmask (1/2/4/8 or a combination) */
    int axis_half;                 /* AXIS: 0 full, +1 positive half, -1 negative half */
    int axis_invert;               /* AXIS: 1 = inverted ("~") */
} realmrun_map_input;

/* Encode one physical input as its SDL mapping token into buf (NUL terminated).
 * REALMRUN_OK, or REALMRUN_E_INVALID for a malformed descriptor, REALMRUN_E_OVERRUN
 * if it does not fit. */
realmrun_err realmrun_map_input_token(const realmrun_map_input *in, char *buf, size_t cap);

/* Classify a raw joystick axis sample as an AXIS physical input for an element
 * of `kind`. Movement is measured relative to the axis's resting value `rest`,
 * so a trigger that rests at the negative extreme reads as a normal (positive,
 * non-inverted) press rather than an inverted one. Zero-resting triggers use
 * the half axis in the direction of travel; extreme-resting triggers use the
 * full axis. Fills *out and returns 1 when
 * |value - rest| >= threshold; returns 0 (deadzone around rest, *out untouched)
 * otherwise, or for bad args (index < 0, threshold <= 0, out NULL). The platform
 * layer passes its own int16 SDL axis values and deflection threshold. */
int realmrun_map_axis_classify(realmrun_map_elem_kind kind, int axis_index,
                               int value, int rest, int threshold,
                               realmrun_map_input *out);

/* --------------------------------------------------------------- wizard */

typedef struct {
    char guid[REALMRUN_GUID_MAX];
    char name[REALMRUN_MAP_NAME_MAX];
    int  count;                    /* == realmrun_map_element_count() */
    int  cur;                      /* 0..count; cur == count -> finished */
    int  cancelled;
    realmrun_map_input bind[REALMRUN_MAP_ELEM_MAX];   /* kind NONE = skipped/unset */
} realmrun_map_wizard;

typedef enum {
    REALMRUN_MAP_CAP_OK = 0,       /* bound to the current element + advanced */
    REALMRUN_MAP_CAP_DUPLICATE,    /* input already bound elsewhere; not applied */
    REALMRUN_MAP_CAP_INVALID,      /* malformed input; not applied */
    REALMRUN_MAP_CAP_DONE,         /* wizard already finished; ignored */
} realmrun_map_capture_result;

void realmrun_map_wizard_begin(realmrun_map_wizard *w, const char *guid, const char *name);
int  realmrun_map_wizard_done(const realmrun_map_wizard *w);               /* cur >= count */
/* The element awaiting input, or NULL when the wizard is finished/cancelled. */
const realmrun_map_element *realmrun_map_wizard_current(const realmrun_map_wizard *w);
/* Bind `in` to the current element (unless it duplicates one already bound). */
realmrun_map_capture_result realmrun_map_wizard_capture(realmrun_map_wizard *w,
                                                        const realmrun_map_input *in);
void realmrun_map_wizard_skip(realmrun_map_wizard *w);     /* leave current unbound, advance */
void realmrun_map_wizard_back(realmrun_map_wizard *w);     /* step back one, clear it */
void realmrun_map_wizard_cancel(realmrun_map_wizard *w);
/* Build the SDL mapping string. Requires a finished, non-cancelled wizard;
 * REALMRUN_E_INVALID otherwise, REALMRUN_E_OVERRUN if it does not fit. */
realmrun_err realmrun_map_wizard_build(const realmrun_map_wizard *w,
                                       char *buf, size_t cap, size_t *out_len);

/* ----------------------------------------------------- action rebinding */

typedef enum {
    REALMRUN_REBIND_REFUSE = 0,    /* refuse a duplicate (leave the layout unchanged) */
    REALMRUN_REBIND_SWAP,          /* give the clashing button this button's old action */
    REALMRUN_REBIND_FORCE,         /* apply even if it duplicates */
} realmrun_rebind_policy;

/* Rebind one button's action in `layer` (0 base / 1 shift). A *conflict* is
 * another button in the same layer whose EFFECTIVE action (a shift-layer INHERIT
 * resolved against the base layer) equals `binding`; NONE/INHERIT (unbound) and
 * the stick-only POINTER/SCROLL never conflict. REFUSE returns REALMRUN_E_INVALID
 * and changes nothing; SWAP moves the old action onto the clashing button and
 * returns OK; FORCE always applies. *out_conflict (may be NULL) is the clashing
 * button index, or -1 when there is none. */
realmrun_err realmrun_map_rebind(realmrun_ctrl_layout *lay, int layer,
                                 realmrun_ctrl_button btn,
                                 const realmrun_ctrl_binding *binding,
                                 realmrun_rebind_policy policy, int *out_conflict);

/* Set a stick's role in a layer (sticks carry no conflict concept). */
realmrun_err realmrun_map_set_stick_role(realmrun_ctrl_layout *lay, int layer,
                                         realmrun_ctrl_stick stick,
                                         realmrun_ctrl_stick_role role);

/* ------------------------------------------------------- per-GUID profile */

typedef struct {
    char guid[REALMRUN_GUID_MAX];
    char sdl_mapping[REALMRUN_MAP_STRING_CAP];  /* "" = use the gamecontrollerdb default */
    realmrun_ctrl_layout layout;                /* action layout, both layers */
    char extra[REALMRUN_MAP_EXTRA_CAP];         /* preserved unknown top-level lines, verbatim */
} realmrun_map_profile;

/* Initialise to claw-default layout + empty mapping for `guid` (may be NULL/""). */
void realmrun_map_profile_default(realmrun_map_profile *p, const char *guid);
/* Reset layout + mapping to claw-default, keep the guid, drop preserved extras. */
void realmrun_map_profile_reset(realmrun_map_profile *p);

realmrun_err realmrun_map_profile_serialize(const realmrun_map_profile *p,
                                            char *buf, size_t cap, size_t *out_len);
/* Tolerant parse: unknown top-level keys preserved in `extra`; a corrupt/missing
 * layout body falls back to claw-default. Never REALMRUN_E_INVALID for a
 * recoverable issue (REALMRUN_E_NOMEM only). */
realmrun_err realmrun_map_profile_deserialize(const char *text, size_t len,
                                              realmrun_map_profile *out);

/* File IO (path-injectable). Save is atomic: write "<path>.tmp" then rename. */
realmrun_err realmrun_map_profile_save_file(const realmrun_map_profile *p, const char *path);
/* A missing file is tolerated: *out is left at claw-default and REALMRUN_E_NOT_FOUND
 * is returned; a present-but-corrupt file parses tolerantly and returns OK. */
realmrun_err realmrun_map_profile_load_file(const char *path, realmrun_map_profile *out);

/* --- XDG convenience -------------------------------------------------- */

/* Build $XDG_CONFIG_HOME/realmrun/controllers/<guid>.toml (falls back to
 * $HOME/.config). Returns 1 on success, 0 if neither env var is set. */
int realmrun_map_profile_path(const char *guid, char *buf, size_t cap);
/* Load from the XDG path (default + REALMRUN_E_NOT_FOUND when no file). */
realmrun_err realmrun_map_profile_load(const char *guid, realmrun_map_profile *out);
/* Save to the XDG path, creating realmrun/controllers/ if needed. */
realmrun_err realmrun_map_profile_save(const realmrun_map_profile *p);
/* Reset to claw-default == remove the per-GUID override file (hotplug then falls
 * back to claw-default). Missing file is success. */
realmrun_err realmrun_map_profile_remove(const char *guid);

#endif
