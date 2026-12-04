#include "diagnostic_log.h"
#include <SDL.h>
#include <psppower.h>
#include <pspsysmem.h>
#include <stdarg.h>
#include <stdio.h>
#include <errno.h>

enum { LOG_CAPACITY = 96, LOG_LIMIT = 5000000, LOG_TRIM = 3000000 };
typedef struct {
    Uint32 ms;
    char text[192];
} LogEntry;

static LogEntry queue[LOG_CAPACITY];
static unsigned head, queued;
static SDL_SpinLock lock;
static SDL_atomic_t enabled, stopping, running, dropped, generation;
static Uint32 origin;

void diagnostic_log_event(const char *format, ...)
{
    if (!SDL_AtomicGet(&enabled) || SDL_AtomicGet(&stopping)) return;
    int session = SDL_AtomicGet(&generation);
    LogEntry entry;
    va_list args;
    va_start(args, format);
    vsnprintf(entry.text, sizeof(entry.text), format, args);
    va_end(args);
    if (!SDL_AtomicTryLock(&lock)) {
        SDL_AtomicAdd(&dropped, 1);
        return;
    }
    if (!SDL_AtomicGet(&enabled) || SDL_AtomicGet(&stopping) ||
        session != SDL_AtomicGet(&generation)) {
        SDL_AtomicUnlock(&lock);
        return;
    }
    entry.ms = SDL_GetTicks() - origin;
    if (queued < LOG_CAPACITY) {
        queue[(head + queued) % LOG_CAPACITY] = entry;
        ++queued;
    } else SDL_AtomicAdd(&dropped, 1);
    SDL_AtomicUnlock(&lock);
}

static int pop(LogEntry *entry)
{
    SDL_AtomicLock(&lock);
    int ready = queued != 0;
    if (ready) {
        *entry = queue[head];
        head = (head + 1) % LOG_CAPACITY;
        --queued;
    }
    SDL_AtomicUnlock(&lock);
    return ready;
}

static struct {
    FILE *file;
    long size;
    char path[420], temp[424], backup[424];
} log_file;

// Restore the original if the PSP stopped between the two rename operations.
static int recover_log(void)
{
    FILE *existing = fopen(log_file.path, "rb");
    if (existing) fclose(existing);
    else {
        if (errno != ENOENT) return 0;
        if (rename(log_file.backup, log_file.path) != 0 && errno != ENOENT) return 0;
    }
    remove(log_file.temp);
    remove(log_file.backup);
    return 1;
}

static int rotate_log(void)
{
    FILE *source = fopen(log_file.path, "rb");
    if (!source) return 0;
    FILE *target = fopen(log_file.temp, "wb");
    if (!target) {
        fclose(source);
        return 0;
    }
    long discard = log_file.size - (LOG_LIMIT - LOG_TRIM);
    int ok = fseek(source, discard - 1, SEEK_SET) == 0;
    if (ok) {
        int ch;
        do { ch = fgetc(source); } while (ch != EOF && ch != '\n');
        char buffer[8192];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), source)) != 0) {
            if (fwrite(buffer, 1, count, target) != count) { ok = 0; break; }
            SDL_Delay(1);
        }
        ok = ok && !ferror(source);
    }
    long retained = ftell(target);
    fclose(source);
    if (fclose(target) != 0 || !ok || retained < 0) {
        remove(log_file.temp);
        return 0;
    }

    int closed = fclose(log_file.file);
    log_file.file = NULL;
    if (closed != 0 || rename(log_file.path, log_file.backup) != 0) return 0;
    if (rename(log_file.temp, log_file.path) != 0) {
        rename(log_file.backup, log_file.path);
        return 0;
    }
    remove(log_file.backup);
    log_file.file = fopen(log_file.path, "ab");
    log_file.size = retained;
    return log_file.file != NULL;
}

static int append_log(const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length < 0 || length >= (int)sizeof(line)) return 0;
    if (log_file.size >= LOG_LIMIT - length) {
        if (fflush(log_file.file) != 0) return 0;
        // A line can cross the limit by at most its own length.
        if (!rotate_log()) return 0;
    }
    if (fwrite(line, 1, (size_t)length, log_file.file) != (size_t)length) return 0;
    log_file.size += length;
    return 1;
}

