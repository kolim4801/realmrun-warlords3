/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "mapper.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>   /* mkdir (POSIX): create the per-GUID config dir */
#else
#include "platform_mkdir.h"
#endif

/* ====================================================================== */
/*  element catalogue (SDL GameController output elements, wizard order)  */
/* ====================================================================== */

static const realmrun_map_element MAP_ELEMENTS[] = {
    { "a",            "Press A",                          REALMRUN_MAP_ELEM_BUTTON },
    { "b",            "Press B",                          REALMRUN_MAP_ELEM_BUTTON },
    { "x",            "Press X",                          REALMRUN_MAP_ELEM_BUTTON },
    { "y",            "Press Y",                          REALMRUN_MAP_ELEM_BUTTON },
    { "back",         "Press Back / Select",              REALMRUN_MAP_ELEM_BUTTON },
    { "guide",        "Press Guide / Home (or skip)",     REALMRUN_MAP_ELEM_BUTTON },
    { "start",        "Press Start",                      REALMRUN_MAP_ELEM_BUTTON },
    { "leftstick",    "Press the left stick (L3)",        REALMRUN_MAP_ELEM_BUTTON },
    { "rightstick",   "Press the right stick (R3)",       REALMRUN_MAP_ELEM_BUTTON },
    { "leftshoulder", "Press the left shoulder (LB)",     REALMRUN_MAP_ELEM_BUTTON },
    { "rightshoulder","Press the right shoulder (RB)",    REALMRUN_MAP_ELEM_BUTTON },
    { "dpup",         "Press D-pad up",                   REALMRUN_MAP_ELEM_DPAD },
    { "dpdown",       "Press D-pad down",                 REALMRUN_MAP_ELEM_DPAD },
    { "dpleft",       "Press D-pad left",                 REALMRUN_MAP_ELEM_DPAD },
    { "dpright",      "Press D-pad right",                REALMRUN_MAP_ELEM_DPAD },
    { "leftx",        "Move the left stick right",        REALMRUN_MAP_ELEM_AXIS },
    { "lefty",        "Move the left stick down",         REALMRUN_MAP_ELEM_AXIS },
    { "rightx",       "Move the right stick right",       REALMRUN_MAP_ELEM_AXIS },
    { "righty",       "Move the right stick down",        REALMRUN_MAP_ELEM_AXIS },
    { "lefttrigger",  "Press the left trigger (LT)",      REALMRUN_MAP_ELEM_TRIGGER },
    { "righttrigger", "Press the right trigger (RT)",     REALMRUN_MAP_ELEM_TRIGGER },
};
#define MAP_ELEM_N ((int)(sizeof MAP_ELEMENTS / sizeof MAP_ELEMENTS[0]))

int realmrun_map_element_count(void)
{
    return MAP_ELEM_N;
}

const realmrun_map_element *realmrun_map_element_at(int i)
{
    if (i < 0 || i >= MAP_ELEM_N)
        return NULL;
    return &MAP_ELEMENTS[i];
}

/* ====================================================================== */
/*  physical input -> SDL mapping token                                   */
/* ====================================================================== */

realmrun_err realmrun_map_input_token(const realmrun_map_input *in, char *buf, size_t cap)
{
    if (!in || !buf || cap == 0)
        return REALMRUN_E_INVALID;
    if (in->index < 0)
        return REALMRUN_E_INVALID;

    int w = -1;
    switch (in->kind) {
    case REALMRUN_MAP_IN_BUTTON:
        w = snprintf(buf, cap, "b%d", in->index);
        break;
    case REALMRUN_MAP_IN_HAT:
        if (in->hat_mask <= 0)
            return REALMRUN_E_INVALID;
        w = snprintf(buf, cap, "h%d.%d", in->index, in->hat_mask);
        break;
    case REALMRUN_MAP_IN_AXIS: {
        const char *half = in->axis_half > 0 ? "+" : (in->axis_half < 0 ? "-" : "");
        const char *inv  = in->axis_invert ? "~" : "";
        w = snprintf(buf, cap, "%sa%d%s", half, in->index, inv);
        break;
    }
    default:
        return REALMRUN_E_INVALID;
    }
    if (w < 0)
        return REALMRUN_E_INVALID;
    if ((size_t)w >= cap)
        return REALMRUN_E_OVERRUN;
    return REALMRUN_OK;
}

