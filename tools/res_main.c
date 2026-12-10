/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
/* realmrun-res FILE... - decode SAGE "[SAGE40]" UI resource files (War3.RES,
 * mpwar3.res, War3Ed.RES) and print the header, font directory, section
 * summary and name/reference counts. No SDL2; reads files directly. Meant for
 * L2 conformance runs by the owner over the real game files (T-M3-02). */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/error.h"
#include "../src/core/sage_res.h"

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

/* Per-section tally of classified record strings. */
typedef struct {
    size_t bitmap;
    size_t widget;
    size_t other;
    size_t named; /* records that carried any string */
} ref_counts;

static void count_section_refs(const realmrun_sage_res *res,
                               const realmrun_sage_section *sec, ref_counts *rc)
{
    char buf[256];
    for (size_t i = 0; i < sec->count; i++) {
        if (realmrun_sage_res_record_string(res, sec, i, 0, buf, sizeof(buf)) != REALMRUN_OK)
            continue;
        rc->named++;
        switch (realmrun_sage_res_classify(buf)) {
        case REALMRUN_SAGE_REF_BITMAP: rc->bitmap++; break;
        case REALMRUN_SAGE_REF_WIDGET: rc->widget++; break;
        default:                       rc->other++;  break;
        }
    }
}

static int dump_file(const char *path)
{
    unsigned char *data = NULL;
    size_t len = 0;
    if (read_whole_file(path, &data, &len) != 0) {
        fprintf(stderr, "realmrun-res: cannot read '%s'\n", path);
        return 1;
    }

    realmrun_sage_res res;
    realmrun_err e = realmrun_sage_res_parse(data, len, &res);
    printf("%s:\n", path);
    if (e != REALMRUN_OK) {
        printf("  (error: %s)\n", realmrun_strerror(e));
        free(data);
        return 1;
    }

    printf("  header: %zu B file, version=%u, fonts=%u, fontDirBytes=%u\n",
           len, res.version, res.font_count, res.font_dir_bytes);

    printf("  fonts:\n");
    for (uint32_t i = 0; i < res.font_count; i++) {
        const realmrun_sage_font *f = &res.fonts[i];
        printf("    [%u] id=%u size=%u tag=0x%08x face=\"%s\"\n",
               i, f->id, f->size, f->tag, f->face);
    }

    printf("  sections: %zu\n", res.section_count);
    ref_counts total = {0, 0, 0, 0};
    for (size_t s = 0; s < res.section_count; s++) {
        const realmrun_sage_section *sec = &res.sections[s];
        ref_counts rc = {0, 0, 0, 0};
        count_section_refs(&res, sec, &rc);
        total.bitmap += rc.bitmap;
        total.widget += rc.widget;
        total.other += rc.other;
        total.named += rc.named;
        printf("    #%zu recsize=%u count=%u @0x%zx  refs: bitmap=%zu widget=%zu other=%zu\n",
               s, sec->recsize, sec->count, sec->header_off,
               rc.bitmap, rc.widget, rc.other);
    }

    printf("  section refs total: bitmap=%zu widget=%zu other=%zu (named records=%zu)\n",
           total.bitmap, total.widget, total.other, total.named);

    /* Opaque tail: count the string-pool entries without interpreting them. */
    size_t tail_len = 0;
    const uint8_t *tail = realmrun_sage_res_tail(&res, &tail_len);
    size_t tail_strings = realmrun_sage_res_scan_strings(tail, tail_len, 0, NULL, NULL);
    printf("  tail: %zu B at 0x%zx (opaque; %zu NUL-terminated strings >= %d chars)\n",
           tail_len, res.tail_off, tail_strings, REALMRUN_SAGE_MIN_STRING);

    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: realmrun-res FILE...\n");
        fprintf(stderr, "  decodes SAGE [SAGE40] .RES UI resource files\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++)
        if (dump_file(argv[i]) != 0) rc = 1;
    return rc;
}
