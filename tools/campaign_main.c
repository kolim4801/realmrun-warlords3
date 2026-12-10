/* SPDX-License-Identifier: GPL-3.0-or-later */
/* realmrun-campaign - headless campaign-flow reader (T-M6-04a). Opens a campaign
 * directory through the case-insensitive VFS, parses its 506-byte CAMPAIGN.DAT,
 * resolves each Table-A scenario code to a SCENARIO/<code> directory, reports
 * the per-episode OPT/Rules/REWARD sidecars, and walks the linear advance.
 *
 * The directory is expected to hold CAMPAIGN.DAT and the OPT<i>/Rules<i>/
 * REWARD<i> sidecars at its root, plus a SCENARIO/ subtree with the referenced
 * scenario dirs. No SDL2; for the owner's L2 campaign conformance runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/campaign.h"
#include "../src/core/campaign_game.h"
#include "../src/core/city.h"
#include "../src/core/error.h"
#include "../src/core/game.h"
#include "../src/core/vfs.h"

static realmrun_err load_campaign(const char *dir, realmrun_vfs **out_vfs,
                                  realmrun_campaign *out_cam)
{
    realmrun_err e = realmrun_vfs_open(out_vfs, dir, NULL, NULL);
    if (e != REALMRUN_OK) return e;

    unsigned char *buf = NULL;
    size_t n = 0;
    e = realmrun_vfs_read_file(*out_vfs, "CAMPAIGN.DAT", &buf, &n);
    if (e != REALMRUN_OK) {
        realmrun_vfs_close(*out_vfs);
        *out_vfs = NULL;
        return e;
    }
    e = realmrun_campaign_parse(buf, n, out_cam);
    free(buf);
    if (e != REALMRUN_OK) {
        realmrun_vfs_close(*out_vfs);
        *out_vfs = NULL;
        return e;
    }

    /* In a real install, campaign folders live at <root>/CAMPAIGN/<code> while
     * the episode scenario directories live at <root>/SCENARIO/<ep>. When
     * SCENARIO/ is not inside `dir` itself, check `dir/../..` and `dir/..` as
     * base root with `dir` as overlay so both CAMPAIGN.DAT/sidecars and
     * SCENARIO/<ep> resolve through a single VFS handle. */
    if (!realmrun_vfs_dir_exists(*out_vfs, "SCENARIO")) {
        const char *rels[2] = { "../..", ".." };
        for (int r = 0; r < 2; r++) {
            char base[1024];
            int bn = snprintf(base, sizeof(base), "%s/%s", dir, rels[r]);
            if (bn > 0 && (size_t)bn < sizeof(base)) {
                realmrun_vfs *ovfs = NULL;
                if (realmrun_vfs_open(&ovfs, base, dir, NULL) == REALMRUN_OK &&
                    realmrun_vfs_dir_exists(ovfs, "SCENARIO")) {
                    realmrun_vfs_close(*out_vfs);
                    *out_vfs = ovfs;
                    break;
                }
                if (ovfs)
                    realmrun_vfs_close(ovfs);
            }
        }
    }
    return REALMRUN_OK;
}

static int cmd_list(const char *dir)
{
    realmrun_vfs *vfs = NULL;
    realmrun_campaign cam;
    realmrun_err e = load_campaign(dir, &vfs, &cam);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-campaign: cannot load '%s': %s\n", dir, realmrun_strerror(e));
        return 1;
    }

    printf("%s:\n", dir);
    printf("  campaign code  %s\n", cam.code[0] ? cam.code : "(none)");
    printf("  title          %s\n", cam.title[0] ? cam.title : "(none)");
    printf("  realm          %s\n", cam.realm[0] ? cam.realm : "(none)");
    printf("  episodes       %u\n", cam.episode_count);

    int all_ok = 1;
    for (int i = 0; i < (int)cam.episode_count; i++) {
        const char *code = cam.scenario[i];
        int present = realmrun_campaign_resolve_scenario(vfs, "SCENARIO", code, NULL, 0) == REALMRUN_OK;
        realmrun_campaign_sidecars sc;
        realmrun_campaign_sidecars_detect(vfs, "", i, &sc);
        printf("    ep %d: scenario %-8s %-12s opt:%d rules:%d reward:%d  start:%s end:%s\n",
               i, code, present ? "-> SCENARIO/" : "(MISSING)",
               sc.has_opt, sc.has_rules, sc.has_reward,
               cam.start_text[i][0] ? cam.start_text[i] : "-",
               cam.end_text[i][0] ? cam.end_text[i] : "-");
        if (!present) all_ok = 0;
    }
    printf("  resolution: %s\n", all_ok ? "all scenarios resolve" : "MISSING scenario dir(s)");

    realmrun_vfs_close(vfs);
    return all_ok ? 0 : 1;
}

