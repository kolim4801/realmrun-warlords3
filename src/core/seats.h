/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SEATS_H
#define REALMRUN_SEATS_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"
#include "scenario.h"

/* Pure seat manager for couch co-op (D-017, D-018, COUCH-COOP-PLAN.md).
 *
 * No SDL, no file dependency in the core logic: the platform input layer tags
 * every event with its source (a controller instance id, or the single shared
 * keyboard/mouse/touch class "KMT") and the game calls into this module to find
 * out which seat the event belongs to. A "seat" is one human player; AI sides
 * need no seat. Seats live on scenario sides: a side is either not-used, played
 * by a human (a seat), or played by the AI at one of three levels.
 *
 * This module owns all seat<->device state (bind/claim/unbind, hotplug, the
 * active seat for turn-bound routing) and the D-018 game-start setup (auto
 * pre-fill by controller connection order, the human limit, reorder/reassign,
 * and a "same as last game" save/restore via a tiny key=value serialiser). */

#define REALMRUN_SEATS_MAX    6    /* 1-6 human players (D-017) */
#define REALMRUN_SIDES_MAX    9    /* neutral plus up to 8 empires */
#define REALMRUN_HOTSEAT_SEATS_MAX 8 /* 2..8 human sides in hotseat (S-M4-02) */
#define REALMRUN_PADS_MAX     8    /* tracked controllers (>6 so a 7th can be refused) */
#define REALMRUN_NAME_MAX     32   /* side name / player name, incl. NUL */
#define REALMRUN_GUID_MAX     33   /* SDL joystick GUID string (32 hex + NUL) */
#define REALMRUN_SERIAL_MAX   32   /* optional controller serial, "" if none */
#define REALMRUN_LAYOUT_MAX   32   /* per-seat layout override id, "" = per-GUID default */
#define REALMRUN_SEATS_SAVE_VERSION 1 /* RRST binary save section version */

/* Enough for 8 sides x ~11 key=value lines; realmrun_seats_serialize fits here. */
#define REALMRUN_SEATS_SERIAL_CAP 8192

/* Device instance ids mirror SDL joystick instance ids (non-negative). Two
 * reserved negatives flag "no device" and the shared keyboard/mouse/touch
 * class, which has no SDL instance id of its own. */
typedef int32_t realmrun_instance_id;
#define REALMRUN_INSTANCE_NONE ((realmrun_instance_id)-1)
#define REALMRUN_INSTANCE_KMT  ((realmrun_instance_id)-2)

typedef enum {
    REALMRUN_DEV_NONE = 0,
    REALMRUN_DEV_CONTROLLER,   /* an SDL game controller, bound to one seat */
    REALMRUN_DEV_KMT,          /* the shared keyboard/mouse/touch class (D-015) */
} realmrun_device_kind;

typedef enum {
    REALMRUN_SIDE_UNUSED = 0,  /* "not used" (only where the scenario allows it) */
    REALMRUN_SIDE_HUMAN,       /* a human seat plays this side */
    REALMRUN_SIDE_AI,          /* the AI plays this side */
} realmrun_side_type;

/* The original's three computer levels (FORMATS §New-game per-side setup). */
typedef enum {
    REALMRUN_AI_KNIGHT  = 1,
    REALMRUN_AI_LORD    = 2,
    REALMRUN_AI_WARLORD = 3,
} realmrun_ai_level;

/* A human seat's connection state. Non-human sides are always READY. */
typedef enum {
    REALMRUN_SEAT_READY = 0,   /* device present (or KMT), ready to play */
    REALMRUN_SEAT_PAUSED,      /* the ACTIVE seat's pad was removed mid-turn -> pause+prompt */
    REALMRUN_SEAT_FLAGGED,     /* a waiting seat's pad is gone -> reconnect or set AI (Q10) */
} realmrun_seat_state;

