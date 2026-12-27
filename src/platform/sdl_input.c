/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sdl_input.h"
#include "sdl_loop.h"
#include "../core/controller.h"
#include "../core/input_backends.h"
#include "../core/mapper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <dirent.h>
#endif
#ifdef _WIN32
#include <ctype.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#ifdef __APPLE__
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#endif

static uint32_t g_preset_input_mask = 0;
static realmrun_input_backends g_input_backends;
static realmrun_ctrl_layout g_active_ctrl_layout;
static int g_active_ctrl_layout_init = 0;
static int g_ctrl_db_loaded = 0;
static int g_guard_synced = 0;
static Uint32 g_hw_probe_ms = 0;
static int g_hw_kbd = 0, g_hw_mouse = 0;
static SDL_GameController *g_open_pads[SDL_MAX_OPEN_PADS];
static SDL_Joystick       *g_open_joys[SDL_MAX_OPEN_PADS];
static SDL_JoystickID      g_open_pad_ids[SDL_MAX_OPEN_PADS];
static realmrun_ctrl_layout g_pad_layouts[SDL_MAX_OPEN_PADS];
static int g_pad_has_layout[SDL_MAX_OPEN_PADS];
static uint8_t g_pad_back_state[SDL_MAX_OPEN_PADS];
static uint32_t g_pad_btn_mask[SDL_MAX_OPEN_PADS];

static void sdl_refresh_input_present(void);

int realmrun_sdl_input_selected(uint32_t classes)
{
    static const uint32_t bits[REALMRUN_INPUT_CLASS_COUNT] = {
        REALMRUN_SDL_INPUT_CONTROLLER, REALMRUN_SDL_INPUT_TOUCH,
        REALMRUN_SDL_INPUT_MOUSE, REALMRUN_SDL_INPUT_KEYBOARD,
        REALMRUN_SDL_INPUT_PEN, REALMRUN_SDL_INPUT_JOYSTICK
    };
    if (!g_preset_input_mask) return 1;
    if (g_preset_input_mask & (REALMRUN_SDL_INPUT_TOUCH | REALMRUN_SDL_INPUT_KEYBOARD |
                               REALMRUN_SDL_INPUT_MOUSE)) {
        sdl_refresh_input_present();
        int guard = realmrun_input_guard_engaged(&g_input_backends);
        if (guard && !g_guard_synced) {
            g_guard_synced = 1;
            realmrun_sdl_input_sync_controllers();
        } else if (!guard && g_guard_synced) {
            g_guard_synced = 0;
            realmrun_sdl_input_sync_controllers();
        }
    }
    if (realmrun_input_guard_engaged(&g_input_backends)) return 1;
    for (int i = 0; i < REALMRUN_INPUT_CLASS_COUNT; i++)
        if ((classes & bits[i]) && realmrun_input_accepts(&g_input_backends,
                (realmrun_input_class)i, REALMRUN_INPUT_SCREEN_GAME)) return 1;
    return 0;
}

