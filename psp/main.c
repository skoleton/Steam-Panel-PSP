#include "image_store.h"
#include "locale.h"
#define SDL_MAIN_HANDLED
#include "view.h"
#include "keyboard.h"
#include "panel_power.h"
#include "downloads.h"
#include "backgrounds.h"
#include "background_player.h"
#include "bitmap_font.h"
#include "favorites.h"
#include "screenshot.h"
#include <stdlib.h>
#include "debug_info.h"
#include "diagnostic_log.h"
#include "notice_audio.h"
#include "status_notice.h"
#include <SDL_image.h>
#include <pspctrl.h>
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspnet_apctl.h>
#include <psppower.h>
#include <psprtc.h>
#include <psputility_netparam.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

PSP_MODULE_INFO("Steam Panel", 0, 1, 5);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);
#ifndef STEAM_PANEL_HEAP_KIB
#define STEAM_PANEL_HEAP_KIB 8192
#endif
PSP_HEAP_SIZE_KB(STEAM_PANEL_HEAP_KIB);

static Network net;
static int profile_tab;
static Uint32 tab_slide;
enum { TAB_SLIDE_MS = 300 };
static char background_file[BACKGROUND_FILE_BYTES + 1];
static unsigned background_revision;
static BackgroundEntry *custom_backgrounds;
static int custom_background_count, custom_background_capacity;
static const BackgroundEntry presets[] = {
    {"endless-summer.pbg", "Endless Summer - Retrowave 2"},
    {"symbols.pbg", "Symbols - CLeM"},
    {"muse-radio.pbg", "MUSE RADIO - Muse Dash"},
    {"desktop-angel.pbg", "Desktop Angel - NEEDY GIRL OVERDOSE"},
    {"russells-lab.pbg", "Russell's Lab - Half-Life: Alyx"}
};
enum { BACKGROUND_OFF, BACKGROUND_GET, BACKGROUND_FIRST };
static struct {
    SDL_Thread *thread;
    SDL_atomic_t done, receiving;
    BackgroundResult result;
    char code[33], saved[BACKGROUND_FILE_BYTES + 1];
} background_transfer;

static char folder[360] = "ms0:/PSP/GAME/SteamPanel";
static char preferences[420], favorites_path[420], log_path[420];
static int log_enabled;
static int theme, transition, page, destination, count, revision = -1;
static int panel_opacity = 30, draft_panel_opacity;
static int panel_outlines = 1, draft_panel_outlines;
enum ThemeOption { THEME_OPACITY = THEME_COUNT, THEME_OUTLINES, THEME_OPTIONS };
enum SettingsItem { THEME, TRANSITION, WIFI, BRIGHTNESS, CHARGING, API_SETTINGS, BRIDGE_SETTINGS, LANGUAGE, EXTREME_SAVER, LOG_SETTINGS, UPDATE_SETTINGS, BACKGROUND_SETTINGS };
enum SettingsSection { SECTION_APPEARANCE, SECTION_CONNECTIONS, SECTION_POWER, SECTION_SYSTEM };
enum ConnectionRow { CONNECTION_WIFI, CONNECTION_API, CONNECTION_BRIDGE };
static const struct {
    TextKey title;
    enum SettingsItem items[4];
    int count;
} settings_sections[] = {
    [SECTION_APPEARANCE] = {TEXT_SETTINGS_APPEARANCE, {THEME, BACKGROUND_SETTINGS, TRANSITION, LANGUAGE}, 4},
    [SECTION_CONNECTIONS] = {TEXT_SETTINGS_CONNECTIONS,
        {[CONNECTION_WIFI] = WIFI, [CONNECTION_API] = API_SETTINGS, [CONNECTION_BRIDGE] = BRIDGE_SETTINGS}, 3},
    [SECTION_POWER] = {TEXT_SETTINGS_POWER, {BRIGHTNESS, CHARGING, EXTREME_SAVER}, 3},
    [SECTION_SYSTEM] = {TEXT_SETTINGS_SYSTEM, {LOG_SETTINGS, UPDATE_SETTINGS}, 2}
};
static const TextKey setting_titles[] = {
    [THEME] = TEXT_THEME, [TRANSITION] = TEXT_ANIMATION, [WIFI] = TEXT_WIFI_MENU,
    [BRIGHTNESS] = TEXT_BRIGHTNESS, [CHARGING] = TEXT_CHARGE, [API_SETTINGS] = TEXT_SETTINGS_API,
    [BRIDGE_SETTINGS] = TEXT_BRIDGE_CUSTOM, [LANGUAGE] = TEXT_LANGUAGE,
    [EXTREME_SAVER] = TEXT_SAVER_TITLE, [LOG_SETTINGS] = TEXT_LOG_TITLE,
    [UPDATE_SETTINGS] = TEXT_UPDATE_TITLE, [BACKGROUND_SETTINGS] = TEXT_BACKGROUND
};
static int settings_section, settings_section_rows[SDL_arraysize(settings_sections)], help_top;
static enum SettingsItem selected_setting(void)
{
    return settings_sections[settings_section].items[settings_section_rows[settings_section]];
}
enum OptionMenu { OPTIONS_NONE, OPTIONS_THEME, OPTIONS_TRANSITION, OPTIONS_BRIGHTNESS, OPTIONS_CHARGE, OPTIONS_API, OPTIONS_BRIDGE, OPTIONS_LANGUAGE, OPTIONS_SAVER, OPTIONS_LOG, OPTIONS_UPDATE, OPTIONS_BACKGROUND };
enum LogOption { LOG_TOGGLE, LOG_CLEAR, LOG_COUNT };
enum ApiOption { API_KEY, API_ID, API_ALERTS, API_ALERT_TIME, API_ACHIEVEMENTS, API_ACHIEVEMENT_WAIT,
    API_ACHIEVEMENT_SPEED, API_PAGE_TIME, API_REFRESH, API_PROFILE_REFRESH, API_COUNT };
enum BridgeOption { BRIDGE_MASTER, BRIDGE_DOWNLOADS, BRIDGE_TRANSITION, BRIDGE_PAIR, BRIDGE_CODE, BRIDGE_RETRY_OPTION, BRIDGE_COUNT };
static int settings, settings_help, wifi_requested, direction = 1;
static int option_menu, option;
static int brightness, charge_enabled = 1, charge_high = 80, charge_low = 10;
static int draft_brightness, draft_enabled, draft_high, draft_low;
static int power_available;
static int extreme_saver;
static unsigned power_status;
static Downloads downloads = { .net = &net, .bridge_enabled = 1, .enabled = 1, .status = { .state = -1 } };
static int remembered_wifi, notices_enabled = 1, notice_seconds = 5, achievements_enabled = 1;
static int achievement_wait = 10, achievement_speed = 22, page_seconds = 5, panel_ms = 420;
static int profile_refresh_minutes = 5;
static int api_refresh_seconds = STEAM_PRESENCE_MIN_SECONDS;
static SDL_Thread *download_worker;
static Uint32 pairing_started;
static Uint32 hold, slide;
static Friend current[ROWS], incoming[ROWS];
static FavoriteFriends favorites, draft_favorites;
static Uint16 roster_order[MAX_FRIENDS];
static int playing_count, picking_friends, picked_row;
static char status[160];
static char settings_status[140];
static SDL_Thread *worker;
static int auto_wifi;
static Uint32 auto_wifi_since, custom_save_at;
static void save_preferences(void);

static void path(char *buffer, size_t cap, const char *name)
{
    snprintf(buffer, cap, "%s/%s", folder, name);
}

static int background_count(void)
{
    return BACKGROUND_FIRST + SDL_arraysize(presets) + custom_background_count;
}

static const BackgroundEntry *background_entry(int row)
{
    row -= BACKGROUND_FIRST;
    if (row < 0) return NULL;
    if (row < (int)SDL_arraysize(presets)) return &presets[row];
    return &custom_backgrounds[row - SDL_arraysize(presets)];
}

static int compare_backgrounds(const void *a, const void *b)
{
    const BackgroundEntry *first = a, *second = b;
    int by_title = SDL_strcasecmp(first->title, second->title);
    return by_title ? by_title : SDL_strcasecmp(first->file, second->file);
}

static int scan_backgrounds(void)
{
    char directory[384];
    snprintf(directory, sizeof(directory), "%s/Backgrounds", folder);
    int dir = sceIoDopen(directory);
    custom_background_count = 0;
    if (dir >= 0) {
        SceIoDirent entry = {0};
        while (sceIoDread(dir, &entry) > 0) {
            if (!background_valid_name(entry.d_name)) continue;
            int preset = 0;
            for (unsigned i = 0; i < SDL_arraysize(presets); ++i)
                if (!SDL_strcasecmp(entry.d_name, presets[i].file)) preset = 1;
            if (preset) continue;
            char filename[512], title[BACKGROUND_TITLE_BYTES + 1];
            background_path(filename, sizeof(filename), folder, entry.d_name);
            FILE *file = fopen(filename, "rb");
            if (!file) continue;
            int frames = background_read(file, NULL, title);
            fclose(file);
            if (!frames) continue;
            if (custom_background_count == custom_background_capacity) {
                int next = custom_background_capacity ? custom_background_capacity * 2 : 8;
                BackgroundEntry *more = SDL_realloc(custom_backgrounds, (size_t)next * sizeof(*more));
                if (!more) break;
                custom_backgrounds = more;
                custom_background_capacity = next;
            }
            BackgroundEntry *slot = &custom_backgrounds[custom_background_count++];
            SDL_strlcpy(slot->file, entry.d_name, sizeof(slot->file));
            SDL_strlcpy(slot->title, title[0] ? title : entry.d_name, sizeof(slot->title));
            if (!title[0]) slot->title[strlen(slot->title) - 4] = 0;
        }
        sceIoDclose(dir);
    }
    if (custom_background_count > 1)
        qsort(custom_backgrounds, custom_background_count, sizeof(*custom_backgrounds), compare_backgrounds);
    for (int i = BACKGROUND_FIRST; i < background_count(); ++i)
        if (!SDL_strcasecmp(background_file, background_entry(i)->file)) return i;
    return BACKGROUND_OFF;
}

static int receive_background_worker(void *unused)
{
    (void)unused;
    background_transfer.result = background_receive(&net, background_transfer.code, background_transfer.saved,
        &background_transfer.receiving);
    SDL_AtomicSet(&background_transfer.done, 1);
    return 0;
}

static void start_background_receive(void)
{
    if (background_transfer.thread) return;
    TextKey message;
    if (extreme_saver || !downloads.bridge_enabled) message = TEXT_BACKGROUND_BRIDGE_OFF;
    else if (!download_code_valid(downloads.code)) message = TEXT_BACKGROUND_PAIR;
    else {
        SDL_strlcpy(background_transfer.code, downloads.code, sizeof(background_transfer.code));
        SDL_AtomicSet(&background_transfer.done, 0);
        SDL_AtomicSet(&background_transfer.receiving, 0);
        background_transfer.thread = SDL_CreateThreadWithStackSize(receive_background_worker,
            "Background receive", 32 * 1024, NULL);
        message = background_transfer.thread ? TEXT_BACKGROUND_WAIT_BRIDGE : TEXT_BACKGROUND_FAILED;
    }
    SDL_strlcpy(settings_status, tr(message), sizeof(settings_status));
}

static void finish_background_receive(void)
{
    if (!background_transfer.thread || !SDL_AtomicGet(&background_transfer.done)) return;
    SDL_WaitThread(background_transfer.thread, NULL);
    background_transfer.thread = NULL;
    BackgroundResult result = background_transfer.result;
    TextKey message = TEXT_BACKGROUND_FAILED;
    if (result == BACKGROUND_RECEIVED) {
        SDL_strlcpy(background_file, background_transfer.saved, sizeof(background_file));
        ++background_revision;
        save_preferences();
        if (option_menu == OPTIONS_BACKGROUND) option = scan_backgrounds();
        message = TEXT_BACKGROUND_SAVED;
    } else if (result == BACKGROUND_NO_SENDER)
        message = network_online(&net) ? TEXT_BACKGROUND_NO_SENDER : TEXT_BACKGROUND_WIFI;
    else if (result == BACKGROUND_STORAGE_FAILED) message = TEXT_BACKGROUND_STORAGE;
    if (option_menu == OPTIONS_BACKGROUND) SDL_strlcpy(settings_status, tr(message), sizeof(settings_status));
    else status_notice_post(result == BACKGROUND_RECEIVED ? STATUS_SUCCESS : STATUS_ERROR, tr(message));
}

static void choose_background(int row)
{
    if (row == BACKGROUND_GET) {
        start_background_receive();
        return;
    }
    const BackgroundEntry *entry = background_entry(row);
    if (entry) {
        char filename[512];
        background_path(filename, sizeof(filename), folder, entry->file);
        FILE *file = fopen(filename, "rb");
        int valid = background_read(file, NULL, NULL);
        if (file) fclose(file);
        if (!valid) {
            SDL_strlcpy(settings_status, tr(TEXT_BACKGROUND_MISSING), sizeof(settings_status));
            return;
        }
    }
    SDL_strlcpy(background_file, entry ? entry->file : "", sizeof(background_file));
    ++background_revision;
    settings_status[0] = 0;
    save_preferences();
}

static void start_network(int choose_wifi)
{
#ifndef STEAM_PANEL_UI_TEST
    if (choose_wifi) {
        auto_wifi = 0;
        wifi_requested = 1;
        SDL_AtomicSet(&net.wifi_selected, 0);
    }
    if (worker) {
        SDL_AtomicSet(&net.refresh, 1);
        return;
    }
    snprintf(net.status, sizeof(net.status), tr(TEXT_CONNECTING));
    worker = SDL_CreateThreadWithStackSize(network_run, "Steam HTTPS", 96 * 1024, &net);
    if (!worker) snprintf(net.status, sizeof(net.status), tr(TEXT_NETWORK_THREAD));
#endif
}

static int connected_profile(void)
{
    union SceNetApctlInfo info = {0};
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_PROFILE_NAME, &info) < 0 || !info.name[0])
        return remembered_wifi ? remembered_wifi : net.config.wifi_profile;
    int profile = 0;
    for (int i = 1; i <= 99; ++i) {
        netData name;
        if (sceUtilityGetNetParam(i, PSP_NETPARAM_NAME, &name) < 0 ||
            strncmp(name.asString, info.name, sizeof(info.name))) continue;
        if (i == remembered_wifi || i == net.config.wifi_profile) return i;
        if (profile) return 0;
        profile = i;
    }
    return profile;
}

static void start_saved_network(void)
{
    int profile = remembered_wifi ? remembered_wifi : net.config.wifi_profile;
    if (profile > 0 && profile <= 99 && sceUtilityCheckNetParam(profile) >= 0) {
        wifi_requested = 0;
        auto_wifi = 1;
        auto_wifi_since = SDL_GetTicks();
        SDL_AtomicSet(&net.wifi_profile, profile);
        SDL_AtomicSet(&net.wifi_selected, 1);
        start_network(0);
    } else start_network(1);
}

static int check_wifi_dialog(void)
{
    if (extreme_saver) return 0;
    if (auto_wifi && SDL_AtomicGet(&net.wifi_ready) == 1) {
        int state = 0;
        if (sceNetApctlGetState(&state) == 0 && state == PSP_NET_APCTL_STATE_GOT_IP) auto_wifi = 0;
        else if (SDL_GetTicks() - auto_wifi_since >= 25000) start_network(1);
    }
    if (!wifi_requested || SDL_AtomicGet(&net.busy)) return 0;
    int ready = SDL_AtomicGet(&net.wifi_ready);
    if (ready != 1) {
        if (ready < 0 || !worker) wifi_requested = 0;
        return 0;
    }
    wifi_requested = 0;
    int state = 0;
    if (sceNetApctlGetState(&state) == 0 && state == PSP_NET_APCTL_STATE_GOT_IP)
        sceNetApctlDisconnect();
    int result = system_wifi_select(&net.stop);
    SDL_LockMutex(net.lock);
    snprintf(net.status, sizeof(net.status), "%s", result > 0
        ? net.config.key[0] && net.config.id[0] ? tr(TEXT_STEAM_CONNECTING) : tr(TEXT_WIFI_CONFIGURE)
        : result == 0 ? tr(TEXT_WIFI_PICK) : tr(TEXT_WIFI_PICK_FAILED));
    SDL_UnlockMutex(net.lock);
    if (result > 0) {
        int profile = connected_profile();
        if (profile > 0 && profile != remembered_wifi) {
            remembered_wifi = profile;
            save_preferences();
        }
        SDL_AtomicSet(&net.wifi_profile, profile);
        SDL_AtomicSet(&net.refresh, 1);
        SDL_AtomicSet(&net.wifi_selected, 1);
    }
    return 1;
}