/* Hotseat turn-loop phase (T-M4-06, S-M4-02). */
typedef enum {
    REALMRUN_HOTSEAT_PHASE_NONE = 0,    /* turn loop not started yet */
    REALMRUN_HOTSEAT_PHASE_BANNER,      /* hand-over banner up before human turn (sprites/stack palette hidden) */
    REALMRUN_HOTSEAT_PHASE_MODALS,      /* banner dismissed; start-of-turn modals up */
    REALMRUN_HOTSEAT_PHASE_PLAYING,     /* active human turn play */
    REALMRUN_HOTSEAT_PHASE_AI,          /* AI side turn in progress (auto-advances) */
    REALMRUN_HOTSEAT_PHASE_DEFEAT,      /* last human side eliminated -> defeat state */
} realmrun_hotseat_phase;

/* One scenario side. When type == HUMAN the seat fields below are live. */
typedef struct {
    char name[REALMRUN_NAME_MAX];   /* side name, renamable */
    int  colour;                    /* side colour index (cursor tint / banner) */
    int  allow_unused;              /* scenario permits "not used" for this side */
    realmrun_side_type type;
    realmrun_ai_level  ai_level;    /* meaningful when type == AI */

    /* Seat fields, meaningful only when type == HUMAN: */
    int  player;                    /* 1-based player number ("who is player 1") */
    char player_name[REALMRUN_NAME_MAX];
    realmrun_device_kind dev_kind;  /* CONTROLLER or KMT */
    realmrun_instance_id instance;  /* live instance id, or NONE while disconnected */
    char guid[REALMRUN_GUID_MAX];   /* controller GUID, for re-binding */
    char serial[REALMRUN_SERIAL_MAX];
    char layout[REALMRUN_LAYOUT_MAX];
    realmrun_seat_state state;

    /* Turn-loop / hotseat state (T-M4-06, S-M4-02): */
    int      eliminated;            /* 1 if resigned or eliminated, 0 if alive */
    int      has_capital;           /* 1 if side capital coordinates are set */
    uint16_t capital_x;             /* side capital tile X (camera target on hand-over) */
    uint16_t capital_y;             /* side capital tile Y (camera target on hand-over) */
} realmrun_side;

/* Compact seat-table entry for 2..8 human sides (T-M4-06). */
typedef struct {
    int                  seat;      /* 1-based human seat number (1..8) */
    int                  side;      /* side index (0..side_count-1) */
    int                  colour;    /* colour slot (0..7 / 0..255) */
    realmrun_instance_id instance;  /* claimed controller id, REALMRUN_INSTANCE_KMT, or REALMRUN_INSTANCE_NONE */
    realmrun_device_kind dev_kind;  /* CONTROLLER or KMT */
    realmrun_seat_state  state;     /* READY, PAUSED, FLAGGED */
    int                  eliminated;/* 1 if resigned/eliminated, 0 if alive */
    uint16_t             capital_x; /* side capital tile X */
    uint16_t             capital_y; /* side capital tile Y */
    char                 name[REALMRUN_NAME_MAX]; /* seat / player name */
} realmrun_seat_entry;

typedef struct {
    realmrun_instance_id instance;
    char guid[REALMRUN_GUID_MAX];
    char serial[REALMRUN_SERIAL_MAX];
    int  connected;
    int  connect_order;             /* monotonic, for connection-order pre-fill */
} realmrun_pad;

typedef enum {
    REALMRUN_INACTIVE_IGNORE = 0,   /* inactive pads dropped (default, D-017 Q5) */
    REALMRUN_INACTIVE_READONLY,     /* inactive pads limited to look/info, no orders */
} realmrun_inactive_mode;

