#include "memory_profile.h"
#include "locale.h"
#include "steam.h"
#include "profile.h"
#include "cJSON.h"
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <pspnet_resolver.h>
#include <pspnet_apctl.h>
#include <pspnet_inet.h>
#include <arpa/inet.h>
#include <SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "debug_info.h"
#include "diagnostic_log.h"
#include "status_notice.h"

#define STEAM_HOST "api.steampowered.com"
#define HOST "https://" STEAM_HOST "/ISteamUser/"
#define MAX_RESPONSE (256 * 1024)
// Accessed only by the single network worker, including TLS callbacks.
static uint32_t cert_flags;
static mbedtls_x509_time future_start;
static SteamProgress request_progress;
static void *progress_data;
static curl_xferinfo_callback cancelled;
static int transport_error, saver_transport;
static SDL_atomic_t transferring, transfer_ended;

int steam_transfer_active(void)
{
    Uint32 ended = (Uint32)SDL_AtomicGet(&transfer_ended);
    return SDL_AtomicGet(&transferring) || (ended && SDL_GetTicks() - ended < 1500);
}

void steam_set_saver_transport(int enabled)
{
    saver_transport = enabled;
}
// This also leaves headroom below Valve's published 100,000 calls/day.
enum { STEAM_REQUEST_GAP_MS = 1200 };
static Uint64 next_api_request, steam_retry_after;
static unsigned rate_failures;
static char rate_file[420];
static struct {
    char host[48];
    struct in_addr address;
    Uint32 expires;
} dns[5];
typedef struct { struct in_addr address; Uint32 expires; } SteamAddress;
static SteamAddress reachable_steam, failed_steam[4];
static unsigned failed_steam_slot;
static struct {
    Config account;
    char ids[MAX_FRIENDS][18];
    int count, valid;
    Uint32 expires;
} friend_list;

static struct {
    SDL_Thread *thread;
    SDL_atomic_t done, resolver;
    char host[48];
    unsigned char workspace[1024] __attribute__((aligned(16)));
    struct in_addr address;
    int result;
} pending_dns;

void steam_rate_file(const char *path)
{
    SDL_strlcpy(rate_file, path, sizeof(rate_file));
    FILE *file = fopen(rate_file, "r");
    if (!file) return;
    unsigned long long deadline;
    time_t now = time(NULL);
    if (fscanf(file, "%llu", &deadline) == 1 && now > 0 &&
        deadline > (Uint64)now && deadline - (Uint64)now <= UINT32_MAX)
        steam_retry_after = SDL_GetTicks64() + (deadline - (Uint64)now) * 1000;
    fclose(file);
}

static void steam_rate_pause(Uint64 server_seconds)
{
    unsigned retry = 60u << rate_failures;
    if (rate_failures < 6) ++rate_failures;
    Uint64 seconds = SDL_max(retry, server_seconds);
    steam_retry_after = SDL_GetTicks64() + seconds * 1000;
    diagnostic_log_event("steam rate pause_ms=%llu retry_after_s=%llu",
        (unsigned long long)(seconds * 1000), (unsigned long long)server_seconds);
    time_t now = time(NULL);
    if (!rate_file[0] || now <= 0) return;
    FILE *file = fopen(rate_file, "w");
    if (file) {
        fprintf(file, "%llu\n", (unsigned long long)((Uint64)now + seconds));
        fclose(file);
    }
}

static size_t read_retry_after(char *bytes, size_t size, size_t count, void *data)
{
    size_t length = size * count;
    const char prefix[] = "Retry-After:";
    Uint64 *seconds = data;
    if (length >= 5 && !memcmp(bytes, "HTTP/", 5)) *seconds = 0;
    if (length < sizeof(prefix) || SDL_strncasecmp(bytes, prefix, sizeof(prefix) - 1))
        return length;

    size_t offset = sizeof(prefix) - 1;
    while (offset < length && isspace((unsigned char)bytes[offset])) ++offset;
    while (length > offset && isspace((unsigned char)bytes[length - 1])) --length;
    char field[64];
    if (length > offset && length - offset < sizeof(field)) {
        memcpy(field, bytes + offset, length - offset);
        field[length - offset] = 0;
        if (isdigit((unsigned char)field[0])) {
            char *end;
            unsigned long long delay = strtoull(field, &end, 10);
            if (!*end) *seconds = SDL_min(delay, UINT32_MAX);
        } else {
            time_t deadline = curl_getdate(field, NULL);
            time_t now = time(NULL);
            if (now > 0 && deadline > now) *seconds = SDL_min((Uint64)deadline - (Uint64)now, UINT32_MAX);
        }
    }
    return size * count;
}

static int wait_api_slot(void)
{
    // A fresh run waits too, so relaunching cannot bypass the spacing.
    if (!next_api_request) next_api_request = SDL_GetTicks64() + STEAM_REQUEST_GAP_MS;
    while (SDL_GetTicks64() < next_api_request) {
        if (cancelled(progress_data, 0, 0, 0, 0)) return 0;
        SDL_Delay(50);
    }
    return !cancelled(progress_data, 0, 0, 0, 0);
}

static CURLM *steam_multi, *image_multi;
static struct { char host[48]; Uint32 until; unsigned failures; } image_backoff[7];
static const char achievement_fastly[] = "https://shared.fastly.steamstatic.com/community_assets/images/apps/";
static const char achievement_akamai[] = "https://shared.akamai.steamstatic.com/community_assets/images/apps/";
static const char achievement_cloudflare[] = "https://cdn.cloudflare.steamstatic.com/steamcommunity/public/images/apps/";
static const char *const achievement_mirrors[] = { achievement_cloudflare, achievement_akamai };

static int image_host_ready(const char *url)
{
    if (strncmp(url, "https://", 8)) return 0;
    const char *host = url + 8;
    size_t length = strcspn(host, "/");
    Uint32 now = SDL_GetTicks();
    for (unsigned i = 0; i < SDL_arraysize(image_backoff); ++i)
        if (strlen(image_backoff[i].host) == length &&
            !strncmp(image_backoff[i].host, host, length) &&
            !SDL_TICKS_PASSED(now, image_backoff[i].until)) return 0;
    return 1;
}

static int achievement_alternate(const char *url, const char *mirror, char *alternate, size_t cap)
{
    if (strncmp(url, achievement_fastly, sizeof(achievement_fastly) - 1)) return 0;
    int length = snprintf(alternate, cap, "%s%s", mirror,
        url + sizeof(achievement_fastly) - 1);
    return length > 0 && (size_t)length < cap;
}

int steam_image_ready(const char *url)
{
    if (image_host_ready(url)) return 1;
    char alternate[200];
    for (unsigned i = 0; i < SDL_arraysize(achievement_mirrors); ++i)
        if (achievement_alternate(url, achievement_mirrors[i], alternate, sizeof(alternate)) &&
            image_host_ready(alternate)) return 1;
    return 0;
}