static void sdl_refresh_km_presence(void)
{
    Uint32 now = SDL_GetTicks() | 1u;
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
    if (g_hw_probe_ms == 0 || now - g_hw_probe_ms >= 500u) {
        g_hw_kbd = g_hw_mouse = 0;
#ifdef __linux__
        FILE *devices = fopen("/proc/bus/input/devices", "r");
        if (devices) {
            char line[512];
            int has_kbd_handler = 0, has_mouse_handler = 0, has_alpha_keys = 0;
            int proc_kbd = 0, proc_mouse = 0;
            while (fgets(line, sizeof(line), devices)) {
                if (line[0] == '\n' || line[0] == '\r') {
                    if (has_kbd_handler && has_alpha_keys) proc_kbd++;
                    if (has_mouse_handler) proc_mouse++;
                    has_kbd_handler = has_mouse_handler = has_alpha_keys = 0;
                } else if (strncmp(line, "H: Handlers=", 12) == 0) {
                    if (strstr(line, "kbd")) has_kbd_handler = 1;
                    if (strstr(line, "mouse")) has_mouse_handler = 1;
                } else if (strncmp(line, "B: KEY=", 7) == 0) {
                    char *word = line + 7, *end;
                    unsigned long long low64 = 0;
                    while (*word) {
                        unsigned long long value = strtoull(word, &end, 16);
                        if (end == word) break;
                        low64 = value;
                        word = end;
                    }
                    if ((low64 & 0x0000000003ff0000ULL) == 0x0000000003ff0000ULL)
                        has_alpha_keys = 1;
                }
            }
            if (has_kbd_handler && has_alpha_keys) proc_kbd++;
            if (has_mouse_handler) proc_mouse++;
            fclose(devices);
            g_hw_kbd = proc_kbd;
            g_hw_mouse = proc_mouse;
        } else {
            static const char *const k_input_dirs[] = {"/dev/input/by-id", "/dev/input/by-path"};
            for (size_t i = 0; i < sizeof(k_input_dirs) / sizeof(k_input_dirs[0]); i++) {
                DIR *dir = opendir(k_input_dirs[i]);
                struct dirent *entry;
                if (!dir) continue;
                while ((entry = readdir(dir)) != NULL) {
                    size_t len = strlen(entry->d_name);
                    if (len >= 10 && strcmp(entry->d_name + len - 10, "-event-kbd") == 0)
                        g_hw_kbd++;
                    if (len >= 12 && strcmp(entry->d_name + len - 12, "-event-mouse") == 0)
                        g_hw_mouse++;
                }
                closedir(dir);
            }
        }
#elif defined(_WIN32)
        UINT count = 0;
        if (GetRawInputDeviceList(NULL, &count, sizeof(RAWINPUTDEVICELIST)) == 0 && count) {
            RAWINPUTDEVICELIST *list = calloc(count, sizeof(*list));
            if (list) {
                UINT found = GetRawInputDeviceList(list, &count, sizeof(*list));
                if (found != (UINT)-1) {
                    for (UINT i = 0; i < found; i++) {
                        if (list[i].dwType == RIM_TYPEKEYBOARD) g_hw_kbd++;
                        if (list[i].dwType == RIM_TYPEMOUSE) g_hw_mouse++;
                    }
                }
                free(list);
            }
        }
#elif defined(__APPLE__)
        IOHIDManagerRef manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
        if (manager) {
            int page = kHIDPage_GenericDesktop;
            int usages[] = { kHIDUsage_GD_Keyboard, kHIDUsage_GD_Mouse };
            int *counts[] = { &g_hw_kbd, &g_hw_mouse };
            CFNumberRef page_number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page);
            for (int i = 0; page_number && i < 2; i++) {
                CFNumberRef usage = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &usages[i]);
                if (usage) {
                    const void *keys[] = { CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey) };
                    const void *values[] = { page_number, usage };
                    CFDictionaryRef match = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2,
                        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                    if (match) {
                        IOHIDManagerSetDeviceMatching(manager, match);
                        CFSetRef devices = IOHIDManagerCopyDevices(manager);
                        if (devices) {
                            *counts[i] = (int)CFSetGetCount(devices);
                            CFRelease(devices);
                        }
                        CFRelease(match);
                    }
                    CFRelease(usage);
                }
            }
            if (page_number) CFRelease(page_number);
            CFRelease(manager);
        }
#endif
        g_hw_probe_ms = now | 1u;
    }
#endif
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_KEYBOARD, g_hw_kbd);
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_MOUSE, g_hw_mouse);
}

static void sdl_refresh_input_present(void)
{
    sdl_refresh_km_presence();
    int pads = 0, joys = 0;
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        pads += g_open_pads[i] != NULL;
        joys += g_open_joys[i] != NULL;
    }
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_CONTROLLER, pads);
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_JOYSTICK, joys);
    int touches = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetNumTouchDevices() : 0;
    int real_touches = 0;
    for (int i = 0; i < touches; i++) {
#ifdef SDL_MOUSE_TOUCHID
        if (SDL_GetTouchDevice(i) != SDL_MOUSE_TOUCHID)
#else
        if (SDL_GetTouchDevice(i) != (SDL_TouchID)-1)
#endif
            real_touches++;
    }
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_TOUCH, real_touches);
}

static int sdl_mouse_input_allowed(Uint32 which)
{
    return realmrun_sdl_input_selected(which == SDL_TOUCH_MOUSEID ? REALMRUN_SDL_INPUT_TOUCH
                              : REALMRUN_SDL_INPUT_MOUSE);
}

int realmrun_sdl_input_event_allowed(const SDL_Event *ev)
{
    if (!ev) return 0;
    if (ev && (ev->type == SDL_CONTROLLERBUTTONDOWN || ev->type == SDL_CONTROLLERBUTTONUP) &&
        ev->cbutton.button <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
        int slot = realmrun_sdl_input_pad_slot(ev->cbutton.which);
        if (slot >= 0) {
            if (ev->type == SDL_CONTROLLERBUTTONDOWN)
                g_pad_btn_mask[slot] |= (1u << ev->cbutton.button);
            else
                g_pad_btn_mask[slot] &= ~(1u << ev->cbutton.button);
        }
    }
    if (g_preset_input_mask == 0)
        return 1;
    switch (ev->type) {
    case SDL_CONTROLLERDEVICEADDED:
    case SDL_CONTROLLERDEVICEREMOVED:
    case SDL_JOYDEVICEADDED:
    case SDL_JOYDEVICEREMOVED:
        return 1;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
    case SDL_TEXTINPUT:
        return realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_KEYBOARD);
    case SDL_FINGERDOWN:
    case SDL_FINGERUP:
    case SDL_FINGERMOTION:
#ifdef SDL_MOUSE_TOUCHID
        if (ev->tfinger.touchId == SDL_MOUSE_TOUCHID)
#else
        if (ev->tfinger.touchId == (SDL_TouchID)-1)
#endif
            return realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_MOUSE);
        if (g_input_backends.present[REALMRUN_INPUT_TOUCH] == 0)
            sdl_refresh_input_present();
        return realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_TOUCH);
    case SDL_MOUSEMOTION:
        return sdl_mouse_input_allowed(ev->motion.which);
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        return sdl_mouse_input_allowed(ev->button.which);
    case SDL_MOUSEWHEEL:
        return sdl_mouse_input_allowed(ev->wheel.which);
    default:
        /* SDL2 reserves adjacent ranges for joystick and controller events. */
        if (ev->type >= SDL_JOYAXISMOTION && ev->type < SDL_CONTROLLERAXISMOTION)
            return realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_JOYSTICK);
        if (ev->type >= SDL_CONTROLLERAXISMOTION && ev->type < SDL_FINGERDOWN)
            return realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER);
        return 1;
    }
}

