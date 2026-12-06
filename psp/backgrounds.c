#include "backgrounds.h"
#include "debug_info.h"
#include "diagnostic_log.h"
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <netinet/in.h>
#include <pspiofilemgr.h>
#include <pspnet_inet.h>
#include <errno.h>
#include <string.h>

enum {
    TRANSFER_CHUNK = 16 * 1024,
    NONCE_BYTES = 16, TAG_BYTES = 32, FILE_HEADER_BYTES = 4 + TAG_BYTES
};

extern int getentropy(void *buffer, size_t size);

int background_valid_name(const char *file)
{
    size_t size = strlen(file);
    if (size <= 4 || size > BACKGROUND_FILE_BYTES || SDL_strcasecmp(file + size - 4, ".pbg")) return 0;
    for (size_t i = 0; i < size - 4; ++i) {
        unsigned char c = (unsigned char)file[i];
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
            !(c >= '0' && c <= '9') && c != '-' && c != '_') return 0;
    }
    return 1;
}

void background_path(char *path, size_t capacity, const char *folder, const char *file)
{
    snprintf(path, capacity, "%s/Backgrounds/%s", folder, file);
}

int background_read(FILE *stream, BackgroundTimeline *timeline, char *title)
{
    char magic[4], name[BACKGROUND_TITLE_BYTES + 1] = {0};
    Uint32 count, index[BACKGROUND_MAX_FRAMES + 1], base = 0, rate = 10, limit = 150;
    if (!stream || fread(magic, 1, 4, stream) != 4) return 0;
    int has_rate = !memcmp(magic, "PBG3", 4);
    if (has_rate || !memcmp(magic, "PBG2", 4)) {
        Uint32 size;
        if (has_rate) {
            if (fread(&rate, 4, 1, stream) != 1 || rate < 1 || rate > BACKGROUND_MAX_RATE) return 0;
            limit = BACKGROUND_MAX_FRAMES;
        }
        if (fread(&size, 4, 1, stream) != 1 || size < 1 || size > BACKGROUND_TITLE_BYTES ||
            fread(name, 1, size, stream) != size) return 0;
        for (Uint32 i = 0; i < size; ++i)
            if ((unsigned char)name[i] < 32 || name[i] == 127) return 0;
        base = (has_rate ? 12 : 8) + size;
        if (fread(magic, 1, 4, stream) != 4) return 0;
    }
    if (memcmp(magic, "PBG1", 4) ||
        fread(&count, 4, 1, stream) != 1 || count < 1 || count > limit ||
        fread(index, 4, count+1, stream) != count+1 || index[0] != 8 + 4*(count+1) ||
        index[count] > BACKGROUND_FILE_LIMIT - base || fseek(stream, 0, SEEK_END) ||
        ftell(stream) != (long)(base + index[count])) return 0;
    for (Uint32 i = 0; i < count; ++i)
        if (index[i+1] <= index[i] || index[i+1] - index[i] > BACKGROUND_PACKED_MAX) return 0;
    if (timeline) {
        timeline->rate = rate;
        for (Uint32 i = 0; i <= count; ++i) timeline->offsets[i] = base + index[i];
    }
    if (title) SDL_strlcpy(title, name, sizeof(name));
    return (int)count;
}

typedef enum { READ_BYTES, WRITE_BYTES, WRITE_HELLO } TransferDirection;

static int transfer_exact(Network *net, int sock, void *bytes, size_t length,
    TransferDirection direction, Uint32 deadline)
{
    unsigned char *data = bytes;
    int writing = direction != READ_BYTES;
    while (length && bridge_online(net) && !SDL_TICKS_PASSED(SDL_GetTicks(), deadline)) {
        int count = writing ? (int)sceNetInetSend(sock, data, length, 0) :
            (int)sceNetInetRecv(sock, data, length, 0);
        if (count < 0) {
            int error = sceNetInetGetErrno();
            if (error == EAGAIN || error == EINPROGRESS || error == EINTR ||
                (direction == WRITE_HELLO && (error == ENOTCONN || error == EALREADY))) {
                SDL_Delay(10);
                continue;
            }
        }
        if (count < 1) {
            diagnostic_log_event("background %s stopped bytes=%d errno=%d",
                writing ? "send" : "receive", count, sceNetInetGetErrno());
            return 0;
        }
        debug_traffic(writing ? 0 : count, writing ? count : 0);
        data += count;
        length -= (size_t)count;
    }
    return length == 0;
}

