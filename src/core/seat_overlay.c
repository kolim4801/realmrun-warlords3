/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "seat_overlay.h"

#include <string.h>

/* Default framebuffer (D-008: the game runs at 640x480). */
#define OV_DEF_W 640
#define OV_DEF_H 480

static int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int side_ok(const realmrun_seat_overlay *o, int side)
{
    (void)o;
    return side >= 0 && side < REALMRUN_OVERLAY_MAX_SEATS;
}

void realmrun_seat_overlay_init(realmrun_seat_overlay *o,
                                const realmrun_seat_overlay_config *cfg)
{
    memset(o, 0, sizeof(*o));
    o->banner_side = -1;
    o->active_side = -1;
    o->cursor_x = o->cursor_y = -1;
    o->fb_w = OV_DEF_W;
    o->fb_h = OV_DEF_H;
    o->ink = 0xFF;   /* contrast mark index */
    o->frame = 0x00; /* border index */
    o->redraw = NULL;

    if (cfg) {
        if (cfg->fb_w > 0) o->fb_w = cfg->fb_w;
        if (cfg->fb_h > 0) o->fb_h = cfg->fb_h;
        o->ink = cfg->ink;
        o->frame = cfg->frame;
        o->redraw = cfg->redraw;
    }
    if (o->ink == o->frame)
        o->frame = o->ink ^ 255u;
}

static realmrun_rect rect_union(realmrun_rect a, realmrun_rect b)
{
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int64_t x1 = (int64_t)a.x + a.w;
    int64_t y1 = (int64_t)a.y + a.h;
    if ((int64_t)b.x + b.w > x1) x1 = (int64_t)b.x + b.w;
    if ((int64_t)b.y + b.h > y1) y1 = (int64_t)b.y + b.h;
    return (realmrun_rect){ x0, y0, (int)(x1 - x0), (int)(y1 - y0) };
}

static realmrun_rect clip_rect(const realmrun_seat_overlay *o, realmrun_rect r)
{
    int64_t x1 = (int64_t)r.x + r.w, y1 = (int64_t)r.y + r.h;
    int x0 = clamp_i(r.x, 0, o->fb_w), y0 = clamp_i(r.y, 0, o->fb_h);
    if (x1 > o->fb_w) x1 = o->fb_w;
    if (y1 > o->fb_h) y1 = o->fb_h;
    if (x1 <= x0 || y1 <= y0) return (realmrun_rect){ 0, 0, 0, 0 };
    return (realmrun_rect){ x0, y0, (int)(x1 - x0), (int)(y1 - y0) };
}

/* Visible footprints are combined before marking: identity + hotplug changes
 * received together still produce exactly one request, including erased marks. */
static realmrun_rect seat_rect(const realmrun_seat_overlay *o, int side)
{
    realmrun_rect r = { 0, 0, 0, 0 };
    if (!o->seats[side].registered) return r;
    if (o->banner_up && o->banner_side == side)
        r = realmrun_seat_overlay_banner_rect(o);
    if (o->seats[side].disconnected)
        r = rect_union(r, realmrun_seat_overlay_badge_rect(o, side));
    if (o->active_side == side)
        r = rect_union(r, realmrun_seat_overlay_cursor_rect(o));
    return r;
}

/* One state change -> exactly one dirty rect: count it and forward it to the
 * redraw scheduler so the loop presents the change once (D-016). */
static void mark(realmrun_seat_overlay *o, realmrun_rect r)
{
    r = clip_rect(o, r);
    if (r.w <= 0 || r.h <= 0) return;
    o->marks++;
    if (o->redraw)
        realmrun_redraw_mark_rect(o->redraw, r.x, r.y, r.w, r.h);
}

