#include "locale.h"
#include "view.h"
#include "diagnostic_log.h"
#include <SDL_ttf.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INK(r,g,b) {r,g,b,255}
const Palette palettes[THEME_COUNT] = {
    { INK(13,23,35), INK(25,43,61), INK(36,57,78), INK(44,67,87), INK(229,239,248), INK(112,208,247), INK(155,225,125) },
    { INK(44,48,39), INK(62,70,54), INK(80,91,67), INK(85,95,69), INK(240,240,217), INK(210,201,140), INK(185,214,139) },
    { INK(9,9,10), INK(22,22,24), INK(37,37,41), INK(48,48,53), INK(238,238,240), INK(182,185,196), INK(153,221,153) }
};
const Palette *palette = &palettes[0];
SDL_Renderer *renderer;
static TTF_Font *fonts[5];
static TTF_Font *japanese_fonts[5];
static int tried_japanese[5];
static char japanese_file[420];
static const int sizes[] = {22, 15, 12, 12, 12};
static unsigned clock_tick;
static Uint32 frame_time, next_image_upload;
static float dot_pulse;
static int image_upload, text_upload;
static Uint32 text_upload_started;
static int text_prepared;
static struct FontSource {
    const char *path;
    unsigned char *data;
    int size;
} font_sources[3];
enum { TEXT_SCALE = 3 };

typedef struct {
    char text[160];
    SDL_Color color;
    SDL_Texture *texture;
    int w, h, font, max_width;
    Uint8 alpha;
    unsigned touch;
} TextEntry;
static TextEntry text_cache[56];

typedef struct {
    char url[200];
    SDL_Texture *texture;
    unsigned touch;
} ImageEntry;
enum { FRIEND_TEXTURES = 12 };
static ImageEntry image_cache[FRIEND_TEXTURES + ACHIEVEMENT_MAX];
static struct {
    char url[200];
    Uint32 retry;
} missing_images[FRIEND_TEXTURES + ACHIEVEMENT_MAX];
static SDL_Texture *achievement_textures[ACHIEVEMENT_MAX];
static unsigned achievement_image_ids[ACHIEVEMENT_MAX];
static Uint32 achievement_retry[ACHIEVEMENT_MAX];
enum { DISPLAY_ICON_SIZE = 28 };

void view_begin_frame(Uint32 now)
{
    frame_time = now;
    view_text_budget(1);
    dot_pulse = 0.78f + 0.22f * cosf((now % 2000) * 0.003141593f);
    image_upload = !next_image_upload || SDL_TICKS_PASSED(now, next_image_upload);
}

void view_text_budget(int uploads)
{
    text_upload = uploads;
    text_prepared = 0;
}

static void begin_image_upload(void)
{
    image_upload = 0;
    next_image_upload = frame_time + 33;
}

static void load_font_source(struct FontSource *source, const char *path, int *remaining)
{
    source->path = path;
    FILE *file = fopen(path, "rb");
    if (!file) return;
    if (fseek(file, 0, SEEK_END) == 0) {
        long size = ftell(file);
        if (size > 0 && size <= *remaining && fseek(file, 0, SEEK_SET) == 0) {
            unsigned char *data = malloc((size_t)size);
            if (data && fread(data, 1, (size_t)size, file) == (size_t)size) {
                source->data = data;
                source->size = (int)size;
                *remaining -= (int)size;
            } else free(data);
        }
    }
    fclose(file);
}

static TTF_Font *open_font(const struct FontSource *source, int size)
{
    if (source->data) {
        SDL_RWops *input = SDL_RWFromConstMem(source->data, source->size);
        if (input) return TTF_OpenFontRW(input, 1, size);
    }
    return TTF_OpenFont(source->path, size);
}

