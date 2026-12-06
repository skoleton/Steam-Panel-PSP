#include "memory_profile.h"
#include "image_store.h"
#include "locale.h"
#include "network.h"
#include <SDL_image.h>
#include "status_notice.h"
#include "diagnostic_log.h"
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <psppower.h>
#include <pspnet_apctl.h>
#include <psputility_netmodules.h>
#include <pspwlan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void report(Network *net, const char *status)
{
    SDL_LockMutex(net->lock);
    snprintf(net->status, sizeof(net->status), "%s", status);
    SDL_UnlockMutex(net->lock);
}

int network_online(Network *net)
{
    int state;
    return !SDL_AtomicGet(&net->stop) && SDL_AtomicGet(&net->wifi_ready) == 1 &&
        SDL_AtomicGet(&net->wifi_selected) && sceWlanGetSwitchState() &&
        sceNetApctlGetState(&state) == 0 && state == PSP_NET_APCTL_STATE_GOT_IP;
}

static int stopped(void *data, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    Network *net = data;
    return !network_online(net);
}

static void request_progress(void *data, enum SteamPhase phase)
{
    Network *net = data;
    if (SDL_AtomicGet(&net->saver)) return;
    SDL_LockMutex(net->lock);
    if (!net->count)
        snprintf(net->status, sizeof(net->status), "%s", phase == STEAM_DNS
            ? tr(TEXT_NET_DNS) : tr(TEXT_NET_WAIT));
    SDL_UnlockMutex(net->lock);
}

static int find_avatar(Network *net, const char *url)
{
    for (int i = 0; i < CACHE_SIZE; ++i)
        if (net->avatars[i].attempted && !strcmp(net->avatars[i].url, url)) return i;
    return -1;
}

static int oldest_avatar(Network *net)
{
    int oldest = 0;
    for (int i = 0; i < CACHE_SIZE; ++i) {
        if (!net->avatars[i].attempted) return i;
        if (net->avatars[i].ready < net->avatars[oldest].ready ||
            (net->avatars[i].ready == net->avatars[oldest].ready &&
             net->avatars[i].touch < net->avatars[oldest].touch)) oldest = i;
    }
    return oldest;
}

static int decode_avatar(const Body *body, Uint16 *pixels, int size)
{
    MEMORY_SCOPE(MEM_IMAGE);
    if (!body->size) return 0;
    SDL_RWops *input = SDL_RWFromConstMem(body->data, (int)body->size);
    SDL_Surface *image = input ? IMG_Load_RW(input, 1) : NULL;
    if (!image) return 0;
    int ok = 0;
    if (image->w == size && image->h == size) {
        SDL_Surface *target = SDL_CreateRGBSurfaceWithFormatFrom(pixels, size, size, 16,
            size * sizeof(*pixels), SDL_PIXELFORMAT_ABGR4444);
        SDL_SetSurfaceBlendMode(image, SDL_BLENDMODE_NONE);
        ok = target && SDL_BlitSurface(image, NULL, target, NULL) == 0;
        if (target) SDL_FreeSurface(target);
    } else {
        SDL_Surface *scaled = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ABGR8888);
        SDL_SetSurfaceBlendMode(image, SDL_BLENDMODE_NONE);
        ok = scaled && SDL_BlitScaled(image, NULL, scaled, NULL) == 0 &&
            SDL_ConvertPixels(size, size, SDL_PIXELFORMAT_ABGR8888, scaled->pixels, scaled->pitch,
                SDL_PIXELFORMAT_ABGR4444, pixels, size * sizeof(*pixels)) == 0;
        if (scaled) SDL_FreeSurface(scaled);
    }
    SDL_FreeSurface(image);
    return ok;
}

static int migrate_avatar(const char *folder, const char *url, Uint16 *pixels)
{
    Uint32 old[AVATAR_TEXTURE_SIZE * AVATAR_TEXTURE_SIZE];
    if (!image_store_read(folder, IMAGE_FRIEND, url, old, sizeof(old))) return 0;
    int size = AVATAR_TEXTURE_SIZE;
    return SDL_ConvertPixels(size, size, SDL_PIXELFORMAT_ABGR8888, old, size * sizeof(*old),
        SDL_PIXELFORMAT_ABGR4444, pixels, size * sizeof(*pixels)) == 0 &&
        image_store_write(folder, IMAGE_FRIEND, url, pixels, (size_t)size * size * sizeof(*pixels));
}

