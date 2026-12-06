#include "memory_profile.h"
#include "image_store.h"
#include "locale.h"
#include "view.h"
#include "diagnostic_log.h"
#include "bitmap_font.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vram.h>

#define INK(r,g,b) {r,g,b,255}
const Palette palettes[THEME_COUNT] = {
    { INK(13,23,35), INK(25,43,61), INK(36,57,78), INK(44,67,87), INK(229,239,248), INK(112,208,247), INK(155,225,125) },
    { INK(44,48,39), INK(62,70,54), INK(80,91,67), INK(85,95,69), INK(240,240,217), INK(210,201,140), INK(185,214,139) },
    { INK(9,9,10), INK(22,22,24), INK(37,37,41), INK(48,48,53), INK(238,238,240), INK(182,185,196), INK(153,221,153) }
};
const Palette *palette = &palettes[0];
SDL_Renderer *renderer;
static size_t texture_bytes, vram_texture_bytes;
static unsigned texture_count;
static int psp_renderer;

static unsigned texture_extent(int dimension)
{
    unsigned extent = 1;
    while (extent < (unsigned)dimension) extent <<= 1;
    return extent;
}

static size_t texture_storage(SDL_Texture *texture, int *access)
{
    Uint32 format;
    int width, height;
    if (SDL_QueryTexture(texture, &format, access, &width, &height) < 0) return 0;
    // SDL's PSP renderer allocates each texture dimension as a power of two.
    return (size_t)texture_extent(width) * texture_extent(height) * SDL_BYTESPERPIXEL(format);
}

SDL_Texture *view_create_texture(Uint32 format, int access, int width, int height)
{
    MEMORY_SCOPE(MEM_TEXTURE);
    return view_track_texture(SDL_CreateTexture(renderer, format, access, width, height));
}

SDL_Texture *view_upload_texture(Uint32 format, int width, int height, const void *pixels, int pitch)
{
    enum { VRAM_BUDGET = 512 * 1024, VRAM_RESERVE = 128 * 1024 };
    size_t bytes = (size_t)texture_extent(width) * texture_extent(height) * SDL_BYTESPERPIXEL(format);
    // On PSP the target flag selects VRAM storage. These textures are sampled
    // only, and the budget prevents the renderer from spilling older textures.
    SDL_Texture *texture = NULL;
    if (psp_renderer && vram_texture_bytes + bytes <= VRAM_BUDGET &&
        vmemavail() >= bytes + VRAM_RESERVE && vlargestblock() >= bytes)
        texture = view_create_texture(format, SDL_TEXTUREACCESS_TARGET, width, height);
    if (!texture) texture = view_create_texture(format, SDL_TEXTUREACCESS_STATIC, width, height);
    if (texture && SDL_UpdateTexture(texture, NULL, pixels, pitch) < 0) {
        view_destroy_texture(texture);
        texture = NULL;
    }
    return texture;
}

SDL_Texture *view_track_texture(SDL_Texture *texture)
{
    if (texture) {
        int access = 0;
        size_t bytes = texture_storage(texture, &access);
        if (psp_renderer && access == SDL_TEXTUREACCESS_TARGET) vram_texture_bytes += bytes;
        else texture_bytes += bytes;
        ++texture_count;
    }
    return texture;
}

void view_destroy_texture(SDL_Texture *texture)
{
    if (!texture) return;
    int access = 0;
    size_t bytes = texture_storage(texture, &access);
    if (psp_renderer && access == SDL_TEXTUREACCESS_TARGET) vram_texture_bytes -= bytes;
    else texture_bytes -= bytes;
    --texture_count;
    SDL_DestroyTexture(texture);
}

size_t view_vram_texture_memory(void)
{
    return vram_texture_bytes;
}

size_t view_texture_memory(unsigned *count)
{
    *count = texture_count;
    return texture_bytes;
}

static unsigned clock_tick;
static Uint32 frame_time, next_image_upload;
static float dot_pulse;
static int image_upload, text_upload;
static Uint32 text_upload_started;
static int text_prepared;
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
enum { FRIEND_TEXTURES = 12, API_ACHIEVEMENT_TEXTURES = 8 };
static ImageEntry image_cache[FRIEND_TEXTURES + API_ACHIEVEMENT_TEXTURES];
static struct {
    char url[200];
    Uint32 retry;
} missing_images[FRIEND_TEXTURES + API_ACHIEVEMENT_TEXTURES];
static SDL_Texture *achievement_textures[ACHIEVEMENT_MAX];
static unsigned achievement_image_ids[ACHIEVEMENT_MAX], achievement_touch[ACHIEVEMENT_MAX];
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

