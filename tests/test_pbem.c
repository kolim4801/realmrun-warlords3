/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room PBEM (.rrpbem) container tests (Phase 4). */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && defined(_POSIX_C_SOURCE) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/pbem.h"
#include "test_util.h"

int main(void)
{
    const char *base_dir = getenv("TMPDIR") ? getenv("TMPDIR") : "/srv/storage/tmp";
    char tmpl[512];
    snprintf(tmpl, sizeof(tmpl), "%s/realmrun-pbem-XXXXXX", base_dir);
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) TEST_EXIT();

    char p_pass[600], p_nopass[600];
    snprintf(p_pass, sizeof(p_pass), "%s/turn7.rrpbem", dir);
    snprintf(p_nopass, sizeof(p_nopass), "%s/turn8.rrpbem", dir);

    uint8_t rrsv[128];
    memcpy(rrsv, "RRSV", 4);
    for (size_t i = 4; i < sizeof(rrsv); i++)
        rrsv[i] = (uint8_t)(i * 19u + 3u);

    realmrun_pbem_meta meta;
    memset(&meta, 0, sizeof(meta));
    meta.turn = 7;
    meta.next_side = 3;
    meta.side_count = 4;
    snprintf(meta.scenario, sizeof(meta.scenario), "BORDER");
    snprintf(meta.player_name, sizeof(meta.player_name), "Sirius");

    /* 1. Write password-protected .rrpbem + peek header */
    CHECK(realmrun_pbem_write_file(p_pass, &meta, "swordfish", rrsv, sizeof(rrsv)) == REALMRUN_OK);

    realmrun_pbem_meta peek;
    CHECK(realmrun_pbem_peek_file(p_pass, &peek) == REALMRUN_OK);
    CHECK(peek.turn == 7 && peek.next_side == 3 && peek.side_count == 4);
    CHECK(peek.has_password == 1);
    CHECK(strcmp(peek.scenario, "BORDER") == 0);
    CHECK(strcmp(peek.player_name, "Sirius") == 0);
    CHECK(peek.payload_len == sizeof(rrsv));

    /* 2. Wrong password rejected distinctly via out_auth_failed */
    uint8_t *out = NULL;
    size_t out_len = 0;
    int auth_fail = 0;
    CHECK(realmrun_pbem_read_file(p_pass, "wrongpass", &peek, &out, &out_len, &auth_fail) == REALMRUN_E_INVALID);
    CHECK(auth_fail == 1 && out == NULL);

    /* 3. Correct password restores byte-identical RRSV payload */
    CHECK(realmrun_pbem_read_file(p_pass, "swordfish", &peek, &out, &out_len, &auth_fail) == REALMRUN_OK);
    CHECK(auth_fail == 0 && out_len == sizeof(rrsv) && out != NULL);
    if (out && out_len == sizeof(rrsv))
        CHECK(memcmp(out, rrsv, sizeof(rrsv)) == 0);
    free(out);

    /* 4. Corrupted payload byte fails SHA-256 integrity check */
    FILE *fp = fopen(p_pass, "r+b");
    CHECK(fp != NULL);
    if (fp) {
        fseek(fp, (long)REALMRUN_PBEM_HEADER_BYTES + 12, SEEK_SET);
        int b = fgetc(fp);
        fseek(fp, (long)REALMRUN_PBEM_HEADER_BYTES + 12, SEEK_SET);
        fputc(b ^ 0xFF, fp);
        fclose(fp);
    }
    CHECK(realmrun_pbem_read_file(p_pass, "swordfish", &peek, &out, &out_len, &auth_fail) == REALMRUN_E_INVALID);
    CHECK(auth_fail == 0 && out == NULL);

    /* 5. Passwordless .rrpbem round-trip */
    meta.turn = 8;
    CHECK(realmrun_pbem_write_file(p_nopass, &meta, NULL, rrsv, sizeof(rrsv)) == REALMRUN_OK);
    CHECK(realmrun_pbem_peek_file(p_nopass, &peek) == REALMRUN_OK);
    CHECK(peek.has_password == 0 && peek.turn == 8);
    CHECK(realmrun_pbem_read_file(p_nopass, NULL, &peek, &out, &out_len, &auth_fail) == REALMRUN_OK);
    CHECK(out_len == sizeof(rrsv) && out != NULL && memcmp(out, rrsv, sizeof(rrsv)) == 0);
    free(out);

    unlink(p_pass);
    unlink(p_nopass);
    rmdir(dir);
    TEST_EXIT();
}
