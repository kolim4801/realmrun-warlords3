/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PROBE_H
#define REALMRUN_PROBE_H

#include <stddef.h>
#include <stdint.h>
#include "error.h"

/* Hardware probe model for the installer (INSTALLER.md step 1, D-015, T-M2-06).
 *
 * Pure C11, no SDL and no library dependency: this module gathers the host
 * facts the installer needs to pre-select input backends and size the engine
 * (D-019 low-RAM mode) and serialises them as JSON through our own minimal
 * writer (no JSON library). It is driven by `realmrun --probe` / the
 * `realmrun-probe` CLI.
 *
 * Two fact sources, kept apart so the core stays SDL-free:
 *   - Linux facts (this file): CPU arch/cores/model, RAM, GPU vendor ids and
 *     input device-class counts, read from /proc and /sys. Every reader takes a
 *     root-path parameter ("" or NULL = the real "/") so tests point it at a
 *     synthetic fake tree instead of the live machine. Missing files are
 *     tolerated: the field keeps its "unknown" default and the read still
 *     succeeds.
 *   - SDL facts (src/platform/probe_sdl.*, optional build): renderer drivers
 *     (incl. opengles2 availability), displays + rotation, and the authoritative
 *     controller / touch-device counts. Filled into the same struct by
 *     realmrun_probe_fill_sdl(); absent in no-SDL builds (sdl_present == 0). */

#define REALMRUN_PROBE_ARCH_MAX       16   /* "x86_64", "aarch64", "unknown" */
#define REALMRUN_PROBE_MODEL_MAX     128   /* CPU model string */
#define REALMRUN_PROBE_NAME_MAX       64   /* GPU / renderer name */
#define REALMRUN_PROBE_VENDOR_MAX      8   /* "0x10de" + NUL */
#define REALMRUN_PROBE_GPUS_MAX        8
#define REALMRUN_PROBE_RENDERERS_MAX  16
#define REALMRUN_PROBE_DISPLAYS_MAX    8
#define REALMRUN_PROBE_PATH_MAX      512

/* Input device classes counted from Linux (/proc/bus/input/devices). The
 * installer's step 1 refines these with udev ID_INPUT_* and SDL; here they are
 * a best-effort pre-selection hint, not a precise taxonomy (see HANDOFF-LOG). */
typedef enum {
    REALMRUN_INPUT_KEYBOARD = 0,
    REALMRUN_INPUT_MOUSE,
    REALMRUN_INPUT_TOUCH,
    REALMRUN_INPUT_PEN,
    REALMRUN_INPUT_JOYSTICK,   /* raw joystick / gamepad device node (js*) */
    REALMRUN_INPUT_CLASS_COUNT
} realmrun_input_class;

/* D-019 low-RAM video off-switch triggers at or below 1 GiB. */
#define REALMRUN_PROBE_LOW_RAM_KIB  (1024u * 1024u)   /* 1 GiB in KiB */

typedef struct {
    char vendor_id[REALMRUN_PROBE_VENDOR_MAX];  /* "0x1002", or "" if unknown */
    char name[REALMRUN_PROBE_NAME_MAX];         /* mapped vendor name or "unknown" */
} realmrun_probe_gpu;

typedef struct {
    int index;
    int w, h;        /* pixels; 0 if unknown */
    int rotation;    /* 0/90/180/270 degrees, or -1 if unknown */
} realmrun_probe_display;

typedef struct {
    /* --- CPU (Linux: /proc/cpuinfo) --- */
    char arch[REALMRUN_PROBE_ARCH_MAX];
    char cpu_model[REALMRUN_PROBE_MODEL_MAX];
    int  cpu_cores;                 /* logical processors; 0 if unknown */

    /* --- RAM (Linux: /proc/meminfo MemTotal) --- */
    uint64_t ram_total_kib;         /* 0 if unknown */
    int      low_ram;               /* 1 if ram known and <= 1 GiB (D-019) */

    /* --- GPU (Linux: /sys/class/drm/cardN/device/vendor) --- */
    realmrun_probe_gpu gpus[REALMRUN_PROBE_GPUS_MAX];
    int gpu_count;

    /* --- input device classes (Linux: /proc/bus/input/devices) --- */
    int input_counts[REALMRUN_INPUT_CLASS_COUNT];

    /* --- SDL-derived (src/platform/probe_sdl.c); zeroed when sdl_present==0 --- */
    int  sdl_present;
    char renderers[REALMRUN_PROBE_RENDERERS_MAX][REALMRUN_PROBE_NAME_MAX];
    int  renderer_count;
    int  opengles2_available;       /* an "opengles2" render driver is present */
    realmrun_probe_display displays[REALMRUN_PROBE_DISPLAYS_MAX];
    int  display_count;
    int  controllers;               /* SDL game controllers detected */
    int  touch_devices;             /* SDL touch devices detected */
} realmrun_probe;

/* Reset `p` to all-unknown defaults (arch "unknown", cores 0, ram 0,
 * displays rotation -1, every count 0, sdl_present 0). */
void realmrun_probe_init(realmrun_probe *p);

/* Fill the Linux facts of `p` from a filesystem rooted at `root` (NULL or "" =
 * the real "/"). Reads <root>/proc/cpuinfo, <root>/proc/meminfo,
 * <root>/sys/class/drm and <root>/proc/bus/input/devices. Any file that is
 * absent or unreadable is skipped, leaving its fields at their init defaults;
 * the call still returns REALMRUN_OK. Returns REALMRUN_E_INVALID only on a NULL
 * `p`. Call realmrun_probe_init() first. */
realmrun_err realmrun_probe_read_linux(realmrun_probe *p, const char *root);

/* The human-readable name for an input class (lowercase, stable JSON key). */
const char *realmrun_probe_input_class_name(realmrun_input_class c);

/* Compile-time arch of this binary ("x86_64"/"aarch64"/"x86"/"arm"/"unknown").
 * realmrun_probe_read_linux() never guesses the arch, so the CLI uses this as a
 * last-resort fallback when /proc/cpuinfo is absent or unclassifiable. */
const char *realmrun_probe_host_arch(void);

/* Locate a gamecontrollerdb.txt WITHOUT vendoring one (its licensing is an open
 * question, LEGAL §6 / HANDOFF-LOG): probe a fixed list of candidate system
 * paths under `root` (NULL/"" = "/") and copy the first that exists into `out`.
 * The SDL layer additionally honours $SDL_GAMECONTROLLERCONFIG_FILE at runtime.
 * Returns REALMRUN_OK and writes `out` on success, REALMRUN_E_NOT_FOUND if no
 * candidate exists, REALMRUN_E_OVERRUN if `cap` is too small for a candidate. */
realmrun_err realmrun_probe_locate_gamecontrollerdb(const char *root,
                                                    char *out, size_t cap);

/* Serialise `p` as JSON into `buf` (NUL-terminated). *out_len (may be NULL)
 * gets the length without the NUL. All strings are escaped by our own writer
 * (no JSON library). Returns REALMRUN_E_OVERRUN if `cap` is too small. */
realmrun_err realmrun_probe_write_json(const realmrun_probe *p, char *buf, size_t cap,
                                       size_t *out_len);

/* Write the JSON of `p` to `path` ("-" = stdout). REALMRUN_E_IO on write
 * failure, REALMRUN_E_OVERRUN if the document exceeds the internal buffer. */
realmrun_err realmrun_probe_write_json_file(const realmrun_probe *p, const char *path);

/* Largest JSON document this module emits (all arrays full). */
#define REALMRUN_PROBE_JSON_CAP 8192

#endif
