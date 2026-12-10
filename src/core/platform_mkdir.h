/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_PLATFORM_MKDIR_H
#define REALMRUN_PLATFORM_MKDIR_H

#ifdef _WIN32
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win_path.h"
#include <process.h>
#include <sddl.h>

static inline int rr_is_path_sep(char c)
{
    return c == '/' || c == '\\';
}

static inline wchar_t *rr_win_dup_utf8(const char *value)
{
    int count = rr_win_to_wide(value, NULL, 0);
    if (!count) {
        errno = EILSEQ;
        return NULL;
    }
    wchar_t *wide = malloc((size_t)count * sizeof(*wide));
    if (!wide) return NULL;
    if (!rr_win_to_wide(value, wide, count)) {
        free(wide);
        errno = EILSEQ;
        return NULL;
    }
    return wide;
}

static inline int rr_win_mkdir(const wchar_t *path, int mode)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, FALSE};
    if ((mode & 0077) == 0 &&
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;GA;;;OW)(A;OICI;GA;;;SY)", SDDL_REVISION_1,
            &sa.lpSecurityDescriptor, NULL)) {
        errno = EIO;
        return -1;
    }
    BOOL ok = CreateDirectoryW(path, sa.lpSecurityDescriptor ? &sa : NULL);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
    if (ok) return 0;
    switch (error) {
    case ERROR_ALREADY_EXISTS: errno = EEXIST; break;
    case ERROR_ACCESS_DENIED: errno = EACCES; break;
    case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
    default: errno = EIO; break;
    }
    return -1;
}

static inline int realmrun_mkdir(const char *path, int mode)
{
    wchar_t *wide = rr_win_dup_utf8(path);
    if (!wide) return -1;
    int status = rr_win_mkdir(wide, mode);
    free(wide);
    return status;
}

static inline int rr_mkdir_tree(const char *path, int mode, int include_leaf)
{
    if (!path || !*path) {
        errno = EINVAL;
        return -1;
    }
    wchar_t *copy = rr_win_dup_utf8(path);
    if (!copy) return -1;
    wchar_t *p = rr_win_first_component(copy);
    if (!p) p = copy + (copy[1] == L':' ? 2 : 0);
    while (rr_mkdir_separator(*p)) p++;

    int status = 0;
    if (!*p) {
        DWORD attrs = GetFileAttributesW(copy);
        if (attrs == INVALID_FILE_ATTRIBUTES) { errno = ENOENT; status = -1; }
        else if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) { errno = ENOTDIR; status = -1; }
    }
    while (*p) {
        while (*p && !rr_mkdir_separator(*p)) p++;
        wchar_t *next = p;
        while (rr_mkdir_separator(*next)) next++;
        wchar_t separator = *p;
        if (!include_leaf && !*next) break;

        *p = 0;
        status = rr_win_mkdir(copy, mode);
        if (status != 0 && errno == EEXIST) {
            DWORD attrs = GetFileAttributesW(copy);
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                errno = ENOENT;
                status = -1;
            } else if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                errno = ENOTDIR;
                status = -1;
            } else {
                status = 0;
            }
        }
        if (status != 0) break;
        *p = separator;
        p = next;
    }
    free(copy);
    return status;
}

static inline int rr_mkdir_p(const char *path, int mode)
{
    return rr_mkdir_tree(path, mode, 1);
}

static inline const char *rr_save_basename(const char *path)
{
    const char *basename = path;
    for (const char *p = path; *p; p++)
        if (rr_is_path_sep(*p)) basename = p + 1;
    if (basename == path &&
        ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':')
        basename += 2;
    return basename;
}

static inline int rr_format_save_temp(char *out, size_t cap, const char *path,
                                      long pid, unsigned id)
{
    size_t parent_len = (size_t)(rr_save_basename(path) - path);
    if (parent_len >= cap || parent_len > INT_MAX) return 0;
    int len = snprintf(out, cap, "%.*s.rr-tmp-%ld-%u", (int)parent_len, path, pid, id);
    return len >= 0 && (size_t)len < cap;
}