int realmrun_map_axis_classify(realmrun_map_elem_kind kind, int axis_index,
                               int value, int rest, int threshold,
                               realmrun_map_input *out)
{
    if (!out || axis_index < 0 || threshold <= 0)
        return 0;
    long moved = (long)value - (long)rest;
    if (moved > -(long)threshold && moved < (long)threshold)
        return 0;   /* within the deadzone around rest: not a deflection */

    memset(out, 0, sizeof(*out));
    out->kind = REALMRUN_MAP_IN_AXIS;
    out->index = axis_index;
    if (kind == REALMRUN_MAP_ELEM_AXIS ||
        (kind == REALMRUN_MAP_ELEM_TRIGGER &&
         ((long)rest <= -16384 || (long)rest >= 16384))) {   /* rests near an extreme (noise-tolerant) */
        out->axis_half = 0;                  /* stick or extreme-resting trigger */
        out->axis_invert = (moved < 0);      /* polarity from the travel away from rest */
    } else {
        /* Zero-resting triggers use 0..extreme, without inversion: SDL's
         * full-axis trigger mapping would turn raw zero into half pressure. */
        out->axis_half = (moved < 0) ? -1 : +1;
    }
    return 1;
}

/* ====================================================================== */
/*  the guided wizard                                                     */
/* ====================================================================== */

void realmrun_map_wizard_begin(realmrun_map_wizard *w, const char *guid, const char *name)
{
    memset(w, 0, sizeof(*w));
    w->count = MAP_ELEM_N;
    w->cur = 0;
    w->cancelled = 0;
    snprintf(w->guid, sizeof w->guid, "%s", guid ? guid : "");
    snprintf(w->name, sizeof w->name, "%s", name && *name ? name : "Controller");
}

int realmrun_map_wizard_done(const realmrun_map_wizard *w)
{
    return w->cur >= w->count;
}

const realmrun_map_element *realmrun_map_wizard_current(const realmrun_map_wizard *w)
{
    if (w->cancelled || realmrun_map_wizard_done(w))
        return NULL;
    return realmrun_map_element_at(w->cur);
}

static int inputs_equal(const realmrun_map_input *a, const realmrun_map_input *b)
{
    return a->kind == b->kind && a->index == b->index &&
           a->hat_mask == b->hat_mask && a->axis_half == b->axis_half &&
           a->axis_invert == b->axis_invert;
}

realmrun_map_capture_result realmrun_map_wizard_capture(realmrun_map_wizard *w,
                                                        const realmrun_map_input *in)
{
    if (w->cancelled || realmrun_map_wizard_done(w))
        return REALMRUN_MAP_CAP_DONE;

    char tok[16];
    if (!in || in->kind == REALMRUN_MAP_IN_NONE ||
        realmrun_map_input_token(in, tok, sizeof tok) != REALMRUN_OK)
        return REALMRUN_MAP_CAP_INVALID;

    /* Refuse a physical input already bound to another element. */
    for (int i = 0; i < w->count; i++) {
        if (i == w->cur)
            continue;
        if (w->bind[i].kind != REALMRUN_MAP_IN_NONE && inputs_equal(&w->bind[i], in))
            return REALMRUN_MAP_CAP_DUPLICATE;
    }

    w->bind[w->cur] = *in;
    w->cur++;
    return REALMRUN_MAP_CAP_OK;
}

void realmrun_map_wizard_skip(realmrun_map_wizard *w)
{
    if (w->cancelled || realmrun_map_wizard_done(w))
        return;
    memset(&w->bind[w->cur], 0, sizeof w->bind[w->cur]);   /* leave unbound */
    w->cur++;
}

void realmrun_map_wizard_back(realmrun_map_wizard *w)
{
    if (w->cancelled || w->cur <= 0)
        return;
    w->cur--;
    memset(&w->bind[w->cur], 0, sizeof w->bind[w->cur]);   /* clear so it can be re-done */
}

void realmrun_map_wizard_cancel(realmrun_map_wizard *w)
{
    w->cancelled = 1;
}

/* Copy src into dst, replacing ',' (illegal in an SDL mapping field) with ' '. */
static void sanitize_field(char *dst, size_t cap, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++)
        dst[j++] = (src[i] == ',') ? ' ' : src[i];
    dst[j] = '\0';
}

