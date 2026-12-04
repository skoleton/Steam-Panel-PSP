#ifndef STEAM_PANEL_LOCALE_H
#define STEAM_PANEL_LOCALE_H

enum { LANGUAGE_COUNT = 4 };
typedef enum {
#define X(key, en, cs, ru, ja) TEXT_##key,
#include "locale.inc"
#undef X
    TEXT_COUNT
} TextKey;

const char *tr(TextKey key);
int get_language(void);
void set_language(int index);
extern const char *const language_names[LANGUAGE_COUNT];

#endif
