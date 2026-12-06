#include "memory_profile.h"
#include "gpu_list.h"
#include "debug_info.h"
#include "view.h"
#include "panel_power.h"
#include <malloc.h>
#include <pspctrl.h>
#include <pspnet_apctl.h>
#include <psppower.h>
#include <pspsysmem.h>
#include <stdint.h>
#include <stdio.h>

extern const char _ftext[], _etext[], _end[];
extern int sce_newlib_heap_kb_size;

typedef struct {
    Uint64 received, sent;
    char error[DEBUG_CHANNELS][96];
    Uint32 error_time[DEBUG_CHANNELS];
} Diagnostics;

static SDL_SpinLock lock;
static Diagnostics live;

static Uint32 last_sample, frames, fps_tenths;
static int started, visible, pinned, memory_page;
static Uint32 next_read, next_pinned_read;
static char pinned_total[64], pinned_split[72], pinned_other[48];
enum { DEBUG_ROWS = 17, DEBUG_STEPS = 15, DEBUG_COLUMNS = 144, LINE_WIDTH = 456 };
static const SDL_Color white = { 228, 233, 239, 255 };

unsigned debug_input(unsigned buttons, unsigned push, Uint32 now)
{
    const unsigned shoulders = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;
    static int held, toggled;
    static Uint32 since;
    if ((buttons & shoulders) == shoulders) {
        if (!held) since = now;
        held = 1;
        if (!toggled && now - since >= 3000) {
            visible = !visible;
            next_read = now;
            toggled = 1;
            return 0;
        }
        push &= ~shoulders;
    } else {
        if (held) push &= ~shoulders;
        held = toggled = 0;
    }
    if (visible && (push & PSP_CTRL_START)) debug_toggle_pinned();
    if (visible && (push & PSP_CTRL_SQUARE)) {
        memory_page = !memory_page;
        next_read = now;
    }
    return visible ? 0 : push;
}

int debug_is_visible(void)
{
    return visible;
}

void debug_traffic(Uint64 received, Uint64 sent)
{
    SDL_AtomicLock(&lock);
    live.received += received;
    live.sent += sent;
    SDL_AtomicUnlock(&lock);
}

void debug_error(DebugChannel channel, const char *message)
{
    Uint32 now = SDL_GetTicks();
    SDL_AtomicLock(&lock);
    SDL_strlcpy(live.error[channel], message, sizeof(live.error[channel]));
    live.error_time[channel] = now;
    SDL_AtomicUnlock(&lock);
}

void debug_frame(Uint32 now)
{
    if (!started) {
        started = 1;
        last_sample = now;
        return;
    }
    ++frames;
    Uint32 elapsed = now - last_sample;
    if (elapsed < 1000) return;

    fps_tenths = frames * 10000 / elapsed;
    frames = 0;
    last_sample = now;
}

static void line(const char *text, int y)
{
    label(text, FONT_DIAGNOSTICS, white, 12, y, LINE_WIDTH, 1);
}

static double mib(size_t bytes)
{
    return bytes / (1024.0 * 1024.0);
}

static size_t code_size(void)
{
    return (uintptr_t)_etext - (uintptr_t)_ftext;
}

static void memory_lines(char *free_ram, char *app_ram, char *system_ram, size_t cap)
{
    const size_t psp1000_ram = 32 * 1024 * 1024;
    size_t module = (uintptr_t)_end - (uintptr_t)_ftext;
    size_t heap_capacity = (size_t)sce_newlib_heap_kb_size * 1024;
    struct mallinfo heap = mallinfo();
    size_t free_bytes = sceKernelTotalFreeMemSize();
    size_t largest = sceKernelMaxFreeMemSize();
    size_t accounted = free_bytes + module + heap_capacity;
    snprintf(free_ram, cap, "Free user RAM %.2f MiB    Largest block %.2f MiB",
        mib(free_bytes), mib(largest));
    snprintf(app_ram, cap, "App %.2f MiB (code/data + heap)    Heap %.2f / %.2f MiB",
        mib(module + heap.uordblks), mib(heap.uordblks), mib(heap_capacity));
    if (accounted <= psp1000_ram)
        snprintf(system_ram, cap, "System + other ~%.2f MiB (32 MiB PSP-1000)",
            mib(psp1000_ram - accounted));
    else snprintf(system_ram, cap, "System + other -- (32 MiB estimate unavailable)");
}

