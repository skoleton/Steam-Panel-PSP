#include "background_player.h"
#include "backgrounds.h"
#include "diagnostic_log.h"
#include "view.h"
#include <zlib.h>

enum { READY_FRAMES = 2 };

static struct {
    SDL_Thread *thread;
    SDL_mutex *lock;
    SDL_cond *wake;
    char path[512];
    unsigned selection, head, queued, rate;
    int quit;
    Uint16 pixels[READY_FRAMES][BACKGROUND_WIDTH * BACKGROUND_HEIGHT];
    unsigned char packed[BACKGROUND_PACKED_MAX];
} player;

static SDL_Texture *texture;
static int has_frame;
static Uint32 next_frame_at, report_at;
static unsigned presented, starved;

static void decode_background(const char *path, unsigned selection)
{
    FILE *stream = fopen(path, "rb");
    if (!stream) return;
    BackgroundTimeline timeline;
    int frames = background_read(stream, &timeline, NULL);
    z_stream decoder = {0};
    if (!frames || inflateInit2(&decoder, -MAX_WBITS) != Z_OK) {
        diagnostic_log_event("background could not open timeline");
        fclose(stream);
        return;
    }

    diagnostic_log_event("background playback rate=%u frames=%d", (unsigned)timeline.rate, frames);
    for (int frame = 0;; frame = (frame + 1) % frames) {
        SDL_LockMutex(player.lock);
        while (!player.quit && player.selection == selection && player.queued == READY_FRAMES)
            SDL_CondWait(player.wake, player.lock);
        int current = !player.quit && player.selection == selection;
        unsigned slot = (player.head + player.queued) % READY_FRAMES;
        SDL_UnlockMutex(player.lock);
        if (!current) break;

        Uint32 size = timeline.offsets[frame + 1] - timeline.offsets[frame];
        if ((!frame && fseek(stream, timeline.offsets[0], SEEK_SET)) ||
            fread(player.packed, 1, size, stream) != size ||
            inflateReset(&decoder) != Z_OK) {
            diagnostic_log_event("background read failed frame=%d", frame);
            break;
        }
        decoder.next_in = player.packed;
        decoder.avail_in = size;
        decoder.next_out = (unsigned char *)player.pixels[slot];
        decoder.avail_out = BACKGROUND_FRAME_BYTES;
        if (inflate(&decoder, Z_FINISH) != Z_STREAM_END || decoder.total_out != BACKGROUND_FRAME_BYTES) {
            diagnostic_log_event("background decode failed frame=%d", frame);
            break;
        }

        SDL_LockMutex(player.lock);
        if (player.selection == selection) {
            ++player.queued;
            player.rate = timeline.rate;
        }
        SDL_UnlockMutex(player.lock);
    }
    inflateEnd(&decoder);
    fclose(stream);
}

static int playback_worker(void *unused)
{
    (void)unused;
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
    unsigned seen = 0;
    SDL_LockMutex(player.lock);
    while (!player.quit) {
        while (!player.quit && seen == player.selection)
            SDL_CondWait(player.wake, player.lock);
        if (player.quit) break;
        seen = player.selection;
        char path[512];
        SDL_strlcpy(path, player.path, sizeof(path));
        SDL_UnlockMutex(player.lock);
        if (path[0]) decode_background(path, seen);
        SDL_LockMutex(player.lock);
    }
    SDL_UnlockMutex(player.lock);
    return 0;
}

void background_player_select(const char *path)
{
    if (!player.thread && path[0]) {
        player.lock = SDL_CreateMutex();
        player.wake = SDL_CreateCond();
        if (player.lock && player.wake)
            player.thread = SDL_CreateThread(playback_worker, "Background video", NULL);
        if (!player.thread) {
            SDL_DestroyCond(player.wake);
            SDL_DestroyMutex(player.lock);
            player.wake = NULL;
            player.lock = NULL;
            diagnostic_log_event("background decoder thread could not start");
        }
    }
    if (!player.thread) return;
    SDL_LockMutex(player.lock);
    SDL_strlcpy(player.path, path, sizeof(player.path));
    player.head = player.queued = player.rate = 0;
    ++player.selection;
    SDL_CondSignal(player.wake);
    SDL_UnlockMutex(player.lock);

    has_frame = 0;
    presented = starved = 0;
    report_at = SDL_GetTicks();
    if (!path[0] && texture) {
        view_destroy_texture(texture);
        texture = NULL;
    } else if (path[0] && !texture) {
        texture = view_create_texture(SDL_PIXELFORMAT_BGR565, SDL_TEXTUREACCESS_STREAMING,
            BACKGROUND_WIDTH, BACKGROUND_HEIGHT);
        if (texture) SDL_SetTextureScaleMode(texture, SDL_ScaleModeLinear);
    }
}

int background_player_draw(Uint32 now)
{
    if (!texture) return 0;
    if (SDL_TryLockMutex(player.lock) == 0) {
        unsigned rate = player.rate;
        if (rate && (!has_frame || rate == BACKGROUND_MAX_RATE || SDL_TICKS_PASSED(now, next_frame_at))) {
            if (player.queued) {
                if (!SDL_UpdateTexture(texture, NULL, player.pixels[player.head], BACKGROUND_WIDTH * 2)) {
                    if (!has_frame || (Uint32)(now - next_frame_at) > 200) next_frame_at = now;
                    next_frame_at += 1000 / rate;
                    has_frame = 1;
                    ++presented;
                }
                player.head = (player.head + 1) % READY_FRAMES;
                --player.queued;
                SDL_CondSignal(player.wake);
            } else if (has_frame) ++starved;
        }
        SDL_UnlockMutex(player.lock);
        if (has_frame && now - report_at >= 5000) {
            diagnostic_log_event("background rate=%u shown=%u waiting=%u span=%u",
                rate, presented, starved, (unsigned)(now - report_at));
            report_at = now;
            presented = starved = 0;
        }
    }
    if (!has_frame) return 0;
    SDL_Rect destination = {0, 0, 480, 272};
    SDL_RenderCopy(renderer, texture, NULL, &destination);
    return 1;
}

void background_player_close(void)
{
    if (!player.thread) return;
    SDL_LockMutex(player.lock);
    player.quit = 1;
    SDL_CondSignal(player.wake);
    SDL_UnlockMutex(player.lock);
    SDL_WaitThread(player.thread, NULL);
    if (texture) view_destroy_texture(texture);
    SDL_DestroyCond(player.wake);
    SDL_DestroyMutex(player.lock);
}
