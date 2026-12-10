# SPDX-License-Identifier: GPL-3.0-or-later
# Synthetic test for the REALMRUN_SANITIZE option (PR #2 review finding):
# fails unless the ASan runtime is actually linked into -DBIN=<path>, i.e.
# the sanitize flags reached that specific executable and not just
# realmrun_core.
if(NOT DEFINED BIN)
    message(FATAL_ERROR "check_sanitized.cmake: -DBIN=<path> required")
endif()

file(STRINGS "${BIN}" matches REGEX "__asan_init" LIMIT_COUNT 1)
if(NOT matches)
    message(FATAL_ERROR "check_sanitized.cmake: ${BIN} has no ASan runtime symbol - REALMRUN_SANITIZE did not reach this binary")
endif()
