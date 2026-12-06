#ifndef STEAM_PANEL_BITMAP_FONT_H
#define STEAM_PANEL_BITMAP_FONT_H

#include <SDL.h>

int bitmap_fonts_open(const char *folder);
void bitmap_fonts_close(void);
SDL_Texture *bitmap_font_render(int style, const char *text, int max_width, int *width, int *height);
const char *bitmap_font_line_end(int style, const char *text, const char *end, int max_width);

#endif