int view_init(const char *font_file, const char *regular, const char *bold, const char *japanese)
{
    if (TTF_Init() != 0) return 0;
    Uint32 started = SDL_GetTicks();
    enum { FONT_CACHE_LIMIT = 3 * 1024 * 1024 };
    int remaining = FONT_CACHE_LIMIT;
    load_font_source(&font_sources[0], font_file, &remaining);
    load_font_source(&font_sources[1], regular, &remaining);
    load_font_source(&font_sources[2], bold, &remaining);
    diagnostic_log_event("font cache bytes=%d ms=%u", FONT_CACHE_LIMIT - remaining,
        (unsigned)(SDL_GetTicks() - started));
    snprintf(japanese_file, sizeof(japanese_file), "%s", japanese);
    for (int i = 0; i < (int)SDL_arraysize(fonts); ++i) {
        int normal = i == 2 || i == FONT_DIAGNOSTICS;
        int scale = i == FONT_DIAGNOSTICS ? 1 : TEXT_SCALE;
        const struct FontSource *wanted = &font_sources[normal ? 1 : 2];
        int real_bold = 0;
        fonts[i] = open_font(wanted, sizes[i] * scale);
        if (fonts[i] && !normal) real_bold = 1;
        if (!fonts[i] && !normal) fonts[i] = open_font(&font_sources[1], sizes[i] * scale);
        if (!fonts[i]) fonts[i] = open_font(&font_sources[0], sizes[i] * scale);
        if (!fonts[i]) return 0;
        TTF_SetFontHinting(fonts[i], TTF_HINTING_LIGHT_SUBPIXEL);
        if (!normal && !real_bold) TTF_SetFontStyle(fonts[i], TTF_STYLE_BOLD);
    }
    return 1;
}

void view_close(void)
{
    for (int i = 0; i < 56; ++i) if (text_cache[i].texture) SDL_DestroyTexture(text_cache[i].texture);
    for (int i = 0; i < (int)SDL_arraysize(image_cache); ++i)
        if (image_cache[i].texture) SDL_DestroyTexture(image_cache[i].texture);
    for (int i = 0; i < ACHIEVEMENT_MAX; ++i)
        if (achievement_textures[i]) SDL_DestroyTexture(achievement_textures[i]);
    for (int i = 0; i < (int)SDL_arraysize(fonts); ++i) {
        if (fonts[i]) TTF_CloseFont(fonts[i]);
        if (japanese_fonts[i]) TTF_CloseFont(japanese_fonts[i]);
    }
    for (unsigned i = 0; i < SDL_arraysize(font_sources); ++i) free(font_sources[i].data);
    if (TTF_WasInit()) TTF_Quit();
}

void box(int x, int y, int w, int h, SDL_Color color, float alpha)
{
    if (alpha <= 0) return;
    SDL_Rect rect = { x, y, w, h };
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
    SDL_RenderFillRect(renderer, &rect);
}

static SDL_Surface *text_mask(SDL_Surface *large, SDL_Color color)
{
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, (large->w + TEXT_SCALE - 1) / TEXT_SCALE,
        (large->h + TEXT_SCALE - 1) / TEXT_SCALE, 32, SDL_PIXELFORMAT_ABGR8888);
    if (!surface) return NULL;
    Uint32 rgb = SDL_MapRGBA(surface->format, color.r, color.g, color.b, 0);
    int full_columns = large->w / TEXT_SCALE, full_rows = large->h / TEXT_SCALE;
    unsigned alpha_shift = large->format->Ashift;
    const unsigned samples = TEXT_SCALE * TEXT_SCALE;
    for (int y = 0; y < surface->h; ++y) {
        Uint32 *out = (Uint32 *)((Uint8 *)surface->pixels + y * surface->pitch);
        int x = 0;
        if (y < full_rows) {
            const Uint32 *top = (const Uint32 *)((Uint8 *)large->pixels + y * TEXT_SCALE * large->pitch);
            const Uint32 *middle = (const Uint32 *)((const Uint8 *)top + large->pitch);
            const Uint32 *bottom = (const Uint32 *)((const Uint8 *)middle + large->pitch);
            for (; x < full_columns; ++x) {
                unsigned coverage = 0;
                int column = x * TEXT_SCALE;
                for (int dx = 0; dx < TEXT_SCALE; ++dx) {
                    coverage += (top[column + dx] >> alpha_shift) & 255u;
                    coverage += (middle[column + dx] >> alpha_shift) & 255u;
                    coverage += (bottom[column + dx] >> alpha_shift) & 255u;
                }
                out[x] = rgb | ((coverage + samples / 2) / samples << surface->format->Ashift);
            }
        }
        for (; x < surface->w; ++x) {
            unsigned coverage = 0;
            for (int dy = 0; dy < TEXT_SCALE && y * TEXT_SCALE + dy < large->h; ++dy) {
                const Uint32 *row = (const Uint32 *)((Uint8 *)large->pixels +
                    (y * TEXT_SCALE + dy) * large->pitch);
                for (int dx = 0; dx < TEXT_SCALE && x * TEXT_SCALE + dx < large->w; ++dx)
                    coverage += (row[x * TEXT_SCALE + dx] & large->format->Amask) >> large->format->Ashift;
            }
            out[x] = rgb | ((coverage + samples / 2) / samples << surface->format->Ashift);
        }
    }
    return surface;
}

