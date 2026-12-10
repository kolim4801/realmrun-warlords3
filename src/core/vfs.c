/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "vfs.h"

#include <ctype.h>
#ifndef _WIN32
#include <dirent.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform_mkdir.h"
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

typedef struct {
    char *lower_path;  /* lowercase, '/'-separated, relative to its root */
    char *actual_path; /* real case, '/'-separated, relative to its root */
} vfs_index_entry;

typedef struct {
    char *root;
    vfs_index_entry *entries;
    size_t count;
} vfs_index;

struct realmrun_vfs {
    vfs_index base;
    vfs_index overlay;
    int has_overlay;
};

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

#ifdef _WIN32
static void replace_path_sep(char *path, char from, char to)
{
    for (char *p = path; *p; p++) {
        if (*p == from) *p = to;
    }
}
#endif

static char *join_path(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    int need_sep = la > 0 && !rr_is_path_sep(a[la - 1]);
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    char *out = malloc(la + (need_sep ? 1 : 0) + lb + 1);
    if (!out) return NULL;
    memcpy(out, a, la);
    size_t pos = la;
    if (need_sep) out[pos++] = sep;
    memcpy(out + pos, b, lb + 1);
#ifdef _WIN32
    if (strncmp(out, "\\\\?\\", 4) == 0)
        replace_path_sep(out + 4, '/', '\\');
#endif
    return out;
}

typedef struct {
    vfs_index_entry *entries;
    size_t count;
    size_t cap;
} grow_array;

static int grow_array_push(grow_array *ga, char *lower, char *actual)
{
    if (ga->count == ga->cap) {
        size_t new_cap = ga->cap ? ga->cap * 2 : 64;
        vfs_index_entry *n = realloc(ga->entries, new_cap * sizeof(*n));
        if (!n) return -1;
        ga->entries = n;
        ga->cap = new_cap;
    }
    ga->entries[ga->count].lower_path = lower;
    ga->entries[ga->count].actual_path = actual;
    ga->count++;
    return 0;
}

static char *lowercase_copy(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (!p) return NULL;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        p[i] = (char)tolower(c);
    }
    return p;
}

#ifdef _WIN32
typedef struct {
    char *dir;
    char *rel;
    int reparse;
} walk_entry;

typedef struct {
    walk_entry *entries;
    size_t count;
    size_t cap;
} walk_worklist;

typedef struct {
    DWORD volume;
    DWORD high;
    DWORD low;
} walk_dir_id;

static void *walk_grow(void *entries, size_t *cap, size_t size)
{
    size_t next = *cap ? *cap * 2 : 16;
    if (next < *cap || next > SIZE_MAX / size) return NULL;
    void *grown = realloc(entries, next * size);
    if (grown) *cap = next;
    return grown;
}

static int walk_push(walk_worklist *work, char *dir, char *rel, int reparse)
{
    if (work->count == work->cap) {
        walk_entry *entries = walk_grow(work->entries, &work->cap, sizeof(*entries));
        if (!entries) return 0;
        work->entries = entries;
    }
    work->entries[work->count++] = (walk_entry){dir, rel, reparse};
    return 1;
}

