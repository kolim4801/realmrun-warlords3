/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "controller.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ====================================================================== */
/*  claw-default layout (docs/settings-inventory.md §Controller)          */
/* ====================================================================== */

static realmrun_ctrl_binding mk_key(int key, unsigned mods)
{
    realmrun_ctrl_binding b;
    b.kind = REALMRUN_CA_KEY;
    b.key = key;
    b.mods = mods;
    return b;
}

static realmrun_ctrl_binding mk(realmrun_ctrl_action_kind kind)
{
    realmrun_ctrl_binding b;
    b.kind = kind;
    b.key = REALMRUN_KEY_NONE;
    b.mods = REALMRUN_CMOD_NONE;
    return b;
}

static void build_claw_default(realmrun_ctrl_layout *lay)
{
    memset(lay, 0, sizeof(*lay));                 /* every binding NONE, every role NONE */
    snprintf(lay->id, sizeof lay->id, "claw-default");

    realmrun_ctrl_layer *base  = &lay->layers[0];
    realmrun_ctrl_layer *shift = &lay->layers[1];

    /* --- base layer --------------------------------------------------- */
    base->buttons[REALMRUN_CBTN_A]        = mk(REALMRUN_CA_MOUSE_LEFT);   /* A  = left click  */
    base->buttons[REALMRUN_CBTN_RTRIGGER] = mk(REALMRUN_CA_MOUSE_LEFT);   /* RT = left click  */
    base->buttons[REALMRUN_CBTN_LTRIGGER] = mk(REALMRUN_CA_MOUSE_RIGHT);  /* LT = right click */
    base->buttons[REALMRUN_CBTN_B]        = mk_key(REALMRUN_KEY_ESC, 0);  /* B  = Esc   */
    base->buttons[REALMRUN_CBTN_X]        = mk_key(REALMRUN_KEY_TAB, 0);  /* X  = Tab   */
    base->buttons[REALMRUN_CBTN_Y]        = mk_key('P', 0);               /* Y  = P     */
    base->buttons[REALMRUN_CBTN_START]    = mk_key(REALMRUN_KEY_ENTER, 0);/* Start = Enter */
    base->buttons[REALMRUN_CBTN_BACK]     = mk_key(REALMRUN_KEY_F5, 0);   /* Back = F5  */
    base->buttons[REALMRUN_CBTN_L3]       = mk_key('0', 0);               /* L3 = 0     */
    base->buttons[REALMRUN_CBTN_R3]       = mk_key(REALMRUN_KEY_SPACE, 0);/* R3 = Space */
    base->buttons[REALMRUN_CBTN_LB]       = mk_key(REALMRUN_KEY_LCTRL, 0);/* LB = Ctrl  */
    base->buttons[REALMRUN_CBTN_RB]       = mk(REALMRUN_CA_LAYER_SHIFT);  /* RB = hold-shift layer */
    base->buttons[REALMRUN_CBTN_DPAD_UP]    = mk_key('H', 0);             /* D-pad up    = H      */
    base->buttons[REALMRUN_CBTN_DPAD_RIGHT] = mk_key('S', 0);             /* D-pad right = S      */
    base->buttons[REALMRUN_CBTN_DPAD_DOWN]  = mk_key(REALMRUN_KEY_INSERT, 0); /* D-pad down  = Insert */
    base->buttons[REALMRUN_CBTN_DPAD_LEFT]  = mk_key(REALMRUN_KEY_END, 0);    /* D-pad left  = End    */
    base->sticks[REALMRUN_CSTICK_LEFT]  = REALMRUN_CROLE_SCROLL;          /* left stick  = map scroll */
    base->sticks[REALMRUN_CSTICK_RIGHT] = REALMRUN_CROLE_POINTER;         /* right stick = pointer    */

    /* --- hold-RB shift layer ----------------------------------------- */
    /* Unlisted controls inherit the base layer (so the cursor, clicks and Esc
     * still work while RB is held — settings-inventory lists only the deltas). */
    for (int i = 0; i < REALMRUN_CBTN_COUNT; i++)
        shift->buttons[i] = mk(REALMRUN_CA_INHERIT);
    shift->sticks[REALMRUN_CSTICK_LEFT]  = REALMRUN_CROLE_INHERIT;
    shift->sticks[REALMRUN_CSTICK_RIGHT] = REALMRUN_CROLE_INHERIT;

    shift->buttons[REALMRUN_CBTN_X]     = mk_key(REALMRUN_KEY_F2, 0);              /* X  = F2       */
    shift->buttons[REALMRUN_CBTN_Y]     = mk_key('L', REALMRUN_CMOD_CTRL);         /* Y  = Ctrl+L   */
    shift->buttons[REALMRUN_CBTN_BACK]  = mk_key(REALMRUN_KEY_F1, 0);              /* Back = F1     */
    shift->buttons[REALMRUN_CBTN_START] = mk(REALMRUN_CA_OSK);                     /* Start = on-screen keyboard */
    shift->buttons[REALMRUN_CBTN_L3]    = mk_key(REALMRUN_KEY_HOME, 0);            /* L3 = Home     */
    shift->buttons[REALMRUN_CBTN_R3]    = mk_key('U', REALMRUN_CMOD_CTRL);         /* R3 = Ctrl+U   */
    shift->buttons[REALMRUN_CBTN_LB]    = mk_key(REALMRUN_KEY_LSHIFT, 0);          /* LB = Shift    */
    shift->buttons[REALMRUN_CBTN_DPAD_UP]    = mk_key('S', REALMRUN_CMOD_SHIFT);   /* up    = Shift+S */
    shift->buttons[REALMRUN_CBTN_DPAD_RIGHT] = mk_key('D', REALMRUN_CMOD_SHIFT);   /* right = Shift+D */
    shift->buttons[REALMRUN_CBTN_DPAD_DOWN]  = mk_key('E', REALMRUN_CMOD_CTRL);    /* down  = Ctrl+E  */
    shift->buttons[REALMRUN_CBTN_DPAD_LEFT]  = mk_key('Q', 0);                     /* left  = Q       */
    /* RB stays the shift button; button_event special-cases it before the layer
     * is consulted, so leaving it INHERIT here is harmless. */
}