static TTF_Font *choose_font(const char *text, int index)
{
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        int japanese = 0, cyrillic = 0;
        if (*p >= 0xe0 && *p <= 0xef && p[1] && p[2]) {
            unsigned code = ((*p & 15u) << 12) | ((p[1] & 63u) << 6) | (p[2] & 63u);
            japanese = (code >= 0x3000 && code <= 0x9fff) || (code >= 0xf900 && code <= 0xfaff) ||
                (code >= 0xff00 && code <= 0xffef);
        } else if (*p >= 0xd0 && *p <= 0xd4 && p[1]) {
            unsigned code = ((*p & 31u) << 6) | (p[1] & 63u);
            cyrillic = !TTF_GlyphIsProvided(fonts[index], (Uint16)code);
        }
        if (!japanese && !cyrillic) continue;
        if (!tried_japanese[index]) {
            tried_japanese[index] = 1;
            int scale = index == FONT_DIAGNOSTICS ? 1 : TEXT_SCALE;
            japanese_fonts[index] = TTF_OpenFont(japanese_file, sizes[index] * scale);
            if (japanese_fonts[index])
                TTF_SetFontHinting(japanese_fonts[index], TTF_HINTING_LIGHT_SUBPIXEL);
        }
        if (japanese_fonts[index]) return japanese_fonts[index];
        break;
    }
    return fonts[index];
}