static void update_seat(realmrun_seat_overlay *o, int side,
                        const realmrun_overlay_seat *next)
{
    const realmrun_overlay_seat *old = &o->seats[side];
    if (old->registered == next->registered &&
        old->seat_number == next->seat_number && old->colour == next->colour &&
        old->disconnected == next->disconnected && !strcmp(old->name, next->name))
        return;
    realmrun_rect dirty = seat_rect(o, side);
    o->seats[side] = *next;
    if (!next->registered) {
        if (o->banner_side == side) {
            o->banner_up = 0;
            o->banner_side = -1;
        }
        if (o->active_side == side) o->active_side = -1;
    }
    mark(o, rect_union(dirty, seat_rect(o, side)));
}

static int identity_valid(int seat_number, int colour)
{
    return seat_number >= 1 && seat_number <= REALMRUN_HOTSEAT_SEATS_MAX &&
           colour >= 0 && colour <= 255;
}

realmrun_err realmrun_seat_overlay_set_seat(realmrun_seat_overlay *o, int side,
                                            int seat_number, int colour,
                                            const char *name)
{
    if (!side_ok(o, side) || !identity_valid(seat_number, colour))
        return REALMRUN_E_INVALID;

    realmrun_overlay_seat next = o->seats[side];
    realmrun_overlay_seat *s = &next;
    s->registered = 1;
    s->seat_number = seat_number;
    s->colour = colour;
    if (name) {
        size_t n = strlen(name);
        memset(s->name, 0, sizeof(s->name)); /* keep strncpy's zero padding */
        if (n > sizeof(s->name) - 1) n = sizeof(s->name) - 1;
        memcpy(s->name, name, n);
        s->name[n] = '\0';
    } else {
        s->name[0] = '\0';
    }
    /* disconnected state is kept across a re-register (identity edit only). */
    update_seat(o, side, &next);
    return REALMRUN_OK;
}

realmrun_err realmrun_seat_overlay_sync_seat(realmrun_seat_overlay *o,
                                             const realmrun_seats *m, int side)
{
    if (!side_ok(o, side) || !m)
        return REALMRUN_E_INVALID;
    if (side >= m->side_count)
        return REALMRUN_E_INVALID;

    const realmrun_side *sd = &m->sides[side];
    if (sd->type != REALMRUN_SIDE_HUMAN) {
        const realmrun_overlay_seat empty = { 0 };
        update_seat(o, side, &empty);
        return REALMRUN_OK;
    }
    if (!identity_valid(sd->player, sd->colour)) return REALMRUN_E_INVALID;
    realmrun_overlay_seat next = { 0 };
    next.registered = 1;
    next.seat_number = sd->player;
    next.colour = sd->colour;
    memcpy(next.name, sd->player_name, sizeof(next.name));
    next.name[sizeof(next.name) - 1] = '\0';
    next.disconnected = sd->state != REALMRUN_SEAT_READY;
    update_seat(o, side, &next);
    return REALMRUN_OK;
}

realmrun_err realmrun_seat_overlay_handover(realmrun_seat_overlay *o, int side)
{
    if (!side_ok(o, side) || !o->seats[side].registered)
        return REALMRUN_E_INVALID;
    if (o->banner_up && o->banner_side == side && o->active_side == side)
        return REALMRUN_OK;

    o->banner_up = 1;
    o->banner_side = side;
    o->active_side = side;          /* cursor tint switches to this seat */
    mark(o, rect_union(realmrun_seat_overlay_banner_rect(o),
                       realmrun_seat_overlay_cursor_rect(o)));
    return REALMRUN_OK;
}

int realmrun_seat_overlay_confirm(realmrun_seat_overlay *o, int side,
                                  int is_button_press)
{
    /* Dismissed only by a button press from the banner's own (next) seat. A
     * press from any other seat, or a non-press, is ignored while the banner
     * is up (it also blocks map input): no state change, no redraw. */
    if (!o->banner_up || !is_button_press || side != o->banner_side)
        return 0;

    realmrun_rect r = realmrun_seat_overlay_banner_rect(o);
    o->banner_up = 0;
    o->banner_side = -1;
    mark(o, r);                     /* erase the banner -> one redraw */
    return 1;
}

int realmrun_seat_overlay_banner_up(const realmrun_seat_overlay *o)
{
    return o->banner_up;
}

