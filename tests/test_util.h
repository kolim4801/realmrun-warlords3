/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_TEST_UTIL_H
#define REALMRUN_TEST_UTIL_H

#include <stdio.h>
#include <stdlib.h>

static int g_test_failures = 0;

#define CHECK(cond)                                                                        \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);        \
            g_test_failures++;                                                              \
        }                                                                                    \
    } while (0)

#define TEST_EXIT() return g_test_failures == 0 ? 0 : 1

#endif