static void configure_account(int key_field)
{
    char edited[33] = "";
    int result = system_text_input(key_field ? tr(TEXT_OSK_KEY) : tr(TEXT_OSK_ID),
        key_field ? "" : net.config.id, edited, key_field ? 33 : 18, !key_field, &net.stop);
    if (result == 0) return;
    if (result < 0 || !config_value_valid(edited, key_field)) {
        snprintf(settings_status, sizeof(settings_status), "%s", key_field ?
            tr(TEXT_KEY_LENGTH) : tr(TEXT_ID_LENGTH));
        return;
    }
    Config next = net.config;
    if (key_field) memcpy(next.key, edited, 33);
    else memcpy(next.id, edited, 18);
    if (!save_config(folder, &next)) {
        snprintf(settings_status, sizeof(settings_status), tr(TEXT_SAVE_FAILED));
        return;
    }
    SDL_LockMutex(net.lock);
    net.config = next;
    net.config_revision++;
    net.profile.loaded = net.profile.cards = 0;
    ++net.profile_revision;
    net.achievement_count = 0;
    net.roster_ready = net.notice_count = net.notice_head = 0;
    net.notice_avatar[0] = 0;
    net.count = 0;
    net.revision++;
    memset(net.wanted, 0, sizeof(net.wanted));
    snprintf(net.status, sizeof(net.status), "%s", next.key[0] && next.id[0] ?
        tr(TEXT_STEAM_CONNECTING) : tr(TEXT_SETUP));
    SDL_UnlockMutex(net.lock);
    snprintf(settings_status, sizeof(settings_status), tr(TEXT_SAVED));
    if (slide) { slide = 0; hold = SDL_GetTicks(); }
    if (next.key[0] && next.id[0]) {
        if (SDL_AtomicGet(&net.wifi_selected)) start_network(0);
        else start_saved_network();
    }
}

static void read_preferences(void)
{
    FILE *file = fopen(preferences, "r");
    if (!file) {
        SDL_strlcpy(background_file, presets[0].file, sizeof(background_file));
        return;
    }
    panel_opacity = 100;
    int a, b;
    if (fscanf(file, "%d %d", &a, &b) == 2) {
        if (a >= 0 && a < THEME_COUNT) theme = a;
        if (b >= 0 && b < 4) transition = b;
    }
    int level, enabled, high;
    if (fscanf(file, "%d %d %d %*d", &level, &enabled, &high) == 3) {
        if (level >= 1 && level <= 100) brightness = level;
        if (high >= 2 && high <= 100) {
            charge_enabled = enabled == 1;
            charge_high = high;
        }
    }
    char code[33];
    if (fscanf(file, "%d %32s", &enabled, code) == 2) {
        downloads.enabled = enabled == 1;
        if (download_code_valid(code)) memcpy(downloads.code, code, sizeof(code));
    }
    int language;
    if (fscanf(file, "%d", &language) == 1) set_language(language);
    if (charge_low >= charge_high) charge_low = charge_high - 1;
    int saved_low;
    if (fscanf(file, "%d", &saved_low) == 1 && saved_low >= 1 && saved_low < charge_high)
        charge_low = saved_low;
    int p[10];
    if (fscanf(file, "%d %d %d %d %d %d %d %d %d %d",
        &p[0], &p[1], &p[2], &p[3], &p[4], &p[5], &p[6], &p[7], &p[8], &p[9]) == 10) {
        if (p[0] >= 0 && p[0] <= 99) remembered_wifi = p[0];
        downloads.bridge_enabled = p[1] == 1;
        notices_enabled = p[2] == 1;
        if (p[3] >= 1 && p[3] <= 30) notice_seconds = p[3];
        achievements_enabled = p[4] == 1;
        if (p[5] >= 0 && p[5] <= 60) achievement_wait = p[5];
        if (p[6] >= 8 && p[6] <= 60) achievement_speed = p[6];
        if (p[7] >= 2 && p[7] <= 30) page_seconds = p[7];
        if (p[8] >= 100 && p[8] <= 1200) panel_ms = p[8];
        // The old interval stays in p[9] for older builds. A separate setting controls presence.
        int saved_presence;
        if (fscanf(file, "%d", &saved_presence) == 1)
            api_refresh_seconds = SDL_clamp(saved_presence, STEAM_PRESENCE_MIN_SECONDS, STEAM_PRESENCE_MAX_SECONDS);
    }
    int saved_log;
    if (fscanf(file, "%d", &saved_log) == 1) log_enabled = saved_log == 1;
    char saved_background[BACKGROUND_FILE_BYTES + 1];
    if (fscanf(file, "%96s", saved_background) == 1) {
        if (background_valid_name(saved_background))
            SDL_strlcpy(background_file, saved_background, sizeof(background_file));
        else if (!saved_background[1] && saved_background[0] >= '1' && saved_background[0] <= '5')
            SDL_strlcpy(background_file, presets[saved_background[0] - '1'].file, sizeof(background_file));
        else if (!strcmp(saved_background, "6"))
            SDL_strlcpy(background_file, "custom.pbg", sizeof(background_file));
    }
    int saved_opacity;
    if (fscanf(file, "%d", &saved_opacity) == 1) panel_opacity = SDL_clamp(saved_opacity, 0, 100);
    int saved_outlines;
    if (fscanf(file, "%d", &saved_outlines) == 1) panel_outlines = saved_outlines != 0;
    int saved_profile_minutes;
    if (fscanf(file, "%d", &saved_profile_minutes) == 1) profile_refresh_minutes = SDL_clamp(saved_profile_minutes, 3, 60);
    fclose(file);
}

static void save_preferences(void)
{
    FILE *file = fopen(preferences, "w");
    if (!file) return;
    fprintf(file, "%d %d\n%d %d %d %d\n", theme, transition, brightness,
        charge_enabled, charge_high, charge_low);
    fprintf(file, "%d %s\n", downloads.enabled, downloads.code[0] ? downloads.code : "-");
    fprintf(file, "%d\n%d\n", get_language(), charge_low);
    fprintf(file, "%d %d %d %d %d %d %d %d %d %d\n%d\n", remembered_wifi,
        downloads.bridge_enabled, notices_enabled, notice_seconds, achievements_enabled,
        achievement_wait, achievement_speed, page_seconds, panel_ms,
        STEAM_METADATA_REFRESH_SECONDS, api_refresh_seconds);
    fprintf(file, "%d\n%s\n%d\n%d\n", log_enabled, background_file[0] ? background_file : "-", panel_opacity, panel_outlines);
    fprintf(file, "%d\n", profile_refresh_minutes);
    fclose(file);
}

static void start_download_worker(void)
{
    if (extreme_saver || !downloads.lock || !downloads.bridge_enabled) return;
    if (!download_worker)
        download_worker = SDL_CreateThreadWithStackSize(download_run, "Steam LAN", 32 * 1024, &downloads);
    if (!worker) start_saved_network();
}

static void configure_downloads(int pairing)
{
    char code[33] = "";
    if (pairing) {
        int result = system_text_input(tr(TEXT_OSK_PAIR), downloads.code,
            code, sizeof(code), 0, &net.stop);
        if (!result) return;
        if (result < 0 || !download_code_valid(code)) {
            snprintf(settings_status, sizeof(settings_status), tr(TEXT_PAIR_LENGTH));
            return;
        }
    }
    if (!downloads.lock) return;
    SDL_LockMutex(downloads.lock);
    if (pairing) {
        memcpy(downloads.code, code, sizeof(code));
        downloads.pairing = 0;
        downloads.achievement_count = 0;
    }
    else downloads.enabled = !downloads.enabled;
    downloads.status.state = -1;
    downloads.revision++;
    SDL_UnlockMutex(downloads.lock);
    save_preferences();
    if (downloads.enabled && downloads.code[0]) start_download_worker();
    if (pairing) snprintf(settings_status, sizeof(settings_status), tr(TEXT_PAIR_SAVED));
}

static void begin_pairing(void)
{
    SDL_LockMutex(downloads.lock);
    downloads.pairing = PAIR_WAITING;
    downloads.revision++;
    SDL_UnlockMutex(downloads.lock);
    pairing_started = SDL_GetTicks();
    start_download_worker();
    if (!SDL_AtomicGet(&net.wifi_selected) && !wifi_requested) start_saved_network();
    snprintf(settings_status, sizeof(settings_status), tr(TEXT_PAIR_SEARCH));
}

static void finish_pairing(Uint32 now)
{
    if (!downloads.lock) return;
    SDL_LockMutex(downloads.lock);
    int result = downloads.pairing;
    if (result == PAIR_WAITING && now - pairing_started >= 30000) result = PAIR_NONE;
    if (result == PAIR_SUCCESS) {
        memcpy(downloads.code, downloads.paired_code, sizeof(downloads.code));
        downloads.enabled = 1;
        downloads.status.state = -1;
        downloads.achievement_count = 0;
    }
    if (result != PAIR_WAITING) downloads.pairing = 0;
    if (result && result != PAIR_WAITING) downloads.revision++;
    SDL_UnlockMutex(downloads.lock);
    if (!result || result == PAIR_WAITING) return;
    if (result == PAIR_SUCCESS) save_preferences();
    snprintf(settings_status, sizeof(settings_status), "%s", result == PAIR_SUCCESS ?
        tr(TEXT_PAIR_OK) : result == PAIR_MULTIPLE ?
        tr(TEXT_PAIR_MULTIPLE_PC) : tr(TEXT_PAIR_MISSING));
}

static int pages(void) { return (count + ROWS - 1) / ROWS; }

static void rows_locked(int index, Friend *rows)
{
    memset(rows, 0, sizeof(Friend) * ROWS);
    for (int i = 0; i < ROWS && index * ROWS + i < count; ++i) {
        rows[i] = net.roster[roster_order[index * ROWS + i]];
        snprintf(net.wanted[i], sizeof(net.wanted[i]), "%s", rows[i].avatar);
    }
    for (int i = 0; i < ROWS; ++i)
        if (!rows[i].id[0]) net.wanted[i][0] = 0;
}

static void sync_roster_locked(void)
{
    if (revision == net.revision) return;
    revision = net.revision;
    count = net.count;
    playing_count = 0;
    int starred = 0, ordinary = count;
    for (int i = 0; i < count; ++i) {
        const Friend *friend = &net.roster[i];
        playing_count += !!friend->playing;
        if (favorites_contains(&favorites, friend->id)) roster_order[starred++] = (Uint16)i;
        else roster_order[--ordinary] = (Uint16)i;
    }
    // Keep Steam's playing/online order within both groups.
    for (int i = starred, j = count - 1; i < j; ++i, --j) {
        Uint16 temp = roster_order[i];
        roster_order[i] = roster_order[j];
        roster_order[j] = temp;
    }
    if (page >= pages()) {
        page = pages() ? pages() - 1 : 0;
        hold = SDL_GetTicks();
    }
    rows_locked(page, current);
}

static void sync_data(void)
{
    SDL_LockMutex(net.lock);
    if (!slide && !picking_friends) sync_roster_locked();
    snprintf(status, sizeof(status), "%s", net.status);
    SDL_UnlockMutex(net.lock);
}

static void begin_slide(int step)
{
    if (slide) return;
    SDL_LockMutex(net.lock);
    sync_roster_locked();
    if (pages() > 1) {
        direction = step;
        destination = (page + step + pages()) % pages();
        rows_locked(destination, incoming);
        slide = SDL_GetTicks();
    }
    SDL_UnlockMutex(net.lock);
}

static void finish_slide(Uint32 now)
{
    page = destination;
    memcpy(current, incoming, sizeof(current));
    slide = 0;
    hold = now;
}

static float progress(Uint32 now, int row)
{
    static const int duration[] = {420, 420, 480, 430};
    static const int delay[] = {120, 90, 0, 70};
    float t = ((float)(now - slide) - (float)(row * delay[transition])) / duration[transition];
    t = fmaxf(0, fminf(1, t));
    return t * t * (3 - 2 * t);
}

static unsigned friend_style(const Friend *friend, int selected)
{
    if (!friend->id[0]) return 0;
    const FavoriteFriends *active = picking_friends ? &draft_favorites : &favorites;
    return (panel_outlines ? FRIEND_OUTLINE : 0) | (selected ? FRIEND_SELECTED : 0) |
        (favorites_contains(active, friend->id) ? FRIEND_STAR : 0);
}

static void draw_rows(Uint32 now)
{
    float fill = panel_opacity / 100.0f;
    for (int i = 0; i < ROWS; ++i) {
        int y = 66 + i * 39;
        if (!slide) {
            draw_friend(&net, &current[i], y, 0, 0, 1, fill, friend_style(&current[i], picking_friends && i == picked_row));
            if (current[i].id[0]) draw_dot(y, current[i].playing, 1);
            continue;
        }
        float p = progress(now, i);
        int dx = transition == 1 ? 42 * direction :
            transition == 3 ? 30 * direction * (i % 2 ? -1 : 1) : 0;
        int dy = transition == 0 ? 4 : 0;
        draw_friend(&net, &current[i], y, dx * p, dy * p, 1 - p, fill, friend_style(&current[i], 0));
        draw_friend(&net, &incoming[i], y, dx * (p - 1), dy * (p - 1), p, fill, friend_style(&incoming[i], 0));
        int old = !!current[i].id[0], next = !!incoming[i].id[0];
        if (old || next)
            draw_dot(y, p >= 0.5f && next ? incoming[i].playing : current[i].playing,
                old && next ? 1 : old ? 1 - p : p);
    }
}

static void edit_favorites(unsigned push, Uint32 now)
{
    if (!picking_friends) {
        if (!count) return;
        slide = 0;
        SDL_LockMutex(net.lock);
        sync_roster_locked();
        rows_locked(page, current);
        SDL_UnlockMutex(net.lock);
        if (!count) return;
        draft_favorites = favorites;
        picking_friends = 1;
        picked_row = 0;
        return;
    }
    if (push & PSP_CTRL_CIRCLE) {
        int changed = favorites.count != draft_favorites.count ||
            memcmp(favorites.ids, draft_favorites.ids, (size_t)favorites.count * sizeof(favorites.ids[0]));
        if (changed) {
            if (!favorites_write(&draft_favorites, favorites_path)) {
                status_notice_post(STATUS_ERROR, tr(TEXT_FAVORITES_FAILED));
                return;
            }
            favorites = draft_favorites;
            revision = -1;
            page = 0;
        }
        picking_friends = 0;
        hold = now;
        return;
    }
    int step = (push & PSP_CTRL_RIGHT) ? 1 : (push & PSP_CTRL_LEFT) ? -1 : 0;
    if (step) {
        SDL_LockMutex(net.lock);
        sync_roster_locked();
        if (pages() > 1) {
            page = (page + pages() + step) % pages();
            rows_locked(page, current);
            picked_row = 0;
        }
        SDL_UnlockMutex(net.lock);
    }
    int visible = SDL_min(ROWS, count - page * ROWS);
    if (!visible) return;
    picked_row = SDL_min(picked_row, visible - 1);
    if (push & PSP_CTRL_UP) picked_row = (picked_row + visible - 1) % visible;
    if (push & PSP_CTRL_DOWN) picked_row = (picked_row + 1) % visible;
    if ((push & PSP_CTRL_CROSS) && !favorites_toggle(&draft_favorites, current[picked_row].id))
        status_notice_post(STATUS_ERROR, tr(TEXT_FAVORITES_FULL));
}

