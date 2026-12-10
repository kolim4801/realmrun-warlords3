/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_SEAT_OVERLAY_H
#define REALMRUN_SEAT_OVERLAY_H

#include <stdint.h>
#include "error.h"
#include "redraw.h"
#include "seats.h"

/* Seat overlay: hand-over banner, per-seat cursor tint, disconnect badges
 * (docs/MASTER-PLAN.md T-M2-11; docs/DECISIONS.md D-016/D-017/D-019;
 * docs/COUCH-COOP-PLAN.md §4/§6; docs/ARCHITECTURE.md seat manager + video).
 *
 * Pure C11, no SDL. This is a *state* module driven by seat events the game
 * already has (turn hand-over, device disconnect/reconnect). It owns no seat
 * binding — that is seats.* — it only tracks what has to be drawn on top of the
 * game framebuffer and when the screen must be redrawn.
 *
 * Battery-first (D-016/D-019): every co-op interaction is an event → exactly
 * one redraw, and nothing happens while the overlay is merely *waiting* (the
 * hand-over banner blocks input and waits indefinitely for the next player's
 * confirm, costing 0 presents meanwhile). Each state change emits exactly one
 * dirty rect, forwarded to a redraw.* scheduler so the loop presents once.
 *
 * Accessibility (COUCH-COOP-PLAN §6): seat identity is ALWAYS redundant —
 * seat colour + seat number (drawn as pips, not a bundled font glyph) + a
 * per-seat icon shape. Colour is never the only signal (colour-blind safe).
 *
 * Rendering draws procedurally into a caller-provided 8bpp indexed framebuffer
 * (the game's native 640x480x8 surface, D-008/D-019): seat colour is a palette
 * index, marks (icon/pips/border) use two contrast indices from the config. No
 * game art and no bundled font are used — only filled shapes.
 *
 * Usage:
 *   realmrun_seat_overlay_init(&ov, &cfg);          // cfg.redraw = your scheduler
 *   realmrun_seat_overlay_set_seat(&ov, side, n, colour, name);  // at setup
 *   ...
 *   realmrun_seat_overlay_handover(&ov, side);      // turn start -> banner up
 *   // block map input while realmrun_seat_overlay_blocks_input(&ov)
 *   if (realmrun_seat_overlay_confirm(&ov, ev_side, is_press)) { ...take turn... }
 *   realmrun_seat_overlay_sync_seat(&ov, &seats, side); // after hotplug/claim
 *   realmrun_seat_overlay_set_cursor(&ov, cx, cy); // optional software marker
 *   realmrun_seat_overlay_render(&ov, &fb);        // on present
 *
 * Before rendering, the caller restores the scene under the dirty region;
 * this module does not retain background pixels. Consume a successful confirm
 * event here so that the same press cannot also issue a map order. Activate
 * the same side in seats.* before routing confirmation input. */

/* One overlay slot per scenario side (seats live on sides). */
#define REALMRUN_OVERLAY_MAX_SEATS REALMRUN_SIDES_MAX

/* Number of distinct non-colour icon shapes (one per seat 1..6, see D-017). */
#define REALMRUN_OVERLAY_ICONS 6

typedef struct {
    int registered;                   /* a human seat is known on this side */
    int seat_number;                  /* 1-based player number (for pips/icon) */
    int colour;                       /* palette index: seat/side colour (tint) */
    char name[REALMRUN_NAME_MAX];     /* player/side name (for a text hook) */
    int disconnected;                 /* a disconnect badge is shown */
} realmrun_overlay_seat;

typedef struct {
    int fb_w, fb_h;                   /* framebuffer size for the layout (0 -> 640x480) */
    uint8_t ink;                      /* palette index for marks (icon/pips/slash) */
    uint8_t frame;                    /* palette index for banner/badge border */
    realmrun_redraw *redraw;          /* dirty-rect sink (D-016); may be NULL */
} realmrun_seat_overlay_config;

typedef struct {
    realmrun_overlay_seat seats[REALMRUN_OVERLAY_MAX_SEATS];

    int banner_up;                    /* hand-over banner shown + blocking input */
    int banner_side;                  /* side the banner is for, or -1 */
    int active_side;                  /* active seat (cursor tint identity), or -1 */
    int cursor_x, cursor_y;           /* optional software marker; -1 = hidden */

    int fb_w, fb_h;
    uint8_t ink, frame;
    realmrun_redraw *redraw;

    uint64_t marks;                   /* count of dirty rects emitted (stats/tests) */
} realmrun_seat_overlay;

/* An 8bpp indexed framebuffer to draw into (the game's native surface). */
typedef struct {
    uint8_t *pixels;                  /* w*h (or pitch*h) palette indices */
    int w, h;
    int pitch;                        /* bytes per row; 0 -> w */
} realmrun_overlay_fb;

/* --- lifecycle -------------------------------------------------------- */

/* cfg may be NULL for all defaults (640x480, ink=255, frame=0, no redraw). */
void realmrun_seat_overlay_init(realmrun_seat_overlay *o,
                                const realmrun_seat_overlay_config *cfg);