static void fetch_one_avatar(Network *net, CURL *curl)
{
    static Uint32 next_fetch;
    Uint32 now = SDL_GetTicks();
    if (next_fetch && !SDL_TICKS_PASSED(now, next_fetch)) return;
    char url[200] = "";
    SDL_LockMutex(net->lock);
    int icons = SDL_AtomicGet(&net->achievements_enabled) ? net->achievement_count : 0;
    int saver = SDL_AtomicGet(&net->saver);
    int pending = saver ? net->notice_count : 0;
    int rows = ROWS;
    for (int i = -2; i < pending + rows + icons; ++i) {
        const char *wanted = i == -2 ? (SDL_AtomicGet(&net->profile_visible) ? net->profile.player.avatar : "") :
            i < 0 ? net->notice_avatar :
            i < pending ? net->notices[(net->notice_head + i) % GAME_NOTICE_MAX].avatar :
            i < pending + rows ? net->wanted[i - pending] :
            net->achievements[i - pending - rows].icon;
        if (!wanted[0]) continue;
        int index = find_avatar(net, wanted);
        if (index >= 0) {
            net->avatars[index].touch = ++net->clock;
            if (!SDL_TICKS_PASSED(now,
                net->avatars[index].retry_after)) continue;
        }
        if (!url[0] && steam_image_ready(wanted)) snprintf(url, sizeof(url), "%s", wanted);
    }
    SDL_UnlockMutex(net->lock);
    if (!url[0]) return;

    Uint16 pixels[AVATAR_TEXTURE_SIZE * AVATAR_TEXTURE_SIZE];
    int ready = image_store_read(net->update.folder, IMAGE_FRIEND, url, pixels, sizeof(pixels));
    if (!ready) ready = migrate_avatar(net->update.folder, url, pixels);
    if (!ready) {
        Body body = {0};
        steam_avatar(curl, url, &body);
        Uint32 started = SDL_GetTicks();
        ready = decode_avatar(&body, pixels, AVATAR_TEXTURE_SIZE);
        if (ready) ready = image_store_write(net->update.folder, IMAGE_FRIEND, url, pixels, sizeof(pixels));
        Uint32 elapsed = SDL_GetTicks() - started;
        if (body.size && (!ready || elapsed >= 12))
            diagnostic_log_event("image cache ok=%d bytes=%u ms=%u", ready,
                (unsigned)body.size, (unsigned)elapsed);
        free(body.data);
    }
    next_fetch = SDL_GetTicks() + 500;
    SDL_LockMutex(net->lock);
    int index = find_avatar(net, url);
    if (index < 0) index = oldest_avatar(net);
    AvatarCache *slot = &net->avatars[index];
    slot->attempted = 1;
    slot->touch = ++net->clock;
    slot->retry_after = SDL_GetTicks() + (ready ? 300000 : steam_image_ready(url) ? 60000 : 30000);
    slot->ready = ready;
    snprintf(slot->url, sizeof(slot->url), "%s", url);
    SDL_UnlockMutex(net->lock);
}

static void keep_cached_game(SteamAchievement *list, int *count,
    const SteamAchievement *cached, int cached_count, unsigned app)
{
    for (int i = 0; i < cached_count; ++i) {
        if (cached[i].app != app) continue;
        int position = 0;
        while (position < *count && list[position].unlocked >= cached[i].unlocked) ++position;
        if (position == ACHIEVEMENT_MAX) break;
        if (*count < ACHIEVEMENT_MAX) ++*count;
        memmove(list + position + 1, list + position, (*count - position - 1) * sizeof(*list));
        list[position] = cached[i];
    }
}