static HANDLE walk_open(const wchar_t *path)
{
    return CreateFileW(path, 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static int walk_inside_root(HANDLE handle, wchar_t *target_canon,
                            const wchar_t *root_canon, DWORD root_len)
{
    DWORD len = GetFinalPathNameByHandleW(handle, target_canon,
                                         RR_WIN_LONG_PATH_CAP, FILE_NAME_NORMALIZED);
    return len >= root_len && len < RR_WIN_LONG_PATH_CAP &&
           _wcsnicmp(root_canon, target_canon, root_len) == 0 &&
           (target_canon[root_len] == L'\0' || target_canon[root_len] == L'\\');
}

static realmrun_err walk_scan(wchar_t *input, wchar_t *wfull, DWORD len, walk_entry entry,
                              const wchar_t *root_canon, DWORD root_len,
                              walk_worklist *work, grow_array *ga)
{
    int need_sep = !rr_mkdir_separator(wfull[len - 1]);
    if (len + need_sep + 2 > RR_WIN_LONG_PATH_CAP) return REALMRUN_E_IO;
    if (need_sep) wfull[len++] = L'\\';
    wfull[len] = L'*';
    wfull[len + 1] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE search = FindFirstFileW(wfull, &fd);
    if (search == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? REALMRUN_OK : REALMRUN_E_IO;

    realmrun_err err = REALMRUN_OK;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        char name[1024];
        if (!rr_win_from_wide(fd.cFileName, name, sizeof(name)))
            continue;
        int reparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                      (fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK ||
                       fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
        if (reparse) {
            size_t name_len = wcslen(fd.cFileName);
            if (name_len >= RR_WIN_LONG_PATH_CAP - len) continue;
            wmemcpy(wfull + len, fd.cFileName, name_len + 1);
            HANDLE target = walk_open(wfull);
            if (target == INVALID_HANDLE_VALUE) continue;
            int inside = walk_inside_root(target, input, root_canon, root_len);
            CloseHandle(target);
            if (!inside) continue;
        }
        char *rel = entry.rel ? join_path(entry.rel, name) : dup_str(name);
        if (!rel) {
            err = REALMRUN_E_NOMEM;
            break;
        }
        replace_path_sep(rel, '\\', '/');

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char *dir = join_path(entry.dir, name);
            if (dir && walk_push(work, dir, rel, reparse)) continue;
            free(dir);
        } else {
            char *lower = lowercase_copy(rel);
            if (lower && grow_array_push(ga, lower, rel) == 0) continue;
            free(lower);
        }
        free(rel);
        err = REALMRUN_E_NOMEM;
        break;
    } while (FindNextFileW(search, &fd));

    if (err == REALMRUN_OK && GetLastError() != ERROR_NO_MORE_FILES)
        err = REALMRUN_E_IO;
    FindClose(search);
    return err;
}

static realmrun_err walk_visit(wchar_t *input, wchar_t *wfull, walk_entry entry,
                               const wchar_t *root_canon, DWORD root_len,
                               walk_worklist *work, walk_dir_id **visited,
                               size_t *count, size_t *cap, grow_array *ga)
{
    if (!rr_win_to_wide(entry.dir, input, RR_WIN_LONG_PATH_CAP)) return REALMRUN_E_IO;
    DWORD len = rr_win_absolute_path(input, wfull, RR_WIN_LONG_PATH_CAP);
    if (!len) return REALMRUN_E_IO;
    HANDLE handle = walk_open(wfull);
    if (handle == INVALID_HANDLE_VALUE)
        return entry.reparse ? REALMRUN_OK : REALMRUN_E_IO;
    if (entry.reparse && !walk_inside_root(handle, input, root_canon, root_len)) {
        CloseHandle(handle);
        return REALMRUN_OK;
    }

    BY_HANDLE_FILE_INFORMATION info;
    BOOL have_id = GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    if (!have_id) return REALMRUN_E_IO;

    for (size_t i = 0; i < *count; i++) {
        walk_dir_id id = (*visited)[i];
        if (id.volume == info.dwVolumeSerialNumber && id.high == info.nFileIndexHigh &&
            id.low == info.nFileIndexLow)
            return REALMRUN_OK;
    }

    if (*count == *cap) {
        walk_dir_id *grown = walk_grow(*visited, cap, sizeof(*grown));
        if (!grown) return REALMRUN_E_NOMEM;
        *visited = grown;
    }
    /* Pop the ID after its children so sibling aliases are indexed too. */
    if (!walk_push(work, NULL, NULL, 0)) return REALMRUN_E_NOMEM;
    (*visited)[(*count)++] = (walk_dir_id){
        info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow
    };
    return walk_scan(input, wfull, len, entry, root_canon, root_len, work, ga);
}

static realmrun_err walk_dir(const char *root_abs, const char *rel_prefix, grow_array *ga,
                             unsigned depth)
{
    (void)depth;
    walk_worklist work = {0};
    walk_dir_id *visited = NULL;
    size_t count = 0, cap = 0;
    wchar_t *input = malloc(RR_WIN_LONG_PATH_CAP * sizeof(*input));
    wchar_t *wfull = malloc(RR_WIN_LONG_PATH_CAP * sizeof(*wfull));
    wchar_t *root_canon = malloc(RR_WIN_LONG_PATH_CAP * sizeof(*root_canon));
    char *dir = rel_prefix ? join_path(root_abs, rel_prefix) : dup_str(root_abs);
    char *rel = rel_prefix ? dup_str(rel_prefix) : NULL;
    realmrun_err err = REALMRUN_E_NOMEM;
    if (!input || !wfull || !root_canon || !dir || (rel_prefix && !rel) ||
        !walk_push(&work, dir, rel, 0)) {
        free(dir);
        free(rel);
        goto done;
    }

    err = REALMRUN_E_IO;
    if (!rr_win_to_wide(root_abs, input, RR_WIN_LONG_PATH_CAP) ||
        !rr_win_absolute_path(input, wfull, RR_WIN_LONG_PATH_CAP))
        goto done;
    HANDLE root = walk_open(wfull);
    if (root == INVALID_HANDLE_VALUE) goto done;
    DWORD root_len = GetFinalPathNameByHandleW(root, root_canon,
                                              RR_WIN_LONG_PATH_CAP, FILE_NAME_NORMALIZED);
    CloseHandle(root);
    if (!root_len || root_len >= RR_WIN_LONG_PATH_CAP) goto done;
    /* Compare drive and share roots with the same boundary rule as subdirectories. */
    while (root_len && root_canon[root_len - 1] == L'\\')
        root_len--;

    err = REALMRUN_OK;
    while (work.count && err == REALMRUN_OK) {
        walk_entry entry = work.entries[--work.count];
        if (!entry.dir) {
            count--;
            continue;
        }
        err = walk_visit(input, wfull, entry, root_canon, root_len,
                         &work, &visited, &count, &cap, ga);
        free(entry.dir);
        free(entry.rel);
    }

done:
    for (size_t i = 0; i < work.count; i++) {
        free(work.entries[i].dir);
        free(work.entries[i].rel);
    }
    free(work.entries);
    free(visited);
    free(root_canon);
    free(wfull);
    free(input);
    return err;
}
#else
static realmrun_err walk_dir(const char *root_abs, const char *rel_prefix, grow_array *ga,
                             unsigned depth)
{
    char *abs_dir = rel_prefix ? join_path(root_abs, rel_prefix) : dup_str(root_abs);
    if (!abs_dir) return REALMRUN_E_NOMEM;

    realmrun_err err = REALMRUN_OK;
    DIR *d = opendir(abs_dir);
    if (!d) {
        free(abs_dir);
        return REALMRUN_E_IO;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        char *child_abs = join_path(abs_dir, name);
        if (!child_abs) {
            err = REALMRUN_E_NOMEM;
            break;
        }

        struct stat st;
        int status = stat(child_abs, &st);
        free(child_abs);
        if (status != 0 || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) continue;
        int is_dir = S_ISDIR(st.st_mode);
        char *child_rel = rel_prefix ? join_path(rel_prefix, name) : dup_str(name);
        if (!child_rel) {
            err = REALMRUN_E_NOMEM;
            break;
        }

        if (is_dir) {
            err = walk_dir(root_abs, child_rel, ga, depth + 1);
            free(child_rel);
            if (err != REALMRUN_OK) break;
        } else {
            char *lower = lowercase_copy(child_rel);
            if (!lower) {
                free(child_rel);
                err = REALMRUN_E_NOMEM;
                break;
            }
            if (grow_array_push(ga, lower, child_rel) != 0) {
                free(lower);
                free(child_rel);
                err = REALMRUN_E_NOMEM;
                break;
            }
        }
    }

    closedir(d);
    free(abs_dir);
    return err;
}
#endif

static int cmp_entries(const void *a, const void *b)
{
    const vfs_index_entry *ea = a, *eb = b;
    int c = strcmp(ea->lower_path, eb->lower_path);
    if (c != 0) return c;
    return strcmp(ea->actual_path, eb->actual_path);
}

static realmrun_err build_index(vfs_index *idx, const char *root, size_t *collisions_out)
{
    idx->root = dup_str(root);
    if (!idx->root) return REALMRUN_E_NOMEM;

    grow_array ga = {0};
    realmrun_err err = walk_dir(root, NULL, &ga, 0);
    if (err != REALMRUN_OK) {
        for (size_t i = 0; i < ga.count; i++) {
            free(ga.entries[i].lower_path);
            free(ga.entries[i].actual_path);
        }
        free(ga.entries);
        free(idx->root);
        idx->root = NULL;
        return err;
    }

    if (ga.entries && ga.count > 1)
        qsort(ga.entries, ga.count, sizeof(*ga.entries), cmp_entries);

    size_t collisions = 0;
    size_t w = 0;
    size_t i = 0;
    while (i < ga.count) {
        size_t j = i + 1;
        while (j < ga.count && strcmp(ga.entries[j].lower_path, ga.entries[i].lower_path) == 0) j++;
        collisions += (j - i - 1);
        for (size_t k = i + 1; k < j; k++) {
            free(ga.entries[k].lower_path);
            free(ga.entries[k].actual_path);
        }
        if (w != i) ga.entries[w] = ga.entries[i];
        w++;
        i = j;
    }

    idx->entries = ga.entries;
    idx->count = w;
    if (collisions_out) *collisions_out += collisions;
    return REALMRUN_OK;
}

static void free_index(vfs_index *idx)
{
    for (size_t i = 0; i < idx->count; i++) {
        free(idx->entries[i].lower_path);
        free(idx->entries[i].actual_path);
    }
    free(idx->entries);
    free(idx->root);
    idx->entries = NULL;
    idx->count = 0;
    idx->root = NULL;
}

static int cmp_lookup(const void *key, const void *elem)
{
    const char *k = key;
    const vfs_index_entry *e = elem;
    return strcmp(k, e->lower_path);
}

static const vfs_index_entry *index_lookup(const vfs_index *idx, const char *lower_request)
{
    if (idx->count == 0) return NULL;
    return bsearch(lower_request, idx->entries, idx->count, sizeof(*idx->entries), cmp_lookup);
}

realmrun_err realmrun_vfs_open(realmrun_vfs **out_vfs, const char *root,
                                const char *overlay_root, size_t *out_collisions)
{
    if (!out_vfs || !root) return REALMRUN_E_INVALID;

    realmrun_vfs *vfs = calloc(1, sizeof(*vfs));
    if (!vfs) return REALMRUN_E_NOMEM;

    size_t collisions = 0;
    realmrun_err err = build_index(&vfs->base, root, &collisions);
    if (err != REALMRUN_OK) {
        free(vfs);
        return err;
    }

    if (overlay_root) {
        err = build_index(&vfs->overlay, overlay_root, &collisions);
        if (err != REALMRUN_OK) {
            free_index(&vfs->base);
            free(vfs);
            return err;
        }
        vfs->has_overlay = 1;
    }

    if (out_collisions) *out_collisions = collisions;
    *out_vfs = vfs;
    return REALMRUN_OK;
}

void realmrun_vfs_close(realmrun_vfs *vfs)
{
    if (!vfs) return;
    free_index(&vfs->base);
    if (vfs->has_overlay) free_index(&vfs->overlay);
    free(vfs);
}

size_t realmrun_vfs_entry_count(const realmrun_vfs *vfs)
{
    if (!vfs) return 0;
    return vfs->base.count + (vfs->has_overlay ? vfs->overlay.count : 0);
}

realmrun_err realmrun_vfs_entry(const realmrun_vfs *vfs, size_t i,
                                char *out_request, size_t cap)
{
    if (!vfs || !out_request || cap == 0)
        return REALMRUN_E_INVALID;
    const vfs_index_entry *e = NULL;
    if (i < vfs->base.count) {
        e = &vfs->base.entries[i];
    } else {
        size_t oi = i - vfs->base.count;
        if (!vfs->has_overlay || oi >= vfs->overlay.count)
            return REALMRUN_E_INVALID;
        e = &vfs->overlay.entries[oi];
    }
    snprintf(out_request, cap, "%s", e->lower_path);
    return REALMRUN_OK;
}

/* Normalises separators and case into buf; returns 0 on success, -1 if it
 * doesn't fit. Leading separators are stripped (requests are relative). */
static int normalise_request(const char *request_path, char *buf, size_t bufsize)
{
    size_t i = 0, o = 0;
    while (request_path[i] != '\0') {
        unsigned char c = (unsigned char)request_path[i];
        if (c == '\\') c = '/';
        if (o == 0 && c == '/') {
            i++;
            continue; /* strip leading separators */
        }
        if (o + 1 >= bufsize) return -1;
        buf[o++] = (char)tolower(c);
        i++;
    }
    buf[o] = '\0';
    return 0;
}

realmrun_err realmrun_vfs_resolve(const realmrun_vfs *vfs, const char *request_path,
                                   char *out_path, size_t out_path_size)
{
    if (!vfs || !request_path || !out_path) return REALMRUN_E_INVALID;

    char norm[1024];
    if (normalise_request(request_path, norm, sizeof(norm)) != 0) return REALMRUN_E_INVALID;

    const vfs_index_entry *e = NULL;
    const char *root = NULL;

    if (vfs->has_overlay) {
        e = index_lookup(&vfs->overlay, norm);
        if (e) root = vfs->overlay.root;
    }
    if (!e) {
        e = index_lookup(&vfs->base, norm);
        if (e) root = vfs->base.root;
    }
    if (!e) return REALMRUN_E_NOT_FOUND;

    char *full = join_path(root, e->actual_path);
    if (!full) return REALMRUN_E_NOMEM;
    size_t len = strlen(full);
    if (len + 1 > out_path_size) {
        free(full);
        return REALMRUN_E_INVALID;
    }
    memcpy(out_path, full, len + 1);
    free(full);
    return REALMRUN_OK;
}

int realmrun_vfs_dir_exists(const realmrun_vfs *vfs, const char *request_dir)
{
    if (!vfs || !request_dir) return 0;

    char norm[1024];
    if (normalise_request(request_dir, norm, sizeof(norm)) != 0) return 0;

    size_t n = strlen(norm);
    while (n > 0 && norm[n - 1] == '/') norm[--n] = '\0';
    if (n == 0) /* root */
        return vfs->base.count > 0 || (vfs->has_overlay && vfs->overlay.count > 0);

    /* Match any indexed file whose path begins with "<dir>/". */
    char prefix[1025];
    memcpy(prefix, norm, n);
    prefix[n] = '/';
    prefix[n + 1] = '\0';
    size_t plen = n + 1;

    const vfs_index *idxs[2];
    int ni = 0;
    idxs[ni++] = &vfs->base;
    if (vfs->has_overlay) idxs[ni++] = &vfs->overlay;
    for (int k = 0; k < ni; k++) {
        const vfs_index *idx = idxs[k];
        for (size_t i = 0; i < idx->count; i++)
            if (strncmp(idx->entries[i].lower_path, prefix, plen) == 0) return 1;
    }
    return 0;
}

realmrun_err realmrun_vfs_read_file(const realmrun_vfs *vfs, const char *request_path,
                                     unsigned char **out_data, size_t *out_len)
{
    if (!out_data || !out_len) return REALMRUN_E_INVALID;

#ifdef _WIN32
    const size_t path_cap = 3u * RR_WIN_LONG_PATH_CAP;
    char *path = malloc(path_cap);
    if (!path) return REALMRUN_E_NOMEM;
    realmrun_err err = realmrun_vfs_resolve(vfs, request_path, path, path_cap);
    wchar_t wpath[RR_WIN_LONG_PATH_CAP];
    DWORD len = err == REALMRUN_OK ? rr_win_full_path(path, wpath, RR_WIN_LONG_PATH_CAP) : 0;
    free(path);
    if (err != REALMRUN_OK) return err;
    if (!len) return REALMRUN_E_IO;
    int fd = _wopen(wpath, _O_RDONLY | _O_BINARY);
#else
    char path[1024];
    realmrun_err err = realmrun_vfs_resolve(vfs, request_path, path, sizeof(path));
    if (err != REALMRUN_OK) return err;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_BINARY);
#endif
    if (fd < 0) return REALMRUN_E_IO;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return REALMRUN_E_IO;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return REALMRUN_E_IO;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return REALMRUN_E_IO;
    }
    long size = ftell(f);
    if (size < 0 || (uint64_t)size > (128u * 1024u * 1024u) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return REALMRUN_E_IO;
    }

    unsigned char *buf = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (!buf) {
        fclose(f);
        return REALMRUN_E_NOMEM;
    }

    size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size) {
        free(buf);
        return REALMRUN_E_IO;
    }

    *out_data = buf;
    *out_len = (size_t)size;
    return REALMRUN_OK;
}