const realmrun_ctrl_layout *realmrun_ctrl_layout_claw_default(void)
{
    static realmrun_ctrl_layout lay;
    static int built = 0;
    if (!built) {
        build_claw_default(&lay);
        built = 1;
    }
    return &lay;
}

void realmrun_ctrl_layout_reset(realmrun_ctrl_layout *out)
{
    if (out)
        build_claw_default(out);
}

/* ====================================================================== */
/*  the event -> action mapper                                            */
/* ====================================================================== */

void realmrun_ctrl_config_default(realmrun_ctrl_config *cfg)
{
    cfg->deadzone = 0.25f;          /* SDL's conventional stick deadzone */
    cfg->cursor_speed = 500.0f;     /* px/s at full deflection (ref 640x480) */
    cfg->scroll_speed = 600.0f;
    cfg->accel_exp = 1.5f;          /* >1: slow near centre, fast at the edge */
    cfg->repeat_ms = 16;            /* wake cadence while a stick is deflected */
    cfg->trigger_threshold = 0.5f;  /* used by the platform layer (trigger->button) */
    cfg->axis_max = 32767;
}

static int find_shift_button(const realmrun_ctrl_layout *lay)
{
    for (int i = 0; i < REALMRUN_CBTN_COUNT; i++)
        if (lay->layers[0].buttons[i].kind == REALMRUN_CA_LAYER_SHIFT)
            return i;
    return -1;
}

void realmrun_ctrl_state_init(realmrun_ctrl_state *st, const realmrun_ctrl_layout *layout,
                              const realmrun_ctrl_config *cfg)
{
    memset(st, 0, sizeof(*st));
    st->layout = layout ? layout : realmrun_ctrl_layout_claw_default();
    if (cfg)
        st->cfg = *cfg;
    else
        realmrun_ctrl_config_default(&st->cfg);
    if (st->cfg.axis_max <= 0)
        st->cfg.axis_max = 32767;
    st->layer = 0;
    st->shift_btn = find_shift_button(st->layout);
}

int realmrun_ctrl_current_layer(const realmrun_ctrl_state *st)
{
    return st->layer;
}

static realmrun_ctrl_action *emit(realmrun_ctrl_action *out, int max, int *n,
                                  realmrun_ctrl_action_kind kind)
{
    if (*n >= max)
        return NULL;
    realmrun_ctrl_action *a = &out[*n];
    memset(a, 0, sizeof(*a));
    a->kind = kind;
    (*n)++;
    return a;
}

