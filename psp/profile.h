#ifndef STEAM_PANEL_PROFILE_H
#define STEAM_PANEL_PROFILE_H
#include "steam.h"
#include <stdint.h>
enum { PROFILE_CARDS = 16, PROFILE_CARD_W = 64, PROFILE_CARD_H = 56, PROFILE_GAMES = 3,
    PROFILE_AVATAR_SIZE = 64, PROFILE_BADGE_SIZE = 32 };
typedef struct {
    char name[96];
    unsigned minutes;
} ProfileGame;
typedef struct {
    char title[112], url[420];
    int ready;
    int art_x, art_y, art_w, art_h;
} ProfileCard;
typedef struct {
    int art_x, art_y, art_w, art_h;
    uint16_t pixels[PROFILE_CARD_W * PROFILE_CARD_H];
} ProfileArtwork;
typedef struct {
    Friend player;
    int level, games, badges, cards, loaded, inventory;
    int screenshots, badge_ready, avatar_ready;
    char avatar_medium[200];
    uint16_t avatar_pixels[PROFILE_AVATAR_SIZE * PROFILE_AVATAR_SIZE];
    char location[144], badge_name[96], badge_xp[32], badge_url[420];
    uint16_t badge_pixels[PROFILE_BADGE_SIZE * PROFILE_BADGE_SIZE];
    ProfileGame top[PROFILE_GAMES];
    ProfileCard card[PROFILE_CARDS];
} SteamProfile;
int steam_profile_stage(CURL *curl, const Config *config, SteamProfile *out, int stage);
int steam_profile_page(const Config *config, const char *cert, SteamProfile *out);
int steam_profile_inventory(const Config *config, const char *cert, SteamProfile *out);
int steam_profile_badge(const char *cert, const char *url, uint16_t *pixels);
int steam_profile_card(const char *cert, const char *folder, const char *url, ProfileArtwork *art);
#endif