static void pause_image_host(const char *host)
{
    static unsigned next;
    unsigned slot = 0;
    while (slot < SDL_arraysize(image_backoff) && strcmp(image_backoff[slot].host, host)) ++slot;
    if (slot == SDL_arraysize(image_backoff)) {
        slot = next++ % SDL_arraysize(image_backoff);
        snprintf(image_backoff[slot].host, sizeof(image_backoff[slot].host), "%s", host);
        image_backoff[slot].failures = 0;
    }
    unsigned delay = 30000;
    if (!strcmp(host, "shared.akamai.steamstatic.com") || !strcmp(host, "shared.fastly.steamstatic.com") ||
        !strcmp(host, "cdn.cloudflare.steamstatic.com")) {
        delay <<= image_backoff[slot].failures;
        if (image_backoff[slot].failures < 3) ++image_backoff[slot].failures;
    }
    image_backoff[slot].until = SDL_GetTicks() + delay;
    diagnostic_log_event("image host=%s paused=%u", host, delay);
}

static CURLcode perform_request(CURL *curl, CURLM **pool, Uint32 timeout)
{
    if (!*pool) *pool = curl_multi_init();
    CURLM *multi = *pool;
    if (!multi || curl_multi_add_handle(multi, curl) != CURLM_OK)
        return CURLE_FAILED_INIT;
    SDL_AtomicSet(&transferring, 1);
    CURLcode result = CURLE_OPERATION_TIMEDOUT;
    Uint32 deadline = SDL_GetTicks() + timeout;
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), deadline)) {
        if (cancelled(progress_data, 0, 0, 0, 0)) {
            result = CURLE_ABORTED_BY_CALLBACK;
            break;
        }
        int running, pending;
        CURLMcode status = curl_multi_perform(multi, &running);
        if (status != CURLM_OK && status != CURLM_CALL_MULTI_PERFORM) {
            result = CURLE_FAILED_INIT;
            break;
        }
        CURLMsg *message = curl_multi_info_read(multi, &pending);
        if (message && message->msg == CURLMSG_DONE) {
            result = message->data.result;
            break;
        }
        SDL_Delay(12);
    }
    curl_multi_remove_handle(multi, curl);
    SDL_AtomicSet(&transfer_ended, (int)SDL_GetTicks());
    SDL_AtomicSet(&transferring, 0);
    return result;
}

void steam_reset_network(void)
{
    memset(dns, 0, sizeof(dns));
    memset(image_backoff, 0, sizeof(image_backoff));
    if (image_multi) curl_multi_cleanup(image_multi);
    image_multi = NULL;
    if (steam_multi) curl_multi_cleanup(steam_multi);
    steam_multi = NULL;
}

static int run_lookup(void *unused)
{
    (void)unused;
    int resolver;
    int result = sceNetResolverCreate(&resolver, pending_dns.workspace, sizeof(pending_dns.workspace));
    if (result >= 0) {
        SDL_AtomicSet(&pending_dns.resolver, resolver);
        result = sceNetResolverStartNtoA(resolver, pending_dns.host, &pending_dns.address, 3, 1);
    }
    pending_dns.result = result;
    SDL_AtomicSet(&pending_dns.done, 1);
    return 0;
}

static void finish_lookup(void)
{
    SDL_WaitThread(pending_dns.thread, NULL);
    int resolver = SDL_AtomicGet(&pending_dns.resolver);
    if (resolver >= 0) sceNetResolverDelete(resolver);
    pending_dns.thread = NULL;
}

static int lookup(const char *host, struct in_addr *address)
{
    if (pending_dns.thread) {
        if (!SDL_AtomicGet(&pending_dns.done)) return -1;
        finish_lookup();
    }
    snprintf(pending_dns.host, sizeof(pending_dns.host), "%s", host);
    pending_dns.address.s_addr = 0;
    SDL_AtomicSet(&pending_dns.done, 0);
    SDL_AtomicSet(&pending_dns.resolver, -1);
    pending_dns.thread = SDL_CreateThreadWithStackSize(run_lookup, "Steam DNS", 32 * 1024, NULL);
    if (!pending_dns.thread) return -1;

    Uint32 start = SDL_GetTicks();
    while (!SDL_AtomicGet(&pending_dns.done)) {
        if (SDL_GetTicks() - start >= 8000 || cancelled(progress_data, 0, 0, 0, 0)) {
            int resolver = SDL_AtomicGet(&pending_dns.resolver);
            if (resolver >= 0) sceNetResolverStop(resolver);
            return -1;
        }
        SDL_Delay(40);
    }
    finish_lookup();
    *address = pending_dns.address;
    return pending_dns.result;
}

static int recently_failed(struct in_addr address, Uint32 now)
{
    for (unsigned i = 0; i < SDL_arraysize(failed_steam); ++i)
        if (failed_steam[i].address.s_addr == address.s_addr &&
            !SDL_TICKS_PASSED(now, failed_steam[i].expires)) return 1;
    return 0;
}

static unsigned dns_u16(const unsigned char *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

static int skip_dns_name(const unsigned char *packet, int length, int offset)
{
    while (offset < length) {
        unsigned size = packet[offset++];
        if (!size) return offset;
        if ((size & 0xc0) == 0xc0) return offset < length ? offset + 1 : -1;
        if (size > 63 || (int)size > length - offset) return -1;
        offset += (int)size;
    }
    return -1;
}

static int read_steam_dns(const unsigned char *reply, int length,
    const unsigned char *query, int question_end, Uint32 now, struct in_addr *address)
{
    if (length < question_end || memcmp(reply, query, 2) ||
        (dns_u16(reply + 2) & 0xfa0f) != 0x8000 || dns_u16(reply + 4) != 1 ||
        memcmp(reply + 12, query + 12, (size_t)(question_end - 12))) return 0;
    int offset = question_end;
    unsigned answers = dns_u16(reply + 6);
    for (unsigned i = 0; i < answers; ++i) {
        offset = skip_dns_name(reply, length, offset);
        if (offset < 0 || length - offset < 10) return 0;
        const unsigned char *record = reply + offset;
        int size = (int)dns_u16(record + 8);
        offset += 10;
        if (size > length - offset) return 0;
        if (dns_u16(record) == 1 && dns_u16(record + 2) == 1 && size == 4) {
            struct in_addr candidate;
            memcpy(&candidate.s_addr, reply + offset, 4);
            if (candidate.s_addr && !recently_failed(candidate, now)) {
                *address = candidate;
                return 1;
            }
        }
        offset += size;
    }
    return 0;
}

static int lookup_other_steam_address(Uint32 now, struct in_addr *address)
{
    union SceNetApctlInfo info;
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_PRIMDNS, &info) < 0) return 0;
    info.primaryDns[sizeof(info.primaryDns) - 1] = 0;
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons(53);
    server.sin_addr.s_addr = inet_addr(info.primaryDns);
    if (!server.sin_addr.s_addr || server.sin_addr.s_addr == UINT32_MAX) return 0;
    unsigned char query[] = {
        0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        3, 'a', 'p', 'i', 12, 's', 't', 'e', 'a', 'm', 'p', 'o', 'w', 'e', 'r', 'e', 'd',
        3, 'c', 'o', 'm', 0, 0, 1, 0, 1
    };
    if (getentropy(query, 2) != 0) return 0;
    int sock = sceNetInetSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return 0;
    int found = 0;
    if (sceNetInetConnect(sock, (struct sockaddr *)&server, sizeof(server)) == 0 &&
        sceNetInetSend(sock, query, sizeof(query), MSG_DONTWAIT) == (int)sizeof(query)) {
        Uint32 started = SDL_GetTicks();
        unsigned char reply[512];
        do {
            int length = (int)sceNetInetRecv(sock, reply, sizeof(reply), MSG_DONTWAIT);
            if (length >= 0) {
                found = read_steam_dns(reply, length, query, sizeof(query), now, address);
                break;
            }
            SDL_Delay(20);
        } while (SDL_GetTicks() - started < 900 && !cancelled(progress_data, 0, 0, 0, 0));
    }
    sceNetInetClose(sock);
    return found;
}

