/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "menu.h"
#include "credits_screen.h"

#include <string.h>

/* Menu flow (T-M3-04a). Pure C11, no SDL, no heap. See menu.h for the model:
 * three synthetic screens, a back stack, focus + pointer routing, a scenario
 * list and an options model bound to real settings keys. */

/* Synthetic layout geometry in the fixed 640x480 canvas. */
#define TITLE_X   40
#define TITLE_Y   40
#define TITLE_W   (REALMRUN_UI_CANVAS_W - 2 * TITLE_X)
#define TITLE_H   48
#define LIST_X    130
#define LIST_Y    132
#define ROW_W     380
#define ROW_PITCH 34
#define ROW_H     30     /* drawn/hit height (< pitch leaves a visual gap) */
/* The scenario "Back" row sits below the fixed scroll window. */
#define BACK_Y    (LIST_Y + REALMRUN_MENU_VISIBLE * ROW_PITCH + 12)

/* Palette indices for the synthetic look (arbitrary 8-bit indexed values). */
#define COL_BG       0
#define COL_ROW      1
#define COL_ROW_FOCUS 4
#define COL_BORDER   15
#define COL_TEXT     15
#define COL_VALUE    14
#define COL_TITLE    14

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src)
        for (; src[i] && i + 1 < cap; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* ---- options model ------------------------------------------------------- */

void realmrun_menu_options_defaults(realmrun_menu_options *o)
{
    if (!o) return;
    memset(o, 0, sizeof(*o));
    realmrun_codepatch_defaults(&o->codepatch); /* master on + group defaults */
    o->scale_integer = 0;      /* nearest (preset default, D-010) */
    o->music_on = 1;           /* music on (preset default) */
    o->pause_when_hidden = 1;  /* pause_when_hidden true (preset default) */
}

void realmrun_menu_option_activate(realmrun_menu_options *o, realmrun_menu_opt opt)
{
    if (!o) return;
    switch (opt) {
    case REALMRUN_MENU_OPT_CODEPATCH:    o->codepatch.master = !o->codepatch.master; break;
    case REALMRUN_MENU_OPT_SCALE:        o->scale_integer = !o->scale_integer; break;
    case REALMRUN_MENU_OPT_MUSIC:        o->music_on = !o->music_on; break;
    case REALMRUN_MENU_OPT_PAUSE_HIDDEN: o->pause_when_hidden = !o->pause_when_hidden; break;
    default: break;
    }
}

void realmrun_menu_option_value(const realmrun_menu_options *o,
                                realmrun_menu_opt opt, char *out, size_t out_n)
{
    const char *v = "";
    if (o) {
        switch (opt) {
        case REALMRUN_MENU_OPT_CODEPATCH:    v = o->codepatch.master ? "on" : "off"; break;
        case REALMRUN_MENU_OPT_SCALE:        v = o->scale_integer ? "integer" : "nearest"; break;
        case REALMRUN_MENU_OPT_MUSIC:        v = o->music_on ? "on" : "off"; break;
        case REALMRUN_MENU_OPT_PAUSE_HIDDEN: v = o->pause_when_hidden ? "on" : "off"; break;
        default: break;
        }
    }
    copy_str(out, out_n, v);
}

const char *realmrun_menu_option_label(realmrun_menu_opt opt)
{
    switch (opt) {
    case REALMRUN_MENU_OPT_CODEPATCH:    return "Code Patch fixes";
    case REALMRUN_MENU_OPT_SCALE:        return "Scaling";
    case REALMRUN_MENU_OPT_MUSIC:        return "Music";
    case REALMRUN_MENU_OPT_PAUSE_HIDDEN: return "Pause when hidden";
    default: return "";
    }
}

const char *realmrun_menu_option_key(realmrun_menu_opt opt)
{
    switch (opt) {
    case REALMRUN_MENU_OPT_CODEPATCH:    return "codepatch_fixes";
    case REALMRUN_MENU_OPT_SCALE:        return "scale";
    case REALMRUN_MENU_OPT_MUSIC:        return "music";
    case REALMRUN_MENU_OPT_PAUSE_HIDDEN: return "pause_when_hidden";
    default: return "";
    }
}

const char *realmrun_menu_options_credit_line(const realmrun_menu *m)
{
    if (!m || m->cur != REALMRUN_MENU_OPTIONS) return "";
    if (!realmrun_credits_settings_shown_always()) return "";
    return realmrun_credits_settings_line();
}

/* ---- lifecycle + scenario list ------------------------------------------ */

void realmrun_menu_init(realmrun_menu *m)
{
    if (!m) return;
    memset(m, 0, sizeof(*m));
    realmrun_menu_options_defaults(&m->options);
    m->cur = REALMRUN_MENU_MAIN;
    m->depth = 0;
    m->focus = 0;
    m->scenario_count = 0;
    m->scenario_top = 0;
    m->selected_scenario = -1;
}

void realmrun_menu_clear_scenarios(realmrun_menu *m)
{
    if (!m) return;
    m->scenario_count = 0;
    m->scenario_top = 0;
    m->selected_scenario = -1;
    if (m->cur == REALMRUN_MENU_SCENARIO) m->focus = 0;
}

int realmrun_menu_add_scenario(realmrun_menu *m, const char *name)
{
    if (!m || !name || name[0] == '\0') return -1;
    if (m->scenario_count >= REALMRUN_MENU_MAX_SCENARIOS) return -1;
    int idx = m->scenario_count++;
    copy_str(m->scenarios[idx], REALMRUN_MENU_NAME_MAX, name);
    return idx;
}

/* ---- row model ----------------------------------------------------------- */

int realmrun_menu_item_count(const realmrun_menu *m)
{
    if (!m) return 0;
    switch (m->cur) {
    case REALMRUN_MENU_MAIN:     return 3;
    case REALMRUN_MENU_OPTIONS:  return REALMRUN_MENU_OPT_COUNT + 1; /* + Back */
    case REALMRUN_MENU_SCENARIO: return m->scenario_count + 1;       /* + Back */
    default: return 0;
    }
}

void realmrun_menu_item_text(const realmrun_menu *m, int i,
                             char *label, size_t label_n,
                             char *value, size_t value_n)
{
    copy_str(label, label_n, "");
    copy_str(value, value_n, "");
    if (!m || i < 0 || i >= realmrun_menu_item_count(m)) return;

    switch (m->cur) {
    case REALMRUN_MENU_MAIN:
        copy_str(label, label_n,
                 i == 0 ? "New Game" : i == 1 ? "Options" : "Quit");
        break;
    case REALMRUN_MENU_OPTIONS:
        if (i < REALMRUN_MENU_OPT_COUNT) {
            copy_str(label, label_n, realmrun_menu_option_label((realmrun_menu_opt)i));
            realmrun_menu_option_value(&m->options, (realmrun_menu_opt)i, value, value_n);
        } else {
            copy_str(label, label_n, "Back");
        }
        break;
    case REALMRUN_MENU_SCENARIO:
        if (i < m->scenario_count)
            copy_str(label, label_n, m->scenarios[i]);
        else
            copy_str(label, label_n, "Back");
        break;
    default: break;
    }
}

realmrun_ui_rect realmrun_menu_item_rect(const realmrun_menu *m, int i)
{
    realmrun_ui_rect r = { 0, 0, 0, 0 };
    if (!m || i < 0 || i >= realmrun_menu_item_count(m)) return r;

    if (m->cur == REALMRUN_MENU_SCENARIO) {
        if (i == m->scenario_count) { /* Back row, fixed position */
            r.x = LIST_X; r.y = BACK_Y; r.w = ROW_W; r.h = ROW_H;
            return r;
        }
        if (i < m->scenario_top || i >= m->scenario_top + REALMRUN_MENU_VISIBLE)
            return r; /* scrolled out of view -> empty */
        int slot = i - m->scenario_top;
        r.x = LIST_X; r.y = LIST_Y + slot * ROW_PITCH; r.w = ROW_W; r.h = ROW_H;
        return r;
    }

    /* MAIN / OPTIONS: every row visible, one pitch apart. */
    r.x = LIST_X; r.y = LIST_Y + i * ROW_PITCH; r.w = ROW_W; r.h = ROW_H;
    return r;
}

/* ---- queries ------------------------------------------------------------- */

realmrun_menu_screen realmrun_menu_screen_id(const realmrun_menu *m)
{
    return m ? m->cur : REALMRUN_MENU_MAIN;
}

int realmrun_menu_focus(const realmrun_menu *m) { return m ? m->focus : -1; }

int realmrun_menu_selected_scenario(const realmrun_menu *m)
{
    return m ? m->selected_scenario : -1;
}

const char *realmrun_menu_scenario_name(const realmrun_menu *m, int i)
{
    if (!m || i < 0 || i >= m->scenario_count) return "";
    return m->scenarios[i];
}

realmrun_menu_options *realmrun_menu_opts(realmrun_menu *m)
{
    return m ? &m->options : NULL;
}

/* ---- navigation ---------------------------------------------------------- */

static void goto_screen(realmrun_menu *m, realmrun_menu_screen s)
{
    if (m->depth < REALMRUN_MENU_STACK_MAX)
        m->stack[m->depth++] = m->cur;
    m->cur = s;
    m->focus = 0;
    m->scenario_top = 0;
}

/* Keep the scenario scroll window covering the focused scenario row. */
static void scroll_to_focus(realmrun_menu *m)
{
    if (m->cur != REALMRUN_MENU_SCENARIO) return;
    if (m->focus < m->scenario_count) {
        if (m->focus < m->scenario_top)
            m->scenario_top = m->focus;
        else if (m->focus >= m->scenario_top + REALMRUN_MENU_VISIBLE)
            m->scenario_top = m->focus - REALMRUN_MENU_VISIBLE + 1;
    }
    int max_top = m->scenario_count - REALMRUN_MENU_VISIBLE;
    if (max_top < 0) max_top = 0;
    if (m->scenario_top > max_top) m->scenario_top = max_top;
    if (m->scenario_top < 0) m->scenario_top = 0;
}

static void focus_step(realmrun_menu *m, int dir)
{
    int n = realmrun_menu_item_count(m);
    if (n <= 0) { m->focus = 0; return; }
    m->focus = ((m->focus + dir) % n + n) % n;
    scroll_to_focus(m);
}

void realmrun_menu_focus_next(realmrun_menu *m) { if (m) focus_step(m, +1); }
void realmrun_menu_focus_prev(realmrun_menu *m) { if (m) focus_step(m, -1); }

realmrun_menu_result realmrun_menu_back(realmrun_menu *m)
{
    if (!m || m->depth <= 0) return REALMRUN_MENU_RESULT_NONE;
    m->cur = m->stack[--m->depth];
    m->focus = 0;
    m->scenario_top = 0;
    return REALMRUN_MENU_RESULT_NAV;
}

realmrun_menu_result realmrun_menu_activate(realmrun_menu *m)
{
    if (!m) return REALMRUN_MENU_RESULT_NONE;
    int n = realmrun_menu_item_count(m);
    if (m->focus < 0 || m->focus >= n) return REALMRUN_MENU_RESULT_NONE;

    switch (m->cur) {
    case REALMRUN_MENU_MAIN:
        if (m->focus == 0) { goto_screen(m, REALMRUN_MENU_SCENARIO); return REALMRUN_MENU_RESULT_NAV; }
        if (m->focus == 1) { goto_screen(m, REALMRUN_MENU_OPTIONS);  return REALMRUN_MENU_RESULT_NAV; }
        return REALMRUN_MENU_RESULT_QUIT; /* Quit */

    case REALMRUN_MENU_OPTIONS:
        if (m->focus < REALMRUN_MENU_OPT_COUNT) {
            realmrun_menu_option_activate(&m->options, (realmrun_menu_opt)m->focus);
            return REALMRUN_MENU_RESULT_OPTION;
        }
        return realmrun_menu_back(m); /* Back */

    case REALMRUN_MENU_SCENARIO:
        if (m->focus < m->scenario_count) {
            m->selected_scenario = m->focus;
            return REALMRUN_MENU_RESULT_SCENARIO;
        }
        return realmrun_menu_back(m); /* Back */

    default: return REALMRUN_MENU_RESULT_NONE;
    }
}

/* ---- pointer routing ----------------------------------------------------- */

int realmrun_menu_hit(const realmrun_menu *m, int x, int y)
{
    if (!m) return -1;
    realmrun_ui_clamp_point(&x, &y);
    int n = realmrun_menu_item_count(m);
    for (int i = 0; i < n; i++) {
        realmrun_ui_rect r = realmrun_menu_item_rect(m, i);
        if (r.w <= 0 || r.h <= 0) continue;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
            return i;
    }
    return -1;
}

realmrun_menu_result realmrun_menu_pointer(realmrun_menu *m,
                                           realmrun_ui_ptr_event ev, int x, int y)
{
    if (!m) return REALMRUN_MENU_RESULT_NONE;
    int hit = realmrun_menu_hit(m, x, y);
    switch (ev) {
    case REALMRUN_UI_PTR_DOWN:
    case REALMRUN_UI_PTR_MOVE:
        if (hit >= 0) m->focus = hit;
        return REALMRUN_MENU_RESULT_NONE;
    case REALMRUN_UI_PTR_UP:
        if (hit >= 0) { m->focus = hit; return realmrun_menu_activate(m); }
        return REALMRUN_MENU_RESULT_NONE;
    default:
        return REALMRUN_MENU_RESULT_NONE;
    }
}

/* ---- rendering ----------------------------------------------------------- */

static void fill_rect(uint8_t *fb, realmrun_ui_rect r, uint8_t c)
{
    r = realmrun_ui_clamp_rect(r);
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++)
            fb[(size_t)y * REALMRUN_UI_CANVAS_W + x] = c;
}

