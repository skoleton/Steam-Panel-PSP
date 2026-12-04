#ifndef STEAM_PANEL_UPDATE_H
#define STEAM_PANEL_UPDATE_H

#include <SDL.h>

#define PANEL_UPDATE_VERSION "1.1.0"
enum UpdateState { UPDATE_IDLE, UPDATE_CHECKING, UPDATE_AVAILABLE, UPDATE_CURRENT,
    UPDATE_DOWNLOADING, UPDATE_INSTALLED, UPDATE_FAILED, UPDATE_NO_ASSET };

typedef struct {
    char folder[360];
    SDL_atomic_t state, command;
} PanelUpdate;

static inline int panel_update_busy(PanelUpdate *update)
{
    int state = SDL_AtomicGet(&update->state);
    return state == UPDATE_CHECKING || state == UPDATE_DOWNLOADING;
}

void panel_update_run(PanelUpdate *update, int automatic);

#endif