static int resolve_host(const char *host, int notify, char *entry, size_t cap)
{
    int slot = -1;
    for (int i = 0; i < (int)SDL_arraysize(dns); ++i) {
        if (!strcmp(host, dns[i].host)) { slot = i; break; }
        if (slot < 0 && !dns[i].host[0]) slot = i;
    }
    if (slot < 0) slot = 0;
    Uint32 now = SDL_GetTicks();
    if (strcmp(host, dns[slot].host) || SDL_TICKS_PASSED(now, dns[slot].expires)) {
        if (notify) request_progress(progress_data, STEAM_DNS);
        struct in_addr address = {0};
        int steam = !strcmp(host, STEAM_HOST);
        if (steam && reachable_steam.address.s_addr && !SDL_TICKS_PASSED(now, reachable_steam.expires)) {
            address = reachable_steam.address;
        } else {
            if (lookup(host, &address) < 0) address.s_addr = 0;
            if (steam && (!address.s_addr || recently_failed(address, now)) &&
                !cancelled(progress_data, 0, 0, 0, 0))
                lookup_other_steam_address(now, &address);
        }
        if (!address.s_addr) return -1;
        snprintf(dns[slot].host, sizeof(dns[slot].host), "%s", host);
        dns[slot].address = address;
        dns[slot].expires = SDL_GetTicks() + 300000;
    }
    const unsigned char *ip = (const unsigned char *)&dns[slot].address.s_addr;
    snprintf(entry, cap, "%s:443:%u.%u.%u.%u", host, ip[0], ip[1], ip[2], ip[3]);
    return slot;
}

static int digits(const char *s, int length, int hex)
{
    if (!s || strlen(s) != (size_t)length) return 0;
    for (int i = 0; i < length; ++i)
        if (!(hex ? isxdigit((unsigned char)s[i]) : isdigit((unsigned char)s[i]))) return 0;
    return 1;
}

int config_value_valid(const char *value, int api_key)
{
    return digits(value, api_key ? 32 : 17, api_key);
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    if (!src) src = "";
    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1;
        while (len && ((unsigned char)src[len] & 0xC0) == 0x80) --len;
    }
    for (size_t i = 0; i < len; ++i)
        dst[i] = (unsigned char)src[i] < 32 ? ' ' : src[i];
    dst[len] = '\0';
}

int load_config(const char *folder, Config *config)
{
    char filename[420], line[160];
    snprintf(filename, sizeof(filename), "%s/steam.ini", folder);
    memset(config, 0, sizeof(*config));
    FILE *file = fopen(filename, "rb");
    if (!file) {
        snprintf(filename, sizeof(filename), "%s/steam.ini.bak", folder);
        file = fopen(filename, "rb");
    }
    if (!file) return 0;
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *start = line;
        if (strncmp(start, "\xef\xbb\xbf", 3) == 0) start += 3;
        char *value = strchr(start, '=');
        if (!value) continue;
        *value++ = '\0';
        while (*value == ' ' || *value == '\t') ++value;
        char *end = value + strlen(value);
        while (end > value && isspace((unsigned char)end[-1])) *--end = '\0';
        if (!strcmp(start, "api_key") && digits(value, 32, 1)) memcpy(config->key, value, 33);
        if (!strcmp(start, "steam_id") && digits(value, 17, 0)) memcpy(config->id, value, 18);
        if (!strcmp(start, "wifi_profile")) {
            long number = strtol(value, &end, 10);
            if (!*end && number >= 1 && number <= 99) config->wifi_profile = (int)number;
        }
    }
    fclose(file);
    return config->key[0] && config->id[0];
}

int save_config(const char *folder, const Config *config)
{
    char name[420], temp[420], backup[420];
    snprintf(name, sizeof(name), "%s/steam.ini", folder);
    snprintf(temp, sizeof(temp), "%s/steam.ini.tmp", folder);
    snprintf(backup, sizeof(backup), "%s/steam.ini.bak", folder);
    FILE *file = fopen(temp, "wb");
    if (!file) return 0;
    int ok = fprintf(file, "api_key=%s\nsteam_id=%s\nwifi_profile=%d\n",
        config->key, config->id, config->wifi_profile) >= 0;
    if (fclose(file)) ok = 0;
    if (!ok) { remove(temp); return 0; }
    file = fopen(name, "rb");
    int previous = file != NULL;
    if (file) fclose(file);
    if (previous) {
        remove(backup);
        if (rename(name, backup) != 0) { remove(temp); return 0; }
    }
    if (rename(temp, name) != 0) {
        if (previous) rename(backup, name);
        remove(temp);
        return 0;
    }
    remove(backup);
    return 1;
}

static size_t receive(char *bytes, size_t element, size_t count, void *state)
{
    Body *body = state;
    if (element && count > body->limit / element) return 0;
    size_t len = element * count;
    if (len > body->limit - body->size) return 0;
    size_t required = body->size + len + 1;
    if (required > body->capacity) {
        size_t capacity = SDL_min(SDL_max(required, SDL_max(body->capacity * 2, 1024)),
            body->limit + 1);
        unsigned char *buffer = realloc(body->data, capacity);
        if (!buffer) return 0;
        body->data = buffer;
        body->capacity = capacity;
    }
    memcpy(body->data + body->size, bytes, len);
    body->size += len;
    body->data[body->size] = 0;
    return len;
}

static int observe_cert(void *data, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    (void)depth;
    *(uint32_t *)data |= *flags;
    if ((*flags & MBEDTLS_X509_BADCERT_FUTURE) && certificate) {
        const mbedtls_x509_time *start = &certificate->valid_from;
        if (start->year * 10000 + start->mon * 100 + start->day >=
            future_start.year * 10000 + future_start.mon * 100 + future_start.day)
            future_start = *start;
    }
    return 0; // Preserve every verification flag and the required verification mode.
}