typedef struct {
    realmrun_side sides[REALMRUN_SIDES_MAX];
    int side_count;

    realmrun_pad  pads[REALMRUN_PADS_MAX];
    int next_connect_order;

    int active;                     /* active side index, or -1 (setup / no turn) */
    realmrun_inactive_mode inactive_mode;

    /* Hotseat turn-loop state (T-M4-06, S-M4-02): */
    int                    hotseat_mode;         /* 1 = allow 2..8 human sides regardless of pad count */
    realmrun_hotseat_phase phase;                /* current turn phase */
    int                    turn;                 /* 1-based hotseat round counter */
    int                    banner_up;            /* 1 while hand-over banner is shown */
    int                    modals_up;            /* 1 while start-of-turn modals are shown */
    int                    defeat;               /* 1 when last human side is eliminated */
    int                    sprites_hidden;       /* 1 while hand-over banner is up (privacy) */
    int                    stack_palette_hidden; /* 1 while hand-over banner is up (privacy) */
    uint16_t               camera_x;             /* camera target tile X (= active side capital X) */
    uint16_t               camera_y;             /* camera target tile Y (= active side capital Y) */
    int                    ai_turns_advanced;    /* count of AI turns auto-advanced between humans */
    int                    ai_side;              /* current AI side index during PHASE_AI, or -1 */
    int                    session_attached;     /* 1 while attached to a live realmrun_session */
    int                    slot_indexed;         /* 1 when populated as 0-based slots by realmrun_newgame_setup_apply_seats */
    int                    setup_ai_levels;      /* 1 when per-side ai_level values came from a realmrun_newgame_setup */
} realmrun_seats;

/* Where an input event should go (COUCH-COOP-PLAN §2-4). */
typedef enum {
    REALMRUN_ROUTE_IGNORE = 0,  /* dropped (inactive pad in ignore mode, idle unclaimed pad) */
    REALMRUN_ROUTE_ACTIVE,      /* delivered to the active seat */
    REALMRUN_ROUTE_READONLY,    /* delivered to an inactive seat, look/info only */
    REALMRUN_ROUTE_CLAIM,       /* button press on an unclaimed pad -> offer to join/claim */
} realmrun_route;

typedef struct {
    realmrun_device_kind kind;
    realmrun_instance_id instance;  /* the controller's id; ignored for KMT */
    int is_button_press;            /* a press (can claim a pad / dismiss a banner) */
} realmrun_input_event;

/* --- lifecycle / scenario --------------------------------------------- */

/* Reset `m` for a scenario with `side_count` sides (clamped 1..REALMRUN_SIDES_MAX).
 * All sides start as AI at Knight; fill names/colours with set_side_meta. */
void realmrun_seats_init(realmrun_seats *m, int side_count);

realmrun_err realmrun_seats_set_side_meta(realmrun_seats *m, int side,
                                          const char *name, int colour, int allow_unused);

/* --- controllers / hotplug -------------------------------------------- */

/* Register a connected controller. If its GUID (+serial) matches a disconnected
 * seat it is re-bound to it (reconnect) and *out_rebound_side is that side; else
 * the pad is left unclaimed and *out_rebound_side is -1. out_rebound_side may be
 * NULL. Returns REALMRUN_E_OVERRUN if the tracking table is full. */
realmrun_err realmrun_seats_pad_added(realmrun_seats *m, realmrun_instance_id instance,
                                      const char *guid, const char *serial,
                                      int *out_rebound_side);

/* Mark a controller gone. Any seat bound to it loses its instance and becomes
 * PAUSED (if it is the active seat) or FLAGGED (a waiting seat). */
void realmrun_seats_pad_removed(realmrun_seats *m, realmrun_instance_id instance);

int realmrun_seats_pad_count(const realmrun_seats *m);   /* connected controllers */

/* --- D-018 setup ------------------------------------------------------ */

/* Auto pre-fill: one human seat per connected controller in connection order
 * (player 1 = first connected), every remaining side AI at `default_ai`. With
 * zero controllers, a single human seat on the shared KMT device, so the game
 * is always playable. Caps humans at min(pads, side_count, SEATS_MAX). */
void realmrun_seats_prefill(realmrun_seats *m, realmrun_ai_level default_ai);

/* Human seat limit = connected controllers (capped at SEATS_MAX); 0 pads -> 1. */
int realmrun_seats_human_limit(const realmrun_seats *m);
int realmrun_seats_human_count(const realmrun_seats *m);

/* Start enabled: >=1 human seat, humans <= limit, every seat resolved
 * (none PAUSED/FLAGGED). */
int realmrun_seats_can_start(const realmrun_seats *m);

/* Turn a side human (assigns the next player number; device defaults to KMT,
 * re-bind with realmrun_seats_bind). Refused past the human limit. */