static void sdl_close_controller_slot(int i)
{
    if (g_open_pads[i]) {
        SDL_GameControllerClose(g_open_pads[i]);
        g_open_pads[i] = NULL;
    }
    if (g_open_joys[i]) {
        SDL_JoystickClose(g_open_joys[i]);
        g_open_joys[i] = NULL;
    }
    g_open_pad_ids[i] = -1;
    g_pad_back_state[i] = PAD_BACK_UP;
    g_pad_btn_mask[i] = 0;
    g_pad_has_layout[i] = 0;
    sdl_refresh_input_present();
}

static void sdl_close_all_controllers(void)
{
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++)
        sdl_close_controller_slot(i);
}

void realmrun_sdl_input_reset(void)
{
    sdl_close_all_controllers();
    g_preset_input_mask = 0;
    g_active_ctrl_layout_init = 0;
    g_ctrl_db_loaded = 0;
    g_guard_synced = 0;
    g_hw_probe_ms = 0;
    g_hw_kbd = g_hw_mouse = 0;
}

static int sdl_read_ctrl_layout(const char *path, realmrun_ctrl_layout *layout)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    char buf[REALMRUN_CTRL_SERIAL_CAP];
    size_t len = fread(buf, 1, sizeof(buf), f);
    int ok = len > 0 && feof(f) && !ferror(f);
    fclose(f);
    return ok && realmrun_ctrl_layout_deserialize(buf, len, layout) == REALMRUN_OK;
}

static void sdl_load_controller_db_once(void)
{
    if (g_ctrl_db_loaded)
        return;
    g_ctrl_db_loaded = 1;
    char dir[REALMRUN_MAP_PATH_MAX];
    char path[REALMRUN_MAP_PATH_MAX];
    const char *xdg = SDL_getenv("XDG_CONFIG_HOME");
    const char *home = SDL_getenv("HOME");
    int len = xdg && *xdg ? snprintf(dir, sizeof(dir), "%s/realmrun", xdg)
            : home && *home ? snprintf(dir, sizeof(dir), "%s/.config/realmrun", home) : 0;
    int have_dir = len > 0 && (size_t)len < sizeof(dir);
    const char *db = SDL_getenv("REALMRUN_GAMECONTROLLERDB");
    if ((!db || !*db || SDL_GameControllerAddMappingsFromFile(db) < 0) && have_dir &&
        (size_t)snprintf(path, sizeof(path), "%s/gamecontrollerdb.txt", dir) < sizeof(path))
        (void)SDL_GameControllerAddMappingsFromFile(path);
}

void realmrun_sdl_input_init_ctrl_layout(const char *id)
{
    char dir[REALMRUN_MAP_PATH_MAX];
    char path[REALMRUN_MAP_PATH_MAX];
    const char *xdg = SDL_getenv("XDG_CONFIG_HOME");
    const char *home = SDL_getenv("HOME");
    int len = xdg && *xdg ? snprintf(dir, sizeof(dir), "%s/realmrun", xdg)
            : home && *home ? snprintf(dir, sizeof(dir), "%s/.config/realmrun", home) : 0;
    int have_dir = len > 0 && (size_t)len < sizeof(dir);

    g_active_ctrl_layout = *realmrun_ctrl_layout_claw_default();
    g_active_ctrl_layout_init = 1;
    if (!*id || strcmp(id, "claw-default") == 0)
        return;
    size_t id_len = strlen(id);
    if (id[0] == '/'
#ifdef _WIN32
        || id[0] == '\\' || (isalpha((unsigned char)id[0]) && id[1] == ':')
#endif
       ) {
        if (sdl_read_ctrl_layout(id, &g_active_ctrl_layout))
            return;
    } else if (!strpbrk(id, "/\\") && !strstr(id, "..") && have_dir &&
               (size_t)snprintf(path, sizeof(path), "%s/controllers/%s%s", dir, id,
                   id_len >= 7 && strcmp(id + id_len - 7, ".layout") == 0 ? "" : ".layout") < sizeof(path) &&
               sdl_read_ctrl_layout(path, &g_active_ctrl_layout)) {
        return;
    }
    fprintf(stderr, "realmrun: could not load controller layout '%s'; using claw-default\n", id);
}

