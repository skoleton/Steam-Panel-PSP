#include "bitmap_font.h"
#include "memory_profile.h"
#include "view.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE_NAME_MAX = 24, MAX_GLYPHS = 20000, ATLAS_WIDTH = 256,
    FALLBACK_ROWS = 32, LABEL_LIMIT = 160, TGA_OFFSET = 18 + 4 * 16 };

typedef struct {
    Uint32 code;
    Uint16 x, y, width, height;
    Sint16 xoffset, yoffset, advance;
    Uint8 page, channel;
} Glyph;
_Static_assert(sizeof(Glyph) == 20, "BMFont v3 glyph record");

typedef struct {
    Uint8 *alpha;
    unsigned rows;
    char name[PAGE_NAME_MAX];
} Page;

typedef struct {
    Glyph *glyphs;
    Page *pages;
    unsigned count, page_count;
    int size, height, base, atlas_height;
} BitmapFont;

typedef struct {
    const Glyph *glyph;
    const BitmapFont *font;
    int x;
} Placement;

static char asset_folder[420];
static BitmapFont fonts[4], fallback;
static int tried_fallback;
static FILE *fallback_file;
static int fallback_page = -1;
static unsigned fallback_start, fallback_end;
static Uint8 fallback_pixels[ATLAS_WIDTH * FALLBACK_ROWS];