int view_init(const char *font_folder)
{
    SDL_RendererInfo info;
    psp_renderer = !SDL_GetRendererInfo(renderer, &info) &&
        !strcmp(info.name, "PSP") && (info.flags & SDL_RENDERER_TARGETTEXTURE);
    return bitmap_fonts_open(font_folder);
}

void view_close(void)
{
    for (unsigned i = 0; i < SDL_arraysize(text_cache); ++i) view_destroy_texture(text_cache[i].texture);
    for (unsigned i = 0; i < SDL_arraysize(image_cache); ++i) view_destroy_texture(image_cache[i].texture);
    for (int i = 0; i < ACHIEVEMENT_MAX; ++i) view_destroy_texture(achievement_textures[i]);
    bitmap_fonts_close();
}

void box(int x, int y, int w, int h, SDL_Color color, float alpha)
{
    if (alpha <= 0) return;
    SDL_Rect rect = { x, y, w, h };
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, (Uint8)(alpha * 255));
    SDL_RenderFillRect(renderer, &rect);
}

static TextEntry *find_label(const char *text, int font, int width)
{
    if (!text[0] || width <= 0) return NULL;
    char key[sizeof(text_cache[0].text)];
    if (strlen(text) >= sizeof(key)) {
        SDL_utf8strlcpy(key, text, sizeof(key));
        text = key;
    }
    TextEntry *entry = NULL;
    int unused = 0;
    for (unsigned i = 0; i < SDL_arraysize(text_cache); ++i) {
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
        entry = &text_cache[unused];
        int text_width, text_height;
        SDL_Texture *texture = bitmap_font_render(font, text, width, &text_width, &text_height);
        if (texture) {
            view_destroy_texture(entry->texture);
            entry->texture = texture;
            entry->alpha = 255;
            entry->w = text_width;
            entry->h = text_height;
            entry->font = font;
            entry->max_width = width;
            entry->color = (SDL_Color){255, 255, 255, 255};
            SDL_strlcpy(entry->text, text, sizeof(entry->text));
        }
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

static int draw_label(const char *text, int font, SDL_Color color, int x, int y, int width, float alpha, int centered)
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
    SDL_Rect dest = {x - (centered ? entry->w / 2 : 0),
        y - (centered ? entry->h / 2 : 0), entry->w, entry->h};
    SDL_RenderCopy(renderer, entry->texture, NULL, &dest);
    return entry->w;
}

int label(const char *text, int font, SDL_Color color, int x, int y, int width, float alpha)
{
    return draw_label(text, font, color, x, y, width, alpha, 0);
}

void label_centered(const char *text, int font, SDL_Color color, int x, int y, int width, float alpha)
{
    draw_label(text, font, color, x, y, width, alpha, 1);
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
    Uint16 pixels[AVATAR_TEXTURE_SIZE * AVATAR_TEXTURE_SIZE];
    begin_image_upload();
    if (!image_store_read(net->update.folder, IMAGE_FRIEND, url, pixels, sizeof(pixels))) {
        delay_image(url, 1000);
        return NULL;
    }
    Uint32 started = SDL_GetTicks();
    SDL_Texture *texture = view_upload_texture(SDL_PIXELFORMAT_ABGR4444,
        AVATAR_TEXTURE_SIZE, AVATAR_TEXTURE_SIZE, pixels, AVATAR_TEXTURE_SIZE * sizeof(*pixels));
    Uint32 elapsed = SDL_GetTicks() - started;
    if (!texture || elapsed >= 12)
        diagnostic_log_event("image %s upload ok=%d ms=%u", achievement ? "achievement" : "friend",
            texture != NULL, (unsigned)elapsed);
    if (!texture) {
        delay_image(url, 3000);
        return NULL;
    }
    ImageEntry *entry = &image_cache[unused];
    if (entry->texture) view_destroy_texture(entry->texture);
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
    char key[220];
    if (upload) bridge_icon_key(&data->achievements[index], key);
    SDL_UnlockMutex(data->lock);
    if (upload) {
        begin_image_upload();
        if (!image_store_read(data->net->update.folder, IMAGE_BRIDGE, key, rgb565, sizeof(rgb565))) {
            achievement_retry[index] = frame_time + 2000;
            SDL_LockMutex(data->lock);
            if (generation == data->icon_generation && data->icons[index].image_id == image_id)
                data->icons[index].state = 0;
            SDL_UnlockMutex(data->lock);
            return NULL;
        }
        Uint16 color[ACHIEVEMENT_ICON_SIZE*ACHIEVEMENT_ICON_SIZE];
        for (int i = 0; i < (int)SDL_arraysize(color); ++i) {
            unsigned value = rgb565[2*i] | ((unsigned)rgb565[2*i+1] << 8);
            color[i] = (Uint16)((value & 0x07e0) | (value >> 11) | ((value & 31) << 11));
        }
        SDL_Texture *texture = view_upload_texture(SDL_PIXELFORMAT_BGR565,
            ACHIEVEMENT_ICON_SIZE, ACHIEVEMENT_ICON_SIZE, color, ACHIEVEMENT_ICON_SIZE * sizeof(*color));
        if (texture) {
            if (achievement_textures[index]) view_destroy_texture(achievement_textures[index]);
            else {
                int count = 0, oldest = -1;
                for (int i = 0; i < ACHIEVEMENT_MAX; ++i) {
                    if (!achievement_textures[i]) continue;
                    ++count;
                    if (oldest < 0 || achievement_touch[i] < achievement_touch[oldest]) oldest = i;
                }
                if (count >= API_ACHIEVEMENT_TEXTURES && oldest >= 0) {
                    view_destroy_texture(achievement_textures[oldest]);
                    achievement_textures[oldest] = NULL;
                    achievement_image_ids[oldest] = 0;
                }
            }
            achievement_textures[index] = texture;
            achievement_image_ids[index] = image_id;
            achievement_retry[index] = 0;
        } else {
            achievement_retry[index] = frame_time + 3000;
        }
    }
    if (!image_id || image_id != achievement_image_ids[index]) return NULL;
    achievement_touch[index] = ++clock_tick;
    return achievement_textures[index];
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

void draw_profile_avatar(Network *net, const char *url, const char *name, int x, int y, int size)
{
    SDL_Texture *photo = avatar(net, url, 0);
    if (photo) {
        SDL_Rect dst = {x, y, size, size};
        SDL_SetTextureAlphaMod(photo, 255);
        SDL_RenderCopy(renderer, photo, NULL, &dst);
    } else draw_friend_avatar(net, url, name, x + (size - DISPLAY_ICON_SIZE)/2,
        y + (size - DISPLAY_ICON_SIZE)/2, 1);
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

void draw_panel(int x, int y, int w, int h, SDL_Color color, float fill, float outline)
{
    box(x, y, w, h, color, fill);
    if (outline > 0) {
        SDL_Color a = palette->button, b = palette->accent;
        SDL_SetRenderDrawColor(renderer, (3 * a.r + b.r) / 4, (3 * a.g + b.g) / 4,
            (3 * a.b + b.b) / 4, (Uint8)(255 * outline));
        const SDL_Rect border = {x, y, w, h};
        SDL_RenderDrawRect(renderer, &border);
    }
}

enum { FRIEND_TEXT_WIDTH = 366 };

void prepare_friend_label(const Friend *f, int status)
{
    if (f->id[0]) prepare_label(status ? friend_status(f) : f->name, status ? 2 : 1, FRIEND_TEXT_WIDTH);
}

void draw_friend(Network *net, const Friend *f, int y, int dx, int dy, float alpha, float panel_alpha, unsigned style)
{
    if (!f->id[0] || alpha <= 0) return;
    y += dy;
    int selected = !!(style & FRIEND_SELECTED);
    draw_panel(16 + dx, y, 448, 37, selected ? palette->button : palette->card,
        alpha * (selected ? .96f : panel_alpha), style & FRIEND_OUTLINE ? alpha * .9f : 0);
    if (selected) box(16 + dx, y, 3, 37, palette->accent, alpha);
    draw_friend_avatar(net, f->avatar, f->name, 25 + dx, y + 4, alpha);
    label(f->name, 1, palette->ink, 63 + dx, y + 1, FRIEND_TEXT_WIDTH, alpha);
    label(friend_status(f), 2, f->playing ? palette->playing : palette->accent, 63 + dx, y + 20, FRIEND_TEXT_WIDTH, alpha);
    if (style & FRIEND_STAR) {
        const SDL_Color gold = {255, 213, 112, 255};
        static const Uint8 inset[] = {5, 5, 4, 0, 1, 2, 3, 2, 2};
        for (unsigned i = 0; i < SDL_arraysize(inset); ++i)
            box(439 + dx + inset[i], y + 13 + i, 11 - 2 * inset[i], 1, gold, alpha);
    }
}

void draw_dot(int y, int playing, float alpha)
{
    SDL_Color color = playing ? palette->playing : palette->accent;
    box(49, y + 25, 7, 7, color, dot_pulse * alpha);
}