/* A button's effective binding in the active layer (shift-layer INHERIT falls
 * through to the base layer). */
static realmrun_ctrl_binding resolve_button(const realmrun_ctrl_layout *lay, int layer,
                                            realmrun_ctrl_button btn)
{
    realmrun_ctrl_binding b = lay->layers[layer].buttons[btn];
    if (layer == 1 && b.kind == REALMRUN_CA_INHERIT)
        b = lay->layers[0].buttons[btn];
    return b;
}

static realmrun_ctrl_stick_role resolve_role(const realmrun_ctrl_layout *lay, int layer,
                                             realmrun_ctrl_stick stick)
{
    realmrun_ctrl_stick_role r = lay->layers[layer].sticks[stick];
    if (layer == 1 && r == REALMRUN_CROLE_INHERIT)
        r = lay->layers[0].sticks[stick];
    return r;
}

int realmrun_ctrl_button_event(realmrun_ctrl_state *st, realmrun_ctrl_button btn,
                               int pressed, uint32_t now_ms,
                               realmrun_ctrl_action *out, int max)
{
    int n = 0;
    (void)now_ms;
    if ((int)btn < 0 || (int)btn >= REALMRUN_CBTN_COUNT)
        return 0;

    /* The hold-shift button toggles the active layer live (mid-press): any
     * button already down keeps whatever it emitted, buttons pressed afterwards
     * resolve through the new layer. */
    if (st->shift_btn >= 0 && (int)btn == st->shift_btn) {
        st->layer = pressed ? 1 : 0;
        realmrun_ctrl_action *a = emit(out, max, &n, REALMRUN_CA_LAYER_SHIFT);
        if (a)
            a->pressed = pressed;
        return n;
    }

    realmrun_ctrl_binding b = resolve_button(st->layout, st->layer, btn);
    if (b.kind == REALMRUN_CA_NONE || b.kind == REALMRUN_CA_INHERIT)
        return 0;   /* unbound (INHERIT with an unbound base resolves to NONE) */

    realmrun_ctrl_action *a = emit(out, max, &n, b.kind);
    if (a) {
        a->pressed = pressed;
        a->key = b.key;
        a->mods = b.mods;
    }
    return n;
}

static float stick_magnitude(const realmrun_ctrl_state *st, int stick, float *out_nx, float *out_ny)
{
    float nx = (float)st->raw[2 * stick]     / (float)st->cfg.axis_max;
    float ny = (float)st->raw[2 * stick + 1] / (float)st->cfg.axis_max;
    if (out_nx) *out_nx = nx;
    if (out_ny) *out_ny = ny;
    return sqrtf(nx * nx + ny * ny);
}

int realmrun_ctrl_axis_event(realmrun_ctrl_state *st, realmrun_ctrl_axis axis,
                             int32_t value, uint32_t now_ms,
                             realmrun_ctrl_action *out, int max)
{
    (void)out;
    (void)max;
    if ((int)axis < 0 || (int)axis >= REALMRUN_CAXIS_COUNT)
        return 0;
    st->raw[axis] = value;

    int stick = (int)axis / 2;   /* LEFTX/LEFTY -> 0, RIGHTX/RIGHTY -> 1 */
    float mag = stick_magnitude(st, stick, NULL, NULL);
    int active = mag > st->cfg.deadzone;
    if (active && !st->stick_active[stick]) {
        st->stick_active[stick] = 1;
        st->stick_t[stick] = now_ms;   /* baseline for the first movement delta */
    } else if (!active) {
        st->stick_active[stick] = 0;
    }
    return 0;
}

/* Does `stick` currently drive movement (deflected + a pointer/scroll role)? */
static int stick_drives(const realmrun_ctrl_state *st, int stick)
{
    if (!st->stick_active[stick])
        return 0;
    realmrun_ctrl_stick_role r = resolve_role(st->layout, st->layer, stick);
    return r == REALMRUN_CROLE_POINTER || r == REALMRUN_CROLE_SCROLL;
}

int realmrun_ctrl_next_deadline(const realmrun_ctrl_state *st, uint32_t *out_due_ms)
{
    int have = 0;
    uint32_t due = 0;
    for (int stick = 0; stick < REALMRUN_CSTICK_COUNT; stick++) {
        if (!stick_drives(st, stick))
            continue;
        uint32_t cand = st->stick_t[stick] + st->cfg.repeat_ms;
        if (!have || cand < due) {
            due = cand;
            have = 1;
        }
    }
    if (have && out_due_ms)
        *out_due_ms = due;
    return have;
}

