/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PRESET_H
#define REALMRUN_PRESET_H

#include <stddef.h>
#include "error.h"
#include "input_backends.h"   /* realmrun_input_set + class validation (D-015) */
#include "codepatch.h"        /* realmrun_codepatch mapping helper (master switch) */

/* realmrun launch preset reader (T-M7-02, D-015/D-016), pure C11, no SDL, no heap.
 *
 * The installer (T-M7-01) writes a preset file describing one launch: which data
 * directory + overlay to mount, the ruleset, campaigns, the W3CP fix master
 * switch, the render resolution + scaling, pause-when-hidden, music, the chosen
 * input peripherals and the controller layout. The engine (SDL front-end, a
 * follow-up) loads it at startup. This module is our OWN minimal config format
 * (a strict TOML subset) -- it is NOT an original game file and carries no
 * original data: the shipped `presets/frontier-claw.toml` uses placeholder paths
 * relative to the user's own data dir.
 *
 * Format (strict minimal TOML subset, one logical line each):
 *   - `# ...` comments and blank lines are ignored;
 *   - `[table]` headers are tolerated and ignored (the preset is a flat key
 *     space -- tables are optional sugar);
 *   - `key = value` where value is one of
 *       string   "quoted"            (no escapes; must be on one line)
 *       bool     true|false|on|off   (case-insensitive)
 *       int      [-]digits
 *       list     [ item, item, ... ] (one line; each item a quoted string or a
 *                                     bare int; e.g. [640, 480] / ["touch"])
 * Malformed lines, values that overflow their bound, and duplicate keys are
 * errors carrying the 1-based line number. Keys the reader does not know are
 * collected as warnings (non-fatal) -- a preset written by a newer installer
 * still loads. Validation: resolution = exactly two positive ints; scaling in
 * {nearest, integer}; input tokens a subset of the D-015 classes (reusing
 * input_backends.h). There is deliberately NO fps key (D-016 event-driven
 * redraw); an `fps`/`fps_cap` key is treated as unknown (warned), not honoured. */

#define REALMRUN_PRESET_PATH_MAX   256   /* data= / overlay= path, incl. NUL */
#define REALMRUN_PRESET_NAME_MAX   64    /* rules=/campaigns=/key name, incl. NUL */
#define REALMRUN_PRESET_CTRL_MAX   32    /* controller layout id, incl. NUL (matches REALMRUN_CTRL_ID_MAX) */
#define REALMRUN_PRESET_WARN_MAX   16    /* unknown-key names captured (count may exceed this) */
#define REALMRUN_PRESET_ERRMSG_MAX 128   /* human-readable parse-error message */

typedef enum {
    REALMRUN_PRESET_SCALE_NEAREST = 0,   /* default (D-010) */
    REALMRUN_PRESET_SCALE_INTEGER,
} realmrun_preset_scaling;

/* A fully validated preset. Fixed size, all strings bounded and NUL-terminated.
 * Defaults (realmrun_preset_init) are the documented launch defaults so an
 * effective-config dump is sensible even for a partial file. */
typedef struct {
    char data[REALMRUN_PRESET_PATH_MAX];       /* data=    read-only base install (placeholder path) */
    char overlay[REALMRUN_PRESET_PATH_MAX];    /* overlay= always-mounted overlay (placeholder path) */
    char rules[REALMRUN_PRESET_NAME_MAX];      /* rules=   ruleset file name, e.g. Frontier.rul */
    char campaigns[REALMRUN_PRESET_NAME_MAX];  /* campaigns= e.g. all */
    int  codepatch_fixes;                      /* codepatch_fixes= W3CP master switch (bool) */
    int  codepatch_group[REALMRUN_CODEPATCH_GROUP_COUNT]; /* codepatch.<group>= per-group switch (bool) */
    int  res_w;                                /* resolution[0] */
    int  res_h;                                /* resolution[1] */
    realmrun_preset_scaling scaling;           /* scaling= nearest|integer */
    int  pause_when_hidden;                    /* pause_when_hidden= (bool) */
    int  music;                                /* music= (bool) */
    realmrun_input_set input;                  /* input= validated D-015 selection */
    char controller[REALMRUN_PRESET_CTRL_MAX]; /* controller= layout id, e.g. claw-default */

    /* Unknown-key report (non-fatal). `warn_count` is the true total seen;
     * `warn_stored` (<= REALMRUN_PRESET_WARN_MAX) names are captured, truncated
     * to REALMRUN_PRESET_NAME_MAX. */
    int  warn_count;
    int  warn_stored;
    char warn[REALMRUN_PRESET_WARN_MAX][REALMRUN_PRESET_NAME_MAX];
} realmrun_preset;

/* Line-numbered parse error (mirrors realmrun_input_error / rul out_error_line).
 * `line` is the 1-based line of the offending text, 0 if none; `message` is a
 * human-readable reason, "" on success. */
typedef struct {
    int  line;
    char message[REALMRUN_PRESET_ERRMSG_MAX];
} realmrun_preset_error;

/* Set `p` to the documented launch defaults (nearest scaling, 640x480, master
 * on, pause+music on, empty input/paths, controller "claw-default"). No-op if
 * `p` is NULL. */
void realmrun_preset_init(realmrun_preset *p);

/* Parse + validate `text` (`len` bytes) into `out`, which is reset to defaults
 * first. Returns REALMRUN_OK on success, REALMRUN_E_INVALID on the first
 * malformed/overlong/duplicate line or failed validation (with `err` filled if
 * non-NULL). Unknown keys are not errors -- they land in out->warn[]. `text` or
 * `out` NULL -> REALMRUN_E_INVALID. `err` may be NULL. No heap, no SDL. */
realmrun_err realmrun_preset_parse(const char *text, size_t len,
                                   realmrun_preset *out, realmrun_preset_error *err);

/* Canonical token for a scaling mode ("nearest"/"integer"), or NULL if out of
 * range. */
const char *realmrun_preset_scaling_name(realmrun_preset_scaling s);

/* Map the preset's `codepatch_fixes` and per-group `codepatch.<group>` switches
 * onto the codepatch config API (12a / 12-wire3a). No-op if either argument is
 * NULL. */
void realmrun_preset_codepatch(const realmrun_preset *p, realmrun_codepatch *out);

#endif
