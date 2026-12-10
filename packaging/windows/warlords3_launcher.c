/* SPDX-License-Identifier: GPL-3.0-or-later */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static int error_box(const wchar_t *message)
{
    MessageBoxW(NULL, message, L"Warlords III - Realmrun", MB_OK | MB_ICONERROR);
    return 1;
}

static BOOL is_absolute_win_path(const wchar_t *p)
{
    if (!((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) ||
        p[1] != L':' || (p[2] != L'\\' && p[2] != L'/'))
        return FALSE;

    wchar_t root[] = {p[0], L':', L'\\', L'\0'};
    UINT type = GetDriveTypeW(root);
    return type != DRIVE_UNKNOWN && type != DRIVE_NO_ROOT_DIR && type != DRIVE_REMOTE;
}

static BOOL is_local_directory(const wchar_t *dir)
{
    if (!is_absolute_win_path(dir))
        return FALSE;

    HANDLE h = CreateFileW(dir, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;

    wchar_t final_path[MAX_PATH + 4];
    DWORD length = GetFinalPathNameByHandleW(h, final_path, ARRAYSIZE(final_path),
                                             FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    BY_HANDLE_FILE_INFORMATION info;
    BOOL directory = GetFileInformationByHandle(h, &info) &&
                     (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(h);
    if (!directory || length < 7 || length >= ARRAYSIZE(final_path) ||
        wcsncmp(final_path, L"\\\\?\\", 4) != 0 || final_path[6] != L'\\')
        return FALSE;

    return is_absolute_win_path(final_path + 4);
}

static BOOL has_data_entry(const wchar_t *dir, const wchar_t *pattern, BOOL files_only)
{
    wchar_t path[MAX_PATH];
    if (!PathCombineW(path, dir, pattern))
        return FALSE;

    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(path, &entry);
    if (search == INVALID_HANDLE_VALUE)
        return FALSE;

    BOOL found = FALSE;
    do {
        const wchar_t *name = entry.cFileName;
        if (wcscmp(name, L".") != 0 && wcscmp(name, L"..") != 0 &&
            (!files_only || !(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))) {
            found = TRUE;
            break;
        }
    } while (FindNextFileW(search, &entry));
    FindClose(search);
    return found;
}

static BOOL valid_data(const wchar_t *dir)
{
    if (!is_local_directory(dir))
        return FALSE;

    wchar_t path[MAX_PATH];
    if (PathCombineW(path, dir, L"Default.rul")) {
        DWORD attributes = GetFileAttributesW(path);
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
            return TRUE;
    }

    return has_data_entry(dir, L"ARMY\\*", TRUE) &&
           has_data_entry(dir, L"SCENARIO\\*", FALSE) &&
           (has_data_entry(dir, L"TERRAIN\\*", TRUE) ||
            has_data_entry(dir, L"CITY\\*", TRUE));
}

static BOOL path_has_type(const wchar_t *path, BOOL directory)
{
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !!(attributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

static void describe_missing_data(const wchar_t *dir, wchar_t *out, size_t cap)
{
    static const wchar_t *const names[] = {
        L"Default.rul", L"War3.RES", L"SCENARIO", L"ARMY", L"TERRAIN"
    };
    wchar_t missing[80] = L"";
    for (size_t i = 0; i < ARRAYSIZE(names); ++i) {
        wchar_t path[MAX_PATH];
        BOOL directory = i >= 2;
        if (PathCombineW(path, dir, names[i]) && path_has_type(path, directory))
            continue;
        if (*missing)
            wcscat(missing, L", ");
        wcscat(missing, names[i]);
        if (directory)
            wcscat(missing, L"\\");
    }

    if (cap == 0)
        return;
    _snwprintf(out, cap,
               L"The selected folder does not appear to be a complete Warlords III installation:\n%ls\n\n%ls%ls",
               dir, *missing ? L"Missing: " : L"Select an accessible local game data folder.",
               missing);
    out[cap - 1] = L'\0';
}

static BOOL find_innoextract(wchar_t out[MAX_PATH])
{
    static const struct {
        const wchar_t *env;
        const wchar_t *relative_path;
    } install_paths[] = {
        {L"ProgramFiles", L"innoextract\\innoextract.exe"},
        {L"ProgramFiles(x86)", L"innoextract\\innoextract.exe"},
        {L"LOCALAPPDATA", L"Programs\\innoextract\\innoextract.exe"},
        {L"LOCALAPPDATA", L"Microsoft\\WinGet\\Links\\innoextract.exe"}
    };
    static const wchar_t chocolatey_path[] =
        L"C:\\ProgramData\\chocolatey\\bin\\innoextract.exe";
    wchar_t folder[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, folder, ARRAYSIZE(folder));
    if (length && length < ARRAYSIZE(folder) && PathRemoveFileSpecW(folder) &&
        is_absolute_win_path(folder) &&
        PathCombineW(out, folder, L"innoextract.exe") && path_has_type(out, FALSE))
        return TRUE;

    for (size_t i = 0; i < ARRAYSIZE(install_paths); ++i) {
        length = GetEnvironmentVariableW(install_paths[i].env, folder, ARRAYSIZE(folder));
        if (length && length < ARRAYSIZE(folder) && is_absolute_win_path(folder) &&
            PathCombineW(out, folder, install_paths[i].relative_path) &&
            path_has_type(out, FALSE))
            return TRUE;
    }

    if (!is_absolute_win_path(chocolatey_path) || !path_has_type(chocolatey_path, FALSE))
        return FALSE;
    wcscpy(out, chocolatey_path);
    return TRUE;
}

static BOOL find_gog_installer_in_dir(const wchar_t *dir, wchar_t out[MAX_PATH])
{
    static const wchar_t *const patterns[] = {
        L"setup_warlords_iii*.exe", L"setup_warlords_3*.exe"
    };
    for (size_t i = 0; i < ARRAYSIZE(patterns); ++i) {
        wchar_t pattern[MAX_PATH];
        if (!PathCombineW(pattern, dir, patterns[i]))
            continue;
        WIN32_FIND_DATAW entry;
        HANDLE search = FindFirstFileW(pattern, &entry);
        if (search == INVALID_HANDLE_VALUE)
            continue;
        BOOL found = FALSE;
        do {
            if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                PathMatchSpecW(entry.cFileName, patterns[i]) &&
                PathCombineW(out, dir, entry.cFileName)) {
                found = TRUE;
                break;
            }
        } while (FindNextFileW(search, &entry));
        FindClose(search);
        if (found)
            return TRUE;
    }
    return FALSE;
}

static BOOL try_extract_gog_installer(const wchar_t *inno_exe, const wchar_t *gog_exe,
                                      const wchar_t *settings, wchar_t out_dir[MAX_PATH]);

static BOOL try_extract_gog_dir(const wchar_t *dir, const wchar_t *settings,
                                 wchar_t out_dir[MAX_PATH])
{
    wchar_t gog_exe[MAX_PATH], inno_exe[MAX_PATH];
    return find_gog_installer_in_dir(dir, gog_exe) && find_innoextract(inno_exe) &&
           try_extract_gog_installer(inno_exe, gog_exe, settings, out_dir);
}

static BOOL load_data(const wchar_t *config, wchar_t dir[MAX_PATH])
{
    char line[3 * MAX_PATH + 2];
    FILE *file = _wfopen(config, L"rb");
    if (!file)
        return FALSE;

    BOOL read = fgets(line, sizeof(line), file) != NULL && !ferror(file);
    fclose(file);
    if (!read)
        return FALSE;

    line[strcspn(line, "\r\n")] = '\0';
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line, -1,
                               dir, MAX_PATH) > 0 &&
           valid_data(dir);
}

static BOOL probe_data(wchar_t dir[MAX_PATH])
{
    static const wchar_t *const candidates[] = {
        L"C:\\GOG Games\\Warlords III Darklords Rising",
        L"C:\\GOG Games\\Warlords 3",
        L"C:\\GOG Games\\Warlords III",
        L"C:\\Program Files (x86)\\GOG Galaxy\\Games\\Warlords III Darklords Rising",
        L"C:\\Program Files (x86)\\GOG Galaxy\\Games\\Warlords 3",
        L"C:\\Program Files (x86)\\GOG.com\\Warlords III",
        L"C:\\Program Files (x86)\\GOG.com\\Warlords III Darklords Rising",
        L"C:\\Program Files\\GOG.com\\Warlords III"
    };

    for (size_t i = 0; i < ARRAYSIZE(candidates); ++i) {
        if (valid_data(candidates[i])) {
            wcscpy(dir, candidates[i]);
            return TRUE;
        }
    }
    return FALSE;
}

static int choose_data(wchar_t dir[MAX_PATH], const wchar_t *settings)
{
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)))
        return -error_box(L"Could not initialize the Windows folder picker.");

    wchar_t display[MAX_PATH];
    BROWSEINFOW browse = {0};
    browse.pszDisplayName = display;
    browse.lpszTitle = L"Select your Warlords III game data folder.";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;

    int result = 0;
    for (;;) {
        LPITEMIDLIST item = SHBrowseForFolderW(&browse);
        if (!item)
            break;

        BOOL found = SHGetPathFromIDListW(item, dir);
        CoTaskMemFree(item);
        if (found && (valid_data(dir) || try_extract_gog_dir(dir, settings, dir))) {
            result = 1;
            break;
        }
        if (found) {
            wchar_t message[MAX_PATH + 200];
            describe_missing_data(dir, message, ARRAYSIZE(message));
            error_box(message);
        } else {
            error_box(L"Select a local Warlords III game data folder.");
        }
    }
    CoUninitialize();
    return result;
}

static BOOL save_data(const wchar_t *settings, const wchar_t *config, const wchar_t *dir)
{
    char utf8[3 * MAX_PATH];
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, dir, -1,
                                    utf8, sizeof(utf8), NULL, NULL);
    if (!bytes)
        return FALSE;
    utf8[bytes - 1] = '\n';

    if (!CreateDirectoryW(settings, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return FALSE;

    wchar_t tmp[MAX_PATH + 64];
    DWORD pid = GetCurrentProcessId();
    ULONGLONG tick = GetTickCount64();
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned int attempt = 0; attempt < 64; ++attempt) {
        int length = swprintf(tmp, ARRAYSIZE(tmp), L"%ls\\data_dir.%lu.%llu.%u.tmp",
                              settings, (unsigned long)pid, (unsigned long long)tick, attempt);
        if (length < 0 || (size_t)length >= ARRAYSIZE(tmp))
            return FALSE;
        file = CreateFileW(tmp, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (file != INVALID_HANDLE_VALUE)
            break;
        DWORD error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
            return FALSE;
    }
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;

    DWORD offset = 0;
    while (offset < (DWORD)bytes) {
        DWORD written = 0;
        if (!WriteFile(file, utf8 + offset, (DWORD)bytes - offset, &written, NULL) ||
            written == 0)
            break;
        offset += written;
    }

    BOOL saved = FALSE;
    if (offset == (DWORD)bytes) {
        size_t name_bytes = wcslen(config) * sizeof(*config);
        size_t rename_bytes = offsetof(FILE_RENAME_INFO, FileName) + name_bytes + sizeof(*config);
        FILE_RENAME_INFO *rename = malloc(rename_bytes);
        if (rename) {
            memset(rename, 0, rename_bytes);
            rename->ReplaceIfExists = TRUE;
            rename->FileNameLength = (DWORD)name_bytes;
            memcpy(rename->FileName, config, name_bytes);
            saved = SetFileInformationByHandle(file, FileRenameInfo, rename, (DWORD)rename_bytes);
            free(rename);
        }
    }
    if (!saved) {
        FILE_DISPOSITION_INFO disposition = {TRUE};
        SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
    }
    CloseHandle(file);
    return saved;
}

static BOOL path_is_ascii(const wchar_t *path)
{
    for (; *path; ++path)
        if (*path < 0x20 || *path > 0x7E)
            return FALSE;
    return TRUE;
}

static const wchar_t *resolve_narrow_path(const wchar_t *dir, wchar_t short_dir[MAX_PATH])
{
    // SDL2main supplies UTF-8 argv, while narrow CRT paths use CP_ACP.
    if (path_is_ascii(dir))
        return dir;

    DWORD length = GetShortPathNameW(dir, short_dir, MAX_PATH);
    if (length == 0 || length >= MAX_PATH || !path_is_ascii(short_dir)) {
        error_box(L"The game data folder has no usable ASCII path. Select or move "
                  L"the game data to an ASCII-only folder path such as C:\\Games.");
        return NULL;
    }
    return short_dir;
}

static BOOL append_quoted_arg(wchar_t *dst, size_t cap, size_t *pos, const wchar_t *arg)
{
    size_t out = *pos;
    if (out >= cap || cap - out < 3)
        return FALSE;
    dst[out++] = L'"';

    for (;;) {
        size_t slashes = 0;
        while (*arg == L'\\') {
            ++slashes;
            ++arg;
        }

        wchar_t ch = *arg;
        // Double backslashes before a quote or the closing delimiter.
        size_t extra = (ch == L'"' || ch == L'\0') ? slashes : 0;
        if (ch == L'"')
            ++extra;
        size_t remaining = cap - out;
        if (remaining < 2 || slashes > remaining - 2 || extra > remaining - 2 - slashes)
            return FALSE;
        wmemset(dst + out, L'\\', slashes + extra);
        out += slashes + extra;
        dst[out++] = ch == L'\0' ? L'"' : ch;
        if (ch == L'\0')
            break;
        ++arg;
    }

    dst[out] = L'\0';
    *pos = out;
    return TRUE;
}

static BOOL try_extract_gog_installer(const wchar_t *inno_exe, const wchar_t *gog_exe,
                                      const wchar_t *settings, wchar_t out_dir[MAX_PATH])
{
    wchar_t dest[MAX_PATH], app[MAX_PATH];
    if (!PathCombineW(dest, settings, L"gamedata")) {
        error_box(L"The GOG extraction folder path is too long.");
        return FALSE;
    }

    wchar_t prompt[2 * MAX_PATH + 120];
    _snwprintf(prompt, ARRAYSIZE(prompt),
               L"Found GOG Warlords III installer:\n%ls\n\nExtract game data automatically into %ls?",
               gog_exe, dest);
    if (MessageBoxW(NULL, prompt, L"Warlords III - Realmrun", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return FALSE;

    if ((!CreateDirectoryW(settings, NULL) && !path_has_type(settings, TRUE)) ||
        (!CreateDirectoryW(dest, NULL) && !path_has_type(dest, TRUE))) {
        error_box(L"Could not create the Realmrun gamedata folder.");
        return FALSE;
    }

    wchar_t command[6 * MAX_PATH + 32];
    static const wchar_t options[] = L" -e -d ";
    size_t pos = 0;
    if (!append_quoted_arg(command, ARRAYSIZE(command), &pos, inno_exe) ||
        ARRAYSIZE(command) - pos < ARRAYSIZE(options))
        goto command_error;
    wmemcpy(command + pos, options, ARRAYSIZE(options) - 1);
    pos += ARRAYSIZE(options) - 1;
    if (!append_quoted_arg(command, ARRAYSIZE(command), &pos, dest) ||
        ARRAYSIZE(command) - pos < 2)
        goto command_error;
    command[pos++] = L' ';
    if (!append_quoted_arg(command, ARRAYSIZE(command), &pos, gog_exe))
        goto command_error;

    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process;
    startup.cb = sizeof(startup);
    if (!CreateProcessW(inno_exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &startup, &process)) {
        error_box(L"Could not start innoextract.exe.");
        return FALSE;
    }
    CloseHandle(process.hThread);
    DWORD status;
    BOOL extracted = WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                     GetExitCodeProcess(process.hProcess, &status) && status == 0;
    CloseHandle(process.hProcess);
    if (!extracted) {
        error_box(L"innoextract could not extract the GOG installer. Keep all installer files together.");
        return FALSE;
    }
    if (valid_data(dest)) {
        wcscpy(out_dir, dest);
        return TRUE;
    }
    if (PathCombineW(app, dest, L"app") && valid_data(app)) {
        wcscpy(out_dir, app);
        return TRUE;
    }
    error_box(L"Extraction completed, but no valid Warlords III game data was found in gamedata or gamedata\\app.");
    return FALSE;

command_error:
    error_box(L"Could not construct the innoextract command line.");
    return FALSE;
}

static int launch_game(const wchar_t *dir)
{
    if (!is_local_directory(dir))
        return error_box(L"Select a local Warlords III data folder.");

    wchar_t folder[MAX_PATH], exe[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, folder, ARRAYSIZE(folder));
    if (length == 0 || length >= ARRAYSIZE(folder) || !PathRemoveFileSpecW(folder) ||
        !PathCombineW(exe, folder, L"realmrun.exe"))
        return error_box(L"Could not locate realmrun.exe beside the launcher.");

    wchar_t command[4 * MAX_PATH + 32];
    static const wchar_t data_option[] = L" --data ";
    size_t pos = 0;
    if (!append_quoted_arg(command, ARRAYSIZE(command), &pos, exe) ||
        ARRAYSIZE(command) - pos < ARRAYSIZE(data_option))
        return error_box(L"Could not construct the Realmrun command line.");
    wmemcpy(command + pos, data_option, ARRAYSIZE(data_option) - 1);
    pos += ARRAYSIZE(data_option) - 1;
    if (!append_quoted_arg(command, ARRAYSIZE(command), &pos, dir))
        return error_box(L"Could not construct the Realmrun command line.");

    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process;
    startup.cb = sizeof(startup);
    if (!CreateProcessW(exe, command, NULL, NULL, FALSE, 0, NULL, folder, &startup, &process)) {
        wchar_t message[160];
        DWORD error = GetLastError();
        _snwprintf(message, ARRAYSIZE(message),
                   L"Could not start realmrun.exe beside the launcher (Windows error %lu).",
                   (unsigned long)error);
        return error_box(message);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show)
{
    (void)instance;
    (void)previous;
    (void)command;
    (void)show;

    int argc;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return error_box(L"Could not read the launcher arguments.");

    BOOL force_picker = FALSE;
    for (int i = 1; i < argc; ++i) {
        if (lstrcmpW(argv[i], L"--choose-data") == 0)
            force_picker = TRUE;
    }
    LocalFree(argv);

    wchar_t local[MAX_PATH], settings[MAX_PATH], config[MAX_PATH], dir[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, ARRAYSIZE(local));
    if (length == 0 || length >= ARRAYSIZE(local) ||
        !PathCombineW(settings, local, L"realmrun") ||
        !PathCombineW(config, settings, L"data_dir.txt"))
        return error_box(L"Could not locate the Realmrun settings folder in Local AppData.");

    wchar_t marker[MAX_PATH];
    if (PathCombineW(marker, settings, L"choose_data_next") && path_has_type(marker, FALSE)) {
        DeleteFileW(marker);
        force_picker = TRUE;
    }
    static const struct {
        const wchar_t *env;
        const wchar_t *marker;
    } marker_paths[] = {
        {L"APPDATA", L"realmrun\\choose_data_next"},
        {L"XDG_CONFIG_HOME", L"realmrun\\choose_data_next"},
        {L"HOME", L".config\\realmrun\\choose_data_next"}
    };
    for (size_t i = 0; i < ARRAYSIZE(marker_paths); ++i) {
        wchar_t base[MAX_PATH];
        length = GetEnvironmentVariableW(marker_paths[i].env, base, ARRAYSIZE(base));
        if (length && length < ARRAYSIZE(base) &&
            PathCombineW(marker, base, marker_paths[i].marker) && path_has_type(marker, FALSE)) {
            DeleteFileW(marker);
            force_picker = TRUE;
        }
    }

    wchar_t short_dir[MAX_PATH];
    const wchar_t *launch_dir = NULL;
    if (!force_picker) {
        if (load_data(config, dir)) {
            launch_dir = resolve_narrow_path(dir, short_dir);
            if (launch_dir)
                return launch_game(launch_dir);
        } else if (probe_data(dir)) {
            launch_dir = resolve_narrow_path(dir, short_dir);
        } else {
            wchar_t profile[MAX_PATH], downloads[MAX_PATH];
            length = GetEnvironmentVariableW(L"USERPROFILE", profile, ARRAYSIZE(profile));
            if (length && length < ARRAYSIZE(profile) &&
                PathCombineW(downloads, profile, L"Downloads") &&
                try_extract_gog_dir(downloads, settings, dir))
                launch_dir = resolve_narrow_path(dir, short_dir);
        }
    }

    while (!launch_dir) {
        int selected = choose_data(dir, settings);
        if (selected <= 0)
            return selected < 0;
        launch_dir = resolve_narrow_path(dir, short_dir);
    }
    if (!save_data(settings, config, dir))
        MessageBoxW(NULL, L"Could not save the selected Warlords III data folder. "
                    L"The game will start, but you may need to select the folder again.",
                    L"Warlords III - Realmrun", MB_OK | MB_ICONWARNING);
    return launch_game(launch_dir);
}
