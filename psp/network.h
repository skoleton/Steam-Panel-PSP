#ifndef STEAM_PANEL_NETWORK_H
#define STEAM_PANEL_NETWORK_H
#include "steam.h"
#include <SDL.h>

#include "update.h"
#include "profile.h"
#define CACHE_SIZE 48
#define ROWS 4
enum { GAME_NOTICE_MAX = MAX_FRIENDS, STANDARD_NOTICE_MAX = 12, AVATAR_TEXTURE_SIZE = 32 };
enum { STEAM_SAVER_REFRESH_SECONDS = 120 };
typedef struct {
    char name[96], game[112], avatar[200];
} GameNotice;
typedef struct {
    char url[200];
    unsigned touch;
    Uint32 retry_after;
    int attempted, ready;
} AvatarCache;

typedef struct {
    Friend roster[MAX_FRIENDS];
    SteamAchievement achievements[ACHIEVEMENT_MAX];
    int achievement_count;
    unsigned achievement_revision;
    GameNotice notices[GAME_NOTICE_MAX];
    char notice_avatar[200];
    int roster_ready, notice_head, notice_count;
    AvatarCache avatars[CACHE_SIZE];
    char wanted[ROWS][200];
    Config config;
    char cert[420], status[160];
    int count, revision, config_revision;
    unsigned clock;
    SDL_mutex *lock;
    SDL_atomic_t stop, refresh, wifi_ready, wifi_selected, wifi_profile, busy;
    SDL_atomic_t refresh_interval, achievements_enabled;
    SDL_atomic_t saver, saver_receiving;
    PanelUpdate update;
    SteamProfile profile;
    SDL_atomic_t profile_visible, profile_refresh_minutes;
    unsigned profile_revision, profile_texture_revision;
} Network;

int network_run(void *data);
int network_online(Network *net);
#endif
