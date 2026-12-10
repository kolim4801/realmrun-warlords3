/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_WIN_PATH_H
#define REALMRUN_WIN_PATH_H

#include <errno.h>
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>

#define RR_WIN_LONG_PATH_CAP 32768

static inline int rr_mkdir_separator(wchar_t c)
{
    return c == L'/' || c == L'\\';
}

static inline int rr_win_to_wide(const char *path, wchar_t *out, int cap)
{
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, out, cap);
}

static inline int rr_win_from_wide(const wchar_t *path, char *out, int cap)
{
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1,
                               out, cap, NULL, NULL);
}

/* Find the first component after the drive or UNC share root. */
static inline wchar_t *rr_win_first_component(wchar_t *path)
{
    wchar_t *p = path;
    int unc = 0;
    if (wcsncmp(p, L"\\\\?\\", 4) == 0) {
        p += 4;
        if (_wcsnicmp(p, L"UNC\\", 4) == 0) {
            p += 4;
            unc = 1;
        }
    } else if (wcsncmp(p, L"\\\\", 2) == 0) {
        p += 2;
        unc = 1;
    }

    if (unc) {
        for (int i = 0; i < 2; i++) {
            if (!*p || rr_mkdir_separator(*p)) return NULL;
            while (*p && !rr_mkdir_separator(*p)) p++;
            while (rr_mkdir_separator(*p)) p++;
        }
    } else {
        if (!((p[0] >= L'A' && p[0] <= L'Z') ||
              (p[0] >= L'a' && p[0] <= L'z')) ||
            p[1] != L':' || !rr_mkdir_separator(p[2]))
            return NULL;
        p += 3;
        while (rr_mkdir_separator(*p)) p++;
    }
    return p;
}

static inline DWORD rr_win_absolute_path(const wchar_t *path, wchar_t *out, DWORD cap)
{
    if (!path || !*path || !cap) {
        errno = EINVAL;
        return 0;
    }

    DWORD len = GetFullPathNameW(path, cap, out, NULL);
    if (!len || len >= cap) {
        errno = len >= cap ? ENAMETOOLONG : EINVAL;
        return 0;
    }
    if (!rr_win_first_component(out) || wcsncmp(out, L"\\\\.\\", 4) == 0) {
        errno = EINVAL;
        return 0;
    }
    if (wcsncmp(out, L"\\\\?\\", 4) == 0) return len;

    /* Prefix the normalized absolute path for Win32 long-path APIs. */
    int unc = wcsncmp(out, L"\\\\", 2) == 0;
    DWORD extra = unc ? 6 : 4;
    if (cap - len <= extra) {
        errno = ENAMETOOLONG;
        return 0;
    }
    if (unc) {
        wmemmove(out + 8, out + 2, len - 1);
        wmemcpy(out, L"\\\\?\\UNC\\", 8);
    } else {
        wmemmove(out + 4, out, len + 1);
        wmemcpy(out, L"\\\\?\\", 4);
    }
    return len + extra;
}

static inline DWORD rr_win_full_path(const char *path, wchar_t *out, DWORD cap)
{
    if (!path || !*path) {
        errno = EINVAL;
        return 0;
    }

    int count = rr_win_to_wide(path, NULL, 0);
    if (!count || count > RR_WIN_LONG_PATH_CAP) {
        errno = count ? ENAMETOOLONG : EINVAL;
        return 0;
    }
    wchar_t *input = malloc((size_t)count * sizeof(*input));
    if (!input) return 0;
    DWORD len = 0;
    if (rr_win_to_wide(path, input, count))
        len = rr_win_absolute_path(input, out, cap);
    else
        errno = EINVAL;
    free(input);
    return len;
}

#endif
