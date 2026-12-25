// SPDX-License-Identifier: GPL-3.0-or-later
// ============================================================================
// realmrun — Graphical SDL2 Setup Wizard (Linux x86_64 & ARM64)
// Requires your own copy of Warlords III: Darklords Rising (GOG 1.02).
// ============================================================================
#include <SDL2/SDL.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef WARLORDS3_SETUP_VERSION
#define WARLORDS3_SETUP_VERSION "1.11.0"
#endif

static const uint64_t FONT8X8[95] = {
    0x0000000000000000ULL, 0x18180018183c3c18ULL, 0x0000000000246666ULL, 0x36367f36367f3636ULL,
    0x18187c063c603e18ULL, 0x006333180c666300ULL, 0x6e333b6e1c36361cULL, 0x00000000000c1818ULL,
    0x30180c0c0c0c1830ULL, 0x0c1830303030180cULL, 0x00663cff3c660000ULL, 0x0018187e18180000ULL,
    0x000c181800000000ULL, 0x0000007e00000000ULL, 0x0018180000000000ULL, 0x03060c183060c080ULL,
    0x3c66666e76663c00ULL, 0x7e181818181c1800ULL, 0x7e060c3060663c00ULL, 0x3c66603860663c00ULL,
    0x30307f33363c3000ULL, 0x3c6660603e067e00ULL, 0x3c66663e06663c00ULL, 0x1818183030667e00ULL,
    0x3c66663c66663c00ULL, 0x3c66607c66663c00ULL, 0x0018180000181800ULL, 0x0c18180000181800ULL,
    0x30180c060c183000ULL, 0x00007e00007e0000ULL, 0x060c1830180c0600ULL, 0x1818001830663c00ULL,
    0x3c067b7b7b663c00ULL, 0x66667e66663c1800ULL, 0x3e66663e66663e00ULL, 0x3c66060606663c00ULL,
    0x3e66666666663e00ULL, 0x7e06063e06067e00ULL, 0x0606063e06067e00ULL, 0x7c66760606663c00ULL,
    0x6666667e66666600ULL, 0x3c18181818183c00ULL, 0x1e33333030307800ULL, 0x66361e1e36666600ULL,
    0x7e06060606060600ULL, 0x6363636b7f776300ULL, 0x6363737b6f676300ULL, 0x3c66666666663c00ULL,
    0x06063e6666663e00ULL, 0x603c766666663c00ULL, 0x66361e3e66663e00ULL, 0x3c66603c06663c00ULL,
    0x1818181818187e00ULL, 0x3c66666666666600ULL, 0x183c666666666600ULL, 0x63777f6b63636300ULL,
    0x63663c183c666600ULL, 0x1818183c66666600ULL, 0x7e060c1830607e00ULL, 0x3c0c0c0c0c0c3c00ULL,
    0xc06030180c060300ULL, 0x3c30303030303c00ULL, 0x0000000063361c08ULL, 0xff00000000000000ULL,
    0x0000000000180c0cULL, 0x7c667c603c000000ULL, 0x3e66663e06060600ULL, 0x3c6606663c000000ULL,
    0x7c66667c60606000ULL, 0x3c067e663c000000ULL, 0x0c0c3e0c0c6c3800ULL, 0x3c607c663c000000ULL,
    0x6666663e06060600ULL, 0x3c18181800180000ULL, 0x1c36363030003000ULL, 0x66361e3666060600ULL,
    0x3c18181818181c00ULL, 0x636b7f6b36000000ULL, 0x666666663e000000ULL, 0x3c6666663c000000ULL,
    0x063e66663e000000ULL, 0x607c66663c000000ULL, 0x060666663e000000ULL, 0x3e603c067c000000ULL,
    0x380c0c3e0c0c0000ULL, 0x7c66666666000000ULL, 0x183c666666000000ULL, 0x367f6b6363000000ULL,
    0x663c183c66000000ULL, 0x3c607c6666000000ULL, 0x7e0c18307e000000ULL, 0x380c0c070c0c3800ULL,
    0x1818180018181800ULL, 0x070c0c380c0c0700ULL, 0x0000003b6e000000ULL
};

static const int WIN_W = 860;
static const int WIN_H = 520;
static constexpr int CONTENT_X = 234;

static constexpr struct DisplayPreset {
    const char* label;
    const char* argument;
} DISPLAY_PRESETS[] = {
    {"Linear", "linear"},
    {"Sharp", "sharp"},
    {"Integer 2x", "integer"},
    {"CRT", "crt"},
    {"Curved CRT", "curved"},
    {"xBR", "xbr"},
};
static constexpr int DISPLAY_PRESET_COUNT = sizeof(DISPLAY_PRESETS) / sizeof(DISPLAY_PRESETS[0]);
// Preset indices match the display_mode values in realmrun's options file.
static constexpr int DISPLAY_SHARP = 1;
static constexpr int DISPLAY_INTEGER = 2;
static constexpr int DISPLAY_CRT = 3;
static constexpr int DISPLAY_CURVED = 4;
static constexpr int SCALE_INTEGER = 1;
static constexpr SDL_Rect SIDE_PANELS_RECT = {CONTENT_X, 352, 596, 40};

static SDL_Rect display_preset_rect(int index) {
    return {CONTENT_X + (index % 3) * 202, 256 + (index / 3) * 48, 192, 40};
}

static void fill_rect(SDL_Renderer* r, int x, int y, int w, int h, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca = 255) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(r, &rc);
}

static void draw_rect(SDL_Renderer* r, int x, int y, int w, int h, uint8_t cr, uint8_t cg, uint8_t cb) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderDrawRect(r, &rc);
}

static void draw_char(SDL_Renderer* r, int x, int y, char c, int scale, uint8_t cr, uint8_t cg, uint8_t cb) {
    unsigned char uc = static_cast<unsigned char>(c);
    if (uc < 32 || uc > 126) uc = '?';
    uint64_t glyph = FONT8X8[uc - 32];
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    for (int row = 0; row < 8; ++row) {
        uint8_t bits = (glyph >> (row * 8)) & 0xFF;
        for (int col = 0; col < 8; ++col) {
            if (bits & (1 << col)) {
                SDL_Rect px = {x + col * scale, y + row * scale, scale, scale};
                SDL_RenderFillRect(r, &px);
            }
        }
    }
}

static void draw_text(SDL_Renderer* r, int x, int y, const std::string& s, int scale, uint8_t cr, uint8_t cg, uint8_t cb, int max_chars = 999) {
    int cx = x;
    int count = 0;
    for (size_t i = 0; i < s.size() && count < max_chars; ++i) {
        unsigned char uc = (unsigned char)s[i];
        char ch = (uc >= 32 && uc <= 126) ? (char)uc : '?';
        draw_char(r, cx, y, ch, scale, cr, cg, cb);
        cx += 8 * scale + 1;
        count++;
    }
}