int realmrun_seat_overlay_blocks_input(const realmrun_seat_overlay *o)
{
    return o->banner_up;
}

void realmrun_seat_overlay_disconnect(realmrun_seat_overlay *o, int side)
{
    if (!side_ok(o, side) || !o->seats[side].registered)
        return;
    if (o->seats[side].disconnected)
        return;                     /* idempotent: already badged */
    o->seats[side].disconnected = 1;
    mark(o, realmrun_seat_overlay_badge_rect(o, side));
}

void realmrun_seat_overlay_reconnect(realmrun_seat_overlay *o, int side)
{
    if (!side_ok(o, side) || !o->seats[side].registered)
        return;
    if (!o->seats[side].disconnected)
        return;                     /* idempotent: no badge to clear */
    o->seats[side].disconnected = 0;
    mark(o, realmrun_seat_overlay_badge_rect(o, side));
}

int realmrun_seat_overlay_is_disconnected(const realmrun_seat_overlay *o, int side)
{
    if (!side_ok(o, side))
        return 0;
    return o->seats[side].disconnected;
}

int realmrun_seat_overlay_active_side(const realmrun_seat_overlay *o)
{
    return o->active_side;
}

void realmrun_seat_overlay_set_cursor(realmrun_seat_overlay *o, int x, int y)
{
    if (x < 0 || y < 0 || x >= o->fb_w || y >= o->fb_h) x = y = -1;
    if (x == o->cursor_x && y == o->cursor_y) return;
    realmrun_rect old = realmrun_seat_overlay_cursor_rect(o);
    o->cursor_x = x;
    o->cursor_y = y;
    mark(o, rect_union(old, realmrun_seat_overlay_cursor_rect(o)));
}

int realmrun_seat_overlay_active_colour(const realmrun_seat_overlay *o)
{
    int s = o->active_side;
    if (!side_ok(o, s) || !o->seats[s].registered)
        return -1;
    return o->seats[s].colour;
}

int realmrun_seat_overlay_seat_colour(const realmrun_seat_overlay *o, int side)
{
    if (!side_ok(o, side) || !o->seats[side].registered)
        return -1;
    return o->seats[side].colour;
}

int realmrun_seat_overlay_icon_for(int seat_number)
{
    /* 1-based seat number -> one of ICONS distinct shapes; a non-colour cue. */
    int n = seat_number > 0 ? (seat_number - 1) : 0;
    return n % REALMRUN_OVERLAY_ICONS;
}

uint64_t realmrun_seat_overlay_marks(const realmrun_seat_overlay *o)
{
    return o->marks;
}

/* --- layout ----------------------------------------------------------- */

realmrun_rect realmrun_seat_overlay_banner_rect(const realmrun_seat_overlay *o)
{
    int bw = (int)((int64_t)o->fb_w * 9 / 16);
    if (bw < 32) bw = o->fb_w;
    if (bw > o->fb_w) bw = o->fb_w;

    int bh = (int)((int64_t)o->fb_h * 7 / 60);
    if (bh < 16) bh = 16;
    if (bh > o->fb_h) bh = o->fb_h;

    int bx = (o->fb_w - bw) / 2;
    int by = o->fb_h / 10;
    if (by + bh > o->fb_h) by = o->fb_h - bh;
    if (by < 0) by = 0;

    realmrun_rect r = { bx, by, bw, bh };
    return r;
}

#define OV_BADGE_SIZE 28
#define OV_BADGE_MARGIN 8
#define OV_BADGE_GAP 4

realmrun_rect realmrun_seat_overlay_badge_rect(const realmrun_seat_overlay *o, int side)
{
    int s = OV_BADGE_SIZE;
    if (s > o->fb_w) s = o->fb_w;
    if (s > o->fb_h) s = o->fb_h;

    int x = o->fb_w - s - OV_BADGE_MARGIN;
    if (x < 0) x = 0;
    int idx = side_ok(o, side) ? side : 0;
    int y = OV_BADGE_MARGIN + idx * (s + OV_BADGE_GAP);
    if (y > o->fb_h - s) y = o->fb_h - s;

    realmrun_rect r = { x, y, s, s };
    return r;
}

