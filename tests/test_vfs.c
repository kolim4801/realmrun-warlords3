/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/vfs.h"

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "test fixture setup failed: %s\n", path);
        exit(2);
    }
    fwrite(content, 1, strlen(content), f);
    fclose(f);
}

static int read_matches(const realmrun_vfs *vfs, const char *request, const char *expected)
{
    unsigned char *data;
    size_t len;
    if (realmrun_vfs_read_file(vfs, request, &data, &len) != REALMRUN_OK) return 0;
    int ok = (len == strlen(expected) && memcmp(data, expected, len) == 0);
    free(data);
    return ok;
}

int main(void)
{
    /* --- base root + mod overlay, mixed-case tree, backslash paths --- */
    {
        char base_tmpl[] = "/tmp/realmrun-vfs-base-XXXXXX";
        char overlay_tmpl[] = "/tmp/realmrun-vfs-overlay-XXXXXX";
        char *base_root = mkdtemp(base_tmpl);
        char *overlay_root = mkdtemp(overlay_tmpl);
        CHECK(base_root && overlay_root);

        char path[512];
        snprintf(path, sizeof(path), "%s/ARMY", base_root);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/ARMY/StdCast0.PCX", base_root);
        write_file(path, "base-std0");

        snprintf(path, sizeof(path), "%s/Ereg", base_root);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/Ereg/sub", base_root);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/Ereg/sub/File.txt", base_root);
        write_file(path, "nested");

        snprintf(path, sizeof(path), "%s/ARMY", overlay_root);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/ARMY/StdCast0.PCX", overlay_root);
        write_file(path, "overlay-std0"); /* shadows the base copy */

        snprintf(path, sizeof(path), "%s/ONLYOVERLAY.txt", overlay_root);
        write_file(path, "only-overlay");

        realmrun_vfs *vfs;
        size_t collisions = 999;
        realmrun_err err = realmrun_vfs_open(&vfs, base_root, overlay_root, &collisions);
        CHECK(err == REALMRUN_OK);
        CHECK(collisions == 0);

        if (err == REALMRUN_OK) {
            CHECK(read_matches(vfs, "army/stdcast0.pcx", "overlay-std0")); /* overlay wins, case-insensitive */
            CHECK(read_matches(vfs, "ARMY\\StdCast0.PCX", "overlay-std0")); /* backslash form, same file */
            CHECK(read_matches(vfs, "ereg/sub/file.txt", "nested"));        /* base-only, nested */
            CHECK(read_matches(vfs, "onlyoverlay.txt", "only-overlay"));    /* overlay-only */

            unsigned char *data;
            size_t len;
            CHECK(realmrun_vfs_read_file(vfs, "no/such/file", &data, &len) == REALMRUN_E_NOT_FOUND);

            char resolved[512];
            CHECK(realmrun_vfs_resolve(vfs, "army/stdcast0.pcx", resolved, sizeof(resolved)) ==
                  REALMRUN_OK);
            CHECK(strstr(resolved, overlay_root) == resolved); /* resolves inside the overlay root */

            CHECK(realmrun_vfs_read_file(vfs, "ereg/sub", &data, &len) == REALMRUN_E_NOT_FOUND);

            /* Replace an indexed file so the read reaches the POSIX handle check. */
            snprintf(path, sizeof(path), "%s/ONLYOVERLAY.txt", overlay_root);
            CHECK(unlink(path) == 0);
            CHECK(mkdir(path, 0755) == 0);
            data = NULL;
            len = 0;
            CHECK(realmrun_vfs_read_file(vfs, "onlyoverlay.txt", &data, &len) == REALMRUN_E_IO);
            CHECK(data == NULL && len == 0);
            free(data);

            realmrun_vfs_close(vfs);
        }

        snprintf(path, sizeof(path), "%s/ARMY/StdCast0.PCX", overlay_root);
        remove(path);
        snprintf(path, sizeof(path), "%s/ARMY", overlay_root);
        remove(path);
        snprintf(path, sizeof(path), "%s/ONLYOVERLAY.txt", overlay_root);
        remove(path);
        remove(overlay_root);

        snprintf(path, sizeof(path), "%s/ARMY/StdCast0.PCX", base_root);
        remove(path);
        snprintf(path, sizeof(path), "%s/ARMY", base_root);
        remove(path);
        snprintf(path, sizeof(path), "%s/Ereg/sub/File.txt", base_root);
        remove(path);
        snprintf(path, sizeof(path), "%s/Ereg/sub", base_root);
        remove(path);
        snprintf(path, sizeof(path), "%s/Ereg", base_root);
        remove(path);
        remove(base_root);
    }

    /* --- case-only collision: deterministic, reported via the open() return --- */
    {
        char tmpl[] = "/tmp/realmrun-vfs-collide-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);

        char path[512];
        snprintf(path, sizeof(path), "%s/Foo.TXT", root);
        write_file(path, "winner"); /* lexicographically smaller actual-case path */
        snprintf(path, sizeof(path), "%s/foo.txt", root);
        write_file(path, "loser");

        /* Case-insensitive host filesystems (macOS APFS/HFS+ default, NTFS)
         * cannot hold both names: the second write lands in the first file.
         * Probe for that and skip the collision checks there. */
        struct stat st_a, st_b;
        char path_a[512];
        snprintf(path_a, sizeof(path_a), "%s/Foo.TXT", root);
        int case_sensitive_fs = stat(path_a, &st_a) == 0 && stat(path, &st_b) == 0 &&
                                st_a.st_ino != st_b.st_ino;
        if (!case_sensitive_fs)
            fprintf(stderr, "note: case-insensitive host filesystem, collision test skipped\n");

        realmrun_vfs *vfs;
        size_t collisions = 0;
        realmrun_err err = realmrun_vfs_open(&vfs, root, NULL, &collisions);
        CHECK(err == REALMRUN_OK);
        if (case_sensitive_fs) CHECK(collisions == 1);

        if (err == REALMRUN_OK && case_sensitive_fs) {
            CHECK(read_matches(vfs, "foo.txt", "winner"));
            /* repeat to confirm determinism, not filesystem-order luck */
            CHECK(read_matches(vfs, "FOO.TXT", "winner"));
            realmrun_vfs_close(vfs);
        }

        snprintf(path, sizeof(path), "%s/Foo.TXT", root);
        remove(path);
        snprintf(path, sizeof(path), "%s/foo.txt", root);
        remove(path);
        remove(root);
    }

    /* --- error: opening a non-existent root --- */
    {
        realmrun_vfs *vfs;
        realmrun_err err = realmrun_vfs_open(&vfs, "/no/such/realmrun/root/dir", NULL, NULL);
        CHECK(err != REALMRUN_OK);
    }

    /* --- save dir: $XDG_DATA_HOME/realmrun, created on demand --- */
    {
        char tmpl[] = "/tmp/realmrun-vfs-xdg-XXXXXX";
        char *xdg_root = mkdtemp(tmpl);
        CHECK(xdg_root != NULL);
        setenv("XDG_DATA_HOME", xdg_root, 1);

        char out[512];
        realmrun_err err = realmrun_vfs_save_dir(out, sizeof(out));
        CHECK(err == REALMRUN_OK);

        char expected[512];
        snprintf(expected, sizeof(expected), "%s/realmrun", xdg_root);
        CHECK(strcmp(out, expected) == 0);

        struct stat st;
        CHECK(stat(out, &st) == 0 && S_ISDIR(st.st_mode));

        remove(out);
        remove(xdg_root);
        unsetenv("XDG_DATA_HOME");
    }

    TEST_EXIT();
}
