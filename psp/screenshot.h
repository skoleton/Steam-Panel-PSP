#ifndef STEAM_PANEL_SCREENSHOT_H
#define STEAM_PANEL_SCREENSHOT_H

#ifdef STEAM_PANEL_DEV
void screenshot_capture(const char *folder);
void screenshot_poll(int exiting);
#endif

#endif