realmrun_err realmrun_map_wizard_build(const realmrun_map_wizard *w,
                                       char *buf, size_t cap, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!buf || cap == 0)
        return REALMRUN_E_OVERRUN;
    if (w->cancelled || !realmrun_map_wizard_done(w))
        return REALMRUN_E_INVALID;

    char name[REALMRUN_MAP_NAME_MAX];
    char guid[REALMRUN_GUID_MAX];
    sanitize_field(name, sizeof name, w->name);
    sanitize_field(guid, sizeof guid, w->guid);

    size_t n = 0;
    int ret;
#define APPEND(...)                                                       \
    do {                                                                  \
        ret = snprintf(buf + n, cap - n, __VA_ARGS__);                    \
        if (ret < 0 || (size_t)ret >= cap - n) return REALMRUN_E_OVERRUN; \
        n += (size_t)ret;                                                 \
    } while (0)

    APPEND("%s,%s,", guid, name);
    for (int i = 0; i < w->count; i++) {
        if (w->bind[i].kind == REALMRUN_MAP_IN_NONE)
            continue;   /* skipped element: omit */
        char tok[16];
        if (realmrun_map_input_token(&w->bind[i], tok, sizeof tok) != REALMRUN_OK)
            return REALMRUN_E_INVALID;
        APPEND("%s:%s,", MAP_ELEMENTS[i].sdl_name, tok);
    }
    APPEND("platform:Linux,");
#undef APPEND

    if (out_len)
        *out_len = n;
    return REALMRUN_OK;
}

/* ====================================================================== */
/*  action rebinding + conflict handling                                  */
/* ====================================================================== */

/* A button's effective binding in `layer` (shift-layer INHERIT -> base layer). */
static realmrun_ctrl_binding effective(const realmrun_ctrl_layout *lay, int layer,
                                       realmrun_ctrl_button btn)
{
    realmrun_ctrl_binding b = lay->layers[layer].buttons[btn];
    if (layer == 1 && b.kind == REALMRUN_CA_INHERIT)
        b = lay->layers[0].buttons[btn];
    return b;
}

/* Two bindings clash only if both name the same *active* game action. Unbound
 * (NONE/INHERIT) and the stick-only POINTER/SCROLL never clash. */
static int binding_clash(const realmrun_ctrl_binding *a, const realmrun_ctrl_binding *b)
{
    if (a->kind == REALMRUN_CA_NONE || a->kind == REALMRUN_CA_INHERIT ||
        a->kind == REALMRUN_CA_POINTER || a->kind == REALMRUN_CA_SCROLL)
        return 0;
    if (a->kind != b->kind)
        return 0;
    if (a->kind == REALMRUN_CA_KEY)
        return a->key == b->key && a->mods == b->mods;
    return 1;   /* MOUSE_LEFT / MOUSE_RIGHT / OSK / LAYER_SHIFT */
}

static int find_conflict(const realmrun_ctrl_layout *lay, int layer,
                         realmrun_ctrl_button btn, const realmrun_ctrl_binding *want)
{
    for (int i = 0; i < REALMRUN_CBTN_COUNT; i++) {
        if (i == (int)btn)
            continue;
        realmrun_ctrl_binding e = effective(lay, layer, (realmrun_ctrl_button)i);
        if (binding_clash(want, &e))
            return i;
    }
    return -1;
}

realmrun_err realmrun_map_rebind(realmrun_ctrl_layout *lay, int layer,
                                 realmrun_ctrl_button btn,
                                 const realmrun_ctrl_binding *binding,
                                 realmrun_rebind_policy policy, int *out_conflict)
{
    if (out_conflict)
        *out_conflict = -1;
    if (!lay || !binding || layer < 0 || layer >= REALMRUN_CTRL_LAYERS ||
        (int)btn < 0 || (int)btn >= REALMRUN_CBTN_COUNT)
        return REALMRUN_E_INVALID;

    int conflict = find_conflict(lay, layer, btn, binding);
    if (out_conflict)
        *out_conflict = conflict;

    if (conflict < 0 || policy == REALMRUN_REBIND_FORCE) {
        lay->layers[layer].buttons[btn] = *binding;
        return REALMRUN_OK;
    }

    if (policy == REALMRUN_REBIND_REFUSE)
        return REALMRUN_E_INVALID;   /* leave the layout unchanged */

    /* SWAP: hand the clashing button this button's current effective action,
     * stored explicitly so it survives (never leaves a dangling INHERIT). */
    realmrun_ctrl_binding old = effective(lay, layer, btn);
    lay->layers[layer].buttons[conflict] = old;
    lay->layers[layer].buttons[btn] = *binding;
    return REALMRUN_OK;
}