static int transfer_mac(const unsigned char *key, unsigned char role,
    const unsigned char *nonces, const unsigned char *extra, size_t length, unsigned char *out)
{
    unsigned char message[1 + 2 * NONCE_BYTES + FILE_HEADER_BYTES];
    message[0] = role;
    memcpy(message + 1, nonces, 2 * NONCE_BYTES);
    if (length) memcpy(message + 1 + 2 * NONCE_BYTES, extra, length);
    return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, 24,
        message, 1 + 2 * NONCE_BYTES + length, out) == 0;
}

static int equal_tag(const unsigned char *a, const unsigned char *b)
{
    unsigned difference = 0;
    for (int i = 0; i < TAG_BYTES; ++i) difference |= a[i] ^ b[i];
    return difference == 0;
}

static int transfer_header(Network *net, int sock, const unsigned char *key,
    unsigned char *nonces, unsigned char *header)
{
    unsigned char hello[4 + NONCE_BYTES] = {'S', 'P', 'B', '1'};
    unsigned char tag[TAG_BYTES];
    Uint32 end = SDL_GetTicks() + 10000;
    if (getentropy(nonces, NONCE_BYTES) != 0) {
        diagnostic_log_event("background random source unavailable");
        return 0;
    }
    memcpy(hello + 4, nonces, NONCE_BYTES);
    if (!transfer_exact(net, sock, hello, sizeof(hello), WRITE_HELLO, end) ||
        !transfer_exact(net, sock, hello, sizeof(hello), READ_BYTES, end) || memcmp(hello, "SPB1", 4)) return 0;
    memcpy(nonces + NONCE_BYTES, hello + 4, NONCE_BYTES);
    return transfer_mac(key, 'R', nonces, NULL, 0, tag) &&
        transfer_exact(net, sock, tag, sizeof(tag), WRITE_BYTES, end) &&
        transfer_exact(net, sock, header, FILE_HEADER_BYTES + TAG_BYTES, READ_BYTES, end) &&
        transfer_mac(key, 'H', nonces, header, FILE_HEADER_BYTES, tag) &&
        equal_tag(tag, header + FILE_HEADER_BYTES);
}