static TextEntry *find_label(const char *text, int font, int width)
{
    if (!text[0] || !fonts[font]) return NULL;
    char key[sizeof(text_cache[0].text)];
    if (strlen(text) >= sizeof(key)) {
        SDL_utf8strlcpy(key, text, sizeof(key));
        text = key;
    }
    TextEntry *entry = NULL;
    int unused = 0;
    for (int i = 0; i < 56; ++i) {
        TextEntry *candidate = &text_cache[i];
        if (candidate->texture && candidate->font == font && candidate->max_width == width &&
            !strcmp(candidate->text, text)) {
            entry = candidate;
            break;
        }
        if (candidate->touch < text_cache[unused].touch) unused = i;
    }
    if (!entry) {
        Uint32 started = SDL_GetTicks();
        if (!text_upload || (text_prepared && started - text_upload_started >= 8)) return NULL;
        if (!text_prepared) text_upload_started = started;
        ++text_prepared;
        --text_upload;
        int scale = font == FONT_DIAGNOSTICS ? 1 : TEXT_SCALE;
        TTF_Font *face = choose_font(text, font);
        entry = &text_cache[unused];
        char shown[160];
        snprintf(shown, sizeof(shown), "%s", text);
        size_t length = strlen(shown);
        int measured = 0, ellipsis = 0;
        if (TTF_SizeUTF8(face, shown, &measured, NULL) != 0) return 0;
        if (measured > scale * width) {
            TTF_SizeUTF8(face, "…", &ellipsis, NULL);
            size_t ends[160];
            size_t count = 0;
            ends[count++] = 0;
            for (size_t i = 1; i < length; ++i)
                if (((unsigned char)shown[i] & 0xC0) != 0x80 && i + sizeof("…") <= sizeof(shown))
                    ends[count++] = i;
            size_t low = 0, high = count;
            while (low + 1 < high) {
                size_t mid = (low + high) / 2;
                char saved = shown[ends[mid]];
                shown[ends[mid]] = 0;
                int fits = TTF_SizeUTF8(face, shown, &measured, NULL) == 0 &&
                    measured + ellipsis <= scale * width;
                shown[ends[mid]] = saved;
                if (fits) low = mid;
                else high = mid;
            }
            memcpy(shown + ends[low], "…", sizeof("…"));
        }
        const SDL_Color white = { 255, 255, 255, 255 };
        SDL_Surface *large = TTF_RenderUTF8_Blended(face, shown, white);
        if (!large) return 0;
        SDL_Surface *surface = large;
        if (scale != 1) {
            surface = text_mask(large, white);
            SDL_FreeSurface(large);
        }
        if (!surface) return 0;
        SDL_Texture *texture = SDL_CreateTextureFromSurface(renderer, surface);
        if (texture) {
            if (entry->texture) SDL_DestroyTexture(entry->texture);
            entry->texture = texture;
            entry->alpha = 255;
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            entry->w = surface->w;
            entry->h = surface->h;
            entry->font = font;
            entry->max_width = width;
            entry->color = white;
            snprintf(entry->text, sizeof(entry->text), "%s", text);
        }
        SDL_FreeSurface(surface);
        Uint32 elapsed = SDL_GetTicks() - started;
        if (elapsed >= 20) diagnostic_log_event("text prepare font=%d ms=%u", font, (unsigned)elapsed);
        if (!texture) return 0;
    }
    entry->touch = ++clock_tick;
    return entry;
}

int view_can_prepare_text(void) { return text_upload; }

void prepare_label(const char *text, int font, int width)
{
    find_label(text, font, width);
}

int label(const char *text, int font, SDL_Color color, int x, int y, int width, float alpha)
{
    if (alpha <= 0) return 0;
    TextEntry *entry = find_label(text, font, width);
    if (!entry) return 0;
    if (entry->color.r != color.r || entry->color.g != color.g || entry->color.b != color.b) {
        SDL_SetTextureColorMod(entry->texture, color.r, color.g, color.b);
        entry->color = color;
    }
    Uint8 opacity = (Uint8)(alpha * 255);
    if (opacity != entry->alpha) {
        SDL_SetTextureAlphaMod(entry->texture, opacity);
        entry->alpha = opacity;
    }
    SDL_Rect dest = {x, y, entry->w, entry->h};
    SDL_RenderCopy(renderer, entry->texture, NULL, &dest);
    return entry->w;
}

static void delay_image(const char *url, Uint32 delay)
{
    unsigned slot = 0;
    for (unsigned i = 0; i < SDL_arraysize(missing_images); ++i) {
        if (!strcmp(missing_images[i].url, url)) {
            slot = i;
            break;
        }
        if (!missing_images[slot].url[0]) continue;
        if (!missing_images[i].url[0] || SDL_TICKS_PASSED(missing_images[slot].retry, missing_images[i].retry))
            slot = i;
    }
    SDL_strlcpy(missing_images[slot].url, url, sizeof(missing_images[slot].url));
    missing_images[slot].retry = frame_time + delay;
}

