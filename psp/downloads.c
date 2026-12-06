#include "image_store.h"
#include "downloads.h"
#include "debug_info.h"
#include "locale.h"
#include "status_notice.h"
#include "diagnostic_log.h"
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psprtc.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOWNLOAD_PORT 47821
enum { BRIDGE_RETRY_MS = 220, BRIDGE_READY_MS = 350, BRIDGE_MISSES = 3, BRIDGE_STANDBY_MISSES = 5 };

int bridge_online(Network *net)
{
    return !panel_update_busy(&net->update) && !SDL_AtomicGet(&net->saver) && network_online(net);
}

int bridge_parse_address(const char *code, struct sockaddr_in *address)
{
    unsigned char ip[4];
    for (int i = 0; i < 4; ++i) {
        char digits[] = {code[2 * i], code[2 * i + 1], 0};
        ip[i] = (unsigned char)strtoul(digits, NULL, 16);
    }
    if (!(ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
        (ip[0] == 192 && ip[1] == 168) || (ip[0] == 169 && ip[1] == 254))) return 0;
    memset(address, 0, sizeof(*address));
    address->sin_family = AF_INET;
    address->sin_port = htons(DOWNLOAD_PORT);
    memcpy(&address->sin_addr.s_addr, ip, sizeof(ip));
    return 1;
}

int download_code_valid(const char *code)
{
    if (strlen(code) != 32) return 0;
    for (int i = 0; i < 32; ++i)
        if (!isxdigit((unsigned char)code[i])) return 0;
    struct sockaddr_in address;
    return bridge_parse_address(code, &address);
}

static int discover(Network *net, char *code)
{
    if (!bridge_online(net)) return PAIR_NONE;
    int sock = sceNetInetSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return PAIR_NONE;
    int on = 1;
    if (sceNetInetSetsockopt(sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)) < 0) {
        sceNetInetClose(sock);
        return PAIR_NONE;
    }
    struct sockaddr_in target = {0};
    target.sin_family = AF_INET;
    target.sin_port = htons(DOWNLOAD_PORT);
    union SceNetApctlInfo ip = {0}, mask = {0};
    unsigned long directed = INADDR_BROADCAST;
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &ip) >= 0 &&
        sceNetApctlGetInfo(PSP_NET_APCTL_INFO_SUBNETMASK, &mask) >= 0)
        directed = inet_addr(ip.ip) | ~inet_addr(mask.subNetMask);
    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    char query[32];
    int length = snprintf(query, sizeof(query), "SPDPAIR1 %016llx", (unsigned long long)tick);
    Uint32 start = SDL_GetTicks(), next_send = start;
    int result = PAIR_NONE;
    do {
        Uint32 now = SDL_GetTicks();
        if (SDL_TICKS_PASSED(now, next_send)) {
            target.sin_addr.s_addr = INADDR_BROADCAST;
            int sent = (int)sceNetInetSendto(sock, query, length, MSG_DONTWAIT,
                (struct sockaddr *)&target, sizeof(target));
            if (sent > 0) debug_traffic(0, sent);
            if (directed != INADDR_BROADCAST) {
                target.sin_addr.s_addr = directed;
                sent = (int)sceNetInetSendto(sock, query, length, MSG_DONTWAIT,
                    (struct sockaddr *)&target, sizeof(target));
                if (sent > 0) debug_traffic(0, sent);
            }
            next_send = now + 330;
        }
        char reply[64];
        struct sockaddr_in peer = {0};
        socklen_t address_size = sizeof(peer);
        int size = (int)sceNetInetRecvfrom(sock, reply, sizeof(reply), MSG_DONTWAIT,
            (struct sockaddr *)&peer, &address_size);
        if (size > 0) debug_traffic(size, 0);
        if (size == length + 25 && peer.sin_family == AF_INET && peer.sin_port == htons(DOWNLOAD_PORT) &&
            !memcmp(reply, query, length) && reply[length] == ' ') {
            const unsigned char *a = (const unsigned char *)&peer.sin_addr.s_addr;
            char found[33];
            snprintf(found, sizeof(found), "%02x%02x%02x%02x%.*s",
                a[0], a[1], a[2], a[3], 24, reply + length + 1);
            if (download_code_valid(found)) {
                if (result == PAIR_SUCCESS && strcmp(code + 8, found + 8)) {
                    result = PAIR_MULTIPLE;
                    break;
                }
                if (result != PAIR_SUCCESS) memcpy(code, found, sizeof(found));
                result = PAIR_SUCCESS;
            }
        }
        SDL_Delay(25);
    } while (bridge_online(net) && SDL_GetTicks() - start < 1550);
    sceNetInetClose(sock);
    if (result == PAIR_NONE) debug_error(DEBUG_BRIDGE, "No reply to auto-pair broadcast");
    if (result == PAIR_MULTIPLE) debug_error(DEBUG_BRIDGE, "Multiple bridges replied to auto-pair");
    return result;
}