static void draw_status(const char *text, int font, SDL_Color color,
    int x, int y, int width, int spacing, float alpha)
{
    for (const char *separator; (separator = strstr(text, " | ")); text = separator + 3) {
        char line[160];
        snprintf(line, sizeof(line), "%.*s", (int)(separator - text), text);
        label(line, font, color, x, y, width, alpha);
        y += spacing;
    }
    label(text, font, color, x, y, width, alpha);
}

static void draw_power_icon(int x, int y, int charging, float alpha)
{
    SDL_Color color = palette->accent;
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
    if (charging) {
        const SDL_Point bolt[] = {{x+5,y}, {x,y+6}, {x+4,y+6}, {x+1,y+12},
            {x+8,y+4}, {x+4,y+4}, {x+5,y}};
        SDL_RenderDrawLines(renderer, bolt, SDL_arraysize(bolt));
    } else {
        const SDL_Rect plug[] = {
            {x+2,y,1,4}, {x+6,y,1,4}, {x,y+4,9,1},
            {x+1,y+5,7,3}, {x+2,y+8,5,1}
        };
        SDL_RenderFillRects(renderer, plug, SDL_arraysize(plug));
        const SDL_Point cord[] = {{x+4,y+9},{x+4,y+11},{x+5,y+12},{x+8,y+12}};
        SDL_RenderDrawLines(renderer, cord, SDL_arraysize(cord));
    }
}

static int battery_stage(int percent)
{
    if (percent <= 10) return 1;
    if (percent <= 35) return 2;
    if (percent <= 65) return 3;
    return 4;
}

static void draw_battery_icon(int x, int y, int stage, int old_stage, float fading, float alpha)
{
    SDL_Color color = stage == 1 ? (SDL_Color){ 250, 81, 77, 255 } : palette->accent;
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
    const SDL_Rect outline = { x, y, 14, 9 };
    SDL_RenderDrawRect(renderer, &outline);
    box(x + 14, y + 3, 2, 3, color, alpha);
    for (int i = 0; i < old_stage; ++i)
        box(x + 2 + i * 3, y + 2, 2, 5, color, alpha * (i < stage ? 1 : fading));
}

static void draw_system_status(Uint32 now)
{
    enum { BATTERY_FADE_MS = 450, BATTERY_BLINK_MS = 1000, BATTERY_ON_MS = 600 };
    static char line[24];
    static Uint32 updated, battery_changed;
    static int charging, on_ac, stage, old_stage;
    static unsigned previous_charge_state;
    unsigned charge_state = power_status & (POWER_CHARGE_HELD | POWER_CHARGE_RESUMING |
        POWER_CHARGE_ERROR | POWER_CHARGE_HW_VALID | POWER_CHARGE_HW_ACTIVE);
    if (!line[0] || now - updated >= 1000 || previous_charge_state != charge_state) {
        ScePspDateTime local;
        char time[8] = "--:--";
        char battery[8] = "--%";
        if (sceRtcGetCurrentClockLocalTime(&local) >= 0)
            snprintf(time, sizeof(time), "%02u:%02u", local.hour % 24u, local.minute % 60u);
        int percent = scePowerGetBatteryLifePercent();
        if (percent >= 0 && percent <= 100)
            snprintf(battery, sizeof(battery), "%d%%", percent);
        on_ac = scePowerIsPowerOnline() > 0;
        charging = panel_power_is_charging(power_status, on_ac, percent);
        int next_stage = !charging && !on_ac && percent >= 0 && percent <= 100 ? battery_stage(percent) : 0;
        if (next_stage != stage) {
            old_stage = SDL_max(next_stage, stage);
            battery_changed = now;
            stage = next_stage;
        }
        snprintf(line, sizeof(line), "%s · %s", time, battery);
        updated = now;
        previous_charge_state = charge_state;
    }
    int text_width = label(line, 2, palette->accent, 370, 42, 82, 1);
    int icon_x = 370 + text_width + 3;
    if (charging && !(power_status & POWER_CHARGE_HELD)) draw_power_icon(icon_x, 43, 1, 1);
    else if (on_ac) draw_power_icon(icon_x, 43, 0, 1);
    else if (stage) {
        Uint32 elapsed = now - battery_changed;
        float fading = elapsed < BATTERY_FADE_MS ? 1 - elapsed / (float)BATTERY_FADE_MS : 0;
        if (stage != 1 || elapsed % BATTERY_BLINK_MS < BATTERY_ON_MS)
            draw_battery_icon(icon_x, 46, stage, fading > 0 ? old_stage : stage, fading, 1);
    }
}

static const char *download_stats(const DownloadStatus *item)
{
    static int language = -1;
    static int state, kbps, percent, estimated, remaining;
    static char stats[96];
    int current_language = get_language();
    if (language == current_language && state == item->state && kbps == item->kbps &&
        percent == item->progress && estimated == item->estimated && remaining == item->remaining)
        return stats;

    language = current_language;
    state = item->state;
    kbps = item->kbps;
    percent = item->progress;
    estimated = item->estimated;
    remaining = item->remaining;
    char progress[20] = "", eta[24] = "", speed[30];
    if (state == 2) snprintf(speed, sizeof(speed), tr(TEXT_INSTALLING));
    else if (kbps > 0) snprintf(speed, sizeof(speed), "%d.%02d MB/s", kbps / 1000, kbps / 10 % 100);
    else snprintf(speed, sizeof(speed), tr(TEXT_DOWNLOADING));
    if (percent >= 0) snprintf(progress, sizeof(progress), " · %s%d.%d%%",
        estimated ? "~" : "", percent / 10, percent % 10);
    if (remaining > 86400) snprintf(eta, sizeof(eta), tr(TEXT_ETA_DAY));
    else if (remaining > 0) {
        int minutes = (remaining + 59) / 60;
        if (minutes >= 60) snprintf(eta, sizeof(eta), tr(TEXT_ETA_LONG), minutes / 60, minutes % 60);
        else snprintf(eta, sizeof(eta), tr(TEXT_ETA_SHORT), minutes);
    }
    snprintf(stats, sizeof(stats), "%s%s%s", speed, progress, eta);
    return stats;
}

static void draw_download_status(const DownloadStatus *item, int dy)
{
    if (item->state <= 0) {
        const char *note = downloads.bridge_enabled && downloads.enabled && !downloads.code[0] ? tr(TEXT_PAIR_REQUIRED) :
            item->state == 0 ? tr(TEXT_NO_DOWNLOAD) :
            item->state == DOWNLOAD_STANDBY ? tr(TEXT_BRIDGE_STANDBY) : tr(TEXT_WAIT_BRIDGE);
        label(note, 2, palette->accent, 25, 238+dy, 425, 1);
        return;
    }
    label(item->name[0] ? item->name : "Steam", 2, palette->ink, 25, 232+dy, 176, 1);
    label(download_stats(item), 2, palette->accent, 205, 232+dy, 250, 1);
    if (item->progress >= 0) {
        box(25, 253+dy, 430, 4, palette->button, 1);
        box(25, 253+dy, 430 * item->progress / 1000, 4, palette->accent, 1);
    }
}

static void draw_download(Uint32 now)
{
    static int idle, copy_count, from_api, previous_saver;
    static unsigned api_revision;
    static int bridge_revision, fallback_generation = -1;
    static Uint32 idle_since, scroll_since, previous;
    static float transition_progress;
    static Achievement entries[ACHIEVEMENT_MAX];
    static char icons[ACHIEVEMENT_MAX][200];
    static int bridge_fallback[ACHIEVEMENT_MAX];
    if (previous_saver != extreme_saver) {
        previous_saver = extreme_saver;
        idle = 0;
        transition_progress = 0;
        previous = now;
    }
    SDL_LockMutex(net.lock);
    int available = (achievements_enabled || extreme_saver) ? net.achievement_count : 0;
    if (available && (!from_api || available != copy_count || api_revision != net.achievement_revision)) {
        copy_count = available;
        from_api = 1;
        api_revision = net.achievement_revision;
        fallback_generation = -1;
        for (int i = 0; i < available; ++i) {
            entries[i] = net.achievements[i].text;
            memcpy(icons[i], net.achievements[i].icon, sizeof(icons[i]));
        }
    }
    SDL_UnlockMutex(net.lock);
    DownloadStatus item = { .state = 0 };
    int bridge_active = !extreme_saver && downloads.bridge_enabled && downloads.enabled && downloads.lock;
    if (bridge_active) {
        SDL_LockMutex(downloads.lock);
        item = downloads.status;
        if (from_api && available && fallback_generation != downloads.icon_generation) {
            fallback_generation = downloads.icon_generation;
            for (int i = 0; i < available; ++i) {
                bridge_fallback[i] = -1;
                for (int j = 0; j < downloads.achievement_count; ++j) {
                    if (strcmp(entries[i].game, downloads.achievements[j].game) ||
                        strcmp(entries[i].title, downloads.achievements[j].title)) continue;
                    bridge_fallback[i] = j;
                    break;
                }
            }
        }
        if (achievements_enabled && !available && downloads.achievement_count) {
            available = downloads.achievement_count;
            if (from_api || available != copy_count || bridge_revision != downloads.icon_generation) {
                copy_count = available;
                from_api = 0;
                bridge_revision = downloads.icon_generation;
                memcpy(entries, downloads.achievements, copy_count * sizeof(*entries));
            }
        }
        SDL_UnlockMutex(downloads.lock);
    }
    if (item.state > 0 || (item.state < 0 && !available)) idle = 0;
    else if (!idle) { idle = 1; idle_since = now; }
    int show_achievements = idle && available &&
        (extreme_saver || now - idle_since >= (Uint32)achievement_wait * 1000);
    if (show_achievements && transition_progress == 0) scroll_since = now;
    float step = fminf((now - previous) / (float)panel_ms, 0.2f);
    transition_progress = fmaxf(0, fminf(1, transition_progress + (show_achievements ? step : -step)));
    previous = now;
    float eased = transition_progress * transition_progress * (3 - 2*transition_progress);
    int shift = (int)(38*eased + .5f);
    const int top = 227;
    draw_panel(16, top, 448, 38, palette->card, panel_opacity / 100.0f, panel_outlines ? .9f : 0);
    SDL_Rect clip = {16, top, 448, 38};
    if (shift) SDL_RenderSetClipRect(renderer, &clip);
    if (shift < 38) {
        if (bridge_active) draw_download_status(&item, -shift);
        else label(tr(available ? TEXT_ACHIEVEMENTS_LABEL : (achievements_enabled || extreme_saver) ?
            TEXT_ACHIEVEMENTS_WAIT_DATA : TEXT_ACHIEVEMENTS_DISABLED),
            2, palette->accent, 25, top + 11 - shift, 425, 1);
    }
    if (shift > 0 && copy_count) {
        const int stride = 222;
        int elapsed_pixels = (int)((Uint64)(now - scroll_since) * achievement_speed / 1000u);
        int first = elapsed_pixels > 424 ? (elapsed_pixels - 424) / stride : 0;
        int y = top + 38 - shift;
        for (int i = first; i < first + 4; ++i) {
            int x = 440 + i*stride - elapsed_pixels;
            if (x + stride < 16 || x > 464) continue;
            int index = i % copy_count;
            const Achievement *entry = &entries[index];
            if (from_api) draw_api_achievement_icon(&net, icons[index], bridge_active ? &downloads : NULL,
                fallback_generation, bridge_fallback[index], x, y+7);
            else draw_achievement_icon(&downloads, bridge_revision, index, x, y+7);
            label(entry->title, 1, palette->ink, x+35, y+1, 173, 1);
            label(entry->game, 2, palette->accent, x+35, y+20, 173, 1);
        }
    }
    if (shift) SDL_RenderSetClipRect(renderer, NULL);
}

static void draw_game_notice(Uint32 now)
{
    enum { SLIDE_MS = 300, HEIGHT = 38 };
    static int active, generation = -1, previous_saver;
    static int text_language = -1;
    static Uint32 started;
    static GameNotice notice;
    static char game[180];
    if (previous_saver != extreme_saver) {
        previous_saver = extreme_saver;
        active = 0;
    }
    notice_audio_update(now, notices_enabled && !extreme_saver);
    if (!notices_enabled && !extreme_saver) { active = 0; return; }
    Uint32 hold_ms = (Uint32)notice_seconds * 1000;
    Uint32 elapsed = now - started;
    if (elapsed >= 2*SLIDE_MS + hold_ms || generation != net.config_revision) active = 0;
    if (!active) {
        SDL_LockMutex(net.lock);
        generation = net.config_revision;
        if (net.notice_count) {
            notice = net.notices[net.notice_head];
            snprintf(net.notice_avatar, sizeof(net.notice_avatar), "%s", notice.avatar);
            net.notice_head = (net.notice_head + 1) % GAME_NOTICE_MAX;
            net.notice_count--;
            started = now;
            text_language = -1;
            elapsed = 0;
            active = 1;
        } else net.notice_avatar[0] = 0;
        SDL_UnlockMutex(net.lock);
        if (active && !extreme_saver) notice_audio_play(now);
    }
    if (!active) return;
    float enter = fminf(elapsed / (float)SLIDE_MS, 1);
    float leave = elapsed > SLIDE_MS + hold_ms ? (elapsed - SLIDE_MS - hold_ms) / (float)SLIDE_MS : 0;
    float visible = enter - leave;
    float eased = visible * visible * (3 - 2*visible);
    int y = 265 - (int)(HEIGHT*eased + .5f);
    if (y >= 265) return;
    SDL_Rect clip = {16, 227, 448, HEIGHT};
    SDL_RenderSetClipRect(renderer, &clip);
    box(16, y, 448, HEIGHT, (SDL_Color){29, 86, 56, 255}, 1);
    box(16, y, 3, HEIGHT, (SDL_Color){143, 226, 151, 255}, 1);
    draw_friend_avatar(&net, notice.avatar, notice.name, 25, y+5, 1);
    label(notice.name, 1, (SDL_Color){238, 255, 240, 255}, 63, y+1, 389, 1);
    if (text_language != get_language()) {
        text_language = get_language();
        if (notice.game[0]) snprintf(game, sizeof(game), tr(TEXT_STARTED_GAME), notice.game);
        else SDL_strlcpy(game, tr(TEXT_IN_GAME), sizeof(game));
    }
    label(game, 2, (SDL_Color){190, 241, 197, 255}, 63, y+20, 389, 1);
    SDL_RenderSetClipRect(renderer, NULL);
}

static TextKey help_topic(void)
{
    static const TextKey root[] = { TEXT_HELP_THEME, TEXT_HELP_ANIMATION,
        TEXT_HELP_WIFI, TEXT_HELP_BRIGHTNESS, TEXT_HELP_CHARGE,
        TEXT_HELP_API_CUSTOM, TEXT_HELP_BRIDGE_MASTER, TEXT_HELP_LANGUAGE, TEXT_HELP_SAVER, TEXT_LOG_HELP,
        TEXT_UPDATE_HELP, TEXT_BACKGROUND_HELP };
    if (option_menu == OPTIONS_BACKGROUND) return TEXT_BACKGROUND_HELP;
    if (option_menu == OPTIONS_UPDATE) return TEXT_UPDATE_HELP;
    if (option_menu == OPTIONS_LOG) return option == LOG_CLEAR ? TEXT_LOG_CLEAR_HELP : TEXT_LOG_HELP;
    if (option_menu == OPTIONS_SAVER) return TEXT_HELP_SAVER;
    if (option_menu == OPTIONS_CHARGE) {
        const TextKey charge[] = { TEXT_HELP_CHARGE, TEXT_HELP_HIGH, TEXT_HELP_LOW };
        return charge[option];
    }
    if (option_menu == OPTIONS_BRIDGE) {
        const TextKey bridge[] = { TEXT_HELP_BRIDGE_MASTER, TEXT_HELP_DOWNLOADS,
            TEXT_HELP_PANEL_SPEED, TEXT_HELP_AUTOPAIR, TEXT_HELP_MANUAL, TEXT_HELP_BRIDGE_RETRY_ACTION };
        return bridge[option];
    }
    if (option_menu == OPTIONS_API) {
        const TextKey api[] = { TEXT_HELP_KEY, TEXT_HELP_ID, TEXT_HELP_ALERTS, TEXT_HELP_ALERT_TIME,
            TEXT_HELP_API_ACHIEVEMENTS, TEXT_HELP_ACHIEVEMENT_WAIT, TEXT_HELP_ACHIEVEMENT_SPEED,
            TEXT_HELP_PAGE_TIME, TEXT_HELP_API_REFRESH, TEXT_HELP_PROFILE_REFRESH };
        return extreme_saver && option == API_REFRESH ? TEXT_HELP_SAVER_REFRESH : api[option];
    }
    return root[selected_setting()];
}

