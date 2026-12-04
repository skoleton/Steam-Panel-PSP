#include "locale.h"
#include "update.h"
#include <SDL.h>

const char *const language_names[LANGUAGE_COUNT] = { "English", "Čeština", "Русский", "日本語" };
static SDL_atomic_t selected_language;
static const char *const strings[TEXT_COUNT][LANGUAGE_COUNT] = {
#define X(key, en, cs, ru, ja) [TEXT_##key] = { en, cs, ru, ja },
#include "locale.inc"
#undef X
};

int get_language(void) { return SDL_AtomicGet(&selected_language); }

void set_language(int index)
{
    SDL_AtomicSet(&selected_language, index >= 0 && index < LANGUAGE_COUNT ? index : 0);
}

const char *tr(TextKey key) { return strings[key][get_language()]; }