int realmrun_ctrl_tick(realmrun_ctrl_state *st, uint32_t now_ms,
                       realmrun_ctrl_action *out, int max)
{
    int n = 0;
    float denom = 1.0f - st->cfg.deadzone;
    if (denom <= 0.0f)
        denom = 1.0f;

    for (int stick = 0; stick < REALMRUN_CSTICK_COUNT; stick++) {
        if (!stick_drives(st, stick))
            continue;
        uint32_t t0 = st->stick_t[stick];
        if (now_ms <= t0)
            continue;   /* no time elapsed since the last emit */

        float nx, ny;
        float mag = stick_magnitude(st, stick, &nx, &ny);
        if (mag <= st->cfg.deadzone) {      /* re-centred between events */
            st->stick_active[stick] = 0;
            continue;
        }

        float t = (mag - st->cfg.deadzone) / denom;   /* 0..1 past the deadzone */
        if (t > 1.0f) t = 1.0f;
        float curve = powf(t, st->cfg.accel_exp);

        realmrun_ctrl_stick_role role = resolve_role(st->layout, st->layer, stick);
        float speed = (role == REALMRUN_CROLE_POINTER) ? st->cfg.cursor_speed
                                                       : st->cfg.scroll_speed;
        float dt_s = (float)(now_ms - t0) / 1000.0f;
        float factor = curve * speed * dt_s / mag;     /* /mag turns (nx,ny) into a unit dir */

        realmrun_ctrl_action *a = emit(out, max, &n,
            role == REALMRUN_CROLE_POINTER ? REALMRUN_CA_POINTER : REALMRUN_CA_SCROLL);
        if (!a)
            continue;   /* buffer full: keep t0 so the delta accumulates to next tick */
        a->pressed = 1;
        a->dx = nx * factor;
        a->dy = ny * factor;
        st->stick_t[stick] = now_ms;
    }
    return n;
}

/* ====================================================================== */
/*  hotplug manager -> seat manager                                       */
/* ====================================================================== */

void realmrun_ctrl_manager_init(realmrun_ctrl_manager *mgr)
{
    memset(mgr, 0, sizeof(*mgr));
}

int realmrun_ctrl_pad_count(const realmrun_ctrl_manager *mgr)
{
    int c = 0;
    for (int i = 0; i < REALMRUN_CTRL_PADS_MAX; i++)
        if (mgr->pads[i].in_use)
            c++;
    return c;
}

static int find_pad(const realmrun_ctrl_manager *mgr, realmrun_instance_id inst)
{
    for (int i = 0; i < REALMRUN_CTRL_PADS_MAX; i++)
        if (mgr->pads[i].in_use && mgr->pads[i].instance == inst)
            return i;
    return -1;
}

