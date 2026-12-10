/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "setup_screen.h"

#include <stdio.h>
#include <string.h>

/* --- helpers ---------------------------------------------------------- */

static int ai_level_ok(realmrun_ai_level l)
{
    return l == REALMRUN_AI_KNIGHT || l == REALMRUN_AI_LORD || l == REALMRUN_AI_WARLORD;
}

/* Rows = scenario sides, then the two command rows. */
static int side_count(const realmrun_setup_screen *s) { return s->seats->side_count; }

static int cmd_same_row(const realmrun_setup_screen *s) { return side_count(s); }
static int cmd_start_row(const realmrun_setup_screen *s) { return side_count(s) + 1; }

/* --- lifecycle -------------------------------------------------------- */

void realmrun_setup_init(realmrun_setup_screen *s, realmrun_seats *seats,
                         realmrun_ai_level default_ai)
{
    s->seats = seats;
    s->focus = 0;
    s->default_ai = ai_level_ok(default_ai) ? default_ai : REALMRUN_AI_KNIGHT;
    s->difficulty_preset = REALMRUN_SETUP_DIFF_INTERMEDIATE;
    s->opt_diplomacy = 1;
    s->opt_quests = 1;
    s->victory_preset = 0; /* REALMRUN_VICTORY_LAST_SIDE */
    s->victory_param = 0;
}

void realmrun_setup_set_victory(realmrun_setup_screen *s, int preset, int param)
{
    if (!s) return;
    if (preset < 0) preset = 0;
    if (preset > 4) preset = 4;
    static const int k_def[5] = { 0, 30, 10000, 60, 500 };
    s->victory_preset = preset;
    s->victory_param = param > 0 ? param : k_def[preset];
}

void realmrun_setup_cycle_victory(realmrun_setup_screen *s, int dir)
{
    if (!s) return;
    int p = s->victory_preset + (dir > 0 ? 1 : -1);
    if (p < 0) p = 4;
    if (p > 4) p = 0;
    realmrun_setup_set_victory(s, p, 0);
}
void realmrun_setup_set_difficulty(realmrun_setup_screen *s, int preset)
{
    if (!s) return;
    if (preset < 0) preset = 0;
    if (preset >= REALMRUN_SETUP_DIFF_COUNT) preset = REALMRUN_SETUP_DIFF_COUNT - 1;
    s->difficulty_preset = preset;
    realmrun_ai_level lvl = REALMRUN_AI_LORD;
    if (preset == REALMRUN_SETUP_DIFF_BEGINNER)
        lvl = REALMRUN_AI_KNIGHT;
    else if (preset == REALMRUN_SETUP_DIFF_INTERMEDIATE)
        lvl = REALMRUN_AI_LORD;
    else
        lvl = REALMRUN_AI_WARLORD;
    s->default_ai = lvl;
    if (s->seats) {
        for (int k = 0; k < s->seats->side_count; k++) {
            if (s->seats->sides[k].type == REALMRUN_SIDE_AI)
                s->seats->sides[k].ai_level = lvl;
        }
    }
}

/* --- queries ---------------------------------------------------------- */

int realmrun_setup_row_count(const realmrun_setup_screen *s)
{
    return side_count(s) + 2;   /* sides + "Same as last game" + "Start" */
}

int realmrun_setup_focus(const realmrun_setup_screen *s) { return s->focus; }

int realmrun_setup_human_limit(const realmrun_setup_screen *s)
{
    return realmrun_seats_human_limit(s->seats);
}

int realmrun_setup_human_count(const realmrun_setup_screen *s)
{
    return realmrun_seats_human_count(s->seats);
}

int realmrun_setup_can_start(const realmrun_setup_screen *s)
{
    return realmrun_seats_can_start(s->seats);
}

realmrun_setup_start_reason realmrun_setup_start_reason_code(const realmrun_setup_screen *s)
{
    const realmrun_seats *m = s->seats;
    int humans = realmrun_seats_human_count(m);
    if (humans < 1) return REALMRUN_SETUP_START_NO_HUMAN;
    if (humans > realmrun_seats_human_limit(m)) return REALMRUN_SETUP_START_OVER_LIMIT;
    for (int i = 0; i < m->side_count; i++) {
        const realmrun_side *sd = &m->sides[i];
        if (sd->type == REALMRUN_SIDE_HUMAN && sd->state != REALMRUN_SEAT_READY)
            return REALMRUN_SETUP_START_FLAGGED;   /* flagged / paused pad */
    }
    return REALMRUN_SETUP_START_OK;
}

/* A side can be/stay human: already human, or there is room under the limit. */
static int side_human_selectable(const realmrun_setup_screen *s, int side)
{
    const realmrun_side *sd = &s->seats->sides[side];
    if (sd->type == REALMRUN_SIDE_HUMAN) return 1;
    return realmrun_seats_human_count(s->seats) < realmrun_seats_human_limit(s->seats);
}

static realmrun_setup_label ai_label(realmrun_ai_level l)
{
    switch (l) {
        case REALMRUN_AI_KNIGHT:  return REALMRUN_SETUP_LBL_AI_KNIGHT;
        case REALMRUN_AI_LORD:    return REALMRUN_SETUP_LBL_AI_LORD;
        case REALMRUN_AI_WARLORD: return REALMRUN_SETUP_LBL_AI_WARLORD;
    }
    return REALMRUN_SETUP_LBL_AI_KNIGHT;
}

void realmrun_setup_row_view(const realmrun_setup_screen *s, int i,
                             realmrun_setup_row *out)
{
    memset(out, 0, sizeof(*out));
    out->kind = REALMRUN_SETUP_ROW_SIDE;
    out->side = -1;
    out->name = "";

    if (i < 0 || i >= realmrun_setup_row_count(s)) return;

    if (i == cmd_same_row(s)) {
        out->kind = REALMRUN_SETUP_ROW_SAME_AS_LAST;
        out->type_label = REALMRUN_SETUP_LBL_SAME_AS_LAST;
        return;
    }
    if (i == cmd_start_row(s)) {
        out->kind = REALMRUN_SETUP_ROW_START;
        out->type_label = REALMRUN_SETUP_LBL_START;
        return;
    }

    const realmrun_side *sd = &s->seats->sides[i];
    out->side = i;
    out->colour = sd->colour;
    out->name = sd->name;
    out->human_selectable = side_human_selectable(s, i);

    switch (sd->type) {
        case REALMRUN_SIDE_UNUSED:
            out->type_label = REALMRUN_SETUP_LBL_UNUSED;
            break;
        case REALMRUN_SIDE_HUMAN:
            out->type_label = REALMRUN_SETUP_LBL_HUMAN;
            out->player = sd->player;
            out->flagged = (sd->state != REALMRUN_SEAT_READY);
            if (sd->dev_kind == REALMRUN_DEV_CONTROLLER)
                out->value_label = out->flagged ? REALMRUN_SETUP_LBL_DEV_PAD_GONE
                                                 : REALMRUN_SETUP_LBL_DEV_PAD;
            else
                out->value_label = REALMRUN_SETUP_LBL_DEV_KMT;
            break;
        case REALMRUN_SIDE_AI:
            out->type_label = ai_label(sd->ai_level);
            break;
    }
}

