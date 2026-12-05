#include "panel_power.h"
#include <pspctrl.h>
#include <pspdisplay_kernel.h>
#include <pspkernel.h>
#include <psppower.h>

PSP_MODULE_INFO("SteamPanelPower", PSP_MODULE_KERNEL, 1, 0);

extern int sceSysconCtrlCharge(unsigned char allow);
extern int sceSysconCtrlLED(int led, int enabled);
extern int sceSysconGetPowerSupplyStatus(int *status);

static PanelPowerEvents events;
static int held, charge_known, original_brightness = -1;
static int recently_resumed, charge_retry, previous_high;
static u32 resumed_at, last_charge_attempt;
static unsigned charger_flags;

static unsigned read_charger(void)
{
    // SYSCON reports the actual charger state in power-supply bit 7.
    int status;
    if (sceSysconGetPowerSupplyStatus(&status) < 0) return 0;
    return POWER_CHARGE_HW_VALID | ((status & 0x80) ? POWER_CHARGE_HW_ACTIVE : 0) |
        (((unsigned)status << POWER_CHARGE_RAW_SHIFT) & POWER_CHARGE_RAW_MASK);
}

static unsigned update_clock_and_leds(int target, int saver, int idle, u32 now)
{
    enum { LED_COUNT = 3 };
    static int previous_target, previous_saver, previous_idle, original_cpu, original_bus, changed_cpu;
    static unsigned led_mask, result;
    static u32 applied_at;
    if (target == previous_target && saver == previous_saver && idle == previous_idle &&
        now - applied_at < 1000000) return result;
    previous_target = target;
    previous_saver = saver;
    previous_idle = idle;
    applied_at = now;
    result = 0;
    int bus = idle ? scePowerGetBusClockFrequencyInt() : 0;
    if (!target) {
        if (changed_cpu) {
            if (scePowerSetCpuClockFrequency(original_cpu) >= 0) changed_cpu = 0;
            else result = POWER_SAVER_ERROR;
        }
        if (!changed_cpu) original_cpu = 0;
    } else {
        int cpu = scePowerGetCpuClockFrequencyInt();
        if (cpu > 0) {
            if (!original_cpu) original_cpu = cpu;
            int desired = saver || target < original_cpu ? target : original_cpu;
            if (cpu < desired - 1 || cpu > desired + 1) {
                if (scePowerSetCpuClockFrequency(desired) < 0) result = POWER_SAVER_ERROR;
                else {
                    changed_cpu = 1;
                    int actual = scePowerGetCpuClockFrequencyInt();
                    if (actual < desired - 1 || actual > desired + 1) result = POWER_SAVER_ERROR;
                }
            }
        } else result = POWER_SAVER_ERROR;
    }

    if (idle) {
        if (bus > 111) {
            if (!original_bus) original_bus = bus;
            if (scePowerSetBusClockFrequency(111) < 0) result = POWER_SAVER_ERROR;
        }
    } else if (original_bus) {
        if (scePowerSetBusClockFrequency(original_bus) >= 0) original_bus = 0;
        else result = POWER_SAVER_ERROR;
    }

    // Firmware can re-enable LEDs on resume or after a power cable change.
    for (int led = 0; led < LED_COUNT; ++led) {
        unsigned bit = 1u << led;
        if (!saver && !(led_mask & bit)) continue;
        if (sceSysconCtrlLED(led, !saver) < 0) result = POWER_SAVER_ERROR;
        else if (saver) led_mask |= bit;
        else led_mask &= ~bit;
    }
    return result;
}

static unsigned apply_charge(int pause, int force)
{
    if ((force || !charge_known || pause != held) && sceSysconCtrlCharge(pause ? 0 : 1) < 0)
        return POWER_CHARGE_ERROR | (held ? POWER_CHARGE_HELD : 0);
    held = pause;
    charge_known = 1;
    return held ? POWER_CHARGE_HELD : 0;
}

static unsigned allow_charge_below_cap(void)
{
    if (!held && (charger_flags & POWER_CHARGE_HW_ACTIVE)) {
        // Avoid rewriting the charger while it is already charging.
        charge_known = 1;
        charge_retry = recently_resumed = 0;
        return 0;
    }
    int starting = held || !charge_known;
    u32 now = sceKernelGetSystemTimeLow();
    // SYSCON can accept the command before charging actually starts.
    int retry = charge_retry && now - last_charge_attempt >= 5000000;
    unsigned status = apply_charge(0, retry);
    if (starting || retry) last_charge_attempt = now;
    if (!status) {
        if (starting) {
            recently_resumed = charge_retry = 1;
            resumed_at = now;
        }
    }
    return status;
}