static unsigned le16(const Uint8 *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static unsigned le32(const Uint8 *p)
{
    return le16(p) | le16(p + 2) << 16;
}

static void close_font(BitmapFont *font)
{
    if (font->pages)
        for (unsigned i = 0; i < font->page_count; ++i) free(font->pages[i].alpha);
    free(font->pages);
    free(font->glyphs);
    memset(font, 0, sizeof(*font));
}

static FILE *open_page(const BitmapFont *font, unsigned index)
{
    char path[448];
    snprintf(path, sizeof(path), "%s/%s", asset_folder, font->pages[index].name);
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    Uint8 header[18];
    if (fread(header, sizeof(header), 1, file) == 1 && header[0] == 0 &&
        header[1] == 1 && header[2] == 1 && le16(header + 3) == 0 && le16(header + 5) == 16 &&
        header[7] == 32 && le16(header + 12) == ATLAS_WIDTH &&
        le16(header + 14) == (unsigned)font->atlas_height && header[16] == 8 &&
        header[17] == 0x20 && fseek(file, TGA_OFFSET, SEEK_SET) == 0)
        return file;
    fclose(file);
    return NULL;
}

static int load_page(BitmapFont *font, unsigned index)
{
    Page *page = &font->pages[index];
    if (!page->rows) return 1;
    FILE *file = open_page(font, index);
    if (!file) return 0;
    page->alpha = malloc(page->rows * (ATLAS_WIDTH / 2));
    int ok = page->alpha != NULL;
    Uint8 row[ATLAS_WIDTH];
    for (unsigned y = 0; ok && y < page->rows; ++y) {
        ok = fread(row, sizeof(row), 1, file) == 1;
        if (!ok) break;
        Uint8 *out = page->alpha + y * (ATLAS_WIDTH / 2);
        for (unsigned x = 0; x < ATLAS_WIDTH; x += 2)
            *out++ = (row[x] & 15u) | (row[x + 1] & 15u) << 4;
    }
    fclose(file);
    return ok;
}

static int load_font(BitmapFont *font, const char *name, int resident)
{
    char path[448];
    snprintf(path, sizeof(path), "%s/%s.fnt", asset_folder, name);
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    Uint8 magic[4], header[5], block[15];
    int ok = fread(magic, sizeof(magic), 1, file) == 1 && !memcmp(magic, "BMF\3", 4);
    while (ok && fread(header, sizeof(header), 1, file) == 1) {
        unsigned length = le32(header + 1);
        if (length > MAX_GLYPHS * sizeof(Glyph)) { ok = 0; break; }
        switch (header[0]) {
        case 1:
            ok = length >= 2 && fread(block, 2, 1, file) == 1;
            if (ok) { font->size = (int)le16(block); length -= 2; }
            break;
        case 2:
            ok = length == sizeof(block) && fread(block, sizeof(block), 1, file) == 1 &&
                le16(block + 4) == ATLAS_WIDTH && le16(block + 8) > 0 && le16(block + 8) <= 256;
            if (ok) {
                font->height = (int)le16(block);
                font->base = (int)le16(block + 2);
                font->atlas_height = (int)le16(block + 6);
                font->page_count = le16(block + 8);
                length = 0;
            }
            break;
        case 3: {
            unsigned count = font->page_count;
            unsigned stride = count ? length / count : 0;
            if (!stride || stride >= PAGE_NAME_MAX || length != stride * count || font->pages) {
                ok = 0;
                break;
            }
            font->pages = calloc(count, sizeof(*font->pages));
            ok = font->pages != NULL;
            for (unsigned i = 0; ok && i < count; ++i) {
                char *page = font->pages[i].name;
                ok = fread(page, stride, 1, file) == 1 && page[stride - 1] == 0 &&
                    !strchr(page, '/') && !strchr(page, '\\') && !strstr(page, "..");
            }
            length = 0;
            break;
        }
        case 4:
            if (!length || length % sizeof(Glyph) || font->glyphs) { ok = 0; break; }
            font->count = length / sizeof(Glyph);
            font->glyphs = malloc(length);
            ok = font->glyphs && fread(font->glyphs, length, 1, file) == 1;
            length = 0;
            break;
        }
        if (ok && length) ok = fseek(file, length, SEEK_CUR) == 0;
    }
    fclose(file);
    ok = ok && font->glyphs && font->pages && font->size > 0 && font->size <= 32 &&
        font->height > 0 && font->height <= 64 && font->base <= font->height &&
        font->atlas_height > 0 && font->atlas_height <= 512;
    for (unsigned i = 0; ok && i < font->count; ++i) {
        const Glyph *g = &font->glyphs[i];
        ok = (!i || g->code > font->glyphs[i - 1].code) && g->page < font->page_count &&
            g->x + g->width <= ATLAS_WIDTH && g->y + g->height <= font->atlas_height &&
            (resident || g->height <= FALLBACK_ROWS) && g->advance >= -64 && g->advance <= 128;
        if (ok && g->height && g->width) {
            Page *page = &font->pages[g->page];
            page->rows = SDL_max(page->rows, (unsigned)(g->y + g->height));
        }
    }
    for (unsigned i = 0; ok && resident && i < font->page_count; ++i)
        ok = load_page(font, i);
    if (!ok) close_font(font);
    return ok;
}

int bitmap_fonts_open(const char *folder)
{
    MEMORY_SCOPE(MEM_FONT);
    static const char *const names[] = { "title", "heading", "normal", "strong" };
    SDL_strlcpy(asset_folder, folder, sizeof(asset_folder));
    for (unsigned i = 0; i < SDL_arraysize(names); ++i) {
        if (load_font(&fonts[i], names[i], 1)) continue;
        bitmap_fonts_close();
        return 0;
    }
    return 1;
}

void bitmap_fonts_close(void)
{
    for (unsigned i = 0; i < SDL_arraysize(fonts); ++i) close_font(&fonts[i]);
    close_font(&fallback);
    if (fallback_file) fclose(fallback_file);
    fallback_file = NULL;
    fallback_page = -1;
    tried_fallback = 0;
}

static const Glyph *find_glyph(const BitmapFont *font, Uint32 code)
{
    unsigned low = 0, high = font->count;
    while (low < high) {
        unsigned mid = low + (high - low) / 2;
        Uint32 id = font->glyphs[mid].code;
        if (id == code) return &font->glyphs[mid];
        if (id < code) low = mid + 1;
        else high = mid;
    }
    return NULL;
}

static Uint32 read_utf8(const char **at)
{
    const unsigned char *p = (const unsigned char *)*at;
    unsigned first = *p++;
    *at = (const char *)p;
    if (first < 0x80) return first;
    int tail = first >= 0xc2 && first <= 0xdf ? 1 :
        first >= 0xe0 && first <= 0xef ? 2 : first >= 0xf0 && first <= 0xf4 ? 3 : 0;
    if (!tail) return 0xfffd;
    Uint32 code = first & (0x7f >> (tail + 1));
    for (int i = 0; i < tail; ++i) {
        if ((p[i] & 0xc0) != 0x80) return 0xfffd;
        code = (code << 6) | (p[i] & 0x3f);
    }
    *at += tail;
    return code;
}

static Placement resolve(const BitmapFont *font, Uint32 code)
{
    Placement p = { find_glyph(font, code), font, 0 };
    if (p.glyph) return p;
    if (!tried_fallback) {
        tried_fallback = 1;
        load_font(&fallback, "fallback", 0);
    }
    p.glyph = find_glyph(&fallback, code);
    if (p.glyph) p.font = &fallback;
    else p.glyph = find_glyph(font, '?');
    return p;
}

static int scale(int value, int from, int to)
{
    if (from == to) return value;
    return (value * to + (value < 0 ? -from / 2 : from / 2)) / from;
}

static int measure(const Placement *p, const BitmapFont *target, int pen)
{
    const Glyph *g = p->glyph;
    if (!g) return pen;
    return pen + scale(SDL_max(g->advance, g->xoffset + g->width), p->font->size, target->size);
}

const char *bitmap_font_line_end(int style, const char *text, const char *end, int max_width)
{
    const BitmapFont *font = &fonts[style == FONT_DIAGNOSTICS ? 2 : style];
    int pen = 0;
    const char *space = NULL;
    for (const char *at = text; at < end;) {
        const char *previous = at;
        Uint32 code = read_utf8(&at);
        Placement p = resolve(font, code);
        if (measure(&p, font, pen) > max_width) {
            if (space && space > text) return space;
            return previous > text ? previous : at;
        }
        if (code == ' ') space = previous;
        if (p.glyph) pen += scale(p.glyph->advance, p.font->size, font->size);
    }
    return end;
}

static const Uint8 *fallback_window(const Glyph *g)
{
    if (fallback_page != g->page || !fallback_file) {
        if (fallback_file) fclose(fallback_file);
        fallback_file = open_page(&fallback, g->page);
        fallback_page = g->page;
        fallback_start = fallback_end = 0;
    }
    if (!fallback_file) return NULL;
    if (g->y < fallback_start || g->y + g->height > fallback_end) {
        unsigned rows = SDL_min(FALLBACK_ROWS, fallback.atlas_height - g->y);
        fallback_start = fallback_end = 0;
        if (fseek(fallback_file, TGA_OFFSET + (long)g->y * ATLAS_WIDTH, SEEK_SET) != 0 ||
            fread(fallback_pixels, ATLAS_WIDTH, rows, fallback_file) != rows) return NULL;
        fallback_start = g->y;
        fallback_end = g->y + rows;
    }
    return fallback_pixels + (g->y - fallback_start) * ATLAS_WIDTH;
}

static void draw_glyph(const Placement *p, const BitmapFont *target,
    Uint8 *pixels, int pitch, int width, int height)
{
    const Glyph *g = p->glyph;
    if (!g || !g->width || !g->height) return;
    int from = p->font->size, to = target->size;
    int x = p->x + scale(g->xoffset, from, to);
    int y = target->base + scale(g->yoffset - p->font->base, from, to);
    int w = SDL_max(1, scale(g->width, from, to));
    int h = SDL_max(1, scale(g->height, from, to));
    const Uint8 *alpha = p->font->pages[g->page].alpha;
    if (alpha) alpha += g->y * (ATLAS_WIDTH / 2);
    else if (p->font == &fallback) {
        if (!(alpha = fallback_window(g))) return;
    } else return;

    int packed = p->font != &fallback;
    int step = packed ? ATLAS_WIDTH / 2 : ATLAS_WIDTH;
    int exact = w == g->width && h == g->height;
    for (int dy = SDL_max(0, -y); dy < SDL_min(h, height - y); ++dy) {
        Uint16 *out = (Uint16 *)(pixels + (y + dy) * pitch);
        const Uint8 *in = alpha + (exact ? dy : dy * g->height / h) * step;
        for (int dx = SDL_max(0, -x); dx < SDL_min(w, width - x); ++dx) {
            unsigned col = g->x + (exact ? dx : dx * g->width / w);
            unsigned a = packed ? (in[col / 2] >> ((col & 1u) * 4)) & 15u : in[col] & 15u;
            Uint16 pixel = (Uint16)((a << 12) | 0x0fff);
            if (a && pixel > out[x + dx]) out[x + dx] = pixel;
        }
    }
}

SDL_Texture *bitmap_font_render(int style, const char *text, int max_width, int *width, int *height)
{
    MEMORY_SCOPE(MEM_FONT);
    const BitmapFont *font = &fonts[style == FONT_DIAGNOSTICS ? 2 : style];
    Placement layout[LABEL_LIMIT];
    int count = 0, pen = 0, right = 0, cut = 0;
    for (const char *at = text; *at && count < LABEL_LIMIT - 1;) {
        Uint32 code = read_utf8(&at);
        if (code < 32 || code == 0x200d || (code >= 0xfe00 && code <= 0xfe0f)) continue;
        Placement p = resolve(font, code);
        if (!p.glyph) continue;
        p.x = pen;
        int next = measure(&p, font, pen);
        if (next > max_width) { cut = 1; break; }
        layout[count++] = p;
        pen += scale(p.glyph->advance, p.font->size, font->size);
        right = SDL_max(right, next);
    }
    if (cut) {
        Placement ellipsis = resolve(font, 0x2026);
        while (count && measure(&ellipsis, font, pen) > max_width) pen = layout[--count].x;
        if (measure(&ellipsis, font, pen) <= max_width) {
            ellipsis.x = pen;
            layout[count++] = ellipsis;
            right = measure(&ellipsis, font, pen);
        }
    }
    if (!count || right <= 0) return NULL;
    int row_height = font->height;
    int pitch = right * sizeof(Uint16);
    Uint8 *pixels = calloc((size_t)row_height, pitch);
    if (!pixels) return NULL;
    for (int i = 0; i < count; ++i)
        draw_glyph(&layout[i], font, pixels, pitch, right, row_height);
    SDL_Texture *texture = view_upload_texture(SDL_PIXELFORMAT_ABGR4444, right, row_height, pixels, pitch);
    free(pixels);
    if (!texture) return NULL;
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    *width = right;
    *height = row_height;
    return texture;
}