realmrun_err realmrun_ctrl_added(realmrun_ctrl_manager *mgr, realmrun_seats *seats,
                                 realmrun_instance_id instance, const char *guid,
                                 const char *serial, const realmrun_ctrl_layout *layout,
                                 int *out_rebound_side)
{
    if (out_rebound_side)
        *out_rebound_side = -1;

    int slot = find_pad(mgr, instance);   /* re-added without a remove: reuse */
    if (slot < 0) {
        for (int i = 0; i < REALMRUN_CTRL_PADS_MAX; i++) {
            if (!mgr->pads[i].in_use) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0)
        return REALMRUN_E_OVERRUN;

    mgr->pads[slot].in_use = 1;
    mgr->pads[slot].instance = instance;
    realmrun_ctrl_state_init(&mgr->pads[slot].mapper, layout, NULL);

    if (seats)
        return realmrun_seats_pad_added(seats, instance, guid, serial, out_rebound_side);
    return REALMRUN_OK;
}

void realmrun_ctrl_removed(realmrun_ctrl_manager *mgr, realmrun_seats *seats,
                           realmrun_instance_id instance)
{
    int slot = find_pad(mgr, instance);
    if (slot >= 0)
        memset(&mgr->pads[slot], 0, sizeof(mgr->pads[slot]));
    if (seats)
        realmrun_seats_pad_removed(seats, instance);
}

realmrun_ctrl_state *realmrun_ctrl_pad_state(realmrun_ctrl_manager *mgr,
                                             realmrun_instance_id instance)
{
    int slot = find_pad(mgr, instance);
    return slot >= 0 ? &mgr->pads[slot].mapper : NULL;
}

/* ====================================================================== */
/*  layout (de)serialisation (own key=value, no TOML lib) — T-M2-07       */
/* ====================================================================== */

static const char *const BTN_TOK[REALMRUN_CBTN_COUNT] = {
    "a", "b", "x", "y", "back", "guide", "start", "l3", "r3", "lb", "rb",
    "dpup", "dpdown", "dpleft", "dpright", "ltrigger", "rtrigger",
};

static const struct { int code; const char *tok; } KEY_NAMES[] = {
    { REALMRUN_KEY_ESC, "esc" },       { REALMRUN_KEY_TAB, "tab" },
    { REALMRUN_KEY_ENTER, "enter" },   { REALMRUN_KEY_SPACE, "space" },
    { REALMRUN_KEY_BACKSPACE, "backspace" }, { REALMRUN_KEY_DELETE, "delete" },
    { REALMRUN_KEY_INSERT, "insert" }, { REALMRUN_KEY_HOME, "home" },
    { REALMRUN_KEY_END, "end" },       { REALMRUN_KEY_PAGEUP, "pageup" },
    { REALMRUN_KEY_PAGEDOWN, "pagedown" }, { REALMRUN_KEY_UP, "up" },
    { REALMRUN_KEY_DOWN, "down" },     { REALMRUN_KEY_LEFT, "left" },
    { REALMRUN_KEY_RIGHT, "right" },
    { REALMRUN_KEY_F1, "f1" }, { REALMRUN_KEY_F2, "f2" }, { REALMRUN_KEY_F3, "f3" },
    { REALMRUN_KEY_F4, "f4" }, { REALMRUN_KEY_F5, "f5" }, { REALMRUN_KEY_F6, "f6" },
    { REALMRUN_KEY_F7, "f7" }, { REALMRUN_KEY_F8, "f8" }, { REALMRUN_KEY_F9, "f9" },
    { REALMRUN_KEY_F10, "f10" }, { REALMRUN_KEY_F11, "f11" }, { REALMRUN_KEY_F12, "f12" },
    { REALMRUN_KEY_LCTRL, "lctrl" }, { REALMRUN_KEY_RCTRL, "rctrl" },
    { REALMRUN_KEY_LSHIFT, "lshift" }, { REALMRUN_KEY_RSHIFT, "rshift" },
    { REALMRUN_KEY_LALT, "lalt" }, { REALMRUN_KEY_RALT, "ralt" },
};
#define KEY_NAMES_N ((int)(sizeof KEY_NAMES / sizeof KEY_NAMES[0]))

/* keysym -> token. Graphic ASCII keys become the literal character. */
static void key_to_token(int code, char *buf, size_t cap)
{
    if (code >= 0x21 && code <= 0x7e) {   /* printable, non-space */
        snprintf(buf, cap, "%c", (char)code);
        return;
    }
    for (int i = 0; i < KEY_NAMES_N; i++) {
        if (KEY_NAMES[i].code == code) {
            snprintf(buf, cap, "%s", KEY_NAMES[i].tok);
            return;
        }
    }
    snprintf(buf, cap, "none");
}

/* token -> keysym; returns 0 on an unknown token. */
static int token_to_key(const char *tok)
{
    if (tok[0] != '\0' && tok[1] == '\0') {
        unsigned char c = (unsigned char)tok[0];
        if (c >= 0x21 && c <= 0x7e)
            return toupper(c);
    }
    for (int i = 0; i < KEY_NAMES_N; i++)
        if (strcmp(KEY_NAMES[i].tok, tok) == 0)
            return KEY_NAMES[i].code;
    return REALMRUN_KEY_NONE;
}

static void fmt_action(const realmrun_ctrl_binding *b, char *out, size_t cap)
{
    switch (b->kind) {
    case REALMRUN_CA_NONE:        snprintf(out, cap, "none"); break;
    case REALMRUN_CA_INHERIT:     snprintf(out, cap, "inherit"); break;
    case REALMRUN_CA_MOUSE_LEFT:  snprintf(out, cap, "mouse_left"); break;
    case REALMRUN_CA_MOUSE_RIGHT: snprintf(out, cap, "mouse_right"); break;
    case REALMRUN_CA_OSK:         snprintf(out, cap, "osk"); break;
    case REALMRUN_CA_LAYER_SHIFT: snprintf(out, cap, "shift"); break;
    case REALMRUN_CA_KEY: {
        char kt[24];
        char mp[16]; /* "ctrl+shift+alt+" + NUL */
        key_to_token(b->key, kt, sizeof kt);
        mp[0] = '\0';
        if (b->mods & REALMRUN_CMOD_CTRL)  strcat(mp, "ctrl+");
        if (b->mods & REALMRUN_CMOD_SHIFT) strcat(mp, "shift+");
        if (b->mods & REALMRUN_CMOD_ALT)   strcat(mp, "alt+");
        snprintf(out, cap, "key:%s%s", mp, kt);
        break;
    }
    default:                      snprintf(out, cap, "none"); break;
    }
}

static const char *fmt_role(realmrun_ctrl_stick_role r)
{
    switch (r) {
    case REALMRUN_CROLE_POINTER: return "pointer";
    case REALMRUN_CROLE_SCROLL:  return "scroll";
    case REALMRUN_CROLE_INHERIT: return "inherit";
    default:                     return "none";
    }
}

realmrun_err realmrun_ctrl_layout_serialize(const realmrun_ctrl_layout *lay,
                                            char *buf, size_t cap, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!lay || !buf || cap == 0)
        return REALMRUN_E_OVERRUN;

    size_t n = 0;
    int w;
#define APPEND(...)                                                   \
    do {                                                              \
        w = snprintf(buf + n, cap - n, __VA_ARGS__);                  \
        if (w < 0 || (size_t)w >= cap - n) return REALMRUN_E_OVERRUN; \
        n += (size_t)w;                                               \
    } while (0)

    APPEND("# realmrun controller layout\n");
    APPEND("version=1\n");
    APPEND("id=%s\n", lay->id);

    for (int l = 0; l < REALMRUN_CTRL_LAYERS; l++) {
        APPEND("[layer%d]\n", l);
        for (int btn = 0; btn < REALMRUN_CBTN_COUNT; btn++) {
            char val[48];
            fmt_action(&lay->layers[l].buttons[btn], val, sizeof val);
            APPEND("%s=%s\n", BTN_TOK[btn], val);
        }
        APPEND("lstick=%s\n", fmt_role(lay->layers[l].sticks[REALMRUN_CSTICK_LEFT]));
        APPEND("rstick=%s\n", fmt_role(lay->layers[l].sticks[REALMRUN_CSTICK_RIGHT]));
    }
#undef APPEND
    if (out_len) *out_len = n;
    return REALMRUN_OK;
}