static unsigned update_charge(int enabled, int high, int low)
{
    if (scePowerIsPowerOnline() <= 0 || scePowerIsBatteryExist() <= 0) {
        charger_flags = 0;
        recently_resumed = charge_retry = 0;
        previous_high = 0;
        unsigned status = held ? apply_charge(0, 0) : 0;
        charge_known = 0;
        return status;
    }
    unsigned previous_charger = charger_flags;
    charger_flags = read_charger();
    if (!held && (previous_charger & POWER_CHARGE_HW_ACTIVE) &&
        (charger_flags & (POWER_CHARGE_HW_VALID | POWER_CHARGE_HW_ACTIVE)) ==
            POWER_CHARGE_HW_VALID) charge_known = 0;
    if (!enabled || high > 100 || low < 1 || low >= high) {
        recently_resumed = charge_retry = 0;
        previous_high = 0;
        // Release only a pause this module acquired.
        if (held) return apply_charge(0, 0);
        charge_known = 0;
        return 0;
    }

    int same_cap = high == previous_high;
    previous_high = high;
    int percent = scePowerGetBatteryLifePercent();
    if (percent < 0 || percent > 100) {
        recently_resumed = charge_retry = 0;
        return apply_charge(0, 0) | POWER_CHARGE_ERROR;
    }
    if (percent >= high || (same_cap && charge_known && held && percent > low)) {
        recently_resumed = charge_retry = 0;
        return apply_charge(1, 0);
    }
    // Below the cap, preserve active charging or request a resume if needed.
    return allow_charge_below_cap();
}

static unsigned set_brightness(int target)
{
    int level = 0, mode = 0;
    if (target < 1 || target > 100) {
        if (original_brightness >= 1) sceDisplaySetBrightness(original_brightness, 0);
        original_brightness = -1;
        return 0;
    }
    sceDisplayGetBrightness(&level, &mode);
    if (original_brightness < 0 && level > 0) original_brightness = level;
    if (level != target) {
        sceDisplaySetBrightness(target, 0);
        sceDisplayGetBrightness(&level, &mode);
    }
    if (level == target) return POWER_DIMMED;
    if (original_brightness >= 1) sceDisplaySetBrightness(original_brightness, 0);
    original_brightness = -1;
    return 0;
}

static int power_worker(SceSize size, void *arg)
{
    (void)size;
    (void)arg;
    sceKernelSetEventFlag(events.status, POWER_READY);
    u32 last_pulse = sceKernelGetSystemTimeLow();
    int last_target = 0, last_saver = 0, native_reset = 0;
    unsigned status = 0;
    for (;;) {
        u32 command = 0;
        SceUInt timeout = last_target && !last_saver && !native_reset ? 12000 : 250000;
        int received = sceKernelWaitEventFlag(events.command, POWER_PULSE | POWER_RELEASE,
            PSP_EVENT_WAITOR | PSP_EVENT_WAITCLEAR, &command, &timeout) >= 0;
        if (last_target && !last_saver && !native_reset) {
            SceCtrlData pad;
            if (sceCtrlPeekBufferPositive(&pad, 1) > 0 && (pad.Buttons & PSP_CTRL_SCREEN)) {
                int level = 0, mode = 0;
                sceDisplayGetBrightness(&level, &mode);
                // Preserve a new level if firmware already handled the button.
                if (level != last_target) original_brightness = -1;
                set_brightness(0);
                native_reset = 1;
                status = (status & ~POWER_DIMMED) | POWER_SYSTEM_RESET;
                sceKernelClearEventFlag(events.status, 0);
                sceKernelSetEventFlag(events.status, POWER_READY | status);
            }
        }
        u32 now = sceKernelGetSystemTimeLow();
        if (!received && now - last_pulse < 3500000) continue;
        if (!received || (command & POWER_RELEASE)) {
            status = update_charge(0, 0, 0) | update_clock_and_leds(0, 0, 0, now);
            set_brightness(0);
            last_target = 0;
            last_saver = 0;
            last_pulse = now;
            sceKernelClearEventFlag(events.status, 0);
            sceKernelSetEventFlag(events.status, POWER_READY | status | (native_reset ? POWER_SYSTEM_RESET : 0) |
                (status & (POWER_CHARGE_ERROR | POWER_SAVER_ERROR) ? 0 : POWER_RELEASED));
            if (received && !(status & (POWER_CHARGE_ERROR | POWER_SAVER_ERROR))) break;
            continue;
        }
        last_pulse = now;
        last_saver = (command & POWER_SAVER) != 0;
        last_target = last_saver ? 1 : (command >> 14) & 127;
        // A zero target acknowledges the button and ends the override.
        if (!last_target || last_saver) native_reset = 0;
        status = update_charge((command & POWER_LIMIT) != 0, (command >> 7) & 127, command & 127);
        if (recently_resumed && sceKernelGetSystemTimeLow() - resumed_at >= 30000000)
            recently_resumed = 0;
        if (recently_resumed && !status) status |= POWER_CHARGE_RESUMING;
        status |= charger_flags;
        int idle = !last_saver && (command & POWER_IDLE_CLOCK);
        int target = last_saver ? PANEL_EXTREME_CPU_MHZ : idle ? 222 : 0;
        status |= update_clock_and_leds(target, last_saver, idle, now);
        status |= native_reset ? POWER_SYSTEM_RESET : set_brightness(last_target);
        sceKernelClearEventFlag(events.status, 0);
        sceKernelSetEventFlag(events.status, POWER_READY | status);
    }
    return 0;
}

int module_start(SceSize size, void *arg)
{
    if (size != sizeof(events) || !arg) return 1;
    events = *(const PanelPowerEvents *)arg;
    SceUID thread = sceKernelCreateThread("Steam Panel power", power_worker, 0x28, 0x3000, 0, NULL);
    if (thread < 0) return 1;
    if (sceKernelStartThread(thread, 0, NULL) >= 0) return 0;
    sceKernelDeleteThread(thread);
    return 1;
}
