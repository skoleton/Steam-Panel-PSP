#ifndef STEAM_PANEL_POWER_H
#define STEAM_PANEL_POWER_H

enum {
    POWER_PULSE = 1u << 24,
    POWER_RELEASE = 1u << 25,
    POWER_LIMIT = 1u << 21,
    POWER_SAVER = 1u << 22,
    POWER_SAVER_CLOCK_SHIFT = 26,
    POWER_SAVER_CLOCK_MASK = 15,
    POWER_READY = 1u << 0,
    POWER_DIMMED = 1u << 1,
    POWER_CHARGE_HELD = 1u << 2,
    POWER_CHARGE_ERROR = 1u << 3,
    POWER_RELEASED = 1u << 4,
    POWER_SYSTEM_RESET = 1u << 5,
    POWER_CHARGE_RESUMING = 1u << 6,
    POWER_SAVER_ERROR = 1u << 7,
    POWER_CHARGE_HW_VALID = 1u << 8,
    POWER_CHARGE_HW_ACTIVE = 1u << 9,
    POWER_CHARGE_RAW_SHIFT = 16,
    POWER_CHARGE_RAW_MASK = 0xffu << POWER_CHARGE_RAW_SHIFT
};

enum {
    PANEL_SAVER_CLOCK_MIN = 6, PANEL_SAVER_CLOCK_COUNT = 10,
    PANEL_SAVER_CLOCK_DEFAULT = PANEL_SAVER_CLOCK_MIN,
    PANEL_SAVER_NETWORK_CLOCK = PANEL_SAVER_CLOCK_COUNT
};

static inline int panel_saver_clock(unsigned index)
{
    static const unsigned char clocks[] = {100, 111, 133, 166};
    if (index == PANEL_SAVER_NETWORK_CLOCK) return 222;
    if (index < PANEL_SAVER_CLOCK_MIN) index = PANEL_SAVER_CLOCK_MIN;
    if (index >= PANEL_SAVER_CLOCK_COUNT) index = PANEL_SAVER_CLOCK_DEFAULT;
    return clocks[index - PANEL_SAVER_CLOCK_MIN];
}

typedef struct {
    int command, status;
} PanelPowerEvents;

int panel_power_open(const char *module_path);
unsigned panel_power_update(int brightness, int limit, int high, int low, int saver_clock_index);
int panel_power_is_charging(unsigned status, int on_ac, int percent);
void panel_power_keepalive(void);
void panel_power_release(void);

#endif
