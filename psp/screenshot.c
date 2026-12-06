#include "screenshot.h"

#ifdef STEAM_PANEL_DEV
#include "diagnostic_log.h"
#include "locale.h"
#include "status_notice.h"
#include <SDL.h>
#include <png.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <psprtc.h>
#include <stdio.h>
#include <string.h>

enum { CAPTURE_WIDTH = 480, CAPTURE_HEIGHT = 272 };
static SDL_Thread *writer;
static SDL_atomic_t done;
static Uint16 *frame;
static char output[460];

static int write_png(FILE *file)
{
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) return 0;
    png_infop info = png_create_info_struct(png);
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        return 0;
    }
    png_init_io(png, file);
    png_set_compression_level(png, 1);
    png_set_IHDR(png, info, CAPTURE_WIDTH, CAPTURE_HEIGHT, 8, PNG_COLOR_TYPE_RGB,
        PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    unsigned char rgb[3 * CAPTURE_WIDTH];
    for (int y = 0; y < CAPTURE_HEIGHT; ++y) {
        const Uint16 *pixels = frame + y * CAPTURE_WIDTH;
        for (int x = 0; x < CAPTURE_WIDTH; ++x) {
            unsigned c = pixels[x];
            rgb[3 * x] = (unsigned char)((c & 31u) * 255 / 31);
            rgb[3 * x + 1] = (unsigned char)(((c >> 5) & 63u) * 255 / 63);
            rgb[3 * x + 2] = (unsigned char)((c >> 11) * 255 / 31);
        }
        png_write_row(png, rgb);
    }
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    return 1;
}

static int save_capture(void *unused)
{
    (void)unused;
    Uint32 start = SDL_GetTicks();
    FILE *file = fopen(output, "wb");
    int ok = file && write_png(file);
    if (file && fclose(file)) ok = 0;
    if (file && !ok) remove(output);
    SDL_free(frame);
    diagnostic_log_event("screenshot result=%d ms=%u", ok,
        (unsigned)(SDL_GetTicks() - start));
    SDL_AtomicSet(&done, 1);
    return ok;
}

void screenshot_poll(int exiting)
{
    if (!writer || (!exiting && !SDL_AtomicGet(&done))) return;
    int ok;
    SDL_WaitThread(writer, &ok);
    writer = NULL;
    if (!exiting) status_notice_post(ok ? STATUS_SUCCESS : STATUS_ERROR,
        tr(ok ? TEXT_SCREENSHOT_SAVED : TEXT_SCREENSHOT_FAILED));
}

void screenshot_capture(const char *folder)
{
    if (writer) return;
    void *buffer = NULL;
    int stride = 0, format = -1;
    if (sceDisplayGetFrameBuf(&buffer, &stride, &format, PSP_DISPLAY_SETBUF_IMMEDIATE) != 0 ||
        !buffer || stride < CAPTURE_WIDTH || format != PSP_DISPLAY_PIXEL_FORMAT_565) goto failed;

    char directory[384];
    snprintf(directory, sizeof(directory), "%s/Screenshots", folder);
    sceIoMkdir(directory, 0777);
    ScePspDateTime time = {0};
    sceRtcGetCurrentClockLocalTime(&time);
    snprintf(output, sizeof(output), "%s/SteamPanel-%04u%02u%02u-%02u%02u%02u-%u.png",
        directory, (unsigned)time.year, (unsigned)time.month, (unsigned)time.day,
        (unsigned)time.hour, (unsigned)time.minute, (unsigned)time.second, (unsigned)SDL_GetTicks());

    frame = SDL_malloc(CAPTURE_WIDTH * CAPTURE_HEIGHT * sizeof(*frame));
    if (!frame) goto failed;
    sceKernelDcacheInvalidateRange(buffer, stride * CAPTURE_HEIGHT * sizeof(*frame));
    const Uint16 *pixels = buffer;
    for (int y = 0; y < CAPTURE_HEIGHT; ++y)
        memcpy(frame + y * CAPTURE_WIDTH, pixels + y * stride, CAPTURE_WIDTH * sizeof(*frame));
    SDL_AtomicSet(&done, 0);
    writer = SDL_CreateThreadWithStackSize(save_capture, "Screen capture", 32 * 1024, NULL);
    if (writer) return;
    SDL_free(frame);
failed:
    status_notice_post(STATUS_ERROR, tr(TEXT_SCREENSHOT_FAILED));
}
#endif