static void read_step(Downloads *downloads, char rows[][DEBUG_COLUMNS], unsigned step,
    unsigned power, int brightness, Uint32 now)
{
    Network *net = downloads->net;
    static Diagnostics sample;
    static Uint32 traffic_at;
    static int battery, ac, charging, temperature, percent, volts;
    switch (step) {
        case 0:
            snprintf(rows[0], DEBUG_COLUMNS, "FPS %u.%u    CPU %d MHz    Uptime %u s",
                (unsigned)(fps_tenths / 10), (unsigned)(fps_tenths % 10),
                scePowerGetCpuClockFrequencyInt(), (unsigned)(now / 1000));
            break;
        case 1:
            memory_lines(rows[1], rows[2], rows[3], DEBUG_COLUMNS);
            break;
        case 2: {
            if (!SDL_AtomicTryLock(&lock)) break;
            Uint64 received = live.received - sample.received, sent = live.sent - sample.sent;
            sample = live;
            SDL_AtomicUnlock(&lock);
            Uint32 elapsed = now - traffic_at;
            Uint64 rx = traffic_at && elapsed ? received * 1000 / elapsed : 0;
            Uint64 tx = traffic_at && elapsed ? sent * 1000 / elapsed : 0;
            traffic_at = now;
            snprintf(rows[4], DEBUG_COLUMNS, "RX  %llu B/s    Total %llu B",
                (unsigned long long)rx, (unsigned long long)sample.received);
            snprintf(rows[5], DEBUG_COLUMNS, "TX  %llu B/s    Total %llu B",
                (unsigned long long)tx, (unsigned long long)sample.sent);
            break;
        }
        case 3: {
            union SceNetApctlInfo ip = {0};
            int ready = network_online(net);
            if (ready)
                sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &ip);
            snprintf(rows[6], DEBUG_COLUMNS, "Wi-Fi %s    IP %s",
                ready ? "connected" : "offline", ip.ip[0] ? ip.ip : "--");
            break;
        }
        case 4:
            if (SDL_TryLockMutex(net->lock) != 0) break;
            snprintf(rows[7], DEBUG_COLUMNS, "Steam %s    Friends %d    Achievements %d",
                SDL_AtomicGet(&net->busy) ? "busy" : "idle", net->count, net->achievement_count);
            snprintf(rows[8], DEBUG_COLUMNS, "Status: %.130s", net->status[0] ? net->status : "--");
            SDL_UnlockMutex(net->lock);
            break;
        case 5: {
            const char *bridge = "unavailable";
            if (downloads->lock) {
                if (SDL_TryLockMutex(downloads->lock) != 0) break;
                if (!downloads->bridge_enabled) bridge = "off";
                else if (!downloads->code[0]) bridge = "unpaired";
                else if (!downloads->enabled) bridge = "paired / bar off";
                else if (downloads->status.state < 0) bridge = "waiting";
                else if (downloads->status.state == 0) bridge = "idle";
                else if (downloads->status.state == 1) bridge = "downloading";
                else bridge = "updating files";
                SDL_UnlockMutex(downloads->lock);
            }
            snprintf(rows[9], DEBUG_COLUMNS, "Bridge %s", bridge);
            break;
        }
        case 6: battery = scePowerIsBatteryExist() > 0; break;
        case 7: ac = scePowerIsPowerOnline() > 0; break;
        case 8: if (battery) percent = scePowerGetBatteryLifePercent(); break;
        case 9: if (battery) temperature = scePowerGetBatteryTemp(); break;
        case 10: charging = battery && panel_power_is_charging(power, ac, percent); break;
        case 11:
            if (battery) {
                volts = scePowerGetBatteryVolt();
                char temp[16] = "--";
                if (temperature >= 0 && temperature <= 100) snprintf(temp, sizeof(temp), "%d C", temperature);
                snprintf(rows[10], DEBUG_COLUMNS, "Battery %d%%    %s    %d mV    %s%s",
                    percent, temp, volts, charging && !(power & POWER_CHARGE_HELD) ?
                        "charging" : ac ? "AC" : "battery power",
                    power & POWER_CHARGE_HELD ? " (cap held)" :
                    power & POWER_CHARGE_ERROR ? " (charge error)" :
                    power & POWER_CHARGE_HW_VALID ? " (SYSCON)" : "");
            } else snprintf(rows[10], DEBUG_COLUMNS, "Battery absent    Power %s", ac ? "AC" : "--");
            break;
        case 12: {
            static const char *channels[] = { "API", "CDN", "Bridge" };
            for (int i = 0; i < DEBUG_CHANNELS; ++i) {
                if (sample.error[i][0])
                    snprintf(rows[11 + i], DEBUG_COLUMNS, "%s error (%us ago): %s", channels[i],
                        (unsigned)((now - sample.error_time[i]) / 1000), sample.error[i]);
                else snprintf(rows[11 + i], DEBUG_COLUMNS, "%s error: --", channels[i]);
            }
            break;
        }
        case 13:
            if (brightness) snprintf(rows[14], DEBUG_COLUMNS, "Brightness %d%%", brightness);
            else SDL_strlcpy(rows[14], "Brightness system", DEBUG_COLUMNS);
            break;
        case 14: {
            unsigned textures;
            size_t texture_bytes = view_texture_memory(&textures);
            size_t code = code_size();
            snprintf(rows[15], DEBUG_COLUMNS, "Textures %u KiB RAM + %u KiB VRAM (%u)",
                (unsigned)((texture_bytes + 1023) / 1024),
                (unsigned)((view_vram_texture_memory() + 1023) / 1024), textures);
            snprintf(rows[16], DEBUG_COLUMNS, "App code %.2f MiB (includes linked libraries)", mib(code));
            break;
        }
    }
}