static void border_rect(uint8_t *fb, realmrun_ui_rect r, uint8_t c)
{
    r = realmrun_ui_clamp_rect(r);
    if (r.w <= 0 || r.h <= 0) return;
    for (int x = r.x; x < r.x + r.w; x++) {
        fb[(size_t)r.y * REALMRUN_UI_CANVAS_W + x] = c;
        fb[(size_t)(r.y + r.h - 1) * REALMRUN_UI_CANVAS_W + x] = c;
    }
    for (int y = r.y; y < r.y + r.h; y++) {
        fb[(size_t)y * REALMRUN_UI_CANVAS_W + r.x] = c;
        fb[(size_t)y * REALMRUN_UI_CANVAS_W + r.x + r.w - 1] = c;
    }
}

static const char *screen_title(realmrun_menu_screen s)
{
    switch (s) {
    case REALMRUN_MENU_MAIN:     return "realmrun";
    case REALMRUN_MENU_SCENARIO: return "Select Scenario";
    case REALMRUN_MENU_OPTIONS:  return "Options";
    default: return "";
    }
}

void realmrun_menu_render(const realmrun_menu *m, uint8_t *fb,
                          const realmrun_font_registry *fonts)
{
    if (!m || !fb) return;
    memset(fb, COL_BG, (size_t)REALMRUN_UI_CANVAS_W * REALMRUN_UI_CANVAS_H);

    const realmrun_font *font = fonts ? realmrun_font_get(fonts, 0) : NULL;

    /* Title. */
    realmrun_ui_rect tr = { TITLE_X, TITLE_Y, TITLE_W, TITLE_H };
    border_rect(fb, tr, COL_BORDER);
    if (font)
        realmrun_font_draw(font, fb, REALMRUN_UI_CANVAS_W, REALMRUN_UI_CANVAS_H,
                           screen_title(m->cur), tr, REALMRUN_FONT_ALIGN_CENTER,
                           COL_TITLE);

    int n = realmrun_menu_item_count(m);
    for (int i = 0; i < n; i++) {
        realmrun_ui_rect r = realmrun_menu_item_rect(m, i);
        if (r.w <= 0 || r.h <= 0) continue;

        fill_rect(fb, r, i == m->focus ? COL_ROW_FOCUS : COL_ROW);
        border_rect(fb, r, COL_BORDER);

        if (!font) continue;
        char label[REALMRUN_FONT_LINE_MAX], value[REALMRUN_MENU_NAME_MAX];
        realmrun_menu_item_text(m, i, label, sizeof(label), value, sizeof(value));

        /* Label left, value right, inset by 6px inside the row. */
        realmrun_ui_rect inner = { r.x + 6, r.y, r.w - 12, r.h };
        realmrun_font_draw(font, fb, REALMRUN_UI_CANVAS_W, REALMRUN_UI_CANVAS_H,
                           label, inner, REALMRUN_FONT_ALIGN_LEFT, COL_TEXT);
        if (value[0])
            realmrun_font_draw(font, fb, REALMRUN_UI_CANVAS_W, REALMRUN_UI_CANVAS_H,
                               value, inner, REALMRUN_FONT_ALIGN_RIGHT, COL_VALUE);
    }

    const char *credit = realmrun_menu_options_credit_line(m);
    if (font && credit[0]) {
        realmrun_ui_rect cr = {
            TITLE_X,
            LIST_Y + (REALMRUN_MENU_OPT_COUNT + 1) * ROW_PITCH + 12,
            TITLE_W,
            ROW_H
        };
        realmrun_font_draw(font, fb, REALMRUN_UI_CANVAS_W, REALMRUN_UI_CANVAS_H,
                           credit, cr, REALMRUN_FONT_ALIGN_CENTER, COL_TEXT);
    }
}
