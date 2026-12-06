#include "memory_profile.h"
#include "image_store.h"
#include "profile.h"
#include "diagnostic_log.h"
#include "cJSON.h"
#include <SDL_image.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static size_t read_body(char *data, size_t size, size_t count, void *target)
{
    Body *body = target;
    size_t bytes = size * count;
    if (bytes > body->limit - body->size) return 0;
    memcpy(body->data + body->size, data, bytes);
    body->size += bytes;
    return bytes;
}

static const char *field(cJSON *object, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}

int steam_profile_inventory(const Config *config, const char *cert, SteamProfile *out)
{
    MEMORY_SCOPE(MEM_JSON);
    Body body = { .limit = 192 * 1024 };
    body.data = malloc(body.limit);
    if (!body.data) return 0;
    char cursor[25] = "";
    int ok = 0;
    for (int page = 0; page < 5 && out->cards < PROFILE_CARDS; ++page) {
        char url[250];
        snprintf(url, sizeof(url), "https://steamcommunity.com/inventory/%s/753/6?l=english&count=48%s%s",
            config->id, cursor[0] ? "&start_assetid=" : "", cursor);
        body.size = 0;
        if (!steam_community_https(url, cert, read_body, &body)) break;
        cJSON *json = cJSON_ParseWithLength((const char *)body.data, body.size);
        cJSON *success = cJSON_GetObjectItemCaseSensitive(json, "success");
        if (!cJSON_IsTrue(success) && (!cJSON_IsNumber(success) || success->valueint != 1)) {
            cJSON_Delete(json);
            break;
        }
        ok = 1;
        cJSON *item;
        cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(json, "descriptions")) {
            if (out->cards >= PROFILE_CARDS) break;
            const char *game = NULL;
            int trading_card = 0;
            cJSON *tag;
            cJSON_ArrayForEach(tag, cJSON_GetObjectItemCaseSensitive(item, "tags")) {
                const char *category = field(tag, "category");
                const char *tag_id = field(tag, "internal_name");
                if (!category || !tag_id) continue;
                if (!strcmp(category, "item_class") && !strcmp(tag_id, "item_class_2")) trading_card = 1;
                if (!strcmp(category, "Game")) game = field(tag, "localized_tag_name");
            }
            const char *icon = field(item, "icon_url_large");
            if (!icon || !*icon) icon = field(item, "icon_url");
            if (!trading_card || !icon || !*icon || strlen(icon) > 320 ||
                strspn(icon, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_=") != strlen(icon)) continue;
            char address[420];
            snprintf(address, sizeof(address),
                "https://community.akamai.steamstatic.com/economy/image/%s/144x96", icon);
            int duplicate = 0;
            for (int i = 0; i < out->cards; ++i)
                if (!strcmp(address, out->card[i].url) ||
                    (game && *game && !strcmp(game, out->card[i].title))) duplicate = 1;
            if (duplicate) continue;
            ProfileCard *card = &out->card[out->cards++];
            SDL_utf8strlcpy(card->title, game && *game ? game : "Steam", sizeof(card->title));
            SDL_strlcpy(card->url, address, sizeof(card->url));
        }
        cJSON *more = cJSON_GetObjectItemCaseSensitive(json, "more_items");
        const char *last = field(json, "last_assetid");
        int next = (cJSON_IsTrue(more) || (cJSON_IsNumber(more) && more->valueint)) &&
            last && *last && strlen(last) < sizeof(cursor) &&
            strspn(last, "0123456789") == strlen(last) && strcmp(cursor, last);
        if (next) SDL_strlcpy(cursor, last, sizeof(cursor));
        cJSON_Delete(json);
        if (!next) break;
    }
    free(body.data);
    diagnostic_log_event("profile inventory ok=%d cards=%d", ok, out->cards);
    return ok;
}

static int resize_art(SDL_Surface *image, uint16_t *pixels, int width, int height, Uint32 format, SDL_Rect *art)
{
    SDL_Surface *target = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_ABGR8888);
    if (!target) return 0;
    int transparent = format == SDL_PIXELFORMAT_ABGR4444;
    SDL_FillRect(target, NULL, transparent ? 0 : SDL_MapRGB(target->format, 16, 29, 46));
    float scale = SDL_min((float)width / image->w, (float)height / image->h);
    int w = SDL_max(1, (int)(image->w * scale));
    int h = SDL_max(1, (int)(image->h * scale));
    SDL_Rect fit = {(width - w) / 2, (height - h) / 2, w, h};
    SDL_Rect dest = fit;
    SDL_SetSurfaceBlendMode(image, !transparent && image->format->Amask ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
    int ok = SDL_BlitScaled(image, NULL, target, &dest) == 0 &&
        SDL_ConvertPixels(width, height, target->format->format, target->pixels,
            target->pitch, format, pixels, width * 2) == 0;
    if (ok && art) *art = fit;
    SDL_FreeSurface(target);
    return ok;
}

static int fetch_art(const char *cert, const char *url, uint16_t *pixels, int width, int height, Uint32 format, SDL_Rect *art)
{
    MEMORY_SCOPE(MEM_IMAGE);
    Body body = { .limit = 64 * 1024 };
    body.data = malloc(body.limit);
    if (!body.data) return 0;
    int got = steam_community_https(url, cert, read_body, &body);
    SDL_RWops *input = got && body.size ? SDL_RWFromConstMem(body.data, (int)body.size) : NULL;
    SDL_Surface *image = input ? IMG_Load_RW(input, 1) : NULL;
    free(body.data);
    if (!image) return 0;
    SDL_Surface *rgba = SDL_ConvertSurfaceFormat(image, SDL_PIXELFORMAT_ABGR8888, 0);
    SDL_FreeSurface(image);
    if (!rgba) return 0;
    int ok = resize_art(rgba, pixels, width, height, format, art);
    SDL_FreeSurface(rgba);
    return ok;
}

static int valid_rect(SDL_Rect rect, int width, int height)
{
    return rect.x >= 0 && rect.x < width && rect.y >= 0 && rect.y < height &&
        rect.w > 0 && rect.w <= width - rect.x && rect.h > 0 && rect.h <= height - rect.y;
}

static int migrate_card(const char *folder, const char *url, ProfileArtwork *art, SDL_Rect *fit)
{
    enum { OLD_WIDTH = 144, OLD_HEIGHT = 80 };
    struct {
        SDL_Rect rect;
        uint16_t pixels[OLD_WIDTH * OLD_HEIGHT];
    } *old = malloc(sizeof(*old));
    if (!old) return 0;
    int ok = 0;
    if (image_store_read(folder, IMAGE_CARD, url, old, sizeof(*old)) &&
        valid_rect(old->rect, OLD_WIDTH, OLD_HEIGHT)) {
        SDL_Rect rect = old->rect;
        uint16_t *start = old->pixels + rect.y * OLD_WIDTH + rect.x;
        SDL_Surface *image = SDL_CreateRGBSurfaceWithFormatFrom(start, rect.w, rect.h, 16,
            OLD_WIDTH * 2, SDL_PIXELFORMAT_BGR565);
        if (image) {
            ok = resize_art(image, art->pixels, PROFILE_CARD_W, PROFILE_CARD_H, SDL_PIXELFORMAT_BGR565, fit);
            SDL_FreeSurface(image);
        }
    }
    free(old);
    return ok;
}

int steam_profile_badge(const char *cert, const char *url, uint16_t *pixels)
{
    return fetch_art(cert, url, pixels, PROFILE_BADGE_SIZE, PROFILE_BADGE_SIZE, SDL_PIXELFORMAT_ABGR4444, NULL);
}

int steam_profile_card(const char *cert, const char *folder, const char *url, ProfileArtwork *art)
{
    MEMORY_SCOPE(MEM_IMAGE);
    if (image_store_read(folder, IMAGE_CARD, url, art, sizeof(*art)) &&
        valid_rect((SDL_Rect){art->art_x, art->art_y, art->art_w, art->art_h},
            PROFILE_CARD_W, PROFILE_CARD_H)) return 1;
    SDL_Rect fit;
    if (!migrate_card(folder, url, art, &fit) &&
        !fetch_art(cert, url, art->pixels, PROFILE_CARD_W, PROFILE_CARD_H, SDL_PIXELFORMAT_BGR565, &fit)) return 0;
    art->art_x = fit.x;
    art->art_y = fit.y;
    art->art_w = fit.w;
    art->art_h = fit.h;
    return image_store_write(folder, IMAGE_CARD, url, art, sizeof(*art));
}

/* These fields are published on the English Community profile page. */
static void html_text(const char *begin, const char *end, char *out, size_t cap)
{
    size_t n = 0;
    for (; begin < end && n + 1 < cap; ++begin) {
        if (*begin == '<') {
            while (begin < end && *begin != '>') ++begin;
            if (begin == end) break;
            continue;
        }
        if (*begin == '&') {
            static const char *const entities[] = {"&amp;", "&quot;", "&#39;", "&lt;", "&gt;", "&nbsp;"};
            int replaced = 0;
            for (int i = 0; i < (int)SDL_arraysize(entities); ++i) {
                size_t len = strlen(entities[i]);
                if ((size_t)(end - begin) >= len && !memcmp(begin, entities[i], len)) {
                    out[n++] = "&\"'<> "[i];
                    begin += len - 1;
                    replaced = 1;
                    break;
                }
            }
            if (replaced) continue;
        }
        if (isspace((unsigned char)*begin)) {
            if (n && out[n-1] != ' ') out[n++] = ' ';
        } else out[n++] = *begin;
    }
    while (n && out[n-1] == ' ') --n;
    out[n] = 0;
}

static const char *section_text(const char *html, const char *marker, const char *closing,
    char *out, size_t cap)
{
    const char *start = strstr(html, marker);
    if (!start || !(start = strchr(start, '>'))) return NULL;
    const char *end = strstr(++start, closing);
    if (!end || end - start > 1000) return NULL;
    html_text(start, end, out, cap);
    return end + strlen(closing);
}

int steam_profile_page(const Config *config, const char *cert, SteamProfile *out)
{
    MEMORY_SCOPE(MEM_HTTPS);
    Body body = { .limit = 384 * 1024 };
    body.data = malloc(body.limit + 1);
    if (!body.data) return 0;
    char url[128];
    snprintf(url, sizeof(url), "https://steamcommunity.com/profiles/%s/?l=english", config->id);
    int ok = steam_community_https(url, cert, read_body, &body);
    if (ok) {
        char *html = (char *)body.data;
        html[body.size] = 0;
        section_text(html, "class=\"header_location", "</div>", out->location, sizeof(out->location));
        const char *badge = strstr(html, "class=\"favorite_badge ");
        if (!badge) badge = strstr(html, "class=\"favorite_badge\"");
        if (badge) {
            const char *desc = strstr(badge, "favorite_badge_description");
            const char *img = strstr(badge, "src=\"");
            if (desc && desc - badge < 1600) {
                section_text(desc, "class=\"name", "</div>", out->badge_name, sizeof(out->badge_name));
                section_text(desc, "class=\"xp", "</div>", out->badge_xp, sizeof(out->badge_xp));
                if (img && img < desc) {
                    img += 5;
                    const char *end = strchr(img, '"');
                    if (end && end - img < (int)sizeof(out->badge_url) && !strncmp(img, "https://", 8))
                        html_text(img, end, out->badge_url, sizeof(out->badge_url));
                }
            }
        }
        for (const char *link = html; (link = strstr(link, "class=\"profile_count_link")) != NULL; ++link) {
            const char *end = strstr(link, "</a>");
            if (!end || end - link > 1700) continue;
            const char *screens = strstr(link, "/screenshots");
            const char *total = strstr(link, "profile_count_link_total");
            if (!screens || !total || screens >= end || total >= end) continue;
            char count[24] = "";
            if (section_text(total, "profile_count_link_total", "</span>", count, sizeof(count))) {
                int value = 0, digits = 0;
                for (const char *i = count; *i && value < 10000000; ++i) {
                    if (*i >= '0' && *i <= '9') { value = value * 10 + *i - '0'; ++digits; }
                }
                if (digits) out->screenshots = value;
            }
            if (out->screenshots >= 0) break;
        }
    }
    free(body.data);
    diagnostic_log_event("profile page ok=%d location=%d badge=%d screenshots=%d",
        ok, !!out->location[0], !!out->badge_name[0], out->screenshots);
    return ok;
}