const char *realmrun_setup_label_text(realmrun_setup_label lbl)
{
    /* Provisional realmrun-own ASCII, NOT original game strings (S-M3-02 open). */
    switch (lbl) {
        case REALMRUN_SETUP_LBL_UNUSED:       return "not used";
        case REALMRUN_SETUP_LBL_HUMAN:        return "human";
        case REALMRUN_SETUP_LBL_AI_KNIGHT:    return "AI:knight";
        case REALMRUN_SETUP_LBL_AI_LORD:      return "AI:lord";
        case REALMRUN_SETUP_LBL_AI_WARLORD:   return "AI:warlord";
        case REALMRUN_SETUP_LBL_DEV_KMT:      return "kmt";
        case REALMRUN_SETUP_LBL_DEV_PAD:      return "pad";
        case REALMRUN_SETUP_LBL_DEV_PAD_GONE: return "pad?";
        case REALMRUN_SETUP_LBL_SAME_AS_LAST: return "same-as-last";
        case REALMRUN_SETUP_LBL_START:        return "start";
        case REALMRUN_SETUP_LBL_NONE:
        case REALMRUN_SETUP_LBL_COUNT:        break;
    }
    return "";
}

/* --- cycling ---------------------------------------------------------- */

/* One selectable state in the cycle ring. */
typedef struct {
    realmrun_side_type type;
    realmrun_ai_level  level;   /* meaningful only for AI */
} cycle_state;

/* Build the ordered ring of states side `side` may cycle through under the
 * current limit: [not used (if allowed)] -> human (if selectable) -> AI Knight
 * -> AI Lord -> AI Warlord. Returns the count. The side's current state is
 * always present (set_unused needs allow_unused; a human row keeps "human"
 * selectable; AI is always allowed). */
static int build_ring(const realmrun_setup_screen *s, int side, cycle_state *ring)
{
    const realmrun_side *sd = &s->seats->sides[side];
    int n = 0;
    if (sd->allow_unused)
        ring[n++] = (cycle_state){ REALMRUN_SIDE_UNUSED, REALMRUN_AI_KNIGHT };
    if (side_human_selectable(s, side))
        ring[n++] = (cycle_state){ REALMRUN_SIDE_HUMAN, REALMRUN_AI_KNIGHT };
    ring[n++] = (cycle_state){ REALMRUN_SIDE_AI, REALMRUN_AI_KNIGHT };
    ring[n++] = (cycle_state){ REALMRUN_SIDE_AI, REALMRUN_AI_LORD };
    ring[n++] = (cycle_state){ REALMRUN_SIDE_AI, REALMRUN_AI_WARLORD };
    return n;
}

static int ring_index_of(const cycle_state *ring, int n, const realmrun_side *sd)
{
    for (int i = 0; i < n; i++) {
        if (ring[i].type != sd->type) continue;
        if (sd->type == REALMRUN_SIDE_AI && ring[i].level != sd->ai_level) continue;
        return i;
    }
    return 0;   /* current state always present; defensive default */
}

static realmrun_err apply_state(realmrun_seats *m, int side, cycle_state st)
{
    switch (st.type) {
        case REALMRUN_SIDE_UNUSED: return realmrun_seats_set_unused(m, side);
        case REALMRUN_SIDE_HUMAN:  return realmrun_seats_set_human(m, side);
        case REALMRUN_SIDE_AI:     return realmrun_seats_set_ai(m, side, st.level);
    }
    return REALMRUN_E_INVALID;
}

realmrun_err realmrun_setup_cycle_type(realmrun_setup_screen *s, int side, int dir)
{
    if (side < 0 || side >= side_count(s)) return REALMRUN_E_INVALID;

    cycle_state ring[5];
    int n = build_ring(s, side, ring);
    int cur = ring_index_of(ring, n, &s->seats->sides[side]);
    int step = (dir >= 0) ? 1 : -1;
    int next = ((cur + step) % n + n) % n;
    if (next == cur) return REALMRUN_OK;    /* single-state ring: nothing to do */
    return apply_state(s->seats, side, ring[next]);
}

realmrun_err realmrun_setup_reorder(realmrun_setup_screen *s, int side_a, int side_b)
{
    return realmrun_seats_reorder(s->seats, side_a, side_b);
}

/* --- actions ---------------------------------------------------------- */

void realmrun_setup_refresh(realmrun_setup_screen *s)
{
    int rows = realmrun_setup_row_count(s);
    if (s->focus < 0) s->focus = 0;
    if (s->focus >= rows) s->focus = rows - 1;
}

realmrun_setup_result realmrun_setup_apply(realmrun_setup_screen *s,
                                            realmrun_setup_action act)
{
    int rows = realmrun_setup_row_count(s);

    switch (act) {
        case REALMRUN_SETUP_ACT_UP:
            s->focus = (s->focus - 1 + rows) % rows;
            return REALMRUN_SETUP_RESULT_FOCUS;
        case REALMRUN_SETUP_ACT_DOWN:
            s->focus = (s->focus + 1) % rows;
            return REALMRUN_SETUP_RESULT_FOCUS;

        case REALMRUN_SETUP_ACT_LEFT:
        case REALMRUN_SETUP_ACT_RIGHT:
            if (s->focus >= 0 && s->focus < side_count(s)) {
                int dir = (act == REALMRUN_SETUP_ACT_RIGHT) ? 1 : -1;
                realmrun_setup_cycle_type(s, s->focus, dir);
                return REALMRUN_SETUP_RESULT_CYCLE;
            }
            return REALMRUN_SETUP_RESULT_NONE;   /* no cyclable value on a command row */

        case REALMRUN_SETUP_ACT_CONFIRM:
            if (s->focus == cmd_same_row(s))
                return REALMRUN_SETUP_RESULT_SAME_AS_LAST;   /* intent: caller loads the file */
            if (s->focus == cmd_start_row(s))
                return realmrun_setup_can_start(s) ? REALMRUN_SETUP_RESULT_START
                                                   : REALMRUN_SETUP_RESULT_START_BLOCKED;
            return REALMRUN_SETUP_RESULT_NONE;   /* side rows: use left/right */

        case REALMRUN_SETUP_ACT_BACK:
            return REALMRUN_SETUP_RESULT_BACK;
    }
    return REALMRUN_SETUP_RESULT_NONE;
}

/* --- "same as last game" ---------------------------------------------- */

realmrun_err realmrun_setup_save_last(const realmrun_setup_screen *s, const char *path)
{
    return realmrun_seats_save_file(s->seats, path);
}

realmrun_err realmrun_setup_load_last(realmrun_setup_screen *s, const char *path)
{
    realmrun_seats loaded;
    realmrun_err e = realmrun_seats_load_file(path, &loaded);
    if (e != REALMRUN_OK) return e;
    *s->seats = loaded;             /* overwrites the pad table: caller re-adds live pads */
    realmrun_setup_refresh(s);
    return REALMRUN_OK;
}

/* --- provisional debug listing ---------------------------------------- */