realmrun_rect realmrun_seat_overlay_cursor_rect(const realmrun_seat_overlay *o)
{
    if (o->cursor_x < 0 || !side_ok(o, o->active_side) ||
        !o->seats[o->active_side].registered)
        return (realmrun_rect){ 0, 0, 0, 0 };
    return clip_rect(o, (realmrun_rect){ o->cursor_x, o->cursor_y, 28, 28 });
}

/* --- rendering -------------------------------------------------------- */

static void fb_fill(const realmrun_overlay_fb *fb, int64_t x, int64_t y,
                     int w, int h, uint8_t idx)
{
    int pitch = fb->pitch > 0 ? fb->pitch : fb->w;
    int x0 = (int)(x < 0 ? 0 : x > fb->w ? fb->w : x);
    int y0 = (int)(y < 0 ? 0 : y > fb->h ? fb->h : y);
    int64_t right = x + w, bottom = y + h;
    int x1 = (int)(right < 0 ? 0 : right > fb->w ? fb->w : right);
    int y1 = (int)(bottom < 0 ? 0 : bottom > fb->h ? fb->h : bottom);
    for (int yy = y0; yy < y1; yy++) {
        uint8_t *row = fb->pixels + (size_t)yy * pitch;
        for (int xx = x0; xx < x1; xx++)
            row[xx] = idx;
    }
}

static void fb_px(const realmrun_overlay_fb *fb, int64_t x, int64_t y, uint8_t idx)
{
    if (x < 0 || y < 0 || x >= fb->w || y >= fb->h)
        return;
    int pitch = fb->pitch > 0 ? fb->pitch : fb->w;
    fb->pixels[(size_t)y * pitch + x] = idx;
}

/* 1px border just inside the rect. */
static void fb_frame(const realmrun_overlay_fb *fb, int64_t x, int64_t y,
                      int w, int h, uint8_t idx)
{
    if (w <= 0 || h <= 0)
        return;
    fb_fill(fb, x, y, w, 1, idx);
    fb_fill(fb, x, y + h - 1, w, 1, idx);
    fb_fill(fb, x, y, 1, h, idx);
    fb_fill(fb, x + w - 1, y, 1, h, idx);
}

/* Draw the non-colour icon shape centred in a box, in `idx`. No libm: circle
 * uses an integer radius test. */
static void draw_icon(const realmrun_overlay_fb *fb, int64_t bx, int64_t by, int bs,
                      int shape, uint8_t idx)
{
    if (bs < 3)
        return;
    int64_t cx = bx + bs / 2;
    int64_t cy = by + bs / 2;
    int r = bs / 2 - 1;
    if (r < 1) r = 1;

    for (int yy = -r; yy <= r; yy++) {
        for (int xx = -r; xx <= r; xx++) {
            int ax = xx < 0 ? -xx : xx;
            int ay = yy < 0 ? -yy : yy;
            int on = 0;
            switch (shape % REALMRUN_OVERLAY_ICONS) {
            case 0: on = 1; break;                      /* square (filled) */
            case 1: on = ax <= (yy + r) / 2; break;     /* triangle up */
            case 2: on = (ax + ay) <= r; break;         /* diamond */
            case 3: on = (xx * xx + yy * yy) <= r * r; break; /* circle */
            case 4: on = (ax <= r / 3) || (ay <= r / 3); break; /* plus */
            case 5: on = (ax - ay <= 1 && ay - ax <= 1); break; /* X */
            default: on = 1; break;
            }
            if (on)
                fb_px(fb, cx + xx, cy + yy, idx);
        }
    }
}

/* Draw `n` pips (small filled squares) in a row along the bottom of a box, in
 * `idx`. The seat number as a non-colour, font-free cue. */
