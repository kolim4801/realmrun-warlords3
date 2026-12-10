/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_CONTROLLER_H
#define REALMRUN_CONTROLLER_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "seats.h"

/* Game-controller input layer (T-M2-03), pure C11, no SDL.
 *
 * Three concerns, all SDL-free so they are unit-testable on a box without SDL
 * headers (the SDL2 glue lives in src/platform/sdl_controller.c, built only
 * with SDL2):
 *
 *   1. An abstract controller model shaped like SDL_GameController (A/B/X/Y,
 *      Back/Guide/Start, stick clicks L3/R3, shoulders LB/RB, D-pad, the two
 *      triggers surfaced as buttons, two analog sticks) but with our own names,
 *      so nothing here depends on SDL enum values. The platform layer maps
 *      SDL_CONTROLLER_BUTTON_* / _AXIS_* onto these.
 *
 *   2. A two-layer action layout ("base" + a hold-shift layer), the default
 *      being `claw-default` = the owner's AntiMicroX Claw profile
 *      (docs/settings-inventory.md §Controller). The layout is a plain data
 *      table with an id, (de)serialisable as our own key=value text so the
 *      controller mapper (T-M2-07, D-014) can load/save per-GUID overrides and
 *      reset to default. A controller action is, like the AntiMicroX profile,
 *      mostly a keyboard key or mouse button plus the two analog stick roles
 *      (virtual pointer / map scroll) and two engine-level actions (on-screen
 *      keyboard, layer shift).
 *
 *   3. A stateful event->action mapper. Button events resolve through the
 *      active layer (the hold-shift button switches layers live, mid-press).
 *      The analog sticks drive the virtual cursor / map scroll with a radial
 *      deadzone and an acceleration curve; because the engine is event-driven
 *      with no internal timers (docs/DECISIONS.md D-016) the mapper keeps NO
 *      timers of its own: exactly like src/core/touch.h, the caller passes
 *      `now_ms`, asks realmrun_ctrl_next_deadline() for the next tick time and
 *      calls realmrun_ctrl_tick() at that deadline (or on the next event). The
 *      deadline plugs into src/core/frame_pacing.h.
 *
 * Hotplug (SDL_CONTROLLERDEVICEADDED/REMOVED) is tracked by a small manager
 * keyed by SDL joystick instance id; it forwards add/remove to the seat manager
 * (src/core/seats.h) so a pad can re-bind to its seat by GUID+serial (D-017). */

/* ------------------------------------------------------------------ model */

/* Abstract buttons (SDL_GameController-shaped, own names). The two triggers are
 * surfaced here as buttons: the platform layer turns a trigger axis crossing
 * `trigger_threshold` into a press/release (settings-inventory: LT/RT click). */
typedef enum {
    REALMRUN_CBTN_A = 0,
    REALMRUN_CBTN_B,
    REALMRUN_CBTN_X,
    REALMRUN_CBTN_Y,
    REALMRUN_CBTN_BACK,
    REALMRUN_CBTN_GUIDE,
    REALMRUN_CBTN_START,
    REALMRUN_CBTN_L3,          /* left stick click */
    REALMRUN_CBTN_R3,          /* right stick click */
    REALMRUN_CBTN_LB,          /* left shoulder */
    REALMRUN_CBTN_RB,          /* right shoulder (claw-default: the layer-shift button) */
    REALMRUN_CBTN_DPAD_UP,
    REALMRUN_CBTN_DPAD_DOWN,
    REALMRUN_CBTN_DPAD_LEFT,
    REALMRUN_CBTN_DPAD_RIGHT,
    REALMRUN_CBTN_LTRIGGER,    /* left trigger as a button */
    REALMRUN_CBTN_RTRIGGER,    /* right trigger as a button */
    REALMRUN_CBTN_COUNT,
} realmrun_ctrl_button;

/* Analog stick axes (SDL_CONTROLLER_AXIS_* for the sticks; triggers are above). */
typedef enum {
    REALMRUN_CAXIS_LEFTX = 0,
    REALMRUN_CAXIS_LEFTY,
    REALMRUN_CAXIS_RIGHTX,
    REALMRUN_CAXIS_RIGHTY,
    REALMRUN_CAXIS_COUNT,
} realmrun_ctrl_axis;

typedef enum {
    REALMRUN_CSTICK_LEFT = 0,
    REALMRUN_CSTICK_RIGHT,
    REALMRUN_CSTICK_COUNT,
} realmrun_ctrl_stick;

/* A stick's role in a layer. INHERIT (shift layer only) falls through to base. */
typedef enum {
    REALMRUN_CROLE_NONE = 0,
    REALMRUN_CROLE_POINTER,    /* virtual cursor movement */
    REALMRUN_CROLE_SCROLL,     /* map scroll */
    REALMRUN_CROLE_INHERIT,    /* shift layer: use the base-layer role */
} realmrun_ctrl_stick_role;

/* Our own key symbols: printable ASCII keys use their (upper-cased) ASCII code,
 * named keys use codes >= 0x100. No SDL keysym dependency. */
