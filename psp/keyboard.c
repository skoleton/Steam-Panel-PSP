#include "keyboard.h"
#include "panel_power.h"
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspnet_apctl.h>
#include <psputility.h>
#include <psputility_netconf.h>
#include <psputility_osk.h>
#include <string.h>

// This list only clears the screen. The utility draws its own dialog after it.
static unsigned int draw_list[1024] __attribute__((aligned(64)));

static void init_common(pspUtilityDialogCommon *common, int size)
{
    common->size = size;
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &common->language);
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_UNKNOWN, &common->buttonSwap);
    common->graphicsThread = 17;
    common->accessThread = 19;
    common->fontThread = 18;
    common->soundThread = 16;
}

static void utility_loop(int (*status)(void), int (*update)(int),
    int (*shutdown)(void), SDL_atomic_t *stop)
{
    int swaps = 0;
    int closing = 0;
    while (!SDL_AtomicGet(stop)) {
        panel_power_keepalive();
        int state = status();
        if (state < 0 || state == PSP_UTILITY_DIALOG_NONE ||
            (closing && state == PSP_UTILITY_DIALOG_FINISHED)) break;
        sceGuStart(GU_DIRECT, draw_list);
        sceGuClearColor(0xff17110d);
        sceGuClear(GU_COLOR_BUFFER_BIT);
        sceGuFinish();
        sceGuSync(0, 0);
        if (state == PSP_UTILITY_DIALOG_VISIBLE) update(1);
        else if (state == PSP_UTILITY_DIALOG_QUIT && !closing) closing = shutdown() >= 0;
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
        ++swaps;
    }
    // Keep SDL's front/back buffer bookkeeping in sync with libGU.
    if ((swaps & 1) && !SDL_AtomicGet(stop)) {
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
    }
}

int system_wifi_select(SDL_atomic_t *stop)
{
    pspUtilityNetconfData data;
    struct pspUtilityNetconfAdhoc adhoc;
    memset(&data, 0, sizeof(data));
    memset(&adhoc, 0, sizeof(adhoc));
    init_common(&data.base, sizeof(data));
    data.action = PSP_NETCONF_ACTION_CONNECTAP;
    data.adhocparam = &adhoc;
    if (sceUtilityNetconfInitStart(&data) < 0) return -1;
    utility_loop(sceUtilityNetconfGetStatus, sceUtilityNetconfUpdate, sceUtilityNetconfShutdownStart, stop);
    int state = 0;
    return !SDL_AtomicGet(stop) && data.base.result == 0 &&
        sceNetApctlGetState(&state) == 0 && state == PSP_NET_APCTL_STATE_GOT_IP;
}

static void utf8_to_utf16(unsigned short *dst, int cap, const char *src)
{
    char *converted = SDL_iconv_string("UTF-16LE", "UTF-8", src, strlen(src) + 1);
    const unsigned char *bytes = (const unsigned char *)converted;
    int i = 0;
    if (bytes)
        for (; i < cap - 1 && (bytes[2 * i] || bytes[2 * i + 1]); ++i)
            dst[i] = bytes[2 * i] | (bytes[2 * i + 1] << 8);
    dst[i] = 0;
    SDL_free(converted);
}

int system_text_input(const char *caption, const char *initial, char *out,
    int capacity, int numeric, SDL_atomic_t *stop)
{
    unsigned short prompt[64], input[40], result[40] = {0};
    SceUtilityOskData field;
    SceUtilityOskParams params;
    if (capacity < 2 || capacity > (int)SDL_arraysize(result)) return -1;
    memset(&field, 0, sizeof(field));
    memset(&params, 0, sizeof(params));
    utf8_to_utf16(prompt, 64, caption);
    utf8_to_utf16(input, capacity, initial);
    field.language = PSP_UTILITY_OSK_LANGUAGE_ENGLISH;
    field.inputtype = PSP_UTILITY_OSK_INPUTTYPE_LATIN_DIGIT;
    if (!numeric) field.inputtype |= PSP_UTILITY_OSK_INPUTTYPE_LATIN_LOWERCASE |
        PSP_UTILITY_OSK_INPUTTYPE_LATIN_UPPERCASE;
    field.lines = 1;
    field.desc = prompt;
    field.intext = input;
    field.outtextlength = capacity;
    field.outtextlimit = capacity - 1;
    field.outtext = result;
    init_common(&params.base, sizeof(params));
    params.datacount = 1;
    params.data = &field;
    if (sceUtilityOskInitStart(&params) < 0) return -1;

    utility_loop(sceUtilityOskGetStatus, sceUtilityOskUpdate, sceUtilityOskShutdownStart, stop);
    if (field.result != PSP_UTILITY_OSK_RESULT_CHANGED || SDL_AtomicGet(stop)) return 0;
    int i = 0;
    for (; i < capacity - 1 && result[i]; ++i) {
        if (result[i] >= 128) return -1;
        out[i] = (char)result[i];
    }
    out[i] = 0;
    memset(result, 0, sizeof(result));
    return 1;
}
