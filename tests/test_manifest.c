/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* macOS hides mkdtemp under strict POSIX */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/manifest.h"
#include "../src/core/sha256.h"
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

static void hex_of(const char *content, char out_hex[65])
{
    realmrun_sha256 digest;
    realmrun_sha256_compute(content, strlen(content), &digest);
    realmrun_sha256_to_hex(&digest, out_hex);
}

int main(void)
{
    /* --- parsing: both line shapes, comments, kind token with '?', note --- */
    {
        char good_hex[65];
        hex_of("good content", good_hex);

        char manifest_text[2048];
        snprintf(manifest_text, sizeof(manifest_text),
                 "# comment line\n"
                 "# another comment\n"
                 "%s  army/sound1.wav                    base\n"
                 "%s  mods/frontier.rul                  mod? (needs re-check)\n"
                 "%s  missing/file.dat                   shim\n"
                 "%s  Mod Archive Name (ModDB, not active)\n",
                 good_hex, good_hex, good_hex, good_hex);

        realmrun_manifest m;
        int line = -1;
        realmrun_err err = realmrun_manifest_parse(manifest_text, strlen(manifest_text), &m, &line);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(m.count == 4);
            CHECK(strcmp(m.entries[0].name, "army/sound1.wav") == 0);
            CHECK(strcmp(m.entries[0].kind, "base") == 0);
            CHECK(m.entries[0].kind_uncertain == 0);
            CHECK(m.entries[0].note[0] == '\0');

            CHECK(strcmp(m.entries[1].name, "mods/frontier.rul") == 0);
            CHECK(strcmp(m.entries[1].kind, "mod") == 0);
            CHECK(m.entries[1].kind_uncertain == 1);
            CHECK(strcmp(m.entries[1].note, "needs re-check") == 0);

            CHECK(strcmp(m.entries[3].name, "Mod Archive Name") == 0);
            CHECK(m.entries[3].kind[0] == '\0');
            CHECK(strcmp(m.entries[3].note, "ModDB, not active") == 0);

            realmrun_manifest_free(&m);
        }
    }

    /* --- malformed: bad hash --- */
    {
        const char *text = "not-a-hash  file.txt  base\n";
        realmrun_manifest m;
        int line = -1;
        CHECK(realmrun_manifest_parse(text, strlen(text), &m, &line) == REALMRUN_E_INVALID);
        CHECK(line == 1);
    }

    /* --- a per-archive line with trailing spaces/tabs (and a CRLF) must
     * still parse as per-archive, not get misread as per-file because the
     * trailing run of whitespace looks like the hash/filename separator --- */
    {
        char hex[65];
        hex_of("x", hex);
        char text[256];
        snprintf(text, sizeof(text), "%s  Mod Archive Name (ModDB, not active)  \t\r\n", hex);
        realmrun_manifest m;
        int line = -1;
        realmrun_err err = realmrun_manifest_parse(text, strlen(text), &m, &line);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(m.count == 1);
            if (m.count == 1) {
                CHECK(strcmp(m.entries[0].name, "Mod Archive Name") == 0);
                CHECK(m.entries[0].kind[0] == '\0');
                CHECK(strcmp(m.entries[0].note, "ModDB, not active") == 0);
            }
            realmrun_manifest_free(&m);
        }
    }

    /* --- malformed: unknown kind token --- */
    {
        char hex[65];
        hex_of("x", hex);
        char text[256];
        snprintf(text, sizeof(text), "%s  file.txt  bogus\n", hex);
        realmrun_manifest m;
        int line = -1;
        CHECK(realmrun_manifest_parse(text, strlen(text), &m, &line) == REALMRUN_E_INVALID);
    }

    /* --- end-to-end check against a real (temp) VFS root: good / missing /
     * mismatch / extra(unlisted, not an error) / case-insensitive match --- */
    {
        char tmpl[] = "/tmp/realmrun-manifest-test-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (!root) { TEST_EXIT(); }

        char path[512];
        snprintf(path, sizeof(path), "%s/Army", root);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/Army/Sound1.WAV", root); /* mixed case on disk */
        write_file(path, "good content");

        snprintf(path, sizeof(path), "%s/mods", root);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/mods/frontier.rul", root);
        write_file(path, "actual rul content");

        snprintf(path, sizeof(path), "%s/extra.txt", root); /* unlisted: must not fail the check */
        write_file(path, "nobody references this");

        char good_hex[65];
        hex_of("good content", good_hex);

        char manifest_text[1024];
        snprintf(manifest_text, sizeof(manifest_text),
                 "%s  army/sound1.wav  base\n"              /* lowercase name, mixed-case file: must match */
                 "0000000000000000000000000000000000000000000000000000000000000000  mods/frontier.rul  mod\n"
                 "1111111111111111111111111111111111111111111111111111111111111111  missing/file.dat  shim\n",
                 good_hex);

        realmrun_manifest m;
        int line = -1;
        realmrun_err err = realmrun_manifest_parse(manifest_text, strlen(manifest_text), &m, &line);
        CHECK(err == REALMRUN_OK);

        realmrun_vfs *vfs;
        CHECK(realmrun_vfs_open(&vfs, root, NULL, NULL) == REALMRUN_OK);

        realmrun_manifest_check_result result;
        err = realmrun_manifest_check(&m, vfs, &result);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(result.missing_count == 1);
            if (result.missing_count == 1) CHECK(strcmp(result.missing[0], "missing/file.dat") == 0);
            CHECK(result.mismatched_count == 1);
            if (result.mismatched_count == 1)
                CHECK(strcmp(result.mismatched[0], "mods/frontier.rul") == 0);
            realmrun_manifest_check_result_free(&result);
        }

        realmrun_vfs_close(vfs);
        realmrun_manifest_free(&m);

        /* best-effort cleanup */
        snprintf(path, sizeof(path), "%s/Army/Sound1.WAV", root);
        remove(path);
        snprintf(path, sizeof(path), "%s/Army", root);
        remove(path);
        snprintf(path, sizeof(path), "%s/mods/frontier.rul", root);
        remove(path);
        snprintf(path, sizeof(path), "%s/mods", root);
        remove(path);
        snprintf(path, sizeof(path), "%s/extra.txt", root);
        remove(path);
        remove(root);
    }

    /* --- a per-archive row's free-text name is never resolved through the
     * VFS and must never count as missing, even though it isn't a
     * data-root path at all; the per-file row alongside it is still
     * checked normally --- */
    {
        char tmpl[] = "/tmp/realmrun-manifest-test-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL);
        if (!root) { TEST_EXIT(); }

        char path[512];
        snprintf(path, sizeof(path), "%s/sound1.wav", root);
        write_file(path, "good content");

        char good_hex[65];
        hex_of("good content", good_hex);

        char manifest_text[512];
        snprintf(manifest_text, sizeof(manifest_text),
                 "%s  sound1.wav  base\n"
                 "%s  Legacy Archive Pack (ModDB, superseded)\n",
                 good_hex, good_hex);

        realmrun_manifest m;
        int line = -1;
        realmrun_err err = realmrun_manifest_parse(manifest_text, strlen(manifest_text), &m, &line);
        CHECK(err == REALMRUN_OK);
        CHECK(m.count == 2);

        realmrun_vfs *vfs;
        CHECK(realmrun_vfs_open(&vfs, root, NULL, NULL) == REALMRUN_OK);

        realmrun_manifest_check_result result;
        err = realmrun_manifest_check(&m, vfs, &result);
        CHECK(err == REALMRUN_OK);
        if (err == REALMRUN_OK) {
            CHECK(result.missing_count == 0);
            CHECK(result.mismatched_count == 0);
            realmrun_manifest_check_result_free(&result);
        }

        realmrun_vfs_close(vfs);
        realmrun_manifest_free(&m);

        snprintf(path, sizeof(path), "%s/sound1.wav", root);
        remove(path);
        remove(root);
    }

    TEST_EXIT();
}