static int write_log(void *data)
{
    (void)data;
    if (!append_log("\n--- Steam Panel Debug.log | session started | times in ms ---\n") ||
        fflush(log_file.file) != 0) goto finish;
    Uint32 previous = origin, health = origin;
    for (;;) {
        Uint32 now = SDL_GetTicks();
        int closing = SDL_AtomicGet(&stopping);
        if (closing || now - previous >= 1000) {
            LogEntry entry;
            int wrote = 0;
            for (int i = 0; i < LOG_CAPACITY && pop(&entry); ++i) {
                if (!append_log("%10u %s\n", (unsigned)entry.ms, entry.text)) goto finish;
                wrote = 1;
            }
            int skipped = SDL_AtomicSet(&dropped, 0);
            if (skipped || now - health >= 10000 || closing) {
                if (!append_log("%10u health cpu_mhz=%d free_kib=%u largest_kib=%u dropped=%d\n",
                    (unsigned)(now - origin), scePowerGetCpuClockFrequencyInt(),
                    (unsigned)(sceKernelTotalFreeMemSize() / 1024),
                    (unsigned)(sceKernelMaxFreeMemSize() / 1024), skipped)) goto finish;
                health = now;
                wrote = 1;
            }
            if (wrote) {
                if (fflush(log_file.file) != 0) break;
                Uint32 elapsed = SDL_GetTicks() - now;
                if (elapsed >= 20 && !closing &&
                    !append_log("%10u log write_ms=%u\n", (unsigned)(now - origin), (unsigned)elapsed)) break;
            }
            previous = now;
        }
        if (closing) break;
        SDL_Delay(100);
    }
finish:
    if (log_file.file) fclose(log_file.file);
    log_file.file = NULL;
    SDL_AtomicSet(&enabled, 0);
    SDL_AtomicSet(&running, 0);
    return 0;
}

static int prepare_path(const char *path)
{
    if (SDL_strlcpy(log_file.path, path, sizeof(log_file.path)) >= sizeof(log_file.path)) return 0;
    snprintf(log_file.temp, sizeof(log_file.temp), "%s.tmp", path);
    snprintf(log_file.backup, sizeof(log_file.backup), "%s.bak", path);
    return recover_log();
}

static int open_log(const char *path, int reset)
{
    if (SDL_AtomicGet(&running)) return 0;
    if (!prepare_path(path)) return 0;
    FILE *file = fopen(path, reset ? "wb" : "ab");
    if (!file) return 0;
    if (fseek(file, 0, SEEK_END) != 0 || (log_file.size = ftell(file)) < 0) {
        fclose(file);
        return 0;
    }
    log_file.file = file;
    SDL_AtomicLock(&lock);
    head = queued = 0;
    origin = SDL_GetTicks();
    SDL_AtomicAdd(&generation, 1);
    SDL_AtomicSet(&dropped, 0);
    SDL_AtomicSet(&stopping, 0);
    SDL_AtomicUnlock(&lock);
    SDL_AtomicSet(&running, 1);
    SDL_AtomicSet(&enabled, 1);
    SDL_Thread *worker = SDL_CreateThreadWithStackSize(write_log, "Panel log", 32 * 1024, NULL);
    if (!worker) {
        SDL_AtomicSet(&enabled, 0);
        fclose(file);
        log_file.file = NULL;
        SDL_AtomicSet(&running, 0);
        return 0;
    }
    SDL_DetachThread(worker);
    return 1;
}

int diagnostic_log_start(const char *path) { return open_log(path, 0); }

int diagnostic_log_stop(void)
{
    if (!SDL_AtomicGet(&running)) return 1;
    SDL_AtomicSet(&stopping, 1);
    Uint32 start = SDL_GetTicks();
    while (SDL_AtomicGet(&running) && SDL_GetTicks() - start < 600) SDL_Delay(15);
    return !SDL_AtomicGet(&running);
}

int diagnostic_log_clear(const char *path, int keep_logging)
{
    if (!diagnostic_log_stop()) return 0;
    if (keep_logging) return open_log(path, 1);
    if (!prepare_path(path)) return 0;
    FILE *file = fopen(path, "wb");
    return file && fclose(file) == 0;
}