struct Button {
    int x, y, w, h;
    std::string label;
    bool primary;
    bool enabled;
};

static bool hit_box(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static void draw_button(SDL_Renderer* r, const Button& b, int mx, int my) {
    bool hov = b.enabled && hit_box(mx, my, b.x, b.y, b.w, b.h);
    if (!b.enabled) {
        fill_rect(r, b.x, b.y, b.w, b.h, 42, 42, 54);
        draw_rect(r, b.x, b.y, b.w, b.h, 70, 70, 86);
        int tw = (int)b.label.size() * 9;
        draw_text(r, b.x + (b.w - tw) / 2, b.y + (b.h - 8) / 2, b.label, 1, 115, 115, 130);
        return;
    }
    if (b.primary) {
        fill_rect(r, b.x, b.y, b.w, b.h, hov ? 162 : 138, hov ? 96 : 78, hov ? 46 : 36);
        draw_rect(r, b.x, b.y, b.w, b.h, 210, 145, 85);
    } else {
        fill_rect(r, b.x, b.y, b.w, b.h, hov ? 64 : 48, hov ? 64 : 48, hov ? 82 : 64);
        draw_rect(r, b.x, b.y, b.w, b.h, 110, 110, 136);
    }
    int tw = (int)b.label.size() * 9;
    draw_text(r, b.x + (b.w - tw) / 2, b.y + (b.h - 8) / 2, b.label, 1, 248, 248, 252);
}

static void draw_checkbox(SDL_Renderer* r, int x, int y, bool checked, const std::string& label, int mx, int my) {
    bool hov = hit_box(mx, my, x, y - 2, 540, 20);
    fill_rect(r, x, y, 16, 16, hov ? 45 : 32, hov ? 45 : 32, hov ? 60 : 44);
    draw_rect(r, x, y, 16, 16, checked ? 185 : 110, checked ? 115 : 110, checked ? 55 : 135);
    if (checked) {
        fill_rect(r, x + 3, y + 3, 10, 10, 165, 98, 44);
    }
    draw_text(r, x + 24, y + 4, label, 1, 235, 235, 242);
}

static std::string to_lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

static bool file_exists(const std::string& p) {
    struct stat st;
    return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static bool dir_exists(const std::string& p) {
    struct stat st;
    return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static bool has_frontier_rul(const std::string& dir) {
    if (!dir_exists(dir)) return false;
    DIR* dp = opendir(dir.c_str());
    if (!dp) return false;
    struct dirent* ep;
    bool found = false;
    while ((ep = readdir(dp)) != nullptr) {
        std::string nl = to_lower(ep->d_name);
        if (nl == "frontier.rul" || nl == "darklord.rul") {
            found = true;
            break;
        }
    }
    closedir(dp);
    return found;
}

static std::string detect_host_arch() {
    struct utsname uts;
    if (uname(&uts) != 0) return "x86_64";
    std::string m = uts.machine;
    if (m == "arm64" || m == "aarch64") return "aarch64";
    return "x86_64";
}

static std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

struct TempDirGuard {
    std::string path;
    TempDirGuard() = default;
    TempDirGuard(const TempDirGuard&) = delete;
    TempDirGuard& operator=(const TempDirGuard&) = delete;
    ~TempDirGuard() {
        if (!path.empty()) {
            std::string rm_cmd = "rm -rf -- " + shell_quote(path);
            if (system(rm_cmd.c_str()) != 0) {}
        }
    }
};

struct FileBrowserModal {
    bool active = false;
    bool pick_dir = false;
    std::string cur_dir;
    std::vector<std::pair<std::string, bool>> entries;
    int scroll = 0;

    void open(const std::string& start_dir, bool dir_mode) {
        active = true;
        pick_dir = dir_mode;
        cur_dir = dir_exists(start_dir) ? start_dir : (getenv("HOME") ? getenv("HOME") : "/");
        refresh();
    }

    void refresh() {
        entries.clear();
        scroll = 0;
        entries.push_back({".. (Parent Folder)", true});
        DIR* dp = opendir(cur_dir.c_str());
        if (!dp) return;
        struct dirent* ep;
        std::vector<std::string> dirs, files;
        while ((ep = readdir(dp)) != nullptr) {
            std::string n = ep->d_name;
            if (n == "." || n == ".." || n[0] == '.') continue;
            std::string full = cur_dir + "/" + n;
            if (dir_exists(full)) dirs.push_back(n);
            else if (!pick_dir && file_exists(full)) files.push_back(n);
        }
        closedir(dp);
        std::sort(dirs.begin(), dirs.end());
        std::sort(files.begin(), files.end());
        for (const auto& d : dirs) entries.push_back({d, true});
        for (const auto& f : files) entries.push_back({f, false});
    }
};

struct WizardState {
    std::atomic<int> step{0}; // 0=Welcome, 1=Files, 2=Options, 3=Installing, 4=Done
    std::string gog_path;
    bool gog_is_exe = false;
    bool opt_w3cp = true;
    bool opt_w3cp_tweaks = false;
    bool opt_coop = true;
    bool opt_fullscreen = true;
    bool opt_shortcuts = true;
    bool opt_launch_now = true;
    int opt_display = DISPLAY_CRT;
    bool opt_side_panels = true;
    bool display_dirty = false;
    bool side_panels_dirty = false;
    int focus = 0;
    int focus_key = -1;
    bool show_focus = false;

    std::atomic<int> progress_pct{0};
    std::atomic<bool> install_running{false};
    std::atomic<bool> install_ok{false};
    std::mutex log_mtx;
    std::vector<std::string> logs;
    std::string status_line = "Ready to install.";
    FileBrowserModal browser;

    void load_display_options() {
        const char* config = getenv("XDG_CONFIG_HOME");
        const char* home = getenv("HOME");
        if ((!config || !*config) && (!home || !*home)) return;
        const std::string config_dir = config && *config ? config : std::string(home) + "/.config";
        std::ifstream file(config_dir + "/realmrun/options.toml");
        int display = -1;
        int scale = 0;
        bool crt = true;
        char multiline_quote = '\0';
        int array_depth = 0;
        for (std::string line; std::getline(file, line); ) {
            const bool inside_value = multiline_quote || array_depth > 0;
            const auto first = line.find_first_not_of(" \t\r\n\f\v");
            if (!inside_value && first != std::string::npos && line[first] == '[') break;
            // Track strings and arrays before looking for root settings, as install does.
            char quote = multiline_quote;
            for (size_t i = 0; i < line.size(); ++i) {
                const char c = line[i];
                if (quote) {
                    if (quote == '"' && c == '\\') {
                        ++i;
                    } else if (c == quote) {
                        if (!multiline_quote) {
                            quote = '\0';
                        } else if (line.compare(i, 3, c == '"' ? "\"\"\"" : "'''") == 0) {
                            quote = multiline_quote = '\0';
                            i += 2;
                            for (int extra = 0; extra < 2 && i + 1 < line.size() &&
                                 line[i + 1] == c; ++extra) ++i;
                        }
                    }
                } else if (c == '"' || c == '\'') {
                    quote = c;
                    if (line.compare(i, 3, c == '"' ? "\"\"\"" : "'''") == 0) {
                        multiline_quote = c;
                        i += 2;
                    }
                } else if (c == '#') {
                    line.resize(i);
                    break;
                } else if (c == '[') {
                    ++array_depth;
                } else if (c == ']' && array_depth > 0) {
                    --array_depth;
                }
            }
            if (inside_value) continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::istringstream key_stream(line.substr(0, eq));
            std::istringstream value_stream(line.substr(eq + 1));
            std::string key, value, extra;
            if (!(key_stream >> key) || key_stream >> extra ||
                !(value_stream >> value) || value_stream >> extra) continue;
            if (key.size() >= 2 && (key.front() == '"' || key.front() == '\'') &&
                key.back() == key.front()) key = key.substr(1, key.size() - 2);

            int setting;
            if (value == "true" || value == "on") setting = 1;
            else if (value == "false" || value == "off") setting = 0;
            else {
                std::istringstream number(value);
                char trailing;
                if (!(number >> setting) || number >> trailing) continue;
            }

            if (key == "display_mode") display = std::clamp(setting, 0, DISPLAY_PRESET_COUNT - 1);
            else if (key == "crt_scanlines") crt = setting > 0;
            else if (key == "scale_mode") scale = setting;
            else if (key == "side_panels") opt_side_panels = setting > 0;
        }
        // Match realmrun_options_load / realmrun_options_clamp, including legacy files.
        if (crt)
            opt_display = display == DISPLAY_CURVED ? DISPLAY_CURVED : DISPLAY_CRT;
        else if (scale == SCALE_INTEGER)
            opt_display = DISPLAY_INTEGER;
        else if (display < 0 || display == DISPLAY_INTEGER || display == DISPLAY_CRT ||
                 display == DISPLAY_CURVED)
            opt_display = DISPLAY_SHARP;
        else
            opt_display = display;
    }

    void add_log(const std::string& line) {
        std::lock_guard<std::mutex> lk(log_mtx);
        logs.push_back(line);
        if (logs.size() > 12) logs.erase(logs.begin());
        status_line = line;
        printf("[Warlords3-Setup] %s\n", line.c_str());
        fflush(stdout);
    }

    std::string get_status_line() {
        std::lock_guard<std::mutex> lk(log_mtx);
        return status_line;
    }

    void auto_detect_files() {
        const char* home_c = getenv("HOME");
        std::string home = home_c ? home_c : ".";
        std::vector<std::string> dirs = {home + "/Downloads", home + "/Desktop", ".", home};
        for (const auto& d : dirs) {
            DIR* dp = opendir(d.c_str());
            if (!dp) continue;
            struct dirent* ep;
            while ((ep = readdir(dp)) != nullptr) {
                std::string nl = to_lower(ep->d_name);
                if ((nl.find("setup_warlords_iii") == 0 || nl.find("setup_warlords_3") == 0 || nl.find("warlords_iii_darklords") != std::string::npos) &&
                    nl.size() > 4 && nl.substr(nl.size() - 4) == ".exe") {
                    gog_path = d + "/" + ep->d_name;
                    gog_is_exe = true;
                    break;
                }
            }
            closedir(dp);
            if (!gog_path.empty()) break;
        }
        if (gog_path.empty()) {
            std::vector<std::string> gdirs = {
                home + "/Games/GOG/Warlords3-Frontier",
                home + "/Games/Warlords3-Frontier",
                home + "/Games/Warlords III - Darklords Rising",
                home + "/GOG Games/Warlords III Darklords Rising",
                home + "/GOG Games/Warlords III - Darklords Rising",
                home + "/Games/GOG/Warlords III Darklords Rising",
                home + "/warlords3-data",
                "/mnt/games/games/Warlords3-Frontier",
                "/mnt/sd/games/Warlords3-Frontier"
            };
            for (const auto& gd : gdirs) {
                if (has_frontier_rul(gd) || has_frontier_rul(gd + "/app")) {
                    gog_path = gd;
                    gog_is_exe = false;
                    break;
                }
            }
        }
    }
};

static void run_install_worker(WizardState* st) {
    st->install_running = true;
    st->install_ok = false;
    st->progress_pct = 10;

    std::string arch = detect_host_arch();

    const char* embedded_pkg = getenv("WARLORDS3_PKG_DIR");
    std::string pkg_dir;
    TempDirGuard temp_guard;

    bool embedded_ok = embedded_pkg && dir_exists(embedded_pkg) && file_exists(std::string(embedded_pkg) + "/install");
    if (embedded_ok && file_exists(std::string(embedded_pkg) + "/VERSION")) {
        std::ifstream version_file(std::string(embedded_pkg) + "/VERSION");
        std::string token;
        bool arch_matches = false;
        while (version_file >> token) {
            if (token == "linux-" + arch) arch_matches = true;
        }
        if (!arch_matches) {
            st->add_log("WARNING: Embedded package VERSION architecture mismatch (expected linux-" + arch + "); ignoring WARLORDS3_PKG_DIR.");
            embedded_ok = false;
        }
    }
    if (embedded_ok) {
        pkg_dir = embedded_pkg;
        st->add_log("Using embedded native 64-bit package (" + arch + ")...");
        st->progress_pct = 55;
    } else {
        const char* tmp_base = getenv("TMPDIR");
        std::string tpl_str = std::string((tmp_base && dir_exists(tmp_base)) ? tmp_base : "/tmp") + "/warlords3-online-setup-XXXXXX";
        std::vector<char> tmp_tpl(tpl_str.begin(), tpl_str.end());
        tmp_tpl.push_back('\0');
        char* work_dir_c = mkdtemp(tmp_tpl.data());
        if (!work_dir_c) {
            st->add_log("ERROR: Could not create secure temporary directory.");
            st->install_running = false;
            return;
        }
        temp_guard.path = work_dir_c;
        std::string tar_file = temp_guard.path + "/warlords3-port.tar.gz";
        std::string url = "https://goodoldgames.dev/media/warlords3-native-port-" WARLORDS3_SETUP_VERSION "-linux-" + arch + ".tar.gz";

        st->add_log("Downloading realmrun v" WARLORDS3_SETUP_VERSION " from goodoldgames.dev...");
        st->progress_pct = 25;

        std::string dl_cmd = "curl -fL -sS --connect-timeout 20 --max-time 900 -o " + shell_quote(tar_file) + " " + shell_quote(url) +
                             " 2>&1 || wget -q -T 20 -O " + shell_quote(tar_file) + " " + shell_quote(url) + " 2>&1";
        int rc = system(dl_cmd.c_str());
        if (rc != 0 || !file_exists(tar_file)) {
            st->add_log("ERROR: Download failed. Check internet connection.");
            st->install_running = false;
            return;
        }

        st->add_log("Verifying download (SHA-256)...");
        {
            std::string sum_file = temp_guard.path + "/expected.sha256";
            std::string sum_cmd = "curl -fL -sS --connect-timeout 20 --max-time 60 -o " + shell_quote(sum_file) + " " +
                                  shell_quote(url + ".sha256") + " 2>&1 || wget -q -T 20 -O " + shell_quote(sum_file) +
                                  " " + shell_quote(url + ".sha256") + " 2>&1";
            auto verify = [&]() {
                std::string expected;
                std::ifstream sf(sum_file);
                sf >> expected;
                std::string got;
                std::string hash_cmd = "sha256sum " + shell_quote(tar_file) + " 2>/dev/null";
                if (FILE* hp = popen(hash_cmd.c_str(), "r")) {
                    char hb[160] = {0};
                    if (fgets(hb, sizeof(hb), hp)) got.assign(hb, strcspn(hb, " \t\r\n"));
                    pclose(hp);
                }
                return expected.size() == 64 && got == to_lower(expected);
            };
            bool verified = system(sum_cmd.c_str()) == 0 && verify();
            if (!verified && system("command -v wget >/dev/null 2>&1") == 0) {
                st->add_log("Checksum verification failed; retrying download with wget...");
                std::string retry_cmd = "wget -q -T 20 -O " + shell_quote(tar_file) + " " + shell_quote(url) +
                                        " && wget -q -T 20 -O " + shell_quote(sum_file) + " " + shell_quote(url + ".sha256");
                verified = system(retry_cmd.c_str()) == 0 && verify();
            }
            if (!verified) {
                st->add_log("ERROR: Checksum mismatch or unavailable - download rejected.");
                st->install_running = false;
                return;
            }
        }

        st->progress_pct = 55;
        st->add_log("Download complete. Unpacking native 64-bit engine...");

        std::string payload_tar = temp_guard.path + "/payload.tar";
        std::string gzip_cmd = "gzip -dc " + shell_quote(tar_file) + " > " + shell_quote(payload_tar);
        std::string untar_cmd = "tar xf " + shell_quote(payload_tar) + " -C " + shell_quote(temp_guard.path) + " 2>&1";
        int unpack_rc = system(gzip_cmd.c_str());
        if (unpack_rc == 0) unpack_rc = system(untar_cmd.c_str());
        unlink(payload_tar.c_str());
        if (unpack_rc != 0) {
            st->add_log("ERROR: Failed to unpack archive.");
            st->install_running = false;
            return;
        }
        pkg_dir = temp_guard.path + "/warlords3-native-port-" WARLORDS3_SETUP_VERSION "-linux-" + arch;
    }

    st->progress_pct = 70;
    st->add_log("Verifying GOG Darklords Rising files & installing...");

    std::ostringstream cmd;
    cmd << shell_quote(pkg_dir + "/install") << " --yes --force ";
    std::string gog_low = to_lower(st->gog_path);
    if (st->gog_is_exe || (gog_low.size() > 4 && gog_low.substr(gog_low.size() - 4) == ".exe")) {
        cmd << "--gog-installer " << shell_quote(st->gog_path) << " ";
    } else {
        cmd << "--original " << shell_quote(st->gog_path) << " ";
    }
    cmd << "--w3cp " << (st->opt_w3cp ? "on " : "off ");
    cmd << "--w3cp-tweaks " << (st->opt_w3cp_tweaks ? "on " : "off ");
    cmd << "--coop " << (st->opt_coop ? "on " : "off ");
    cmd << "--fullscreen " << (st->opt_fullscreen ? "on " : "off ");
    if (st->display_dirty)
        cmd << "--display " << DISPLAY_PRESETS[st->opt_display].argument << " ";
    if (st->side_panels_dirty)
        cmd << "--panels " << (st->opt_side_panels ? "on " : "off ");
    if (!st->opt_shortcuts) cmd << "--no-launcher ";
    cmd << "2>&1";

    FILE* fp = popen(cmd.str().c_str(), "r");
    if (!fp) {
        st->add_log("ERROR: Could not launch Warlords III installer.");
        st->install_running = false;
        return;
    }
    char line[512];
    int step_bump = 72;
    while (fgets(line, sizeof(line), fp)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (!s.empty()) {
            if (s.size() > 62) s = s.substr(0, 62) + "...";
            st->add_log(s);
            if (step_bump < 95) { step_bump += 3; st->progress_pct = step_bump; }
        }
    }
    int raw_status = pclose(fp);
    int exit_code = (raw_status != -1 && WIFEXITED(raw_status)) ? WEXITSTATUS(raw_status) : raw_status;

    if (raw_status != -1 && WIFEXITED(raw_status) && exit_code == 0) {
        st->progress_pct = 100;
        st->add_log("Installation completed successfully!");
        st->install_ok = true;
        st->step = 4;
    } else {
        st->add_log("ERROR: Installer exited with code " + std::to_string(exit_code));
    }
    st->install_running = false;
}

struct NavRect { int x, y, w, h; };

// Focusable targets of the current wizard page (keyboard / gamepad navigation).
static int nav_collect(const WizardState& st, int step, NavRect* t, int cap)
{
    int n = 0;
    auto add = [&](int x, int y, int w, int h) {
        if (n < cap) { t[n].x = x; t[n].y = y; t[n].w = w; t[n].h = h; ++n; }
    };
    const int cx = CONTENT_X;
    if (st.browser.active) {
        for (int i = 0; i < 11; ++i) {
            if (st.browser.scroll + i >= (int)st.browser.entries.size()) break;
            add(cx + 4, 88 + i * 27, 588, 25);
        }
        add(cx, 402, 120, 28);
        add(cx + 128, 402, 120, 28);
        if (st.browser.pick_dir) add(cx + 256, 402, 166, 28);
        add(cx + 430, 402, 110, 28);
        return n;
    }
    if (step == 1) { add(cx, 166, 198, 40); add(cx + 208, 166, 214, 40); add(cx + 432, 166, 164, 40); }
    if (step == 2) {
        for (int i = 0; i < 5; ++i) add(cx, 86 + i * 30, 560, 26);
        for (int i = 0; i < DISPLAY_PRESET_COUNT; ++i) {
            SDL_Rect rect = display_preset_rect(i);
            add(rect.x, rect.y, rect.w, rect.h);
        }
        add(SIDE_PANELS_RECT.x, SIDE_PANELS_RECT.y, SIDE_PANELS_RECT.w, SIDE_PANELS_RECT.h);
    }
    if (step == 4) add(cx, 286, 560, 26);
    if (step >= 1 && step <= 2) add(WIN_W - 330, WIN_H - 49, 96, 40);
    if (step != 3) add(WIN_W - 224, WIN_H - 49, 102, 40);
    if (step < 3) add(WIN_W - 112, WIN_H - 49, 94, 40);
    return n;
}

static void nav_sync(WizardState& st, int step, int n)
{
    int key = st.browser.active ? 100 : step;
    if (st.focus_key != key) {
        st.focus_key = key;
        if (st.browser.active) st.focus = 0;
        else if (step == 4) st.focus = n - 1;
        else st.focus = (n >= 2) ? n - 2 : 0;
    }
    if (st.focus < 0) st.focus = 0;
    if (n > 0 && st.focus >= n) st.focus = n - 1;
}

// Keyboard + gamepad navigation: D-pad / arrows move, A / Enter activates, B / Backspace goes back.
// Returns true when the event was consumed; activation is delivered as a synthetic click.
static bool nav_event(WizardState& st, const SDL_Event& ev, int& mx, int& my, bool& clicked)
{
    enum { A_NONE, A_UP, A_DOWN, A_ACT, A_BACK } act = A_NONE;
    if (ev.type == SDL_KEYDOWN) {
        switch (ev.key.keysym.sym) {
        case SDLK_UP: case SDLK_LEFT: act = A_UP; break;
        case SDLK_DOWN: case SDLK_RIGHT: case SDLK_TAB: act = A_DOWN; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: act = A_ACT; break;
        case SDLK_BACKSPACE: act = A_BACK; break;
        default: break;
        }
    } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
        switch (ev.cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: act = A_UP; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: act = A_DOWN; break;
        case SDL_CONTROLLER_BUTTON_A: case SDL_CONTROLLER_BUTTON_START: act = A_ACT; break;
        case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_BACK: act = A_BACK; break;
        default: break;
        }
    }
    if (act == A_NONE) return false;

    NavRect t[24];
    int step = st.step.load();
    int n = nav_collect(st, step, t, 24);
    if (n == 0) return true;
    nav_sync(st, step, n);
    st.show_focus = true;

    if (act == A_UP || act == A_DOWN) {
        if (st.browser.active) {
            int vis = n - (st.browser.pick_dir ? 4 : 3);
            if (act == A_UP && st.focus == 0 && st.browser.scroll > 0) { st.browser.scroll--; return true; }
            if (act == A_DOWN && vis > 0 && st.focus == vis - 1 &&
                st.browser.scroll + 11 < (int)st.browser.entries.size()) { st.browser.scroll++; return true; }
        }
        st.focus = (st.focus + (act == A_DOWN ? 1 : n - 1)) % n;
        return true;
    }
    int target = st.focus;
    if (act == A_BACK) {
        if (st.browser.active) target = n - 1;
        else if (step >= 1 && step <= 2) target = n - 3;
        else if (step == 0) target = n - 1;
        else return true;
    }
    mx = t[target].x + t[target].w / 2;
    my = t[target].y + t[target].h / 2;
    clicked = true;
    return true;
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    WizardState state;
    state.load_display_options();
    state.auto_detect_files();

    const char* shot_path = getenv("WARLORDS3_SETUP_SCREENSHOT");
    const char* shot_step_env = getenv("WARLORDS3_SETUP_STEP");
    if (shot_step_env) {
        int parsed = atoi(shot_step_env);
        if (parsed < 0 || parsed > 4) parsed = 0;
        state.step = parsed;
        if (state.gog_path.empty()) {
            state.gog_path = "~/Downloads/setup_warlords_iii_darklords_rising_1.02_(28472).exe";
            state.gog_is_exe = true;
        }
    }
    if (getenv("WARLORDS3_SETUP_AUTORUN")) {
        run_install_worker(&state);
        return state.install_ok ? 0 : 1;
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    Uint32 win_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    {
        SDL_DisplayMode dm;
        if (getenv("WARLORDS3_SETUP_FULLSCREEN") ||
            (SDL_GetDesktopDisplayMode(0, &dm) == 0 && (dm.w < WIN_W + 40 || dm.h < WIN_H + 40)))
            win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    }
    SDL_Window* win = SDL_CreateWindow(
        "Warlords III: Darklords Rising — Setup Wizard (realmrun v" WARLORDS3_SETUP_VERSION ")",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        WIN_W, WIN_H, win_flags
    );
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    (void)SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
    for (int ji = 0; ji < SDL_NumJoysticks(); ++ji)
        if (SDL_IsGameController(ji)) (void)SDL_GameControllerOpen(ji);
    SDL_RenderSetLogicalSize(ren, WIN_W, WIN_H);

    std::thread worker;
    bool running = true;
    int mx = 0, my = 0;
    int frame_count = 0;

    while (running) {
        SDL_Event ev;
        bool clicked = false;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                if (!state.install_running) running = false;
            } else if (ev.type == SDL_MOUSEMOTION) {
                mx = ev.motion.x; my = ev.motion.y;
                state.show_focus = false;
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                mx = ev.button.x; my = ev.button.y; clicked = true;
            } else if (ev.type == SDL_MOUSEWHEEL && state.browser.active) {
                if (ev.wheel.y > 0 && state.browser.scroll > 0) state.browser.scroll--;
                else if (ev.wheel.y < 0 && state.browser.scroll + 10 < (int)state.browser.entries.size()) state.browser.scroll++;
            } else if (ev.type == SDL_CONTROLLERDEVICEADDED) {
                (void)SDL_GameControllerOpen(ev.cdevice.which);
            } else if ((ev.type == SDL_CONTROLLERBUTTONDOWN || (ev.type == SDL_KEYDOWN && !ev.key.repeat)) &&
                       !state.install_running && nav_event(state, ev, mx, my, clicked)) {
                /* handled by keyboard / gamepad navigation */
            } else if (ev.type == SDL_KEYDOWN && !state.install_running) {
                if (ev.key.keysym.sym == SDLK_ESCAPE) {
                    if (state.browser.active) state.browser.active = false;
                    else running = false;
                }
            }
        }

        int cur_step = state.step.load();
        fill_rect(ren, 0, 0, WIN_W, WIN_H, 22, 21, 31);

        // Left Sidebar Banner (Classic Windows Setup Wizard Style)
        fill_rect(ren, 0, 0, 210, WIN_H - 58, 34, 28, 44);
        fill_rect(ren, 0, 0, 6, WIN_H - 58, 138, 78, 36);
        draw_rect(ren, 0, 0, 210, WIN_H - 58, 62, 54, 76);

        draw_text(ren, 20, 26, "GOOD OLD GAMES DEV", 1, 195, 130, 75);
        draw_text(ren, 20, 48, "WARLORDS", 2, 245, 245, 250);
        draw_text(ren, 20, 70, "III: DLR", 2, 245, 245, 250);
        draw_text(ren, 20, 96, "Native 64-Bit Port", 1, 165, 165, 182);
        draw_text(ren, 20, 112, "realmrun v" WARLORDS3_SETUP_VERSION, 1, 75, 175, 135);

        const char* step_names[5] = {
            "1. Welcome",
            "2. GOG Game Files",
            "3. Setup Options",
            "4. Installing",
            "5. Complete"
        };
        for (int i = 0; i < 5; ++i) {
            int sy = 165 + i * 34;
            bool cur = (cur_step == i);
            bool done = (cur_step > i);
            if (cur) fill_rect(ren, 14, sy - 6, 182, 24, 138, 78, 36);
            draw_text(ren, 24, sy + 2, step_names[i], 1,
                cur ? 255 : (done ? 95 : 135),
                cur ? 255 : (done ? 195 : 135),
                cur ? 255 : (done ? 155 : 150));
        }

        draw_text(ren, 20, WIN_H - 96, "Linux x86_64 & ARM64", 1, 120, 120, 138);
        draw_text(ren, 20, WIN_H - 80, "goodoldgames.dev", 1, 155, 110, 72);

        // Top Header Bar
        fill_rect(ren, 210, 0, WIN_W - 210, 68, 28, 27, 40);
        draw_rect(ren, 210, 0, WIN_W - 210, 68, 56, 54, 72);

        // Bottom Action Bar
        fill_rect(ren, 0, WIN_H - 58, WIN_W, 58, 28, 27, 40);
        draw_rect(ren, 0, WIN_H - 58, WIN_W, 58, 62, 58, 78);

        Button btn_back = {WIN_W - 330, WIN_H - 49, 96, 40, "< Back", false, !state.browser.active && ((cur_step > 0 && cur_step < 3) || (cur_step == 3 && !state.install_running && !state.install_ok))};
        Button btn_next = {WIN_W - 224, WIN_H - 49, 102, 40, cur_step == 2 ? "Install" : (cur_step == 4 ? "Finish" : "Next >"), true, !state.browser.active};
        Button btn_cancel = {WIN_W - 112, WIN_H - 49, 94, 40, "Cancel", false, !state.browser.active && !state.install_running && cur_step < 4};

        if (cur_step == 1 && state.gog_path.empty()) btn_next.enabled = false;
        if (cur_step == 3) btn_next.enabled = false;

        int cx = CONTENT_X;
        if (state.browser.active) {
            draw_text(ren, cx, 18, state.browser.pick_dir ? "SELECT GAME FOLDER" : "SELECT GOG INSTALLER (.EXE)", 1, 245, 245, 250);
            std::string cdir = state.browser.cur_dir;
            if (cdir.size() > 64) cdir = "..." + cdir.substr(cdir.size() - 61);
            draw_text(ren, cx, 38, cdir, 1, 165, 165, 182);

            fill_rect(ren, cx, 82, 596, 310, 16, 15, 24);
            draw_rect(ren, cx, 82, 596, 310, 95, 90, 120);

            int max_vis = 11;
            for (int i = 0; i < max_vis; ++i) {
                int idx = state.browser.scroll + i;
                if (idx >= (int)state.browser.entries.size()) break;
                int ry = 88 + i * 27;
                bool hov = hit_box(mx, my, cx + 4, ry, 588, 25);
                if (hov) fill_rect(ren, cx + 4, ry, 588, 25, 50, 48, 70);
                std::string prefix = state.browser.entries[idx].second ? "[DIR]  " : "[FILE] ";
                std::string label = prefix + state.browser.entries[idx].first;
                if (label.size() > 62) label = label.substr(0, 62) + "...";
                draw_text(ren, cx + 12, ry + 8, label, 1,
                    state.browser.entries[idx].second ? 225 : 145,
                    state.browser.entries[idx].second ? 175 : 225,
                    state.browser.entries[idx].second ? 110 : 185);

                if (clicked && hov) {
                    std::string ename = state.browser.entries[idx].first;
                    if (idx == 0) {
                        size_t sl = state.browser.cur_dir.find_last_of('/');
                        state.browser.cur_dir = (sl == std::string::npos || sl == 0) ? "/" : state.browser.cur_dir.substr(0, sl);
                        state.browser.refresh();
                    } else if (state.browser.entries[idx].second) {
                        state.browser.cur_dir = (state.browser.cur_dir == "/" ? "" : state.browser.cur_dir) + "/" + ename;
                        state.browser.refresh();
                    } else {
                        state.gog_path = state.browser.cur_dir + "/" + ename;
                        state.gog_is_exe = true;
                        state.browser.active = false;
                    }
                    clicked = false;
                }
            }

            Button b_up = {cx, 402, 120, 28, "Scroll Up", false, state.browser.scroll > 0};
            Button b_dn = {cx + 128, 402, 120, 28, "Scroll Down", false, state.browser.scroll + 11 < (int)state.browser.entries.size()};
            Button b_use_dir = {cx + 256, 402, 166, 28, "Use This Folder", true, state.browser.pick_dir};
            Button b_close = {cx + 430, 402, 110, 28, "Back", false, true};
            draw_button(ren, b_up, mx, my);
            draw_button(ren, b_dn, mx, my);
            if (state.browser.pick_dir) draw_button(ren, b_use_dir, mx, my);
            draw_button(ren, b_close, mx, my);

            if (clicked) {
                if (b_up.enabled && hit_box(mx, my, b_up.x, b_up.y, b_up.w, b_up.h)) state.browser.scroll--;
                else if (b_dn.enabled && hit_box(mx, my, b_dn.x, b_dn.y, b_dn.w, b_dn.h)) state.browser.scroll++;
                else if (b_use_dir.enabled && hit_box(mx, my, b_use_dir.x, b_use_dir.y, b_use_dir.w, b_use_dir.h)) {
                    state.gog_path = state.browser.cur_dir;
                    state.gog_is_exe = false;
                    state.browser.active = false;
                } else if (hit_box(mx, my, b_close.x, b_close.y, b_close.w, b_close.h)) {
                    state.browser.active = false;
                }
                clicked = false;
            }
        } else if (cur_step == 0) {
            draw_text(ren, cx, 18, "WELCOME TO THE WARLORDS III SETUP WIZARD", 1, 245, 245, 250);
            draw_text(ren, cx, 38, "Graphical Setup Wizard for Linux Desktop, Handhelds & ARM64", 1, 165, 165, 182);

            draw_text(ren, cx, 94, "This wizard will install the completed native 64-bit port of", 1, 225, 225, 235);
            draw_text(ren, cx, 112, "Warlords III: Darklords Rising (realmrun v" WARLORDS3_SETUP_VERSION ") on your PC.", 1, 225, 225, 235);

            fill_rect(ren, cx, 144, 596, 152, 30, 29, 44);
            draw_rect(ren, cx, 144, 596, 152, 115, 72, 42);
            draw_text(ren, cx + 16, 160, "WHAT THIS INSTALLER DOES AUTOMATICALLY:", 1, 220, 150, 90);
            draw_text(ren, cx + 16, 184, "* Installs the native 64-bit Linux x86_64 or ARM64 engine", 1, 215, 215, 228);
            draw_text(ren, cx + 16, 204, "* Extracts your GOG Darklords Rising installer (.exe) or folder", 1, 215, 215, 228);
            draw_text(ren, cx + 16, 224, "* Enables 20 Built-In W3CP Fixes (by trixy) & 1-8P Co-op", 1, 215, 215, 228);
            draw_text(ren, cx + 16, 244, "* Creates your Desktop & Application Menu launcher icon", 1, 215, 215, 228);
            draw_text(ren, cx + 16, 268, "* 100% Graphical Wizard - no terminal commands needed!", 1, 95, 200, 155);

            draw_text(ren, cx, 326, "Requirement: requires your own copy of Warlords III: Darklords", 1, 175, 175, 190);
            draw_text(ren, cx, 344, "Rising from GOG.com (setup_warlords_iii_darklords_rising_*.exe).", 1, 175, 175, 190);
            draw_text(ren, cx, 392, "Click 'Next >' to choose your GOG game files.", 1, 240, 240, 248);
        } else if (cur_step == 1) {
            draw_text(ren, cx, 18, "SELECT YOUR GOG GAME FILES", 1, 245, 245, 250);
            draw_text(ren, cx, 38, "Choose your downloaded GOG Darklords Rising .exe or game folder", 1, 165, 165, 182);

            draw_text(ren, cx, 96, "GOG Offline Installer (.exe) or Extracted Warlords III Folder:", 1, 235, 235, 245);
            fill_rect(ren, cx, 118, 596, 36, 16, 15, 24);
            draw_rect(ren, cx, 118, 596, 36, state.gog_path.empty() ? 180 : 80, state.gog_path.empty() ? 80 : 175, 95);
            std::string disp_gog = state.gog_path.empty() ? "Not found automatically - click Browse below..." : state.gog_path;
            if (disp_gog.size() > 63) disp_gog = "..." + disp_gog.substr(disp_gog.size() - 60);
            draw_text(ren, cx + 10, 132, disp_gog, 1, state.gog_path.empty() ? 220 : 140, state.gog_path.empty() ? 140 : 230, 165);

            Button b_exe = {cx, 166, 198, 40, "Browse GOG .exe...", true, true};
            Button b_dir = {cx + 208, 166, 214, 40, "Browse Game Folder...", false, true};
            Button b_scan = {cx + 432, 166, 164, 40, "Re-Scan Downloads", false, true};
            draw_button(ren, b_exe, mx, my);
            draw_button(ren, b_dir, mx, my);
            draw_button(ren, b_scan, mx, my);

            const char* home_c = getenv("HOME");
            std::string dl_dir = home_c ? (std::string(home_c) + "/Downloads") : ".";

            if (clicked) {
                if (hit_box(mx, my, b_exe.x, b_exe.y, b_exe.w, b_exe.h)) {
                    state.browser.open(dl_dir, false);
                    clicked = false;
                } else if (hit_box(mx, my, b_dir.x, b_dir.y, b_dir.w, b_dir.h)) {
                    state.browser.open(home_c ? home_c : "/", true);
                    clicked = false;
                } else if (hit_box(mx, my, b_scan.x, b_scan.y, b_scan.w, b_scan.h)) {
                    state.auto_detect_files();
                    clicked = false;
                }
            }

            fill_rect(ren, cx, 236, 596, 150, 30, 29, 44);
            draw_rect(ren, cx, 236, 596, 150, 70, 68, 92);
            draw_text(ren, cx + 14, 254, "BEGINNER TIP (ZERO TERMINAL NEEDED):", 1, 220, 150, 90);
            draw_text(ren, cx + 14, 278, "1. Download Warlords III: Darklords Rising (Offline Backup", 1, 200, 200, 215);
            draw_text(ren, cx + 14, 296, "   Installer .exe) from your GOG.com library into Downloads.", 1, 200, 200, 215);
            draw_text(ren, cx + 14, 320, "2. Click 'Re-Scan Downloads' above - Setup detects it in", 1, 200, 200, 215);
            draw_text(ren, cx + 14, 338, "   green and extracts only clean data (no Win32 .exe/.dll)!", 1, 200, 200, 215);
        } else if (cur_step == 2) {
            draw_text(ren, cx, 18, "CHOOSE INSTALLATION OPTIONS", 1, 245, 245, 250);
            draw_text(ren, cx, 38, "Customize W3CP Bug Fixes, Balance Tweaks, Co-op & Display", 1, 165, 165, 182);

            draw_checkbox(ren, cx, 90, state.opt_w3cp, "W3CP Core Bug Fixes & QoL (by trixy: Diplomacy, Combat, AI)", mx, my);
            draw_checkbox(ren, cx, 120, state.opt_w3cp_tweaks, "W3CP Extreme Balance Tweaks (7 Max HP, +Upkeep, 10x Site Gold)", mx, my);
            draw_checkbox(ren, cx, 150, state.opt_coop, "Start in Campaign, Scenario & 1-8P Hotseat Co-op Setup (--setup)", mx, my);
            draw_checkbox(ren, cx, 180, state.opt_fullscreen, "Launch in Fullscreen Mode (--fullscreen, great on handhelds)", mx, my);
            draw_checkbox(ren, cx, 210, state.opt_shortcuts, "Create Desktop & Application Menu Shortcuts", mx, my);
            if (clicked) {
                if (hit_box(mx, my, cx, 88, 560, 22)) {
                    state.opt_w3cp = !state.opt_w3cp;
                    if (!state.opt_w3cp) state.opt_w3cp_tweaks = false;
                } else if (hit_box(mx, my, cx, 118, 560, 22)) {
                    state.opt_w3cp_tweaks = !state.opt_w3cp_tweaks;
                    if (state.opt_w3cp_tweaks) state.opt_w3cp = true;
                }
                else if (hit_box(mx, my, cx, 148, 560, 22)) state.opt_coop = !state.opt_coop;
                else if (hit_box(mx, my, cx, 178, 560, 22)) state.opt_fullscreen = !state.opt_fullscreen;
                else if (hit_box(mx, my, cx, 208, 560, 22)) state.opt_shortcuts = !state.opt_shortcuts;
            }

            draw_text(ren, cx, 238, "Display filter (Shift+F11 in game)", 1, 235, 235, 242);
            const int selected_display = state.opt_display;
            for (int i = 0; i < DISPLAY_PRESET_COUNT; ++i) {
                SDL_Rect rect = display_preset_rect(i);
                Button preset = {rect.x, rect.y, rect.w, rect.h, DISPLAY_PRESETS[i].label,
                                 selected_display == i, true};
                draw_button(ren, preset, mx, my);
                if (clicked && hit_box(mx, my, rect.x, rect.y, rect.w, rect.h)) {
                    state.opt_display = i;
                    state.display_dirty = true;
                }
            }

            const SDL_Rect& panels = SIDE_PANELS_RECT;
            if (clicked && hit_box(mx, my, panels.x, panels.y, panels.w, panels.h)) {
                state.opt_side_panels = !state.opt_side_panels;
                state.side_panels_dirty = true;
            }
            Button panels_toggle = {panels.x, panels.y, panels.w, panels.h,
                                    state.opt_side_panels ? "Side panels (widescreen) [On]"
                                                          : "Side panels (widescreen) [Off]",
                                    false, true};
            draw_button(ren, panels_toggle, mx, my);

            fill_rect(ren, cx, 400, 596, 56, 30, 29, 44);
            draw_rect(ren, cx, 400, 596, 56, 115, 72, 42);
            draw_text(ren, cx + 14, 406, "* Touchscreen: 2-tap path preview + drag-pan (pointer hidden)", 1, 210, 210, 224);
            draw_text(ren, cx + 14, 418, "* Gamepad D-Pad & Stick: menu focus + live animated boots", 1, 210, 210, 224);
            draw_text(ren, cx + 14, 430, "Install Location: ~/.local/share/warlords3-native-port", 1, 165, 195, 185);
            draw_text(ren, cx + 14, 442, "Launcher Command: ~/.local/bin/warlords3-native-port", 1, 95, 200, 155);
        } else if (cur_step == 3) {
            draw_text(ren, cx, 18, "INSTALLING WARLORDS III NATIVE PORT", 1, 245, 245, 250);
            draw_text(ren, cx, 38, "Please wait while Setup extracts data and installs realmrun...", 1, 165, 165, 182);

            int pct = state.progress_pct.load();
            draw_text(ren, cx, 94, state.get_status_line(), 1, 235, 235, 245, 64);

            fill_rect(ren, cx, 118, 596, 26, 16, 15, 24);
            draw_rect(ren, cx, 118, 596, 26, 138, 78, 36);
            int fill_w = (592 * pct) / 100;
            if (fill_w > 0) fill_rect(ren, cx + 2, 120, fill_w, 22, 45, 145, 110);
            std::string pct_str = std::to_string(pct) + "%";
            draw_text(ren, cx + 286, 127, pct_str, 1, 255, 255, 255);

            fill_rect(ren, cx, 160, 596, 250, 14, 13, 20);
            draw_rect(ren, cx, 160, 596, 250, 64, 62, 84);
            {
                std::lock_guard<std::mutex> lk(state.log_mtx);
                for (size_t i = 0; i < state.logs.size(); ++i) {
                    draw_text(ren, cx + 10, 172 + (int)i * 18, state.logs[i], 1, 185, 195, 210, 64);
                }
            }
        } else if (cur_step == 4) {
            draw_text(ren, cx, 18, "COMPLETING THE WARLORDS III SETUP WIZARD", 1, 245, 245, 250);
            draw_text(ren, cx, 38, "Warlords III: Darklords Rising (realmrun v" WARLORDS3_SETUP_VERSION ") is ready!", 1, 95, 205, 155);

            draw_text(ren, cx, 98, "Setup has finished installing Warlords III: Darklords Rising", 1, 230, 230, 240);
            draw_text(ren, cx, 118, "(Native 64-Bit C11 + SDL2 Port) on your computer.", 1, 230, 230, 240);

            fill_rect(ren, cx, 150, 596, 110, 30, 29, 44);
            draw_rect(ren, cx, 150, 596, 110, 80, 175, 125);
            draw_text(ren, cx + 16, 168, "HOW TO START THE GAME ANYTIME:", 1, 95, 205, 155);
            draw_text(ren, cx + 16, 192, "* Desktop App Menu: Click 'Warlords III: Darklords Rising'", 1, 220, 220, 232);
            draw_text(ren, cx + 16, 214, "* Terminal Command: ~/.local/bin/warlords3-native-port", 1, 220, 220, 232);
            draw_text(ren, cx + 16, 236, "* Includes 20 W3CP fixes by trixy + 1-8P Hotseat Co-op", 1, 220, 220, 232);

            draw_checkbox(ren, cx, 290, state.opt_launch_now, "Launch Warlords III: Darklords Rising now", mx, my);
            if (clicked && hit_box(mx, my, cx, 288, 560, 22)) {
                state.opt_launch_now = !state.opt_launch_now;
            }
        }

        draw_button(ren, btn_back, mx, my);
        draw_button(ren, btn_next, mx, my);
        draw_button(ren, btn_cancel, mx, my);

        if (clicked && !state.browser.active) {
            if (btn_back.enabled && hit_box(mx, my, btn_back.x, btn_back.y, btn_back.w, btn_back.h)) {
                if (worker.joinable()) worker.join();
                state.step = cur_step - 1;
            } else if (btn_next.enabled && hit_box(mx, my, btn_next.x, btn_next.y, btn_next.w, btn_next.h)) {
                if (cur_step < 2) {
                    state.step = cur_step + 1;
                } else if (cur_step == 2) {
                    if (worker.joinable()) worker.join();
                    state.step = 3;
                    state.install_running = true;
                    worker = std::thread(run_install_worker, &state);
                } else if (cur_step == 4) {
                    if (state.opt_launch_now) {
                        const char* hc = getenv("HOME");
                        if (hc && *hc) {
                            std::string lcmd = shell_quote(std::string(hc) + "/.local/bin/warlords3-native-port") + " >/dev/null 2>&1 &";
                            if (system(lcmd.c_str()) != 0) {}
                        }
                    }
                    running = false;
                }
            } else if (btn_cancel.enabled && hit_box(mx, my, btn_cancel.x, btn_cancel.y, btn_cancel.w, btn_cancel.h)) {
                running = false;
            }
        }

        if (state.show_focus) {
            NavRect ft[24];
            int fn = nav_collect(state, cur_step, ft, 24);
            if (fn > 0) {
                nav_sync(state, cur_step, fn);
                const NavRect& fr = ft[state.focus];
                draw_rect(ren, fr.x - 3, fr.y - 3, fr.w + 6, fr.h + 6, 255, 214, 96);
                draw_rect(ren, fr.x - 2, fr.y - 2, fr.w + 4, fr.h + 4, 255, 214, 96);
            }
        }
        SDL_RenderPresent(ren);

        if (shot_path && ++frame_count >= 5) {
            SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, WIN_W, WIN_H, 32, SDL_PIXELFORMAT_ARGB8888);
            if (surf) {
                if (SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch) == 0) {
                    SDL_SaveBMP(surf, shot_path);
                }
                SDL_FreeSurface(surf);
            }
            break;
        }
        SDL_Delay(16);
    }

    if (worker.joinable()) worker.join();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