static BackgroundResult store_background(Network *net, int sock, const unsigned char *digest,
    size_t length, char *saved_file)
{
    char directory[384], temporary[512], destination[512];
    snprintf(directory, sizeof(directory), "%s/Backgrounds", net->update.folder);
    sceIoMkdir(directory, 0777);
    background_path(temporary, sizeof(temporary), net->update.folder, "incoming.part");
    FILE *file = fopen(temporary, "w+b");
    if (!file) return BACKGROUND_STORAGE_FAILED;
    unsigned char *buffer = SDL_malloc(TRANSFER_CHUNK);
    unsigned char actual[TAG_BYTES];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    BackgroundResult result = BACKGROUND_TRANSFER_FAILED;
    Uint32 total_deadline = SDL_GetTicks() + 120000;
    if (!buffer || mbedtls_sha256_starts_ret(&sha, 0)) goto cleanup;
    for (size_t left = length; left;) {
        size_t chunk = SDL_min(left, TRANSFER_CHUNK);
        if (SDL_TICKS_PASSED(SDL_GetTicks(), total_deadline) ||
            !transfer_exact(net, sock, buffer, chunk, READ_BYTES, SDL_GetTicks() + 10000) ||
            mbedtls_sha256_update_ret(&sha, buffer, chunk)) goto cleanup;
        if (fwrite(buffer, 1, chunk, file) != chunk) {
            result = BACKGROUND_STORAGE_FAILED;
            goto cleanup;
        }
        left -= chunk;
    }
    if (mbedtls_sha256_finish_ret(&sha, actual) || !equal_tag(actual, digest) ||
        fseek(file, 0, SEEK_SET) || !background_read(file, NULL, NULL)) goto cleanup;
    if (fclose(file)) {
        file = NULL;
        result = BACKGROUND_STORAGE_FAILED;
        goto cleanup;
    }
    file = NULL;

    char id[33];
    for (int i = 0; i < 16; ++i) snprintf(id + i * 2, 3, "%02x", digest[i]);
    snprintf(saved_file, BACKGROUND_FILE_BYTES + 1, "custom-%s.pbg", id);
    background_path(destination, sizeof(destination), net->update.folder, saved_file);
    FILE *existing = fopen(destination, "rb");
    if (existing) {
        // A retry can reuse a previous transfer with the same digest.
        size_t bytes;
        int same = !mbedtls_sha256_starts_ret(&sha, 0);
        while (same && bridge_online(net) && (bytes = fread(buffer, 1, TRANSFER_CHUNK, existing)) != 0)
            same = !mbedtls_sha256_update_ret(&sha, buffer, bytes);
        same = same && feof(existing) && !mbedtls_sha256_finish_ret(&sha, actual) && equal_tag(actual, digest);
        fclose(existing);
        if (same) {
            result = BACKGROUND_RECEIVED;
            goto cleanup;
        }
        // Keep the existing file intact even if it has been modified on the card.
        unsigned unique;
        if (getentropy(&unique, sizeof(unique)) != 0) goto cleanup;
        snprintf(saved_file, BACKGROUND_FILE_BYTES + 1, "custom-%s-%08x.pbg", id, unique);
        background_path(destination, sizeof(destination), net->update.folder, saved_file);
    }
    result = rename(temporary, destination) ? BACKGROUND_STORAGE_FAILED : BACKGROUND_RECEIVED;

cleanup:
    if (file) fclose(file);
    sceIoRemove(temporary);
    mbedtls_sha256_free(&sha);
    SDL_free(buffer);
    return result;
}

enum { INET_DESCRIPTOR_LIMIT = 256 };
// sceNetInetSelect reads 256 bits, while this SDK's fd_set holds only 64.
typedef union {
    Uint32 bits[INET_DESCRIPTOR_LIMIT / 32];
    fd_set sdk;
} InetDescriptorSet;

static int connect_background(Network *net, int sock, struct sockaddr_in *address)
{
    if (sock < 0 || sock >= INET_DESCRIPTOR_LIMIT) {
        diagnostic_log_event("background TCP invalid descriptor fd=%d", sock);
        return 0;
    }
    int enabled = 1;
    int result = sceNetInetSetsockopt(sock, SOL_SOCKET, SO_NONBLOCK, &enabled, sizeof(enabled));
    if (result < 0) {
        diagnostic_log_event("background TCP nonblocking failed fd=%d rc=%d errno=%d",
            sock, result, sceNetInetGetErrno());
        return 0;
    }
    result = sceNetInetConnect(sock, (struct sockaddr *)address, sizeof(*address));
    if (result == 0) return 1;
    int error = sceNetInetGetErrno();
    if (error == EISCONN) return 1;
    if (error != EINPROGRESS && error != EAGAIN && error != EALREADY && error != EINTR) {
        diagnostic_log_event("background TCP connect failed fd=%d rc=%d errno=%d", sock, result, error);
        return 0;
    }

    unsigned word = (unsigned)sock / 32;
    Uint32 mask = 1u << ((unsigned)sock % 32);
    Uint32 end = SDL_GetTicks() + 5000;
    while (bridge_online(net) && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        InetDescriptorSet writable = {0}, exceptional = {0};
        writable.bits[word] = exceptional.bits[word] = mask;
        struct SceNetInetTimeval timeout = {0, 100000};
        int ready = sceNetInetSelect(sock + 1, NULL, &writable.sdk, &exceptional.sdk, &timeout);
        if (ready > 0 && ((writable.bits[word] | exceptional.bits[word]) & mask)) {
            socklen_t size = sizeof(error);
            error = 0;
            int checked = sceNetInetGetsockopt(sock, SOL_SOCKET, SO_ERROR, &error, &size);
            if ((exceptional.bits[word] & mask) || (checked == 0 && size == sizeof(error) && error)) {
                diagnostic_log_event("background TCP rejected fd=%d error=%08x", sock, (unsigned)error);
                return 0;
            }
            return 1;
        }
        if (ready < 0) {
            error = sceNetInetGetErrno();
            if (error != EAGAIN && error != EINTR) {
                diagnostic_log_event("background TCP wait failed fd=%d rc=%d errno=%d", sock, ready, error);
                return 0;
            }
        }
        SDL_Delay(10);
    }
    diagnostic_log_event("background TCP %s fd=%d", bridge_online(net) ? "timed out" : "interrupted", sock);
    return 0;
}