static int btn_from_tok(const char *tok)
{
    for (int i = 0; i < REALMRUN_CBTN_COUNT; i++)
        if (strcmp(BTN_TOK[i], tok) == 0)
            return i;
    return -1;
}

/* Parse a "key:[ctrl+][shift+][alt+]<key>" value's part after "key:". */
static realmrun_err parse_key_spec(const char *s, int *out_key, unsigned *out_mods)
{
    unsigned mods = 0;
    for (;;) {
        if (strncmp(s, "ctrl+", 5) == 0)       { mods |= REALMRUN_CMOD_CTRL;  s += 5; }
        else if (strncmp(s, "shift+", 6) == 0) { mods |= REALMRUN_CMOD_SHIFT; s += 6; }
        else if (strncmp(s, "alt+", 4) == 0)   { mods |= REALMRUN_CMOD_ALT;   s += 4; }
        else break;
    }
    int key = token_to_key(s);
    if (key == REALMRUN_KEY_NONE)
        return REALMRUN_E_INVALID;
    *out_key = key;
    *out_mods = mods;
    return REALMRUN_OK;
}

static realmrun_err parse_action(const char *val, realmrun_ctrl_binding *out)
{
    out->key = REALMRUN_KEY_NONE;
    out->mods = 0;
    if (strcmp(val, "none") == 0)         { out->kind = REALMRUN_CA_NONE; return REALMRUN_OK; }
    if (strcmp(val, "inherit") == 0)      { out->kind = REALMRUN_CA_INHERIT; return REALMRUN_OK; }
    if (strcmp(val, "mouse_left") == 0)   { out->kind = REALMRUN_CA_MOUSE_LEFT; return REALMRUN_OK; }
    if (strcmp(val, "mouse_right") == 0)  { out->kind = REALMRUN_CA_MOUSE_RIGHT; return REALMRUN_OK; }
    if (strcmp(val, "osk") == 0)          { out->kind = REALMRUN_CA_OSK; return REALMRUN_OK; }
    if (strcmp(val, "shift") == 0)        { out->kind = REALMRUN_CA_LAYER_SHIFT; return REALMRUN_OK; }
    if (strncmp(val, "key:", 4) == 0) {
        out->kind = REALMRUN_CA_KEY;
        return parse_key_spec(val + 4, &out->key, &out->mods);
    }
    return REALMRUN_E_INVALID;
}