enum ControlIcon { ICON_UP_DOWN, ICON_LEFT_RIGHT, ICON_CONFIRM, ICON_BACK, ICON_MORE, ICON_RESET };
enum { SETTINGS_LEFT = 24, SETTINGS_RIGHT = 456, SETTINGS_WIDTH = 432, SETTINGS_FOOTER = 244 };
static const SDL_Color settings_base = {15, 23, 35, 255};
static const SDL_Color settings_card = {25, 38, 53, 255};
static const SDL_Color settings_active = {35, 58, 77, 255};
static const SDL_Color settings_rule = {49, 66, 83, 255};
static const SDL_Color settings_muted = {175, 194, 212, 255};

static void draw_arrow(int x, int y, int dx, int dy)
{
    int ax = x + 3*dx, ay = y + 3*dy;
    SDL_RenderDrawLine(renderer, x-3*dx, y-3*dy, ax, ay);
    SDL_RenderDrawLine(renderer, ax, ay, x-2*dy, y+2*dx);
    SDL_RenderDrawLine(renderer, ax, ay, x+2*dy, y-2*dx);
}

static void draw_control(int x, int top, enum ControlIcon icon, TextKey text, int width, float alpha)
{
    int y = top+4, label_x = x+12;
    SDL_Color color = palette->accent;
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
    if (icon == ICON_UP_DOWN || icon == ICON_LEFT_RIGHT) {
        if (icon == ICON_UP_DOWN) { draw_arrow(x+3,y+3,0,-1); draw_arrow(x+12,y+3,0,1); }
        else { draw_arrow(x+3,y+3,-1,0); draw_arrow(x+12,y+3,1,0); }
        label_x = x+18;
    } else if (icon == ICON_CONFIRM) {
        SDL_RenderDrawLine(renderer,x,y,x+7,y+7);
        SDL_RenderDrawLine(renderer,x+7,y,x,y+7);
    } else if (icon == ICON_BACK) {
        const SDL_Point circle[] = {{x+2,y},{x+5,y},{x+7,y+2},{x+7,y+5},{x+5,y+7},
            {x+2,y+7},{x,y+5},{x,y+2},{x+2,y}};
        SDL_RenderDrawLines(renderer,circle,SDL_arraysize(circle));
    } else if (icon == ICON_RESET) {
        SDL_Rect square = { x, y, 8, 8 };
        SDL_RenderDrawRect(renderer, &square);
    } else {
        const SDL_Point triangle[] = {{x+3,y},{x,y+7},{x+7,y+7},{x+3,y}};
        SDL_RenderDrawLines(renderer,triangle,SDL_arraysize(triangle));
    }
    label(tr(text), 2, settings_muted, label_x, top, width-(label_x-x)-4, alpha);
}

static const TextKey root_controls[] = { TEXT_SETTINGS_SECTIONS, TEXT_CONTROL_SELECT, TEXT_SETTINGS_OPEN,
    TEXT_SETTINGS_CLOSE, TEXT_HELP_TITLE };
static const enum ControlIcon root_icons[] = {ICON_LEFT_RIGHT, ICON_UP_DOWN, ICON_CONFIRM, ICON_BACK, ICON_MORE};
static const int root_control_widths[] = {86, 73, 78, 71, 124};

static void draw_settings_controls(int offset, float alpha)
{
    int x = SETTINGS_LEFT, y = SETTINGS_FOOTER + offset;
    if (!option_menu) {
        for (unsigned i = 0; i < SDL_arraysize(root_controls); ++i) {
            draw_control(x, y, root_icons[i], root_controls[i], root_control_widths[i], alpha);
            x += root_control_widths[i];
        }
        return;
    }
    int editing = option_menu == OPTIONS_BRIGHTNESS || option_menu == OPTIONS_CHARGE ||
        (option_menu == OPTIONS_THEME && option >= THEME_OPACITY);
    if (option_menu != OPTIONS_BRIGHTNESS && option_menu != OPTIONS_SAVER && option_menu != OPTIONS_UPDATE) {
        draw_control(x, y, ICON_UP_DOWN, TEXT_CONTROL_SELECT, 73, alpha);
        x += 73;
    }
    if (editing || option_menu == OPTIONS_API ||
        (option_menu == OPTIONS_BRIDGE && downloads.bridge_enabled)) {
        draw_control(x, y, ICON_LEFT_RIGHT, TEXT_CONTROL_ADJUST, 83, alpha);
        x += 83;
    }
    if (option_menu == OPTIONS_BRIGHTNESS) {
        draw_control(x, y, ICON_RESET, TEXT_SETTINGS_RESET, 73, alpha);
        x += 73;
    }
    draw_control(x, y, ICON_CONFIRM, editing ? TEXT_CONTROL_SAVE : TEXT_CONTROL_CONFIRM, 90, alpha);
    draw_control(x+90, y, ICON_BACK, TEXT_CONTROL_BACK, 64, alpha);
    draw_control(x+154, y, ICON_MORE, TEXT_HELP_TITLE, 96, alpha);
}

static const TextKey transition_names[] = {
    TEXT_ANIM_TOP, TEXT_ANIM_WAVE, TEXT_ANIM_FADE, TEXT_ANIM_SIDES
};

static int effective_brightness(void)
{
    if (extreme_saver) return 1;
    return option_menu == OPTIONS_BRIGHTNESS ? draft_brightness : brightness;
}

static unsigned update_panel_power(int level)
{
    PanelClockMode clock = extreme_saver ? PANEL_CLOCK_EXTREME :
        steam_transfer_active() ? PANEL_CLOCK_NATIVE : PANEL_CLOCK_IDLE;
    return panel_power_update(level, charge_enabled, charge_high, charge_low,
        clock);
}

static void log_charge_state(Uint32 now)
{
    static Uint32 next_sample;
    static int samples_left = 6, previous_ac = -1;
    static unsigned previous_status;
    if (!log_enabled || !SDL_TICKS_PASSED(now, next_sample)) return;
    next_sample = now + 5000;
    int ac = scePowerIsPowerOnline();
    unsigned state = power_status & (POWER_CHARGE_HELD | POWER_CHARGE_ERROR |
        POWER_CHARGE_RESUMING | POWER_CHARGE_HW_VALID | POWER_CHARGE_HW_ACTIVE |
        POWER_CHARGE_RAW_MASK);
    if (ac != previous_ac || state != previous_status) samples_left = 6;
    previous_ac = ac;
    previous_status = state;
    if (!samples_left) return;
    --samples_left;
    diagnostic_log_event("charge module=%d limit=%d high=%d low=%d ac=%d battery=%d percent=%d capacity=%d firmware_charge=%d held=%d error=%d retry=%d syscon_valid=%d syscon=0x%02x",
        power_available, charge_enabled, charge_high, charge_low, ac, scePowerIsBatteryExist(),
        scePowerGetBatteryLifePercent(), scePowerGetBatteryRemainCapacity(),
        scePowerIsBatteryCharging(), !!(state & POWER_CHARGE_HELD), !!(state & POWER_CHARGE_ERROR),
        !!(state & POWER_CHARGE_RESUMING), !!(state & POWER_CHARGE_HW_VALID),
        (state & POWER_CHARGE_RAW_MASK) >> POWER_CHARGE_RAW_SHIFT);
}

static const char *const *settings_rows(int *length)
{
    static int keys[2 + API_COUNT], initialized, count;
    enum { ROW_CAPACITY = API_COUNT };
    static const char *items[ROW_CAPACITY];
    static char text[ROW_CAPACITY][112];
    int state[2 + API_COUNT] = { option_menu, get_language() };
    int *api_values = state + 2;
    switch (option_menu) {
        case OPTIONS_CHARGE:
            state[2] = draft_enabled;
            state[3] = draft_high;
            state[4] = draft_low;
            break;
        case OPTIONS_API: {
            const int values[] = { !!net.config.key[0], !!net.config.id[0], notices_enabled,
                notice_seconds, achievements_enabled, achievement_wait, achievement_speed,
                page_seconds, extreme_saver ? STEAM_SAVER_REFRESH_SECONDS : api_refresh_seconds, profile_refresh_minutes };
            memcpy(api_values, values, sizeof(values));
            break;
        }
        case OPTIONS_BRIDGE:
            state[2] = downloads.bridge_enabled;
            state[3] = downloads.enabled;
            state[4] = panel_ms;
            break;
        case OPTIONS_BRIGHTNESS:
            state[2] = draft_brightness;
            break;
        case OPTIONS_THEME:
            state[2] = draft_panel_opacity;
            state[3] = draft_panel_outlines;
            break;
        case OPTIONS_LOG:
            state[2] = log_enabled;
            break;
        case OPTIONS_UPDATE:
            state[2] = SDL_AtomicGet(&net.update.state);
            break;
        case OPTIONS_SAVER:
            state[2] = extreme_saver;
            break;
    }
    if (!initialized || memcmp(keys, state, sizeof(keys))) {
        memcpy(keys, state, sizeof(keys));
        initialized = 1;
        switch (option_menu) {
            case OPTIONS_UPDATE:
                count = 1;
                items[0] = tr(state[2] == UPDATE_AVAILABLE ? TEXT_UPDATE_INSTALL : TEXT_UPDATE_CHECK);
                break;
            case OPTIONS_LOG:
                count = LOG_COUNT;
                snprintf(text[LOG_TOGGLE], sizeof(text[0]), tr(TEXT_LOG_FMT), tr(log_enabled ? TEXT_ON : TEXT_OFF));
                items[LOG_TOGGLE] = text[LOG_TOGGLE];
                items[LOG_CLEAR] = tr(TEXT_LOG_CLEAR);
                break;
            case OPTIONS_BACKGROUND:
                count = 0;
                break;
            case OPTIONS_THEME:
                count = THEME_OPTIONS;
                items[0] = tr(TEXT_BLUE);
                items[1] = tr(TEXT_CLASSIC);
                items[2] = tr(TEXT_DARK);
                snprintf(text[THEME_OPACITY], sizeof(text[0]), tr(TEXT_PANEL_OPACITY), draft_panel_opacity);
                items[THEME_OPACITY] = text[THEME_OPACITY];
                snprintf(text[THEME_OUTLINES], sizeof(text[0]), tr(TEXT_PANEL_OUTLINES_FMT),
                    tr(draft_panel_outlines ? TEXT_ON : TEXT_OFF));
                items[THEME_OUTLINES] = text[THEME_OUTLINES];
                break;
            case OPTIONS_TRANSITION:
                count = SDL_arraysize(transition_names);
                for (int i = 0; i < count; ++i) items[i] = tr(transition_names[i]);
                break;
            case OPTIONS_CHARGE:
                count = 3;
                items[0] = tr(draft_enabled ? TEXT_LIMIT_ON : TEXT_LIMIT_OFF);
                snprintf(text[1], sizeof(text[0]), tr(TEXT_CHARGE_STOP), draft_high);
                snprintf(text[2], sizeof(text[0]), tr(TEXT_CHARGE_START), draft_low);
                items[1] = text[1];
                items[2] = text[2];
                break;
            case OPTIONS_API: {
                static const TextKey formats[] = { TEXT_ALERTS_FMT, TEXT_ALERT_TIME_FMT,
                    TEXT_ACHIEVEMENTS_FMT, TEXT_ACHIEVEMENT_WAIT_FMT, TEXT_ACHIEVEMENT_SPEED_FMT,
                    TEXT_PAGE_TIME_FMT, TEXT_API_REFRESH_FMT, TEXT_PROFILE_REFRESH_FMT };
                count = API_COUNT;
                items[API_KEY] = tr(api_values[API_KEY] ? TEXT_KEY_SAVED : TEXT_KEY_ENTER);
                items[API_ID] = tr(api_values[API_ID] ? TEXT_ID_SAVED : TEXT_ID_ENTER);
                for (int i = API_ALERTS; i < count; ++i) {
                    const char *format = tr(formats[i - API_ALERTS]);
                    if (i == API_ALERTS || i == API_ACHIEVEMENTS)
                        snprintf(text[i], sizeof(text[0]), format, tr(api_values[i] ? TEXT_ON : TEXT_OFF));
                    else snprintf(text[i], sizeof(text[0]), format, api_values[i]);
                    items[i] = text[i];
                }
                break;
            }
            case OPTIONS_BRIDGE:
                count = BRIDGE_COUNT;
                snprintf(text[BRIDGE_MASTER], sizeof(text[0]), tr(TEXT_BRIDGE_FMT),
                    tr(downloads.bridge_enabled ? TEXT_ON : TEXT_OFF));
                items[BRIDGE_MASTER] = text[BRIDGE_MASTER];
                items[BRIDGE_DOWNLOADS] = tr(downloads.enabled ? TEXT_PANEL_ON : TEXT_PANEL_OFF);
                snprintf(text[BRIDGE_TRANSITION], sizeof(text[0]), tr(TEXT_PANEL_SPEED_FMT), panel_ms);
                items[BRIDGE_TRANSITION] = text[BRIDGE_TRANSITION];
                items[BRIDGE_PAIR] = tr(TEXT_AUTO_PAIR);
                items[BRIDGE_CODE] = tr(TEXT_MANUAL_PAIR);
                items[BRIDGE_RETRY_OPTION] = tr(TEXT_BRIDGE_RETRY_ACTION);
                break;
            case OPTIONS_LANGUAGE:
                count = LANGUAGE_COUNT;
                for (int i = 0; i < count; ++i) items[i] = language_names[i];
                break;
            case OPTIONS_BRIGHTNESS:
                count = 0;
                if (draft_brightness) {
                    snprintf(text[0], sizeof(text[0]), "%d %%", draft_brightness);
                    items[0] = text[0];
                } else items[0] = tr(TEXT_SYSTEM_BRIGHTNESS);
                break;
            case OPTIONS_SAVER:
                count = 1;
                items[0] = tr(extreme_saver ? TEXT_SAVER_ENABLED : TEXT_SAVER_DISABLED);
                break;
        }
    }
    *length = count;
    return items;
}

static float settings_animation(Uint32 now)
{
    enum { DURATION = 166 };
    static Uint32 previous;
    static unsigned elapsed;
    Uint32 delta = now - previous;
    previous = now;
    if (settings) elapsed = SDL_min(elapsed + SDL_min(delta, DURATION), DURATION);
    else elapsed -= SDL_min(elapsed, delta);
    if (!elapsed || elapsed == DURATION) return elapsed != 0;
    float p = elapsed / (float)DURATION;
    return p * p * (3 - 2 * p);
}

static const char *setting_summary(enum SettingsItem item, char *value, size_t capacity)
{
    switch (item) {
        case THEME:
            return tr(extreme_saver || theme == 2 ? TEXT_DARK : theme == 1 ? TEXT_CLASSIC : TEXT_BLUE);
        case BACKGROUND_SETTINGS:
            return tr(background_file[0] ? TEXT_ON : TEXT_OFF);
        case TRANSITION:
            return tr(transition_names[transition]);
        case LANGUAGE:
            return language_names[get_language()];
        case WIFI:
            return tr(network_online(&net) ? TEXT_SETTINGS_CONNECTED : TEXT_SETTINGS_DISCONNECTED);
        case API_SETTINGS:
            return tr(net.config.key[0] && net.config.id[0] ? TEXT_SETTINGS_API_READY : TEXT_SETTINGS_API_SETUP);
        case BRIDGE_SETTINGS:
            if (extreme_saver && downloads.bridge_enabled) return tr(TEXT_SETTINGS_PAUSED);
            return tr(!downloads.bridge_enabled ? TEXT_OFF : downloads.code[0] ? TEXT_SETTINGS_PAIRED : TEXT_SETTINGS_UNPAIRED);
        case BRIGHTNESS: {
            int level = effective_brightness();
            if (!level) return tr(TEXT_SETTINGS_SYSTEM);
            snprintf(value, capacity, "%d%%", level);
            return value;
        }
        case CHARGING:
            if (!charge_enabled) return tr(TEXT_OFF);
            snprintf(value, capacity, "%d%% / %d%%", charge_high, charge_low);
            return value;
        case EXTREME_SAVER:
            return tr(extreme_saver ? TEXT_ON : TEXT_OFF);
        case LOG_SETTINGS:
            return tr(log_enabled ? TEXT_ON : TEXT_OFF);
        case UPDATE_SETTINGS:
            return PANEL_UPDATE_VERSION;
        default:
            return "";
    }
}