size_t realmrun_setup_debug_dump(const realmrun_setup_screen *s, char *buf, size_t cap)
{
    if (!buf || cap == 0) return 0;

    size_t n = 0;
    int w;
    /* bounded append; on overflow stop and keep the NUL-terminated prefix */
#define APPEND(...)                                             \
    do {                                                        \
        w = snprintf(buf + n, cap - n, __VA_ARGS__);            \
        if (w < 0 || (size_t)w >= cap - n) { buf[n] = '\0'; return n; } \
        n += (size_t)w;                                         \
    } while (0)

    static const char *reason[] = { "ok", "no-human", "over-limit", "flagged" };
    APPEND("setup: sides=%d humans=%d/%d start=%s (%s)\n",
           side_count(s), realmrun_setup_human_count(s), realmrun_setup_human_limit(s),
           realmrun_setup_can_start(s) ? "yes" : "no",
           reason[realmrun_setup_start_reason_code(s)]);

    int rows = realmrun_setup_row_count(s);
    for (int i = 0; i < rows; i++) {
        realmrun_setup_row r;
        realmrun_setup_row_view(s, i, &r);
        char mark = (i == s->focus) ? '>' : ' ';
        if (r.kind == REALMRUN_SETUP_ROW_SIDE) {
            APPEND("%c s%d [%s] %s", mark, r.side,
                   r.name[0] ? r.name : "-",
                   realmrun_setup_label_text(r.type_label));
            if (r.type_label == REALMRUN_SETUP_LBL_HUMAN)
                APPEND(" p%d %s", r.player, realmrun_setup_label_text(r.value_label));
            APPEND("\n");
        } else {
            APPEND("%c . %s\n", mark, realmrun_setup_label_text(r.type_label));
        }
    }
#undef APPEND
    return n;
}

#include "hud.h"

/* --- S-M3-02b / SetupScr.pcx chrome layout & renderer ----------------- */

/* S-M3-02c §3 fixed per-slot RGB colours (Slots 0..3 left column: White,
 * Yellow, Orange, Red; Slots 4..7 right column: Green, Blue, Cyan, Black). */
static const uint8_t SETUP_SLOT_RGB[REALMRUN_SETUP_PANEL_SLOTS][3] = {
    { 235, 235, 235 }, /* Slot 0: White */
    { 240, 210,  40 }, /* Slot 1: Yellow */
    { 230, 130,  25 }, /* Slot 2: Orange */
    { 210,  45,  45 }, /* Slot 3: Red */
    {  50, 185,  65 }, /* Slot 4: Green */
    {  55, 105, 225 }, /* Slot 5: Blue */
    {  60, 205, 220 }, /* Slot 6: Cyan */
    {  75,  75,  85 }, /* Slot 7: Black / dark iron */
};

static const int SETUP_PANEL_ROW_Y[4] = { 56, 162, 268, 373 };

void realmrun_setup_chrome_default_layout(realmrun_setup_chrome_layout *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    /* Top scenario title ribbon (S-M3-02b §4.1: x=50..412, y=6..52; id=57
     * centered at (229, 16)). */
    out->title_ribbon = (realmrun_ui_rect){ 50, 6, 362, 46 };
    out->title_text   = (realmrun_ui_rect){ 229, 16, 0, 14 };

    /* 8 side panels in a 2x4 grid (S-M3-02b §4.2: Slots 0..3 left col x=30,
     * Slots 4..7 right col x=240; y = 56, 162, 268, 373). */
    for (int k = 0; k < REALMRUN_SETUP_PANEL_SLOTS; k++) {
        int col = k / 4;
        int row = k % 4;
        int px = (col == 0) ? 30 : 240;
        int py = SETUP_PANEL_ROW_Y[row];
        realmrun_setup_panel_layout *sl = &out->slots[k];
        sl->panel  = (realmrun_ui_rect){ px, py, 205, 90 };
        sl->cycler = (realmrun_ui_rect){ (col == 0) ? 45  : 255, py + 22, 45, 44 };
        sl->orb    = (realmrun_ui_rect){ (col == 0) ? 117 : 327, py + 2,  19, 19 };
        sl->shield = (realmrun_ui_rect){ (col == 0) ? 192 : 402, py + 20, 41, 47 };
        sl->name   = (realmrun_ui_rect){ (col == 0) ? 96  : 306, py + 18, 92, 12 };
        sl->level  = (realmrun_ui_rect){ (col == 0) ? 110 : 318, py + 38, 80, 12 };
        sl->trait  = (realmrun_ui_rect){ (col == 0) ? 110 : 318, py + 56, 86, 18 };
    }

    /* Right-hand options & command panel (S-M3-02b §4.3: x=444..608, y=16..464;
     * 3 scroll push-buttons id=71, 70, 69 at x=457, y=339, 393, 429, 138x33). */
    out->options_panel = (realmrun_ui_rect){ 444, 16, 164, 448 };
    out->options_hdr   = (realmrun_ui_rect){ 464, 20, 120, 14 };
    out->btn_same      = (realmrun_ui_rect){ 457, 339, 138, 33 };
    out->btn_back      = (realmrun_ui_rect){ 457, 393, 138, 33 };
    out->btn_start     = (realmrun_ui_rect){ 457, 429, 138, 33 };
    out->help_bar      = (realmrun_ui_rect){ 526, 463, 0, 12 };
    out->from_res      = 0;
}

static void apply_res_rect(realmrun_ui_rect *dst, const realmrun_ui_node *n,
                           int fallback_w, int fallback_h, int *matched)
{
    if (!n) return;
    realmrun_ui_rect r = n->clamped;
    if (r.w <= 0 || r.h <= 0) {
        r.x = n->rect.x;
        r.y = n->rect.y;
        r.w = (n->rect.w > 0 && n->rect.w <= REALMRUN_SETUP_FB_W) ? n->rect.w : fallback_w;
        r.h = (n->rect.h > 0 && n->rect.h <= REALMRUN_SETUP_FB_H) ? n->rect.h : fallback_h;
        r = realmrun_ui_clamp_rect(r);
    }
    if (r.x >= 0 && r.y >= 0 && r.x < REALMRUN_SETUP_FB_W && r.y < REALMRUN_SETUP_FB_H) {
        *dst = r;
        if (matched) *matched = 1;
    }
}

static void apply_res_anchor(realmrun_ui_rect *dst, const realmrun_ui_node *n,
                             int *matched)
{
    if (!n) return;
    /* Use the raw RES col[2]/col[3] anchor coordinates so centered cls=19
     * nodes keep their exact center X regardless of the col[5] width field. */
    if (n->cols[2] < (uint32_t)REALMRUN_SETUP_FB_W &&
        n->cols[3] < (uint32_t)REALMRUN_SETUP_FB_H) {
        dst->x = (int)n->cols[2];
        dst->y = (int)n->cols[3];
        if (n->clamped.w > 0) dst->w = n->clamped.w;
        if (n->clamped.h > 0) dst->h = n->clamped.h;
        if (matched) *matched = 1;
    }
}

