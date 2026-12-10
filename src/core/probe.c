/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "probe.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Compile-time arch of this binary, used only as a CLI fallback when
 * /proc/cpuinfo yields nothing (realmrun_probe_read_linux itself never guesses,
 * so tests over a fake tree stay deterministic). */
#if defined(__x86_64__) || defined(_M_X64)
#  define REALMRUN_HOST_ARCH "x86_64"
#elif defined(__aarch64__)
#  define REALMRUN_HOST_ARCH "aarch64"
#elif defined(__i386__) || defined(_M_IX86)
#  define REALMRUN_HOST_ARCH "x86"
#elif defined(__arm__)
#  define REALMRUN_HOST_ARCH "arm"
#else
#  define REALMRUN_HOST_ARCH "unknown"
#endif

const char *realmrun_probe_host_arch(void)
{
    return REALMRUN_HOST_ARCH;
}

void realmrun_probe_init(realmrun_probe *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    snprintf(p->arch, sizeof(p->arch), "unknown");
    p->cpu_model[0] = '\0';
    /* counts, ram, gpu_count, sdl_present already zeroed by memset */
}

const char *realmrun_probe_input_class_name(realmrun_input_class c)
{
    switch (c) {
    case REALMRUN_INPUT_KEYBOARD: return "keyboard";
    case REALMRUN_INPUT_MOUSE:    return "mouse";
    case REALMRUN_INPUT_TOUCH:    return "touch";
    case REALMRUN_INPUT_PEN:      return "pen";
    case REALMRUN_INPUT_JOYSTICK: return "joystick";
    default:                      return "unknown";
    }
}

/* --- small filesystem helpers (root-prefixed, absence-tolerant) ---------- */

/* Read <root><rel> whole into a malloc'd NUL-terminated buffer. `rel` starts
 * with '/'. Returns NULL on any failure (absent/unreadable/too large); callers
 * treat that as "fact unknown", not an error. *out_len (may be NULL) excludes
 * the NUL. Capped so a pathological /proc file cannot exhaust memory. */
#define PROBE_FILE_CAP (1u << 20)   /* 1 MiB is ample for any /proc/sys text */

static char *read_text_file(const char *root, const char *rel, size_t *out_len)
{
    char path[REALMRUN_PROBE_PATH_MAX];
    const char *r = (root && root[0]) ? root : "";
    int n = snprintf(path, sizeof(path), "%s%s", r, rel);
    if (n < 0 || (size_t)n >= sizeof(path)) return NULL;

    FILE *f = fopen(path, "rb");
    if (!f) return NULL;

    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            if (cap >= PROBE_FILE_CAP) { free(buf); fclose(f); return NULL; }
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096) break;
    }
    fclose(f);
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

/* Iterate NUL-terminated `text` line by line (modifies nothing). Returns the
 * start of the next line and sets *line_len to its length (no newline), or NULL
 * at the end. `*cursor` is advanced past the newline. */
static const char *next_line(const char **cursor, size_t *line_len)
{
    const char *s = *cursor;
    if (!s || *s == '\0') return NULL;
    const char *nl = strchr(s, '\n');
    if (nl) {
        *line_len = (size_t)(nl - s);
        *cursor = nl + 1;
    } else {
        *line_len = strlen(s);
        *cursor = s + *line_len;
    }
    /* strip a trailing '\r' (CRLF tolerance) */
    if (*line_len > 0 && s[*line_len - 1] == '\r') (*line_len)--;
    return s;
}

/* Case-insensitive test that `line` (length len) begins with `prefix`. */
static int line_starts_with(const char *line, size_t len, const char *prefix)
{
    size_t pl = strlen(prefix);
    if (len < pl) return 0;
    for (size_t i = 0; i < pl; i++)
        if (tolower((unsigned char)line[i]) != tolower((unsigned char)prefix[i]))
            return 0;
    return 1;
}

/* Value after the first ':' in a "key : value" cpuinfo/meminfo line, leading
 * whitespace trimmed. Writes up to cap-1 bytes into out; trailing whitespace
 * dropped. Returns 1 if a ':' was found, else 0 (out set to ""). */
