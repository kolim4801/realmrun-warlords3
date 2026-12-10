/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "preset_apply.h"

#include <stdio.h>   /* snprintf */

/* Preset -> front-end config mapping (T-M7-02b). Pure C11, no SDL, no heap:
 * everything works over the caller's fixed-size structs. See preset_apply.h. */

realmrun_fit_mode realmrun_preset_scaling_fit(realmrun_preset_scaling s)
{
    switch (s) {
    case REALMRUN_PRESET_SCALE_INTEGER: return REALMRUN_FIT_INTEGER;
    case REALMRUN_PRESET_SCALE_NEAREST: return REALMRUN_FIT_NEAREST;
    }
    return REALMRUN_FIT_NEAREST; /* out of range -> the D-010 default */
}

void realmrun_frontend_config_init(realmrun_frontend_config *out)
{
    if (!out) return;
    /* Mirrors realmrun_preset_init's launch defaults, mapped to the front end. */
    out->logical_w = 640;                  /* D-008 original resolution */
    out->logical_h = 480;
    out->fit = REALMRUN_FIT_NEAREST;       /* D-010 default */
    out->pause_when_hidden = 1;            /* D-016 nothing while hidden */
    realmrun_codepatch_defaults(&out->codepatch);
    out->music = 1;
    for (int i = 0; i < REALMRUN_INPUT_CLASS_COUNT; i++)
        out->input.selected[i] = 0;        /* empty selection (D-015) */
    out->data[0] = '\0';
    out->overlay[0] = '\0';
    out->rules[0] = '\0';
    out->campaigns[0] = '\0';
    snprintf(out->controller, sizeof out->controller, "%s", "claw-default"); /* D-014 */
}

void realmrun_preset_apply(const realmrun_preset *p, realmrun_frontend_config *out)
{
    if (!out) return;
    realmrun_frontend_config_init(out);
    if (!p) return; /* NULL preset -> keep the launch defaults */

    if (p->res_w > 0 && p->res_w <= REALMRUN_FRONTEND_MAX_DIM &&
        p->res_h > 0 && p->res_h <= REALMRUN_FRONTEND_MAX_DIM) {
        out->logical_w = p->res_w;
        out->logical_h = p->res_h;
    } /* else keep the 640x480 default (out of range) */
    out->fit = realmrun_preset_scaling_fit(p->scaling);
    out->pause_when_hidden = p->pause_when_hidden ? 1 : 0;
    realmrun_preset_codepatch(p, &out->codepatch);
    out->music = p->music ? 1 : 0;
    out->input = p->input;

    /* Carried verbatim (bounded, already NUL-terminated by the parser; copied
     * through snprintf so the mapping is robust even for a hand-built preset). */
    snprintf(out->data, sizeof out->data, "%s", p->data);
    snprintf(out->overlay, sizeof out->overlay, "%s", p->overlay);
    snprintf(out->rules, sizeof out->rules, "%s", p->rules);
    snprintf(out->campaigns, sizeof out->campaigns, "%s", p->campaigns);
    snprintf(out->controller, sizeof out->controller, "%s", p->controller);
}