static CURLcode attach_cert_observer(CURL *curl, void *context, void *data)
{
    (void)curl;
    mbedtls_ssl_conf_verify(context, observe_cert, data);
    return CURLE_OK;
}

void steam_curl_options(CURL *curl, const char *cert, void *data, curl_xferinfo_callback cancel,
    SteamProgress progress)
{
    request_progress = progress;
    progress_data = data;
    cancelled = cancel;
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(curl, CURLOPT_CAINFO, cert);
    curl_easy_setopt(curl, CURLOPT_CAPATH, NULL);
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 9L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, read_retry_after);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "PSP-Steam-Panel/1.0");
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, data);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancel);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_CTX_FUNCTION, attach_cert_observer);
    curl_easy_setopt(curl, CURLOPT_SSL_CTX_DATA, &cert_flags);
}

static int request(CURL *curl, const char *url, Body *body, char *error, size_t cap, long *response_status)
{
    MEMORY_SCOPE(MEM_HTTPS);
    if (response_status) *response_status = 0;
    Uint32 started = SDL_GetTicks();
    if (cancelled(progress_data, 0, 0, 0, 0)) {
        transport_error = 1;
        return 0;
    }
    char host[48], entry[72];
    const char *hostname = url + sizeof("https://") - 1;
    const char *path = strchr(hostname, '/');
    if (!path || (size_t)(path - hostname) >= sizeof(host)) return 0;
    snprintf(host, sizeof(host), "%.*s", (int)(path - hostname), hostname);
    DebugChannel channel = strcmp(host, STEAM_HOST) ? DEBUG_CDN : DEBUG_STEAM;
    if (channel == DEBUG_CDN && !image_host_ready(url)) return 0;
    const char *route = channel == DEBUG_STEAM ? path : "image";
    int route_len = SDL_min(strcspn(route, "?"), 64);
    if (channel == DEBUG_STEAM && SDL_GetTicks64() < steam_retry_after) {
        if (error) snprintf(error, cap, "%s", tr(TEXT_STEAM_API_PAUSED));
        return 0;
    }
    char problem[96];
    int slot = resolve_host(host, error != NULL, entry, sizeof(entry));
    Uint32 dns_done = SDL_GetTicks();
    if (cancelled(progress_data, 0, 0, 0, 0)) {
        transport_error = 1;
        return 0;
    }
    if (slot < 0) {
        diagnostic_log_event("net %.*s dns_failed ms=%u", route_len, route, (unsigned)(dns_done - started));
        snprintf(problem, sizeof(problem), "DNS lookup failed (%s)", host);
        debug_error(channel, problem);
        if (channel == DEBUG_CDN) pause_image_host(host);
        else transport_error = 1;
        if (error) {
            snprintf(error, cap, tr(TEXT_DNS_RETRY));
            status_notice_post(STATUS_RECOVERY, error);
        }
        return 0;
    }
    if (channel == DEBUG_STEAM && !wait_api_slot()) {
        transport_error = 1;
        return 0;
    }
    struct curl_slist *resolve = curl_slist_append(NULL, entry);
    if (!resolve || curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve) != CURLE_OK) {
        debug_error(channel, "Could not prepare HTTPS request");
        curl_slist_free_all(resolve);
        if (error) {
            snprintf(error, cap, tr(TEXT_STEAM_PREP_FAIL));
            status_notice_post(STATUS_ERROR, error);
        }
        return 0;
    }
    if (error) request_progress(progress_data, STEAM_HTTPS);
    char details[CURL_ERROR_SIZE] = "";
    Uint64 retry_after = 0;
    cert_flags = 0;
    memset(&future_start, 0, sizeof(future_start));
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, details);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, body);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &retry_after);
    Uint32 timeout = channel == DEBUG_CDN ? (!strcmp(host, "cdn.cloudflare.steamstatic.com") ? 3200 : 1800) :
        saver_transport ? (error ? 22000 : 10000) : (error ? 15000 : 4000);
    long connect_timeout = saver_transport && channel == DEBUG_STEAM ? 5000L : 9000L;
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, connect_timeout);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)timeout);
    Uint32 http_started = SDL_GetTicks();
    CURLcode code = perform_request(curl, channel == DEBUG_CDN ? &image_multi : &steam_multi, timeout);
    Uint32 http_done = SDL_GetTicks();
    if (channel == DEBUG_STEAM) next_api_request = SDL_GetTicks64() + STEAM_REQUEST_GAP_MS;
    curl_off_t received = 0, sent = 0;
    curl_off_t tcp_time = 0, tls_time = 0;
    long headers = 0, request_bytes = 0;
    curl_easy_getinfo(curl, CURLINFO_SIZE_DOWNLOAD_T, &received);
    curl_easy_getinfo(curl, CURLINFO_SIZE_UPLOAD_T, &sent);
    curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME_T, &tcp_time);
    curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME_T, &tls_time);
    curl_easy_getinfo(curl, CURLINFO_HEADER_SIZE, &headers);
    curl_easy_getinfo(curl, CURLINFO_REQUEST_SIZE, &request_bytes);
    debug_traffic((Uint64)(received > 0 ? received : 0) + (Uint64)(headers > 0 ? headers : 0),
        (Uint64)(sent > 0 ? sent : 0) + (Uint64)(request_bytes > 0 ? request_bytes : 0));
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, NULL);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, NULL);
    curl_easy_setopt(curl, CURLOPT_RESOLVE, NULL);
    curl_slist_free_all(resolve);
    int connection_error = code == CURLE_COULDNT_CONNECT || code == CURLE_OPERATION_TIMEDOUT ||
        code == CURLE_SEND_ERROR || code == CURLE_RECV_ERROR || code == CURLE_GOT_NOTHING;
    if (connection_error && channel == DEBUG_STEAM) {
        dns[slot].host[0] = 0;
        transport_error = 1;
    }
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    if (channel == DEBUG_STEAM && http) {
        reachable_steam.address = dns[slot].address;
        reachable_steam.expires = http_done + 300000;
    } else if (channel == DEBUG_STEAM && !tcp_time &&
        (code == CURLE_COULDNT_CONNECT || code == CURLE_OPERATION_TIMEDOUT)) {
        if (reachable_steam.address.s_addr == dns[slot].address.s_addr) reachable_steam.address.s_addr = 0;
        SteamAddress *failed = &failed_steam[failed_steam_slot++ % SDL_arraysize(failed_steam)];
        failed->address = dns[slot].address;
        failed->expires = http_done + 60000;
        const unsigned char *ip = (const unsigned char *)&failed->address.s_addr;
        diagnostic_log_event("steam TCP timeout ip=%u.%u.%u.%u curl=%d", ip[0], ip[1], ip[2], ip[3], (int)code);
    }
    diagnostic_log_event("net %.*s host=%s http=%ld curl=%d total=%u dns=%u wait_setup=%u transfer=%u bytes=%u tcp=%u tls=%u",
        route_len, route, host, http, (int)code, (unsigned)(http_done - started),
        (unsigned)(dns_done - started), (unsigned)(http_started - dns_done),
        (unsigned)(http_done - http_started), (unsigned)body->size,
        (unsigned)(tcp_time / 1000), (unsigned)(tls_time / 1000));
    if (channel == DEBUG_CDN && (connection_error || http == 429 || http == 503))
        pause_image_host(host);
    if (channel == DEBUG_CDN && connection_error) {
        long net_error = 0;
        const unsigned char *ip = (const unsigned char *)&dns[slot].address.s_addr;
        curl_easy_getinfo(curl, CURLINFO_OS_ERRNO, &net_error);
        diagnostic_log_event("image connect host=%s ip=%u.%u.%u.%u errno=%ld",
            host, ip[0], ip[1], ip[2], ip[3], net_error);
        if (!tcp_time) dns[slot].host[0] = 0;
    }
    if (http == 429 && channel == DEBUG_STEAM)
        steam_rate_pause(retry_after);
    if (code == CURLE_ABORTED_BY_CALLBACK || cancelled(progress_data, 0, 0, 0, 0)) {
        transport_error = 1;
        goto discard;
    }
    if (response_status && code == CURLE_OK) *response_status = http;
    if (code == CURLE_OK && http == 200) {
        if (channel == DEBUG_STEAM) rate_failures = 0;
        else for (unsigned i = 0; i < SDL_arraysize(image_backoff); ++i)
            if (!strcmp(image_backoff[i].host, host)) image_backoff[i].failures = 0;
        return 1;
    }
    // The per-game caller needs Steam's JSON error to explain and skip a rejected app.
    if (response_status && code == CURLE_OK && http == 400) return 0;
    if (http >= 400 || (code == CURLE_OK && http))
        snprintf(problem, sizeof(problem), "HTTP %ld (%s)", http, host);
    else snprintf(problem, sizeof(problem), "curl %d: %s", (int)code, curl_easy_strerror(code));
    // Routine background image retries stay in Debug.log and do not replace the live error.
    if (channel != DEBUG_CDN) debug_error(channel, problem);
    if (error) {
        if (code == CURLE_SSL_CACERT_BADFILE) {
            const char *raw = strstr(details, "-0x");
            if (raw)
                snprintf(error, cap, tr(TEXT_CA_FMT), raw);
            else snprintf(error, cap, tr(TEXT_CA_FILE));
        }
        else if (cert_flags & MBEDTLS_X509_BADCERT_FUTURE) {
            time_t now = time(NULL);
            struct tm utc;
            if (now == (time_t)-1 || !gmtime_r(&now, &utc))
                snprintf(error, cap, tr(TEXT_CLOCK_FAIL));
            else if (future_start.year)
                snprintf(error, cap, tr(TEXT_CERT_DATE),
                    utc.tm_mday, utc.tm_mon + 1, utc.tm_year + 1900, utc.tm_hour, utc.tm_min,
                    future_start.day, future_start.mon, future_start.year, future_start.hour, future_start.min);
            else snprintf(error, cap, tr(TEXT_CERT_FUTURE));
        }
        else if (cert_flags & MBEDTLS_X509_BADCERT_EXPIRED)
            snprintf(error, cap, tr(TEXT_CERT_EXPIRED));
        else if (cert_flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)
            snprintf(error, cap, tr(TEXT_CERT_HOST));
        else if (cert_flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED)
            snprintf(error, cap, tr(TEXT_CERT_TRUST));
        else if (code == CURLE_PEER_FAILED_VERIFICATION)
            snprintf(error, cap, tr(TEXT_CERT_VERIFY), (unsigned long)cert_flags);
        else if (code == CURLE_SSL_CONNECT_ERROR)
            snprintf(error, cap, tr(TEXT_HTTPS_CONNECT));
        else if (code == CURLE_OPERATION_TIMEDOUT)
            snprintf(error, cap, tr(TEXT_HTTPS_RETRY));
        else if (http == 401 || http == 403)
            snprintf(error, cap, tr(TEXT_STEAM_DENIED));
        else if (http >= 400) snprintf(error, cap, tr(TEXT_STEAM_HTTP), http);
        else snprintf(error, cap, tr(TEXT_NET_OTHER), (int)code);

        if (http >= 400) {
            snprintf(problem, sizeof(problem), tr(TEXT_STEAM_HTTP), http);
            status_notice_post(STATUS_ERROR, problem);
        } else {
            status_notice_post(connection_error ? STATUS_RECOVERY : STATUS_ERROR, error);
        }
    }