enum { TAB_WIDTH = 105, TAB_GAP = 4, SETTING_NAME_WIDTH = 203, SETTING_VALUE_WIDTH = 177 };

static void prepare_panel_text(Uint32 now)
{
    static int root_index, previous_language = -1;
    static Uint32 root_refresh;
    static int prepared_page = -1, prepared_revision = -1, prepared_language = -1;
    static Friend next[ROWS];
    static int friend_index;
    int language = get_language();
    int last = 1 + SDL_arraysize(settings_sections) + SDL_arraysize(root_controls) + SDL_arraysize(setting_titles);
    if (previous_language != language || (root_index == last && SDL_TICKS_PASSED(now, root_refresh))) {
        previous_language = language;
        root_index = 0;
    }
    if (root_index < last) {
        int position = root_index++;
        if (!position) prepare_label(tr(TEXT_SETTINGS), 0, SETTINGS_WIDTH);
        else if (--position < (int)SDL_arraysize(settings_sections))
            prepare_label(tr(settings_sections[position].title), 3, TAB_WIDTH - 10);
        else if ((position -= SDL_arraysize(settings_sections)) < (int)SDL_arraysize(root_controls))
            prepare_label(tr(root_controls[position]), 2, root_control_widths[position] - (position < 2 ? 22 : 16));
        else {
            position -= SDL_arraysize(root_controls);
            prepare_label(tr(setting_titles[position]), 1, SETTING_NAME_WIDTH);
        }
        if (root_index == last) root_refresh = now + 2000;
        return;
    }
    if (pages() < 2) return;
    int upcoming = (page + 1) % pages();
    if (prepared_page != upcoming || prepared_revision != revision || prepared_language != language) {
        SDL_LockMutex(net.lock);
        int first = upcoming * ROWS;
        int amount = SDL_clamp(net.count - first, 0, ROWS);
        memset(next, 0, sizeof(next));
        if (revision == net.revision)
            for (int i = 0; i < amount; ++i) next[i] = net.roster[roster_order[first + i]];
        SDL_UnlockMutex(net.lock);
        prepared_page = upcoming;
        prepared_revision = revision;
        prepared_language = language;
        friend_index = 0;
    }
    if (friend_index < 2 * ROWS) {
        prepare_friend_label(&next[friend_index / 2], friend_index % 2);
        ++friend_index;
    }
}

static struct {
    Uint32 header, friends, ticker, overlay, present;
} render_time;

static void draw_saver_spinner(Uint32 now)
{
    static const SDL_Point ring[] = {
        {0,-10}, {5,-9}, {9,-5}, {10,0}, {9,5}, {5,9},
        {0,10}, {-5,9}, {-9,5}, {-10,0}, {-9,-5}, {-5,-9},
    };
    static Uint32 previous;
    static float opacity;
    if (!extreme_saver) {
        previous = now;
        opacity = 0;
        return;
    }
    float step = SDL_min(now - previous, 80u) / 260.0f;
    previous = now;
    opacity = SDL_clamp(opacity + (SDL_AtomicGet(&net.saver_receiving) ? step : -step), 0.0f, 1.0f);
    if (opacity <= 0) return;
    float eased = opacity * opacity * (3.0f - 2.0f * opacity);
    unsigned head = (now / 68) % SDL_arraysize(ring);
    for (unsigned i = 0; i < SDL_arraysize(ring); ++i) {
        const SDL_Point p = ring[(head + SDL_arraysize(ring) - i) % SDL_arraysize(ring)];
        box(344 + p.x - 1, 26 + p.y - 1, 3, 3, palette->accent, eased * (1.0f - i * .075f));
    }
}

static const SDL_Color backdrop = {12, 14, 18, 255};

static void draw_background_layer(Uint32 now, int visible)
{
    static unsigned seen = ~0u;
    static int previously_visible = -1;
    if (seen != background_revision || visible != previously_visible) {
        char file[512] = {0};
        if (visible && background_file[0]) background_path(file, sizeof(file), folder, background_file);
        background_player_select(file);
        seen = background_revision;
        previously_visible = visible;
    }
    if (visible && background_player_draw(now)) box(0, 0, 480, 272, backdrop, .43f);
}

static void theme_outline(int x, int y, int w, int h, SDL_Color color, float alpha)
{
    SDL_Rect rect = { x, y, w, h };
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
    SDL_RenderDrawRect(renderer, &rect);
}

static void scroll_marker(int total, int visible, int first, int top, int height, float alpha)
{
    if (total <= visible) return;
    int thumb = SDL_max(9, height * visible / total);
    int position = (height - thumb) * first / (total - visible);
    box(SETTINGS_RIGHT - 2, top, 2, height, settings_rule, alpha);
    box(SETTINGS_RIGHT - 2, top + position, 2, thumb, palette->accent, alpha);
}

static void draw_settings_root(int offset, float alpha)
{
    label(tr(TEXT_SETTINGS), 0, palette->ink, SETTINGS_LEFT, 13 + offset, SETTINGS_WIDTH, alpha);
    for (unsigned i = 0; i < SDL_arraysize(settings_sections); ++i) {
        int x = SETTINGS_LEFT + (TAB_WIDTH + TAB_GAP) * i;
        int active = (int)i == settings_section;
        box(x, 47 + offset, TAB_WIDTH, 25, active ? settings_active : settings_card, alpha);
        if (active) box(x, 70 + offset, TAB_WIDTH, 2, palette->accent, alpha);
        label_centered(tr(settings_sections[i].title), 3, active ? palette->ink : settings_muted,
            x + TAB_WIDTH / 2, 59 + offset, TAB_WIDTH - 10, alpha);
    }

    int length = settings_sections[settings_section].count;
    for (int i = 0; i < length; ++i) {
        enum SettingsItem item = settings_sections[settings_section].items[i];
        int active = i == settings_section_rows[settings_section], y = 81 + 37 * i + offset;
        box(SETTINGS_LEFT, y, SETTINGS_WIDTH, 32, active ? settings_active : settings_card, alpha);
        if (active) box(SETTINGS_LEFT, y, 3, 32, palette->accent, alpha);
        label(tr(setting_titles[item]), 1, palette->ink, 36, y + 6, SETTING_NAME_WIDTH, alpha);
        char value[32];
        label(setting_summary(item, value, sizeof(value)), 2, active ? palette->accent : settings_muted,
            251, y + 8, SETTING_VALUE_WIDTH, alpha);
        SDL_Color color = active ? palette->accent : settings_muted;
        SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
        const SDL_Point arrow[] = {{438, y + 11}, {443, y + 16}, {438, y + 21}};
        SDL_RenderDrawLines(renderer, arrow, SDL_arraysize(arrow));
    }
}

enum { OPTIONS_VISIBLE = 7, OPTIONS_TOP = 68, OPTIONS_STEP = 21 };

static void draw_settings_list(const char *const *items, int count, int offset, float alpha)
{
    int first = SDL_clamp(option - OPTIONS_VISIBLE / 2, 0, SDL_max(0, count - OPTIONS_VISIBLE));
    int end = SDL_min(first + OPTIONS_VISIBLE, count);
    int picker = option_menu == OPTIONS_BACKGROUND, theme_picker = option_menu == OPTIONS_THEME;
    for (int i = first; i < end; ++i) {
        int y = OPTIONS_TOP + (i - first) * OPTIONS_STEP + offset;
        int active = i == option;
        int row_width = SETTINGS_WIDTH - (count > OPTIONS_VISIBLE ? 8 : 0);
        const BackgroundEntry *entry = picker ? background_entry(i) : NULL;
        const char *name = picker ? (entry ? entry->title : tr(i == BACKGROUND_OFF ? TEXT_OFF : TEXT_BACKGROUND_RECEIVE)) : items[i];
        box(SETTINGS_LEFT, y, row_width, 19, active ? settings_active : settings_card, alpha);
        if (active) box(SETTINGS_LEFT, y, 3, 19, palette->accent, alpha);
        if (picker && ((entry && !SDL_strcasecmp(entry->file, background_file)) ||
            (i == BACKGROUND_OFF && !background_file[0])))
            box(SETTINGS_LEFT + row_width - 15, y + 7, 5, 5, palette->accent, alpha);
        int x = SETTINGS_LEFT + 11;
        if (theme_picker && i < THEME_COUNT) {
            theme_outline(x, y + 4, 10, 10, settings_muted, alpha * .65f);
            box(x + 1, y + 5, 8, 8, palettes[i].button, alpha);
            theme_outline(x + 13, y + 4, 10, 10, palettes[i].accent, alpha);
            x += 32;
        }
        int disabled = option_menu == OPTIONS_BRIDGE &&
            (extreme_saver || (!downloads.bridge_enabled && i != BRIDGE_MASTER));
        label(name, 2, active ? palette->accent : disabled ? settings_muted : palette->ink,
            x, y + 2, SETTINGS_LEFT + row_width - x - (picker ? 26 : 9), disabled ? alpha * .65f : alpha);
    }
    scroll_marker(count, OPTIONS_VISIBLE, first, OPTIONS_TOP + offset, OPTIONS_VISIBLE * OPTIONS_STEP - 2, alpha);
}

enum { HELP_VISIBLE = 9, HELP_CAPACITY = 24 };
static struct {
    int language, topic, count;
    char lines[HELP_CAPACITY][192];
    unsigned char icons[HELP_CAPACITY];
} help_text = { .language = -1 };

static void append_help(const char *text, int icon)
{
    while (*text && help_text.count < HELP_CAPACITY) {
        const char *separator = strstr(text, " | ");
        const char *end = separator ? separator : text + strlen(text);
        const char *line_end = bitmap_font_line_end(2, text, end, SETTINGS_WIDTH - (icon ? 28 : 0));
        int index = help_text.count++;
        int bytes = SDL_min(line_end - text, (int)sizeof(help_text.lines[0]) - 1);
        while (bytes && ((unsigned char)text[bytes] & 0xc0) == 0x80) --bytes;
        memcpy(help_text.lines[index], text, (size_t)bytes);
        help_text.lines[index][bytes] = 0;
        help_text.icons[index] = (unsigned char)icon;
        if (line_end == end) text = separator ? separator + 3 : end;
        else {
            text = line_end;
            while (*text == ' ') ++text;
        }
        icon = 0;
    }
}

static void draw_settings_help(int offset, float alpha)
{
    TextKey topic = help_topic();
    int language = get_language();
    if (help_text.language != language || help_text.topic != (int)topic) {
        help_text.language = language;
        help_text.topic = topic;
        help_text.count = 0;
        append_help(tr(topic), 0);
        if (topic == TEXT_HELP_THEME) append_help(tr(TEXT_PANEL_OUTLINES_HELP), 0);
        if (topic == TEXT_HELP_CHARGE || topic == TEXT_HELP_HIGH || topic == TEXT_HELP_LOW) {
            append_help(tr(TEXT_POWER_BOLT), 1);
            append_help(tr(TEXT_POWER_PLUG), 2);
            append_help(tr(TEXT_POWER_BATTERY), 3);
        }
    }
    help_top = SDL_clamp(help_top, 0, SDL_max(0, help_text.count - HELP_VISIBLE));
    int end = SDL_min(help_top + HELP_VISIBLE, help_text.count);
    for (int i = help_top; i < end; ++i) {
        int y = 72 + 17 * (i - help_top) + offset;
        int icon = help_text.icons[i], x = SETTINGS_LEFT;
        if (icon == 1 || icon == 2) draw_power_icon(x, y + 4, icon == 1, alpha);
        else if (icon == 3) draw_battery_icon(x, y + 3, 3, 3, 0, alpha);
        if (icon) x += 26;
        label(help_text.lines[i], 2, palette->ink, x, y, SETTINGS_RIGHT - x, alpha);
    }
    scroll_marker(help_text.count, HELP_VISIBLE, help_top, 72 + offset, HELP_VISIBLE * 17, alpha);
    int x = SETTINGS_LEFT;
    if (help_text.count > HELP_VISIBLE) {
        draw_control(x, SETTINGS_FOOTER + offset, ICON_UP_DOWN, TEXT_CONTROL_SELECT, 73, alpha);
        x += 73;
    }
    draw_control(x, SETTINGS_FOOTER + offset, ICON_BACK, TEXT_CONTROL_BACK, 80, alpha);
}

static void draw_settings_note(const char *note, int offset, float alpha)
{
    for (int line = 0; *note && line < 2; ++line) {
        const char *separator = strstr(note, " | ");
        const char *end = separator ? separator : note + strlen(note);
        const char *line_end = bitmap_font_line_end(3, note, end, SETTINGS_WIDTH);
        char text[192];
        snprintf(text, sizeof(text), "%.*s", (int)(line_end - note), note);
        label(text, 3, settings_muted, SETTINGS_LEFT, 214 + line * 11 + offset, SETTINGS_WIDTH, alpha);
        if (line_end == end) note = separator ? separator + 3 : end;
        else {
            note = line_end;
            while (*note == ' ') ++note;
        }
    }
}