typedef struct {
    const char *error;
    int socket_error, receive_error, attempts, sent, received, resent;
    Uint32 wait;
} BridgePoll;

static int exchange(Network *net, const char *code, const char *request, size_t length, char *reply, size_t cap,
    Uint32 timeout, BridgePoll *poll)
{
    struct sockaddr_in address;
    if (!bridge_online(net)) {
        if (poll) poll->error = "wifi_unavailable";
        return -1;
    }
    if (!bridge_parse_address(code, &address)) {
        if (poll) poll->error = "invalid_address";
        return -1;
    }
    int sock = sceNetInetSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        if (poll) {
            poll->error = "socket_open";
            poll->socket_error = sceNetInetGetErrno();
        }
        return -1;
    }
    int size = -1;
    int sent = -1;
    if (sceNetInetConnect(sock, (struct sockaddr *)&address, sizeof(address)) >= 0) {
        sent = (int)sceNetInetSend(sock, request, length, MSG_DONTWAIT);
        if (poll) {
            poll->sent = sent;
            if (sent < 0) {
                poll->error = "send";
                poll->socket_error = sceNetInetGetErrno();
            } else if ((size_t)sent != length) poll->error = "short_send";
        }
    } else if (poll) {
        poll->error = "udp_connect";
        poll->socket_error = sceNetInetGetErrno();
    }
    if (sent > 0) debug_traffic(0, sent);
    if (sent >= 0 && (size_t)sent == length) {
        Uint32 started = SDL_GetTicks();
        int retry = poll != NULL;
        while (bridge_online(net) && SDL_GetTicks() - started < timeout) {
            size = (int)sceNetInetRecv(sock, reply, cap - 1, MSG_DONTWAIT);
            if (poll) ++poll->attempts;
            if (size >= 0) break;
            if (poll) {
                int result = sceNetInetGetErrno();
                poll->socket_error = result;
                if (result && result != EAGAIN && result != EWOULDBLOCK)
                    poll->receive_error = result;
            }
            if (retry && SDL_GetTicks() - started >= BRIDGE_RETRY_MS) {
                retry = 0;
                poll->resent = (int)sceNetInetSend(sock, request, length, MSG_DONTWAIT);
                if (poll->resent > 0) debug_traffic(0, poll->resent);
            }
            SDL_Delay(20);
        }
        if (poll) {
            poll->wait = SDL_GetTicks() - started;
            poll->received = size;
            if (size < 0) poll->error = bridge_online(net) ? "reply_timeout" : "wifi_lost";
            else if (!size) poll->error = "empty_reply";
            else poll->socket_error = poll->receive_error = 0;
        }
        if (size >= 0) reply[size] = 0;
        if (size > 0) debug_traffic(size, 0);
    }
    sceNetInetClose(sock);
    return size;
}