static int refresh_achievements(Network *net, CURL *curl, Uint32 now)
{
    static AchievementGame games[ACHIEVEMENT_GAMES];
    static SteamAchievement list[ACHIEVEMENT_MAX], cached[ACHIEVEMENT_MAX];
    static SteamAchievement snapshot[ACHIEVEMENT_MAX];
    static Config account;
    static int revision = -1, language = -1, game_count, next_game, count, cached_count, completed;
    static Uint32 refresh;
    static int previous_enabled, previous_saver;
    int enabled = SDL_AtomicGet(&net->achievements_enabled);
    int saver = SDL_AtomicGet(&net->saver);
    if (saver != previous_saver) {
        previous_saver = saver;
        // Keep a pending scan and the displayed cache when switching modes.
        refresh = now;
    }
    if (enabled != previous_enabled) {
        previous_enabled = enabled;
        game_count = next_game = 0;
        refresh = now;
    }
    if (!enabled) return 0;
    SDL_LockMutex(net->lock);
    int current_revision = net->config_revision;
    int current_language = get_language();
    if (revision != current_revision || language != current_language) {
        revision = current_revision;
        language = current_language;
        game_count = next_game = 0;
        refresh = now;
    }
    if (next_game >= game_count && SDL_TICKS_PASSED(now, refresh)) {
        account = net->config;
        cached_count = net->achievement_count;
        memcpy(cached, net->achievements, cached_count * sizeof(*cached));
    }
    SDL_UnlockMutex(net->lock);

    if (next_game >= game_count) {
        if (!SDL_TICKS_PASSED(now, refresh) || !account.key[0] || !account.id[0]) return 0;
        refresh = now + (saver ? STEAM_SAVER_REFRESH_SECONDS : STEAM_METADATA_REFRESH_SECONDS) * 1000u;
        if (saver) SDL_AtomicSet(&net->saver_receiving, 1);
        game_count = steam_achievement_games(curl, &account, games);
        diagnostic_log_event("achievement scan games=%d ms=%u", game_count, (unsigned)(SDL_GetTicks() - now));
        next_game = count = completed = 0;
        if (game_count != 0) return game_count > 0;
    } else {
        const AchievementGame *game = &games[next_game];
        if (saver) SDL_AtomicSet(&net->saver_receiving, 1);
        if (steam_achievement_game(curl, &account, game, list, &count, cached, cached_count))
            ++completed;
        else {
            if (saver && stopped(net, 0, 0, 0, 0)) return 0;
            keep_cached_game(list, &count, cached, cached_count, game->app);
        }
        ++next_game;
        if (next_game == game_count)
            diagnostic_log_event("achievement scan finished valid_games=%d entries=%d", completed, count);
        if (!completed) return next_game < game_count;
    }
    int more = next_game < game_count;
    if (more && !saver) return 1;
    SteamAchievement *entries = list;
    int visible = count;
    if (more) {
        memcpy(snapshot, list, count * sizeof(*snapshot));
        for (int i = next_game; i < game_count; ++i)
            keep_cached_game(snapshot, &visible, cached, cached_count, games[i].app);
        entries = snapshot;
    }
    SDL_LockMutex(net->lock);
    if (revision == net->config_revision && language == get_language() &&
        SDL_AtomicGet(&net->wifi_selected) &&
        (net->achievement_count != visible || memcmp(net->achievements, entries, visible * sizeof(*entries)))) {
        memcpy(net->achievements, entries, visible * sizeof(*entries));
        net->achievement_count = visible;
        ++net->achievement_revision;
    }
    SDL_UnlockMutex(net->lock);
    return more;
}

static int started_game(const Friend *old, const Friend *current)
{
    if (!old || !old->playing) return 1;
    if (old->game_id[0] && current->game_id[0]) return strcmp(old->game_id, current->game_id) != 0;
    return old->game[0] && current->game[0] && strcmp(old->game, current->game) != 0;
}

static void queue_game_notices(Network *net, const Friend *list, int count)
{
    if (!net->roster_ready) return;
    int limit = SDL_AtomicGet(&net->saver) ? GAME_NOTICE_MAX : STANDARD_NOTICE_MAX;
    for (int i = 0; i < count && net->notice_count < limit; ++i) {
        const Friend *current = &list[i];
        if (!current->playing) continue;
        const Friend *old = NULL;
        for (int j = 0; j < net->count; ++j) {
            if (!strcmp(net->roster[j].id, current->id)) { old = &net->roster[j]; break; }
        }
        if (!started_game(old, current)) continue;
        int index = (net->notice_head + net->notice_count) % GAME_NOTICE_MAX;
        snprintf(net->notices[index].name, sizeof(net->notices[index].name), "%s", current->name);
        snprintf(net->notices[index].game, sizeof(net->notices[index].game), "%s", current->game);
        snprintf(net->notices[index].avatar, sizeof(net->notices[index].avatar), "%s", current->avatar);
        net->notice_count++;
    }
}