void realmrun_sdl_input_sync_controllers(void)
{
    sdl_refresh_input_present();
    int sel_controller = g_preset_input_mask == 0 || (g_preset_input_mask & REALMRUN_SDL_INPUT_CONTROLLER);
    int sel_joystick = g_preset_input_mask == 0 || (g_preset_input_mask & REALMRUN_SDL_INPUT_JOYSTICK);
    int guard = g_preset_input_mask != 0 && realmrun_input_guard_engaged(&g_input_backends);
    int allow_controller = sel_controller || guard;
    int allow_joystick = sel_joystick || guard;
    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER) &&
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
        return;
    SDL_GameControllerEventState(SDL_ENABLE);
    SDL_JoystickEventState(SDL_ENABLE);
    if (!allow_controller && !allow_joystick) {
        sdl_close_all_controllers();
        return;
    }
    sdl_load_controller_db_once();
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        if ((g_open_pads[i] && (!allow_controller || !SDL_GameControllerGetAttached(g_open_pads[i]))) ||
            (g_open_joys[i] && (!allow_joystick ||
                                !SDL_JoystickGetAttached(g_open_joys[i]))))
            sdl_close_controller_slot(i);
    }
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        if (id < 0)
            continue;
        int slot = -1;
        int j;
        for (j = 0; j < SDL_MAX_OPEN_PADS; j++) {
            if (g_open_pads[j] || g_open_joys[j]) {
                if (g_open_pad_ids[j] == id)
                    break;
            } else if (slot < 0) {
                slot = j;
            }
        }
        if (j < SDL_MAX_OPEN_PADS)
            continue;
        realmrun_map_profile prof;
        int have_profile = 0;
        if (allow_controller) {
            char guid[REALMRUN_GUID_MAX];
            SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i), guid, sizeof(guid));
            have_profile = realmrun_map_profile_load(guid, &prof) == REALMRUN_OK;
            if (have_profile && prof.sdl_mapping[0])
                (void)SDL_GameControllerAddMapping(prof.sdl_mapping);
        }
        if (slot < 0 && ((sel_joystick && !sel_controller) ||
                         (sel_controller && SDL_IsGameController(i)) ||
                         (sel_joystick && !SDL_IsGameController(i)))) {
            for (int k = 0; k < SDL_MAX_OPEN_PADS; k++) {
                if ((g_open_pads[k] && !sel_controller) ||
                    (g_open_joys[k] && !sel_joystick)) {
                    sdl_close_controller_slot(k);
                    slot = k;
                    break;
                }
            }
        }
        if (slot < 0)
            continue;
        if (sel_joystick && !sel_controller) {
            g_open_joys[slot] = SDL_JoystickOpen(i);
        } else if (allow_controller && SDL_IsGameController(i)) {
            g_open_pads[slot] = SDL_GameControllerOpen(i);
            if (g_open_pads[slot] && have_profile) {
                g_pad_layouts[slot] = prof.layout;
                g_pad_has_layout[slot] = 1;
            }
        } else if (allow_joystick) {
            g_open_joys[slot] = SDL_JoystickOpen(i);
        }
        if (g_open_pads[slot] || g_open_joys[slot])
            g_open_pad_ids[slot] = id;
    }
    sdl_refresh_input_present();
    if (g_preset_input_mask != 0 && !realmrun_input_guard_engaged(&g_input_backends)) {
        for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
            if ((g_open_pads[i] && !sel_controller) || (g_open_joys[i] && !sel_joystick))
                sdl_close_controller_slot(i);
        }
    }
}

int realmrun_sdl_input_has_controller(void)
{
    if (!realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER | REALMRUN_SDL_INPUT_JOYSTICK)) return 0;
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++)
        if (g_open_pads[i] || g_open_joys[i]) return 1;
    return 0;
}

int realmrun_sdl_input_handle_hotplug(const SDL_Event *ev)
{
    if (ev->type == SDL_CONTROLLERDEVICEADDED || ev->type == SDL_JOYDEVICEADDED) {
        realmrun_sdl_input_sync_controllers();
        return 1;
    }
    if (ev->type == SDL_CONTROLLERDEVICEREMOVED || ev->type == SDL_JOYDEVICEREMOVED) {
        SDL_JoystickID id = ev->type == SDL_CONTROLLERDEVICEREMOVED
            ? ev->cdevice.which : ev->jdevice.which;
        for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
            if ((g_open_pads[i] || g_open_joys[i]) && g_open_pad_ids[i] == id) {
                sdl_close_controller_slot(i);
                break;
            }
        }
        realmrun_sdl_input_sync_controllers();
        return 1;
    }
    return 0;
}

static int sdl_pad_layer(int slot, const realmrun_ctrl_layout *layout, int use_event_state, int exclude_btn)
{
    if (slot < 0 || !g_open_pads[slot]) return 0;
    for (int b = 0; b <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT; b++) {
        if (b == exclude_btn) continue;
        realmrun_ctrl_button cb = (b == SDL_CONTROLLER_BUTTON_GUIDE)
            ? REALMRUN_CBTN_BACK : (realmrun_ctrl_button)b;
        if (layout->layers[0].buttons[cb].kind == REALMRUN_CA_LAYER_SHIFT &&
            (use_event_state ? (g_pad_btn_mask[slot] & (1u << b)) != 0u :
             SDL_GameControllerGetButton(g_open_pads[slot], (SDL_GameControllerButton)b)))
            return 1;
    }
    return 0;
}

