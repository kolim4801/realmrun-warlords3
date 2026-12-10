/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
/* realmrun-records FILE... - decode fixed-size record files (ARM/ITM/HER/CIT/
 * PGS/FLG) and print their named fields. No SDL2; reads files directly. Meant
 * for L2 conformance runs by the owner over real game files. */
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/error.h"
#include "../src/core/records.h"

#define TOOL_MAX_READ_BYTES (64u * 1024u * 1024u)

static int read_whole_file(const char *path, unsigned char **out_data, size_t *out_len)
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
    unsigned char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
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

/* Returns a lower-cased copy of the final extension (without the dot), or "". */
static void lower_ext(const char *path, char *out, size_t out_sz)
{
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    out[0] = '\0';
    if (!dot || (slash && dot < slash)) return;
    size_t j = 0;
    for (const char *p = dot + 1; *p && j + 1 < out_sz; p++)
        out[j++] = (char)tolower((unsigned char)*p);
    out[j] = '\0';
}

static void print_str(const char *label, const char *s)
{
    printf("  %-12s \"%s\"\n", label, s);
}

static void dump_flg(const unsigned char *d, size_t n)
{
    realmrun_flg r;
    realmrun_err e = realmrun_flg_read(d, n, &r);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        return;
    }
    printf("  FLG (%zu B)\n", r.raw_len);
    print_str("basename:", r.basename);
}

static void dump_cit(const unsigned char *d, size_t n)
{
    realmrun_cit r;
    realmrun_err e = realmrun_cit_read(d, n, &r);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        return;
    }
    printf("  CIT (%zu B)\n", r.raw_len);
    for (int i = 0; i < REALMRUN_CIT_LEVELS; i++) {
        char label[16];
        snprintf(label, sizeof(label), "level%d:", i);
        print_str(label, r.levels[i]);
    }
}

static void dump_arm(const unsigned char *d, size_t n)
{
    realmrun_arm r;
    realmrun_err e = realmrun_arm_read(d, n, &r);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        return;
    }
    printf("  ARM (%zu B)\n", r.raw_len);
    print_str("name:", r.name);
    print_str("id:", r.id);
    print_str("description:", r.description);
    print_str("type:", r.type_name);
    print_str("ability:", r.ability_name);
    print_str("placement:", r.placement_name);
    printf("  %-12s", "stats:");
    for (int i = 0; i < REALMRUN_ARM_STATS; i++) printf(" %u", r.stats[i]);
    printf("\n");
}

static void dump_itm(const unsigned char *d, size_t n)
{
    realmrun_itm r;
    realmrun_err e = realmrun_itm_read(d, n, &r);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        return;
    }
    printf("  ITM (%zu B)\n", r.raw_len);
    print_str("name:", r.name);
    print_str("id:", r.id);
    print_str("description:", r.description);
    printf("  %-12s %u\n", "value:", r.value);
}

static void dump_pgs(const unsigned char *d, size_t n)
{
    realmrun_pgs r;
    realmrun_err e = realmrun_pgs_read(d, n, &r);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        return;
    }
    printf("  PGS (%zu B)\n", r.raw_len);
    print_str("side:", r.side_name);
    printf("  %-12s", "header:");
    for (int i = 0; i < REALMRUN_PGS_HEADER_U16; i++) printf(" %u", r.header[i]);
    printf("\n");
    for (int i = 0; i < REALMRUN_PGS_BASENAMES; i++) {
        if (r.basenames[i][0] == '\0') continue;
        char label[16];
        snprintf(label, sizeof(label), "unit%d:", i);
        print_str(label, r.basenames[i]);
    }
}

static void dump_her(const unsigned char *d, size_t n)
{
    realmrun_her r;
    realmrun_err e = realmrun_her_read(d, n, &r);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        return;
    }
    printf("  HER (%zu B)\n", r.raw_len);
    print_str("class:", r.class_name);
    print_str("class2:", r.class_name2);
    print_str("id:", r.id);
    print_str("id_male:", r.id_male);
    print_str("id_female:", r.id_female);
    print_str("description:", r.description);
}

static int dump_file(const char *path)
{
    unsigned char *data = NULL;
    size_t len = 0;
    if (read_whole_file(path, &data, &len) != 0) {
        fprintf(stderr, "realmrun-records: cannot read '%s'\n", path);
        return 1;
    }

    char ext[16];
    lower_ext(path, ext, sizeof(ext));
    printf("%s:\n", path);

    if (strcmp(ext, "flg") == 0) {
        dump_flg(data, len);
    } else if (strcmp(ext, "cit") == 0) {
        dump_cit(data, len);
    } else if (strcmp(ext, "arm") == 0) {
        dump_arm(data, len);
    } else if (strcmp(ext, "itm") == 0) {
        dump_itm(data, len);
    } else if (strcmp(ext, "pgs") == 0) {
        dump_pgs(data, len);
    } else if (strcmp(ext, "her") == 0) {
        dump_her(data, len);
    } else {
        printf("  (unknown record type '.%s'; expected flg/cit/arm/itm/pgs/her)\n", ext);
        free(data);
        return 1;
    }
    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: realmrun-records FILE...\n");
        fprintf(stderr, "  decodes .flg/.cit/.arm/.itm/.pgs/.her record files\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++)
        if (dump_file(argv[i]) != 0) rc = 1;
    return rc;
}