static void render_settings(Uint32 now, float alpha)
{
    int offset = (int)((1 - alpha) * 7 + 0.5f);
    box(0, 0, 480, 272, backdrop, .72f * alpha);
    box(12, 8 + offset, 456, 256, settings_base, alpha);
    theme_outline(12, 8 + offset, 456, 256, settings_rule, alpha);
    box(SETTINGS_LEFT, 236 + offset, SETTINGS_WIDTH, 1, settings_rule, alpha);

    if (settings_help || option_menu) {
        static const TextKey titles[] = { TEXT_SETTINGS, TEXT_THEME, TEXT_ANIMATION, TEXT_BRIGHTNESS,
            TEXT_CHARGE, TEXT_SETTINGS_API, TEXT_BRIDGE_CUSTOM, TEXT_LANGUAGE, TEXT_SAVER_TITLE,
            TEXT_LOG_TITLE, TEXT_UPDATE_TITLE, TEXT_BACKGROUND };
        TextKey context = settings_help ? (option_menu ? titles[option_menu] : setting_titles[selected_setting()]) :
            settings_sections[settings_section].title;
        label(tr(context), 2, settings_muted, SETTINGS_LEFT, 13 + offset, SETTINGS_WIDTH, alpha);
        label(tr(settings_help ? TEXT_HELP_TITLE : titles[option_menu]), 0, palette->ink,
            SETTINGS_LEFT, 29 + offset, SETTINGS_WIDTH, alpha);
        box(SETTINGS_LEFT, 60 + offset, SETTINGS_WIDTH, 1, settings_rule, alpha);
    }
    if (settings_help) {
        draw_settings_help(offset, alpha);
        return;
    }
    draw_settings_controls(offset, alpha);
    if (!option_menu) {
        draw_settings_root(offset, alpha);
        if (settings_section == SECTION_CONNECTIONS && !extreme_saver && status[0] && net.config.key[0] && net.config.id[0])
            draw_settings_note(status, offset, alpha);
        return;
    }

    int length = 0;
    const char *const *items = NULL;
    if (option_menu == OPTIONS_BACKGROUND) length = background_count();
    else items = settings_rows(&length);
    draw_settings_list(items, length, offset, alpha);

    const char *note = settings_status;
    if (option_menu == OPTIONS_BACKGROUND) {
        if (background_transfer.thread)
            note = tr(!network_online(&net) ? TEXT_BACKGROUND_WAIT_WIFI :
                SDL_AtomicGet(&background_transfer.receiving) ? TEXT_BACKGROUND_RECEIVING : TEXT_BACKGROUND_WAIT_BRIDGE);
    } else if (option_menu == OPTIONS_API && !note[0] && !extreme_saver && net.config.key[0] && net.config.id[0]) {
        note = status;
    } else if (option_menu == OPTIONS_UPDATE && !settings_status[0]) {
        static const TextKey update_labels[] = { TEXT_UPDATE_VERSION, TEXT_UPDATE_CHECKING,
            TEXT_UPDATE_AVAILABLE, TEXT_UPDATE_CURRENT, TEXT_UPDATE_DOWNLOADING,
            TEXT_UPDATE_RESTART, TEXT_UPDATE_FAILED, TEXT_UPDATE_NO_ASSET };
        note = tr(update_labels[SDL_AtomicGet(&net.update.state)]);
    } else if (option_menu == OPTIONS_SAVER) {
        static char target[96], actual[96];
        static Uint32 last_clock_sample;
        if (!actual[0] || now - last_clock_sample >= 1000) {
            snprintf(target, sizeof(target), tr(TEXT_SAVER_CLOCK_FMT), PANEL_EXTREME_CPU_MHZ);
            snprintf(actual, sizeof(actual), tr(TEXT_SAVER_ACTUAL_FMT), scePowerGetCpuClockFrequencyInt());
            last_clock_sample = now;
        }
        label(target, 2, palette->ink, SETTINGS_LEFT + 11, 104 + offset, SETTINGS_WIDTH - 22, alpha);
        label(actual, 2, palette->accent, SETTINGS_LEFT + 11, 128 + offset, SETTINGS_WIDTH - 22, alpha);
        if (!power_available) note = tr(TEXT_SAVER_UNAVAILABLE);
        else if (power_status & POWER_SAVER_ERROR) note = tr(TEXT_SAVER_FAILED);
    } else if (option_menu == OPTIONS_BRIDGE) {
        if (extreme_saver) note = tr(TEXT_SAVER_BRIDGE_PAUSED);
        else if (!downloads.bridge_enabled) note = tr(TEXT_BRIDGE_DISABLED);
    } else if (option_menu == OPTIONS_CHARGE) {
        note = !power_available ? tr(TEXT_CHARGE_UNAVAILABLE) :
            power_status & POWER_CHARGE_ERROR ? tr(TEXT_CHARGE_FAILED) :
            power_status & POWER_CHARGE_HELD ? tr(TEXT_CHARGE_PAUSED) : tr(TEXT_CHARGE_HINT);
    } else if (option_menu == OPTIONS_BRIGHTNESS) {
        label(items[0], 0, palette->ink, SETTINGS_LEFT + 11, 87 + offset, SETTINGS_WIDTH - 22, alpha);
        box(SETTINGS_LEFT + 11, 127 + offset, SETTINGS_WIDTH - 22, 8, settings_card, alpha);
        box(SETTINGS_LEFT + 11, 127 + offset, (SETTINGS_WIDTH - 22) * draft_brightness / 100, 8, palette->accent, alpha);
        note = extreme_saver ? tr(TEXT_SAVER_BRIGHTNESS) : !draft_brightness ? "" :
            power_status & POWER_DIMMED ? tr(TEXT_BACKLIGHT) : tr(TEXT_SOFTWARE_DIM);
    }
    if (note[0]) draw_settings_note(note, offset, alpha);
}