static void sdl_layout_menu_coverage(const realmrun_ctrl_layout *layout, int *has_confirm, int *has_back, int *has_dir)
{
    int ov_c = 0, ov_b = 0, ov_d[4] = {0, 0, 0, 0};
    for (int pass = 0; pass < 7; pass++) {
        *has_confirm = 0; *has_back = 0;
        for (int i = 0; i < 4; i++) has_dir[i] = 0;
        for (int b = 0; b < REALMRUN_CBTN_COUNT; b++) {
            int overridden = (ov_c && (b == REALMRUN_CBTN_A || b == REALMRUN_CBTN_START)) ||
                (ov_b && (b == REALMRUN_CBTN_B || b == REALMRUN_CBTN_BACK)) ||
                (ov_d[0] && b == REALMRUN_CBTN_DPAD_UP) ||
                (ov_d[1] && b == REALMRUN_CBTN_DPAD_DOWN) ||
                (ov_d[2] && b == REALMRUN_CBTN_DPAD_LEFT) ||
                (ov_d[3] && b == REALMRUN_CBTN_DPAD_RIGHT);
            if (overridden) continue;
            const realmrun_ctrl_binding *binding = &layout->layers[0].buttons[b];
            if (binding->kind == REALMRUN_CA_MOUSE_LEFT ||
                (binding->kind == REALMRUN_CA_KEY && binding->mods == 0 &&
                 (binding->key == REALMRUN_KEY_ENTER || binding->key == REALMRUN_KEY_SPACE))) *has_confirm = 1;
            if (binding->kind == REALMRUN_CA_MOUSE_RIGHT ||
                (binding->kind == REALMRUN_CA_KEY && binding->mods == 0 &&
                 (binding->key == REALMRUN_KEY_ESC || (b == REALMRUN_CBTN_BACK && binding->key == REALMRUN_KEY_F5)))) *has_back = 1;
            if (binding->kind != REALMRUN_CA_KEY || binding->mods != 0) continue;
            if (binding->key == REALMRUN_KEY_UP || (b == REALMRUN_CBTN_DPAD_UP && binding->key == 'H')) has_dir[0] = 1;
            if (binding->key == REALMRUN_KEY_DOWN || (b == REALMRUN_CBTN_DPAD_DOWN && binding->key == REALMRUN_KEY_INSERT)) has_dir[1] = 1;
            if (binding->key == REALMRUN_KEY_LEFT || (b == REALMRUN_CBTN_DPAD_LEFT && binding->key == REALMRUN_KEY_END)) has_dir[2] = 1;
            if (binding->key == REALMRUN_KEY_RIGHT || (b == REALMRUN_CBTN_DPAD_RIGHT && binding->key == 'S')) has_dir[3] = 1;
        }
        int nc = !*has_confirm, nb = !*has_back;
        int nd[4] = {!has_dir[0], !has_dir[1], !has_dir[2], !has_dir[3]};
        if (nc == ov_c && nb == ov_b && nd[0] == ov_d[0] && nd[1] == ov_d[1] &&
            nd[2] == ov_d[2] && nd[3] == ov_d[3]) break;
        ov_c = nc; ov_b = nb;
        for (int i = 0; i < 4; i++) ov_d[i] = nd[i];
    }
}

