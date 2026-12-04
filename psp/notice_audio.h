#ifndef STEAM_PANEL_NOTICE_AUDIO_H
#define STEAM_PANEL_NOTICE_AUDIO_H

#include <SDL.h>

void notice_audio_init(void);
void notice_audio_play(Uint32 now);
void notice_audio_update(Uint32 now, int enabled);
void notice_audio_close(void);

#endif
