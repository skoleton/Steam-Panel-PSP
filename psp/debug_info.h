#ifndef STEAM_PANEL_DEBUG_INFO_H
#define STEAM_PANEL_DEBUG_INFO_H

#include "downloads.h"

typedef enum { DEBUG_STEAM, DEBUG_CDN, DEBUG_BRIDGE, DEBUG_CHANNELS } DebugChannel;

unsigned debug_input(unsigned buttons, unsigned push, Uint32 now);
int debug_is_visible(void);
void debug_frame(Uint32 now);
void debug_traffic(Uint64 received, Uint64 sent);
void debug_error(DebugChannel channel, const char *message);
void debug_draw(Downloads *downloads, unsigned power, int brightness, Uint32 now);
void debug_toggle_pinned(void);
int debug_is_pinned(void);
void debug_draw_pinned(void);

#endif