static int update_profile(Network *net, CURL *curl)
{
    static SteamProfile pending;
    static int revision = -1, stage, refreshing;
    static Uint32 refresh_started;
    enum { PROFILE_PAGE = 5, PROFILE_BADGE, PROFILE_INVENTORY, PROFILE_FIRST_CARD };
    if (!SDL_AtomicGet(&net->profile_visible) || SDL_AtomicGet(&net->saver) || !network_online(net)) return 0;
    SDL_LockMutex(net->lock);
    int current = net->config_revision;
    Config account = net->config;
    int loaded = net->profile.loaded;
    SDL_UnlockMutex(net->lock);
    if (!account.id[0] || !account.key[0]) return 0;
    Uint32 now = SDL_GetTicks();
    int minutes = SDL_clamp(SDL_AtomicGet(&net->profile_refresh_minutes), 3, 60);
    if (revision != current || stage >= PROFILE_FIRST_CARD + pending.cards) {
        if (revision == current && !SDL_TICKS_PASSED(now, refresh_started + (Uint32)minutes * 60000u)) return 0;
        refreshing = revision == current && loaded;
        revision = current;
        stage = 0;
        refresh_started = now;
        memset(&pending, 0, sizeof(pending));
        pending.level = pending.games = pending.badges = pending.screenshots = -1;
        diagnostic_log_event("profile refresh start cached=%d interval=%ds", refreshing, minutes * 60);
    }
    char profile_cert[420];
    snprintf(profile_cert, sizeof(profile_cert), "%s/profile-ca.pem", net->update.folder);
    if (stage == 1) {
        SDL_LockMutex(net->lock);
        if (refreshing && net->profile.avatar_ready && !strcmp(pending.avatar_medium, net->profile.avatar_medium)) {
            memcpy(pending.avatar_pixels, net->profile.avatar_pixels, sizeof(pending.avatar_pixels));
            pending.avatar_ready = 1;
        }
        SDL_UnlockMutex(net->lock);
        Body body = {0};
        if (!pending.avatar_ready && pending.avatar_medium[0] && steam_avatar(curl, pending.avatar_medium, &body))
            pending.avatar_ready = decode_avatar(&body, pending.avatar_pixels, PROFILE_AVATAR_SIZE);
        free(body.data);
    } else if (stage < PROFILE_PAGE) {
        int ok = steam_profile_stage(curl, &account, &pending, stage ? stage - 1 : 0);
        if (stage == 0) {
            if (!ok || !pending.player.name[0]) {
                stage = PROFILE_FIRST_CARD;
                diagnostic_log_event("profile refresh summary unavailable");
                return 1;
            }
            pending.loaded = 1;
        }
    } else if (stage == PROFILE_PAGE) {
        if (!steam_profile_page(&account, profile_cert, &pending) && refreshing) {
            SDL_LockMutex(net->lock);
            SteamProfile *cached = &net->profile;
            pending.screenshots = cached->screenshots;
            SDL_strlcpy(pending.location, cached->location, sizeof(pending.location));
            SDL_strlcpy(pending.badge_name, cached->badge_name, sizeof(pending.badge_name));
            SDL_strlcpy(pending.badge_xp, cached->badge_xp, sizeof(pending.badge_xp));
            SDL_strlcpy(pending.badge_url, cached->badge_url, sizeof(pending.badge_url));
            SDL_UnlockMutex(net->lock);
        }
    } else if (stage == PROFILE_BADGE && pending.badge_url[0]) {
        SDL_LockMutex(net->lock);
        if (refreshing && net->profile.badge_ready && !strcmp(pending.badge_url, net->profile.badge_url)) {
            memcpy(pending.badge_pixels, net->profile.badge_pixels, sizeof(pending.badge_pixels));
            pending.badge_ready = 1;
        }
        SDL_UnlockMutex(net->lock);
        if (!pending.badge_ready)
            pending.badge_ready = steam_profile_badge(profile_cert, pending.badge_url, pending.badge_pixels);
    } else if (stage == PROFILE_INVENTORY) {
        pending.inventory = steam_profile_inventory(&account, profile_cert, &pending) ? 1 : -1;
    } else if (stage >= PROFILE_FIRST_CARD) {
        static ProfileArtwork art;
        ProfileCard *card = &pending.card[stage - PROFILE_FIRST_CARD];
        int ready = steam_profile_card(profile_cert, net->update.folder, card->url, &art);
        card->ready = ready ? 1 : -1;
        if (ready) {
            card->art_x = art.art_x;
            card->art_y = art.art_y;
            card->art_w = art.art_w;
            card->art_h = art.art_h;
        }
    }
    ++stage;
    int complete = stage >= PROFILE_FIRST_CARD + pending.cards;
    SDL_LockMutex(net->lock);
    if (revision == net->config_revision && refreshing && complete) {
        SteamProfile *cached = &net->profile;
        if (pending.level < 0) pending.level = cached->level;
        if (pending.badges < 0) pending.badges = cached->badges;
        if (pending.games < 0) {
            pending.games = cached->games;
            memcpy(pending.top, cached->top, sizeof(pending.top));
        }
        if (pending.inventory < 0 && cached->inventory > 0) {
            pending.inventory = cached->inventory;
            pending.cards = cached->cards;
            memcpy(pending.card, cached->card, sizeof(pending.card));
        }
        int changed = cached->cards != pending.cards || cached->avatar_ready != pending.avatar_ready ||
            cached->badge_ready != pending.badge_ready || strcmp(cached->avatar_medium, pending.avatar_medium) ||
            strcmp(cached->badge_url, pending.badge_url);
        for (int i = 0; i < pending.cards && !changed; ++i)
            changed = strcmp(cached->card[i].url, pending.card[i].url) || cached->card[i].ready != pending.card[i].ready;
        *cached = pending;
        stage = PROFILE_FIRST_CARD + pending.cards;
        ++net->profile_revision;
        if (changed) ++net->profile_texture_revision;
    } else if (revision == net->config_revision && !refreshing) {
        // Publish card metadata only after its artwork is available on the Memory Stick.
        memcpy(&net->profile, &pending, offsetof(SteamProfile, card));
        if (stage == PROFILE_FIRST_CARD) {
            for (int i = 0; i < pending.cards; ++i)
                net->profile.card[i] = pending.card[i];
        } else if (stage > PROFILE_FIRST_CARD) {
            int index = stage - PROFILE_FIRST_CARD - 1;
            net->profile.card[index] = pending.card[index];
        }
        ++net->profile_revision;
    }
    SDL_UnlockMutex(net->lock);
    if (complete) diagnostic_log_event("profile refresh complete cards=%d", pending.cards);
    return 1;
}