realmrun_err realmrun_map_set_stick_role(realmrun_ctrl_layout *lay, int layer,
                                         realmrun_ctrl_stick stick,
                                         realmrun_ctrl_stick_role role)
{
    if (!lay || layer < 0 || layer >= REALMRUN_CTRL_LAYERS ||
        (int)stick < 0 || (int)stick >= REALMRUN_CSTICK_COUNT)
        return REALMRUN_E_INVALID;
    lay->layers[layer].sticks[stick] = role;
    return REALMRUN_OK;
}

/* ====================================================================== */
/*  per-GUID profile: own minimal TOML-subset writer / tolerant reader    */
/* ====================================================================== */

void realmrun_map_profile_default(realmrun_map_profile *p, const char *guid)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->guid, sizeof p->guid, "%s", guid ? guid : "");
    p->sdl_mapping[0] = '\0';
    realmrun_ctrl_layout_reset(&p->layout);   /* claw-default */
    p->extra[0] = '\0';
}

void realmrun_map_profile_reset(realmrun_map_profile *p)
{
    p->sdl_mapping[0] = '\0';
    p->extra[0] = '\0';
    realmrun_ctrl_layout_reset(&p->layout);
}

realmrun_err realmrun_map_profile_serialize(const realmrun_map_profile *p,
                                            char *buf, size_t cap, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!p || !buf || cap == 0)
        return REALMRUN_E_OVERRUN;

    /* The layout body ([layer0]/[layer1]) comes from the controller serialiser;
     * we strip its header (comment/version/id) and re-wrap it under the profile. */
    char lay[REALMRUN_CTRL_SERIAL_CAP];
    realmrun_err e = realmrun_ctrl_layout_serialize(&p->layout, lay, sizeof lay, NULL);
    if (e != REALMRUN_OK)
        return e;
    const char *body = strstr(lay, "[layer0]");
    if (!body)
        return REALMRUN_E_INVALID;

    size_t n = 0;
    int ret;
#define APPEND(...)                                                       \
    do {                                                                  \
        ret = snprintf(buf + n, cap - n, __VA_ARGS__);                    \
        if (ret < 0 || (size_t)ret >= cap - n) return REALMRUN_E_OVERRUN; \
        n += (size_t)ret;                                                 \
    } while (0)

    APPEND("# realmrun controller profile\n");
    APPEND("version=1\n");
    APPEND("guid=%s\n", p->guid);
    APPEND("sdl_mapping=%s\n", p->sdl_mapping);
    APPEND("layout_id=%s\n", p->layout.id);
    if (p->extra[0])
        APPEND("%s", p->extra);   /* preserved unknown lines, already newline-terminated */
    APPEND("%s", body);
#undef APPEND

    if (out_len)
        *out_len = n;
    return REALMRUN_OK;
}

/* Trim a trailing CR/LF/space/tab run in place. */
static void rstrip(char *s)
{
    size_t len = strlen(s);
    while (len && (s[len - 1] == '\r' || s[len - 1] == '\n' ||
                   s[len - 1] == ' '  || s[len - 1] == '\t'))
        s[--len] = '\0';
}