int realmrun_sdl_input_extract_pad_nav(const SDL_Event *ev,
                               int *dx, int *dy,
                               int *btn_a, int *btn_b,
                               int *btn_x, int *btn_y,
                               int *btn_start, int *btn_back,
                               int *btn_lb, int *btn_rb)
{
    *dx = 0; *dy = 0;
    *btn_a = 0; *btn_b = 0; *btn_x = 0; *btn_y = 0;
    *btn_start = 0; *btn_back = 0; *btn_lb = 0; *btn_rb = 0;
    if (!ev || !realmrun_sdl_input_event_allowed(ev)) return 0;

    if (realmrun_sdl_input_handle_hotplug(ev))
        return 0;
    if (ev->type == SDL_CONTROLLERBUTTONDOWN) {
        if (g_active_ctrl_layout_init) {
            if (ev->cbutton.button > SDL_CONTROLLER_BUTTON_DPAD_RIGHT) return 0;
            realmrun_ctrl_button cbtn;
            switch (ev->cbutton.button) {
            case SDL_CONTROLLER_BUTTON_GUIDE: cbtn = REALMRUN_CBTN_BACK; break;
            default: cbtn = (realmrun_ctrl_button)ev->cbutton.button; break;
            }
            const realmrun_ctrl_layout *layout = &g_active_ctrl_layout;
            int slot = realmrun_sdl_input_pad_slot(ev->cbutton.which);
            for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
                if (g_open_pad_ids[i] == ev->cbutton.which && g_pad_has_layout[i]) {
                    layout = &g_pad_layouts[i];
                    break;
                }
            }
            int layer = sdl_pad_layer(slot, layout, 1, (int)ev->cbutton.button);
            const realmrun_ctrl_binding *binding = &layout->layers[layer].buttons[cbtn];
            if (layer && binding->kind == REALMRUN_CA_INHERIT)
                binding = &layout->layers[0].buttons[cbtn];
            if (layer == 0) {
                int has_confirm, has_back, has_dir[4];
                sdl_layout_menu_coverage(layout, &has_confirm, &has_back, has_dir);
                if (!has_confirm && (ev->cbutton.button == SDL_CONTROLLER_BUTTON_A ||
                                 ev->cbutton.button == SDL_CONTROLLER_BUTTON_START)) {
                    if (ev->cbutton.button == SDL_CONTROLLER_BUTTON_A) *btn_a = 1;
                    else *btn_start = 1;
                    return 1;
                }
                if (!has_back && (ev->cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                              ev->cbutton.button == SDL_CONTROLLER_BUTTON_BACK ||
                              ev->cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE)) {
                    if (ev->cbutton.button == SDL_CONTROLLER_BUTTON_B) *btn_b = 1;
                    else *btn_back = 1;
                    return 1;
                }
                if (!has_dir[0] && ev->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP) { *dy = -1; return 1; }
                if (!has_dir[1] && ev->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN) { *dy = 1; return 1; }
                if (!has_dir[2] && ev->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) { *dx = -1; return 1; }
                if (!has_dir[3] && ev->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) { *dx = 1; return 1; }
            }
            if (binding->kind == REALMRUN_CA_MOUSE_LEFT) { *btn_a = 1; return 1; }
            if (binding->kind == REALMRUN_CA_MOUSE_RIGHT) { *btn_b = 1; return 1; }
            /* Stock claw-default binds RB to LAYER_SHIFT; keep physical RB as menu tab-next
             * (matching LB/LCTRL below) while custom layer-shift buttons remain pure modifiers. */
            if (cbtn == REALMRUN_CBTN_RB && binding->kind == REALMRUN_CA_LAYER_SHIFT) { *btn_rb = 1; return 1; }
            if (binding->kind == REALMRUN_CA_KEY && binding->mods == 0) {
                /* The stock layout uses gameplay shortcuts for menu navigation. */
                if (cbtn == REALMRUN_CBTN_DPAD_UP && binding->key == 'H') { *dy = -1; return 1; }
                if (cbtn == REALMRUN_CBTN_DPAD_DOWN && binding->key == REALMRUN_KEY_INSERT) { *dy = 1; return 1; }
                if (cbtn == REALMRUN_CBTN_DPAD_LEFT && binding->key == REALMRUN_KEY_END) { *dx = -1; return 1; }
                if (cbtn == REALMRUN_CBTN_DPAD_RIGHT && binding->key == 'S') { *dx = 1; return 1; }
                if (cbtn == REALMRUN_CBTN_Y && binding->key == 'P') { *btn_y = 1; return 1; }
                if (cbtn == REALMRUN_CBTN_BACK && binding->key == REALMRUN_KEY_F5) { *btn_back = 1; return 1; }
                if (cbtn == REALMRUN_CBTN_LB && binding->key == REALMRUN_KEY_LCTRL) { *btn_lb = 1; return 1; }
                switch (binding->key) {
                case REALMRUN_KEY_UP: *dy = -1; return 1;
                case REALMRUN_KEY_DOWN: *dy = 1; return 1;
                case REALMRUN_KEY_LEFT: *dx = -1; return 1;
                case REALMRUN_KEY_RIGHT: *dx = 1; return 1;
                case REALMRUN_KEY_ENTER: case REALMRUN_KEY_SPACE: *btn_start = 1; return 1;
                case REALMRUN_KEY_ESC: *btn_back = 1; return 1;
                case REALMRUN_KEY_TAB: case 'N': case 'n': *btn_x = 1; return 1;
                case 'M': case 'H': case 'Q': case 'I': case 'L': case 'F': case 'C': case 'R':
                case 'm': case 'h': case 'q': case 'i': case 'l': case 'f': case 'c': case 'r':
                    *btn_y = 1; return 1;
                case REALMRUN_KEY_PAGEUP: case '-': case '[': *btn_lb = 1; return 1;
                case REALMRUN_KEY_PAGEDOWN: case '=': case ']': *btn_rb = 1; return 1;
                default: break;
                }
            }
            return 0;
        }
        switch (ev->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP:       *dy = -1; return 1;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     *dy =  1; return 1;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     *dx = -1; return 1;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    *dx =  1; return 1;
        case SDL_CONTROLLER_BUTTON_A:             *btn_a = 1; return 1;
        case SDL_CONTROLLER_BUTTON_B:             *btn_b = 1; return 1;
        case SDL_CONTROLLER_BUTTON_X:             *btn_x = 1; return 1;
        case SDL_CONTROLLER_BUTTON_Y:             *btn_y = 1; return 1;
        case SDL_CONTROLLER_BUTTON_START:         *btn_start = 1; return 1;
        case SDL_CONTROLLER_BUTTON_BACK:
        case SDL_CONTROLLER_BUTTON_GUIDE:         *btn_back = 1; return 1;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  *btn_lb = 1; return 1;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: *btn_rb = 1; return 1;
        default: return 0;
        }
    }
    /* Note: SDL_CONTROLLERAXISMOTION is intentionally NOT converted to D-pad
     * steps here; the analog stick smoothly moves the software mouse cursor
     * via sdl_poll_stick_cursor() while D-pad/buttons keep cursor_visible=0. */
    /* Raw SDL_Joystick fallback for controllers not in SDL_GameController DB */
    if (ev->type == SDL_JOYHATMOTION &&
        SDL_GameControllerFromInstanceID(ev->jhat.which) == NULL) {
        if (ev->jhat.value & SDL_HAT_UP)    { *dy = -1; return 1; }
        if (ev->jhat.value & SDL_HAT_DOWN)  { *dy =  1; return 1; }
        if (ev->jhat.value & SDL_HAT_LEFT)  { *dx = -1; return 1; }
        if (ev->jhat.value & SDL_HAT_RIGHT) { *dx =  1; return 1; }
    }
    if (ev->type == SDL_JOYBUTTONDOWN &&
        SDL_GameControllerFromInstanceID(ev->jbutton.which) == NULL) {
        switch (ev->jbutton.button) {
        case 0: *btn_a = 1; return 1;
        case 1: *btn_b = 1; return 1;
        case 2: *btn_x = 1; return 1;
        case 3: *btn_y = 1; return 1;
        case 4: *btn_lb = 1; return 1;
        case 5: *btn_rb = 1; return 1;
        case 6: *btn_back = 1; return 1;
        case 7: *btn_start = 1; return 1;
        default: return 0;
        }
    }
    return 0;
}