static int kv_value(const char *line, size_t len, char *out, size_t cap)
{
    out[0] = '\0';
    const char *colon = memchr(line, ':', len);
    if (!colon) return 0;
    const char *v = colon + 1;
    const char *end = line + len;
    while (v < end && (*v == ' ' || *v == '\t')) v++;
    while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
    size_t vlen = (size_t)(end - v);
    if (vlen >= cap) vlen = cap - 1;
    memcpy(out, v, vlen);
    out[vlen] = '\0';
    return 1;
}

/* --- /proc/cpuinfo ------------------------------------------------------- */

static void read_cpuinfo(realmrun_probe *p, const char *root)
{
    size_t len = 0;
    char *text = read_text_file(root, "/proc/cpuinfo", &len);
    if (!text) return;

    int cores = 0;
    int have_vendor_id = 0, have_lm = 0, have_arm = 0, arm_arch = 0;
    char model[REALMRUN_PROBE_MODEL_MAX] = "";

    const char *cur = text;
    const char *line;
    size_t llen;
    while ((line = next_line(&cur, &llen)) != NULL) {
        if (line_starts_with(line, llen, "processor")) {
            /* "processor\t: N" — one per logical core */
            if (memchr(line, ':', llen)) cores++;
        } else if (line_starts_with(line, llen, "vendor_id")) {
            have_vendor_id = 1;
        } else if (line_starts_with(line, llen, "flags")) {
            /* x86 long mode => 64-bit */
            if (llen >= 3) {
                /* look for a whitespace-delimited "lm" token */
                for (size_t i = 0; i + 1 < llen; i++) {
                    if (line[i] == 'l' && line[i + 1] == 'm' &&
                        (i == 0 || line[i - 1] == ' ') &&
                        (i + 2 >= llen || line[i + 2] == ' ')) { have_lm = 1; break; }
                }
            }
        } else if (line_starts_with(line, llen, "CPU architecture")) {
            have_arm = 1;
            char v[16];
            if (kv_value(line, llen, v, sizeof(v))) arm_arch = atoi(v);
        } else if (line_starts_with(line, llen, "CPU implementer")) {
            have_arm = 1;
        } else if (model[0] == '\0' &&
                   (line_starts_with(line, llen, "model name") ||
                    line_starts_with(line, llen, "Model name"))) {
            kv_value(line, llen, model, sizeof(model));
        }
    }
    /* ARM cpuinfo often lacks "model name"; fall back to Hardware/Model. */
    if (model[0] == '\0') {
        cur = text;
        while ((line = next_line(&cur, &llen)) != NULL) {
            if (line_starts_with(line, llen, "Hardware") ||
                (line_starts_with(line, llen, "Model") &&
                 !line_starts_with(line, llen, "Model name"))) {
                kv_value(line, llen, model, sizeof(model));
                if (model[0]) break;
            }
        }
    }

    p->cpu_cores = cores;
    if (model[0]) snprintf(p->cpu_model, sizeof(p->cpu_model), "%s", model);

    /* Arch classification from the facts above; left "unknown" when unsure so a
     * fake tree is deterministic (the CLI applies a compile-time fallback). */
    if (have_lm) {
        snprintf(p->arch, sizeof(p->arch), "x86_64");
    } else if (have_vendor_id) {
        snprintf(p->arch, sizeof(p->arch), "x86");
    } else if (have_arm) {
        snprintf(p->arch, sizeof(p->arch), arm_arch >= 8 ? "aarch64" : "arm");
    }

    free(text);
}

/* --- /proc/meminfo ------------------------------------------------------- */

static void read_meminfo(realmrun_probe *p, const char *root)
{
    size_t len = 0;
    char *text = read_text_file(root, "/proc/meminfo", &len);
    if (!text) return;

    const char *cur = text;
    const char *line;
    size_t llen;
    while ((line = next_line(&cur, &llen)) != NULL) {
        if (line_starts_with(line, llen, "MemTotal")) {
            char v[32];
            if (kv_value(line, llen, v, sizeof(v))) {
                /* value is like "2030000 kB" */
                unsigned long long kib = strtoull(v, NULL, 10);
                p->ram_total_kib = (uint64_t)kib;
                p->low_ram = (kib > 0 && kib <= REALMRUN_PROBE_LOW_RAM_KIB) ? 1 : 0;
            }
            break;
        }
    }
    free(text);
}

/* --- /sys/class/drm (GPU vendor ids) ------------------------------------- */