int network_run(void *data)
{
    Network *net = data;
    int common = 0, inet = 0, base = 0, socket = 0, ap = 0, resolver = 0, curl_ready = 0;
    CURL *curl = NULL, *images = NULL;
    Friend *scratch = NULL;
    if (!(common = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON) >= 0) ||
        !(inet = sceUtilityLoadNetModule(PSP_NET_MODULE_INET) >= 0) ||
        !(base = sceNetInit(256 * 1024, 0x30, 4096, 0x30, 4096) >= 0) ||
        !(socket = sceNetInetInit() >= 0) ||
        !(ap = sceNetApctlInit(0x8000, 0x30) >= 0)) {
        report(net, tr(TEXT_NET_START_FAIL));
        status_notice_post(STATUS_ERROR, tr(TEXT_NET_START_FAIL));
        goto exit;
    }
    resolver = sceNetResolverInit() >= 0;
    if (!(curl_ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK) ||
        !(scratch = malloc(sizeof(net->roster)))) {
        report(net, tr(TEXT_NET_HTTPS_FAIL));
        status_notice_post(STATUS_ERROR, tr(TEXT_NET_HTTPS_FAIL));
        goto exit;
    }
    SDL_AtomicSet(&net->wifi_ready, 1);
    diagnostic_log_event("wifi services ready");
    Uint32 next_refresh = SDL_GetTicks();
    Uint32 last_refresh = next_refresh;
    Uint32 next_wifi = next_refresh, wifi_started = next_refresh;
    Uint32 online_since = next_refresh;
    int update_checked = 0;
    int was_online = 0, joining = 0, failures = 0, allow_extras = 0;
    int previous_interval = 0;
    int previous_saver = 0;
    while (!SDL_AtomicGet(&net->stop)) {
        SDL_AtomicSet(&net->busy, 1);
        Uint32 now = SDL_GetTicks();
        int saver = SDL_AtomicGet(&net->saver);
        if (saver != previous_saver) {
            previous_saver = saver;
            steam_set_saver_transport(saver);
            next_refresh = now;
            previous_interval = 0;
            SDL_AtomicSet(&net->saver_receiving, 0);
        }
        if (!SDL_AtomicGet(&net->wifi_selected)) {
            was_online = joining = failures = allow_extras = 0;
            SDL_AtomicSet(&net->saver_receiving, 0);
            next_wifi = now;
            SDL_AtomicSet(&net->busy, 0);
            SDL_Delay(150);
            continue;
        }
        int state = 0;
        int wlan = sceWlanGetSwitchState();
        int online = wlan && sceNetApctlGetState(&state) == 0 && state == PSP_NET_APCTL_STATE_GOT_IP;
        if (!online) {
            SDL_AtomicSet(&net->saver_receiving, 0);
            int profile = SDL_AtomicGet(&net->wifi_profile);
            if (was_online) {
                diagnostic_log_event("wifi disconnected state=%d switch=%d", state, wlan);
                if (!wlan) sceNetApctlDisconnect();
                next_wifi = now;
            }
            was_online = allow_extras = 0;
            if (joining && (!wlan || now - wifi_started >= 20000 ||
                (state == PSP_NET_APCTL_STATE_DISCONNECTED && now - wifi_started >= 3000))) {
                sceNetApctlDisconnect();
                joining = 0;
                next_wifi = now + 5000;
            }
            if (!wlan) {
                report(net, tr(TEXT_WLAN_OFF));
                status_notice_post(STATUS_ERROR, tr(TEXT_WLAN_OFF));
            }
            else if (!profile) {
                report(net, tr(TEXT_WLAN_LOST));
                status_notice_post(STATUS_ERROR, tr(TEXT_WLAN_LOST));
                SDL_AtomicSet(&net->wifi_selected, 0);
            } else if (!joining && SDL_TICKS_PASSED(now, next_wifi)) {
                diagnostic_log_event("wifi retry state=%d", state);
                report(net, tr(TEXT_WLAN_RETRY));
                status_notice_post(STATUS_RECOVERY, tr(TEXT_WLAN_RETRY));
                if (state != PSP_NET_APCTL_STATE_DISCONNECTED) sceNetApctlDisconnect();
                else if (sceNetApctlConnect(profile) >= 0) {
                    joining = 1;
                    wifi_started = now;
                }
                next_wifi = now + 5000;
            }
            SDL_AtomicSet(&net->busy, 0);
            SDL_Delay(150);
            continue;
        }
        if (!was_online) {
            diagnostic_log_event("wifi acquired IP");
            online_since = now;
            steam_reset_network();
            if (images) curl_easy_cleanup(images);
            images = NULL;
            if (curl) curl_easy_cleanup(curl);
            curl = curl_easy_init();
            if (!curl) {
                report(net, tr(TEXT_NET_HTTPS_FAIL));
                status_notice_post(STATUS_ERROR, tr(TEXT_NET_HTTPS_FAIL));
                goto exit;
            }
            steam_curl_options(curl, net->cert, net, stopped, request_progress);
            images = curl_easy_init();
            if (images) steam_curl_options(images, net->cert, net, stopped, request_progress);
            was_online = 1;
            joining = failures = allow_extras = 0;
            next_refresh = now;
            previous_interval = 0;
        }
        int automatic_update = !update_checked && !saver && now - online_since >= 2500 &&
            SDL_AtomicCAS(&net->update.state, UPDATE_IDLE, UPDATE_CHECKING);
        if (automatic_update || SDL_AtomicGet(&net->update.command)) {
            update_checked = 1;
            diagnostic_log_event("update network pause");
            panel_update_run(&net->update, automatic_update);
            diagnostic_log_event("update network resumed");
            SDL_AtomicSet(&net->busy, 0);
            continue;
        }
        int configured = SDL_AtomicGet(&net->refresh_interval);
        int interval = saver ? STEAM_SAVER_REFRESH_SECONDS : SDL_clamp(configured, STEAM_PRESENCE_MIN_SECONDS, STEAM_PRESENCE_MAX_SECONDS);
        Uint32 interval_ms = (Uint32)interval * 1000;
        if (previous_interval && previous_interval != interval && allow_extras)
            next_refresh = last_refresh + interval_ms;
        previous_interval = interval;
        int requested = SDL_AtomicSet(&net->refresh, 0);
        if ((!saver && requested) || SDL_TICKS_PASSED(now, next_refresh)) {
            Config config;
            Uint32 retry = interval_ms;
            SDL_LockMutex(net->lock);
            config = net->config;
            int generation = net->config_revision;
            SDL_UnlockMutex(net->lock);
            if (config.key[0] && config.id[0] && network_online(net)) {
                if (saver) {
                    if (!SDL_AtomicGet(&net->saver_receiving))
                        diagnostic_log_event("saver HTTPS start cpu_mhz=%d bus_mhz=%d",
                            scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt());
                    SDL_AtomicSet(&net->saver_receiving, 1);
                }
                char error[160] = "";
                Uint32 roster_started = SDL_GetTicks();
                int count = steam_load(curl, &config, scratch, error, sizeof(error));
                diagnostic_log_event("friends refresh result=%d ms=%u", count,
                    (unsigned)(SDL_GetTicks() - roster_started));
                int still_online = network_online(net);
                SDL_LockMutex(net->lock);
                if (generation == net->config_revision && still_online && SDL_AtomicGet(&net->wifi_selected)) {
                    if (count >= 0 && (count != net->count ||
                        memcmp(net->roster, scratch, count * sizeof(*scratch)))) {
                        queue_game_notices(net, scratch, count);
                        memcpy(net->roster, scratch, count * sizeof(*scratch));
                        net->count = count;
                        net->revision++;
                    }
                    if (count >= 0) net->roster_ready = 1;
                    snprintf(net->status, sizeof(net->status), "%s", count < 0 ? error :
                        count == 0 ? tr(TEXT_NO_ONLINE) : "");
                }
                SDL_UnlockMutex(net->lock);
                allow_extras = (count >= 0 || saver) && still_online;
                if (count == STEAM_LINK_ERROR && still_online) {
                    if (failures < 3) ++failures;
                    retry = SDL_max(retry, 5000u * (1u + failures));
                } else {
                    failures = 0;
                    if (count == STEAM_API_ERROR) retry = SDL_max(retry, 60000u);
                }
            }
            last_refresh = SDL_GetTicks();
            next_refresh = last_refresh + retry;
        }
        int more_achievements = 0;
        int profile_work = update_profile(net, curl);
        if (!profile_work && allow_extras && network_online(net))
            more_achievements = refresh_achievements(net, curl, SDL_GetTicks());
        if (saver && !more_achievements) SDL_AtomicSet(&net->saver_receiving, 0);
        if (allow_extras && images && network_online(net)) fetch_one_avatar(net, images);
        SDL_AtomicSet(&net->busy, 0);
        SDL_Delay(180);
    }

exit:
    SDL_AtomicSet(&net->saver_receiving, 0);
    SDL_AtomicSet(&net->busy, 0);
    SDL_AtomicSet(&net->wifi_ready, -1);
    free(scratch);
    if (curl) curl_easy_cleanup(curl);
    if (curl_ready) {
        steam_reset_network();
        if (images) curl_easy_cleanup(images);
        curl_global_cleanup();
    }
    if (resolver) sceNetResolverTerm();
    if (ap) { sceNetApctlDisconnect(); sceNetApctlTerm(); }
    if (socket) sceNetInetTerm();
    if (base) sceNetTerm();
    if (inet) sceUtilityUnloadNetModule(PSP_NET_MODULE_INET);
    if (common) sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
    return 0;
}