static void draw_profile_level(int level)
{
    static SDL_Texture *ring;
    static int previous = -1;
    static const SDL_Color colors[] = {
        {178,188,198,255}, {240,101,110,255}, {235,146,91,255}, {238,200,101,255},
        {160,208,113,255}, {108,201,138,255}, {103,206,190,255}, {100,188,225,255},
        {118,154,241,255}, {178,143,239,255}
    };
    SDL_Color color = colors[level / 10 % (int)SDL_arraysize(colors)];
    if (level != previous) {
        previous = level;
        if (!ring) ring = view_create_texture(SDL_PIXELFORMAT_ABGR4444, SDL_TEXTUREACCESS_STREAMING, 32, 32);
        if (ring) {
            Uint16 pixels[32*32];
            unsigned rgb = (color.r >> 4) | ((color.g >> 4) << 4) | ((color.b >> 4) << 8);
            for (int y = 0; y < 32; ++y) {
                for (int x = 0; x < 32; ++x) {
                    float d = sqrtf((x-15.5f)*(x-15.5f)+(y-15.5f)*(y-15.5f));
                    float edge = SDL_clamp(1.40f - fabsf(d - 13.3f), 0.f, 1.f);
                    pixels[y*32+x] = (Uint16)(rgb | ((unsigned)(edge * 15.f + .5f) << 12));
                }
            }
            SDL_SetTextureBlendMode(ring, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(ring, NULL, pixels, 32 * sizeof(*pixels));
        }
    }
    const SDL_Color blue = {112, 208, 247, 255};
    int width = label(tr(TEXT_PROFILE_LEVEL), 1, blue, 319, 70, 88, 1);
    SDL_Rect dst = {319 + width + 5, 63, 32, 32};
    if (ring) SDL_RenderCopy(renderer, ring, NULL, &dst);
    char value[12];
    snprintf(value, sizeof(value), "%d", level);
    label_centered(value, 2, palette->ink, dst.x + 16, dst.y + 16, 29, 1);
}

static void draw_profile(Uint32 now)
{
    static unsigned seen_revision;
    static unsigned texture_revision;
    static int texture_config = -1;
    enum { CARD_TEXTURE_SLOTS = 6 };
    static int badge_uploaded;
    static struct {
        SDL_Texture *texture;
        int index;
        unsigned touch;
    } card_slots[CARD_TEXTURE_SLOTS];
    static unsigned card_clock;
    static SDL_Texture *badge_texture, *profile_photo;
    static int photo_uploaded;
    static Uint32 scroll_epoch;
    static Uint32 loading_since;
    static int was_loading;
    static int ready[PROFILE_CARDS], ready_count;
    static Uint16 pixels[PROFILE_BADGE_SIZE * PROFILE_BADGE_SIZE];
    ProfileGame games[PROFILE_GAMES];
    char name[96], location[144], avatar_url[200], badge[96], xp[32];
    SDL_Rect art[PROFILE_CARDS];
    int loaded, inventory, cards, waiting = 0;
    int values[3], level;
    SDL_LockMutex(net.lock);
    SteamProfile *profile = &net.profile;
    loaded = profile->loaded;
    level = profile->level;
    values[0] = profile->games;
    values[1] = profile->badges;
    values[2] = profile->screenshots;
    inventory = profile->inventory;
    cards = profile->cards;
    int has_account = net.config.key[0] && net.config.id[0];
    unsigned revision = net.profile_revision;
    unsigned new_texture_revision = net.profile_texture_revision;
    int config_revision = net.config_revision;
    SDL_strlcpy(name, loaded ? profile->player.name : "", sizeof(name));
    SDL_strlcpy(avatar_url, loaded ? profile->player.avatar : "", sizeof(avatar_url));
    SDL_strlcpy(location, loaded ? profile->location : "", sizeof(location));
    SDL_strlcpy(badge, loaded ? profile->badge_name : "", sizeof(badge));
    SDL_strlcpy(xp, loaded ? profile->badge_xp : "", sizeof(xp));
    memcpy(games, profile->top, sizeof(games));
    int badge_ready = loaded && profile->badge_ready;
    int photo_ready = loaded && profile->avatar_ready;
    if (!photo_ready) photo_uploaded = 0;
    int next_ready[PROFILE_CARDS], next_count = 0;
    for (int i = 0; i < cards; ++i) {
        const ProfileCard *card = &profile->card[i];
        art[i] = (SDL_Rect){card->art_x, card->art_y, card->art_w, card->art_h};
        if (profile->card[i].ready > 0) next_ready[next_count++] = i;
        if (!profile->card[i].ready) ++waiting;
    }
    SDL_UnlockMutex(net.lock);
    float fill = panel_opacity / 100.0f;
    float outline = panel_outlines ? .9f : 0;
    int loading = has_account && !extreme_saver && (!inventory || waiting) && network_online(&net);
    if (loading && !was_loading) loading_since = now;
    was_loading = loading;
    if (texture_config != config_revision || texture_revision != new_texture_revision) {
        texture_config = config_revision;
        texture_revision = new_texture_revision;
        badge_uploaded = photo_uploaded = 0;
        for (int i = 0; i < CARD_TEXTURE_SLOTS; ++i) card_slots[i].index = -1;
    }
    if (photo_ready && !photo_uploaded) {
        static Uint16 avatar_pixels[PROFILE_AVATAR_SIZE * PROFILE_AVATAR_SIZE];
        SDL_LockMutex(net.lock);
        memcpy(avatar_pixels, profile->avatar_pixels, sizeof(avatar_pixels));
        SDL_UnlockMutex(net.lock);
        SDL_Texture *photo = view_upload_texture(SDL_PIXELFORMAT_ABGR4444,
            PROFILE_AVATAR_SIZE, PROFILE_AVATAR_SIZE, avatar_pixels, PROFILE_AVATAR_SIZE * sizeof(*avatar_pixels));
        if (photo) {
            view_destroy_texture(profile_photo);
            profile_photo = photo;
            SDL_SetTextureScaleMode(profile_photo, SDL_ScaleModeLinear);
            photo_uploaded = 1;
        }
    }
    if (seen_revision != revision) {
        if (!ready_count || next_count < ready_count) scroll_epoch = now;
        ready_count = next_count;
        memcpy(ready, next_ready, (size_t)ready_count * sizeof(*ready));
        seen_revision = revision;
    }
    if (badge_ready && !badge_uploaded) {
        SDL_LockMutex(net.lock);
        memcpy(pixels, profile->badge_pixels, sizeof(pixels));
        SDL_UnlockMutex(net.lock);
        SDL_Texture *updated_badge = view_upload_texture(SDL_PIXELFORMAT_ABGR4444,
            PROFILE_BADGE_SIZE, PROFILE_BADGE_SIZE, pixels, PROFILE_BADGE_SIZE * sizeof(*pixels));
        if (updated_badge) {
            SDL_SetTextureBlendMode(updated_badge, SDL_BLENDMODE_BLEND);
            view_destroy_texture(badge_texture);
            badge_texture = updated_badge;
            badge_uploaded = 1;
        }
    }

    if (photo_uploaded && profile_photo) {
        SDL_Rect dest = {19, 66, 56, 56};
        SDL_RenderCopy(renderer, profile_photo, NULL, &dest);
    } else if (name[0]) draw_profile_avatar(&net, avatar_url, name, 19, 66, 56);
    label(name[0] ? name : tr(loaded ? TEXT_STEAM_USER : TEXT_PROFILE_WAIT), 0, palette->ink, 92, 63, 205, 1);
    if (location[0]) {
        char *country = strrchr(location, ',');
        if (country && country[1]) {
            *country++ = 0;
            while (*country == ' ') ++country;
            label(location, 3, palette->accent, 92, 88, 205, 1);
            label(country, 3, palette->accent, 92, 103, 205, 1);
        } else label(!strcmp(location,"CZ") ? tr(TEXT_PROFILE_CZ) : location,
            2, palette->accent, 92, 91, 205, 1);
    }
    if (loaded && level >= 0) draw_profile_level(level);
    if (badge[0]) {
        if (badge_ready && badge_texture) {
            SDL_Rect dst = {316, 102, 27, 27};
            SDL_RenderCopy(renderer, badge_texture, NULL, &dst);
        }
        label(badge, 2, palette->ink, 348, 100, 111, 1);
        if (xp[0]) label(xp, 3, palette->accent, 348, 115, 111, 1);
    }

    draw_panel(16, 136, 289, 46, palette->card, fill, outline);
    label(tr(TEXT_PROFILE_GAMES), 2, palette->accent, 24, 136, 272, 1);
    for (int i = 0; loaded && i < 2 && games[i].minutes; ++i) {
        int y = 151 + i * 13;
        char hours[20];
        snprintf(hours, sizeof(hours), "%u h", games[i].minutes / 60);
        label(games[i].name, 2, palette->ink, 24, y, 212, 1);
        label(hours, 2, palette->accent, 246, y, 55, 1);
    }

    draw_panel(312, 136, 152, 127, palette->card, fill, outline);
    label(tr(TEXT_PROFILE_STATS), 2, palette->accent, 320, 140, 136, 1);
    static const TextKey stats[] = {TEXT_PROFILE_OWNED, TEXT_PROFILE_BADGES, TEXT_PROFILE_SCREENSHOTS};
    int row = 0;
    for (int i = 0; loaded && i < 3; ++i) {
        if (values[i] < 0) continue;
        char value[56];
        snprintf(value, sizeof(value), "%s %d", tr(stats[i]), values[i]);
        label(value, 2, palette->ink, 320, 162 + 18 * row++, 132, 1);
    }

    draw_panel(16, 186, 289, 77, palette->card, fill, outline);
    int title_width = label(tr(TEXT_PROFILE_CARDS), 2, palette->accent, 24, 186, loading ? 172 : 272, 1);
    if (loading) {
        char text[64];
        int dots = 1 + (int)(((now - loading_since) / 250u) % 5);
        snprintf(text, sizeof(text), "%s%.*s", tr(TEXT_PROFILE_LOADING), dots, ".....");
        int x = 24 + title_width + 10;
        label(text, 2, palette->ink, x, 186, 297 - x, 1);
    }
    if (ready_count && next_count) {
        SDL_Rect clip = {18, 202, 285, 61};
        SDL_RenderSetClipRect(renderer, &clip);
        const int pitch = 72;
        unsigned travelled = (unsigned)(((uint64_t)(now - scroll_epoch) * 34 / 1000) % (ready_count * pitch));
        int left = ready_count == 1 ? 125 : 18 - (int)(travelled % pitch);
        int start = (int)(travelled / pitch);
        int visible = ready_count == 1 ? 1 : 5;
        int read_budget = 1;
        for (int i = 0; i < (ready_count > 1 ? visible + 1 : visible); ++i) {
            int index = ready[(start+i) % ready_count];
            if (index >= cards) continue;
            SDL_Rect source = art[index];
            if (source.w <= 0 || source.h <= 0) continue;
            float scale = SDL_min(66.f / source.w, 56.f / source.h);
            int w = SDL_max(1, (int)(source.w * scale));
            int h = SDL_max(1, (int)(source.h * scale));
            SDL_Rect dest = {left + i * pitch + (pitch - w) / 2, 205 + (56 - h) / 2, w, h};
            int slot = -1, oldest = 0;
            for (int j = 0; j < CARD_TEXTURE_SLOTS; ++j) {
                if (card_slots[j].index == index) { slot = j; break; }
                if (card_slots[j].touch < card_slots[oldest].touch) oldest = j;
            }
            if (slot < 0 && read_budget) {
                char url[420];
                SDL_LockMutex(net.lock);
                SDL_strlcpy(url, profile->card[index].url, sizeof(url));
                SDL_UnlockMutex(net.lock);
                static ProfileArtwork cached;
                --read_budget;
                if (image_store_read(folder, IMAGE_CARD, url, &cached, sizeof(cached))) {
                    slot = oldest;
                    card_slots[slot].index = -1;
                    if (!card_slots[slot].texture)
                        card_slots[slot].texture = view_create_texture(SDL_PIXELFORMAT_BGR565,
                            SDL_TEXTUREACCESS_STREAMING, PROFILE_CARD_W, PROFILE_CARD_H);
                    if (card_slots[slot].texture && !SDL_UpdateTexture(card_slots[slot].texture,
                        NULL, cached.pixels, PROFILE_CARD_W*2)) card_slots[slot].index = index;
                    else slot = -1;
                }
            }
            if (slot >= 0) {
                card_slots[slot].touch = ++card_clock;
                if (i < visible) SDL_RenderCopy(renderer, card_slots[slot].texture, &source, &dest);
            }
        }
        SDL_RenderSetClipRect(renderer, NULL);
    } else if (!loading) label(tr(inventory < 0 ? TEXT_PROFILE_PRIVATE : inventory && !cards ? TEXT_PROFILE_EMPTY :
        cards && !waiting ? TEXT_PROFILE_ART_FAILED : TEXT_PROFILE_WAIT), 2, palette->ink, 24, 222, 270, 1);
}


static void draw_favorite_controls(void)
{
    draw_panel(16, 227, 448, 38, settings_base, .96f, panel_outlines ? .9f : 0);
    draw_control(25, 239, ICON_UP_DOWN, TEXT_CONTROL_SELECT, 73, 1);
    draw_control(98, 239, ICON_LEFT_RIGHT, TEXT_FAVORITES_PAGES, 89, 1);
    draw_control(187, 239, ICON_CONFIRM, TEXT_FAVORITES_TOGGLE, 137, 1);
    draw_control(324, 239, ICON_BACK, TEXT_FAVORITES_RESUME, 130, 1);
}

static void draw_tab(Uint32 now, int profile, int offset, Uint32 *ticker_time, float modal_alpha)
{
    if (offset <= -480 || offset >= 480) return;
    const SDL_Rect viewport = {offset, 0, 480, 272};
    SDL_RenderSetViewport(renderer, offset ? &viewport : NULL);
    label(tr(profile ? TEXT_PROFILE_TITLE : TEXT_FRIENDS), 0, palette->ink, 18, 12,
        debug_is_pinned() && !debug_is_visible() && !modal_alpha ? 155 : 295, 1);
    if (profile) {
        label(tr(TEXT_PROFILE_BACK), 3, palette->accent, 19, 42, 150, 1);
        draw_profile(now);
        return;
    }

    char summary[112];
    if (picking_friends) snprintf(summary, sizeof(summary), "%s · %d/%d", tr(TEXT_FAVORITES), page + 1, SDL_max(1, pages()));
    else {
        snprintf(summary, sizeof(summary), tr(TEXT_ONLINE_COUNT), count);
        if (pages() > 1) {
            size_t length = strlen(summary);
            snprintf(summary + length, sizeof(summary) - length, " · %d/%d", page + 1, pages());
        }
    }
    int width = label(summary, 3, palette->accent, 19, 42, 130, 1);
    if (!picking_friends) {
        snprintf(summary, sizeof(summary), tr(TEXT_PLAYING_COUNT), playing_count, count);
        int x = 26 + width;
        label(summary, 3, (SDL_Color){155, 225, 125, 255}, x, 42, 258 - x, 1);
    }
    if (!picking_friends) label(tr(TEXT_PROFILE_NEXT), 3, palette->accent, 266, 42, 95, 1);
    if (!extreme_saver && !count) {
        draw_status(status, 1, palette->ink, 20, 109, 438, 23, 1);
        if (!net.config.key[0] || !net.config.id[0])
            label(tr(TEXT_SETUP_HINT), 2, palette->accent, 20, 133, 438, 1);
    } else if (count) {
        draw_rows(now);
    }
    Uint32 before_ticker = SDL_GetTicks();
    if (picking_friends) draw_favorite_controls();
    else {
        draw_download(now);
        draw_game_notice(now);
    }
    *ticker_time += SDL_GetTicks() - before_ticker;
}

static void render(Uint32 now)
{
    Uint32 started = SDL_GetTicks();
    view_begin_frame(now);
    float modal_alpha = settings_animation(now);
    if (modal_alpha > 0) view_text_budget(0);
    int theme_picker = option_menu == OPTIONS_THEME;
    palette = &palettes[extreme_saver || theme_picker ? 2 : theme];
    SDL_SetRenderDrawColor(renderer, backdrop.r, backdrop.g, backdrop.b, 255);
    SDL_RenderClear(renderer);
    draw_background_layer(now, !extreme_saver && !theme_picker);
    Uint32 header_done = SDL_GetTicks(), ticker_time = 0;
    if (tab_slide) {
        float progress = SDL_min(1.f, (now - tab_slide) / (float)TAB_SLIDE_MS);
        int x = (int)(480 * progress * progress * (3 - 2 * progress) + .5f);
        int direction = profile_tab ? 1 : -1;
        draw_tab(now, !profile_tab, -direction * x, &ticker_time, modal_alpha);
        draw_tab(now, profile_tab, direction * (480 - x), &ticker_time, modal_alpha);
        SDL_RenderSetViewport(renderer, NULL);
    } else draw_tab(now, profile_tab, 0, &ticker_time, modal_alpha);

    draw_saver_spinner(now);
    box(365, 15, 99, 24, palette->button, 1);
    SDL_SetRenderDrawColor(renderer, palette->ink.r, palette->ink.g, palette->ink.b, 255);
    const SDL_Point triangle[] = {{372,31},{376,23},{380,31},{372,31}};
    SDL_RenderDrawLines(renderer, triangle, 4);
    label(tr(TEXT_SETTINGS), 2, palette->ink, 386, 19, 74, 1);
    draw_system_status(now);
    Uint32 ticker_done = SDL_GetTicks();
    if (modal_alpha > 0) {
        view_text_budget(4);
        render_settings(now, modal_alpha);
    }
    int level = effective_brightness();
    if (debug_is_visible()) debug_draw(&downloads, power_status, level, now);
    else if (!modal_alpha) debug_draw_pinned();
    if (!extreme_saver) status_notice_draw(now);
    if (level && level < 100 && !(power_status & POWER_DIMMED))
        box(0, 0, 480, 272, (SDL_Color){0, 0, 0, 255}, (100 - level) / 100.0f);
    if (!profile_tab && !tab_slide && !picking_friends && view_can_prepare_text() && !modal_alpha && !slide &&
        !debug_is_visible() && option_menu == OPTIONS_NONE)
        prepare_panel_text(now);
    Uint32 present_started = SDL_GetTicks();
    SDL_RenderPresent(renderer);
    render_time.header = header_done - started;
    render_time.friends = ticker_done - header_done - ticker_time;
    render_time.ticker = ticker_time;
    render_time.overlay = present_started - ticker_done;
    render_time.present = SDL_GetTicks() - present_started;
}

static void log_frame(Uint32 start, Uint32 input, Uint32 sync, Uint32 draw, Uint32 wifi, Uint32 end)
{
    static Uint32 reported, window_start, max_frame;
    static unsigned frames, slow_frames;
    if (!window_start) window_start = start;
    Uint32 elapsed = end - start;
    ++frames;
    if (elapsed > max_frame) max_frame = elapsed;
    if (elapsed >= 34) {
        ++slow_frames;
        if (!reported || end - reported >= 250 || elapsed >= 250) {
            diagnostic_log_event("slow frame total=%u input=%u sync=%u jobs=%u header=%u friends=%u ticker=%u ui=%u present=%u wifi=%u",
                (unsigned)elapsed, (unsigned)(input - start), (unsigned)(sync - input),
                (unsigned)(draw - sync), (unsigned)render_time.header, (unsigned)render_time.friends,
                (unsigned)render_time.ticker, (unsigned)render_time.overlay, (unsigned)render_time.present,
                (unsigned)(end - wifi));
            reported = end;
        }
    }
    if (end - window_start >= 5000) {
        diagnostic_log_event("frames count=%u span=%u slow=%u max=%u settings=%d debug=%d saver=%d",
            frames, (unsigned)(end - window_start), slow_frames, (unsigned)max_frame,
            settings, debug_is_visible(), extreme_saver);
        window_start = end;
        max_frame = frames = slow_frames = 0;
    }
}

static int exit_callback(int unknown, int reason, void *data)
{
    (void)unknown; (void)reason; (void)data;
    panel_power_release();
    diagnostic_log_event("exit via HOME");
    SDL_AtomicSet(&net.stop, 1);
    diagnostic_log_stop();
    sceKernelExitGame();
    return 0;
}

static int callbacks(SceSize size, void *arg)
{
    (void)size; (void)arg;
    SceUID callback = sceKernelCreateCallback("Steam panel exit", exit_callback, NULL);
    if (callback >= 0) sceKernelRegisterExitCallback(callback);
    sceKernelSleepThreadCB();
    return 0;
}

static void fatal(const char *message)
{
    pspDebugScreenInit();
    pspDebugScreenPrintf("Steam Panel\n\n%s\n\nPress HOME to exit.\n", message);
    while (!SDL_AtomicGet(&net.stop)) sceKernelDelayThread(16000);
    sceKernelExitGame();
}

static int adjust(int value, int delta, int low, int high)
{
    value += delta;
    return value < low ? low : value > high ? high : value;
}

static void set_bridge_enabled(int enabled)
{
    if (!downloads.lock) return;
    SDL_LockMutex(downloads.lock);
    downloads.bridge_enabled = enabled;
    downloads.pairing = 0;
    downloads.status.state = -1;
    downloads.revision++;
    SDL_UnlockMutex(downloads.lock);
    if (enabled && downloads.enabled && downloads.code[0]) start_download_worker();
    save_preferences();
}

static void set_extreme_saver(int enabled)
{
    extreme_saver = enabled;
    if (enabled) status_notice_mute(1);
    auto_wifi = 0;
    wifi_requested = 0;
    SDL_AtomicSet(&net.achievements_enabled, achievements_enabled || enabled);
    SDL_AtomicSet(&net.saver, enabled);
    SDL_LockMutex(net.lock);
    net.notice_head = net.notice_count = 0;
    net.notice_avatar[0] = 0;
    net.status[0] = 0;
    SDL_UnlockMutex(net.lock);
    if (downloads.lock) {
        SDL_LockMutex(downloads.lock);
        downloads.pairing = 0;
        downloads.status.state = -1;
        downloads.revision++;
        SDL_UnlockMutex(downloads.lock);
    }
    slide = 0;
    revision = -1;
    hold = SDL_GetTicks();
    settings_status[0] = 0;
    if (!enabled) {
        status_notice_mute(0);
        SDL_AtomicSet(&net.refresh, 1);
        if (!SDL_AtomicGet(&net.wifi_selected) && net.config.key[0] && net.config.id[0])
            start_saved_network();
        if (downloads.enabled && downloads.code[0]) start_download_worker();
    }
}

static void customize(unsigned push)
{
    if (extreme_saver && option_menu == OPTIONS_BRIDGE) return;
    int step = (push & PSP_CTRL_RIGHT) ? 1 : (push & PSP_CTRL_LEFT) ? -1 : 0;
    int confirm = !!(push & PSP_CTRL_CROSS);
    int options = option_menu == OPTIONS_API ? API_COUNT : downloads.bridge_enabled ? BRIDGE_COUNT : 1;
    if (push & PSP_CTRL_UP) option = (option + options - 1) % options;
    if (push & PSP_CTRL_DOWN) option = (option + 1) % options;
    if (!step && !confirm) return;
    if (confirm) settings_status[0] = 0;
    if (option_menu == OPTIONS_BRIDGE) {
        if (option == BRIDGE_MASTER) {
            int enabled = confirm ? !downloads.bridge_enabled : step > 0;
            if (enabled != downloads.bridge_enabled) set_bridge_enabled(enabled);
        } else if (downloads.bridge_enabled) {
            if (option == BRIDGE_DOWNLOADS && (confirm || (step > 0) != downloads.enabled)) configure_downloads(0);
            if (option == BRIDGE_PAIR && confirm && downloads.lock) begin_pairing();
            if (option == BRIDGE_CODE && confirm) configure_downloads(1);
            if (option == BRIDGE_RETRY_OPTION && confirm && downloads.lock) {
                SDL_LockMutex(downloads.lock);
                int paired = downloads.code[0] != 0;
                if (paired && downloads.enabled) {
                    downloads.status.state = -1;
                    ++downloads.revision;
                }
                SDL_UnlockMutex(downloads.lock);
                if (paired && downloads.enabled) start_download_worker();
                SDL_strlcpy(settings_status, tr(!paired ? TEXT_PAIR_REQUIRED :
                    downloads.enabled ? TEXT_WAIT_BRIDGE : TEXT_PANEL_OFF), sizeof(settings_status));
            }
            if (option == BRIDGE_TRANSITION && step) {
                panel_ms = adjust(panel_ms, step*20, 100, 1200);
                custom_save_at = SDL_GetTicks() + 500;
            }
        }
        return;
    }
    if ((option == API_KEY || option == API_ID) && confirm) {
        configure_account(option == API_KEY);
        return;
    }
    switch (option) {
        case API_ALERTS:
            notices_enabled = confirm ? !notices_enabled : step > 0;
            SDL_LockMutex(net.lock);
            net.notice_count = net.notice_head = 0;
            net.notice_avatar[0] = 0;
            SDL_UnlockMutex(net.lock);
            break;
        case API_ALERT_TIME: notice_seconds = adjust(notice_seconds, step, 1, 30); break;
        case API_ACHIEVEMENTS: achievements_enabled = confirm ? !achievements_enabled : step > 0; break;
        case API_ACHIEVEMENT_WAIT: achievement_wait = adjust(achievement_wait, step, 0, 60); break;
        case API_ACHIEVEMENT_SPEED: achievement_speed = adjust(achievement_speed, step, 8, 60); break;
        case API_PAGE_TIME: page_seconds = adjust(page_seconds, step, 2, 30); break;
        case API_REFRESH:
            if (extreme_saver) return;
            api_refresh_seconds = adjust(api_refresh_seconds, step*5,
                STEAM_PRESENCE_MIN_SECONDS, STEAM_PRESENCE_MAX_SECONDS);
            break;
        case API_PROFILE_REFRESH: profile_refresh_minutes = adjust(profile_refresh_minutes, step, 3, 60); break;
        default: return;
    }
    SDL_AtomicSet(&net.refresh_interval, api_refresh_seconds);
    SDL_AtomicSet(&net.profile_refresh_minutes, profile_refresh_minutes);
    SDL_AtomicSet(&net.achievements_enabled, achievements_enabled || extreme_saver);
    custom_save_at = SDL_GetTicks() + 500;
}

static void reset_brightness(void)
{
    draft_brightness = 0;
    if (!brightness) return;
    brightness = 0;
    save_preferences();
}

static void power_options(unsigned push)
{
    int step = (push & PSP_CTRL_RIGHT) ? 1 : (push & PSP_CTRL_LEFT) ? -1 : 0;
    if (option_menu == OPTIONS_BRIGHTNESS) {
        if (push & PSP_CTRL_SQUARE) {
            reset_brightness();
            return;
        }
        if (step) draft_brightness = adjust(draft_brightness ? draft_brightness : 100, step, 1, 100);
    } else {
        if (push & PSP_CTRL_UP) option = (option + 2) % 3;
        if (push & PSP_CTRL_DOWN) option = (option + 1) % 3;
        if (step && option == 0) draft_enabled = step > 0;
        if (step && option == 1) draft_high = adjust(draft_high, step, draft_low + 1, 100);
        if (step && option == 2) draft_low = adjust(draft_low, step, 1, draft_high - 1);
    }
    if (!(push & PSP_CTRL_CROSS)) return;
    if (option_menu == OPTIONS_BRIGHTNESS) {
        brightness = draft_brightness;
    } else {
        charge_enabled = draft_enabled;
        charge_high = draft_high;
        charge_low = draft_low;
    }
    save_preferences();
    option_menu = OPTIONS_NONE;
}

int main(int argc, char **argv)
{
    if (argc > 0 && argv && argv[0]) {
        const char *slash = strrchr(argv[0], '/');
        if (slash && strchr(argv[0], ':') && (size_t)(slash - argv[0]) < sizeof(folder))
            snprintf(folder, sizeof(folder), "%.*s", (int)(slash - argv[0]), argv[0]);
    }
    SceUID callback_thread = sceKernelCreateThread("Steam callbacks", callbacks, 0x20, 0x1000, 0, NULL);
    if (callback_thread >= 0) sceKernelStartThread(callback_thread, 0, NULL);
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) fatal(SDL_GetError());
    path(preferences, sizeof(preferences), "view.ini");
    read_preferences();
    path(favorites_path, sizeof(favorites_path), "favorites.ini");
    favorites_read(&favorites, favorites_path);
    path(log_path, sizeof(log_path), "Debug.log");
    if (log_enabled && !diagnostic_log_start(log_path)) log_enabled = 0;
    diagnostic_log_event("startup cpu_mhz=%d", scePowerGetCpuClockFrequencyInt());
    SDL_Window *window = SDL_CreateWindow("Steam Panel", 0, 0, 480, 272, SDL_WINDOW_SHOWN);
    if (!window) fatal(SDL_GetError());
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, 0);
    if (!renderer) fatal(SDL_GetError());
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    char font_folder[420];
    path(font_folder, sizeof(font_folder), "BitmapFonts");
    if (!view_init(font_folder)) fatal("Cannot read BitmapFonts. Copy the full test package.");
    notice_audio_init();
    SDL_AtomicSet(&net.refresh_interval, api_refresh_seconds);
    SDL_AtomicSet(&net.profile_refresh_minutes, profile_refresh_minutes);
    SDL_AtomicSet(&net.achievements_enabled, achievements_enabled);
    char power_module[420];
    path(power_module, sizeof(power_module), "SteamPanelPower.prx");
    power_available = panel_power_open(power_module);
    if (power_available)
        power_status = update_panel_power(effective_brightness());
    diagnostic_log_event("startup presence=%ds achievements=%d bridge=%d power_module=%d",
        api_refresh_seconds, achievements_enabled, downloads.bridge_enabled, power_available);
    path(net.cert, sizeof(net.cert), "cacert.pem");
    SDL_strlcpy(net.update.folder, folder, sizeof(net.update.folder));
    char rate_path[420];
    path(rate_path, sizeof(rate_path), "steam-rate.txt");
    steam_rate_file(rate_path);
    net.lock = SDL_CreateMutex();
    if (!net.lock) fatal("Cannot create network mutex.");
    downloads.lock = SDL_CreateMutex();
