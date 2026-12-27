/* SPDX-License-Identifier: GPL-3.0-or-later */
/* realmrun - skeleton entry point. No game code or data lives here. */
#include <SDL.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "core/editor.h"
#include "core/error.h"
#include "core/frontend_session.h"
#include "core/net_mp.h"
#include "core/options.h"
#include "core/pbem.h"
#include "core/probe.h"
#include "core/sav_import.h"
#include "core/scenario.h"
#include "core/seats.h"
#include "core/vfs.h"
#include "platform/probe_sdl.h"
#include "platform/sdl_audio.h"
#include "platform/sdl_mapper.h"
#include "platform/sdl_loop.h"
#include "platform/sdl_preset.h"

#define REALMRUN_VERSION "1.11.1"

static realmrun_slot_control cli_ai_slot_ctrl(int ai_difficulty)
{
    switch (ai_difficulty) {
        case 1:  return REALMRUN_SLOT_AI_KNIGHT;
        case 3:  return REALMRUN_SLOT_AI_WARLORD;
        default: return REALMRUN_SLOT_AI_LORD;
    }
}

static int cli_find_dir_ci(const char *parent, const char *name, char *out, size_t cap)
{
    if (!parent || !*parent || !name || !*name || !out || cap == 0) return 0;
    DIR *d = opendir(parent);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strcasecmp(de->d_name, name) == 0) {
            int n = snprintf(out, cap, "%s/%s", parent, de->d_name);
            closedir(d);
            return (n > 0 && (size_t)n < cap) ? 1 : 0;
        }
    }
    closedir(d);
    return 0;
}

static int cli_scn_dir_complete(const char *dir)
{
    char path[1024];
    return cli_find_dir_ci(dir, "MAP.DAT", path, sizeof(path)) &&
           cli_find_dir_ci(dir, "SIDES.DAT", path, sizeof(path));
}

static int cli_find_sav_scenario(const char *overlay_dir, const char *data_dir, const char *tag,
                                 char *out, size_t cap)
{
    if (!tag || !*tag || !out || cap == 0) return 0;
    char root[512];
    const char *dirs[] = { overlay_dir, data_dir };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        data_dir = dirs[i];
        if (!data_dir || !*data_dir) continue;
        if (cli_find_dir_ci(data_dir, "SCENARIO", root, sizeof(root)) &&
            cli_find_dir_ci(root, tag, out, cap) && cli_scn_dir_complete(out))
            return 1;
        if (cli_find_dir_ci(data_dir, "CAMPAIGN", root, sizeof(root))) {
            DIR *d = opendir(root);
            if (d) {
                struct dirent *de;
                while ((de = readdir(d)) != NULL) {
                    if (de->d_name[0] == '.') continue;
                    char sub[768];
                    int n = snprintf(sub, sizeof(sub), "%s/%s", root, de->d_name);
                    if (n > 0 && (size_t)n < sizeof(sub) &&
                        cli_find_dir_ci(sub, tag, out, cap) && cli_scn_dir_complete(out)) {
                        closedir(d);
                        return 1;
                    }
                }
                closedir(d);
            }
        }
    }
    if (realmrun_editor_user_scenarios_dir(root, sizeof(root)) &&
        cli_find_dir_ci(root, tag, out, cap) && cli_scn_dir_complete(out))
        return 1;
    return 0;
}

/* `realmrun --probe [OUT]` (INSTALLER.md step 1, T-M2-06): gather host hardware
 * facts and write probe.json. OUT is the output path; "-" or omitted = stdout.
 * This path fills both the Linux facts (/proc, /sys) and the SDL facts
 * (renderers, displays+rotation, controllers, touch). */
static int run_probe(int argc, char **argv)
{
    const char *out = "-";
    if (argc > 2) out = argv[2];

    realmrun_probe p;
    realmrun_probe_init(&p);
    realmrun_probe_read_linux(&p, NULL);
    if (strcmp(p.arch, "unknown") == 0)
        snprintf(p.arch, sizeof(p.arch), "%s", realmrun_probe_host_arch());
    realmrun_probe_fill_sdl(&p);

    realmrun_err e = realmrun_probe_write_json_file(&p, out);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun: --probe write failed: %s\n", realmrun_strerror(e));
        return 1;
    }
    return 0;
}

static int cli_resolve_preset_dir(const char *preset_path, const char *val,
                                  char *out, size_t cap)
{
    struct stat st;
    const char *slash = strrchr(preset_path, '/');
#ifdef _WIN32
    const char *backslash = strrchr(preset_path, '\\');
    if (backslash && (!slash || backslash > slash))
        slash = backslash;
    if (val[0] == '\\' ||
        (((val[0] >= 'A' && val[0] <= 'Z') || (val[0] >= 'a' && val[0] <= 'z')) &&
         val[1] == ':'))
        slash = NULL;
#endif
    if (val[0] == '/' || !slash) {
        int n = snprintf(out, cap, "%s", val);
        return n > 0 && (size_t)n < cap && stat(out, &st) == 0 && S_ISDIR(st.st_mode);
    }
    size_t prefix_len = (size_t)(slash - preset_path) + 1;
    if (prefix_len >= cap)
        return 0;
    memcpy(out, preset_path, prefix_len);
    int n = snprintf(out + prefix_len, cap - prefix_len, "%s", val);
    return n > 0 && (size_t)n < cap - prefix_len &&
           stat(out, &st) == 0 && S_ISDIR(st.st_mode);
}