static const char *gpu_vendor_name(const char *id_lower)
{
    static const struct { const char *id; const char *name; } map[] = {
        { "0x1002", "AMD" },
        { "0x10de", "NVIDIA" },
        { "0x8086", "Intel" },
        { "0x1af4", "Red Hat (virtio-gpu)" },
        { "0x1b36", "Red Hat (QXL)" },
        { "0x15ad", "VMware" },
        { "0x1414", "Microsoft (Hyper-V)" },
        { "0x1a03", "ASPEED" },
        { "0x1d17", "Zhaoxin" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (strcmp(map[i].id, id_lower) == 0) return map[i].name;
    return "unknown";
}

/* True for a bare DRM card dir "cardN" (digits only, no "-connector" suffix). */
static int is_card_name(const char *name)
{
    if (strncmp(name, "card", 4) != 0 || name[4] == '\0') return 0;
    for (const char *s = name + 4; *s; s++)
        if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

static int card_name_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void read_drm(realmrun_probe *p, const char *root)
{
    char dirpath[REALMRUN_PROBE_PATH_MAX];
    const char *r = (root && root[0]) ? root : "";
    int n = snprintf(dirpath, sizeof(dirpath), "%s/sys/class/drm", r);
    if (n < 0 || (size_t)n >= sizeof(dirpath)) return;

    DIR *d = opendir(dirpath);
    if (!d) return;

    /* collect card names first so the output order is deterministic */
    char *cards[REALMRUN_PROBE_GPUS_MAX];
    int ncards = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && ncards < REALMRUN_PROBE_GPUS_MAX) {
        if (!is_card_name(de->d_name)) continue;
        cards[ncards] = strdup(de->d_name);
        if (!cards[ncards]) break;
        ncards++;
    }
    closedir(d);
    qsort(cards, (size_t)ncards, sizeof(cards[0]), card_name_cmp);

    for (int i = 0; i < ncards; i++) {
        if (p->gpu_count < REALMRUN_PROBE_GPUS_MAX) {
            char rel[REALMRUN_PROBE_PATH_MAX];
            if (snprintf(rel, sizeof(rel), "/sys/class/drm/%s/device/vendor",
                         cards[i]) < (int)sizeof(rel)) {
                size_t vlen = 0;
                char *vtext = read_text_file(root, rel, &vlen);
                if (vtext) {
                    /* "0x1002\n" -> lowercase, newline-trimmed */
                    char idbuf[REALMRUN_PROBE_VENDOR_MAX] = "";
                    size_t j = 0;
                    for (size_t k = 0; vtext[k] && j + 1 < sizeof(idbuf); k++) {
                        char c = vtext[k];
                        if (c == '\n' || c == '\r' || c == ' ' || c == '\t') break;
                        idbuf[j++] = (char)tolower((unsigned char)c);
                    }
                    idbuf[j] = '\0';
                    if (idbuf[0]) {
                        realmrun_probe_gpu *g = &p->gpus[p->gpu_count++];
                        snprintf(g->vendor_id, sizeof(g->vendor_id), "%s", idbuf);
                        snprintf(g->name, sizeof(g->name), "%s", gpu_vendor_name(idbuf));
                    }
                    free(vtext);
                }
            }
        }
        free(cards[i]);
    }
}

/* --- /proc/bus/input/devices (input device-class counts) ----------------- */

/* Best-effort classification from the Handlers line, the PROP mask and the
 * device Name. This is a pre-selection hint, not udev-grade taxonomy: the
 * installer refines it with ID_INPUT_* and SDL (INSTALLER.md step 1). */
static void classify_input_block(realmrun_probe *p, const char *block, size_t len)
{
    int is_kbd = 0, is_mouse = 0, is_js = 0, is_touch = 0, is_pen = 0;
    char name_lower[128] = "";

    const char *cur = block;
    const char *stop = block + len;
    while (cur < stop) {
        size_t llen;
        const char *line = next_line(&cur, &llen);
        if (!line) break;
        if (line > stop) break;

        if (line_starts_with(line, llen, "H: Handlers=")) {
            /* tokenise the handler list on whitespace */
            const char *s = line + strlen("H: Handlers=");
            const char *e = line + llen;
            const char *tok = s;
            while (tok <= e) {
                if (tok == e || *tok == ' ' || *tok == '\t') {
                    size_t tl = (size_t)(tok - s);
                    if (tl > 0) {
                        if (tl == 3 && strncmp(s, "kbd", 3) == 0) is_kbd = 1;
                        else if (tl >= 5 && strncmp(s, "mouse", 5) == 0) is_mouse = 1;
                        else if (tl >= 2 && s[0] == 'j' && s[1] == 's' &&
                                 (tl == 2 || isdigit((unsigned char)s[2]))) is_js = 1;
                    }
                    s = tok + 1;
                }
                tok++;
            }
        } else if (line_starts_with(line, llen, "B: PROP=")) {
            /* value follows "PROP=", a hex mask of INPUT_PROP_* bits */
            unsigned long prop = strtoul(line + strlen("B: PROP="), NULL, 16);
            /* INPUT_PROP_DIRECT (bit 1) => touchscreen */
            if (prop & (1ul << 1)) is_touch = 1;
        } else if (line_starts_with(line, llen, "N: Name=")) {
            const char *s = line + strlen("N: Name=");
            size_t j = 0;
            for (const char *q = s; q < line + llen && j + 1 < sizeof(name_lower); q++) {
                if (*q == '"') continue;
                name_lower[j++] = (char)tolower((unsigned char)*q);
            }
            name_lower[j] = '\0';
        }
    }

    if (name_lower[0]) {
        if (strstr(name_lower, "touchscreen") || strstr(name_lower, "touch screen"))
            is_touch = 1;
        if (strstr(name_lower, "stylus") || strstr(name_lower, "wacom") ||
            strstr(name_lower, " pen") || strstr(name_lower, "pen "))
            is_pen = 1;
    }

    if (is_kbd)   p->input_counts[REALMRUN_INPUT_KEYBOARD]++;
    if (is_mouse) p->input_counts[REALMRUN_INPUT_MOUSE]++;
    if (is_touch) p->input_counts[REALMRUN_INPUT_TOUCH]++;
    if (is_pen)   p->input_counts[REALMRUN_INPUT_PEN]++;
    if (is_js)    p->input_counts[REALMRUN_INPUT_JOYSTICK]++;
}

static void read_input_devices(realmrun_probe *p, const char *root)
{
    size_t len = 0;
    char *text = read_text_file(root, "/proc/bus/input/devices", &len);
    if (!text) return;

    /* blocks are separated by a blank line */
    const char *block = text;
    const char *end = text + len;
    const char *q = text;
    while (q < end) {
        int blank = (q[0] == '\n') ||
                    (q[0] == '\r' && (q + 1 == end || q[1] == '\n'));
        if (blank) {
            if (q > block) classify_input_block(p, block, (size_t)(q - block));
            /* skip the blank line separator */
            if (q < end && q[0] == '\r') q++;
            if (q < end && q[0] == '\n') q++;
            block = q;
        } else {
            const char *nl = memchr(q, '\n', (size_t)(end - q));
            q = nl ? nl + 1 : end;
        }
    }
    /* a final block not followed by a blank line */
    if (end > block) classify_input_block(p, block, (size_t)(end - block));
    free(text);
}

realmrun_err realmrun_probe_read_linux(realmrun_probe *p, const char *root)
{
    if (!p) return REALMRUN_E_INVALID;
    read_cpuinfo(p, root);
    read_meminfo(p, root);
    read_drm(p, root);
    read_input_devices(p, root);
    return REALMRUN_OK;
}

/* --- gamecontrollerdb.txt locate hook (never vendored) ------------------- */

realmrun_err realmrun_probe_locate_gamecontrollerdb(const char *root,
                                                    char *out, size_t cap)
{
    /* Candidate system locations, in priority order. We do NOT ship this file
     * (its licensing is an open question, LEGAL §6 / HANDOFF-LOG); we only
     * point SDL at a copy the user/distro already has. */
    static const char *const candidates[] = {
        "/usr/local/share/realmrun/gamecontrollerdb.txt",
        "/usr/share/realmrun/gamecontrollerdb.txt",
        "/usr/local/share/SDL2/gamecontrollerdb.txt",
        "/usr/share/SDL2/gamecontrollerdb.txt",
        "/usr/share/gamecontrollerdb/gamecontrollerdb.txt",
    };
    const char *r = (root && root[0]) ? root : "";
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        char path[REALMRUN_PROBE_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s%s", r, candidates[i]);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;
        FILE *f = fopen(path, "rb");
        if (f) {
            fclose(f);
            if ((size_t)n >= cap) return REALMRUN_E_OVERRUN;
            memcpy(out, path, (size_t)n + 1);
            return REALMRUN_OK;
        }
    }
    return REALMRUN_E_NOT_FOUND;
}

/* --- minimal JSON writer (no library) ------------------------------------ */

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    overflow;
} json_writer;

static void jw_putc(json_writer *w, char c)
{
    if (w->len + 1 >= w->cap) { w->overflow = 1; return; }
    w->buf[w->len++] = c;
}

static void jw_raw(json_writer *w, const char *s)
{
    for (; *s; s++) jw_putc(w, *s);
}

static void jw_indent(json_writer *w, int depth)
{
    for (int i = 0; i < depth * 2; i++) jw_putc(w, ' ');
}

/* Emit `s` as a JSON string literal, quotes included, fully escaped. */
static void jw_str(json_writer *w, const char *s)
{
    jw_putc(w, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
        case '"':  jw_raw(w, "\\\""); break;
        case '\\': jw_raw(w, "\\\\"); break;
        case '\b': jw_raw(w, "\\b");  break;
        case '\f': jw_raw(w, "\\f");  break;
        case '\n': jw_raw(w, "\\n");  break;
        case '\r': jw_raw(w, "\\r");  break;
        case '\t': jw_raw(w, "\\t");  break;
        default:
            if (c < 0x20) {
                char esc[7];
                snprintf(esc, sizeof(esc), "\\u%04x", c);
                jw_raw(w, esc);
            } else {
                jw_putc(w, (char)c);   /* printable ASCII or raw UTF-8 byte */
            }
        }
    }
    jw_putc(w, '"');
}