static void draw_memory_page(Uint32 now)
{
    static char rows[13][DEBUG_COLUMNS];
    if (SDL_TICKS_PASSED(now, next_read)) {
        MemoryProfile sample;
        next_read = now + 1000;
        if (memory_profile_read(&sample)) {
            static const char *names[] = {"General", "Fonts / rasterization", "HTTPS / transfer",
                "Image decode", "Steam JSON", "Texture allocations"};
            size_t fixed = ((uintptr_t)_end - (uintptr_t)_ftext) - code_size();
            struct mallinfo heap = mallinfo();
            size_t used = heap.uordblks > 0 ? (size_t)heap.uordblks : 0;
            size_t tracked = 0;
            int order[MEM_GROUPS];
            for (int i = 0; i < MEM_GROUPS; ++i) {
                tracked += sample.live[i];
                int j = i;
                while (j > 0 && sample.peak[order[j-1]] < sample.peak[i]) {
                    order[j] = order[j-1];
                    --j;
                }
                order[j] = i;
            }
            snprintf(rows[0], DEBUG_COLUMNS, "Heap used %.2f MiB   Tracked %.2f MiB", mib(used), mib(tracked));
            snprintf(rows[1], DEBUG_COLUMNS, "Unattributed / allocator overhead ~%u KiB",
                (unsigned)((used > tracked ? used - tracked : 0) / 1024));
            for (int i = 0; i < MEM_GROUPS; ++i) {
                int group = order[i];
                snprintf(rows[2+i], DEBUG_COLUMNS, "%s: %u KiB now   %u KiB peak", names[group],
                    (unsigned)((sample.live[group] + 1023) / 1024),
                    (unsigned)((sample.peak[group] + 1023) / 1024));
            }
            snprintf(rows[8], DEBUG_COLUMNS, "Fixed data / buffers %.2f MiB   Code %.2f MiB",
                mib(fixed), mib(code_size()));
            snprintf(rows[9], DEBUG_COLUMNS, "Fixed subset: Steam / Bridge %u KiB   Profiler %u KiB",
                (unsigned)((sizeof(Network) + sizeof(Downloads)) / 1024),
                (unsigned)(memory_profile_table_size() / 1024));
            snprintf(rows[10], DEBUG_COLUMNS, "App module + used heap %.2f MiB", mib(fixed + code_size() + used));
            PspGpuListInfo gpu = psp_gpu_list_info();
            snprintf(rows[11], DEBUG_COLUMNS, "GPU peak %u KiB   Fixed %u KiB   Splits %u   Extra %u",
                (gpu.peak + 1023) / 1024, gpu.capacity / 1024, gpu.restarts, gpu.expanded);
            if (sample.missed)
                snprintf(rows[12], DEBUG_COLUMNS, "Tracking missed %u events", sample.missed);
        }
    }
    box(0, 0, 480, 272, (SDL_Color){24, 26, 29, 255}, .84f);
    line("debug.info / Memory   (heap groups sorted by peak)", 8);
    for (unsigned i = 0; i < SDL_arraysize(rows); ++i) line(rows[i], 28 + 16 * i);
    line("Square: Overview    START: Toggle FPS + RAM    L + R (3 s): Return", 249);
}

