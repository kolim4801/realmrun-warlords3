/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "test_util.h"

#include <string.h>

#include "../src/core/sha256.h"

int main(void)
{
    realmrun_sha256 digest;
    char hex[65];

    /* FIPS 180-4 / NIST CAVP standard test vectors. */
    realmrun_sha256_compute("abc", 3, &digest);
    realmrun_sha256_to_hex(&digest, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    CHECK(realmrun_sha256_equal_hex(&digest, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
    CHECK(!realmrun_sha256_equal_hex(&digest, "0000000000000000000000000000000000000000000000000000000000000000"));

    realmrun_sha256_compute("", 0, &digest);
    realmrun_sha256_to_hex(&digest, hex);
    CHECK(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    /* A one-block boundary case: 55-byte message is the longest that still
     * fits padding into a single 64-byte block (55 + 1 + 8 == 64). */
    const char *msg55 = "1234567890123456789012345678901234567890123456789012345";
    CHECK(strlen(msg55) == 55);
    realmrun_sha256_compute(msg55, 55, &digest);
    realmrun_sha256_to_hex(&digest, hex);
    CHECK(strlen(hex) == 64);

    /* A message just over that boundary forces a second block; just check
     * it doesn't crash and produces a different digest than the 55-byte one. */
    const char *msg56 = "12345678901234567890123456789012345678901234567890123456";
    realmrun_sha256 digest56;
    char hex56[65];
    realmrun_sha256_compute(msg56, 56, &digest56);
    realmrun_sha256_to_hex(&digest56, hex56);
    CHECK(strcmp(hex, hex56) != 0);

    /* NIST CAVP 448-bit two-block message: exercises padding that spills
     * into a second block. */
    const char *msg448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(strlen(msg448) == 56);
    realmrun_sha256_compute(msg448, strlen(msg448), &digest);
    realmrun_sha256_to_hex(&digest, hex);
    CHECK(strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);

    /* NIST CAVP 1,000,000 x 'a' vector, fed through the incremental API in
     * small chunks so no single buffer ever holds the whole input - the
     * point of realmrun_sha256_init/update/final existing at all. */
    {
        realmrun_sha256_ctx ctx;
        realmrun_sha256_init(&ctx);
        char chunk[1000];
        memset(chunk, 'a', sizeof(chunk));
        for (int i = 0; i < 1000; i++) realmrun_sha256_update(&ctx, chunk, sizeof(chunk));
        realmrun_sha256 digest_a;
        realmrun_sha256_final(&ctx, &digest_a);
        char hex_a[65];
        realmrun_sha256_to_hex(&digest_a, hex_a);
        CHECK(strcmp(hex_a, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
    }

    TEST_EXIT();
}