void realmrun_setup_chrome_from_res(realmrun_setup_chrome_layout *out,
                                    const realmrun_ui *ui,
                                    const realmrun_ui_screen *sec11)
{
    if (!out) return;
    realmrun_setup_chrome_default_layout(out);
    if (!ui || !sec11 || sec11->node_count <= 0) return;

    int matched = 0;
    apply_res_anchor(&out->title_text, realmrun_ui_find_node(ui, sec11, 57u), &matched);
    apply_res_anchor(&out->options_hdr, realmrun_ui_find_node(ui, sec11, 58u), &matched);
    apply_res_anchor(&out->help_bar, realmrun_ui_find_node(ui, sec11, 65u), &matched);

    apply_res_rect(&out->btn_start, realmrun_ui_find_node(ui, sec11, 69u), 138, 33, &matched);
    apply_res_rect(&out->btn_back,  realmrun_ui_find_node(ui, sec11, 70u), 138, 33, &matched);
    apply_res_rect(&out->btn_same,  realmrun_ui_find_node(ui, sec11, 71u), 138, 33, &matched);

    for (int k = 0; k < REALMRUN_SETUP_PANEL_SLOTS; k++) {
        realmrun_setup_panel_layout *sl = &out->slots[k];
        const realmrun_ui_node *n_cyc = realmrun_ui_find_node(ui, sec11, (uint32_t)(1 + k));
        const realmrun_ui_node *n_ico = realmrun_ui_find_node(ui, sec11, (uint32_t)(25 + k));
        const realmrun_ui_node *n_orb = realmrun_ui_find_node(ui, sec11, (uint32_t)(9 + k));
        const realmrun_ui_node *n_shd = realmrun_ui_find_node(ui, sec11, (uint32_t)(17 + k));
        const realmrun_ui_node *n_flg = realmrun_ui_find_node(ui, sec11, (uint32_t)(33 + k));
        const realmrun_ui_node *n_lvl = realmrun_ui_find_node(ui, sec11, (uint32_t)(41 + k));
        const realmrun_ui_node *n_nam = realmrun_ui_find_node(ui, sec11, (uint32_t)(49 + k));
        const realmrun_ui_node *n_trt = realmrun_ui_find_node(ui, sec11, (uint32_t)(81 + k));
        const realmrun_ui_node *n_thp = realmrun_ui_find_node(ui, sec11, (uint32_t)(89 + k));

        apply_res_rect(&sl->cycler, n_cyc ? n_cyc : n_ico, 45, 44, &matched);
        apply_res_rect(&sl->orb,    n_orb, 19, 19, &matched);
        apply_res_rect(&sl->shield, n_shd ? n_shd : n_flg, 41, 47, &matched);
        apply_res_anchor(&sl->level, n_lvl, &matched);
        apply_res_anchor(&sl->name,  n_nam, &matched);
        if (n_thp)
            apply_res_rect(&sl->trait, n_thp, 86, 18, &matched);
        else
            apply_res_anchor(&sl->trait, n_trt, &matched);
    }

    out->from_res = matched;
}

static int setup_rect_contains(realmrun_ui_rect r, int x, int y)
{
    return r.w > 0 && r.h > 0 &&
           x >= r.x && x < r.x + r.w &&
           y >= r.y && y < r.y + r.h;
}

int realmrun_setup_chrome_hit(const realmrun_setup_screen *s,
                              const realmrun_setup_chrome_layout *layout,
                              int x, int y, int *out_is_cycler)
{
    if (out_is_cycler) *out_is_cycler = 0;
    if (!s || !s->seats) return REALMRUN_SETUP_HIT_NONE;

    realmrun_setup_chrome_layout def;
    const realmrun_setup_chrome_layout *ly = layout;
    if (!ly) {
        realmrun_setup_chrome_default_layout(&def);
        ly = &def;
    }

    int sc = side_count(s);
    for (int k = 0; k < sc && k < REALMRUN_SETUP_PANEL_SLOTS; k++) {
        const realmrun_setup_panel_layout *sl = &ly->slots[k];
        if (setup_rect_contains(sl->cycler, x, y)) {
            if (out_is_cycler) *out_is_cycler = 1;
            return k;
        }
        if (setup_rect_contains(sl->panel, x, y) ||
            setup_rect_contains(sl->orb, x, y) ||
            setup_rect_contains(sl->shield, x, y)) {
            return k;
        }
    }

    if (x >= 456 && x < 598) {
        if (y >= 88 && y < 88 + 5 * 17)
            return REALMRUN_SETUP_HIT_DIFF_BASE - (y - 88) / 17;
        if (y >= 208 && y < 232)
            return REALMRUN_SETUP_HIT_VICTORY;
        if (y >= 260 && y < 278)
            return REALMRUN_SETUP_HIT_DIPLOMACY;
        if (y >= 282 && y < 300)
            return REALMRUN_SETUP_HIT_QUESTS;
    }

    if (setup_rect_contains(ly->btn_same, x, y))
        return cmd_same_row(s);
    if (setup_rect_contains(ly->btn_start, x, y))
        return cmd_start_row(s);
    if (setup_rect_contains(ly->btn_back, x, y))
        return REALMRUN_SETUP_HIT_BACK;

    return REALMRUN_SETUP_HIT_NONE;
}

