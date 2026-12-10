/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/probe.h"

/* --- tiny self-contained JSON validator (no library) ---------------------
 * Enough to assert the probe writer emits syntactically valid JSON: objects,
 * arrays, strings (with the escapes we emit, incl \uXXXX), integers,
 * true/false/null and whitespace. Returns the pointer past the parsed value,
 * or NULL on a syntax error. */

static const char *json_ws(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    return s;
}

static int is_hex_digit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static const char *json_value(const char *s);

static const char *json_string(const char *s)
{
    if (*s != '"') return NULL;
    s++;
    for (;;) {
        char c = *s;
        if (c == '\0') return NULL;            /* unterminated */
        if (c == '"') return s + 1;
        if (c == '\\') {
            s++;
            switch (*s) {
            case '"': case '\\': case '/': case 'b': case 'f':
            case 'n': case 'r': case 't':
                s++;
                break;
            case 'u':
                for (int i = 1; i <= 4; i++)
                    if (!is_hex_digit(s[i])) return NULL;
                s += 5;
                break;
            default:
                return NULL;                   /* invalid escape */
            }
        } else if ((unsigned char)c < 0x20) {
            return NULL;                        /* raw control char must be escaped */
        } else {
            s++;
        }
    }
}

static const char *json_number(const char *s)
{
    const char *start = s;
    if (*s == '-') s++;
    if (*s < '0' || *s > '9') return NULL;
    while (*s >= '0' && *s <= '9') s++;
    /* our writer never emits fractions/exponents, but accept them anyway */
    if (*s == '.') { s++; if (*s < '0' || *s > '9') return NULL; while (*s >= '0' && *s <= '9') s++; }
    return s == start ? NULL : s;
}

static const char *json_object(const char *s)
{
    s = json_ws(s + 1);
    if (*s == '}') return s + 1;
    for (;;) {
        s = json_ws(s);
        s = json_string(s);
        if (!s) return NULL;
        s = json_ws(s);
        if (*s != ':') return NULL;
        s = json_value(s + 1);
        if (!s) return NULL;
        s = json_ws(s);
        if (*s == ',') { s++; continue; }
        if (*s == '}') return s + 1;
        return NULL;
    }
}

static const char *json_array(const char *s)
{
    s = json_ws(s + 1);
    if (*s == ']') return s + 1;
    for (;;) {
        s = json_value(s);
        if (!s) return NULL;
        s = json_ws(s);
        if (*s == ',') { s++; continue; }
        if (*s == ']') return s + 1;
        return NULL;
    }
}

static const char *json_value(const char *s)
{
    s = json_ws(s);
    switch (*s) {
    case '{': return json_object(s);
    case '[': return json_array(s);
    case '"': return json_string(s);
    case 't': return strncmp(s, "true", 4) == 0 ? s + 4 : NULL;
    case 'f': return strncmp(s, "false", 5) == 0 ? s + 5 : NULL;
    case 'n': return strncmp(s, "null", 4) == 0 ? s + 4 : NULL;
    default:  return json_number(s);
    }
}

static int json_valid(const char *s)
{
    const char *e = json_value(s);
    if (!e) return 0;
    e = json_ws(e);
    return *e == '\0';
}

/* --- fake-tree fixture helpers ------------------------------------------- */

static void make_dirs(const char *root, const char *rel)
{
    /* create each component of <root>/<rel> (rel is '/'-separated, no file) */
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", root, rel);
    if (n < 0 || (size_t)n >= sizeof(path)) { fprintf(stderr, "path too long\n"); exit(2); }
    for (char *p = path + strlen(root) + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(path, 0755); *p = '/'; }
    }
    mkdir(path, 0755);
}

static void write_rel(const char *root, const char *rel, const char *content)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    /* ensure the parent dir chain exists */
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", rel);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = '\0'; make_dirs(root, dir); }
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "fixture write failed: %s\n", path); exit(2); }
    fwrite(content, 1, strlen(content), f);
    fclose(f);
}

