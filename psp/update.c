#include "update.h"
#include "steam.h"
#include "diagnostic_log.h"
#include "locale.h"
#include "status_notice.h"
#include "cJSON.h"
#include <mbedtls/sha256.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE_API "https://api.github.com/repos/skoleton/Steam-Panel-PSP/releases/latest"
#define ASSET_PREFIX "https://github.com/skoleton/Steam-Panel-PSP/releases/download/"
enum { UPDATE_JSON_LIMIT = 65536, PBP_LIMIT = 12 * 1024 * 1024 };

static struct {
    char url[256], digest[65];
    size_t size;
} package;

static int version_value(const char *text)
{
    if (!text) return -1;
    if (*text == 'v') ++text;
    int total = 0;
    for (int component = 0; component < 3; ++component) {
        int value = 0, digits = 0;
        while (*text >= '0' && *text <= '9' && digits < 3) {
            value = value * 10 + *text++ - '0';
            ++digits;
        }
        if (!digits || *text != (component == 2 ? '\0' : '.')) return -1;
        total = total * 1000 + value;
        if (*text) ++text;
    }
    return total;
}

static size_t read_release(char *data, size_t size, size_t count, void *target)
{
    Body *body = target;
    size_t bytes = size * count;
    if (bytes > UPDATE_JSON_LIMIT - body->size) return 0;
    memcpy(body->data + body->size, data, bytes);
    body->size += bytes;
    return bytes;
}

static int check_update(const char *cert)
{
    if (!strcmp(PANEL_UPDATE_VERSION, "DEV.TEST")) return UPDATE_CURRENT;
    Body body = { .data = malloc(UPDATE_JSON_LIMIT) };
    if (!body.data) return UPDATE_FAILED;
    int downloaded = steam_update_https(RELEASE_API, cert, read_release, &body);
    cJSON *release = downloaded ? cJSON_ParseWithLength((const char *)body.data, body.size) : NULL;
    free(body.data);
    if (!release) return UPDATE_FAILED;
    int result = UPDATE_NO_ASSET;
    int version = version_value(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(release, "tag_name")));
    if (version >= 0 && version <= version_value(PANEL_UPDATE_VERSION)) result = UPDATE_CURRENT;
    else if (version > version_value(PANEL_UPDATE_VERSION)) {
        cJSON *asset;
        cJSON_ArrayForEach(asset, cJSON_GetObjectItemCaseSensitive(release, "assets")) {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(asset, "name"));
            const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(asset, "browser_download_url"));
            const char *digest = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(asset, "digest"));
            cJSON *size = cJSON_GetObjectItemCaseSensitive(asset, "size");
            if (!name || strcmp(name, "psp-update.pbp") || !url ||
                strncmp(url, ASSET_PREFIX, sizeof(ASSET_PREFIX) - 1) ||
                strlen(url) >= sizeof(package.url) || !digest || strncmp(digest, "sha256:", 7) ||
                strlen(digest + 7) != 64 || strspn(digest + 7, "0123456789abcdefABCDEF") != 64 ||
                !cJSON_IsNumber(size) || size->valuedouble < 40 || size->valuedouble > PBP_LIMIT) continue;
            SDL_strlcpy(package.url, url, sizeof(package.url));
            SDL_strlcpy(package.digest, digest + 7, sizeof(package.digest));
            package.size = (size_t)size->valuedouble;
            result = UPDATE_AVAILABLE;
            break;
        }
    }
    cJSON_Delete(release);
    return result;
}

typedef struct {
    FILE *file;
    mbedtls_sha256_context sha;
    size_t written;
} PbpDownload;

static size_t save_pbp(char *data, size_t size, size_t count, void *target)
{
    PbpDownload *download = target;
    size_t bytes = size * count;
    if (bytes > package.size - download->written ||
        fwrite(data, 1, bytes, download->file) != bytes ||
        mbedtls_sha256_update_ret(&download->sha, (const unsigned char *)data, bytes)) return 0;
    download->written += bytes;
    return bytes;
}

static int install_update(const char *folder, const char *cert)
{
    char path[420], staging[420], backup[420];
    snprintf(path, sizeof(path), "%s/EBOOT.PBP", folder);
    snprintf(staging, sizeof(staging), "%s/EBOOT.UPDATE", folder);
    snprintf(backup, sizeof(backup), "%s/EBOOT.BAK", folder);
    PbpDownload download = { .file = fopen(staging, "wb") };
    if (!download.file) return UPDATE_FAILED;
    mbedtls_sha256_init(&download.sha);
    unsigned char hash[32];
    int ok = !mbedtls_sha256_starts_ret(&download.sha, 0) &&
        steam_update_https(package.url, cert, save_pbp, &download) &&
        download.written == package.size && !mbedtls_sha256_finish_ret(&download.sha, hash);
    mbedtls_sha256_free(&download.sha);
    if (fclose(download.file)) ok = 0;
    if (ok) {
        char actual[65];
        for (int i = 0; i < 32; ++i) snprintf(actual + i * 2, 3, "%02x", hash[i]);
        ok = !SDL_strcasecmp(actual, package.digest);
    }
    if (ok) {
        unsigned char magic[4];
        FILE *file = fopen(staging, "rb");
        ok = file && fread(magic, 1, sizeof(magic), file) == sizeof(magic) &&
            !memcmp(magic, "\0PBP", sizeof(magic));
        if (file) fclose(file);
    }
    if (ok) {
        remove(backup);
        if (!rename(path, backup)) {
            if (!rename(staging, path)) return UPDATE_INSTALLED;
            if (rename(backup, path)) diagnostic_log_event("update rollback failed; restore EBOOT.BAK manually");
        }
    }
    remove(staging);
    return UPDATE_FAILED;
}

void panel_update_run(PanelUpdate *update, int automatic)
{
    int command = automatic ? UPDATE_CHECKING : SDL_AtomicSet(&update->command, 0);
    if (!command) return;
    char cert[420];
    snprintf(cert, sizeof(cert), "%s/github-ca.pem", update->folder);
    int result = command == UPDATE_CHECKING ? check_update(cert) : UPDATE_FAILED;
    if (command == UPDATE_DOWNLOADING && package.url[0])
        result = install_update(update->folder, cert);
    diagnostic_log_event("update result=%d automatic=%d", result, automatic);
    SDL_AtomicSet(&update->state, automatic && result != UPDATE_AVAILABLE ? UPDATE_IDLE : result);
    if (automatic && result == UPDATE_AVAILABLE)
        status_notice_post(STATUS_UPDATE, tr(TEXT_UPDATE_NOTICE));
}
