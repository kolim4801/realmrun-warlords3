/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_ERROR_H
#define REALMRUN_ERROR_H

typedef enum {
    REALMRUN_OK = 0,
    REALMRUN_E_NOT_FOUND,     /* path/file does not resolve */
    REALMRUN_E_IO,            /* filesystem read/write failure */
    REALMRUN_E_INVALID,       /* well-formed input violates the format */
    REALMRUN_E_TRUNCATED,     /* input ends before the format says it should */
    REALMRUN_E_OVERRUN,       /* decoded content would exceed its declared bounds */
    REALMRUN_E_UNSUPPORTED,   /* recognised but unimplemented variant */
    REALMRUN_E_NOMEM,
} realmrun_err;

const char *realmrun_strerror(realmrun_err err);

#endif