/* Nearest-RGB palette lookup (ties resolved to lowest index, matching hud.c). */
static uint8_t nearest_pal_idx(const uint8_t pal[768], uint8_t r, uint8_t g, uint8_t b)
{
    int best = 0;
    int64_t best_d = -1;
    for (int i = 0; i < 256; i++) {
        int pr = (int)pal[3 * i + 0];
        int pg = (int)pal[3 * i + 1];
        int pb = (int)pal[3 * i + 2];
        if (i > 0 && ((pr >= 248 && pg <= 8 && pb >= 248) ||
                      (pr <= 20 && pg >= 248 && pb <= 20)))
            continue;
        int64_t dr = (int64_t)r - (int64_t)pr;
        int64_t dg = (int64_t)g - (int64_t)pg;
        int64_t db = (int64_t)b - (int64_t)pb;
        int64_t d = dr * dr + dg * dg + db * db;
        if (best_d < 0 || d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return (uint8_t)best;
}

static void setup_fb_fill(uint8_t *fb, int fb_w, int fb_h, int pitch,
                          int x, int y, int w, int h, uint8_t idx)
{
    if (!fb || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : (x > fb_w ? fb_w : x);
    int y0 = y < 0 ? 0 : (y > fb_h ? fb_h : y);
    int64_t rx = (int64_t)x + w;
    int64_t by = (int64_t)y + h;
    int x1 = (int)(rx < 0 ? 0 : (rx > fb_w ? fb_w : rx));
    int y1 = (int)(by < 0 ? 0 : (by > fb_h ? fb_h : by));
    for (int yy = y0; yy < y1; yy++) {
        uint8_t *row = fb + (size_t)yy * (size_t)pitch;
        for (int xx = x0; xx < x1; xx++)
            row[xx] = idx;
    }
}

static void setup_fb_frame(uint8_t *fb, int fb_w, int fb_h, int pitch,
                           int x, int y, int w, int h, uint8_t idx)
{
    if (w <= 0 || h <= 0) return;
    setup_fb_fill(fb, fb_w, fb_h, pitch, x, y, w, 1, idx);
    setup_fb_fill(fb, fb_w, fb_h, pitch, x, y + h - 1, w, 1, idx);
    setup_fb_fill(fb, fb_w, fb_h, pitch, x, y, 1, h, idx);
    setup_fb_fill(fb, fb_w, fb_h, pitch, x + w - 1, y, 1, h, idx);
}

static void setup_fb_text_centered(uint8_t *fb, int fb_w, int fb_h, int pitch,
                                   int cx, int y, const char *str, uint8_t idx)
{
    if (!str) return;
    int len = (int)strlen(str);
    int tw = len > 0 ? (len * 6 - 1) : 0;
    realmrun_hud_font_text(fb, fb_w, fb_h, pitch, cx - tw / 2, y, str, idx);
}

static void setup_fb_text_styled(const realmrun_setup_chrome_config *cfg,
                                 uint8_t *fb, int fb_w, int fb_h, int pitch,
                                 int x, int y, const char *str, uint8_t fg,
                                 int sh, realmrun_text_style style,
                                 realmrun_text_align align)
{
    if (!str || !*str) return;
    if (cfg && cfg->text_ren && cfg->text_ren->draw_text) {
        cfg->text_ren->draw_text(cfg->text_ren->ctx, fb, fb_w, fb_h, pitch,
                                 x, y, str, fg, sh, style, align);
        return;
    }
    if (align == REALMRUN_TEXT_ALIGN_CENTER) {
        setup_fb_text_centered(fb, fb_w, fb_h, pitch, x, y, str, fg);
    } else {
        realmrun_hud_font_text(fb, fb_w, fb_h, pitch, x, y, str, fg);
    }
}

static void setup_blit_pcx_sub(uint8_t *fb, int fb_w, int fb_h, int pitch,
                               const uint8_t dst_pal[768],
                               int dst_x, int dst_y,
                               const realmrun_pcx *pcx,
                               int src_x, int src_y, int src_w, int src_h)
{
    if (!fb || !pcx || !pcx->pixels || src_w <= 0 || src_h <= 0) return;
    if (src_x < 0 || src_y < 0 ||
        src_x + src_w > (int)pcx->width ||
        src_y + src_h > (int)pcx->height)
        return;

    uint8_t lut[256];
    uint8_t key[256];
    memset(key, 0, sizeof(key));
    key[0] = 1;
    key[pcx->pixels[0]] = 1;
    for (int i = 0; i < 256; i++) {
        uint8_t r = pcx->palette[3 * i + 0];
        uint8_t g = pcx->palette[3 * i + 1];
        uint8_t b = pcx->palette[3 * i + 2];
        if ((r >= 248 && g <= 8 && b >= 248) ||
            (r <= 20 && g >= 248 && b <= 20))
            key[i] = 1;
        lut[i] = nearest_pal_idx(dst_pal, r, g, b);
    }

    for (int ry = 0; ry < src_h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= fb_h) continue;
        const uint8_t *srow = pcx->pixels + (size_t)(src_y + ry) * pcx->width + (size_t)src_x;
        uint8_t *drow = fb + (size_t)dy * (size_t)pitch;
        for (int rx = 0; rx < src_w; rx++) {
            int dx = dst_x + rx;
            if (dx < 0 || dx >= fb_w) continue;
            uint8_t idx = srow[rx];
            if (key[idx]) continue;
            drow[dx] = lut[idx];
        }
    }
}

static void build_procedural_palette(uint8_t pal[768])
{
    for (int i = 0; i < 256; i++) {
        pal[3 * i + 0] = (uint8_t)i;
        pal[3 * i + 1] = (uint8_t)i;
        pal[3 * i + 2] = (uint8_t)i;
    }
    /* Semantic chrome slots 1..7 */
    pal[3 * 1 + 0] = 22;  pal[3 * 1 + 1] = 20;  pal[3 * 1 + 2] = 26;  /* 1: dark stone bg */
    pal[3 * 2 + 0] = 44;  pal[3 * 2 + 1] = 38;  pal[3 * 2 + 2] = 32;  /* 2: panel interior */
    pal[3 * 3 + 0] = 68;  pal[3 * 3 + 1] = 56;  pal[3 * 3 + 2] = 42;  /* 3: scroll button fill */
    pal[3 * 4 + 0] = 132; pal[3 * 4 + 1] = 110; pal[3 * 4 + 2] = 74;  /* 4: bevel border */
    pal[3 * 5 + 0] = 245; pal[3 * 5 + 1] = 215; pal[3 * 5 + 2] = 90;  /* 5: focus / gold highlight */
    pal[3 * 6 + 0] = 120; pal[3 * 6 + 1] = 115; pal[3 * 6 + 2] = 110; /* 6: muted / disabled text */
    pal[3 * 7 + 0] = 240; pal[3 * 7 + 1] = 235; pal[3 * 7 + 2] = 215; /* 7: parchment ink */

    /* S-M3-02c §3 fixed slot colours at indices 16..23 */
    for (int k = 0; k < REALMRUN_SETUP_PANEL_SLOTS; k++) {
        pal[3 * (16 + k) + 0] = SETUP_SLOT_RGB[k][0];
        pal[3 * (16 + k) + 1] = SETUP_SLOT_RGB[k][1];
        pal[3 * (16 + k) + 2] = SETUP_SLOT_RGB[k][2];
    }
}

void realmrun_setup_render_chrome(const realmrun_setup_screen *s,
                                  const realmrun_setup_chrome_config *cfg,
                                  uint8_t *fb, int fb_w, int fb_h, int pitch,
                                  uint8_t *palette_out)
{
    if (!s || !s->seats || !fb || fb_w <= 0 || fb_h <= 0)
        return;
    if (pitch <= 0)
        pitch = fb_w;

    realmrun_setup_chrome_layout def_layout;
    const realmrun_setup_chrome_layout *ly = (cfg && cfg->layout) ? cfg->layout : NULL;
    if (!ly) {
        realmrun_setup_chrome_default_layout(&def_layout);
        ly = &def_layout;
    }

    const realmrun_pcx *art = (cfg && cfg->bg_art && cfg->bg_art->pixels &&
                               cfg->bg_art->width > 0 && cfg->bg_art->height > 0)
                                  ? cfg->bg_art
                                  : NULL;

    uint8_t local_pal[768];
    uint8_t *pal = palette_out ? palette_out : local_pal;

    uint8_t col_bg, col_panel, col_btn, col_border, col_focus, col_dim, col_ink;
    uint8_t col_slot[REALMRUN_SETUP_PANEL_SLOTS];

    if (art) {
        memcpy(pal, art->palette, 768);
        col_bg     = nearest_pal_idx(pal, 20,  20,  24);
        col_panel  = nearest_pal_idx(pal, 44,  38,  32);
        col_btn    = nearest_pal_idx(pal, 68,  56,  42);
        col_border = nearest_pal_idx(pal, 132, 110, 74);
        col_focus  = nearest_pal_idx(pal, 250, 220, 90);
        col_dim    = nearest_pal_idx(pal, 178, 180, 190);
        col_ink    = nearest_pal_idx(pal, 245, 240, 220);
        if (col_ink == col_panel)
            col_ink = (uint8_t)(col_panel ^ 255u);
        if (col_focus == col_panel)
            col_focus = col_ink;
        for (int k = 0; k < REALMRUN_SETUP_PANEL_SLOTS; k++) {
            col_slot[k] = nearest_pal_idx(pal, SETUP_SLOT_RGB[k][0],
                                          SETUP_SLOT_RGB[k][1],
                                          SETUP_SLOT_RGB[k][2]);
        }

        /* Clear framebuffer and blit SetupScr.pcx background (clipped to fb). */
        setup_fb_fill(fb, fb_w, fb_h, pitch, 0, 0, fb_w, fb_h, col_bg);
        int bw = (int)art->width  < fb_w ? (int)art->width  : fb_w;
        int bh = (int)art->height < fb_h ? (int)art->height : fb_h;
        for (int yy = 0; yy < bh; yy++) {
            memcpy(fb + (size_t)yy * (size_t)pitch,
                   art->pixels + (size_t)yy * art->width,
                   (size_t)bw);
        }
    } else {
        build_procedural_palette(pal);
        col_bg     = 1;
        col_panel  = 2;
        col_btn    = 3;
        col_border = 4;
        col_focus  = 5;
        col_dim    = 6;
        col_ink    = 7;
        for (int k = 0; k < REALMRUN_SETUP_PANEL_SLOTS; k++)
            col_slot[k] = (uint8_t)(16 + k);

        setup_fb_fill(fb, fb_w, fb_h, pitch, 0, 0, fb_w, fb_h, col_bg);

        /* Procedural top scenario ribbon & right-hand options frame */
        setup_fb_fill(fb, fb_w, fb_h, pitch,
                      ly->title_ribbon.x, ly->title_ribbon.y,
                      ly->title_ribbon.w, ly->title_ribbon.h, col_panel);
        setup_fb_frame(fb, fb_w, fb_h, pitch,
                       ly->title_ribbon.x, ly->title_ribbon.y,
                       ly->title_ribbon.w, ly->title_ribbon.h, col_border);

        setup_fb_fill(fb, fb_w, fb_h, pitch,
                      ly->options_panel.x, ly->options_panel.y,
                      ly->options_panel.w, ly->options_panel.h, col_panel);
        setup_fb_frame(fb, fb_w, fb_h, pitch,
                       ly->options_panel.x, ly->options_panel.y,
                       ly->options_panel.w, ly->options_panel.h, col_border);
    }

    /* 1. Top Scenario Title Ribbon text (id=57, centered at title_text.x). */
    const char *title = (cfg && cfg->scenario_title && cfg->scenario_title[0])
                            ? cfg->scenario_title
                            : "NEW GAME SETUP";
    uint8_t col_scroll_ink = art ? nearest_pal_idx(pal, 24, 16, 8) : col_ink;
    uint8_t col_sh = art ? nearest_pal_idx(pal, 10, 10, 16) : col_bg;
    if (art) {
        if (cfg && cfg->text_ren && cfg->text_ren->draw_text) {
            setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                                 ly->title_text.x, ly->title_text.y + 3,
                                 title, col_scroll_ink, -1,
                                 REALMRUN_TEXT_DISPLAY_MD,
                                 REALMRUN_TEXT_ALIGN_CENTER);
        } else {
            setup_fb_text_centered(fb, fb_w, fb_h, pitch,
                                   ly->title_text.x + 1, ly->title_text.y + 7,
                                   title, col_ink);
            setup_fb_text_centered(fb, fb_w, fb_h, pitch,
                                   ly->title_text.x, ly->title_text.y + 6,
                                   title, col_scroll_ink);
        }
    } else {
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                             ly->title_text.x, ly->title_text.y, title, col_ink,
                             -1, REALMRUN_TEXT_DISPLAY_MD,
                             REALMRUN_TEXT_ALIGN_CENTER);
    }

    /* 2. 8 Side Panels in the 2x4 Grid (Slots 0..7). */
    int sc = side_count(s);
    for (int k = 0; k < REALMRUN_SETUP_PANEL_SLOTS; k++) {
        const realmrun_setup_panel_layout *sl = &ly->slots[k];
        int in_scenario = (k < sc);
        realmrun_setup_row r;
        realmrun_setup_row_view(s, k, &r);
        int active = in_scenario && (r.type_label != REALMRUN_SETUP_LBL_UNUSED);
        int focused = in_scenario && (s->focus == k);
        uint8_t sc_col = col_slot[k];

        if (!art) {
            setup_fb_fill(fb, fb_w, fb_h, pitch,
                          sl->panel.x, sl->panel.y, sl->panel.w, sl->panel.h, col_panel);
            setup_fb_frame(fb, fb_w, fb_h, pitch,
                           sl->panel.x, sl->panel.y, sl->panel.w, sl->panel.h,
                           focused ? col_focus : col_border);
            /* 3 slot-coloured border studs (S-M3-02b §4.2) */
            setup_fb_fill(fb, fb_w, fb_h, pitch, sl->panel.x + 4, sl->panel.y + 4, 4, 4, sc_col);
            setup_fb_fill(fb, fb_w, fb_h, pitch, sl->panel.x + sl->panel.w - 8, sl->panel.y + 4, 4, 4, sc_col);
            setup_fb_fill(fb, fb_w, fb_h, pitch, sl->panel.x + 4, sl->panel.y + sl->panel.h - 8, 4, 4, sc_col);
        } else if (focused) {
            setup_fb_frame(fb, fb_w, fb_h, pitch,
                           sl->panel.x, sl->panel.y, sl->panel.w, sl->panel.h, col_focus);
        }

        /* Top gemstone orb (id=9..16): BUT_SETU.PCX (152x76) sprite or procedural box */
        if (cfg && cfg->but_setu && cfg->but_setu->width >= 152 &&
            cfg->but_setu->height >= 76) {
            setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                               sl->orb.x, sl->orb.y, cfg->but_setu,
                               k * 19, active ? 0 : 38, 19, 19);
        } else if (cfg && cfg->but_setu && cfg->but_setu->width >= 160 &&
                   cfg->but_setu->height >= 41) {
            setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                               sl->orb.x, sl->orb.y, cfg->but_setu,
                               1 + k * 20, active ? 1 : 22, 19, 19);
        } else {
            setup_fb_fill(fb, fb_w, fb_h, pitch,
                          sl->orb.x, sl->orb.y, sl->orb.w, sl->orb.h,
                          active ? sc_col : col_bg);
            setup_fb_frame(fb, fb_w, fb_h, pitch,
                           sl->orb.x, sl->orb.y, sl->orb.w, sl->orb.h,
                           focused ? col_focus : col_border);
        }

        /* Control-level cycler box (id=1..8 / id=25..32): LVL.PCX or procedural */
        if (cfg && cfg->lvl_art && cfg->lvl_art->width >= 256 &&
            cfg->lvl_art->height >= 128) {
            int lcx = 0, lcy = 3 * 32; /* Skull = Off */
            if (in_scenario) {
                switch (r.type_label) {
                case REALMRUN_SETUP_LBL_HUMAN:      lcx = 3 * 32; lcy = 0 * 32; break; /* Gold Helmet */
                case REALMRUN_SETUP_LBL_AI_KNIGHT:  lcx = 2 * 32; lcy = 1 * 32; break; /* Sword */
                case REALMRUN_SETUP_LBL_AI_LORD:    lcx = 5 * 32; lcy = 1 * 32; break; /* Flail */
                case REALMRUN_SETUP_LBL_AI_WARLORD: lcx = 2 * 32; lcy = 3 * 32; break; /* Crown */
                default:                            lcx = 0 * 32; lcy = 3 * 32; break; /* Skull */
                }
            }
            int cx = sl->cycler.x + (sl->cycler.w - 32) / 2;
            int cy = sl->cycler.y + (sl->cycler.h - 32) / 2;
            setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                               cx, cy, cfg->lvl_art,
                               lcx, lcy, 32, 32);
            if (focused) {
                setup_fb_frame(fb, fb_w, fb_h, pitch,
                               sl->cycler.x, sl->cycler.y, sl->cycler.w, sl->cycler.h,
                               col_focus);
            }
        } else if (cfg && cfg->lvl_art && cfg->lvl_art->width >= 246 &&
                   cfg->lvl_art->height >= 41) {
            int lcol = 5; /* Not in play */
            if (in_scenario) {
                switch (r.type_label) {
                case REALMRUN_SETUP_LBL_HUMAN:      lcol = 0; break;
                case REALMRUN_SETUP_LBL_AI_KNIGHT:  lcol = 1; break;
                case REALMRUN_SETUP_LBL_AI_LORD:    lcol = 2; break;
                case REALMRUN_SETUP_LBL_AI_WARLORD: lcol = 3; break;
                default:                            lcol = 5; break;
                }
            }
            int cx = sl->cycler.x + (sl->cycler.w - 40) / 2;
            int cy = sl->cycler.y + (sl->cycler.h - 40) / 2;
            setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                               cx, cy, cfg->lvl_art,
                               1 + lcol * 41, 1, 40, 40);
            if (focused) {
                setup_fb_frame(fb, fb_w, fb_h, pitch,
                               sl->cycler.x, sl->cycler.y, sl->cycler.w, sl->cycler.h,
                               col_focus);
            }
        } else {
            setup_fb_fill(fb, fb_w, fb_h, pitch,
                          sl->cycler.x, sl->cycler.y, sl->cycler.w, sl->cycler.h,
                          active ? col_btn : col_bg);
            setup_fb_frame(fb, fb_w, fb_h, pitch,
                           sl->cycler.x, sl->cycler.y, sl->cycler.w, sl->cycler.h,
                           focused ? col_focus : col_border);

            const char *badge = "OFF";
            if (in_scenario) {
                switch (r.type_label) {
                case REALMRUN_SETUP_LBL_HUMAN:      badge = "HUM"; break;
                case REALMRUN_SETUP_LBL_AI_KNIGHT:  badge = "AI1"; break;
                case REALMRUN_SETUP_LBL_AI_LORD:    badge = "AI2"; break;
                case REALMRUN_SETUP_LBL_AI_WARLORD: badge = "AI3"; break;
                default:                            badge = "OFF"; break;
                }
            }
            setup_fb_text_centered(fb, fb_w, fb_h, pitch,
                                   sl->cycler.x + sl->cycler.w / 2,
                                   sl->cycler.y + (sl->cycler.h - 7) / 2,
                                   badge, active ? col_ink : col_dim);
        }

        /* Shield box (id=17..24 / id=33..40): SHIELD.PCX or procedural fill */
        if (active) {
            if (cfg && cfg->shield_art && cfg->shield_art->width >= 160 &&
                cfg->shield_art->height >= 112) {
                int scol = k % 3;
                int srow = k / 3;
                int sx = sl->shield.x + (sl->shield.w - 31) / 2;
                int sy = sl->shield.y + (sl->shield.h - 36) / 2;
                setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                                   sx, sy, cfg->shield_art,
                                   1 + scol * 53, 1 + srow * 37, 31, 36);
            } else {
                setup_fb_fill(fb, fb_w, fb_h, pitch,
                              sl->shield.x, sl->shield.y, sl->shield.w, sl->shield.h, sc_col);
                setup_fb_frame(fb, fb_w, fb_h, pitch,
                               sl->shield.x, sl->shield.y, sl->shield.w, sl->shield.h, col_border);
            }
        } else if (!art) {
            setup_fb_frame(fb, fb_w, fb_h, pitch,
                           sl->shield.x, sl->shield.y, sl->shield.w, sl->shield.h, col_dim);
        }

        /* Side name (id=49..56), control tier (id=41..48), and seat/trait row (id=81..88) */
        char name_line[32];
        if (!in_scenario) {
            snprintf(name_line, sizeof(name_line), "SLOT %d", k + 1);
        } else if (r.name && r.name[0]) {
            snprintf(name_line, sizeof(name_line), "%s%.13s", focused ? ">" : "", r.name);
        } else {
            snprintf(name_line, sizeof(name_line), "%sSIDE %d", focused ? ">" : "", k + 1);
        }
        int name_y = (art && sl->name.y < sl->panel.y + 22) ? (sl->panel.y + 22) : sl->name.y;
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                             sl->name.x, name_y, name_line,
                             active ? sc_col : col_dim, (int)col_sh,
                             REALMRUN_TEXT_UI_MD, REALMRUN_TEXT_ALIGN_LEFT);

        const char *lvl_str = in_scenario ? realmrun_setup_label_text(r.type_label) : "Not Used";
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                             sl->level.x, sl->level.y, lvl_str,
                             active ? col_ink : col_dim, (int)col_sh,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);

        char trait_line[32];
        if (in_scenario && r.type_label == REALMRUN_SETUP_LBL_HUMAN) {
            snprintf(trait_line, sizeof(trait_line), "P%d %s%s",
                     r.player, realmrun_setup_label_text(r.value_label),
                     r.flagged ? " [!]" : "");
        } else if (active) {
            snprintf(trait_line, sizeof(trait_line), "TRAITS: NONE");
        } else {
            trait_line[0] = 0;
        }
        if (trait_line[0]) {
            setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                                 sl->trait.x, sl->trait.y, trait_line,
                                 r.flagged ? col_focus : col_ink, (int)col_sh,
                                 REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        }
    }

    /* 3. Right-Hand Options & Command Panel (S-M3-02b §4.3). */
    int opt_hdr_x = art ? 504 : ly->options_hdr.x;
    int opt_hdr_y = art ? 77  : ly->options_hdr.y;
    setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                         opt_hdr_x, opt_hdr_y, "OPTIONS", col_focus, (int)col_sh,
                         REALMRUN_TEXT_UI_MD, REALMRUN_TEXT_ALIGN_LEFT);

    if (cfg && cfg->butt_std && cfg->butt_std->width >= 245 &&
        cfg->butt_std->height >= 100) {
        /* Authentic War3.RES Sec 11 option widgets inside SetupScr.pcx right Celtic frame (445..606, 54..335) */
        static const char *const k_diff[5] = {
            "BEGINNER", "INTERMEDIATE", "ADVANCED", "HIDDEN MAP", "PSYCHO"
        };
        for (int d = 0; d < 5; d++) {
            int dy = 92 + d * 17;
            int sel = (d == s->difficulty_preset);
            setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal, 460, dy - 4,
                               cfg->butt_std, 209, sel ? 19 : 0, 15, 18);
            setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 482, dy,
                                 k_diff[d], sel ? col_ink : col_dim, (int)col_sh,
                                 REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        }
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 462, 186, "TIME LIMIT: NONE",
                             col_ink, (int)col_sh, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        static const char *const k_vict[5] = {
            "STANDARD VICTORY", "TURN LIMIT", "GOLD AMOUNT", "CITY SHARE", "VICTORY POINTS"
        };
        char vict_line[40];
        int vp = s->victory_preset;
        if (vp < 0 || vp > 4) vp = 0;
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 462, 204, "VICTORY CONDITION:",
                             col_dim, (int)col_sh, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 462, 218, k_vict[vp],
                             col_focus, (int)col_sh, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        if (vp == 0)
            snprintf(vict_line, sizeof(vict_line), "%s", "DURATION: UNLIMITED");
        else if (vp == 1)
            snprintf(vict_line, sizeof(vict_line), "DURATION: %d TURNS", s->victory_param);
        else if (vp == 2)
            snprintf(vict_line, sizeof(vict_line), "GOLD: %d", s->victory_param);
        else if (vp == 3)
            snprintf(vict_line, sizeof(vict_line), "CITIES: %d%%", s->victory_param);
        else
            snprintf(vict_line, sizeof(vict_line), "POINTS: %d", s->victory_param);
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 462, 240, vict_line,
                             col_ink, (int)col_sh, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);

        setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal, 460, 260,
                           cfg->butt_std, 225, s->opt_diplomacy ? 76 : 0, 15, 18);
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 482, 265, "DIPLOMACY",
                             s->opt_diplomacy ? col_ink : col_dim, (int)col_sh,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
        setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal, 460, 282,
                           cfg->butt_std, 225, s->opt_quests ? 76 : 0, 15, 18);
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch, 482, 287, "HERO QUESTS",
                             s->opt_quests ? col_ink : col_dim, (int)col_sh,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_LEFT);
    } else {
        char opt_line[40];
        int ox = ly->options_panel.x + 14;
        int oy = opt_hdr_y + 24;
        snprintf(opt_line, sizeof(opt_line), "HUMANS: %d / %d",
                 realmrun_setup_human_count(s), realmrun_setup_human_limit(s));
        realmrun_hud_font_text(fb, fb_w, fb_h, pitch, ox, oy, opt_line, col_ink);
        oy += 18;
        snprintf(opt_line, sizeof(opt_line), "SIDES:  %d", sc);
        realmrun_hud_font_text(fb, fb_w, fb_h, pitch, ox, oy, opt_line, col_ink);
        oy += 18;
        static const char *const k_vshort[5] = {
            "STANDARD", "TURNS", "GOLD", "CITIES", "POINTS"
        };
        int vp2 = s->victory_preset;
        if (vp2 < 0 || vp2 > 4) vp2 = 0;
        snprintf(opt_line, sizeof(opt_line), "VICTORY: %s", k_vshort[vp2]);
        realmrun_hud_font_text(fb, fb_w, fb_h, pitch, ox, oy, opt_line, col_dim);
    }

    /* 3 stacked scroll buttons: SAME AS LAST (id=71), BACK (id=70), START (id=69) */
    int focus_same  = (s->focus == cmd_same_row(s));
    int focus_start = (s->focus == cmd_start_row(s));
    int can_start   = realmrun_setup_can_start(s);
    int have_scroll_art = 0;

    if (cfg && cfg->but_med && cfg->but_med->width >= 138 &&
        cfg->but_med->height >= 132) {
        have_scroll_art = 1;
        setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                           ly->btn_same.x, ly->btn_same.y, cfg->but_med,
                           0, focus_same ? 33 : 0, 138, 33);
        setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                           ly->btn_back.x, ly->btn_back.y, cfg->but_med,
                           0, 0, 138, 33);
        setup_blit_pcx_sub(fb, fb_w, fb_h, pitch, pal,
                           ly->btn_start.x, ly->btn_start.y, cfg->but_med,
                           0, !can_start ? 66 : (focus_start ? 33 : 0), 138, 33);
    } else {
        setup_fb_fill(fb, fb_w, fb_h, pitch,
                      ly->btn_same.x, ly->btn_same.y, ly->btn_same.w, ly->btn_same.h, col_btn);
        setup_fb_frame(fb, fb_w, fb_h, pitch,
                       ly->btn_same.x, ly->btn_same.y, ly->btn_same.w, ly->btn_same.h,
                       focus_same ? col_focus : col_border);
        setup_fb_fill(fb, fb_w, fb_h, pitch,
                      ly->btn_back.x, ly->btn_back.y, ly->btn_back.w, ly->btn_back.h, col_btn);
        setup_fb_frame(fb, fb_w, fb_h, pitch,
                       ly->btn_back.x, ly->btn_back.y, ly->btn_back.w, ly->btn_back.h, col_border);
        setup_fb_fill(fb, fb_w, fb_h, pitch,
                      ly->btn_start.x, ly->btn_start.y, ly->btn_start.w, ly->btn_start.h, col_btn);
        setup_fb_frame(fb, fb_w, fb_h, pitch,
                       ly->btn_start.x, ly->btn_start.y, ly->btn_start.w, ly->btn_start.h,
                       focus_start ? col_focus : col_border);
    }
    uint8_t btn_ink = have_scroll_art ? col_scroll_ink : col_ink;
    setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                         ly->btn_same.x + ly->btn_same.w / 2,
                         ly->btn_same.y + (ly->btn_same.h - 9) / 2,
                         focus_same ? "> SAME AS LAST <" : "SAME AS LAST",
                         btn_ink, -1, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                         ly->btn_back.x + ly->btn_back.w / 2,
                         ly->btn_back.y + (ly->btn_back.h - 9) / 2,
                         "CANCEL", btn_ink, -1, REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                         ly->btn_start.x + ly->btn_start.w / 2,
                         ly->btn_start.y + (ly->btn_start.h - 9) / 2,
                         focus_start ? "> START GAME <" : "START",
                         !can_start ? col_dim : btn_ink, -1,
                         REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);

    /* Bottom status / help bar */
    const char *help = "ARROWS: MOVE/CYCLE  ENTER: SELECT";
    if (!can_start) {
        switch (realmrun_setup_start_reason_code(s)) {
        case REALMRUN_SETUP_START_NO_HUMAN:   help = "BLOCKED: NO HUMAN SIDE"; break;
        case REALMRUN_SETUP_START_OVER_LIMIT: help = "BLOCKED: OVER HUMAN LIMIT"; break;
        case REALMRUN_SETUP_START_FLAGGED:    help = "BLOCKED: PAD MISSING [!]"; break;
        default:                              help = "START BLOCKED"; break;
        }
    }
    if (!art || !can_start) {
        int hy = art ? 454 : ly->help_bar.y;
        setup_fb_text_styled(cfg, fb, fb_w, fb_h, pitch,
                             REALMRUN_SETUP_FB_W / 2, hy, help,
                             can_start ? col_ink : col_focus, (int)col_sh,
                             REALMRUN_TEXT_UI_SM, REALMRUN_TEXT_ALIGN_CENTER);
    }
}