void realmrun_sdl_input_set_mask(uint32_t mask)
{
    static int pen_warning_logged;
    realmrun_input_set set = {0};
    set.selected[REALMRUN_INPUT_CONTROLLER] = !!(mask & REALMRUN_SDL_INPUT_CONTROLLER);
    set.selected[REALMRUN_INPUT_JOYSTICK] = !!(mask & REALMRUN_SDL_INPUT_JOYSTICK);
    set.selected[REALMRUN_INPUT_TOUCH] = !!(mask & REALMRUN_SDL_INPUT_TOUCH);
    set.selected[REALMRUN_INPUT_MOUSE] = !!(mask & REALMRUN_SDL_INPUT_MOUSE);
    set.selected[REALMRUN_INPUT_KEYBOARD] = !!(mask & REALMRUN_SDL_INPUT_KEYBOARD);
    set.selected[REALMRUN_INPUT_PEN] = !!(mask & REALMRUN_SDL_INPUT_PEN);
    g_preset_input_mask = mask;
    realmrun_input_backends_init(&g_input_backends, &set);
    sdl_refresh_input_present();
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_MOUSE, 0);
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_KEYBOARD, 0);
    realmrun_input_set_present(&g_input_backends, REALMRUN_INPUT_PEN, 0);
    if ((mask & REALMRUN_SDL_INPUT_PEN) && !pen_warning_logged) {
        fprintf(stderr, "realmrun: SDL2 has no separate pen stream; D-015 lock-out fallback applies if no other selected device is present\n");
        pen_warning_logged = 1;
    }
}
SDL_GameController *realmrun_sdl_input_pad_at(int slot)
{
    return slot >= 0 && slot < SDL_MAX_OPEN_PADS ? g_open_pads[slot] : NULL;
}
SDL_Joystick *realmrun_sdl_input_joy_at(int slot)
{
    return slot >= 0 && slot < SDL_MAX_OPEN_PADS ? g_open_joys[slot] : NULL;
}
int realmrun_sdl_input_pad_slot(SDL_JoystickID which)
{
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++)
        if (g_open_pads[i] && g_open_pad_ids[i] == which) return i;
    return -1;
}
uint8_t *realmrun_sdl_input_pad_back_state(int slot)
{
    return slot >= 0 && slot < SDL_MAX_OPEN_PADS ? &g_pad_back_state[slot] : NULL;
}