static BackgroundResult receive_once(Network *net, const char *code, struct sockaddr_in *address,
    char *saved_file, SDL_atomic_t *receiving)
{
    int sock = sceNetInetSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        diagnostic_log_event("background TCP socket failed rc=%d errno=%d", sock, sceNetInetGetErrno());
        return BACKGROUND_NO_SENDER;
    }
    BackgroundResult result = BACKGROUND_NO_SENDER;
    Uint32 started = SDL_GetTicks();
    if (!connect_background(net, sock, address)) goto close;
    diagnostic_log_event("background TCP ready fd=%d ms=%u", sock, (unsigned)(SDL_GetTicks() - started));
    unsigned char key[24], nonces[2 * NONCE_BYTES];
    unsigned char header[FILE_HEADER_BYTES + TAG_BYTES], tag[TAG_BYTES];
    for (int i = 0; i < 24; ++i) key[i] = (unsigned char)SDL_tolower((unsigned char)code[8 + i]);
    result = BACKGROUND_TRANSFER_FAILED;
    if (!transfer_header(net, sock, key, nonces, header)) {
        diagnostic_log_event("background handshake failed fd=%d", sock);
        goto close;
    }
    Uint32 length = header[0] | (Uint32)header[1] << 8 | (Uint32)header[2] << 16 | (Uint32)header[3] << 24;
    if (length < 16 || length > BACKGROUND_FILE_LIMIT) goto close;
    SDL_AtomicSet(receiving, 1);
    result = store_background(net, sock, header + 4, length, saved_file);
    if (result == BACKGROUND_RECEIVED && transfer_mac(key, 'A', nonces, header + 4, TAG_BYTES, tag))
        transfer_exact(net, sock, tag, sizeof(tag), WRITE_BYTES, SDL_GetTicks() + 4000);

close:
    diagnostic_log_event("background receive result=%d fd=%d ms=%u", result, sock,
        (unsigned)(SDL_GetTicks() - started));
    sceNetInetClose(sock);
    return result;
}

BackgroundResult background_receive(Network *net, const char *code, char *saved_file, SDL_atomic_t *receiving)
{
    struct sockaddr_in address;
    if (!download_code_valid(code) || !bridge_parse_address(code, &address)) return BACKGROUND_NO_SENDER;
    Uint32 deadline = SDL_GetTicks() + 30000;
    BackgroundResult result = BACKGROUND_NO_SENDER;
    diagnostic_log_event("background waiting for Bridge");
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), deadline) && !SDL_AtomicGet(&net->stop) && !SDL_AtomicGet(&net->saver)) {
        if (bridge_online(net)) {
            BackgroundResult attempt = receive_once(net, code, &address, saved_file, receiving);
            if (attempt == BACKGROUND_RECEIVED || attempt == BACKGROUND_STORAGE_FAILED) return attempt;
            if (attempt != BACKGROUND_NO_SENDER) result = attempt;
            SDL_AtomicSet(receiving, 0);
        }
        SDL_Delay(700);
    }
    return result;
}