static const char *cli_pick_rules_name(const char *data_dir, const char *overlay_dir,
                                       const char *cli_rules, int ruleset_profile)
{
    if (cli_rules && *cli_rules)
        return cli_rules;
    if ((!data_dir || !*data_dir) && (!overlay_dir || !*overlay_dir))
        return NULL;
    if (ruleset_profile == REALMRUN_RULESET_FRONTIER) {
        realmrun_vfs *vfs = NULL;
        const char *base = (data_dir && *data_dir) ? data_dir : overlay_dir;
        const char *ovl = (data_dir && *data_dir && overlay_dir && *overlay_dir) ? overlay_dir : NULL;
        if (realmrun_vfs_open(&vfs, base, ovl, NULL) == REALMRUN_OK) {
            char path[4096];
            int found = realmrun_vfs_resolve(vfs, "Frontier.rul", path, sizeof(path)) == REALMRUN_OK;
            realmrun_vfs_close(vfs);
            if (found)
                return "Frontier.rul";
        }
    }
    return "Default.rul";
}

static int cli_validate_data_dir_or_alert(const char *data_dir, const char *overlay_dir,
                                          int main_menu)
{
    static const char *const files[] = { "Default.rul", "War3.RES", "terrain/data/plains0.pcx" };
    realmrun_vfs *vfs = NULL;
    int opened = realmrun_vfs_open(&vfs, data_dir, overlay_dir, NULL) == REALMRUN_OK;
    int missing[3];
    char path[4096];
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        missing[i] = !opened || realmrun_vfs_resolve(vfs, files[i], path, sizeof(path)) != REALMRUN_OK;
    realmrun_vfs_close(vfs);
    if (!missing[0] && !missing[1] && !missing[2])
        return 0;

    char msg[4608];
    snprintf(msg, sizeof(msg),
             "Warlords III game data is %s in:\n  %s\n\nMissing: %s%s%s%s%s"
             "\n\nPoint realmrun to your original Warlords III: Darklords Rising installation folder.",
             opened ? "incomplete" : "unavailable", data_dir,
             missing[0] ? files[0] : "", missing[0] && missing[1] ? ", " : "",
             missing[1] ? files[1] : "", (missing[0] || missing[1]) && missing[2] ? ", " : "",
             missing[2] ? files[2] : "");
    fprintf(stderr, "%s\n", msg);
    int fatal = !opened || (main_menu && missing[2]);
    const char *driver = getenv("SDL_VIDEODRIVER");
    if (fatal && (!driver || strcmp(driver, "dummy") != 0) && !getenv("REALMRUN_HEADLESS"))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Warlords III — Missing Game Data", msg, NULL);
    return fatal;
}

