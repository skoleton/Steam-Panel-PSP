#include "status_notice.h"
#include "locale.h"
#include "view.h"
#include <string.h>

typedef struct {
    char text[160];
    Uint32 posted;
    int waiting;
} StatusNotice;

static SDL_SpinLock lock;
static StatusNotice inbox[STATUS_LEVELS];
static char resolved_recovery[160];
static int muted, level = -1;

void status_notice_mute(int enabled)
{
    SDL_AtomicLock(&lock);
    muted = enabled;
    memset(inbox, 0, sizeof(inbox));
    resolved_recovery[0] = 0;
    level = -1;
    SDL_AtomicUnlock(&lock);
}

void status_notice_post(StatusLevel level, const char *message)
{
    if (!message || !message[0]) return;
    Uint32 now = SDL_GetTicks();
    SDL_AtomicLock(&lock);
    StatusNotice *notice = &inbox[level];
    if (!muted && (strcmp(notice->text, message) || now - notice->posted >= 30000)) {
        SDL_utf8strlcpy(notice->text, message, sizeof(notice->text));
        notice->posted = now;
        notice->waiting = 1;
    }
    SDL_AtomicUnlock(&lock);
}

void status_notice_resolved(const char *recovery, const char *success)
{
    Uint32 now = SDL_GetTicks();
    SDL_AtomicLock(&lock);
    if (muted) {
        SDL_AtomicUnlock(&lock);
        return;
    }
    StatusNotice *notice = &inbox[STATUS_RECOVERY];
    if (!strcmp(notice->text, recovery)) {
        notice->waiting = 0;
        notice->text[0] = 0;
    }
    SDL_utf8strlcpy(resolved_recovery, recovery, sizeof(resolved_recovery));
    StatusNotice *connected = &inbox[STATUS_SUCCESS];
    SDL_utf8strlcpy(connected->text, success, sizeof(connected->text));
    connected->posted = now;
    connected->waiting = 1;
    SDL_AtomicUnlock(&lock);
}

void status_notice_draw(Uint32 now)
{
    enum { SLIDE_MS = 210, WIDTH = 254, HEIGHT = 38, RIGHT = 16, Y = 227 };
    static Uint32 started;
    static char text[160];
    Uint32 duration = level == STATUS_ERROR ? 5000 : 3500;
    if (level >= 0 && now - started >= duration) level = -1;

    if (SDL_AtomicTryLock(&lock)) {
        if (resolved_recovery[0]) {
            if (level == STATUS_RECOVERY && !strcmp(text, resolved_recovery)) level = -1;
            resolved_recovery[0] = 0;
        }
        for (int i = STATUS_ERROR; i > level; --i) {
            StatusNotice *notice = &inbox[i];
            if (!notice->waiting) continue;
            // The producer may run between the caller taking its time and this draw.
            if (!SDL_TICKS_PASSED(now, notice->posted)) continue;
            notice->waiting = 0;
            if (now - notice->posted > 12000) continue;
            SDL_strlcpy(text, notice->text, sizeof(text));
            level = i;
            started = now;
            break;
        }
        SDL_AtomicUnlock(&lock);
    }
    if (level < 0) return;

    duration = level == STATUS_ERROR ? 5000 : 3500;
    Uint32 elapsed = now - started;
    float p = SDL_min(SDL_min(elapsed, duration - elapsed), SLIDE_MS) / (float)SLIDE_MS;
    p = p * p * (3 - 2 * p);
    int x = 480 - (int)((WIDTH + RIGHT) * p + .5f);
    if (x >= 480) return;

    static const SDL_Color backgrounds[] = {
        { 29, 100, 65, 255 }, { 31, 81, 115, 255 }, { 238, 191, 70, 255 }, { 153, 35, 54, 255 }
    };
    static const SDL_Color foregrounds[] = {
        { 238, 255, 241, 255 }, { 236, 248, 255, 255 }, { 42, 30, 7, 255 }, { 255, 246, 245, 255 }
    };
    static const TextKey titles[] = { TEXT_STATUS_SUCCESS, TEXT_UPDATE_TITLE, TEXT_STATUS_RECOVERY, TEXT_STATUS_ERROR };
    SDL_Color bg = backgrounds[level], ink = foregrounds[level];
    box(x, Y, WIDTH, HEIGHT, bg, 1);
    box(x, Y, 3, HEIGHT, ink, 1);
    label(tr(titles[level]), 3, ink, x + 12, Y + 3, WIDTH - 24, 1);
    label(text, 2, ink, x + 12, Y + 20, WIDTH - 24, 1);
}