realmrun_err realmrun_seats_set_human(realmrun_seats *m, int side);
realmrun_err realmrun_seats_set_ai(realmrun_seats *m, int side, realmrun_ai_level level);
realmrun_err realmrun_seats_set_unused(realmrun_seats *m, int side);

/* Bind a device to a human side. For a controller, pass the live instance id,
 * GUID and (possibly empty) serial; for KMT, instance/guid/serial are ignored. */
realmrun_err realmrun_seats_bind(realmrun_seats *m, int side, realmrun_device_kind kind,
                                 realmrun_instance_id instance,
                                 const char *guid, const char *serial);

/* Claim an unclaimed connected pad for a new seat on the lowest free side (the
 * zero-setup join flow). *out_side gets the side index. */
realmrun_err realmrun_seats_claim(realmrun_seats *m, realmrun_instance_id instance,
                                  int *out_side);

/* Claim an unclaimed connected pad for a specific (usually FLAGGED) seat -- the
 * "press a button to claim seat N" reconnect prompt. */
realmrun_err realmrun_seats_claim_side(realmrun_seats *m, realmrun_instance_id instance,
                                       int side);

realmrun_err realmrun_seats_rename(realmrun_seats *m, int side, const char *player_name);

/* Swap the player numbers of two human sides (reorder who is player 1, 2, ...). */
realmrun_err realmrun_seats_reorder(realmrun_seats *m, int side_a, int side_b);

/* --- turn-bound routing ----------------------------------------------- */

void realmrun_seats_set_inactive_mode(realmrun_seats *m, realmrun_inactive_mode mode);

/* Activate seat N on turn start (side index), or -1 for "no active seat". */
realmrun_err realmrun_seats_activate(realmrun_seats *m, int side);
int realmrun_seats_active(const realmrun_seats *m);
int realmrun_seats_is_paused(const realmrun_seats *m);   /* active seat's pad gone */

/* Route one tagged input event. *out_side (may be NULL) is the target seat, or
 * -1. The shared KMT class always routes to the active seat, so touch/mouse can
 * always reach a pause prompt or the setup UI (lock-out guard, D-015). */
realmrun_route realmrun_seats_route(const realmrun_seats *m, const realmrun_input_event *ev,
                                    int *out_side);

/* --- "same as last game" (last-setup.toml) ---------------------------- */

/* Serialise the current side/seat assignment into `buf` as our own minimal
 * key=value text (no TOML library). Writes a NUL-terminated string; *out_len
 * (may be NULL) gets the length without the NUL. REALMRUN_E_OVERRUN if `cap`
 * is too small. Connection-transient state (live instance ids) is not stored. */
realmrun_err realmrun_seats_serialize(const realmrun_seats *m, char *buf, size_t cap,
                                      size_t *out_len);

/* Parse text produced by realmrun_seats_serialize. All human controller seats
 * come back disconnected (FLAGGED, instance NONE) so that re-adding the matching
 * pads (realmrun_seats_pad_added) re-binds them by GUID+serial; KMT seats come
 * back READY. REALMRUN_E_INVALID on malformed input. */
realmrun_err realmrun_seats_deserialize(const char *text, size_t len, realmrun_seats *out);

/* Thin stdio wrappers for last-setup.toml. */
realmrun_err realmrun_seats_save_file(const realmrun_seats *m, const char *path);
realmrun_err realmrun_seats_load_file(const char *path, realmrun_seats *out);

/* --- hotseat setup (2..8 human sides), turn-loop & save (T-M4-06) -----
 *
 * Canonical side-index mapping between `realmrun_seats` and `realmrun_game`:
 * - When `realmrun_seats` is attached to a `realmrun_session` /
 *   `realmrun_frontend_session`, `seats.sides[s]` maps 1:1 to `game.sides[s]`
 *   for `0 <= s < game.side_count`:
 *     * `s == 0` (`REALMRUN_SIDE_NEUTRAL`) is neutral (`REALMRUN_SIDE_UNUSED`);
 *     * `1 <= s < game.side_count` are empire sides (`REALMRUN_SIDE_HUMAN` or
 *       `REALMRUN_SIDE_AI` when active in the scenario, `REALMRUN_SIDE_UNUSED`
 *       when inactive at scenario start, `eliminated = 1` when eliminated mid-game).
 * - Before initial attach, standalone `realmrun_seats` setup (`prefill` or
 *   0-based `assign_human`) may place humans starting at `sides[0]` or on an
 *   inactive scenario side; initial attach maps configured humans onto active
 *   empire sides in order, sets slot 0 and inactive scenario sides to
 *   `REALMRUN_SIDE_UNUSED`, and resets stale `eliminated`/`defeat` flags on
 *   active empire sides. */