enum {
    REALMRUN_KEY_NONE = 0,
    REALMRUN_KEY_ESC = 0x100,
    REALMRUN_KEY_TAB,
    REALMRUN_KEY_ENTER,
    REALMRUN_KEY_SPACE,
    REALMRUN_KEY_BACKSPACE,
    REALMRUN_KEY_DELETE,
    REALMRUN_KEY_INSERT,
    REALMRUN_KEY_HOME,
    REALMRUN_KEY_END,
    REALMRUN_KEY_PAGEUP,
    REALMRUN_KEY_PAGEDOWN,
    REALMRUN_KEY_UP,
    REALMRUN_KEY_DOWN,
    REALMRUN_KEY_LEFT,
    REALMRUN_KEY_RIGHT,
    REALMRUN_KEY_F1,
    REALMRUN_KEY_F2,
    REALMRUN_KEY_F3,
    REALMRUN_KEY_F4,
    REALMRUN_KEY_F5,
    REALMRUN_KEY_F6,
    REALMRUN_KEY_F7,
    REALMRUN_KEY_F8,
    REALMRUN_KEY_F9,
    REALMRUN_KEY_F10,
    REALMRUN_KEY_F11,
    REALMRUN_KEY_F12,
    REALMRUN_KEY_LCTRL,
    REALMRUN_KEY_RCTRL,
    REALMRUN_KEY_LSHIFT,
    REALMRUN_KEY_RSHIFT,
    REALMRUN_KEY_LALT,
    REALMRUN_KEY_RALT,
};

/* Modifier bits for a KEY action (the key is pressed together with these). */
#define REALMRUN_CMOD_NONE   0u
#define REALMRUN_CMOD_CTRL   (1u << 0)
#define REALMRUN_CMOD_SHIFT  (1u << 1)
#define REALMRUN_CMOD_ALT    (1u << 2)

/* What a control does. POINTER/SCROLL are only produced by sticks (as output);
 * INHERIT is only valid for a shift-layer button binding. */
typedef enum {
    REALMRUN_CA_NONE = 0,
    REALMRUN_CA_INHERIT,       /* shift-layer button: use the base-layer binding */
    REALMRUN_CA_MOUSE_LEFT,
    REALMRUN_CA_MOUSE_RIGHT,
    REALMRUN_CA_KEY,           /* keysym `key` + `mods` */
    REALMRUN_CA_OSK,           /* toggle the on-screen keyboard */
    REALMRUN_CA_LAYER_SHIFT,   /* hold to activate the shift layer */
    REALMRUN_CA_POINTER,       /* stick output: virtual cursor delta */
    REALMRUN_CA_SCROLL,        /* stick output: map-scroll delta */
} realmrun_ctrl_action_kind;

/* One static binding stored in a layout. */
typedef struct {
    realmrun_ctrl_action_kind kind;
    int      key;              /* keysym when kind == KEY */
    unsigned mods;             /* REALMRUN_CMOD_* when kind == KEY */
} realmrun_ctrl_binding;

#define REALMRUN_CTRL_LAYERS   2
#define REALMRUN_CTRL_ID_MAX   32    /* layout id incl. NUL, e.g. "claw-default" */
#define REALMRUN_CTRL_PADS_MAX 8     /* tracked controllers (matches seats PADS_MAX) */
/* Two layers x (~17 buttons + 2 sticks) key=value lines fit here. */
#define REALMRUN_CTRL_SERIAL_CAP 4096

typedef struct {
    realmrun_ctrl_binding    buttons[REALMRUN_CBTN_COUNT];
    realmrun_ctrl_stick_role sticks[REALMRUN_CSTICK_COUNT];
} realmrun_ctrl_layer;

typedef struct {
    char id[REALMRUN_CTRL_ID_MAX];
    realmrun_ctrl_layer layers[REALMRUN_CTRL_LAYERS];   /* [0]=base, [1]=shift */
} realmrun_ctrl_layout;

/* ------------------------------------------------------------- the mapper */

/* One emitted action. For buttons `pressed` is 1 on down, 0 on up (so held
 * modifiers like LB=Ctrl and mouse-drag work); for POINTER/SCROLL `pressed` is
 * always 1 and (dx,dy) carry the movement for this tick, in game pixels. */
typedef struct {
    realmrun_ctrl_action_kind kind;
    int      pressed;
    int      key;
    unsigned mods;
    float    dx, dy;
} realmrun_ctrl_action;

typedef struct {
    float    deadzone;          /* radial, fraction 0..1 of full deflection; default 0.25 */
    float    cursor_speed;      /* pointer game px/s at full deflection; default 500 */
    float    scroll_speed;      /* scroll game px/s at full deflection; default 600 */
    float    accel_exp;         /* acceleration exponent on normalised deflection; default 1.5 */
    uint32_t repeat_ms;         /* cursor/scroll tick cadence while deflected; default 16 */
    float    trigger_threshold; /* trigger axis fraction counted as a press; default 0.5 (platform layer) */
    int32_t  axis_max;          /* full-scale axis magnitude (SDL = 32767); default 32767 */
} realmrun_ctrl_config;