void debug_draw(Downloads *downloads, unsigned power, int brightness, Uint32 now)
{
    if (memory_page) {
        draw_memory_page(now);
        return;
    }
    static char rows[DEBUG_ROWS][DEBUG_COLUMNS], displayed[DEBUG_ROWS][DEBUG_COLUMNS];
    static unsigned step, cursor;
    if (SDL_TICKS_PASSED(now, next_read)) {
        // Keep PSP calls and texture creation on separate frames.
        read_step(downloads, rows, step, power, brightness, now);
        step = (step + 1) % DEBUG_STEPS;
        next_read = now + 65;
    } else {
        for (unsigned i = 0; i < DEBUG_ROWS; ++i) {
            unsigned index = (cursor + i) % DEBUG_ROWS;
            if (!strcmp(displayed[index], rows[index])) continue;
            SDL_strlcpy(displayed[index], rows[index], DEBUG_COLUMNS);
            cursor = (index + 1) % DEBUG_ROWS;
            break;
        }
    }

    const SDL_Color overlay = { 24, 26, 29, 255 };
    box(0, 0, 480, 272, overlay, 0.78f);
    line("debug.info", 8);
    for (int i = 0; i < DEBUG_ROWS; ++i) line(displayed[i], 25 + 13 * i);
    line(pinned ? "START: Hide FPS + RAM    Square: Memory    L + R (3 s): Return" :
        "START: Show FPS + RAM    Square: Memory    L + R (3 s): Return", 249);
}

void debug_toggle_pinned(void)
{
    pinned = !pinned;
    next_pinned_read = 0;
}

int debug_is_pinned(void)
{
    return pinned;
}

void debug_draw_pinned(void)
{
    if (!pinned) return;
    Uint32 now = SDL_GetTicks();
    if (!next_pinned_read || SDL_TICKS_PASSED(now, next_pinned_read)) {
        next_pinned_read = now + 1000;
        struct mallinfo heap = mallinfo();
        size_t module = (uintptr_t)_end - (uintptr_t)_ftext;
        size_t total = module + (heap.uordblks > 0 ? (size_t)heap.uordblks : 0);
        size_t code = code_size();
        unsigned count;
        size_t textures = view_texture_memory(&count);
        size_t other = total > code + textures ? total - code - textures : 0;
        snprintf(pinned_total, sizeof(pinned_total), "%u FPS  |  App %.2f MiB",
            (unsigned)((fps_tenths + 5) / 10), mib(total));
        snprintf(pinned_split, sizeof(pinned_split), "Code %.2f  Tex %.2f", mib(code), mib(textures));
        snprintf(pinned_other, sizeof(pinned_other), "Other %.2f MiB", mib(other));
    }
    const SDL_Color overlay = {24, 26, 29, 255};
    box(176, 3, 184, 39, overlay, .86f);
    label(pinned_total, FONT_DIAGNOSTICS, palette->accent, 182, 3, 172, 1);
    label(pinned_split, FONT_DIAGNOSTICS, white, 182, 16, 172, 1);
    label(pinned_other, FONT_DIAGNOSTICS, white, 182, 29, 172, 1);
}