realmrun_err realmrun_map_profile_deserialize(const char *text, size_t len,
                                              realmrun_map_profile *out)
{
    realmrun_map_profile_default(out, "");
    if (!text || len == 0)
        return REALMRUN_OK;

    char *copy = malloc(len + 1);
    if (!copy)
        return REALMRUN_E_NOMEM;
    memcpy(copy, text, len);
    copy[len] = '\0';

    char layout_id[REALMRUN_CTRL_ID_MAX] = { 0 };
    size_t extra_n = 0;
    const char *body = NULL;   /* first [section] line, in `copy` */

    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '[') {                 /* layout body starts here */
            body = p;
            break;
        }
        if (*p == '\0' || *p == '#' || *p == '\r')
            continue;

        char *eq = strchr(p, '=');
        if (!eq) {                       /* junk line: keep it so a re-save preserves it */
            char keep[256];
            snprintf(keep, sizeof keep, "%s", p);
            rstrip(keep);
            if (keep[0]) {
                int w = snprintf(out->extra + extra_n, sizeof out->extra - extra_n,
                                 "%s\n", keep);
                if (w > 0 && (size_t)w < sizeof out->extra - extra_n)
                    extra_n += (size_t)w;
            }
            continue;
        }
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;
        rstrip(key);
        rstrip(val);

        if (strcmp(key, "version") == 0)
            continue;                    /* tolerant: structure is v1 regardless */
        if (strcmp(key, "guid") == 0) {
            snprintf(out->guid, sizeof out->guid, "%s", val);
            continue;
        }
        if (strcmp(key, "sdl_mapping") == 0) {
            snprintf(out->sdl_mapping, sizeof out->sdl_mapping, "%s", val);
            continue;
        }
        if (strcmp(key, "layout_id") == 0) {
            snprintf(layout_id, sizeof layout_id, "%s", val);
            continue;
        }
        /* Unknown top-level key: preserve it verbatim for a lossless re-save. */
        int w = snprintf(out->extra + extra_n, sizeof out->extra - extra_n,
                         "%s=%s\n", key, val);
        if (w > 0 && (size_t)w < sizeof out->extra - extra_n)
            extra_n += (size_t)w;
    }

    if (body) {
        /* Re-attach the layout id (the body starts at [layer0], past the id line)
         * and hand the rest to the controller layout parser. On any trouble we
         * keep the claw-default already in place (tolerant). */
        char *lay = malloc(len + REALMRUN_CTRL_ID_MAX + 8);
        if (!lay) {
            free(copy);
            return REALMRUN_E_NOMEM;
        }
        size_t off = 0;
        if (layout_id[0])
            off += (size_t)snprintf(lay, REALMRUN_CTRL_ID_MAX + 8, "id=%s\n", layout_id);
        /* strtok_r turned the first body line's leading '\n' into a split, but the
         * remainder of `copy` after `body` still holds the rest with embedded NULs
         * where newlines were; rebuild it from the original text instead. */
        size_t body_off = (size_t)(body - copy);
        size_t body_len = len - body_off;
        memcpy(lay + off, text + body_off, body_len);
        lay[off + body_len] = '\0';

        realmrun_ctrl_layout parsed;
        if (realmrun_ctrl_layout_deserialize(lay, off + body_len, &parsed) == REALMRUN_OK)
            out->layout = parsed;
        free(lay);
    }

    free(copy);
    return REALMRUN_OK;
}

/* ---------------------------------------------------------- file IO */

realmrun_err realmrun_map_profile_save_file(const realmrun_map_profile *p, const char *path)
{
    if (!p || !path || !*path)
        return REALMRUN_E_INVALID;

    char buf[REALMRUN_MAP_FILE_CAP];
    size_t n = 0;
    realmrun_err e = realmrun_map_profile_serialize(p, buf, sizeof buf, &n);
    if (e != REALMRUN_OK)
        return e;

#ifndef _WIN32
    char tmp[REALMRUN_MAP_PATH_MAX];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp)
        return REALMRUN_E_OVERRUN;

    FILE *f = fopen(tmp, "wb");
    if (!f)
        return REALMRUN_E_IO;
    size_t wrote = fwrite(buf, 1, n, f);
    int cerr = fclose(f);
    if (wrote != n || cerr != 0) {
        remove(tmp);
        return REALMRUN_E_IO;
    }
    if (rename(tmp, path) != 0) {       /* atomic replace on the same filesystem */
        remove(tmp);
        return REALMRUN_E_IO;
    }
#else
    if (realmrun_write_file_atomic(path, buf, n) != 0)
        return errno == ENAMETOOLONG ? REALMRUN_E_OVERRUN : REALMRUN_E_IO;
#endif
    return REALMRUN_OK;
}

realmrun_err realmrun_map_profile_load_file(const char *path, realmrun_map_profile *out)
{
    realmrun_map_profile_default(out, "");
    if (!path || !*path)
        return REALMRUN_E_NOT_FOUND;

#ifndef _WIN32
    FILE *f = fopen(path, "rb");
#else
    FILE *f = realmrun_fopen(path, "rb");
#endif
    if (!f)
        return REALMRUN_E_NOT_FOUND;    /* missing file tolerated: *out is default */

    char buf[REALMRUN_MAP_FILE_CAP];
    size_t n = fread(buf, 1, sizeof buf, f);
    int eof = feof(f);
    fclose(f);
    if (!eof)                           /* larger than any valid profile */
        return REALMRUN_E_OVERRUN;

    return realmrun_map_profile_deserialize(buf, n, out);
}

