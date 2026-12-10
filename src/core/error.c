/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "error.h"

const char *realmrun_strerror(realmrun_err err)
{
    switch (err) {
    case REALMRUN_OK:            return "ok";
    case REALMRUN_E_NOT_FOUND:   return "not found";
    case REALMRUN_E_IO:          return "I/O error";
    case REALMRUN_E_INVALID:     return "invalid data";
    case REALMRUN_E_TRUNCATED:   return "truncated input";
    case REALMRUN_E_OVERRUN:     return "decoded data overruns declared bounds";
    case REALMRUN_E_UNSUPPORTED: return "unsupported";
    case REALMRUN_E_NOMEM:       return "out of memory";
    default:                     return "unknown error";
    }
}