static void jw_int(json_writer *w, long long v)
{
    char n[32];
    snprintf(n, sizeof(n), "%lld", v);
    jw_raw(w, n);
}

static void jw_u64(json_writer *w, uint64_t v)
{
    char n[32];
    snprintf(n, sizeof(n), "%llu", (unsigned long long)v);
    jw_raw(w, n);
}

static void jw_bool(json_writer *w, int v)
{
    jw_raw(w, v ? "true" : "false");
}

/* "  \"key\": " at the given depth. */
static void jw_key(json_writer *w, int depth, const char *key)
{
    jw_indent(w, depth);
    jw_str(w, key);
    jw_raw(w, ": ");
}

realmrun_err realmrun_probe_write_json(const realmrun_probe *p, char *buf, size_t cap,
                                       size_t *out_len)
{
    if (!p || !buf || cap == 0) return REALMRUN_E_INVALID;
    json_writer w = { buf, cap, 0, 0 };

    jw_raw(&w, "{\n");

    jw_key(&w, 1, "schema"); jw_str(&w, "realmrun-probe/1"); jw_raw(&w, ",\n");

    /* cpu */
    jw_key(&w, 1, "cpu"); jw_raw(&w, "{\n");
    jw_key(&w, 2, "arch");  jw_str(&w, p->arch);      jw_raw(&w, ",\n");
    jw_key(&w, 2, "model"); jw_str(&w, p->cpu_model); jw_raw(&w, ",\n");
    jw_key(&w, 2, "cores"); jw_int(&w, p->cpu_cores); jw_raw(&w, "\n");
    jw_indent(&w, 1); jw_raw(&w, "},\n");

    /* ram */
    jw_key(&w, 1, "ram"); jw_raw(&w, "{\n");
    jw_key(&w, 2, "total_kib"); jw_u64(&w, p->ram_total_kib); jw_raw(&w, ",\n");
    jw_key(&w, 2, "low_ram");   jw_bool(&w, p->low_ram);      jw_raw(&w, "\n");
    jw_indent(&w, 1); jw_raw(&w, "},\n");

    /* gpus */
    jw_key(&w, 1, "gpus"); jw_raw(&w, "[");
    if (p->gpu_count > 0) {
        jw_raw(&w, "\n");
        for (int i = 0; i < p->gpu_count; i++) {
            jw_indent(&w, 2); jw_raw(&w, "{ ");
            jw_str(&w, "vendor_id"); jw_raw(&w, ": "); jw_str(&w, p->gpus[i].vendor_id);
            jw_raw(&w, ", ");
            jw_str(&w, "name"); jw_raw(&w, ": "); jw_str(&w, p->gpus[i].name);
            jw_raw(&w, " }");
            jw_raw(&w, i + 1 < p->gpu_count ? ",\n" : "\n");
        }
        jw_indent(&w, 1);
    }
    jw_raw(&w, "],\n");

    /* input_classes */
    jw_key(&w, 1, "input_classes"); jw_raw(&w, "{\n");
    for (int c = 0; c < REALMRUN_INPUT_CLASS_COUNT; c++) {
        jw_key(&w, 2, realmrun_probe_input_class_name((realmrun_input_class)c));
        jw_int(&w, p->input_counts[c]);
        jw_raw(&w, c + 1 < REALMRUN_INPUT_CLASS_COUNT ? ",\n" : "\n");
    }
    jw_indent(&w, 1); jw_raw(&w, "},\n");

    /* sdl */
    jw_key(&w, 1, "sdl"); jw_raw(&w, "{\n");
    jw_key(&w, 2, "present"); jw_bool(&w, p->sdl_present);
    if (!p->sdl_present) {
        jw_raw(&w, "\n");
    } else {
        jw_raw(&w, ",\n");

        jw_key(&w, 2, "renderers"); jw_raw(&w, "[");
        for (int i = 0; i < p->renderer_count; i++) {
            if (i == 0) jw_putc(&w, ' ');
            jw_str(&w, p->renderers[i]);
            jw_raw(&w, i + 1 < p->renderer_count ? ", " : " ");
        }
        jw_raw(&w, "],\n");

        jw_key(&w, 2, "opengles2_available");
        jw_bool(&w, p->opengles2_available); jw_raw(&w, ",\n");

        jw_key(&w, 2, "displays"); jw_raw(&w, "[");
        if (p->display_count > 0) {
            jw_raw(&w, "\n");
            for (int i = 0; i < p->display_count; i++) {
                const realmrun_probe_display *d = &p->displays[i];
                jw_indent(&w, 3); jw_raw(&w, "{ ");
                jw_str(&w, "index");    jw_raw(&w, ": "); jw_int(&w, d->index);  jw_raw(&w, ", ");
                jw_str(&w, "width");    jw_raw(&w, ": "); jw_int(&w, d->w);      jw_raw(&w, ", ");
                jw_str(&w, "height");   jw_raw(&w, ": "); jw_int(&w, d->h);      jw_raw(&w, ", ");
                jw_str(&w, "rotation"); jw_raw(&w, ": "); jw_int(&w, d->rotation);
                jw_raw(&w, " }");
                jw_raw(&w, i + 1 < p->display_count ? ",\n" : "\n");
            }
            jw_indent(&w, 2);
        }
        jw_raw(&w, "],\n");

        jw_key(&w, 2, "controllers");   jw_int(&w, p->controllers);   jw_raw(&w, ",\n");
        jw_key(&w, 2, "touch_devices"); jw_int(&w, p->touch_devices); jw_raw(&w, "\n");
    }
    jw_indent(&w, 1); jw_raw(&w, "}\n");

    jw_raw(&w, "}\n");

    if (w.overflow) return REALMRUN_E_OVERRUN;
    w.buf[w.len] = '\0';
    if (out_len) *out_len = w.len;
    return REALMRUN_OK;
}

realmrun_err realmrun_probe_write_json_file(const realmrun_probe *p, const char *path)
{
    char buf[REALMRUN_PROBE_JSON_CAP];
    size_t n = 0;
    realmrun_err e = realmrun_probe_write_json(p, buf, sizeof(buf), &n);
    if (e != REALMRUN_OK) return e;

    if (path && strcmp(path, "-") == 0) {
        /* A short fwrite, a failed flush, or any stream error all mean the JSON
         * did not fully reach the sink (e.g. a full filesystem): report I/O. */
        if (fwrite(buf, 1, n, stdout) != n) return REALMRUN_E_IO;
        if (fflush(stdout) != 0 || ferror(stdout)) return REALMRUN_E_IO;
        return REALMRUN_OK;
    }
    FILE *f = fopen(path, "wb");
    if (!f) return REALMRUN_E_IO;
    size_t wrote = fwrite(buf, 1, n, f);
    int cerr = fclose(f);
    if (wrote != n || cerr != 0) return REALMRUN_E_IO;
    return REALMRUN_OK;
}
