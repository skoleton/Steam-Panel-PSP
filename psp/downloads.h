#ifndef STEAM_PANEL_DOWNLOADS_H
#define STEAM_PANEL_DOWNLOADS_H
#include "network.h"

enum { PAIR_WAITING = 1, PAIR_SUCCESS = 2, PAIR_NONE = -1, PAIR_MULTIPLE = -2 };
enum { DOWNLOAD_STANDBY = -2 };

typedef struct {
    int state, progress, estimated, kbps, remaining;
    char name[256];
} DownloadStatus;

enum { ACHIEVEMENT_ICON_SIZE = 24, ACHIEVEMENT_ICON_BYTES = ACHIEVEMENT_ICON_SIZE * ACHIEVEMENT_ICON_SIZE * 2 };

typedef struct {
    int state;
    unsigned image_id;
    Uint32 retry_after;
} AchievementIcon;

typedef struct {
    Network *net;
    SDL_mutex *lock;
    char code[33], paired_code[33];
    int bridge_enabled, enabled, revision, pairing;
    DownloadStatus status;
    Achievement achievements[ACHIEVEMENT_MAX];
    AchievementIcon icons[ACHIEVEMENT_MAX];
    int achievement_count, icon_generation;
    unsigned next_image_id;
} Downloads;

struct sockaddr_in;
int bridge_online(Network *net);
int bridge_parse_address(const char *code, struct sockaddr_in *address);

void bridge_icon_key(const Achievement *entry, char key[220]);
int download_run(void *data);
int download_code_valid(const char *code);

#endif