int realmrun_sdl_input_stick_for_role(int slot, realmrun_ctrl_stick_role role, int *out_x, int *out_y)
{
    if (out_x) *out_x = 0;
    if (out_y) *out_y = 0;
    if (slot < 0 || slot >= SDL_MAX_OPEN_PADS || !g_open_pads[slot] ||
        !realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER)) return 0;
    const realmrun_ctrl_layout *layout = g_pad_has_layout[slot] ? &g_pad_layouts[slot] :
        (g_active_ctrl_layout_init ? &g_active_ctrl_layout : realmrun_ctrl_layout_claw_default());
    int layer = sdl_pad_layer(slot, layout, 0, -1);
    int best_x = 0, best_y = 0, best_mag = 0;
    for (int s = 0; s < REALMRUN_CSTICK_COUNT; s++) {
        realmrun_ctrl_stick_role assigned = layout->layers[layer].sticks[s];
        if (layer && assigned == REALMRUN_CROLE_INHERIT) assigned = layout->layers[0].sticks[s];
        if (assigned != role) continue;
        int x = SDL_GameControllerGetAxis(g_open_pads[slot], s == REALMRUN_CSTICK_LEFT ?
                                         SDL_CONTROLLER_AXIS_LEFTX : SDL_CONTROLLER_AXIS_RIGHTX);
        int y = SDL_GameControllerGetAxis(g_open_pads[slot], s == REALMRUN_CSTICK_LEFT ?
                                         SDL_CONTROLLER_AXIS_LEFTY : SDL_CONTROLLER_AXIS_RIGHTY);
        int mag = (x < 0 ? -x : x) + (y < 0 ? -y : y);
        if ((x < -8500 || x > 8500 || y < -8500 || y > 8500) && mag > best_mag) {
            best_x = x; best_y = y; best_mag = mag;
        }
    }
    if (out_x) *out_x = best_x;
    if (out_y) *out_y = best_y;
    return best_mag > 0;
}

int realmrun_sdl_input_left_stick_deflected(int *out_ax, int *out_ay)
{
    if (out_ax) *out_ax = 0;
    if (out_ay) *out_ay = 0;
    if (!realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER | REALMRUN_SDL_INPUT_JOYSTICK)) return 0;
    const int deadzone = 8500;
    int best_ax = 0, best_ay = 0, best_mag = 0;
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        if (realmrun_sdl_input_pad_at(i) && realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER)) {
            int lx, ly;
            realmrun_sdl_input_stick_for_role(i, REALMRUN_CROLE_POINTER, &lx, &ly);
            int lmag = (lx < 0 ? -lx : lx) + (ly < 0 ? -ly : ly);
            if (((lx < -deadzone || lx > deadzone) ||
                 (ly < -deadzone || ly > deadzone)) && lmag > best_mag) {
                best_ax = lx;
                best_ay = ly;
                best_mag = lmag;
            }
        } else if (realmrun_sdl_input_joy_at(i) && realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_JOYSTICK)) {
            int ax = SDL_JoystickGetAxis(realmrun_sdl_input_joy_at(i), 0);
            int ay = SDL_JoystickGetAxis(realmrun_sdl_input_joy_at(i), 1);
            int mag = (ax < 0 ? -ax : ax) + (ay < 0 ? -ay : ay);
            if (((ax < -deadzone || ax > deadzone) ||
                 (ay < -deadzone || ay > deadzone)) && mag > best_mag) {
                best_ax = ax;
                best_ay = ay;
                best_mag = mag;
            }
        }
    }
    if (out_ax) *out_ax = best_ax;
    if (out_ay) *out_ay = best_ay;
    return best_mag > 0 ? 1 : 0;
}

int realmrun_sdl_input_right_stick_deflected(int *out_ax, int *out_ay)
{
    if (out_ax) *out_ax = 0;
    if (out_ay) *out_ay = 0;
    if (!realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER | REALMRUN_SDL_INPUT_JOYSTICK)) return 0;
    const int deadzone = 8500;
    int best_ax = 0, best_ay = 0, best_mag = 0;
    for (int i = 0; i < SDL_MAX_OPEN_PADS; i++) {
        if (realmrun_sdl_input_pad_at(i) && realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_CONTROLLER)) {
            int rx, ry;
            realmrun_sdl_input_stick_for_role(i, REALMRUN_CROLE_SCROLL, &rx, &ry);
            int rmag = (rx < 0 ? -rx : rx) + (ry < 0 ? -ry : ry);
            if (((rx < -deadzone || rx > deadzone) ||
                 (ry < -deadzone || ry > deadzone)) && rmag > best_mag) {
                best_ax = rx;
                best_ay = ry;
                best_mag = rmag;
            }
        } else if (realmrun_sdl_input_joy_at(i) && realmrun_sdl_input_selected(REALMRUN_SDL_INPUT_JOYSTICK) &&
                   SDL_JoystickNumAxes(realmrun_sdl_input_joy_at(i)) >= 4) {
            int rx = SDL_JoystickGetAxis(realmrun_sdl_input_joy_at(i), 2);
            int ry = SDL_JoystickGetAxis(realmrun_sdl_input_joy_at(i), 3);
            int rmag = (rx < 0 ? -rx : rx) + (ry < 0 ? -ry : ry);
            if (((rx < -deadzone || rx > deadzone) ||
                 (ry < -deadzone || ry > deadzone)) && rmag > best_mag) {
                best_ax = rx;
                best_ay = ry;
                best_mag = rmag;
            }
        }
    }
    if (out_ax) *out_ax = best_ax;
    if (out_ay) *out_ay = best_ay;
    return best_mag > 0 ? 1 : 0;
}