static void draw_pips(const realmrun_overlay_fb *fb, int64_t x, int64_t y, int w,
                      int n, uint8_t idx, uint8_t backing)
{
    if (w < n || n < 1) return;
    int pip = w >= n * 4 - 2 ? 2 : 1;
    int gap = pip == 2 ? 2 : 0;
    int step = pip + gap;
    int total = n * step - gap;
    int64_t sx = x + (w - total) / 2;
    fb_fill(fb, x, y, w, pip, backing);
    for (int i = 0; i < n; i++)
        fb_fill(fb, sx + i * step, y, pip, pip, idx);
}

static void draw_seat_mark(const realmrun_overlay_fb *fb, realmrun_rect box,
                           const realmrun_overlay_seat *seat, uint8_t ink,
                           uint8_t frame, int slash)
{
    /* colour fill + border (colour cue) */
    fb_fill(fb, box.x, box.y, box.w, box.h, (uint8_t)seat->colour);
    fb_frame(fb, box.x, box.y, box.w, box.h, frame);

    /* icon shape (non-colour cue 1) */
    int icon_box = box.h - 8;
    if (icon_box > box.w - 6) icon_box = box.w - 6;
    if (icon_box > 20) icon_box = 20;
    if (icon_box >= 3)
        fb_fill(fb, (int64_t)box.x + 3, (int64_t)box.y + 2,
                icon_box, icon_box, frame);
    draw_icon(fb, (int64_t)box.x + 3, (int64_t)box.y + 2,
              icon_box, realmrun_seat_overlay_icon_for(seat->seat_number), ink);

    /* seat-number pips (non-colour cue 2) */
    if (box.h >= 6)
        draw_pips(fb, (int64_t)box.x + 2, (int64_t)box.y + box.h - 4,
                  box.w - 4, seat->seat_number, ink, frame);

    /* a diagonal slash marks "disconnected" without relying on colour */
    if (slash) {
        int n = box.w < box.h ? box.w : box.h;
        for (int i = 2; i < n - 2; i++)
            fb_px(fb, (int64_t)box.x + i, (int64_t)box.y + i, frame);
        for (int i = 2; i < n - 2; i++)
            fb_px(fb, (int64_t)box.x + i, (int64_t)box.y + i + 1, ink);
    }
}

void realmrun_seat_overlay_render(const realmrun_seat_overlay *o,
                                  const realmrun_overlay_fb *fb)
{
    if (!fb || !fb->pixels || fb->w <= 0 || fb->h <= 0 ||
        fb->pitch < 0 || (fb->pitch > 0 && fb->pitch < fb->w))
        return;
    realmrun_overlay_fb target = *fb;
    target.pitch = fb->pitch > 0 ? fb->pitch : fb->w;
    if (target.w > o->fb_w) target.w = o->fb_w;
    if (target.h > o->fb_h) target.h = o->fb_h;
    fb = &target;

    /* Hand-over banner. */
    if (o->banner_up && side_ok(o, o->banner_side) &&
        o->seats[o->banner_side].registered) {
        realmrun_rect b = realmrun_seat_overlay_banner_rect(o);
        draw_seat_mark(fb, b, &o->seats[o->banner_side], o->ink, o->frame, 0);
    }

    /* Per-seat disconnect badges. */
    for (int side = 0; side < REALMRUN_OVERLAY_MAX_SEATS; side++) {
        const realmrun_overlay_seat *s = &o->seats[side];
        if (!s->registered || !s->disconnected)
            continue;
        realmrun_rect r = realmrun_seat_overlay_badge_rect(o, side);
        draw_seat_mark(fb, r, s, o->ink, o->frame, 1);
    }

    /* Active-seat cursor tint marker (optional; SDL may use a hardware cursor
     * for position, D-016). */
    if (o->cursor_x >= 0 && side_ok(o, o->active_side) &&
        o->seats[o->active_side].registered) {
        realmrun_rect c = { o->cursor_x, o->cursor_y, 28, 28 };
        draw_seat_mark(fb, c, &o->seats[o->active_side], o->ink, o->frame, 0);
    }
}