static void fetch(Network *net, const char *code, DownloadStatus *status, BridgePoll *poll)
{
    char request[29] = "SPD1 ";
    for (int i = 0; i < 24; ++i) request[5 + i] = (char)tolower((unsigned char)code[8 + i]);
    char reply[480];
    int size = exchange(net, code, request, sizeof(request), reply, sizeof(reply), 650, poll);
    if (size <= 0) {
        debug_error(DEBUG_BRIDGE, "No UDP reply for download status");
        return;
    }
    char *title = strchr(reply, '\n');
    DownloadStatus value = {0};
    if (title && sscanf(reply, "SPD1 %3d %5d %1d %9d %6d", &value.state, &value.progress,
        &value.estimated, &value.kbps, &value.remaining) == 5 &&
        value.state >= 0 && value.state <= 2 && value.progress >= -1 &&
        value.progress <= 1000 && value.kbps >= 0 && value.remaining >= 0 &&
        strlen(title + 1) < sizeof(value.name)) {
        snprintf(value.name, sizeof(value.name), "%s", title + 1);
        *status = value;
    } else {
        poll->error = "invalid_status_reply";
        debug_error(DEBUG_BRIDGE, "Invalid UDP download status");
    }
}

static int fetch_achievement_page(Network *net, const char *code, int page, int *version, int *count, Achievement *items)
{
    char request[32] = "SPDA1 ";
    for (int i = 0; i < 24; ++i) request[6+i] = (char)tolower((unsigned char)code[8+i]);
    request[30] = ' ';
    request[31] = (char)('0'+page);
    char reply[1120];
    if (exchange(net, code, request, sizeof(request), reply, sizeof(reply), 260, NULL) <= 0) return 0;
    char *line = strchr(reply, '\n');
    int revision, actual_page, total;
    if (!line || sscanf(reply, "SPDA1 %10d %1d %2d", &revision, &actual_page, &total) != 3 ||
        actual_page != page || total < 0 || total > ACHIEVEMENT_MAX ||
        (page != 0 && (revision != *version || total != *count))) return 0;
    *version = revision;
    *count = total;
    ++line;
    for (int i = page*5; i < total && i < page*5 + 5; ++i) {
        char *end = strchr(line, '\n');
        if (!end) return 0;
        *end = 0;
        char *tab = strchr(line, '\t');
        if (!tab || tab-line > 100 || strlen(tab+1) > 100) return 0;
        *tab = 0;
        snprintf(items[i].title, sizeof(items[i].title), "%s", line);
        snprintf(items[i].game, sizeof(items[i].game), "%s", tab+1);
        line = end+1;
    }
    return 1;
}

void bridge_icon_key(const Achievement *entry, char key[220])
{
    snprintf(key, 220, "%u:%s%s", (unsigned)strlen(entry->game), entry->game, entry->title);
}

static int fetch_achievement_icon(Network *net, const char *code, int revision, int index, unsigned char *pixels)
{
    char request[48] = "SPDI1 ";
    for (int i = 0; i < 24; ++i) request[6+i] = (char)tolower((unsigned char)code[8+i]);
    int length = 30 + snprintf(request+30, sizeof(request)-30, " %d %d", revision, index);
    char reply[ACHIEVEMENT_ICON_BYTES+40], header[40];
    int size = exchange(net, code, request, length, reply, sizeof(reply), 100, NULL);
    int prefix = snprintf(header, sizeof(header), "SPDI1 %d %d\n", revision, index);
    if (size < prefix || memcmp(reply, header, prefix)) return 0;
    if (size == prefix) return -1;
    if (size != prefix + ACHIEVEMENT_ICON_BYTES) return 0;
    memcpy(pixels, reply + prefix, ACHIEVEMENT_ICON_BYTES);
    return 1;
}

static void publish_achievements(Downloads *data, Achievement *entries, int count)
{
    static AchievementIcon retained[ACHIEVEMENT_MAX];
    int changed = count != data->achievement_count;
    for (int i = 0; i < count && !changed; ++i)
        changed = strcmp(data->achievements[i].title, entries[i].title) ||
            strcmp(data->achievements[i].game, entries[i].game);
    if (!changed) return;
    memset(retained, 0, count * sizeof(*retained));
    unsigned used = 0;
    for (int i = 0; i < count; ++i) {
        for (int j = 0; j < data->achievement_count; ++j) {
            if ((used & (1u << j)) || !data->icons[j].image_id ||
                strcmp(entries[i].title, data->achievements[j].title) ||
                strcmp(entries[i].game, data->achievements[j].game)) continue;
            retained[i] = data->icons[j];
            used |= 1u << j;
            break;
        }
    }
    memcpy(data->achievements, entries, count * sizeof(*entries));
    data->achievement_count = count;
    memcpy(data->icons, retained, count * sizeof(*retained));
    data->icon_generation++;
}