static SDL_Texture *avatar(Network *net, const char *url, int achievement)
{
    if (!url[0]) return NULL;
    int start = achievement ? FRIEND_TEXTURES : 0;
    int end = achievement ? SDL_arraysize(image_cache) : FRIEND_TEXTURES;
    int unused = start;
    for (int i = start; i < end; ++i) {
        if (image_cache[i].texture && !strcmp(image_cache[i].url, url)) {
            image_cache[i].touch = ++clock_tick;
            return image_cache[i].texture;
        }
        if (image_cache[i].touch < image_cache[unused].touch) unused = i;
    }
    if (!image_upload) return NULL;
    for (unsigned i = 0; i < SDL_arraysize(missing_images); ++i)
        if (!SDL_TICKS_PASSED(frame_time, missing_images[i].retry) &&
            !strcmp(missing_images[i].url, url)) return NULL;
    Uint32 pixels[AVATAR_TEXTURE_SIZE * AVATAR_TEXTURE_SIZE];
    int ready = 0;
    if (SDL_TryLockMutex(net->lock) != 0) return NULL;
    for (int i = 0; i < CACHE_SIZE; ++i) {
        AvatarCache *item = &net->avatars[i];
        if (!item->ready || strcmp(item->url, url)) continue;
        memcpy(pixels, item->pixels, sizeof(pixels));
        ready = 1;
        break;
    }
    SDL_UnlockMutex(net->lock);
    if (!ready) {
        delay_image(url, 125);
        return NULL;
    }
    begin_image_upload();
    Uint32 started = SDL_GetTicks();
    SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
        SDL_TEXTUREACCESS_STATIC, AVATAR_TEXTURE_SIZE, AVATAR_TEXTURE_SIZE);
    if (texture && SDL_UpdateTexture(texture, NULL, pixels, AVATAR_TEXTURE_SIZE * sizeof(*pixels)) < 0) {
        SDL_DestroyTexture(texture);
        texture = NULL;
    }
    Uint32 elapsed = SDL_GetTicks() - started;
    if (!texture || elapsed >= 12)
        diagnostic_log_event("image %s upload ok=%d ms=%u", achievement ? "achievement" : "friend",
            texture != NULL, (unsigned)elapsed);
    if (!texture) {
        delay_image(url, 3000);
        return NULL;
    }
    ImageEntry *entry = &image_cache[unused];
    if (entry->texture) SDL_DestroyTexture(entry->texture);
    entry->texture = texture;
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    entry->touch = ++clock_tick;
    snprintf(entry->url, sizeof(entry->url), "%s", url);
    return texture;
}

static void draw_achievement_texture(SDL_Texture *texture, int x, int y)
{
    if (texture) {
        SDL_Rect dest = {x, y, DISPLAY_ICON_SIZE, DISPLAY_ICON_SIZE};
        SDL_SetTextureAlphaMod(texture, 255);
        SDL_RenderCopy(renderer, texture, NULL, &dest);
    } else {
        box(x, y, DISPLAY_ICON_SIZE, DISPLAY_ICON_SIZE, palette->avatar, 1);
        x += 2;
        y += 2;
        SDL_Color color = palette->accent;
        SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, 255);
        const SDL_Point cup[] = {{x+7,y+6},{x+16,y+6},{x+15,y+12},{x+12,y+15},
            {x+9,y+12},{x+7,y+6}};
        SDL_RenderDrawLines(renderer, cup, SDL_arraysize(cup));
        SDL_RenderDrawLine(renderer, x+12,y+15,x+12,y+18);
        SDL_RenderDrawLine(renderer, x+9,y+18,x+15,y+18);
    }
}