#ifdef STEAM_PANEL_UI_TEST
    for (int i = 0; i < 9; ++i) {
        Friend *friend = &net.roster[i];
        snprintf(friend->id, sizeof(friend->id), "%017d", i + 1);
        snprintf(friend->name, sizeof(friend->name), "%s %d", i % 2 ? "Přemysl" : "Eliška", i + 1);
        snprintf(friend->game, sizeof(friend->game), "%s", i % 2 ? "Counter-Strike 2" : "ARC Raiders");
        friend->state = 1;
        friend->playing = i % 3 != 2;
    }
    net.count = 9;
    net.revision = 1;
#else
    if (load_config(folder, &net.config)) start_saved_network();
    else snprintf(net.status, sizeof(net.status), tr(TEXT_SETUP));
    if (downloads.bridge_enabled && downloads.enabled && downloads.code[0]) start_download_worker();
#endif

    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);
    unsigned prev = 0;
    hold = SDL_GetTicks();
    Uint32 next_power = hold;
    Uint32 next_adjust = hold;
    while (!SDL_AtomicGet(&net.stop)) {
        unsigned vblank = sceDisplayGetVcount();
        Uint32 frame_start = SDL_GetTicks();
        SDL_Event event;
        while (SDL_PollEvent(&event)) if (event.type == SDL_QUIT) SDL_AtomicSet(&net.stop, 1);
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(&pad, 1);
        unsigned push = pad.Buttons & ~prev;
        prev = pad.Buttons;
#ifdef STEAM_PANEL_DEV
        int capture = !!(push & PSP_CTRL_SELECT);
#endif
        push = debug_input(pad.Buttons, push, SDL_GetTicks());
        if (push & PSP_CTRL_START) {
            debug_toggle_pinned();
            push &= ~PSP_CTRL_START;
        }
        if (!settings && !profile_tab && !tab_slide && (picking_friends || (push & PSP_CTRL_CIRCLE))) {
            edit_favorites(push, frame_start);
            push = 0;
        }
        if (push & PSP_CTRL_TRIANGLE) {
            if (settings) {
                if (!settings_help) help_top = 0;
                settings_help = 1;
            }
            else { settings = 1; option_menu = 0; settings_status[0] = 0; }
            push = 0;
        } else if (settings_help && (push & PSP_CTRL_CIRCLE)) {
            settings_help = 0;
            push = 0;
        }
        if (settings_help) {
            if (push & PSP_CTRL_UP) help_top = SDL_max(0, help_top - 1);
            if (push & PSP_CTRL_DOWN) ++help_top;
            push = 0;
        }
        if (push & PSP_CTRL_CIRCLE) {
            if (option_menu) {
                option_menu = 0;
                settings_status[0] = 0;
            }
            else if (settings) settings = 0;
        }
        int adjust_options = settings && (option_menu == OPTIONS_API || option_menu == OPTIONS_BRIDGE ||
            option_menu == OPTIONS_BRIGHTNESS || option_menu == OPTIONS_CHARGE || option_menu == OPTIONS_SAVER);
        if (adjust_options || (settings && option_menu == OPTIONS_THEME && option == THEME_OPACITY)) {
            unsigned horizontal = settings_help || debug_is_visible() ? 0 :
                pad.Buttons & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT);
            Uint32 now = SDL_GetTicks();
            if (!horizontal || (push & horizontal)) next_adjust = now + 380;
            else if (SDL_TICKS_PASSED(now, next_adjust)) {
                push |= horizontal;
                next_adjust = now + 90;
            }
        }
        if (adjust_options) {
            Uint32 now = SDL_GetTicks();
            if (option_menu == OPTIONS_API || option_menu == OPTIONS_BRIDGE) customize(push);
            else if (option_menu == OPTIONS_SAVER) {
                if (push & PSP_CTRL_CROSS) {
                    set_extreme_saver(!extreme_saver);
                    next_power = now;
                }
            }
            else power_options(push);
            if (push & PSP_CTRL_CROSS) {
                sceCtrlPeekBufferPositive(&pad, 1);
                prev = pad.Buttons;
            }
        } else if (settings && option_menu == OPTIONS_UPDATE) {
            if (push & PSP_CTRL_CROSS) {
                int state = SDL_AtomicGet(&net.update.state);
                settings_status[0] = 0;
                if (extreme_saver) SDL_strlcpy(settings_status, tr(TEXT_UPDATE_SAVER), sizeof(settings_status));
                else if (!network_online(&net)) {
                    if (!SDL_AtomicGet(&net.wifi_selected) && !wifi_requested) start_saved_network();
                    SDL_strlcpy(settings_status, tr(TEXT_UPDATE_WIFI), sizeof(settings_status));
                } else if (state != UPDATE_CHECKING && state != UPDATE_DOWNLOADING && state != UPDATE_INSTALLED) {
                    int command = state == UPDATE_AVAILABLE ? UPDATE_DOWNLOADING : UPDATE_CHECKING;
                    SDL_AtomicSet(&net.update.state, command);
                    SDL_AtomicSet(&net.update.command, command);
                }
            }
        } else if (settings && option_menu == OPTIONS_LOG) {
            if (push & (PSP_CTRL_UP | PSP_CTRL_DOWN)) {
                option = (option + ((push & PSP_CTRL_UP) ? LOG_COUNT - 1 : 1)) % LOG_COUNT;
                settings_status[0] = 0;
            }
            if (push & PSP_CTRL_CROSS) {
                if (option == LOG_CLEAR) {
                    int cleared = diagnostic_log_clear(log_path, log_enabled);
                    SDL_strlcpy(settings_status, tr(cleared ? TEXT_LOG_CLEARED : TEXT_LOG_FAILED),
                        sizeof(settings_status));
                } else {
                    int changed = log_enabled ? diagnostic_log_stop() : diagnostic_log_start(log_path);
                    if (changed) {
                        log_enabled = !log_enabled;
                        save_preferences();
                    }
                    SDL_strlcpy(settings_status, changed ? "" : tr(TEXT_LOG_FAILED), sizeof(settings_status));
                }
            }
        } else if (settings && option_menu == OPTIONS_THEME) {
            int amount = THEME_OPTIONS;
            if (push & PSP_CTRL_UP) option = (option + amount - 1) % amount;
            if (push & PSP_CTRL_DOWN) option = (option + 1) % amount;
            if (option == THEME_OPACITY) {
                if (push & PSP_CTRL_LEFT) draft_panel_opacity = SDL_max(0, draft_panel_opacity - 5);
                if (push & PSP_CTRL_RIGHT) draft_panel_opacity = SDL_min(100, draft_panel_opacity + 5);
            } else if (option == THEME_OUTLINES) {
                if (push & PSP_CTRL_LEFT) draft_panel_outlines = 0;
                if (push & PSP_CTRL_RIGHT) draft_panel_outlines = 1;
            }
            if (push & PSP_CTRL_CROSS) {
                if (slide) finish_slide(SDL_GetTicks());
                if (option < THEME_COUNT) theme = option;
                panel_opacity = draft_panel_opacity;
                panel_outlines = draft_panel_outlines;
                save_preferences();
                option_menu = 0;
            }
        } else if (settings && option_menu == OPTIONS_BACKGROUND) {
            int amount = background_count();
            if (push & PSP_CTRL_UP) option = (option + amount - 1) % amount;
            if (push & PSP_CTRL_DOWN) option = (option + 1) % amount;
            if (push & PSP_CTRL_CROSS) choose_background(option);
        } else if (settings && option_menu) {
            int amount = option_menu == OPTIONS_LANGUAGE ? LANGUAGE_COUNT : 4;
            if (push & PSP_CTRL_UP) option = (option + amount - 1) % amount;
            if (push & PSP_CTRL_DOWN) option = (option + 1) % amount;
            if (push & PSP_CTRL_CROSS) {
                if (slide) finish_slide(SDL_GetTicks());
                if (option_menu == OPTIONS_LANGUAGE) {
                    if (get_language() != option) {
                        set_language(option);
                        SDL_LockMutex(net.lock);
                        snprintf(net.status, sizeof(net.status), "%s", net.config.key[0] && net.config.id[0] ?
                            "" : tr(TEXT_SETUP));
                        SDL_UnlockMutex(net.lock);
                        SDL_AtomicSet(&net.refresh, 1);
                    }
                }
                else transition = option;
                save_preferences();
                option_menu = 0;
            }
        } else if (settings) {
            int sections = SDL_arraysize(settings_sections);
            if (push & PSP_CTRL_LEFT) settings_section = (settings_section + sections - 1) % sections;
            if (push & PSP_CTRL_RIGHT) settings_section = (settings_section + 1) % sections;
            int *row = &settings_section_rows[settings_section];
            int length = settings_sections[settings_section].count;
            if (push & PSP_CTRL_UP) *row = (*row + length - 1) % length;
            if (push & PSP_CTRL_DOWN) *row = (*row + 1) % length;
            if (push & PSP_CTRL_CROSS) {
                settings_status[0] = 0;
                switch (selected_setting()) {
                    case THEME:
                        option_menu = OPTIONS_THEME;
                        option = theme;
                        draft_panel_opacity = panel_opacity;
                        draft_panel_outlines = panel_outlines;
                        break;
                    case BACKGROUND_SETTINGS: option_menu = OPTIONS_BACKGROUND; option = scan_backgrounds(); break;
                    case TRANSITION: option_menu = OPTIONS_TRANSITION; option = transition; break;
                    case API_SETTINGS:
                        option_menu = OPTIONS_API;
                        option = 0;
                        break;
                    case WIFI:
                        if (!extreme_saver) start_network(1);
                        break;
                    case BRIGHTNESS:
                        option_menu = OPTIONS_BRIGHTNESS;
                        draft_brightness = brightness;
                        break;
                    case CHARGING:
                        option_menu = OPTIONS_CHARGE;
                        option = 0;
                        draft_enabled = charge_enabled;
                        draft_high = charge_high;
                        draft_low = charge_low;
                        break;
                    case BRIDGE_SETTINGS:
                        option_menu = OPTIONS_BRIDGE;
                        option = 0;
                        break;
                    case LANGUAGE:
                        option_menu = OPTIONS_LANGUAGE;
                        option = get_language();
                        break;
                    case LOG_SETTINGS:
                        option_menu = OPTIONS_LOG;
                        option = LOG_TOGGLE;
                        break;
                    case UPDATE_SETTINGS:
                        option_menu = OPTIONS_UPDATE;
                        option = 0;
                        break;
                    case EXTREME_SAVER:
                        option_menu = OPTIONS_SAVER;
                        option = 0;
                        break;
                }
            }
        } else {
            if ((push & PSP_CTRL_CROSS) && !extreme_saver && !network_online(&net)) {
                if (!net.config.key[0] || !net.config.id[0]) {
                    settings = 1;
                    settings_section = SECTION_CONNECTIONS;
                    settings_section_rows[SECTION_CONNECTIONS] = CONNECTION_API;
                    option_menu = OPTIONS_API;
                    option = API_KEY;
                } else if (SDL_AtomicGet(&net.wifi_selected)) start_network(0);
                else start_saved_network();
            }
            if (!tab_slide && (push & PSP_CTRL_RTRIGGER) && !profile_tab) {
                if (slide) finish_slide(SDL_GetTicks());
                profile_tab = 1;
                tab_slide = frame_start;
                SDL_AtomicSet(&net.profile_visible, 1);
                if (!worker && !extreme_saver) start_saved_network();
            } else if (!tab_slide && (push & PSP_CTRL_LTRIGGER) && profile_tab) {
                profile_tab = 0;
                tab_slide = frame_start;
                SDL_AtomicSet(&net.profile_visible, 0);
                hold = SDL_GetTicks();
            } else if (!profile_tab && !tab_slide) {
                if (push & PSP_CTRL_LEFT) begin_slide(-1);
                if (push & PSP_CTRL_RIGHT) begin_slide(1);
            }
        }
        Uint32 input_done = SDL_GetTicks();
        sync_data();
        Uint32 now = SDL_GetTicks();
        if (custom_save_at && SDL_TICKS_PASSED(now, custom_save_at)) {
            save_preferences();
            custom_save_at = 0;
        }
        finish_pairing(now);
        finish_background_receive();
        if (tab_slide && now - tab_slide >= TAB_SLIDE_MS) tab_slide = 0;
#ifdef STEAM_PANEL_DEV
        screenshot_poll(0);
#endif
        if (power_available && SDL_TICKS_PASSED(now, next_power)) {
            int level = effective_brightness();
            power_status = update_panel_power(level);
            if (!extreme_saver && (power_status & POWER_SYSTEM_RESET)) {
                reset_brightness();
                power_status &= ~POWER_DIMMED;
                update_panel_power(0);
            }
            next_power = now + 250;
        }
        log_charge_state(now);
        if (slide) {
            if (progress(now, ROWS - 1) >= 1) finish_slide(now);
        } else if (!profile_tab && !settings && !picking_friends && !tab_slide && pages() > 1 &&
            now - hold >= (Uint32)page_seconds * 1000) begin_slide(1);
        debug_frame(now);
        Uint32 draw_started = SDL_GetTicks();
        render(draw_started);
#ifdef STEAM_PANEL_DEV
        if (capture) screenshot_capture(folder);
#endif
        Uint32 draw_done = SDL_GetTicks();
        if (check_wifi_dialog()) {
            sceCtrlPeekBufferPositive(&pad, 1);
            prev = pad.Buttons;
        }
        log_frame(frame_start, input_done, now, draw_started, draw_done, SDL_GetTicks());
#ifdef STEAM_PANEL_OSK_TEST
        static int opened;
        if (!opened && SDL_GetTicks() >= 1200) {
            opened = 1;
            settings = 1;
            configure_account(1);
        }
#endif
        // Present usually waits for one vblank. Pace against the counter to
        // wait only for the remaining refresh when the frame finished early.
        for (int wait = 0; wait < 2 && sceDisplayGetVcount() - vblank < 2; ++wait)
            if (sceDisplayWaitVblankStartCB() < 0) break;
    }
    SDL_AtomicSet(&net.stop, 1);
#ifdef STEAM_PANEL_DEV
    screenshot_poll(1);
#endif
    if (background_transfer.thread) SDL_WaitThread(background_transfer.thread, NULL);
    SDL_free(custom_backgrounds);
    background_player_close();
    notice_audio_close();
    panel_power_release();
    diagnostic_log_event("exit from main loop");
    diagnostic_log_stop();
    sceKernelExitGame();
    return 0;
}