/* Register / update a human seat's identity. Rejects side out of range, player
 * outside 1..8 (REALMRUN_HOTSEAT_SEATS_MAX) or colour outside 0..255 without
 * mutation. name may be NULL. Setup of an invisible slot emits no redraw;
 * visible identity edits emit one bounding dirty rect covering its banner,
 * badge and cursor. */
realmrun_err realmrun_seat_overlay_set_seat(realmrun_seat_overlay *o, int side,
                                            int seat_number, int colour,
                                            const char *name);

/* Event bridge: call after seats.* setup, hotplug, claim or identity edits.
 * Pulls HUMAN identity and PAUSED/FLAGGED badge state from the manager. Thus a
 * GUID+serial rebind (or explicit claim) clears only the affected seat's badge.
 * Non-human sides clear their slot, banner and active cursor. Each visible
 * change emits one bounding rect; an unchanged snapshot emits none. */
realmrun_err realmrun_seat_overlay_sync_seat(realmrun_seat_overlay *o,
                                             const realmrun_seats *m, int side);

/* --- hand-over banner (COUCH-COOP-PLAN §4) ---------------------------- */

/* Turn start: show the hand-over banner for human seat `side` and make it the
 * active (cursor-tint) seat. Blocks map input until confirmed. One redraw.
 * Refused (no state change) if `side` is not a registered seat. Repeating the
 * same pending hand-over does nothing. A new turn after confirm shows it again. */
realmrun_err realmrun_seat_overlay_handover(realmrun_seat_overlay *o, int side);

/* A routed input: `side` is the seat the event belongs to (from
 * realmrun_seats_route), is_button_press != 0 for a press. Returns 1 only when
 * this dismisses the banner — a button press from the banner's own seat. Any
 * other input (wrong seat, non-press, no banner up) returns 0 and changes
 * nothing (no redraw). Dismissing emits one redraw (to erase the banner). */
int realmrun_seat_overlay_confirm(realmrun_seat_overlay *o, int side,
                                  int is_button_press);

int realmrun_seat_overlay_banner_up(const realmrun_seat_overlay *o);
/* 1 while the banner must block game/map input (== banner_up). */
int realmrun_seat_overlay_blocks_input(const realmrun_seat_overlay *o);

/* --- disconnect badges (COUCH-COOP-PLAN §4 hotplug) ------------------- */

/* Show / clear a per-seat disconnect badge. Idempotent: a change that does not
 * flip the badge state emits no redraw. One redraw per real change. Reconnect
 * is driven by the seat manager's GUID+serial re-bind (seats.*). */
void realmrun_seat_overlay_disconnect(realmrun_seat_overlay *o, int side);
void realmrun_seat_overlay_reconnect(realmrun_seat_overlay *o, int side);
int  realmrun_seat_overlay_is_disconnected(const realmrun_seat_overlay *o, int side);

/* --- queries ---------------------------------------------------------- */

int realmrun_seat_overlay_active_side(const realmrun_seat_overlay *o);
/* Optional software cursor marker (28x28, seat colour + icon + 1..6 pips).
 * Hidden by default: leave it hidden when using an SDL hardware cursor and
 * use the active-colour query for its tint. A negative/outside position hides
 * it. Movement emits one rect covering the old and new positions. */
void realmrun_seat_overlay_set_cursor(realmrun_seat_overlay *o, int x, int y);
/* Active seat's cursor tint (palette index), or -1 if no active seat. */
int realmrun_seat_overlay_active_colour(const realmrun_seat_overlay *o);
/* A seat's colour (palette index), or -1 if `side` holds no registered seat. */
int realmrun_seat_overlay_seat_colour(const realmrun_seat_overlay *o, int side);
/* Non-colour icon shape id (0..ICONS-1) for a 1-based seat number. */
int realmrun_seat_overlay_icon_for(int seat_number);
/* Total dirty rects emitted so far (one per state change; stats/tests). */
uint64_t realmrun_seat_overlay_marks(const realmrun_seat_overlay *o);

/* Layout rectangles (also what gets marked dirty), for the loop and tests. */
realmrun_rect realmrun_seat_overlay_banner_rect(const realmrun_seat_overlay *o);
realmrun_rect realmrun_seat_overlay_badge_rect(const realmrun_seat_overlay *o, int side);
realmrun_rect realmrun_seat_overlay_cursor_rect(const realmrun_seat_overlay *o);

/* --- rendering -------------------------------------------------------- */

/* Draw the current overlay (banner + badges + active cursor marker) into `fb`.
 * All draws are clipped to the framebuffer; pitch must be 0 (meaning w) or
 * at least w bytes. Caller supplies pitch*h accessible bytes. Pure read of
 * state; marks nothing dirty, allocates nothing and never presents. Config
 * ink and frame should name contrasting palette colours; if equal, frame is
 * replaced by index ink^255. Shapes/pips have a frame-coloured backing so they
 * remain visible even when a seat uses the ink colour. */
void realmrun_seat_overlay_render(const realmrun_seat_overlay *o,
                                  const realmrun_overlay_fb *fb);

#endif