typedef struct {
    const realmrun_ctrl_layout *layout;   /* not owned */
    realmrun_ctrl_config cfg;
    int layer;                            /* 0 = base, 1 = shift held */
    int shift_btn;                        /* button index whose base action is LAYER_SHIFT, or -1 */

    int32_t  raw[REALMRUN_CAXIS_COUNT];   /* last raw stick-axis values */
    int      stick_active[REALMRUN_CSTICK_COUNT];
    uint32_t stick_t[REALMRUN_CSTICK_COUNT];  /* last movement-emit baseline */
} realmrun_ctrl_state;

/* ------------------------------------------------------------ the manager */

typedef struct {
    realmrun_instance_id instance;
    int in_use;
    realmrun_ctrl_state  mapper;          /* per-pad layer + stick-repeat state */
} realmrun_ctrl_pad;

typedef struct {
    realmrun_ctrl_pad pads[REALMRUN_CTRL_PADS_MAX];
} realmrun_ctrl_manager;

/* --- layouts ---------------------------------------------------------- */

/* Pointer to the process-wide `claw-default` layout (built on first call). */
const realmrun_ctrl_layout *realmrun_ctrl_layout_claw_default(void);

/* Copy `claw-default` into *out (the mapper's "reset to default", D-014). */
void realmrun_ctrl_layout_reset(realmrun_ctrl_layout *out);

/* Serialise a layout as our own key=value text (sections [layer0]/[layer1]),
 * for $XDG_CONFIG_HOME/realmrun/controllers/<guid>.toml (T-M2-07). NUL
 * terminated; *out_len (may be NULL) = length without the NUL. */
realmrun_err realmrun_ctrl_layout_serialize(const realmrun_ctrl_layout *lay,
                                            char *buf, size_t cap, size_t *out_len);

/* Parse text produced by realmrun_ctrl_layout_serialize into *out. Unlisted
 * controls default to NONE (base) / INHERIT (shift). REALMRUN_E_INVALID on a
 * malformed line or unknown token. */
realmrun_err realmrun_ctrl_layout_deserialize(const char *text, size_t len,
                                              realmrun_ctrl_layout *out);

/* --- the mapper ------------------------------------------------------- */

void realmrun_ctrl_config_default(realmrun_ctrl_config *cfg);

/* Bind `layout` (must outlive the state) and `cfg` (NULL = defaults); resets
 * layer/stick state. */
void realmrun_ctrl_state_init(realmrun_ctrl_state *st, const realmrun_ctrl_layout *layout,
                              const realmrun_ctrl_config *cfg);

/* Feed a button edge (pressed = 1 down / 0 up). Actions are written into
 * out[0..max-1]; returns the number written (0..max). */
int realmrun_ctrl_button_event(realmrun_ctrl_state *st, realmrun_ctrl_button btn,
                               int pressed, uint32_t now_ms,
                               realmrun_ctrl_action *out, int max);

/* Feed a raw stick-axis value (SDL range, -axis_max..axis_max). Movement is not
 * emitted here (it is tick-driven); returns 0. */
int realmrun_ctrl_axis_event(realmrun_ctrl_state *st, realmrun_ctrl_axis axis,
                             int32_t value, uint32_t now_ms,
                             realmrun_ctrl_action *out, int max);

/* 1 and *out_due_ms set if a deflected stick must be ticked again (cursor /
 * scroll repeat); 0 if no stick is driving movement (block forever). */
int realmrun_ctrl_next_deadline(const realmrun_ctrl_state *st, uint32_t *out_due_ms);

/* Emit cursor/scroll movement for the time elapsed since the last tick. */
int realmrun_ctrl_tick(realmrun_ctrl_state *st, uint32_t now_ms,
                       realmrun_ctrl_action *out, int max);

int realmrun_ctrl_current_layer(const realmrun_ctrl_state *st);

/* --- the hotplug manager --------------------------------------------- */

void realmrun_ctrl_manager_init(realmrun_ctrl_manager *mgr);

/* SDL_CONTROLLERDEVICEADDED: track the pad (its own mapper state on `layout`,
 * NULL = claw-default) and, if `seats` is non-NULL, forward to the seat manager
 * (re-bind by GUID+serial; *out_rebound_side gets the side or -1). Returns
 * REALMRUN_E_OVERRUN if the pad table is full. */
realmrun_err realmrun_ctrl_added(realmrun_ctrl_manager *mgr, realmrun_seats *seats,
                                 realmrun_instance_id instance, const char *guid,
                                 const char *serial, const realmrun_ctrl_layout *layout,
                                 int *out_rebound_side);

/* SDL_CONTROLLERDEVICEREMOVED: drop the pad and, if `seats` is non-NULL, forward
 * to the seat manager (active seat -> pause, waiting seat -> flag). */
void realmrun_ctrl_removed(realmrun_ctrl_manager *mgr, realmrun_seats *seats,
                           realmrun_instance_id instance);

/* The live mapper state for a tracked pad, or NULL if it is not tracked. */
realmrun_ctrl_state *realmrun_ctrl_pad_state(realmrun_ctrl_manager *mgr,
                                             realmrun_instance_id instance);

int realmrun_ctrl_pad_count(const realmrun_ctrl_manager *mgr);

#endif