/* Both arguments start at the basename, after any directory or drive prefix. */
static inline int rr_same_win_basename(const char *a, const char *b)
{
    size_t an = strlen(a);
    size_t bn = strlen(b);
    while (an && (a[an - 1] == '.' || a[an - 1] == ' ')) an--;
    while (bn && (b[bn - 1] == '.' || b[bn - 1] == ' ')) bn--;
    return an == bn && _strnicmp(a, b, an) == 0;
}

static inline int realmrun_write_file_atomic(const char *path, const void *data, size_t len)
{
    static _Atomic unsigned seq;
    const unsigned char *bytes = data;
    long pid = (long)_getpid();
    if (!*rr_save_basename(path)) {
        errno = EINVAL;
        return -1;
    }

    wchar_t *wdst = rr_win_dup_utf8(path);
    if (!wdst) return -1;
    DWORD cap = GetFullPathNameW(wdst, 0, NULL, NULL);
    if (!cap || cap > RR_WIN_LONG_PATH_CAP) {
        free(wdst);
        errno = cap ? ENAMETOOLONG : EIO;
        return -1;
    }
    wchar_t *wdst_full = malloc((size_t)cap * sizeof *wdst_full);
    if (!wdst_full) {
        free(wdst);
        return -1;
    }
    DWORD dst_len = GetFullPathNameW(wdst, cap, wdst_full, NULL);
    free(wdst);
    int error = EIO;
    wchar_t *wtmp = NULL;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, FALSE};
    if (!dst_len || dst_len >= cap) goto win_done;

    const wchar_t *dst_name = wdst_full;
    for (const wchar_t *p = wdst_full; *p; p++)
        if (*p == L'\\' || *p == L'/') dst_name = p + 1;
    if (dst_name == wdst_full || !*dst_name) {
        error = EINVAL;
        goto win_done;
    }
    size_t parent_len = (size_t)(dst_name - wdst_full);
    size_t name_len = dst_len - parent_len;
    while (name_len && (dst_name[name_len - 1] == L'.' || dst_name[name_len - 1] == L' '))
        name_len--;
    wchar_t suffix[64];
    wtmp = malloc((parent_len + sizeof suffix / sizeof *suffix) * sizeof *wtmp);
    if (!wtmp) {
        error = ENOMEM;
        goto win_done;
    }
    wmemcpy(wtmp, wdst_full, parent_len);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;OW)(A;;GA;;;SY)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, NULL))
        goto win_done;

    HANDLE h;
    for (;;) {
        unsigned id = atomic_fetch_add_explicit(&seq, 1, memory_order_relaxed);
        int suffix_len = swprintf(suffix, sizeof suffix / sizeof *suffix, L".rr-tmp-%ld-%u", pid, id);
        if (suffix_len < 0 || parent_len + (size_t)suffix_len >= RR_WIN_LONG_PATH_CAP) {
            error = ENAMETOOLONG;
            goto win_done;
        }
        if ((size_t)suffix_len == name_len &&
            CompareStringOrdinal(suffix, suffix_len, dst_name, (int)name_len, TRUE) == CSTR_EQUAL)
            continue;
        wmemcpy(wtmp + parent_len, suffix, (size_t)suffix_len + 1);
        h = CreateFileW(wtmp, GENERIC_WRITE | DELETE, 0, &sa, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        DWORD open_error = h == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        if (h != INVALID_HANDLE_VALUE) break;
        if (open_error != ERROR_FILE_EXISTS && open_error != ERROR_ALREADY_EXISTS)
            goto win_done;
    }

    while (len) {
        DWORD chunk = len > INT_MAX ? INT_MAX : (DWORD)len;
        DWORD written;
        if (!WriteFile(h, bytes, chunk, &written, NULL) || !written)
            break;
        bytes += written;
        len -= written;
    }
    if (len || !FlushFileBuffers(h)) {
        FILE_DISPOSITION_INFO disposition = {TRUE};
        if (SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof disposition)) {
            CloseHandle(h);
            goto win_done;
        }
        CloseHandle(h);
        goto win_remove;
    }
    if (!CloseHandle(h)) goto win_remove;

    for (int retries = 0; retries <= 10; retries++) {
        if (ReplaceFileW(wdst_full, wtmp, NULL,
                         REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS,
                         NULL, NULL)) {
            error = 0;
            goto win_done;
        }
        DWORD publish_error = GetLastError();
        if (publish_error == ERROR_FILE_NOT_FOUND) {
            if (MoveFileExW(wtmp, wdst_full, 0)) {
                error = 0;
                goto win_done;
            }
            publish_error = GetLastError();
            if (publish_error == ERROR_ALREADY_EXISTS) continue;
        }
        if (retries == 10 ||
            (publish_error != ERROR_SHARING_VIOLATION && publish_error != ERROR_ACCESS_DENIED))
            break;
        Sleep(10);
    }
