#ifndef STEAM_PANEL_STATUS_NOTICE_H
#define STEAM_PANEL_STATUS_NOTICE_H

#include <SDL.h>

typedef enum { STATUS_SUCCESS, STATUS_UPDATE, STATUS_RECOVERY, STATUS_ERROR, STATUS_LEVELS } StatusLevel;

void status_notice_post(StatusLevel level, const char *message);
void status_notice_resolved(const char *recovery, const char *success);
void status_notice_mute(int enabled);
void status_notice_draw(Uint32 now);

#endif