/* Enable or disable hotseat mode (`enabled != 0` lifts the human seat limit to
 * `m->side_count` up to REALMRUN_SIDES_MAX = 8, allowing 2..8 human sides on one
 * machine regardless of gamepad count per S-M4-02). */
void realmrun_seats_set_hotseat(realmrun_seats *m, int enabled);

/* Configure `side` (0..side_count-1) as a human seat in the hotseat seat table:
 * sets `name` (both side name and player_name when non-NULL/non-empty), `colour`
 * slot (when >= 0), and claimed controller (`controller_instance >= 0` binds that
 * controller id, registering it if not yet in `pads[]`; `REALMRUN_INSTANCE_KMT` or
 * `REALMRUN_INSTANCE_NONE` binds shared KMT). Enables hotseat_mode so 2..8 human
 * sides are supported. */
realmrun_err realmrun_seats_assign_human(realmrun_seats *m, int side,
                                         const char *name, int colour,
                                         realmrun_instance_id controller_instance);

/* Fill `out[0..max_entries-1]` with all human seats in side order and return the
 * total number of human seats in `m` (`out` may be NULL when `max_entries == 0`). */
int realmrun_seats_table(const realmrun_seats *m, realmrun_seat_entry *out,
                         int max_entries);

/* Fill `*out` for a specific human `side` (0..side_count-1). Returns
 * REALMRUN_E_INVALID if `side` is out of range or not a human side. */
realmrun_err realmrun_seats_get_seat(const realmrun_seats *m, int side,
                                     realmrun_seat_entry *out);

/* Count of human sides that are still alive (`type == HUMAN && !eliminated`). */
int realmrun_seats_alive_human_count(const realmrun_seats *m);

/* Set or query the capital tile coordinate for `side` (camera target on turn
 * hand-over, S-M4-02 §3). */
realmrun_err realmrun_seats_set_capital(realmrun_seats *m, int side,
                                        uint16_t x, uint16_t y);
realmrun_err realmrun_seats_get_capital(const realmrun_seats *m, int side,
                                        uint16_t *out_x, uint16_t *out_y);

/* Turn-start hook for `side`:
 * - For a live HUMAN side: activates its seat, sets camera target `(camera_x,
 *   camera_y)` to that side's capital, and raises the hand-over banner state
 *   (`phase = BANNER`, `banner_up = 1`, `sprites_hidden = 1`,
 *   `stack_palette_hidden = 1`, `modals_up = 0`).
 * - For a live AI side: clears active human seat and sets `phase = AI`. */
realmrun_err realmrun_seats_begin_turn(realmrun_seats *m, int side);

/* Start Turn 1 of the hotseat turn loop: auto-advances any leading AI sides and
 * begins the first live human side's turn with the hand-over banner raised. */
realmrun_err realmrun_seats_start_game(realmrun_seats *m);

/* Advance from the current side's turn to the next live human side's turn:
 * consecutive AI sides between humans auto-advance (`ai_turns_advanced` incremented),
 * wrapping rounds (`turn` incremented on wrap). If no human side remains alive,
 * transitions to `REALMRUN_HOTSEAT_PHASE_DEFEAT` (`defeat = 1`). */
realmrun_err realmrun_seats_advance_turn(realmrun_seats *m);

/* Confirm input while the hand-over banner is up: dismisses the banner, restores
 * tactical sprites and stack palette visibility (`sprites_hidden = 0`,
 * `stack_palette_hidden = 0`), and transitions to start-of-turn modals
 * (`phase = MODALS`, `modals_up = 1`). Blocked (returns 0) if the active seat is
 * paused due to controller disconnect. Returns 1 if dismissed, 0 otherwise. */