discard:
    free(body->data);
    body->data = NULL;
    body->size = body->capacity = 0;
    return 0;
}

static cJSON *json_request(CURL *curl, const char *url, char *error, size_t cap)
{
    MEMORY_SCOPE(MEM_JSON);
    Body body = { .limit = MAX_RESPONSE };
    if (!request(curl, url, &body, error, cap, NULL)) return NULL;
    cJSON *json = body.data ? cJSON_ParseWithLength((const char *)body.data, body.size) : NULL;
    free(body.data);
    if (!json) {
        debug_error(DEBUG_STEAM, "Invalid JSON response");
        if (error && !cancelled(progress_data, 0, 0, 0, 0)) {
            snprintf(error, cap, tr(TEXT_STEAM_INVALID));
            status_notice_post(STATUS_ERROR, error);
        }
    }
    return json;
}

static int compare_friends(const void *a, const void *b)
{
    const Friend *x = a, *y = b;
    if (x->playing != y->playing) return y->playing - x->playing;
    int names = strcasecmp(x->name, y->name);
    return names ? names : strcmp(x->id, y->id);
}

static int load_roster(CURL *curl, const Config *config, Friend *friends, char *error, size_t cap)
{
    char url[2110];
    if (!friend_list.valid || strcmp(config->key, friend_list.account.key) ||
        strcmp(config->id, friend_list.account.id) || SDL_TICKS_PASSED(SDL_GetTicks(), friend_list.expires)) {
        snprintf(url, sizeof(url), HOST "GetFriendList/v1/?key=%s&steamid=%s&relationship=friend",
            config->key, config->id);
        cJSON *json = json_request(curl, url, error, cap);
        if (!json) return -1;
        cJSON *list = cJSON_GetObjectItem(cJSON_GetObjectItem(json, "friendslist"), "friends");
        if (!cJSON_IsArray(list)) {
            cJSON_Delete(json);
            snprintf(error, cap, tr(TEXT_LIST_PRIVACY));
            return -1;
        }
        friend_list.count = 0;
        for (cJSON *item = list->child; item && friend_list.count < MAX_FRIENDS; item = item->next) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "steamid"));
            if (digits(id, 17, 0)) memcpy(friend_list.ids[friend_list.count++], id, 18);
        }
        cJSON_Delete(json);
        friend_list.account = *config;
        friend_list.valid = 1;
        friend_list.expires = SDL_GetTicks() + STEAM_METADATA_REFRESH_SECONDS * 1000u;
    }

    int ids_count = friend_list.count, found = 0;
    for (int start = 0; start < ids_count; start += 100) {
        int pos = snprintf(url, sizeof(url), HOST "GetPlayerSummaries/v2/?key=%s&steamids=", config->key);
        for (int i = start; i < ids_count && i < start + 100; ++i)
            pos += snprintf(url + pos, sizeof(url) - pos, "%s%s", i == start ? "" : ",", friend_list.ids[i]);
        cJSON *json = json_request(curl, url, error, cap);
        if (!json) return -1;
        cJSON *list = cJSON_GetObjectItem(cJSON_GetObjectItem(json, "response"), "players");
        if (!cJSON_IsArray(list)) {
            cJSON_Delete(json);
            snprintf(error, cap, tr(TEXT_LIST_MISSING));
            return -1;
        }
        for (cJSON *item = list->child; item && found < MAX_FRIENDS; item = item->next) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "steamid"));
            if (!digits(id, 17, 0)) continue;
            int state = cJSON_GetObjectItem(item, "personastate") ?
                cJSON_GetObjectItem(item, "personastate")->valueint : 0;
            const char *game = cJSON_GetStringValue(cJSON_GetObjectItem(item, "gameextrainfo"));
            const char *game_id = cJSON_GetStringValue(cJSON_GetObjectItem(item, "gameid"));
            int playing = (game && *game) || (game_id && *game_id);
            if (state <= 0 && !playing) continue;
            Friend *f = &friends[found++];
            memset(f, 0, sizeof(*f));
            f->state = state;
            f->playing = playing;
            copy_text(f->game_id, sizeof(f->game_id), game_id);
            memcpy(f->id, id, 18);
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(item, "personaname"));
            copy_text(f->name, sizeof(f->name), name && *name ? name : tr(TEXT_STEAM_USER));
            copy_text(f->game, sizeof(f->game), game);
            copy_text(f->avatar, sizeof(f->avatar), cJSON_GetStringValue(cJSON_GetObjectItem(item, "avatar")));
        }
        cJSON_Delete(json);
    }
    qsort(friends, found, sizeof(*friends), compare_friends);
    return found;
}

