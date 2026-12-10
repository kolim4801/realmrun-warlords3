/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/error.h"
#include "../src/core/manifest.h"
#include "../src/core/vfs.h"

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

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: realmrun-manifest-check DATA_ROOT MANIFEST\n");
        return 1;
    }
    const char *data_root = argv[1];
    const char *manifest_path = argv[2];

    realmrun_vfs *vfs;
    realmrun_err err = realmrun_vfs_open(&vfs, data_root, NULL, NULL);
    if (err != REALMRUN_OK) {
        fprintf(stderr, "realmrun-manifest-check: cannot open data root '%s': %s\n", data_root,
                realmrun_strerror(err));
        return 1;
    }

    char *text;
    size_t len;
    if (read_whole_file(manifest_path, &text, &len) != 0) {
        fprintf(stderr, "realmrun-manifest-check: cannot read manifest '%s'\n", manifest_path);
        realmrun_vfs_close(vfs);
        return 1;
    }

    realmrun_manifest manifest;
    int error_line;
    err = realmrun_manifest_parse(text, len, &manifest, &error_line);
    free(text);
    if (err != REALMRUN_OK) {
        fprintf(stderr, "realmrun-manifest-check: manifest parse error at line %d: %s\n", error_line,
                realmrun_strerror(err));
        realmrun_vfs_close(vfs);
        return 1;
    }

    realmrun_manifest_check_result result;
    err = realmrun_manifest_check(&manifest, vfs, &result);
    realmrun_manifest_free(&manifest);
    realmrun_vfs_close(vfs);
    if (err != REALMRUN_OK) {
        fprintf(stderr, "realmrun-manifest-check: check failed: %s\n", realmrun_strerror(err));
        return 1;
    }

    for (size_t i = 0; i < result.missing_count; i++) printf("missing: %s\n", result.missing[i]);
    for (size_t i = 0; i < result.mismatched_count; i++) printf("mismatch: %s\n", result.mismatched[i]);

    int ok = (result.missing_count == 0 && result.mismatched_count == 0);
    realmrun_manifest_check_result_free(&result);
    return ok ? 0 : 1;
}
