#include "notice_audio.h"

extern const Uint8 notice_pcm[], notice_pcm_end[];

enum { NOTICE_RATE = 44100, NOTICE_BUFFER = 512 };
static SDL_AudioDeviceID device;
static size_t position;
static Uint32 stop_at;
static int playing;

static void fill_notice(void *userdata, Uint8 *stream, int length)
{
    (void)userdata;
    size_t size = (size_t)(notice_pcm_end - notice_pcm);
    size_t bytes = SDL_min((size_t)length, size - position);
    SDL_memcpy(stream, notice_pcm + position, bytes);
    SDL_memset(stream + bytes, 0, (size_t)length - bytes);
    position += bytes;
}

void notice_audio_init(void)
{
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
    SDL_AudioSpec spec;
    SDL_zero(spec);
    spec.freq = NOTICE_RATE;
    spec.format = AUDIO_S16LSB;
    spec.channels = 1;
    spec.samples = NOTICE_BUFFER;
    spec.callback = fill_notice;
    device = SDL_OpenAudioDevice(NULL, 0, &spec, NULL, 0);
}

void notice_audio_play(Uint32 now)
{
    if (!device) return;
    SDL_LockAudioDevice(device);
    position = 0;
    SDL_UnlockAudioDevice(device);
    stop_at = now + (Uint32)(notice_pcm_end - notice_pcm) * 1000 / (2 * NOTICE_RATE) + 60;
    if (!playing) SDL_PauseAudioDevice(device, 0);
    playing = 1;
}

void notice_audio_update(Uint32 now, int enabled)
{
    if (playing && (!enabled || SDL_TICKS_PASSED(now, stop_at))) {
        SDL_PauseAudioDevice(device, 1);
        playing = 0;
    }
}

void notice_audio_close(void)
{
    if (device) SDL_CloseAudioDevice(device);
}
