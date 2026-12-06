#ifndef STEAM_PANEL_BACKGROUND_PLAYER_H
#define STEAM_PANEL_BACKGROUND_PLAYER_H

#include <SDL.h>

void background_player_select(const char *path);
int background_player_draw(Uint32 now);
void background_player_close(void);

#endif
