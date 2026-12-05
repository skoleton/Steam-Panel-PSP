#ifndef STEAM_PANEL_DATA_H
#define STEAM_PANEL_DATA_H
#include <curl/curl.h>

#define MAX_FRIENDS 512
#define AVATAR_BYTES (32 * 1024)
enum { ACHIEVEMENT_MAX = 20, ACHIEVEMENT_GAMES = 12 };

typedef struct {
    char title[101], game[101];
} Achievement;

typedef struct {
    Achievement text;
    char id[120], icon[200];
    unsigned app, unlocked;
} SteamAchievement;

typedef struct {
    char name[101];
    unsigned app;
} AchievementGame;

typedef struct {
    char id[18], game_id[24], name[96], game[112], avatar[200];
    int playing, state;
} Friend;

typedef struct {
    char key[33], id[18];
    int wifi_profile;
} Config;

typedef struct {
    unsigned char *data;
    size_t size, limit, capacity;
} Body;

enum SteamPhase { STEAM_DNS, STEAM_HTTPS };
enum SteamFailure { STEAM_API_ERROR = -1, STEAM_LINK_ERROR = -2 };
enum { STEAM_PRESENCE_MIN_SECONDS = 5, STEAM_PRESENCE_MAX_SECONDS = 600,
    STEAM_METADATA_REFRESH_SECONDS = 60 };
typedef void (*SteamProgress)(void *data, enum SteamPhase phase);

int load_config(const char *folder, Config *config);
int save_config(const char *folder, const Config *config);
int config_value_valid(const char *value, int api_key);
int steam_load(CURL *curl, const Config *config, Friend *friends, char *error, size_t error_size);
int steam_avatar(CURL *curl, const char *url, Body *body);
int steam_achievement_games(CURL *curl, const Config *config, AchievementGame *games);
int steam_achievement_game(CURL *curl, const Config *config, const AchievementGame *game,
    SteamAchievement *entries, int *count, const SteamAchievement *cached, int cached_count);
void steam_reset_network(void);
int steam_transfer_active(void);
void steam_set_saver_transport(int enabled);
int steam_image_ready(const char *url);
int steam_update_https(const char *url, const char *cert, curl_write_callback writer, void *target);
int steam_community_https(const char *url, const char *cert, curl_write_callback writer, void *target);
void steam_rate_file(const char *path);
void steam_curl_options(CURL *curl, const char *cert, void *data, curl_xferinfo_callback cancel,
    SteamProgress progress);

#endif
