/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "preset.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Strict minimal TOML-subset reader for realmrun launch presets (T-M7-02).
 * Pure C11, no SDL, no heap: everything works over the caller's text buffer and
 * the fixed-size realmrun_preset. See preset.h for the grammar. */

/* --- small lexical helpers ------------------------------------------------ */

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static int is_key_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

static int ci_equal(const char *t, size_t s, size_t e, const char *lit)
{
    size_t n = e - s;
    if (strlen(lit) != n) return 0;
    for (size_t i = 0; i < n; i++) {
        char a = t[s + i], b = lit[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static int span_equal(const char *t, size_t s, size_t e, const char *lit)
{
    size_t n = e - s;
    return strlen(lit) == n && memcmp(t + s, lit, n) == 0;
}

/* Set the line-numbered error (printf-style) and return E_INVALID. */
static realmrun_err failf(realmrun_preset_error *err, int line, const char *fmt, ...)
{
    if (err) {
        err->line = line;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err->message, sizeof err->message, fmt, ap);
        va_end(ap);
    }
    return REALMRUN_E_INVALID;
}

/* --- value parsers (operate on the trimmed value span [s, e)) ------------- */

/* "quoted" string -> dst (NUL-terminated). No escapes; the inner text may not
 * contain a double quote. `why` (may be NULL) gets a reason on failure. */
static int parse_string(const char *t, size_t s, size_t e, char *dst, size_t cap,
                        const char **why)
{
    if (e - s < 2 || t[s] != '"' || t[e - 1] != '"') {
        if (why) *why = "expected a \"quoted string\"";
        return 0;
    }
    size_t is = s + 1, ie = e - 1; /* inner */
    for (size_t i = is; i < ie; i++)
        if (t[i] == '"') { if (why) *why = "unexpected '\"' inside string"; return 0; }
    size_t n = ie - is;
    if (n >= cap) { if (why) *why = "value too long"; return 0; }
    memcpy(dst, t + is, n);
    dst[n] = '\0';
    return 1;
}

/* true|false|on|off (case-insensitive) -> *out (0/1). */
static int parse_bool(const char *t, size_t s, size_t e, int *out)
{
    if (ci_equal(t, s, e, "true") || ci_equal(t, s, e, "on"))  { *out = 1; return 1; }
    if (ci_equal(t, s, e, "false") || ci_equal(t, s, e, "off")) { *out = 0; return 1; }
    return 0;
}

/* [-]digits (fully consumed) -> *out. Rejects empty, non-digits and overflow. */
static int parse_int(const char *t, size_t s, size_t e, long *out)
{
    if (s == e) return 0;
    int neg = 0;
    size_t i = s;
    if (t[i] == '-') { neg = 1; i++; }
    if (i == e) return 0;                 /* a lone '-' */
    long v = 0;
    for (; i < e; i++) {
        if (t[i] < '0' || t[i] > '9') return 0;
        int d = t[i] - '0';
        if (v > (2000000000L - d) / 10) return 0; /* bounded well under LONG_MAX */
        v = v * 10 + d;
    }
    *out = neg ? -v : v;
    return 1;
}

/* One item of a [ ... ] list: its span plus whether it was double-quoted. */
typedef struct { size_t s, e; int quoted; } list_item;

/* Parse `[ item, item, ... ]` into `items` (cap `max`). Each item is trimmed;
 * quoted items keep their surrounding quotes in the span and set `quoted`.
 * Returns item count, or -1 with *why set (bad brackets / too many / empty item). */
static int parse_list(const char *t, size_t s, size_t e, list_item *items, int max,
                      const char **why)
{
    if (e - s < 2 || t[s] != '[' || t[e - 1] != ']') {
        if (why) *why = "expected a [ list ]";
        return -1;
    }
    size_t is = s + 1, ie = e - 1; /* inner, between the brackets */
    /* trim inner */
    while (is < ie && is_ws(t[is])) is++;
    while (ie > is && is_ws(t[ie - 1])) ie--;
    if (is == ie) return 0; /* [] -> empty; the caller decides if that is allowed */

    int n = 0;
    size_t p = is;
    for (;;) {
        /* one item up to the next top-level comma */
        size_t cs = p;
        while (p < ie && t[p] != ',') p++;
        size_t ce = p;
        /* trim the item */
        while (cs < ce && is_ws(t[cs])) cs++;
        while (ce > cs && is_ws(t[ce - 1])) ce--;
        if (cs == ce) { if (why) *why = "empty list item"; return -1; }
        if (n >= max) { if (why) *why = "too many list items"; return -1; }
        items[n].s = cs;
        items[n].e = ce;
        items[n].quoted = (ce - cs >= 2 && t[cs] == '"' && t[ce - 1] == '"');
        n++;
        if (p >= ie) break;
        p++; /* skip the comma */
        /* a trailing comma leaves an empty final item -> caught above next loop */
        if (p >= ie) { if (why) *why = "trailing comma in list"; return -1; }
    }
    return n;
}

/* --- known keys (duplicate tracking + dispatch) --------------------------- */

enum {
    K_DATA = 0, K_OVERLAY, K_RULES, K_CAMPAIGNS, K_CODEPATCH_FIXES,
    K_RESOLUTION, K_SCALING, K_PAUSE_WHEN_HIDDEN, K_MUSIC, K_INPUT, K_CONTROLLER,
    K_COUNT
};

static const char *const k_names[K_COUNT] = {
    "data", "overlay", "rules", "campaigns", "codepatch_fixes",
    "resolution", "scaling", "pause_when_hidden", "music", "input", "controller",
};

static int known_key(const char *t, size_t ks, size_t ke)
{
    for (int i = 0; i < K_COUNT; i++)
        if (span_equal(t, ks, ke, k_names[i])) return i;
    return -1;
}

#define LIST_MAX 8

static realmrun_err apply_value(realmrun_preset *p, int key, const char *t, size_t vs,
                                size_t ve, int line, realmrun_preset_error *err)
{
    const char *why = NULL;
    switch (key) {
    case K_DATA:
        if (!parse_string(t, vs, ve, p->data, sizeof p->data, &why))
            return failf(err, line, "data: %s", why);
        return REALMRUN_OK;
    case K_OVERLAY:
        if (!parse_string(t, vs, ve, p->overlay, sizeof p->overlay, &why))
            return failf(err, line, "overlay: %s", why);
        return REALMRUN_OK;
    case K_RULES:
        if (!parse_string(t, vs, ve, p->rules, sizeof p->rules, &why))
            return failf(err, line, "rules: %s", why);
        return REALMRUN_OK;
    case K_CAMPAIGNS:
        if (!parse_string(t, vs, ve, p->campaigns, sizeof p->campaigns, &why))
            return failf(err, line, "campaigns: %s", why);
        return REALMRUN_OK;
    case K_CONTROLLER:
        if (!parse_string(t, vs, ve, p->controller, sizeof p->controller, &why))
            return failf(err, line, "controller: %s", why);
        return REALMRUN_OK;
    case K_CODEPATCH_FIXES:
        if (!parse_bool(t, vs, ve, &p->codepatch_fixes))
            return failf(err, line, "codepatch_fixes: expected true/false/on/off");
        return REALMRUN_OK;
    case K_PAUSE_WHEN_HIDDEN:
        if (!parse_bool(t, vs, ve, &p->pause_when_hidden))
            return failf(err, line, "pause_when_hidden: expected true/false/on/off");
        return REALMRUN_OK;
    case K_MUSIC:
        if (!parse_bool(t, vs, ve, &p->music))
            return failf(err, line, "music: expected true/false/on/off");
        return REALMRUN_OK;
    case K_SCALING: {
        char buf[16];
        if (!parse_string(t, vs, ve, buf, sizeof buf, &why))
            return failf(err, line, "scaling: %s", why);
        if (strcmp(buf, "nearest") == 0)      p->scaling = REALMRUN_PRESET_SCALE_NEAREST;
        else if (strcmp(buf, "integer") == 0) p->scaling = REALMRUN_PRESET_SCALE_INTEGER;
        else return failf(err, line, "scaling: expected \"nearest\" or \"integer\"");
        return REALMRUN_OK;
    }
    case K_RESOLUTION: {
        list_item items[LIST_MAX];
        int n = parse_list(t, vs, ve, items, LIST_MAX, &why);
        if (n < 0) return failf(err, line, "resolution: %s", why);
        if (n != 2) return failf(err, line, "resolution: expected two ints [w, h]");
        long dim[2];
        for (int i = 0; i < 2; i++) {
            if (items[i].quoted || !parse_int(t, items[i].s, items[i].e, &dim[i]))
                return failf(err, line, "resolution: component %d is not an int", i + 1);
            if (dim[i] <= 0)
                return failf(err, line, "resolution: component %d must be positive", i + 1);
        }
        p->res_w = (int)dim[0];
        p->res_h = (int)dim[1];
        return REALMRUN_OK;
    }
    case K_INPUT: {
        list_item items[LIST_MAX];
        int n = parse_list(t, vs, ve, items, LIST_MAX, &why);
        if (n < 0) return failf(err, line, "input: %s", why);
        if (n == 0) return failf(err, line, "input: at least one class required");
        realmrun_input_set set;
        memset(&set, 0, sizeof set);
        for (int i = 0; i < n; i++) {
            if (!items[i].quoted)
                return failf(err, line, "input: class must be a \"quoted string\"");
            /* inner token, without the surrounding quotes */
            size_t ts = items[i].s + 1, te = items[i].e - 1;
            int cls = realmrun_input_class_from_name(t + ts, te - ts);
            if (cls < 0)
                return failf(err, line, "input: unknown class '%.*s'",
                             (int)(te - ts), t + ts);
            set.selected[cls] = 1; /* duplicates idempotent (D-015) */
        }
        p->input = set;
        return REALMRUN_OK;
    }
    default:
        return REALMRUN_OK; /* unreachable: known keys only */
    }
}

/* --- public API ----------------------------------------------------------- */

void realmrun_preset_init(realmrun_preset *p)
{
    if (!p) return;
    memset(p, 0, sizeof *p);
    realmrun_codepatch cp;
    realmrun_codepatch_defaults(&cp);
    p->codepatch_fixes = cp.master; /* D-011 master default on */
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        p->codepatch_group[g] = cp.group[g] ? 1 : 0;
    p->res_w = 640;               /* D-008 original resolution */
    p->res_h = 480;
    p->scaling = REALMRUN_PRESET_SCALE_NEAREST; /* D-010 default */
    p->pause_when_hidden = 1;     /* D-016 nothing while hidden */
    p->music = 1;
    /* input selection empty, paths empty, controller default: */
    memcpy(p->controller, "claw-default", sizeof "claw-default"); /* D-014 */
}

const char *realmrun_preset_scaling_name(realmrun_preset_scaling s)
{
    switch (s) {
    case REALMRUN_PRESET_SCALE_NEAREST: return "nearest";
    case REALMRUN_PRESET_SCALE_INTEGER: return "integer";
    }
    return NULL;
}

void realmrun_preset_codepatch(const realmrun_preset *p, realmrun_codepatch *out)
{
    if (!p || !out) return;
    realmrun_codepatch_defaults(out);   /* W3CP shipped-cfg group defaults */
    out->master = p->codepatch_fixes ? 1 : 0;
    for (int g = 0; g < REALMRUN_CODEPATCH_GROUP_COUNT; g++)
        out->group[g] = p->codepatch_group[g] ? 1 : 0;
}

realmrun_err realmrun_preset_parse(const char *text, size_t len, realmrun_preset *out,
                                   realmrun_preset_error *err)
{
    if (err) { err->line = 0; err->message[0] = '\0'; }
    if (!text || !out) return failf(err, 0, "null argument");

    realmrun_preset_init(out);

    int seen[K_COUNT];
    int seen_group[REALMRUN_CODEPATCH_GROUP_COUNT];
    memset(seen, 0, sizeof seen);
    memset(seen_group, 0, sizeof seen_group);

    size_t i = 0;
    int line = 0;
    while (i < len) {
        line++;
        size_t ls = i;
        while (i < len && text[i] != '\n') i++;
        size_t le = i;
        if (i < len) i++; /* consume the newline */

        /* trim the whole line */
        while (ls < le && is_ws(text[ls])) ls++;
        while (le > ls && is_ws(text[le - 1])) le--;
        if (ls == le) continue;              /* blank */
        if (text[ls] == '#') continue;       /* comment */

        if (text[ls] == '[') {               /* [table] header: tolerated, ignored */
            if (text[le - 1] != ']')
                return failf(err, line, "malformed table header");
            size_t ns = ls + 1, ne = le - 1;
            while (ns < ne && is_ws(text[ns])) ns++;
            while (ne > ns && is_ws(text[ne - 1])) ne--;
            if (ns == ne)
                return failf(err, line, "empty table header");
            for (size_t k = ns; k < ne; k++)
                if (text[k] == '[' || text[k] == ']')
                    return failf(err, line, "malformed table header");
            continue;
        }

        /* key = value */
        size_t eq = ls;
        while (eq < le && text[eq] != '=') eq++;
        if (eq == le)
            return failf(err, line, "expected 'key = value'");

        size_t ks = ls, ke = eq;
        while (ke > ks && is_ws(text[ke - 1])) ke--;
        if (ks == ke)
            return failf(err, line, "empty key");
        for (size_t k = ks; k < ke; k++)
            if (!is_key_char(text[k]))
                return failf(err, line, "invalid character in key");

        size_t vs = eq + 1, ve = le;
        while (vs < ve && is_ws(text[vs])) vs++;
        while (ve > vs && is_ws(text[ve - 1])) ve--;
        if (vs == ve)
            return failf(err, line, "missing value");

        if (ke - ks >= 10 && memcmp(text + ks, "codepatch.", 10) == 0) {
            size_t gs = ks + 10, gn = ke - gs;
            char gname[REALMRUN_PRESET_NAME_MAX];
            if (gn == 0 || gn >= sizeof gname)
                return failf(err, line, "unknown codepatch group '%.*s'",
                             (int)gn, text + gs);
            memcpy(gname, text + gs, gn);
            gname[gn] = '\0';
            realmrun_codepatch_group grp;
            if (!realmrun_codepatch_group_by_name(gname, &grp))
                return failf(err, line, "unknown codepatch group '%s'", gname);
            if (seen_group[grp])
                return failf(err, line, "duplicate key 'codepatch.%s'", gname);
            seen_group[grp] = 1;
            if (!parse_bool(text, vs, ve, &out->codepatch_group[grp]))
                return failf(err, line, "codepatch.%s: expected true/false/on/off", gname);
            continue;
        }

        int key = known_key(text, ks, ke);
        if (key < 0) {
            /* unknown key -> warning, never fatal (forward compatible) */
            out->warn_count++;
            if (out->warn_stored < REALMRUN_PRESET_WARN_MAX) {
                size_t n = ke - ks;
                if (n >= REALMRUN_PRESET_NAME_MAX) n = REALMRUN_PRESET_NAME_MAX - 1;
                memcpy(out->warn[out->warn_stored], text + ks, n);
                out->warn[out->warn_stored][n] = '\0';
                out->warn_stored++;
            }
            continue;
        }

        if (seen[key])
            return failf(err, line, "duplicate key '%s'", k_names[key]);
        seen[key] = 1;

        realmrun_err e = apply_value(out, key, text, vs, ve, line, err);
        if (e != REALMRUN_OK) return e;
    }

    return REALMRUN_OK;
}