int steam_load(CURL *curl, const Config *config, Friend *friends, char *error, size_t cap)
{
    transport_error = 0;
    int count = load_roster(curl, config, friends, error, cap);
    return count < 0 && transport_error ? STEAM_LINK_ERROR : count;
}

int steam_avatar(CURL *curl, const char *url, Body *body)
{
    static const char *prefixes[] = {
        "https://avatars.steamstatic.com/", "https://avatars.akamai.steamstatic.com/",
        "https://avatars.fastly.steamstatic.com/", "https://steamcdn-a.akamaihd.net/",
        achievement_fastly
    };
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(*prefixes); ++i) {
        if (strncmp(url, prefixes[i], strlen(prefixes[i]))) continue;
        body->limit = AVATAR_BYTES;
        char alternate[200];
        int loaded = 0;
        for (unsigned mirror = 0; !loaded && mirror < SDL_arraysize(achievement_mirrors); ++mirror)
            if (achievement_alternate(url, achievement_mirrors[mirror], alternate, sizeof(alternate)))
                loaded = request(curl, alternate, body, NULL, 0, NULL);
        if (!loaded && !request(curl, url, body, NULL, 0, NULL)) return 0;
        if (body->capacity > body->size + 1) {
            unsigned char *buffer = realloc(body->data, body->size + 1);
            if (buffer) {
                body->data = buffer;
                body->capacity = body->size + 1;
            }
        }
        return 1;
    }
    return 0;
}

typedef struct {
    curl_write_callback writer;
    void *target;
    long status;
} UpdateTransfer;

static size_t update_header(char *data, size_t size, size_t count, void *state)
{
    UpdateTransfer *transfer = state;
    size_t bytes = size * count;
    if (bytes >= 12 && !memcmp(data, "HTTP/", 5)) {
        const char *space = memchr(data, ' ', bytes);
        if (space && data + bytes - space >= 4 &&
            isdigit((unsigned char)space[1]) && isdigit((unsigned char)space[2]) &&
            isdigit((unsigned char)space[3]))
            transfer->status = (space[1] - '0') * 100 + (space[2] - '0') * 10 + space[3] - '0';
    }
    return bytes;
}

static size_t update_write(char *data, size_t size, size_t count, void *state)
{
    UpdateTransfer *transfer = state;
    return transfer->status == 200 ? transfer->writer(data, size, count, transfer->target) : size * count;
}