int main(int argc, char **argv)
{
    /* Pre-preset defaults: logical_w/h 0 => the 640x480 default (D-008), fit 0 =>
     * nearest (D-010); pause_when_hidden must be set to its D-016 default here
     * since 0 would mean "do not pause". --preset FILE overrides these. */
    realmrun_sdl_loop_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.pause_when_hidden = 1;
    int run_loop = 0;
    const char *preset_path = NULL;
    const char *scenario_dir = NULL; /* --scenario DIR: play a session's map */
    const char *load_path = NULL;    /* --load FILE: restore a session (needs --scenario) */
    const char *save_path = NULL;    /* --save FILE: write the session on quit */
    const char *ai_sides_str = NULL; /* --ai-sides LIST: comma list of 1-based side numbers */
    const char *ai_diff_str = NULL;  /* --ai-difficulty N: 1..3 */
    int setup_flag = 0;              /* --setup: interactive new-game setup screen */
    int no_audio = 0;                /* --no-audio: run silent (T-M2-04 wiring) */
    int no_music = 0;                /* --no-music: SFX only, no CD track (P0-WIRE-SFX) */
    int music_track = 0;             /* --music N: start looping CD track N */
    const char *data_dir = NULL;     /* --data DIR: VFS root for MUSIC + game-data records */
    const char *overlay_dir = NULL;
    const char *rules_name = NULL;   /* --rules FILE: rules file inside --data (audit item 2) */
    const char *movie_path = NULL;   /* --movie FILE: Smacker intro/briefing (T-M2-05) */
    const char *import_sav_path = NULL; /* --import-sav FILE: clean-room .SAV inspector/importer */
    static char join_host_buf[256];
    static char import_scn_dir[1024];
    realmrun_sav_info import_sav_info;
    int have_import_sav = 0;

    if (argc > 1 && strcmp(argv[1], "--probe") == 0)
        return run_probe(argc, argv);

    if (argc > 1 && strcmp(argv[1], "--map-controller") == 0) {
        /* Built-in controller mapper (T-M2-07, D-014): wizard on the first pad. */
        return realmrun_sdl_map_controller();
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            SDL_version v;
            SDL_GetVersion(&v);
            printf("realmrun %s (SDL %u.%u.%u)\n", REALMRUN_VERSION, v.major, v.minor, v.patch);
            return 0;
        } else if (strcmp(argv[i], "--stats") == 0) {
            opts.stats = 1;
            run_loop = 1;
        } else if (strcmp(argv[i], "--loop") == 0) {
            run_loop = 1;
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            opts.fullscreen = 1;
            run_loop = 1;
        } else if (strcmp(argv[i], "--preset") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --preset requires a FILE argument\n");
                return 1;
            }
            preset_path = argv[++i];
            run_loop = 1;
        } else if (strcmp(argv[i], "--scenario") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --scenario requires a DIR argument\n");
                return 1;
            }
            scenario_dir = argv[++i];
            run_loop = 1;
        } else if (strcmp(argv[i], "--load") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --load requires a FILE argument\n");
                return 1;
            }
            load_path = argv[++i];
        } else if (strcmp(argv[i], "--save") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --save requires a FILE argument\n");
                return 1;
            }
            save_path = argv[++i];
        } else if (strcmp(argv[i], "--ai-sides") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --ai-sides requires a LIST argument\n");
                return 1;
            }
            ai_sides_str = argv[++i];
        } else if (strcmp(argv[i], "--ai-difficulty") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --ai-difficulty requires a NUMBER argument\n");
                return 1;
            }
            ai_diff_str = argv[++i];
        } else if (strcmp(argv[i], "--setup") == 0) {
            setup_flag = 1;
        } else if (strcmp(argv[i], "--movie") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --movie requires a FILE argument\n");
                return 1;
            }
            movie_path = argv[++i];
            run_loop = 1;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            no_audio = 1;
        } else if (strcmp(argv[i], "--no-music") == 0) {
            no_music = 1;
        } else if (strcmp(argv[i], "--music") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --music requires a TRACK argument (1..99)\n");
                return 1;
            }
            errno = 0;
            char *mend = NULL;
            long mt = strtol(argv[++i], &mend, 10);
            if (mend == argv[i] || *mend != '\0' || errno != 0 || mt < 1 || mt > 99) {
                fprintf(stderr, "realmrun: --music: expected track 1..99, got '%s'\n",
                        argv[i]);
                return 1;
            }
            music_track = (int)mt;
        } else if (strcmp(argv[i], "--data") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --data requires a DIR argument\n");
                return 1;
            }
            data_dir = argv[++i];
            run_loop = 1;
        } else if (strcmp(argv[i], "--rules") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --rules requires a FILE argument\n");
                return 1;
            }
            rules_name = argv[++i];
        } else if (strcmp(argv[i], "--host") == 0) {
            opts.net_mode = REALMRUN_NET_HOST;
            opts.net_port = REALMRUN_NET_DEFAULT_PORT;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                char *pend = NULL;
                long pt = strtol(argv[++i], &pend, 10);
                if (!pend || *pend != '\0' || pt < 1 || pt > 65535) {
                    fprintf(stderr, "realmrun: --host: invalid port '%s'\n", argv[i]);
                    return 1;
                }
                opts.net_port = (uint16_t)pt;
            }
            run_loop = 1;
        } else if (strcmp(argv[i], "--join") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --join requires HOST[:PORT]\n");
                return 1;
            }
            const char *arg = argv[++i];
            const char *host = arg;
            const char *port = NULL;
            size_t hlen = strlen(arg);
            opts.net_port = REALMRUN_NET_DEFAULT_PORT;
            if (*arg == '[') {
                host = arg + 1;
                const char *end = strchr(host, ']');
                if (!end || end == host || (end[1] != '\0' && end[1] != ':')) {
                    fprintf(stderr, "realmrun: --join: malformed host '%s'\n", arg);
                    return 1;
                }
                hlen = (size_t)(end - host);
                if (end[1] == ':') port = end + 2;
            } else {
                const char *colon = strchr(arg, ':');
                if (colon && !strchr(colon + 1, ':')) {
                    hlen = (size_t)(colon - arg);
                    port = colon + 1;
                }
            }
            if (port) {
                char *pend = NULL;
                long pt = strtol(port, &pend, 10);
                if (*port < '0' || *port > '9' || *pend != '\0' ||
                    pt < 1 || pt > 65535) {
                    fprintf(stderr, "realmrun: --join: invalid port '%s'\n", port);
                    return 1;
                }
                opts.net_port = (uint16_t)pt;
            }
            if (hlen == 0 || hlen >= sizeof(join_host_buf)) {
                fprintf(stderr, "realmrun: --join: invalid host length in '%s'\n", arg);
                return 1;
            }
            memcpy(join_host_buf, host, hlen);
            join_host_buf[hlen] = '\0';
            opts.net_mode = REALMRUN_NET_CLIENT;
            opts.net_host = join_host_buf;
            run_loop = 1;
        } else if (strcmp(argv[i], "--pbem-load") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --pbem-load requires a FILE argument\n");
                return 1;
            }
            opts.pbem_load_path = argv[++i];
            run_loop = 1;
        } else if (strcmp(argv[i], "--pbem-pass") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --pbem-pass requires a PASS argument\n");
                return 1;
            }
            opts.pbem_pass = argv[++i];
        } else if (strcmp(argv[i], "--pbem-out") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --pbem-out requires a FILE argument\n");
                return 1;
            }
            opts.pbem_out_path = argv[++i];
        } else if (strcmp(argv[i], "--editor") == 0) {
            opts.editor_mode = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-')
                opts.editor_dir = argv[++i];
            run_loop = 1;
        } else if (strcmp(argv[i], "--import-sav") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "realmrun: --import-sav requires a FILE argument\n");
                return 1;
            }
            import_sav_path = argv[++i];
        } else {
            fprintf(stderr, "realmrun: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }

    /* Resolve the preset data root before scenario lookup or autodetection. */
    char resolved_preset_data[4096];
    if (preset_path) {
        if (realmrun_sdl_opts_from_preset(preset_path, &opts) != 0)
            return 1;
        opts.codepatch_cli_override = 1;
        if (!opts.preset_music && music_track == 0)
            no_music = 1;
        if (!rules_name && opts.preset_rules[0])
            rules_name = opts.preset_rules;
        if (!data_dir && opts.preset_data[0]) {
            if (cli_resolve_preset_dir(preset_path, opts.preset_data,
                                       resolved_preset_data, sizeof(resolved_preset_data))) {
                data_dir = resolved_preset_data;
            } else {
                fprintf(stderr, "realmrun: preset data='%s' is not an existing directory; "
                        "pass --data DIR to override\n", opts.preset_data);
            }
        }
    }

    char resolved_preset_overlay[4096];
    if (opts.have_preset && opts.preset_overlay[0] && !overlay_dir &&
        cli_resolve_preset_dir(preset_path, opts.preset_overlay,
                               resolved_preset_overlay, sizeof(resolved_preset_overlay)))
        overlay_dir = resolved_preset_overlay;

    /* Auto-detect game data root from <scenario_dir>/../.. when --data is omitted. */
    char auto_data_dir[1024];
    const char *probe_scn = scenario_dir ? scenario_dir : opts.editor_dir;
    if (!data_dir && probe_scn) {
        snprintf(auto_data_dir, sizeof(auto_data_dir), "%.900s/../..", probe_scn);
        realmrun_vfs *probe_vfs = NULL;
        const char *probe_ovl = overlay_dir;
        if (!probe_ovl && opts.have_preset && opts.preset_overlay[0] &&
            opts.preset_overlay[0] != '/'
#ifdef _WIN32
            && opts.preset_overlay[0] != '\\' &&
            !(((opts.preset_overlay[0] >= 'A' && opts.preset_overlay[0] <= 'Z') ||
               (opts.preset_overlay[0] >= 'a' && opts.preset_overlay[0] <= 'z')) &&
              opts.preset_overlay[1] == ':')
#endif
        ) {
            struct stat ost;
            int n = snprintf(resolved_preset_overlay, sizeof(resolved_preset_overlay),
                             "%s/%s", auto_data_dir, opts.preset_overlay);
            if (n > 0 && (size_t)n < sizeof(resolved_preset_overlay) &&
                stat(resolved_preset_overlay, &ost) == 0 && S_ISDIR(ost.st_mode))
                probe_ovl = resolved_preset_overlay;
        }
        struct stat st;
        if (stat(auto_data_dir, &st) == 0 && S_ISDIR(st.st_mode) &&
            realmrun_vfs_open(&probe_vfs, auto_data_dir, probe_ovl, NULL) == REALMRUN_OK && probe_vfs) {
            unsigned char *tmp = NULL;
            size_t tmp_len = 0;
            if (realmrun_vfs_read_file(probe_vfs, "terrain/data/plains0.pcx", &tmp, &tmp_len) == REALMRUN_OK) {
                free(tmp);
                data_dir = auto_data_dir;
                if (!overlay_dir && probe_ovl)
                    overlay_dir = resolved_preset_overlay;
            }
            realmrun_vfs_close(probe_vfs);
        }
    }

    if (opts.have_preset && opts.preset_overlay[0] && !overlay_dir) {
        int overlay_found = 0;
        if (data_dir && *data_dir && opts.preset_overlay[0] != '/'
#ifdef _WIN32
            && opts.preset_overlay[0] != '\\' &&
            !(((opts.preset_overlay[0] >= 'A' && opts.preset_overlay[0] <= 'Z') ||
               (opts.preset_overlay[0] >= 'a' && opts.preset_overlay[0] <= 'z')) &&
              opts.preset_overlay[1] == ':')
#endif
        ) {
            struct stat st;
            int n = snprintf(resolved_preset_overlay, sizeof(resolved_preset_overlay),
                             "%s/%s", data_dir, opts.preset_overlay);
            if (n > 0 && (size_t)n < sizeof(resolved_preset_overlay) &&
                stat(resolved_preset_overlay, &st) == 0 && S_ISDIR(st.st_mode))
            {
                overlay_dir = resolved_preset_overlay;
                overlay_found = 1;
            }
        }
        if (!overlay_found)
            fprintf(stderr, "realmrun: warning: preset overlay '%s' not found; continuing without overlay\n",
                    opts.preset_overlay);
    }
    opts.setup_overlay_dir = overlay_dir;

    if (import_sav_path && load_path) {
        fprintf(stderr, "realmrun: --import-sav cannot be combined with --load\n");
        return 1;
    }

    if (import_sav_path) {
        realmrun_err se = realmrun_sav_inspect_file(import_sav_path, &import_sav_info);
        if (se != REALMRUN_OK) {
            fprintf(stderr, "realmrun: --import-sav '%s' failed: %s\n",
                    import_sav_path, realmrun_strerror(se));
            return 1;
        }
        have_import_sav = 1;
        if (!scenario_dir && !data_dir && !overlay_dir) {
            printf("Title: %s (%s)\nScenario: %s (%ux%u)\nCities: %u\n",
                   import_sav_info.title, import_sav_info.filename,
                   import_sav_info.scenario_tag[0] ? import_sav_info.scenario_tag : "(unknown)",
                   (unsigned)import_sav_info.map_w, (unsigned)import_sav_info.map_h,
                   (unsigned)import_sav_info.city_count);
            if (import_sav_info.layout_ambiguous)
                puts("Note: side-table layout is ambiguous (7 empires + Neutral vs 8 empires with blank slot 0 + Neutral); pass --scenario or --data to disambiguate.");
            if (import_sav_info.layout_ambiguous && import_sav_info.has_ambiguous_slot0 &&
                import_sav_info.ambiguous_slot0.active)
                printf("  Candidate 8-empire slot 0: %-16s gold=%u\n",
                       import_sav_info.ambiguous_slot0.name,
                       (unsigned)import_sav_info.ambiguous_slot0.treasury);
            for (int s = 0; s < import_sav_info.player_slot_count; s++) {
                if (import_sav_info.sides[s].active) {
                    printf(import_sav_info.layout_ambiguous ?
                           "  Slot %d (unshifted): %-16s gold=%u\n" :
                           "  Side %d: %-16s gold=%u\n",
                           import_sav_info.layout_ambiguous ? s : s + 1,
                           import_sav_info.sides[s].name,
                           (unsigned)import_sav_info.sides[s].treasury);
                }
            }
            const realmrun_sav_side *neutral = &import_sav_info.sides[import_sav_info.neutral_slot];
            if (import_sav_info.layout_ambiguous)
                printf("  Neutral record: %-16s gold=%u\n", neutral->name,
                       (unsigned)neutral->treasury);
            else printf("  Neutral slot %u (owner ID %u): %-16s gold=%u\n",
                   (unsigned)import_sav_info.neutral_slot,
                   (unsigned)import_sav_info.neutral_owner_id,
                   neutral->name, (unsigned)neutral->treasury);
            puts("Partial .SAV support: imported header, sides/treasuries, cities; "
                 "NOT decoded from .SAV (unverified layout): turn, army stacks, hero state, "
                 "inventory, active orders");
            return 0;
        }
        if (!scenario_dir && (data_dir || overlay_dir)) {
            if (!cli_find_sav_scenario(overlay_dir, data_dir, import_sav_info.scenario_tag,
                                       import_scn_dir, sizeof(import_scn_dir))) {
                fprintf(stderr, "realmrun: cannot find scenario '%s' for '%s' in overlay, data, or user scenarios\n",
                        import_sav_info.scenario_tag, import_sav_path);
                return 1;
            }
            scenario_dir = import_scn_dir;
            run_loop = 1;
        }
    }

    /* --load / --ai-sides / --ai-difficulty only make sense with a scenario session. */
    if ((load_path || ai_sides_str || ai_diff_str) && !scenario_dir) {
        fprintf(stderr, "realmrun: --load/--save/--ai-sides/--ai-difficulty require --scenario DIR\n");
        return 1;
    }
    if (save_path && !scenario_dir && !data_dir) {
        fprintf(stderr, "realmrun: --load/--save/--ai-sides/--ai-difficulty require --scenario DIR\n");
        return 1;
    }

    /* --setup runs the interactive new-game setup screen (T-M4-06 slice 2):
     * the SIDES.DAT slots are assigned in the loop's setup phase, so an
     * explicit side list or a loaded save would conflict with it. */
    if (setup_flag && (load_path || ai_sides_str)) {
        fprintf(stderr, "realmrun: --setup cannot be combined with --load/--ai-sides\n");
        return 1;
    }
    if (setup_flag && !scenario_dir && !data_dir) {
        fprintf(stderr, "realmrun: --setup requires --scenario DIR\n");
        return 1;
    }

    realmrun_options_default(&opts.game_options);
    {
        char opt_path[1024];
        if (realmrun_options_default_path(opt_path, sizeof(opt_path)))
            (void)realmrun_options_load(&opts.game_options, opt_path);
        opts.have_game_options = 1;
    }

    if (!preset_path) {
        realmrun_options_apply_codepatch(&opts.game_options, &opts.codepatch);
        opts.have_codepatch = 1;
    }

    /* Optional environment overrides from the Setup Wizard launcher script:
     * REALMRUN_CODEPATCH_FIXES=0|1|on|off controls the master switch, and
     * REALMRUN_CODEPATCH_TWEAKS=0|1|on|off toggles the balance-overhaul groups
     * while keeping core bug-fix / QoL groups active (`wl3-code-patch-no-tweaks.cfg`). */
    {
        const char *env_fixes  = getenv("REALMRUN_CODEPATCH_FIXES");
        const char *env_tweaks = getenv("REALMRUN_CODEPATCH_TWEAKS");
        if ((env_fixes && *env_fixes) || (env_tweaks && *env_tweaks)) {
            opts.codepatch_cli_override = 1;
            if (!opts.have_codepatch) {
                realmrun_codepatch_defaults(&opts.codepatch);
                opts.have_codepatch = 1;
            }
            if (env_fixes && *env_fixes) {
                int on = !(strcmp(env_fixes, "0") == 0 ||
                           strcmp(env_fixes, "off") == 0 ||
                           strcmp(env_fixes, "OFF") == 0 ||
                           strcmp(env_fixes, "false") == 0);
                opts.codepatch.master = on;
                if (on) {
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_DIPLOMACY_BUGS] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_DIPLOMACY_MOD] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_ACID_LIGHTNING_BUGS] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_SPELL_WEIGHING_BUG] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_AI_SKILLS] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_PRINT_CONQUERED_CITY] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_LOW_SPACE_BUG] = 1;
                    opts.codepatch.group[REALMRUN_CODEPATCH_G_VERSION] = 1;
                }
            }
            if (env_tweaks && *env_tweaks) {
                int tw = !(strcmp(env_tweaks, "0") == 0 ||
                           strcmp(env_tweaks, "off") == 0 ||
                           strcmp(env_tweaks, "OFF") == 0 ||
                           strcmp(env_tweaks, "false") == 0);
                opts.codepatch.group[REALMRUN_CODEPATCH_G_SPELLS]          = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_HP]              = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_NEUTRALS]        = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_CITY]            = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_UPKEEP]          = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_QUEST_PENALTY]   = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_QUEST_COMMUNISM] = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_QUESTS]          = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_SITES_INCOME]    = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_MAP_VIEW]        = tw;
                opts.codepatch.group[REALMRUN_CODEPATCH_G_PRODUCTION_TIME] = 0;
            }
        }
    }

    /* Parsed --ai-difficulty (0 = default), shared by both start paths. */
    int ai_difficulty = 0;
    if (ai_diff_str) {
        errno = 0;
        char *end = NULL;
        long d = strtol(ai_diff_str, &end, 10);
        if (end == ai_diff_str || *end != '\0' || errno != 0 ||
            d < REALMRUN_AI_DIFFICULTY_MIN || d > REALMRUN_AI_DIFFICULTY_MAX ||
            realmrun_frontend_session_validate_ai_difficulty((int)d) != REALMRUN_OK) {
            fprintf(stderr, "realmrun: --ai-difficulty: expected integer %d..%d, got '%s'\n",
                    REALMRUN_AI_DIFFICULTY_MIN, REALMRUN_AI_DIFFICULTY_MAX, ai_diff_str);
            return 1;
        }
        ai_difficulty = (int)d;
    }

    if (data_dir && *data_dir &&
        cli_validate_data_dir_or_alert(data_dir, overlay_dir, scenario_dir == NULL))
        return 1;

    /* Audio (T-M2-04 runtime wiring): open one device for the whole run unless
     * --no-audio; the loop pauses it while the window is hidden (D-016). The
     * VFS for MUSIC/TrackNN.ogg lookup is --data DIR (falling back to the
     * scenario dir). A failed open only warns: the game runs silent. */
    realmrun_sdl_audio audio;
    memset(&audio, 0, sizeof(audio));
    realmrun_vfs *audio_vfs = NULL;
    if (!no_audio) {
        const char *vfs_root = data_dir ? data_dir : (overlay_dir ? overlay_dir : scenario_dir);
        const char *audio_ovl = (data_dir && overlay_dir) ? overlay_dir : NULL;
        if (vfs_root &&
            realmrun_vfs_open(&audio_vfs, vfs_root, audio_ovl, NULL) != REALMRUN_OK)
            audio_vfs = NULL; /* music lookup unavailable; sfx still work */
        if (realmrun_sdl_audio_open(&audio, audio_vfs, 44100, 0) != REALMRUN_OK) {
            fprintf(stderr, "realmrun: audio device unavailable, running silent\n");
        } else {
            opts.audio = &audio;
            realmrun_sdl_audio_set_volumes(
                opts.audio,
                (opts.game_options.master_vol * 256 + 50) / 100,
                (opts.game_options.sfx_vol    * 256 + 50) / 100,
                (opts.game_options.music_vol  * 256 + 50) / 100);
            /* Automatic soundtrack playback starts the first available track
             * in 2..20 with loop = 0 so sdl_music_rotate_if_eof() in
             * src/platform/sdl_loop.c advances through available tracks 1..20
             * on EOF. If no tracks 2..20 exist, Track 1 plays with loop = 1.
             * --music N selects a track, and --no-music disables music only.
             * If playback cannot find a track, it warns. */
            if (!no_music && music_track == 0 && audio_vfs) {
                int t;
                for (t = 2; t <= 20; t++) {
                    if (realmrun_sdl_audio_play_music(opts.audio, t, 0) == REALMRUN_OK)
                        break;
                }
                if (t > 20 && realmrun_sdl_audio_play_music(opts.audio, 1, 1) != REALMRUN_OK)
                    fprintf(stderr, "realmrun: no music track found\n");
            } else if (!no_music && music_track > 0 &&
                realmrun_sdl_audio_play_music(opts.audio, music_track, 1) != REALMRUN_OK) {
                fprintf(stderr, "realmrun: --music %d: track not found, no music\n",
                        music_track);
            }
        }
    }

    int rc = 1;
    /* The Smacker movie (T-M2-05) plays first inside the loop whatever mode
     * follows (setup / scenario / scaffold). */
    opts.movie_path = movie_path;

    /* --setup or --data without --scenario: the loop runs the Main Menu / Setup
     * screens, opens the session on Start, plays it and saves on quit. */
    if (setup_flag || (data_dir && !scenario_dir)) {
        opts.setup_scenario_dir   = scenario_dir;
        opts.setup_seed           = 1;   /* deterministic placeholder (realmrun-scn) */
        opts.setup_start_treasury = 100;
        opts.setup_ai_difficulty  = ai_difficulty;
        opts.setup_save_path      = save_path;
        opts.setup_data_dir       = data_dir;
        /* Keep the menu profile live until the player starts a session. */
        opts.setup_rules_name     = (rules_name && *rules_name) ? rules_name : NULL;
        rc = realmrun_sdl_loop_run(&opts);
    }
    /* --scenario DIR: open the scenario + session (diplomacy on), hand it to the
     * loop to play, then (on a clean quit) optionally save it. No scenario =>
     * opts.session stays NULL and the loop is byte-for-byte the old scaffold. */
    else if (scenario_dir) {
        realmrun_frontend_session fs;
        realmrun_frontend_opts fopts;
        realmrun_newgame_setup cli_setup;
        realmrun_seats cli_seats;
        memset(&fopts, 0, sizeof fopts);
        fopts.scenario_dir  = scenario_dir;
        fopts.load_path     = load_path;
        fopts.skip_opening_ai = have_import_sav;
        fopts.seed          = 1;   /* deterministic placeholder (matches realmrun-scn) */
        fopts.start_treasury = 100;
        fopts.ai_difficulty = ai_difficulty;
        fopts.data_dir      = data_dir;      /* game-data attach (audit item 2) */
        fopts.overlay_dir   = overlay_dir;
        fopts.rules_name    = cli_pick_rules_name(data_dir, overlay_dir, rules_name,
                                                 opts.game_options.ruleset_profile);
        if (opts.have_codepatch)
            fopts.codepatch = &opts.codepatch;

        if (ai_sides_str) {
            unsigned mask = 0;
            realmrun_err pe = realmrun_frontend_session_parse_ai_sides(
                ai_sides_str, REALMRUN_GAME_MAX_SIDES, &mask);
            if (pe != REALMRUN_OK) {
                fprintf(stderr, "realmrun: --ai-sides: invalid side list '%s'\n", ai_sides_str);
                goto out_close_audio;
            }
            fopts.have_ai_mask = 1;
            fopts.ai_mask = mask;
        }

        if (!load_path) {
            realmrun_scenario *probe = NULL;
            if (realmrun_scenario_open(&probe, scenario_dir) == REALMRUN_OK && probe) {
                const realmrun_sides *psides = realmrun_scenario_sides(probe);
                if (psides && realmrun_sides_active(psides, 0) &&
                    realmrun_newgame_setup_init(&cli_setup, psides,
                                                REALMRUN_SETUP_SRC_PROVISIONAL) == REALMRUN_OK) {
                    int gs = 1;
                    for (int slot = 0; slot < REALMRUN_SIDES_COUNT &&
                                       gs < REALMRUN_GAME_MAX_SIDES; slot++) {
                        if (!realmrun_sides_active(psides, slot)) continue;
                        realmrun_slot_control ctrl = cli_setup.control[slot];
                        if (fopts.have_ai_mask) {
                            ctrl = (fopts.ai_mask & (1u << (unsigned)gs))
                                       ? cli_ai_slot_ctrl(ai_difficulty)
                                       : REALMRUN_SLOT_HUMAN;
                        } else if (ai_difficulty != 0 &&
                                   ctrl != REALMRUN_SLOT_HUMAN &&
                                   ctrl != REALMRUN_SLOT_OFF) {
                            ctrl = cli_ai_slot_ctrl(ai_difficulty);
                        }
                        (void)realmrun_newgame_setup_set_slot(&cli_setup, slot, ctrl);
                        gs++;
                    }
                    realmrun_seats_init(&cli_seats, REALMRUN_SIDES_COUNT);
                    fopts.setup = &cli_setup;
                    fopts.seats = &cli_seats;
                    fopts.have_ai_mask = 0;
                    fopts.ai_mask = 0;
                }
                realmrun_scenario_close(probe);
            }
        } else {
            realmrun_seats_init(&cli_seats, REALMRUN_SIDES_COUNT);
            fopts.seats = &cli_seats;
        }

        realmrun_err e = realmrun_frontend_session_open(&fs, &fopts);
        if (e != REALMRUN_OK) {
            fprintf(stderr, "realmrun: cannot open scenario '%s': %s\n",
                    scenario_dir, realmrun_strerror(e));
            goto out_close_audio;
        }
        if (have_import_sav) {
            realmrun_sav_import_report rep;
            e = realmrun_sav_import_to_session_ex(&import_sav_info, &fs, &rep);
            if (e != REALMRUN_OK) {
                fprintf(stderr, "realmrun: cannot import .SAV '%s': %s\n",
                        import_sav_path, realmrun_strerror(e));
                realmrun_frontend_session_close(&fs);
                goto out_close_audio;
            }
            if (rep.partial) {
                char warning[384];
                realmrun_sav_format_partial_warning(&rep, warning, sizeof(warning));
                fprintf(stderr, "realmrun: %s\n", warning);
            }
        }
        if (opts.pbem_load_path) {
            realmrun_pbem_meta pm;
            uint8_t *pb_buf = NULL;
            size_t pb_len = 0;
            int auth_fail = 0;
            e = realmrun_pbem_read_file(opts.pbem_load_path, opts.pbem_pass,
                                        &pm, &pb_buf, &pb_len, &auth_fail);
            if (e != REALMRUN_OK) {
                fprintf(stderr, "realmrun: cannot load PBEM '%s': %s\n",
                        opts.pbem_load_path,
                        auth_fail ? "wrong password" : realmrun_strerror(e));
                realmrun_frontend_session_close(&fs);
                goto out_close_audio;
            }
            e = realmrun_frontend_session_load_blob(&fs, pb_buf, pb_len);
            free(pb_buf);
            if (e != REALMRUN_OK) {
                fprintf(stderr, "realmrun: PBEM '%s' state error: %s\n",
                        opts.pbem_load_path, realmrun_strerror(e));
                realmrun_frontend_session_close(&fs);
                goto out_close_audio;
            }
        }
        opts.session = &fs;
        opts.setup_scenario_dir = scenario_dir;
        opts.save_path = save_path;
        rc = realmrun_sdl_loop_run(&opts);
        if (rc == 0 && save_path) {
            e = realmrun_frontend_session_save_file(&fs, save_path);
            if (e != REALMRUN_OK) {
                fprintf(stderr, "realmrun: cannot write save '%s': %s\n",
                        save_path, realmrun_strerror(e));
                rc = 1;
            }
        }
        if (rc == 0 && opts.pbem_out_path) {
            uint8_t *pb_blob = NULL;
            size_t pb_len = 0;
            e = realmrun_frontend_session_save_blob(&fs, &pb_blob, &pb_len);
            if (e != REALMRUN_OK) {
                fprintf(stderr, "realmrun: cannot serialize PBEM '%s': %s\n",
                        opts.pbem_out_path, realmrun_strerror(e));
                rc = 1;
            } else {
                realmrun_pbem_meta pm;
                memset(&pm, 0, sizeof(pm));
                pm.turn = (uint16_t)fs.session.game.turn;
                int current = fs.session.game.current;
                pm.next_side = current < 0 ? 0 : (uint8_t)current;
                pm.side_count = (uint8_t)fs.session.game.side_count;
                const char *end = scenario_dir + strlen(scenario_dir);
                while (end > scenario_dir && end[-1] == '/') --end;
                const char *sbase = end;
                while (sbase > scenario_dir && sbase[-1] != '/') --sbase;
                size_t slen = (size_t)(end - sbase);
                if (slen >= sizeof(pm.scenario)) slen = sizeof(pm.scenario) - 1;
                memcpy(pm.scenario, sbase, slen);
                if (current < 0) {
                    snprintf(pm.player_name, sizeof(pm.player_name), "Ended");
                } else {
                    snprintf(pm.player_name, sizeof(pm.player_name), "Side %d", current);
                }
                if (realmrun_pbem_write_file(opts.pbem_out_path, &pm,
                                             opts.pbem_pass, pb_blob,
                                             pb_len) != REALMRUN_OK) {
                    fprintf(stderr, "realmrun: cannot write PBEM '%s'\n",
                            opts.pbem_out_path);
                    rc = 1;
                }
                free(pb_blob);
            }
        }
        realmrun_frontend_session_close(&fs);
    }
    else if (run_loop) {
        rc = realmrun_sdl_loop_run(&opts);
    }
    else {
        fprintf(stderr, "realmrun: nothing playable yet, see docs/ROADMAP.md\n");
        rc = 1;
    }

out_close_audio:
    if (opts.audio)
        realmrun_sdl_audio_close(&audio);
    if (audio_vfs)
        realmrun_vfs_close(audio_vfs);
    return rc;
}
