/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
/* realmrun-rules FILE.rul - parse a .rul file and dump the typed rules model
 * (the 72 S-M5-01 keys) with each key's shape, load status and value. No SDL2;
 * reads the file directly. For L2 conformance runs by the owner over the real
 * Default.rul / Frontier.rul (this repo ships no original values). */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/error.h"
#include "../src/core/rul.h"
#include "../src/core/rules.h"

#define TOOL_MAX_READ_BYTES (64u * 1024u * 1024u)

static int read_whole_file(const char *path, char **out_data, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long size = ftell(f);
    if (size < 0 || (size_t)size > TOOL_MAX_READ_BYTES || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) {
        free(buf);
        return -1;
    }
    *out_data = buf;
    *out_len = (size_t)size;
    return 0;
}

static void print_value(const realmrun_rule *r)
{
    switch (r->shape) {
    case REALMRUN_RULE_SHAPE_INTEGER:
        printf("%ld", r->v.integer);
        break;
    case REALMRUN_RULE_SHAPE_RANGE:
        printf("%ld,%ld", r->v.range.min, r->v.range.max);
        break;
    case REALMRUN_RULE_SHAPE_DICE:
        if (r->v.dice.k > 0)
            printf("%ldd%ld+%ld", r->v.dice.n, r->v.dice.m, r->v.dice.k);
        else if (r->v.dice.k < 0)
            printf("%ldd%ld%ld", r->v.dice.n, r->v.dice.m, r->v.dice.k);
        else
            printf("%ldd%ld", r->v.dice.n, r->v.dice.m);
        break;
    case REALMRUN_RULE_SHAPE_ONOFF:
        printf("%s", r->v.onoff ? "On" : "Off");
        break;
    case REALMRUN_RULE_SHAPE_TIER:
        printf("%s", realmrun_tier_name(r->v.tier));
        break;
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: realmrun-rules FILE.rul\n");
        fprintf(stderr, "  parses a .rul and dumps the typed S-M5-01 rules model\n");
        return 2;
    }

    char *data = NULL;
    size_t len = 0;
    if (read_whole_file(argv[1], &data, &len) != 0) {
        fprintf(stderr, "realmrun-rules: cannot read '%s'\n", argv[1]);
        return 1;
    }

    realmrun_rul_doc doc;
    int err_line = 0;
    realmrun_err e = realmrun_rul_parse(data, len, &doc, &err_line);
    free(data);
    if (e != REALMRUN_OK) {
        fprintf(stderr, "realmrun-rules: parse error (%s)", realmrun_strerror(e));
        if (err_line > 0) fprintf(stderr, " at line %d", err_line);
        fprintf(stderr, "\n");
        return 1;
    }

    realmrun_rules rules;
    realmrun_rules_load(&doc, &rules);
    realmrun_rul_free(&doc);

    printf("%s:\n", argv[1]);
    const realmrun_rule_desc *schema = realmrun_rules_schema();
    size_t count = realmrun_rules_schema_count();
    const char *cur_section = NULL;
    for (size_t i = 0; i < count; i++) {
        const realmrun_rule_desc *d = &schema[i];
        if (!cur_section || strcmp(cur_section, d->section) != 0) {
            printf("[%s]\n", d->section);
            cur_section = d->section;
        }
        const realmrun_rule *r = realmrun_rules_get(&rules, d);
        printf("  %-34s %-7s %-11s ", d->key, realmrun_rule_shape_name(d->shape),
               realmrun_rule_status_name(r->status));
        if (r->status == REALMRUN_RULE_OK)
            print_value(r);
        else
            printf("-");
        printf("\n");
    }

    size_t n_ok = 0, n_missing = 0, n_wrong = 0;
    realmrun_rules_tally(&rules, &n_ok, &n_missing, &n_wrong);
    printf("summary: %zu ok, %zu missing, %zu wrong-shape (of %zu keys)\n", n_ok, n_missing,
           n_wrong, count);

    /* Non-zero exit if any key was present with the wrong shape, so conformance
     * runs can gate on it; a bare missing key (unloaded preset) is not fatal. */
    return n_wrong > 0 ? 1 : 0;
}