static SDL_Texture *bridge_achievement_texture(Downloads *data, int generation, int index)
{
    if (!data || index < 0 || index >= ACHIEVEMENT_MAX) return NULL;
    Uint8 rgb565[ACHIEVEMENT_ICON_BYTES];
    SDL_LockMutex(data->lock);
    unsigned image_id = generation == data->icon_generation && index < data->achievement_count ?
        data->icons[index].image_id : 0;
    int upload = image_upload && image_id && image_id != achievement_image_ids[index] &&
        (!achievement_retry[index] || SDL_TICKS_PASSED(frame_time, achievement_retry[index]));
    if (upload) memcpy(rgb565, data->icons[index].pixels, sizeof(rgb565));
    SDL_UnlockMutex(data->lock);
    if (upload) {
        begin_image_upload();
        Uint16 color[ACHIEVEMENT_ICON_SIZE*ACHIEVEMENT_ICON_SIZE];
        for (int i = 0; i < (int)SDL_arraysize(color); ++i) {
            unsigned value = rgb565[2*i] | ((unsigned)rgb565[2*i+1] << 8);
            color[i] = (Uint16)((value & 0x07e0) | (value >> 11) | ((value & 31) << 11));
        }
        SDL_Texture *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGR565,
            SDL_TEXTUREACCESS_STATIC, ACHIEVEMENT_ICON_SIZE, ACHIEVEMENT_ICON_SIZE);
        if (texture && SDL_UpdateTexture(texture, NULL, color, ACHIEVEMENT_ICON_SIZE * sizeof(*color)) == 0) {
            if (achievement_textures[index]) SDL_DestroyTexture(achievement_textures[index]);
            achievement_textures[index] = texture;
            achievement_image_ids[index] = image_id;
            achievement_retry[index] = 0;
        } else {
            if (texture) SDL_DestroyTexture(texture);
            achievement_retry[index] = frame_time + 3000;
        }
    }
    return image_id && image_id == achievement_image_ids[index] ? achievement_textures[index] : NULL;
}

void draw_api_achievement_icon(Network *net, const char *url, Downloads *bridge,
    int generation, int fallback, int x, int y)
{
    SDL_Texture *texture = avatar(net, url, 1);
    if (!texture) texture = bridge_achievement_texture(bridge, generation, fallback);
    draw_achievement_texture(texture, x, y);
}

void draw_achievement_icon(Downloads *data, int generation, int index, int x, int y)
{
    draw_achievement_texture(bridge_achievement_texture(data, generation, index), x, y);
}

void draw_friend_avatar(Network *net, const char *url, const char *name, int x, int y, float alpha)
{
    box(x, y, DISPLAY_ICON_SIZE, DISPLAY_ICON_SIZE, palette->avatar, alpha);
    SDL_Texture *photo = avatar(net, url, 0);
    if (photo) {
        SDL_Rect rect = {x, y, DISPLAY_ICON_SIZE, DISPLAY_ICON_SIZE};
        SDL_SetTextureAlphaMod(photo, (Uint8)(255 * alpha));
        SDL_RenderCopy(renderer, photo, NULL, &rect);
    } else {
        char initial[5] = "?";
        const unsigned char *p = (const unsigned char *)name;
        int length = p[0] < 0x80 ? 1 : p[0] < 0xe0 ? 2 : p[0] < 0xf0 ? 3 : 4;
        if (*p && strlen(name) >= (size_t)length) { memcpy(initial, p, length); initial[length] = 0; }
        label(initial, 1, palette->ink, x + 9, y + 5, 20, alpha);
    }
}

static const char *friend_status(const Friend *f)
{
    if (f->playing) return f->game[0] ? f->game : tr(TEXT_IN_GAME);
    if (f->state == 2) return tr(TEXT_BUSY);
    return f->state == 3 || f->state == 4 ? tr(TEXT_AWAY) : tr(TEXT_ONLINE);
}

void prepare_friend_label(const Friend *f, int status)
{
    if (f->id[0]) prepare_label(status ? friend_status(f) : f->name, status ? 2 : 1, 389);
}

void draw_friend(Network *net, const Friend *f, int y, int dx, int dy, float alpha)
{
    if (!f->id[0] || alpha <= 0) return;
    y += dy;
    box(16 + dx, y, 448, 37, palette->card, alpha);
    draw_friend_avatar(net, f->avatar, f->name, 25 + dx, y + 4, alpha);
    label(f->name, 1, palette->ink, 63 + dx, y + 1, 389, alpha);
    label(friend_status(f), 2, f->playing ? palette->playing : palette->accent, 63 + dx, y + 20, 389, alpha);
}

void draw_dot(int y, int playing, float alpha)
{
    SDL_Color color = playing ? palette->playing : palette->accent;
    box(49, y + 25, 7, 7, color, dot_pulse * alpha);
}