/* ---------------------------------------------------------- XDG helpers */

static int config_base(char *buf, size_t cap)
{
#ifndef _WIN32
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        if ((size_t)snprintf(buf, cap, "%s", xdg) >= cap)
            return 0;
        return 1;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        if ((size_t)snprintf(buf, cap, "%s/.config", home) >= cap)
            return 0;
        return 1;
    }
    return 0;
#else
    int found = realmrun_getenv_utf8("XDG_CONFIG_HOME", buf, cap);
    if (found) return found > 0;
    found = realmrun_getenv_utf8("HOME", buf, cap);
    if (found < 0) return 0;
    if (found) {
        size_t len = strlen(buf);
        return (size_t)snprintf(buf + len, cap - len, "/.config") < cap - len;
    }
    found = realmrun_getenv_utf8("APPDATA", buf, cap);
    if (!found) found = realmrun_getenv_utf8("LOCALAPPDATA", buf, cap);
    return found > 0;
#endif
}

int realmrun_map_profile_path(const char *guid, char *buf, size_t cap)
{
    if (!guid || !*guid)
        return 0;
    char base[REALMRUN_MAP_PATH_MAX];
    if (!config_base(base, sizeof base))
        return 0;
    if ((size_t)snprintf(buf, cap, "%s/realmrun/controllers/%s.toml", base, guid) >= cap)
        return 0;
    return 1;
}

#ifndef _WIN32
/* Create `path` and every missing ancestor (like `mkdir -p`). An existing
 * directory is fine; a real failure surfaces later when save_file cannot write
 * the temp file. Returns 1 on success, 0 on a path too long for the buffer. */
static int mkdir_p(const char *path)
{
    char tmp[REALMRUN_MAP_PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof tmp)
        return 0;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {   /* each intermediate component in turn */
        if (*p != '/')
            continue;
        *p = '\0';
        (void)mkdir(tmp, 0700);          /* ignore EEXIST / errors (see below) */
        *p = '/';
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
        /* ignored: reported by the subsequent fopen if the dir is unusable */
    }
    return 1;
}

#endif
/* Create <base> itself (the config base may not exist yet on a fresh account
 * or a brand-new $XDG_CONFIG_HOME) together with realmrun/controllers/. */
static int mkdir_p_config(const char *base)
{
    char path[REALMRUN_MAP_PATH_MAX];
    if ((size_t)snprintf(path, sizeof path, "%s/realmrun/controllers", base) >= sizeof path)
        return 0;
#ifndef _WIN32
    return mkdir_p(path);
#else
    return rr_mkdir_p(path, 0700) == 0;
#endif
}

realmrun_err realmrun_map_profile_load(const char *guid, realmrun_map_profile *out)
{
    realmrun_map_profile_default(out, guid);
    char path[REALMRUN_MAP_PATH_MAX];
    if (!realmrun_map_profile_path(guid, path, sizeof path))
        return REALMRUN_E_NOT_FOUND;
    realmrun_err e = realmrun_map_profile_load_file(path, out);
    /* load_file resets guid to "" from the file (or "" when missing); the
     * caller's guid is authoritative for a per-GUID profile. */
    snprintf(out->guid, sizeof out->guid, "%s", guid ? guid : "");
    return e;
}

realmrun_err realmrun_map_profile_save(const realmrun_map_profile *p)
{
    char base[REALMRUN_MAP_PATH_MAX];
    if (!config_base(base, sizeof base))
        return REALMRUN_E_NOT_FOUND;
    (void)mkdir_p_config(base);
    char path[REALMRUN_MAP_PATH_MAX];
    if (!realmrun_map_profile_path(p->guid, path, sizeof path))
        return REALMRUN_E_INVALID;
    return realmrun_map_profile_save_file(p, path);
}

realmrun_err realmrun_map_profile_remove(const char *guid)
{
    char path[REALMRUN_MAP_PATH_MAX];
    if (!realmrun_map_profile_path(guid, path, sizeof path))
        return REALMRUN_E_NOT_FOUND;
#ifndef _WIN32
    if (remove(path) != 0)
#else
    if (realmrun_remove(path) != 0)
#endif
        return REALMRUN_E_NOT_FOUND;    /* already absent == already claw-default */
    return REALMRUN_OK;
}