static int external_https(const char *url, const char *cert, curl_write_callback writer, void *target, int community)
{
    MEMORY_SCOPE(MEM_HTTPS);
    char address[2048];
    if (SDL_strlcpy(address, url, sizeof(address)) >= sizeof(address)) return 0;
    CURL *curl = curl_easy_init();
    if (!curl) return 0;
    CURLM *pool = NULL;
    UpdateTransfer transfer = { .writer = writer, .target = target };
    char details[CURL_ERROR_SIZE] = "";
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(curl, CURLOPT_CAINFO, cert);
    curl_easy_setopt(curl, CURLOPT_CAPATH, NULL);
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Steam-Panel-PSP-Updater/1.0");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, community ? 4500L : 12000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, community ? 6000L : 180000L);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, update_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, update_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, details);
    int ok = 0;
    for (int redirects = 0; redirects < 5; ++redirects) {
        if (strncmp(address, "https://", 8) || cancelled(progress_data, 0, 0, 0, 0)) break;
        const char *host_start = address + 8;
        const char *path = strchr(host_start, '/');
        char host[48], entry[72];
        if (!path || sizeof(host) <= (size_t)(path - host_start)) break;
        snprintf(host, sizeof(host), "%.*s", (int)(path - host_start), host_start);
        if (community ? (strcmp(host, "steamcommunity.com") &&
            strcmp(host, "community.akamai.steamstatic.com") && strcmp(host, "community.fastly.steamstatic.com") &&
            strcmp(host, "cdn.akamai.steamstatic.com") && strcmp(host, "cdn.fastly.steamstatic.com") &&
            strcmp(host, "shared.akamai.steamstatic.com") && strcmp(host, "shared.fastly.steamstatic.com") &&
            strcmp(host, "cdn.cloudflare.steamstatic.com") && strcmp(host, "shared.cloudflare.steamstatic.com")) :
            (strcmp(host, "api.github.com") && strcmp(host, "github.com") &&
            strcmp(host, "release-assets.githubusercontent.com") &&
            strcmp(host, "objects.githubusercontent.com"))) break;
        Uint32 started = SDL_GetTicks();
        int slot = resolve_host(host, 0, entry, sizeof(entry));
        Uint32 resolved = SDL_GetTicks();
        if (slot < 0) {
            diagnostic_log_event("update DNS failed host=%s ms=%u", host, (unsigned)(resolved - started));
            break;
        }
        struct curl_slist *resolve = curl_slist_append(NULL, entry);
        if (!resolve) break;
        curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve);
        curl_easy_setopt(curl, CURLOPT_URL, address);
        transfer.status = 0;
        details[0] = 0;
        CURLcode code = perform_request(curl, &pool, community ? 6000 : 180000);
        curl_off_t tcp = 0, tls_ready = 0, first_byte = 0;
        long os_error = 0, verify = 0;
        curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME_T, &tcp);
        curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME_T, &tls_ready);
        curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME_T, &first_byte);
        curl_easy_getinfo(curl, CURLINFO_OS_ERRNO, &os_error);
        curl_easy_getinfo(curl, CURLINFO_SSL_VERIFYRESULT, &verify);
        curl_easy_setopt(curl, CURLOPT_RESOLVE, NULL);
        curl_slist_free_all(resolve);
        const unsigned char *ip = (const unsigned char *)&dns[slot].address.s_addr;
        diagnostic_log_event("%s HTTPS host=%s ip=%u.%u.%u.%u http=%ld curl=%d dns_ms=%u elapsed_ms=%u tcp_us=%u tls_us=%u ttfb_us=%u",
            community ? "profile" : "update", host, (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2], (unsigned)ip[3],
            transfer.status, (int)code, (unsigned)(resolved - started), (unsigned)(SDL_GetTicks() - resolved),
            (unsigned)tcp, (unsigned)(tls_ready > tcp ? tls_ready - tcp : 0), (unsigned)first_byte);
        if (code != CURLE_OK)
            diagnostic_log_event("update HTTPS failure host=%s errno=%ld tls_verify=%ld", host, os_error, verify);
        if (code == CURLE_SSL_CACERT_BADFILE || code == CURLE_PEER_FAILED_VERIFICATION)
            diagnostic_log_event("update TLS detail=%.*s", 128, details[0] ? details : curl_easy_strerror(code));
        if (code != CURLE_OK) break;
        if (transfer.status == 200) { ok = 1; break; }
        char *next = NULL;
        curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &next);
        if (!next || SDL_strlcpy(address, next, sizeof(address)) >= sizeof(address)) break;
    }
    curl_easy_cleanup(curl);
    if (pool) curl_multi_cleanup(pool);
    return ok;
}

int steam_update_https(const char *url, const char *cert, curl_write_callback writer, void *target)
{
    return external_https(url, cert, writer, target, 0);
}

int steam_community_https(const char *url, const char *cert, curl_write_callback writer, void *target)
{
    return external_https(url, cert, writer, target, 1);
}

int steam_profile_stage(CURL *curl, const Config *config, SteamProfile *out, int stage)
{
    char url[260];
    static const char *routes[] = { HOST "GetPlayerSummaries/v2/?key=%s&steamids=%s",
        "https://" STEAM_HOST "/IPlayerService/GetSteamLevel/v1/?key=%s&steamid=%s",
        "https://" STEAM_HOST "/IPlayerService/GetOwnedGames/v1/?key=%s&steamid=%s&include_appinfo=1",
        "https://" STEAM_HOST "/IPlayerService/GetBadges/v1/?key=%s&steamid=%s" };
    if (stage < 0 || stage >= (int)SDL_arraysize(routes)) return 0;
    snprintf(url, sizeof(url), routes[stage], config->key, config->id);
    cJSON *json = json_request(curl, url, NULL, 0);
    if (!json) return 0;
    cJSON *response = cJSON_GetObjectItemCaseSensitive(json, "response");
    if (stage == 0) {
        cJSON *player = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(response, "players"), 0);
        copy_text(out->player.name, sizeof(out->player.name), cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(player, "personaname")));
        copy_text(out->player.game, sizeof(out->player.game), cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(player, "gameextrainfo")));
        const char *country = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(player, "loccountrycode"));
        if (country && strlen(country) == 2 && !out->location[0])
            copy_text(out->location, sizeof(out->location), country);
        copy_text(out->player.avatar, sizeof(out->player.avatar), cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(player, "avatar")));
        copy_text(out->avatar_medium, sizeof(out->avatar_medium),
            cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(player, "avatarmedium")));
    } else if (stage == 1) {
        cJSON *level = cJSON_GetObjectItemCaseSensitive(response, "player_level");
        if (cJSON_IsNumber(level)) out->level = level->valueint;
    } else if (stage == 2) {
        cJSON *count = cJSON_GetObjectItemCaseSensitive(response, "game_count");
        if (cJSON_IsNumber(count)) out->games = count->valueint;
        cJSON *game;
        cJSON_ArrayForEach(game, cJSON_GetObjectItemCaseSensitive(response, "games")) {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(game, "name"));
            cJSON *time = cJSON_GetObjectItemCaseSensitive(game, "playtime_forever");
            if (!name || !cJSON_IsNumber(time) || time->valueint <= 0) continue;
            unsigned minutes = (unsigned)time->valueint;
            for (int i = 0; i < PROFILE_GAMES; ++i) {
                if (minutes <= out->top[i].minutes) continue;
                memmove(out->top + i + 1, out->top + i, (PROFILE_GAMES - i - 1) * sizeof(*out->top));
                out->top[i].minutes = minutes;
                copy_text(out->top[i].name, sizeof(out->top[i].name), name);
                break;
            }
        }
    } else {
        cJSON *badges = cJSON_GetObjectItemCaseSensitive(response, "badges");
        if (cJSON_IsArray(badges)) out->badges = cJSON_GetArraySize(badges);
    }
    cJSON_Delete(json);
    return 1;
}

int steam_achievement_games(CURL *curl, const Config *config, AchievementGame *games)
{
    char url[220];
    snprintf(url, sizeof(url), "https://" STEAM_HOST "/IPlayerService/GetRecentlyPlayedGames/v1/"
        "?key=%s&steamid=%s&count=%d", config->key, config->id, ACHIEVEMENT_GAMES);
    cJSON *json = json_request(curl, url, NULL, 0);
    cJSON *result = cJSON_GetObjectItemCaseSensitive(json, "response");
    cJSON *list = cJSON_GetObjectItemCaseSensitive(result, "games");
    if (!cJSON_IsArray(list)) {
        int empty = cJSON_IsObject(result) &&
            cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(result, "total_count")) &&
            cJSON_GetObjectItemCaseSensitive(result, "total_count")->valueint == 0;
        cJSON_Delete(json);
        return empty ? 0 : -1;
    }
    int count = 0;
    for (cJSON *item = list->child; item && count < ACHIEVEMENT_GAMES; item = item->next) {
        cJSON *app = cJSON_GetObjectItemCaseSensitive(item, "appid");
        if (!cJSON_IsNumber(app) || app->valuedouble < 1 || app->valuedouble > 4294967295.0) continue;
        games[count].app = (unsigned)app->valuedouble;
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "name"));
        if (name && *name) copy_text(games[count].name, sizeof(games[count].name), name);
        else snprintf(games[count].name, sizeof(games[count].name), "Steam App %u", games[count].app);
        ++count;
    }
    cJSON_Delete(json);
    return count;
}

