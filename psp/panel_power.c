#include "panel_power.h"
#include <pspkernel.h>
#include <psppower.h>

int panel_power_is_charging(unsigned status, int on_ac, int percent)
{
    static int capacity = -1, gained;
    static u32 sampled_at, gained_at;
    if (!on_ac || percent < 0 || percent > 100 || (status & POWER_CHARGE_HELD)) {
        capacity = -1;
        gained = 0;
        return 0;
    }
    int reported = scePowerIsBatteryCharging() > 0;
    if (percent == 100) {
        capacity = -1;
        gained = 0;
        return (status & POWER_CHARGE_HW_VALID) ?
            (status & POWER_CHARGE_HW_ACTIVE) != 0 : reported;
    }
    u32 now = sceKernelGetSystemTimeLow();
    if (capacity < 0 || now - sampled_at >= 1000000) {
        int current = scePowerGetBatteryRemainCapacity();
        if (current >= 0 && capacity >= 0) {
            if (current > capacity) {
                gained = 1;
                gained_at = now;
            } else if (current < capacity) gained = 0;
        }
        capacity = current;
        sampled_at = now;
    }
    if (gained && now - gained_at < 120000000) return 1;
    if (status & POWER_CHARGE_HW_VALID) return (status & POWER_CHARGE_HW_ACTIVE) != 0;
    return reported;
}

extern SceUID kuKernelLoadModule(const char *, int, SceKernelLMOption *);

static PanelPowerEvents events;
static int started;
static u32 last_command, last_send;

int panel_power_open(const char *module_path)
{
    // PPSSPP has no hardware backlight or charger.
    if (sceIoDevctl("emulator:", 3, NULL, 0, NULL, 0) == 0) return 0;
    SceIoStat stat;
    if (sceIoGetstat(module_path, &stat) < 0) return 0;
    events.command = sceKernelCreateEventFlag("Steam Panel power commands", 0, 0, NULL);
    if (events.command < 0) return 0;
    events.status = sceKernelCreateEventFlag("Steam Panel power status", 0, 0, NULL);
    if (events.status >= 0) {
        SceKernelLMOption option = {0};
        option.size = sizeof(option);
        option.mpidtext = PSP_MEMORY_PARTITION_KERNEL;
        option.mpiddata = PSP_MEMORY_PARTITION_KERNEL;
        SceUID module = kuKernelLoadModule(module_path, 0, &option);
        if (module >= 0) {
            int status;
            if (sceKernelStartModule(module, sizeof(events), &events, &status, NULL) >= 0 && status == 0) {
                started = 1;
                SceUInt timeout = 250000;
                return sceKernelWaitEventFlag(events.status, POWER_READY, 0, NULL, &timeout) >= 0;
            }
            sceKernelUnloadModule(module);
        }
        sceKernelDeleteEventFlag(events.status);
    }
    sceKernelDeleteEventFlag(events.command);
    return 0;
}

unsigned panel_power_update(int brightness, int limit, int high, int low, int saver_clock_index)
{
    if (!started) return 0;
    unsigned command = POWER_PULSE | ((unsigned)brightness << 14) |
        ((unsigned)high << 7) | (unsigned)low;
    if (limit) command |= POWER_LIMIT;
    if (saver_clock_index >= 0 && saver_clock_index <= PANEL_SAVER_NETWORK_CLOCK)
        command |= POWER_SAVER | ((unsigned)saver_clock_index << POWER_SAVER_CLOCK_SHIFT);
    if (command != last_command) last_send = sceKernelGetSystemTimeLow() - 250000;
    last_command = command;
    panel_power_keepalive();
    u32 status = 0;
    sceKernelPollEventFlag(events.status, POWER_READY, 0, &status);
    return status;
}

void panel_power_keepalive(void)
{
    if (!started || !last_command) return;
    u32 now = sceKernelGetSystemTimeLow();
    if (now - last_send < 250000) return;
    last_send = now;
    sceKernelClearEventFlag(events.command, POWER_RELEASE);
    sceKernelSetEventFlag(events.command, last_command);
}

void panel_power_release(void)
{
    if (!started) return;
    sceKernelClearEventFlag(events.status, ~(u32)POWER_RELEASED);
    sceKernelSetEventFlag(events.command, POWER_RELEASE);
    SceUInt timeout = 350000;
    sceKernelWaitEventFlag(events.status, POWER_RELEASED, 0, NULL, &timeout);
}