int download_run(void *data)
{
    Downloads *downloads = data;
    Network *net = downloads->net;
    int previous_revision = -1, recovering = 0, connected = 0;
    Uint32 next_achievements = SDL_GetTicks();
    Uint32 last_poll_log = 0;
    int previous_online = -1, failed_polls = 0, standby = 0;
    Uint32 online_since = 0;
    int achievement_page = 0, achievement_version = 0, achievement_count = 0;
    int icon_revision = 0, next_icon = 0;
    Achievement pending[ACHIEVEMENT_MAX];
    while (!SDL_AtomicGet(&downloads->net->stop)) {
        if (panel_update_busy(&net->update)) {
            SDL_Delay(100);
            continue;
        }
        SDL_LockMutex(downloads->lock);
        int enabled = downloads->bridge_enabled && downloads->enabled;
        int revision = downloads->revision, pairing = downloads->bridge_enabled ? downloads->pairing : 0;
        char code[33];
        memcpy(code, downloads->code, sizeof(code));
        SDL_UnlockMutex(downloads->lock);
        DownloadStatus status = {0};
        status.state = -1;
        Uint32 started = SDL_GetTicks();
        if (revision != previous_revision) {
            recovering = connected = 0;
            previous_online = -1;
            failed_polls = standby = 0;
            achievement_page = 0;
            icon_revision = 0;
            next_icon = 0;
            next_achievements = started;
            previous_revision = revision;
        }
        int online = bridge_online(net);
        if (online && previous_online != 1) online_since = started;
        if (online != previous_online && enabled && (code[0] || pairing == PAIR_WAITING)) {
            diagnostic_log_event("bridge network ready=%d wifi=%d saver=%d",
                online, network_online(downloads->net), SDL_AtomicGet(&downloads->net->saver));
        }
        previous_online = online;
        if (!online) connected = recovering = failed_polls = 0;
        int ready = online && started - online_since >= BRIDGE_READY_MS;
        int held_status = 0;
        if (ready && pairing == PAIR_WAITING) {
            int result = discover(net, code);
            if (panel_update_busy(&net->update)) continue;
            diagnostic_log_event("bridge pairing result=%d ms=%u", result,
                (unsigned)(SDL_GetTicks() - started));
            SDL_LockMutex(downloads->lock);
            if (revision == downloads->revision && downloads->pairing == PAIR_WAITING) {
                if (result == PAIR_SUCCESS) memcpy(downloads->paired_code, code, sizeof(code));
                downloads->pairing = result;
            }
            SDL_UnlockMutex(downloads->lock);
        } else if (ready && enabled && code[0] && !standby) {
            BridgePoll poll = { .sent = -1, .received = -1 };
            fetch(net, code, &status, &poll);
            if (panel_update_busy(&net->update)) continue;
            Uint32 elapsed = SDL_GetTicks() - started;
            if (status.state < 0) {
                ++failed_polls;
                diagnostic_log_event("bridge fail=%s streak=%d wifi=%d sent=%d retry=%d recv=%d tries=%d errno=%d recv_errno=%d wait=%ums total=%ums",
                    poll.error ? poll.error : "unknown", failed_polls, network_online(downloads->net),
                    poll.sent, poll.resent, poll.received, poll.attempts, poll.socket_error, poll.receive_error,
                    (unsigned)poll.wait, (unsigned)elapsed);
            } else if (failed_polls || poll.resent) {
                diagnostic_log_event("bridge recovered after=%d retry=%d total=%ums recv=%d",
                    failed_polls, poll.resent, (unsigned)elapsed, poll.received);
                failed_polls = 0;
            }
            if (!last_poll_log || (status.state >= 0) != connected ||
                started - last_poll_log >= (elapsed >= 100 ? 3000u : 10000u)) {
                diagnostic_log_event("bridge poll state=%d ms=%u", status.state, (unsigned)elapsed);
                last_poll_log = started;
            }
            if (!bridge_online(net)) {
                status.state = -1;
            } else if (status.state < 0) {
                held_status = connected && failed_polls < BRIDGE_MISSES;
                if (failed_polls >= BRIDGE_MISSES && !recovering) {
                    connected = 0;
                    recovering = 1;
                    status_notice_post(STATUS_RECOVERY, tr(TEXT_BRIDGE_RETRY));
                }
                if (failed_polls == BRIDGE_STANDBY_MISSES) {
                    standby = 1;
                    diagnostic_log_event("bridge standby after=%d", failed_polls);
                    status_notice_post(STATUS_ERROR, tr(TEXT_BRIDGE_STANDBY));
                }
            }
        }
        if (panel_update_busy(&net->update)) continue;
        if (standby) status.state = DOWNLOAD_STANDBY;
        SDL_LockMutex(downloads->lock);
        int current = revision == downloads->revision;
        if (current && !held_status) downloads->status = status;
        SDL_UnlockMutex(downloads->lock);
        if (current && status.state >= 0) {
            if (!connected) status_notice_resolved(tr(TEXT_BRIDGE_RETRY), tr(TEXT_BRIDGE_CONNECTED));
            connected = 1;
            recovering = 0;
        }
        if (status.state == 0 && SDL_TICKS_PASSED(started, next_achievements) && bridge_online(net)) {
            if (fetch_achievement_page(net, code, achievement_page, &achievement_version, &achievement_count, pending)) {
                if (++achievement_page * 5 >= achievement_count) {
                    SDL_LockMutex(downloads->lock);
                    if (revision == downloads->revision) {
                        publish_achievements(downloads, pending, achievement_count);
                        icon_revision = achievement_version;
                        next_icon = 0;
                    }
                    SDL_UnlockMutex(downloads->lock);
                    achievement_page = 0;
                    next_achievements = started + 30000;
                }
            } else {
                achievement_page = 0;
                next_achievements = started + 3000;
            }
        }
        if (status.state == 0 && icon_revision > 0) {
            int requested = 0;
            for (int i = 0; i < ACHIEVEMENT_MAX && requested < 2 && bridge_online(net); ++i) {
                SDL_LockMutex(downloads->lock);
                int count = downloads->achievement_count;
                if (!count || revision != downloads->revision) {
                    SDL_UnlockMutex(downloads->lock);
                    break;
                }
                int index = next_icon++ % count;
                AchievementIcon *entry = &downloads->icons[index];
                int ready = entry->state > 0;
                int waiting = entry->retry_after && !SDL_TICKS_PASSED(started, entry->retry_after);
                int generation = downloads->icon_generation;
                char key[220];
                bridge_icon_key(&downloads->achievements[index], key);
                SDL_UnlockMutex(downloads->lock);
                if (ready || waiting) continue;
                ++requested;
                AchievementIcon icon = {0};
                unsigned char pixels[ACHIEVEMENT_ICON_BYTES];
                const char *folder = net->update.folder;
                int received = 1;
                icon.state = image_store_read(folder, IMAGE_BRIDGE, key, pixels, sizeof(pixels));
                if (!icon.state) {
                    received = fetch_achievement_icon(net, code, icon_revision, index, pixels);
                    if (received > 0) icon.state = image_store_write(folder, IMAGE_BRIDGE, key, pixels, sizeof(pixels));
                }
                SDL_LockMutex(downloads->lock);
                if (revision == downloads->revision && generation == downloads->icon_generation) {
                    if (received && icon.state > 0) {
                        icon.image_id = ++downloads->next_image_id;
                        downloads->icons[index] = icon;
                    } else {
                        downloads->icons[index].retry_after = SDL_GetTicks() + (received ? 60000 : 3000);
                    }
                }
                SDL_UnlockMutex(downloads->lock);
            }
        }
        do {
            SDL_Delay(100);
            SDL_LockMutex(downloads->lock);
            int changed = revision != downloads->revision;
            SDL_UnlockMutex(downloads->lock);
            if (changed || online != bridge_online(net) ||
                (!ready && online && SDL_GetTicks() - online_since >= BRIDGE_READY_MS)) break;
        } while (!SDL_AtomicGet(&downloads->net->stop) && SDL_GetTicks() - started < 1000);
    }
    return 0;
}
