#ifndef STEAM_PANEL_BACKGROUNDS_H
#define STEAM_PANEL_BACKGROUNDS_H

#include "downloads.h"
#include <stdio.h>

enum {
    BACKGROUND_WIDTH = 240, BACKGROUND_HEIGHT = 136,
    BACKGROUND_FRAME_BYTES = BACKGROUND_WIDTH * BACKGROUND_HEIGHT * 2,
    BACKGROUND_PACKED_MAX = BACKGROUND_FRAME_BYTES + 1024,
    BACKGROUND_MAX_RATE = 30,
    BACKGROUND_MAX_FRAMES = 15 * BACKGROUND_MAX_RATE,
    BACKGROUND_FILE_LIMIT = 32 * 1024 * 1024,
    BACKGROUND_TITLE_BYTES = 96, BACKGROUND_FILE_BYTES = 96
};

typedef struct {
    char file[BACKGROUND_FILE_BYTES + 1];
    char title[BACKGROUND_TITLE_BYTES + 1];
} BackgroundEntry;

int background_valid_name(const char *file);
typedef struct {
    Uint32 offsets[BACKGROUND_MAX_FRAMES + 1];
    Uint32 rate;
} BackgroundTimeline;

int background_read(FILE *stream, BackgroundTimeline *timeline, char *title);
void background_path(char *path, size_t capacity, const char *folder, const char *file);

typedef enum {
    BACKGROUND_RECEIVED, BACKGROUND_NO_SENDER, BACKGROUND_TRANSFER_FAILED, BACKGROUND_STORAGE_FAILED
} BackgroundResult;

BackgroundResult background_receive(Network *net, const char *code, char *saved_file, SDL_atomic_t *receiving);

#endif
