/* SPDX-License-Identifier: GPL-3.0-or-later */
/* realmrun-probe [OUT] - gather the host hardware facts the installer needs
 * (INSTALLER.md step 1, T-M2-06) and write them as probe.json. OUT is the
 * output path; "-" or omitted means stdout.
 *
 * This is the SDL-free fallback: the core probe reads CPU/RAM/GPU and input
 * device classes from /proc and /sys, so it builds and runs without SDL2 (e.g.
 * the ARM64 CI image, or a headless box). The full `realmrun --probe` in the
 * SDL frontend additionally fills renderer drivers, displays+rotation and the
 * authoritative controller/touch counts (src/platform/probe_sdl.c); here those
 * stay at their "no SDL" defaults (sdl_present=false). */
#include <stdio.h>
#include <string.h>

#include "../src/core/error.h"
#include "../src/core/probe.h"

int main(int argc, char **argv)
{
    const char *out = "-";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: realmrun-probe [OUT]\n");
            printf("  Probe host hardware -> probe.json (OUT, or stdout if '-'/omitted).\n");
            printf("  SDL-free: CPU/RAM/GPU + input classes only; run 'realmrun --probe'\n");
            printf("  for the SDL facts (renderers, displays, controllers, touch).\n");
            return 0;
        }
        out = argv[i];
    }

    realmrun_probe p;
    realmrun_probe_init(&p);
    realmrun_probe_read_linux(&p, NULL);
    /* Arch is only guessed from /proc/cpuinfo; if that was absent, fall back to
     * this binary's compile-time arch rather than leave it "unknown". */
    if (strcmp(p.arch, "unknown") == 0)
        snprintf(p.arch, sizeof(p.arch), "%s", realmrun_probe_host_arch());

    realmrun_err e = realmrun_probe_write_json_file(&p, out);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-probe: write failed: %s\n", realmrun_strerror(e));
        return 1;
    }
    return 0;
}