static const char *INPUT_DEVICES =
    "I: Bus=0011 Vendor=0001 Product=0001 Version=ab54\n"
    "N: Name=\"AT Translated Set 2 keyboard\"\n"
    "P: Phys=isa0060/serio0/input0\n"
    "H: Handlers=sysrq kbd event0 leds\n"
    "B: PROP=0\n"
    "B: EV=120013\n"
    "\n"
    "I: Bus=0003 Vendor=046d Product=c52b Version=0111\n"
    "N: Name=\"Logitech USB Receiver Mouse\"\n"
    "H: Handlers=mouse0 event1\n"
    "B: PROP=0\n"
    "B: EV=17\n"
    "\n"
    "I: Bus=0018 Vendor=0000 Product=0000 Version=0000\n"
    "N: Name=\"Generic Touchscreen\"\n"
    "H: Handlers=event2\n"
    "B: PROP=2\n"
    "B: EV=b\n"
    "\n"
    "I: Bus=0003 Vendor=045e Product=028e Version=0110\n"
    "N: Name=\"Microsoft X-Box 360 pad\"\n"
    "H: Handlers=event3 js0\n"
    "B: PROP=0\n"
    "B: EV=20000b\n";

int main(void)
{
    /* ===== 1. JSON escaping + validity ===== */
    {
        realmrun_probe p;
        realmrun_probe_init(&p);
        /* every escape path: quote, backslash, newline, tab, low control char */
        snprintf(p.cpu_model, sizeof(p.cpu_model),
                 "quote\" back\\slash\tnew\nline\x01""end");
        snprintf(p.arch, sizeof(p.arch), "x86_64");
        p.cpu_cores = 8;
        p.ram_total_kib = 16331156;
        p.low_ram = 0;
        p.gpu_count = 1;
        snprintf(p.gpus[0].vendor_id, sizeof(p.gpus[0].vendor_id), "0x1002");
        snprintf(p.gpus[0].name, sizeof(p.gpus[0].name), "AMD");
        p.input_counts[REALMRUN_INPUT_KEYBOARD] = 1;
        p.sdl_present = 1;
        p.renderer_count = 2;
        snprintf(p.renderers[0], sizeof(p.renderers[0]), "opengles2");
        snprintf(p.renderers[1], sizeof(p.renderers[1]), "software");
        p.opengles2_available = 1;
        p.display_count = 1;
        p.displays[0].index = 0;
        p.displays[0].w = 1920;
        p.displays[0].h = 1080;
        p.displays[0].rotation = 0;
        p.controllers = 1;
        p.touch_devices = 1;

        char buf[REALMRUN_PROBE_JSON_CAP];
        size_t n = 0;
        CHECK(realmrun_probe_write_json(&p, buf, sizeof(buf), &n) == REALMRUN_OK);
        CHECK(n == strlen(buf));
        CHECK(json_valid(buf));
        /* the escapes actually appear */
        CHECK(strstr(buf, "quote\\\"") != NULL);
        CHECK(strstr(buf, "back\\\\slash") != NULL);
        CHECK(strstr(buf, "new\\nline") != NULL);
        CHECK(strstr(buf, "\\t") != NULL);
        CHECK(strstr(buf, "\\u0001") != NULL);
        /* no raw control byte leaked into the document */
        CHECK(strchr(buf, '\x01') == NULL);
        CHECK(strstr(buf, "\"opengles2\"") != NULL);
        CHECK(strstr(buf, "\"low_ram\": false") != NULL);
    }

    /* ===== 2. x86_64 fake /proc + /sys tree ===== */
    {
        char tmpl[] = "/tmp/realmrun-probe-x86-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (root) {
            write_rel(root, "proc/cpuinfo",
                      "processor\t: 0\n"
                      "vendor_id\t: GenuineIntel\n"
                      "model name\t: Intel(R) Core(TM) i7-8700\n"
                      "flags\t\t: fpu vme de pse tsc msr pae lm constant_tsc\n"
                      "processor\t: 1\n"
                      "processor\t: 2\n"
                      "processor\t: 3\n"
                      "processor\t: 4\n"
                      "processor\t: 5\n"
                      "processor\t: 6\n"
                      "processor\t: 7\n");
            write_rel(root, "proc/meminfo",
                      "MemTotal:       16331156 kB\n"
                      "MemFree:         1234567 kB\n");
            write_rel(root, "sys/class/drm/card0/device/vendor", "0x1002\n");
            /* a connector dir must be ignored, not treated as a card */
            write_rel(root, "sys/class/drm/card0-HDMI-A-1/status", "connected\n");
            write_rel(root, "proc/bus/input/devices", INPUT_DEVICES);

            realmrun_probe p;
            realmrun_probe_init(&p);
            CHECK(realmrun_probe_read_linux(&p, root) == REALMRUN_OK);

            CHECK(strcmp(p.arch, "x86_64") == 0);
            CHECK(p.cpu_cores == 8);
            CHECK(strstr(p.cpu_model, "i7-8700") != NULL);
            CHECK(p.ram_total_kib == 16331156u);
            CHECK(p.low_ram == 0);
            CHECK(p.gpu_count == 1);
            if (p.gpu_count == 1) {
                CHECK(strcmp(p.gpus[0].vendor_id, "0x1002") == 0);
                CHECK(strcmp(p.gpus[0].name, "AMD") == 0);
            }
            CHECK(p.input_counts[REALMRUN_INPUT_KEYBOARD] == 1);
            CHECK(p.input_counts[REALMRUN_INPUT_MOUSE] == 1);
            CHECK(p.input_counts[REALMRUN_INPUT_TOUCH] == 1);
            CHECK(p.input_counts[REALMRUN_INPUT_JOYSTICK] == 1);
            CHECK(p.input_counts[REALMRUN_INPUT_PEN] == 0);

            char buf[REALMRUN_PROBE_JSON_CAP];
            CHECK(realmrun_probe_write_json(&p, buf, sizeof(buf), NULL) == REALMRUN_OK);
            CHECK(json_valid(buf));
            CHECK(strstr(buf, "\"present\": false") != NULL); /* no SDL facts here */
        }
    }

    /* ===== 3. aarch64 4-core 2 GB A35-like fake tree ===== */
    {
        char tmpl[] = "/tmp/realmrun-probe-arm-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (root) {
            write_rel(root, "proc/cpuinfo",
                      "processor\t: 0\n"
                      "BogoMIPS\t: 48.00\n"
                      "Features\t: fp asimd evtstrm aes\n"
                      "CPU implementer\t: 0x41\n"
                      "CPU architecture: 8\n"
                      "CPU variant\t: 0x0\n"
                      "CPU part\t: 0xd04\n"   /* Cortex-A35 */
                      "processor\t: 1\n"
                      "CPU part\t: 0xd04\n"
                      "processor\t: 2\n"
                      "CPU part\t: 0xd04\n"
                      "processor\t: 3\n"
                      "CPU part\t: 0xd04\n"
                      "Hardware\t: Amlogic\n");
            write_rel(root, "proc/meminfo", "MemTotal:        2030000 kB\n");
            /* no /sys/class/drm vendor (Mali is a platform device): gpu_count 0 */
            write_rel(root, "proc/bus/input/devices", INPUT_DEVICES);

            realmrun_probe p;
            realmrun_probe_init(&p);
            CHECK(realmrun_probe_read_linux(&p, root) == REALMRUN_OK);

            CHECK(strcmp(p.arch, "aarch64") == 0);
            CHECK(p.cpu_cores == 4);
            CHECK(strstr(p.cpu_model, "Amlogic") != NULL);
            CHECK(p.ram_total_kib == 2030000u);
            CHECK(p.low_ram == 0);        /* 2 GB is above the 1 GiB D-019 threshold */
            CHECK(p.gpu_count == 0);

            char buf[REALMRUN_PROBE_JSON_CAP];
            CHECK(realmrun_probe_write_json(&p, buf, sizeof(buf), NULL) == REALMRUN_OK);
            CHECK(json_valid(buf));
            CHECK(strstr(buf, "\"gpus\": []") != NULL);
        }
    }

    /* ===== 4. low-RAM flag (D-019: <= 1 GiB) incl. the exact boundary ===== */
    {
        struct { const char *memtotal; int expect_low; } cases[] = {
            { "MemTotal:        1010000 kB\n", 1 },   /* ~1 GB board */
            { "MemTotal:        1048576 kB\n", 1 },   /* exactly 1 GiB */
            { "MemTotal:        1048577 kB\n", 0 },   /* one KiB over */
            { "MemTotal:        2030000 kB\n", 0 },
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            char tmpl[] = "/tmp/realmrun-probe-ram-XXXXXX";
            char *root = mkdtemp(tmpl);
            CHECK(root != NULL);
            if (root) {
                write_rel(root, "proc/meminfo", cases[i].memtotal);
                realmrun_probe p;
                realmrun_probe_init(&p);
                CHECK(realmrun_probe_read_linux(&p, root) == REALMRUN_OK);
                CHECK(p.low_ram == cases[i].expect_low);
            }
        }
    }

    /* ===== 5. missing files are tolerated ===== */
    {
        char tmpl[] = "/tmp/realmrun-probe-empty-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (root) {
            realmrun_probe p;
            realmrun_probe_init(&p);
            /* nothing under the root: every reader must no-op and still succeed */
            CHECK(realmrun_probe_read_linux(&p, root) == REALMRUN_OK);
            CHECK(strcmp(p.arch, "unknown") == 0);
            CHECK(p.cpu_cores == 0);
            CHECK(p.ram_total_kib == 0);
            CHECK(p.low_ram == 0);
            CHECK(p.gpu_count == 0);
            CHECK(p.input_counts[REALMRUN_INPUT_KEYBOARD] == 0);

            char buf[REALMRUN_PROBE_JSON_CAP];
            CHECK(realmrun_probe_write_json(&p, buf, sizeof(buf), NULL) == REALMRUN_OK);
            CHECK(json_valid(buf));
        }
        /* a non-existent root entirely is also fine */
        realmrun_probe p2;
        realmrun_probe_init(&p2);
        CHECK(realmrun_probe_read_linux(&p2, "/tmp/realmrun-probe-does-not-exist-xyz") == REALMRUN_OK);
        CHECK(strcmp(p2.arch, "unknown") == 0);
    }

    /* ===== 6. host arch fallback is non-empty and sane ===== */
    {
        const char *a = realmrun_probe_host_arch();
        CHECK(a != NULL && a[0] != '\0');
    }

    /* ===== 7. gamecontrollerdb locate hook (never vendored) ===== */
    {
        char tmpl[] = "/tmp/realmrun-probe-gcdb-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (root) {
            char out[REALMRUN_PROBE_PATH_MAX];
            /* nothing present yet */
            CHECK(realmrun_probe_locate_gamecontrollerdb(root, out, sizeof(out))
                      == REALMRUN_E_NOT_FOUND);
            /* drop a copy in a known system location under the fake root */
            write_rel(root, "usr/share/realmrun/gamecontrollerdb.txt", "00000000,Fake,\n");
            CHECK(realmrun_probe_locate_gamecontrollerdb(root, out, sizeof(out))
                      == REALMRUN_OK);
            CHECK(strstr(out, "/usr/share/realmrun/gamecontrollerdb.txt") != NULL);
        }
    }

    /* ===== 8. write_json reports overrun on a too-small buffer ===== */
    {
        realmrun_probe p;
        realmrun_probe_init(&p);
        char tiny[16];
        CHECK(realmrun_probe_write_json(&p, tiny, sizeof(tiny), NULL) == REALMRUN_E_OVERRUN);
    }

    /* ===== 9. write_json_file: success to a real file, I/O error on a full fs ===== */
    {
        realmrun_probe p;
        realmrun_probe_init(&p);

        char tmpl[] = "/tmp/realmrun-probe-out-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (root) {
            char path[1024];
            snprintf(path, sizeof(path), "%s/probe.json", root);
            CHECK(realmrun_probe_write_json_file(&p, path) == REALMRUN_OK);
            /* what landed on disk is valid JSON */
            FILE *f = fopen(path, "rb");
            CHECK(f != NULL);
            if (f) {
                char buf[REALMRUN_PROBE_JSON_CAP];
                size_t rn = fread(buf, 1, sizeof(buf) - 1, f);
                buf[rn] = '\0';
                fclose(f);
                CHECK(json_valid(buf));
            }
        }

        /* A full filesystem must surface as REALMRUN_E_IO, not silent success.
         * /dev/full accepts open()/fwrite() but fails flush/close with ENOSPC;
         * skip where the node is absent (non-Linux, restricted sandboxes). */
        if (access("/dev/full", W_OK) == 0) {
            CHECK(realmrun_probe_write_json_file(&p, "/dev/full") == REALMRUN_E_IO);
        }
    }

    TEST_EXIT();
}