static realmrun_err parse_role(const char *val, realmrun_ctrl_stick_role *out)
{
    if (strcmp(val, "none") == 0)    { *out = REALMRUN_CROLE_NONE; return REALMRUN_OK; }
    if (strcmp(val, "pointer") == 0) { *out = REALMRUN_CROLE_POINTER; return REALMRUN_OK; }
    if (strcmp(val, "scroll") == 0)  { *out = REALMRUN_CROLE_SCROLL; return REALMRUN_OK; }
    if (strcmp(val, "inherit") == 0) { *out = REALMRUN_CROLE_INHERIT; return REALMRUN_OK; }
    return REALMRUN_E_INVALID;
}

static char *split_kv(char *line, char **out_key)
{
    char *eq = strchr(line, '=');
    if (!eq)
        return NULL;
    *eq = '\0';
    *out_key = line;
    char *val = eq + 1;
    size_t len = strlen(val);
    while (len && (val[len - 1] == '\r' || val[len - 1] == '\n' ||
                   val[len - 1] == ' '  || val[len - 1] == '\t'))
        val[--len] = '\0';
    return val;
}

realmrun_err realmrun_ctrl_layout_deserialize(const char *text, size_t len,
                                              realmrun_ctrl_layout *out)
{
    if (!text || !out)
        return REALMRUN_E_INVALID;

    /* Defaults for controls the file omits: base NONE, shift INHERIT. */
    realmrun_ctrl_layout lay;
    memset(&lay, 0, sizeof lay);
    for (int i = 0; i < REALMRUN_CBTN_COUNT; i++)
        lay.layers[1].buttons[i] = mk(REALMRUN_CA_INHERIT);
    lay.layers[1].sticks[0] = lay.layers[1].sticks[1] = REALMRUN_CROLE_INHERIT;
    snprintf(lay.id, sizeof lay.id, "custom");

    char *copy = malloc(len + 1);
    if (!copy)
        return REALMRUN_E_NOMEM;
    memcpy(copy, text, len);
    copy[len] = '\0';

    realmrun_err rc = REALMRUN_E_INVALID;
    int section = -1;   /* current [layerN], or -1 before the first header */

    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        while (*line == ' ' || *line == '\t')
            line++;
        if (*line == '\0' || *line == '#' || *line == '\r')
            continue;

        if (*line == '[') {
            int l = -1;
            if (sscanf(line, "[layer%d]", &l) == 1 && l >= 0 && l < REALMRUN_CTRL_LAYERS) {
                section = l;
                continue;
            }
            goto done;   /* unknown section header */
        }

        char *key;
        char *val = split_kv(line, &key);
        if (!val)
            goto done;

        if (strcmp(key, "version") == 0) {
            if (atoi(val) != 1)
                goto done;
            continue;
        }
        if (strcmp(key, "id") == 0) {
            snprintf(lay.id, sizeof lay.id, "%s", val);
            continue;
        }

        if (section < 0)
            goto done;   /* a binding before any [layerN] */

        if (strcmp(key, "lstick") == 0 || strcmp(key, "rstick") == 0) {
            realmrun_ctrl_stick_role r;
            if (parse_role(val, &r) != REALMRUN_OK)
                goto done;
            lay.layers[section].sticks[key[0] == 'l' ? REALMRUN_CSTICK_LEFT
                                                     : REALMRUN_CSTICK_RIGHT] = r;
            continue;
        }

        int btn = btn_from_tok(key);
        if (btn < 0)
            goto done;
        realmrun_ctrl_binding b;
        if (parse_action(val, &b) != REALMRUN_OK)
            goto done;
        lay.layers[section].buttons[btn] = b;
    }

    *out = lay;
    rc = REALMRUN_OK;
done:
    free(copy);
    return rc;
}