int realmrun_seats_confirm_banner(realmrun_seats *m);

/* Route `ev` and, if it is a button press routed to the active seat (and not
 * paused), dismiss the hand-over banner as above. Returns 1 if dismissed. */
int realmrun_seats_confirm_banner_event(realmrun_seats *m,
                                        const realmrun_input_event *ev);

/* Dismiss start-of-turn modals (`phase == MODALS` -> `phase = PLAYING`,
 * `modals_up = 0`). Blocked while paused. Returns 1 if dismissed, 0 otherwise. */
int realmrun_seats_dismiss_modals(realmrun_seats *m);

/* Step confirm: if `banner_up`, calls `realmrun_seats_confirm_banner`; else if
 * `modals_up`, calls `realmrun_seats_dismiss_modals`. Returns 1 on transition. */
int realmrun_seats_confirm(realmrun_seats *m);

int realmrun_seats_banner_up(const realmrun_seats *m);
int realmrun_seats_modals_up(const realmrun_seats *m);
int realmrun_seats_sprites_hidden(const realmrun_seats *m);
int realmrun_seats_stack_palette_hidden(const realmrun_seats *m);
void realmrun_seats_camera_target(const realmrun_seats *m,
                                  uint16_t *out_x, uint16_t *out_y);

/* Resign `side` (must be a live human side) or eliminate any live `side`:
 * marks the side eliminated, releases its controller claim, and if `0` human
 * sides remain alive transitions immediately to `REALMRUN_HOTSEAT_PHASE_DEFEAT`
 * (`defeat = 1`); otherwise, if `side` was the active side, advances the turn to
 * the next live human side (stepping any AI sides in between). */
realmrun_err realmrun_seats_resign(realmrun_seats *m, int side);
realmrun_err realmrun_seats_eliminate(realmrun_seats *m, int side);
int realmrun_seats_is_defeated(const realmrun_seats *m);

/* Disconnect pause+prompt state: returns 1 when the active seat's controller
 * disconnected and the game is paused waiting for a controller to claim it.
 * `realmrun_seats_claim_active` lets ANY controller (`instance >= 0`) claim the
 * paused active seat, clearing the pause+prompt state (`state = READY`). */
int realmrun_seats_pause_prompt_up(const realmrun_seats *m);
realmrun_err realmrun_seats_claim_active(realmrun_seats *m,
                                         realmrun_instance_id instance);

/* Versioned binary save/load codec (`RRST` v1) for RRSV `REALMRUN_SAVEGAME_SEC_SEATS`:
 * stores the seat->side mapping (side type, AI level, player number, names, colour
 * slot, allow_unused, layout, eliminated, capital coords, active side, ai_side,
 * turn phase) and NEVER stores device instance ids, GUIDs, or serials. */
size_t realmrun_seats_save_size(const realmrun_seats *m);
size_t realmrun_seats_save(const realmrun_seats *m, uint8_t *buf, size_t cap);
realmrun_err realmrun_seats_load(const uint8_t *buf, size_t len, realmrun_seats *out);

/* Internal state invariant checker: returns 1 if `m` satisfies all seat/phase/
 * flag/player/device invariants (including slot-0 UNUSED when session_attached),
 * or 0 if any invariant is violated. Used by `realmrun_seats_load`, session
 * cross-validation, and unit/property tests. */
int realmrun_seats_invariants_ok(const realmrun_seats *m);

/* --- new-game seats from SIDES.DAT (T-M4-06 slice 2, S-M4-02 §2, S-M3-02c §5) ---
 *
 * Pure C11 setup model for starting a new game from parsed `SIDES.DAT` active
 * playable slots (`0..7`, `REALMRUN_SIDES_COUNT = 8`, `2..8` active; slot `8`
 * is `REALMRUN_SIDES_NEUTRAL_SLOT` and is always ignored).
 *
 * Each active playable slot gets one of the 5 level-cycler states from
 * FORMATS.md §S-M4-02 §2 / §S-M3-02c §3:
 *   Human -> Knight -> Lord -> Warlord -> Off -> Human.
 * Inactive slots in `SIDES.DAT` (`u8@0 == 0`) are locked to `REALMRUN_SLOT_OFF`
 * and are not playable. Colour is fixed by slot position (`colour[slot] == slot`,
 * 0..7). Human slots become hotseat seats in ascending slot order (`1..N`,
 * capped at `REALMRUN_SEATS_MAX = 6`); AI slots populate `ai_mask`. */