static int cmd_advance(const char *dir)
{
    realmrun_vfs *vfs = NULL;
    realmrun_campaign cam;
    realmrun_err e = load_campaign(dir, &vfs, &cam);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-campaign: cannot load '%s': %s\n", dir, realmrun_strerror(e));
        return 1;
    }

    printf("%s: linear advance over %u episode(s) (win -> next)\n", dir, cam.episode_count);
    realmrun_campaign_progress p;
    realmrun_campaign_progress_init(&p, &cam);
    while (!realmrun_campaign_finished(&p)) {
        int cur = realmrun_campaign_current(&p);
        printf("  playing episode %d: scenario %s\n", cur,
               realmrun_campaign_scenario_code(&cam, cur));
        realmrun_campaign_advance(&p); /* win */
    }
    printf("  campaign finished (%u/%u episodes)\n", cam.episode_count, cam.episode_count);

    realmrun_vfs_close(vfs);
    return 0;
}

/* Headless play: start each episode as a realmrun_game, select production on
 * every player city, run up to `turns` side-turns via the existing turn loop,
 * then advance on a real win (the default last-side-standing victory hook) or,
 * with --force-win, treat the episode as won once the turns are spent so the
 * smoke run advances through every episode even when no victory is reached. */
static int cmd_play(const char *dir, int turns, int force_win)
{
    realmrun_vfs *vfs = NULL;
    realmrun_campaign cam;
    realmrun_err e = load_campaign(dir, &vfs, &cam);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-campaign: cannot load '%s': %s\n", dir, realmrun_strerror(e));
        return 1;
    }

    realmrun_campaign_game cg;
    e = realmrun_campaign_game_init(&cg, &cam, vfs, "SCENARIO");
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-campaign: init failed: %s\n", realmrun_strerror(e));
        realmrun_vfs_close(vfs);
        return 1;
    }

    realmrun_game_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.seed = 1;
    cfg.start_treasury = 100;
    /* lookup/victory/codepatch NULL -> neutral placeholders + last-side-standing */

    printf("%s: headless play, %d turn(s)/episode%s\n", dir, turns,
           force_win ? ", force-win" : "");

    int rc = 0;
    while (!realmrun_campaign_game_finished(&cg)) {
        int ep = realmrun_campaign_current(&cg.progress);
        e = realmrun_campaign_game_start_episode(&cg, &cfg);
        if (e != REALMRUN_OK) {
            fprintf(stderr, "  episode %d: cannot start: %s\n", ep, realmrun_strerror(e));
            rc = 1;
            break;
        }

        realmrun_game *g = realmrun_campaign_game_current(&cg);
        for (int i = 0; i < g->cities.count; i++) {
            realmrun_city *c = realmrun_city_at(&g->cities, i);
            if (c && c->side != REALMRUN_SIDE_NEUTRAL && c->prod_count > 0)
                realmrun_city_select(c, 0, g->lookup, g->lookup_user);
        }

        realmrun_game_begin_turn(g);
        int winner = -1, ran = 0;
        for (int t = 0; t < turns; t++) {
            winner = realmrun_game_advance(g);
            ran++;
            if (winner >= 0) break;
        }

        int won = (winner >= 0) || force_win;
        printf("  episode %d: scenario %-8s turns:%d winner:%d rules:%s opt:%d reward:%d -> %s\n",
               ep, realmrun_campaign_scenario_code(&cam, ep), ran, winner,
               cg.rules_present ? "applied" : "-", cg.sidecars.has_opt, cg.sidecars.has_reward,
               won ? "WIN (advance)" : "unresolved (stop)");

        if (won) {
            realmrun_campaign_game_advance(&cg);
        } else {
            realmrun_campaign_game_end_episode(&cg);
            break;
        }
    }

    if (realmrun_campaign_game_finished(&cg))
        printf("  campaign finished (%u/%u episodes)\n", cam.episode_count, cam.episode_count);

    realmrun_campaign_game_free(&cg);
    realmrun_vfs_close(vfs);
    return rc;
}

static void usage(void)
{
    fprintf(stderr, "usage: realmrun-campaign --list DIR\n");
    fprintf(stderr, "       realmrun-campaign --advance DIR\n");
    fprintf(stderr, "       realmrun-campaign --play DIR [--turns N] [--force-win]\n");
    fprintf(stderr, "  --list:    CAMPAIGN.DAT fields + per-episode scenario/sidecar status\n");
    fprintf(stderr, "  --advance: walk the linear episode advance to the end\n");
    fprintf(stderr, "  --play:    headless run N turns/episode (default 1); --force-win advances on smoke\n");
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "--list") && argc == 3)    return cmd_list(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "--advance") && argc == 3) return cmd_advance(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "--play")) {
        const char *dir = argv[2];
        int turns = 1, force_win = 0;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--turns") && i + 1 < argc) {
                turns = atoi(argv[++i]);
                if (turns < 0) turns = 0;
            } else if (!strcmp(argv[i], "--force-win")) {
                force_win = 1;
            } else {
                usage();
                return 2;
            }
        }
        return cmd_play(dir, turns, force_win);
    }
    usage();
    return 2;
}
