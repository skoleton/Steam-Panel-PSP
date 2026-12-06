#ifndef STEAM_PANEL_FAVORITES_H
#define STEAM_PANEL_FAVORITES_H

#include "steam.h"
#include <stdint.h>

typedef struct {
    uint64_t ids[MAX_FRIENDS];
    int count;
} FavoriteFriends;

int favorites_contains(const FavoriteFriends *favorites, const char *id);
int favorites_toggle(FavoriteFriends *favorites, const char *id);
void favorites_read(FavoriteFriends *favorites, const char *path);
int favorites_write(const FavoriteFriends *favorites, const char *path);

#endif
