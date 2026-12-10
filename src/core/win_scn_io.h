/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REALMRUN_WIN_SCN_IO_H
#define REALMRUN_WIN_SCN_IO_H

#ifdef _WIN32
#include "platform_mkdir.h"

enum { RR_WIN_PATH_CAP = 1200 };

static inline HANDLE rr_win_open_directory(const char *path, int create_leaf,
                                           wchar_t dir_w[RR_WIN_PATH_CAP])
{
    wchar_t full[RR_WIN_PATH_CAP];
    DWORD len = rr_win_full_path(path, full, RR_WIN_PATH_CAP);
    if (!len) return INVALID_HANDLE_VALUE;

    wchar_t *start = rr_win_first_component(full);
    if (!start) return INVALID_HANDLE_VALUE;
    for (wchar_t *p = start; p <= full + len; p++) {
        if (p == start || rr_mkdir_separator(p[-1]) ||
            (*p && !rr_mkdir_separator(*p)))
            continue;
        wchar_t separator = *p;
        *p = L'\0';
        DWORD attrs = GetFileAttributesW(full);
        *p = separator;
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            if (separator || !create_leaf) return INVALID_HANDLE_VALUE;
        } else if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
            return INVALID_HANDLE_VALUE;
        }
    }

    if (create_leaf && !CreateDirectoryW(full, NULL) &&
        GetLastError() != ERROR_ALREADY_EXISTS)
        return INVALID_HANDLE_VALUE;

    HANDLE dir_h;
    for (unsigned retries = 0;; retries++) {
        dir_h = CreateFileW(full, FILE_LIST_DIRECTORY | FILE_ADD_FILE | SYNCHRONIZE,
                            FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (dir_h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_SHARING_VIOLATION || retries == 500) return dir_h;
        Sleep(10);
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileInformationByHandle(dir_h, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        len = GetFinalPathNameByHandleW(dir_h, dir_w, RR_WIN_PATH_CAP, 0);
        if (len && len < RR_WIN_PATH_CAP) return dir_h;
    }
    CloseHandle(dir_h);
    return INVALID_HANDLE_VALUE;
}

static inline int rr_win_child_path(wchar_t path[RR_WIN_PATH_CAP],
                                    const wchar_t *dir_w, const wchar_t *name)
{
    const wchar_t *sep = dir_w[wcslen(dir_w) - 1] == L'\\' ? L"" : L"\\";
    int len = swprintf(path, RR_WIN_PATH_CAP, L"%ls%ls%ls", dir_w, sep, name);
    return len >= 0 && len < RR_WIN_PATH_CAP;
}

static inline int rr_win_verify_file(HANDLE file, const wchar_t *path)
{
    BY_HANDLE_FILE_INFORMATION info;
    wchar_t actual[RR_WIN_PATH_CAP];
    DWORD len = GetFinalPathNameByHandleW(file, actual, RR_WIN_PATH_CAP, 0);
    return len && len < RR_WIN_PATH_CAP && wcscmp(actual, path) == 0 &&
           GetFileInformationByHandle(file, &info) &&
           !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

static inline int rr_win_delete_handle(HANDLE file)
{
    FILE_DISPOSITION_INFO disposition = { TRUE };
    return SetFileInformationByHandle(file, FileDispositionInfo,
                                      &disposition, sizeof(disposition)) != 0;
}

/* The name is a single component obtained from the directory listing. */
static inline int rr_win_delete_file(const wchar_t *dir_w, const wchar_t *name)
{
    wchar_t path[RR_WIN_PATH_CAP];
    if (!rr_win_child_path(path, dir_w, name)) return 0;
    HANDLE file = CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    int ok = rr_win_verify_file(file, path) && rr_win_delete_handle(file);
    CloseHandle(file);
    return ok;
}

/* The caller keeps the directory pinned until the staged handle is closed. */
static inline HANDLE rr_win_stage_file(const wchar_t *dir_w,
                                       const unsigned char *buf, size_t len)
{
    static LONG serial;
    wchar_t temp[64], path[RR_WIN_PATH_CAP];
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 256; attempt++) {
        int n = swprintf(temp, 64, L".rr-tmp-%lu-%lu",
                         (unsigned long)GetCurrentProcessId(),
                         (unsigned long)(DWORD)InterlockedIncrement(&serial));
        if (n < 0 || !rr_win_child_path(path, dir_w, temp)) return INVALID_HANDLE_VALUE;
        file = CreateFileW(path, GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES,
                           0, NULL, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (file != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) return INVALID_HANDLE_VALUE;
    }
    if (file == INVALID_HANDLE_VALUE) return file;

    int ok = rr_win_verify_file(file, path);
    while (ok && len) {
        DWORD written;
        DWORD chunk = len > MAXDWORD ? MAXDWORD : (DWORD)len;
        ok = WriteFile(file, buf, chunk, &written, NULL) && written != 0;
        if (ok) {
            buf += written;
            len -= written;
        }
    }
    if (ok) return file;
    rr_win_delete_handle(file);
    CloseHandle(file);
    return INVALID_HANDLE_VALUE;
}

static inline int rr_win_publish_file(HANDLE file, HANDLE dir_h, const wchar_t *dir_w,
                                      const char *name)
{
    wchar_t name_w[32], path[RR_WIN_PATH_CAP];
    int chars = MultiByteToWideChar(CP_ACP, 0, name, -1, name_w, 32);
    if (chars <= 1 || wcspbrk(name_w, L"/\\:") ||
        wcscmp(name_w, L".") == 0 || wcscmp(name_w, L"..") == 0 ||
        !rr_win_child_path(path, dir_w, name_w))
        return 0;

    DWORD name_bytes = (DWORD)(wcslen(path) * sizeof(wchar_t));
    DWORD size = (DWORD)sizeof(FILE_RENAME_INFO) + name_bytes;
    FILE_RENAME_INFO *rename = calloc(1, size);
    if (!rename) return 0;
    rename->ReplaceIfExists = TRUE;
    rename->FileNameLength = name_bytes;
    memcpy(rename->FileName, path, name_bytes);
    wchar_t cur_dir_w[RR_WIN_PATH_CAP];
    DWORD len = GetFinalPathNameByHandleW(dir_h, cur_dir_w, RR_WIN_PATH_CAP, 0);
    int ok = len && len < RR_WIN_PATH_CAP && wcscmp(cur_dir_w, dir_w) == 0 &&
             SetFileInformationByHandle(file, FileRenameInfo, rename, size) != 0;
    free(rename);
    return ok;
}

static inline int rr_win_write_file(HANDLE dir_h, const wchar_t *dir_w,
                                    const char *name,
                                    const unsigned char *buf, size_t len)
{
    HANDLE file = rr_win_stage_file(dir_w, buf, len);
    if (file == INVALID_HANDLE_VALUE) return 0;
    int ok = rr_win_publish_file(file, dir_h, dir_w, name);
    if (!ok) rr_win_delete_handle(file);
    CloseHandle(file);
    return ok;
}
#endif

#endif
