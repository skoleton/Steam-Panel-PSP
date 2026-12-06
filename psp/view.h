#ifndef STEAM_PANEL_VIEW_H
#define STEAM_PANEL_VIEW_H
#include "downloads.h"

typedef struct {
    SDL_Color bg, card, button, avatar, ink, accent, playing;
} Palette;
extern SDL_Renderer *renderer;
extern const Palette *palette;
enum { THEME_COUNT = 3 };
enum { FONT_DIAGNOSTICS = 4 };
extern const Palette palettes[THEME_COUNT];

SDL_Texture *view_track_texture(SDL_Texture *texture);
SDL_Texture *view_create_texture(Uint32 format, int access, int width, int height);
SDL_Texture *view_upload_texture(Uint32 format, int width, int height, const void *pixels, int pitch);
void view_destroy_texture(SDL_Texture *texture);
size_t view_texture_memory(unsigned *count);
size_t view_vram_texture_memory(void);

int view_init(const char *font_folder);
void view_close(void);
void view_begin_frame(Uint32 now);
void view_text_budget(int uploads);
void box(int x, int y, int w, int h, SDL_Color color, float alpha);
void draw_panel(int x, int y, int w, int h, SDL_Color color, float fill, float outline);
int label(const char *text, int font, SDL_Color color,
    int x, int y, int width, float alpha);
int view_can_prepare_text(void);
void prepare_label(const char *text, int font, int width);
void prepare_friend_label(const Friend *friend, int status);
enum FriendStyle { FRIEND_OUTLINE = 1, FRIEND_STAR = 2, FRIEND_SELECTED = 4 };
void draw_friend(Network *net, const Friend *f, int y, int dx, int dy, float alpha, float panel_alpha, unsigned style);
void label_centered(const char *text, int font, SDL_Color color, int x, int y, int width, float alpha);
void draw_profile_avatar(Network *net, const char *url, const char *name, int x, int y, int size);
void draw_friend_avatar(Network *net, const char *url, const char *name, int x, int y, float alpha);
void draw_dot(int y, int playing, float alpha);
void draw_achievement_icon(Downloads *data, int generation, int index, int x, int y);
void draw_api_achievement_icon(Network *net, const char *url, Downloads *bridge,
    int generation, int fallback, int x, int y);
#endif