realmrun_err realmrun_vfs_save_dir(char *out_dir, size_t out_dir_size)
{
    if (!out_dir) return REALMRUN_E_INVALID;

#ifdef _WIN32
    static const wchar_t *const vars[] = {
        L"XDG_DATA_HOME", L"HOME", L"LOCALAPPDATA", L"APPDATA", L"USERPROFILE"
    };
    wchar_t base[RR_WIN_LONG_PATH_CAP];
    DWORD len = 0;
    const wchar_t *suffix = L"";
    for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]); i++) {
        len = GetEnvironmentVariableW(vars[i], base, RR_WIN_LONG_PATH_CAP);
        if (len >= RR_WIN_LONG_PATH_CAP) return REALMRUN_E_INVALID;
        if (len) {
            if (i == 1) suffix = L".local\\share\\";
            break;
        }
    }
    if (!len) return REALMRUN_E_IO;
    for (DWORD i = 0; i < len; i++)
        if (base[i] == L'/') base[i] = L'\\';
    const wchar_t *sep = base[len - 1] == L'\\' ? L"" : L"\\";
    size_t available = RR_WIN_LONG_PATH_CAP - len;
    int n = swprintf(base + len, available, L"%ls%lsrealmrun", sep, suffix);
    if (n < 0 || (size_t)n >= available || !out_dir_size ||
        !rr_win_from_wide(base, out_dir, out_dir_size > INT_MAX ? INT_MAX : (int)out_dir_size))
        return REALMRUN_E_INVALID;
#else
    char base[800];
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] != '\0') {
        if (strlen(xdg) + 1 > sizeof(base)) return REALMRUN_E_INVALID;
        memcpy(base, xdg, strlen(xdg) + 1);
    } else {
        const char *home = getenv("HOME");
        const char *suffix = "/.local/share";
        if (!home || home[0] == '\0') return REALMRUN_E_IO;
        int n = snprintf(base, sizeof(base), "%s%s", home, suffix);
        if (n < 0 || (size_t)n >= sizeof(base)) return REALMRUN_E_INVALID;
    }

    int n = snprintf(out_dir, out_dir_size, "%s/realmrun", base);
    if (n < 0 || (size_t)n >= out_dir_size) return REALMRUN_E_INVALID;
#endif

    if (rr_mkdir_p(out_dir, 0755) != 0) return REALMRUN_E_IO;
    return REALMRUN_OK;
}
