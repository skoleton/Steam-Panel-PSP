#ifndef STEAM_PANEL_KEYBOARD_H
#define STEAM_PANEL_KEYBOARD_H
#include <SDL.h>

int system_text_input(const char *caption, const char *initial, char *out,
    int capacity, int numeric, SDL_atomic_t *stop);
int system_wifi_select(SDL_atomic_t *stop);
#endif