typedef enum {
    REALMRUN_SLOT_OFF = 0,        /* Off / not in play */
    REALMRUN_SLOT_HUMAN = 1,      /* Human hotseat seat */
    REALMRUN_SLOT_AI_KNIGHT = 2,  /* Computer: Knight (REALMRUN_AI_KNIGHT) */
    REALMRUN_SLOT_AI_LORD = 3,    /* Computer: Lord (REALMRUN_AI_LORD) */
    REALMRUN_SLOT_AI_WARLORD = 4, /* Computer: Warlord (REALMRUN_AI_WARLORD) */
} realmrun_slot_control;

/* Default AI control used by the provisional default level source and when an
 * on-disk candidate field is out of range or exceeds `REALMRUN_SEATS_MAX`. */
#define REALMRUN_SETUP_PROVISIONAL_AI REALMRUN_SLOT_AI_LORD

/* Source for initial per-slot control when building a new-game setup from
 * `SIDES.DAT` (FORMATS.md §S-M3-02c §5 marks the on-disk default level encoding
 * as `(?)):
 * - `REALMRUN_SETUP_SRC_PROVISIONAL` (documented provisional default): first
 *   active slot in `0..7` starts as `REALMRUN_SLOT_HUMAN`, remaining active
 *   slots start as `REALMRUN_SETUP_PROVISIONAL_AI` (`REALMRUN_SLOT_AI_LORD`).
 * - `REALMRUN_SETUP_SRC_I16_216` (Reading A in FORMATS.md §S-M3-02c §5): reads
 *   `i16@216` (`-1 -> HUMAN`, `0 -> AI_KNIGHT`, `1 -> AI_LORD`,
 *   `2 -> AI_WARLORD`; out-of-range or >6 humans fall back to
 *   `REALMRUN_SETUP_PROVISIONAL_AI`).
 * - `REALMRUN_SETUP_SRC_U16_210` (Reading B in FORMATS.md §S-M3-02c §5): reads
 *   `u16@210` (`0 -> HUMAN`, `1 -> AI_KNIGHT`, `2 -> AI_LORD`,
 *   `3 -> AI_WARLORD`; out-of-range or >6 humans fall back to
 *   `REALMRUN_SETUP_PROVISIONAL_AI`). */
typedef enum {
    REALMRUN_SETUP_SRC_PROVISIONAL = 0,
    REALMRUN_SETUP_SRC_I16_216 = 1,
    REALMRUN_SETUP_SRC_U16_210 = 2,
} realmrun_setup_level_source;

typedef struct {
    uint8_t                     active[REALMRUN_SIDES_COUNT];     /* 1 if active in SIDES.DAT */
    realmrun_slot_control       control[REALMRUN_SIDES_COUNT];    /* per-slot control (5-state) */
    int                         colour[REALMRUN_SIDES_COUNT];     /* fixed by slot index 0..7 */
    char                        name[REALMRUN_SIDES_COUNT][REALMRUN_NAME_MAX];
    char                        player_name[REALMRUN_SIDES_COUNT][REALMRUN_NAME_MAX];
    realmrun_instance_id        controller[REALMRUN_SIDES_COUNT]; /* controller id or KMT */
    realmrun_setup_level_source level_source;
} realmrun_newgame_setup;

/* Fixed colour index for playable slot `0..7` (`slot`), or `-1` if out of range
 * (including neutral slot 8). */
int realmrun_slot_fixed_colour(int slot);

/* Populate `*setup` from parsed `SIDES.DAT` (`2..8` active playable slots in
 * `0..7`; neutral slot `8` is ignored). Inactive slots are set to
 * `REALMRUN_SLOT_OFF`; active slots are initialized according to `source`.
 * Returns `REALMRUN_E_INVALID` on NULL/invalid args or if `sides` has fewer
 * than 2 active playable slots, leaving `*setup` unchanged on error. */