static void set_achievement_icon(SteamAchievement *entry, const char *url)
{
    const char *file = url ? strrchr(url, '/') : NULL;
    if (!file || strlen(++file) < 44 || strlen(file) > 45) return;
    for (int i = 0; i < 40; ++i) if (!isxdigit((unsigned char)file[i])) return;
    if (strcmp(file+40, ".jpg") && strcmp(file+40, ".jpeg") && strcmp(file+40, ".png")) return;
    snprintf(entry->icon, sizeof(entry->icon),
        "https://shared.fastly.steamstatic.com/community_assets/images/apps/%u/%s", entry->app, file);
}

static void log_achievement_rejection(unsigned app, long http, const cJSON *json, const Config *config)
{
    const cJSON *stats = cJSON_GetObjectItemCaseSensitive(json, "playerstats");
    const char *reason = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(stats, "error"));
    if (!reason) reason = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "error"));
    // Log only Steam's error field, with account identifiers and credentials excluded.
    if (reason) {
        for (const char *p = reason; *p; ++p) {
            if ((config->key[0] && !strncasecmp(p, config->key, strlen(config->key))) ||
                (config->id[0] && !strncmp(p, config->id, strlen(config->id)))) {
                reason = "redacted";
                break;
            }
        }
    }
    char safe_reason[115];
    copy_text(safe_reason, sizeof(safe_reason), reason && *reason ? reason : "no Steam error message");
    diagnostic_log_event("achievement skipped appid=%u http=%ld reason=%s", app, http, safe_reason);
}

static cJSON *achievement_player_stats(CURL *curl, const Config *config, unsigned app, const char *lang)
{
    static Config account;
    static struct {
        unsigned app;
        Uint64 until;
    } denied[ACHIEVEMENT_GAMES];
    if (strcmp(account.id, config->id) || strcmp(account.key, config->key)) {
        account = *config;
        memset(denied, 0, sizeof(denied));
    }
    Uint64 now = SDL_GetTicks64();
    int replace = 0;
    for (int i = 0; i < (int)SDL_arraysize(denied); ++i) {
        if (denied[i].app == app && denied[i].until > now) return NULL;
        if (denied[i].until < denied[replace].until) replace = i;
    }
    char url[250];
    snprintf(url, sizeof(url), "https://" STEAM_HOST "/ISteamUserStats/GetPlayerAchievements/v1/"
        "?key=%s&steamid=%s&appid=%u&l=%s", config->key, config->id, app, lang);
    Body body = { .limit = MAX_RESPONSE };
    long http;
    int success = request(curl, url, &body, NULL, 0, &http);
    cJSON *json = body.data ? cJSON_ParseWithLength((const char *)body.data, body.size) : NULL;
    free(body.data);
    if (success && cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(json, "playerstats"), "achievements"))) return json;
    if (http == 400) {
        denied[replace].app = app;
        denied[replace].until = SDL_GetTicks64() + 10 * 60 * 1000;
    }
    if (http == 400 || success) log_achievement_rejection(app, http, json, config);
    cJSON_Delete(json);
    return NULL;
}

int steam_achievement_game(CURL *curl, const Config *config, const AchievementGame *game,
    SteamAchievement *entries, int *count, const SteamAchievement *cached, int cached_count)
{
    const char *languages[] = { "english", "czech", "russian", "japanese" };
    const char *lang = languages[get_language()];
    cJSON *json = achievement_player_stats(curl, config, game->app, lang);
    if (!json) return 0;
    cJSON *list = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(json, "playerstats"), "achievements");
    for (cJSON *item = list->child; item; item = item->next) {
        cJSON *earned = cJSON_GetObjectItemCaseSensitive(item, "achieved");
        cJSON *time = cJSON_GetObjectItemCaseSensitive(item, "unlocktime");
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "apiname"));
        if ((!cJSON_IsNumber(earned) || earned->valueint != 1) || !cJSON_IsNumber(time) ||
            time->valuedouble < 1 || time->valuedouble > 4294967295.0 || !id || strlen(id) >= sizeof(entries[0].id)) continue;
        unsigned unlocked = (unsigned)time->valuedouble;
        int pos = 0;
        while (pos < *count && entries[pos].unlocked >= unlocked) ++pos;
        if (pos == ACHIEVEMENT_MAX) continue;
        if (*count < ACHIEVEMENT_MAX) ++*count;
        memmove(entries + pos + 1, entries + pos, (*count - pos - 1) * sizeof(*entries));
        SteamAchievement *entry = &entries[pos];
        memset(entry, 0, sizeof(*entry));
        entry->app = game->app;
        entry->unlocked = unlocked;
        copy_text(entry->id, sizeof(entry->id), id);
        copy_text(entry->text.game, sizeof(entry->text.game), game->name);
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "name"));
        copy_text(entry->text.title, sizeof(entry->text.title), name && *name ? name : id);
        for (int i = 0; i < cached_count; ++i) {
            if (cached[i].app != game->app || strcmp(cached[i].id, id)) continue;
            copy_text(entry->icon, sizeof(entry->icon), cached[i].icon);
            if (!name || !*name) copy_text(entry->text.title, sizeof(entry->text.title), cached[i].text.title);
            break;
        }
    }
    cJSON_Delete(json);
    int need_schema = 0;
    for (int i = 0; i < *count; ++i)
        if (entries[i].app == game->app && !entries[i].icon[0]) { need_schema = 1; break; }
    if (!need_schema) return 1;
    char url[250];
    snprintf(url, sizeof(url), "https://" STEAM_HOST "/ISteamUserStats/GetSchemaForGame/v2/"
        "?key=%s&appid=%u&l=%s", config->key, game->app, lang);
    json = json_request(curl, url, NULL, 0);
    cJSON *schema = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(json, "game"), "availableGameStats"), "achievements");
    for (cJSON *item = cJSON_IsArray(schema) ? schema->child : NULL; item; item = item->next) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "name"));
        if (!id) continue;
        for (int i = 0; i < *count; ++i) {
            SteamAchievement *entry = &entries[i];
            if (entry->app != game->app || strcmp(entry->id, id)) continue;
            const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "displayName"));
            if (title && *title) copy_text(entry->text.title, sizeof(entry->text.title), title);
            set_achievement_icon(entry, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "icon")));
        }
    }
    cJSON_Delete(json);
    return 1;
}