win_remove:
    _wremove(wtmp);
win_done:
    if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
    free(wtmp);
    free(wdst_full);
    if (error) {
        errno = error;
        return -1;
    }
    return 0;
}

static inline FILE *realmrun_fopen(const char *path, const char *mode)
{
    wchar_t *wide = rr_win_dup_utf8(path);
    if (!wide) return NULL;
    wchar_t *wmode = rr_win_dup_utf8(mode);
    FILE *file = wmode ? _wfopen(wide, wmode) : NULL;
    free(wmode);
    free(wide);
    return file;
}

static inline int realmrun_remove(const char *path)
{
    wchar_t *wide = rr_win_dup_utf8(path);
    if (!wide) return -1;
    int status = _wremove(wide);
    free(wide);
    return status;
}

/* 1 on success, 0 for an absent or empty value, -1 if it cannot be copied. */
static inline int realmrun_getenv_utf8(const char *name, char *out, size_t cap)
{
    wchar_t *wname = rr_win_dup_utf8(name);
    if (!wname) return -1;
    DWORD count = GetEnvironmentVariableW(wname, NULL, 0);
    if (count <= 1) {
        free(wname);
        return 0;
    }
    wchar_t *value = malloc((size_t)count * sizeof(*value));
    if (!value) {
        free(wname);
        return -1;
    }
    DWORD len = GetEnvironmentVariableW(wname, value, count);
    int converted = len && len < count && out && cap &&
        rr_win_from_wide(value, out, cap > INT_MAX ? INT_MAX : (int)cap) > 0;
    free(value);
    free(wname);
    if (!len) return 0;
    return converted ? 1 : -1;
}
#else
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

static inline int rr_is_path_sep(char c) { return c == '/'; }


static inline int realmrun_mkdir(const char *path, int mode)
{
    return mkdir(path, (mode_t)mode);
}

static inline int rr_mkdir_tree(const char *path, int mode, int include_leaf)
{
    if (!path || !*path) {
        errno = EINVAL;
        return -1;
    }
    char *copy = malloc(strlen(path) + 1);
    if (!copy) return -1;
    strcpy(copy, path);
    char *p = copy;
    while (rr_is_path_sep(*p)) p++;

    int status = 0;
    while (*p) {
        while (*p && !rr_is_path_sep(*p)) p++;
        char *next = p;
        while (rr_is_path_sep(*next)) next++;
        char separator = *p;
        if (!include_leaf && !*next) break;

        *p = 0;
        status = realmrun_mkdir(copy, mode);
        if (status != 0) {
            int mkdir_errno = errno;
            struct stat st;
            if (stat(copy, &st) == 0 && S_ISDIR(st.st_mode))
                status = 0;
            else
                errno = mkdir_errno;
        }
        if (status != 0) break;
        *p = separator;
        p = next;
    }
    free(copy);
    return status;
}

static inline int rr_mkdir_p(const char *path, int mode)
{
    return rr_mkdir_tree(path, mode, 1);
}

#endif
#endif