realmrun_err realmrun_newgame_setup_init(realmrun_newgame_setup *setup,
                                         const realmrun_sides *sides,
                                         realmrun_setup_level_source source);

/* Set the control state of playable `slot` (`0..7`). Rejects out-of-range slots
 * (including neutral slot 8), invalid `control` values, or setting an inactive
 * `SIDES.DAT` slot to anything other than `REALMRUN_SLOT_OFF`. */
realmrun_err realmrun_newgame_setup_set_slot(realmrun_newgame_setup *setup,
                                             int slot,
                                             realmrun_slot_control control);

/* Cycle an active playable `slot` (`0..7`) through the 5-state level cycler
 * (`HUMAN -> AI_KNIGHT -> AI_LORD -> AI_WARLORD -> OFF -> HUMAN` for `dir >= 0`,
 * reverse for `dir < 0`). Rejects out-of-range or inactive slots. */
realmrun_err realmrun_newgame_setup_cycle_slot(realmrun_newgame_setup *setup,
                                               int slot, int dir);

/* Validate `setup` against `sides` (when `sides != NULL`, also checks that
 * `sides` has `2..8` active playable slots in `0..7` and that `setup->active`
 * matches `SIDES.DAT` active slots, ignoring neutral slot `8`).
 * Returns `REALMRUN_E_INVALID` on:
 * - `0` humans + `0` AI (all slots `OFF`),
 * - non-boolean `active[slot]`, `active[slot]` inconsistent with `sides`, or
 *   any non-`OFF` slot that is not active (`!active[slot]`),
 * - `> REALMRUN_SEATS_MAX` (`6`) human seats,
 * - any out-of-range `control` enum value, `colour[slot] != slot`, or invalid
 *   `controller[slot] < REALMRUN_INSTANCE_KMT`. */
realmrun_err realmrun_newgame_setup_validate(const realmrun_newgame_setup *setup,
                                             const realmrun_sides *sides);

/* Validate `setup` against `sides` and atomically apply it to a detached
 * standalone `*out_seats` (`side_count = 8`, slots `0..7` in slot order:
 * humans get seat numbers `1..N` in slot order, AI slots get their chosen
 * `realmrun_ai_level`, `OFF`/inactive slots become `REALMRUN_SIDE_UNUSED`,
 * colours fixed to `0..7`, `hotseat_mode = (humans >= 2)`) and optional
 * `*out_ai_mask` (bit `s` set for each AI slot `s` in `0..7`). Rejects a
 * session-attached `out_seats` (`out_seats->session_attached != 0`). On any
 * error, `*out_seats` and `*out_ai_mask` are unchanged. */
realmrun_err realmrun_newgame_setup_apply_seats(const realmrun_newgame_setup *setup,
                                                const realmrun_sides *sides,
                                                realmrun_seats *out_seats,
                                                unsigned *out_ai_mask);

/* Build `*out_setup` from a COMPLETED interactive setup (`seats`, the D-018
 * setup-screen result — T-M4-06 slice 2 wiring): the inverse of
 * realmrun_newgame_setup_apply_seats. Each `seats->sides[slot]` type maps back
 * onto the 5-state control (HUMAN -> REALMRUN_SLOT_HUMAN carrying the seat's
 * player name + controller instance, AI -> AI_KNIGHT/LORD/WARLORD by
 * ai_level, UNUSED -> REALMRUN_SLOT_OFF); inactive `SIDES.DAT` slots are locked
 * OFF, colours stay fixed by slot and side names are carried from the seats
 * (which apply_seats filled from `sides`). A HUMAN seat whose pad is currently
 * disconnected (instance REALMRUN_INSTANCE_NONE) maps onto the shared KMT
 * device (a re-apply binds the pad again via its GUID). The result is passed
 * through realmrun_newgame_setup_validate (so > 6 humans or an all-OFF board is
 * rejected) and `*out_setup` is left untouched on any error. */
realmrun_err realmrun_newgame_setup_from_seats(const realmrun_seats *seats,
                                               const realmrun_sides *sides,
                                               realmrun_newgame_setup *out_setup);

#endif
