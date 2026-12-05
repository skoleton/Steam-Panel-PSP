#ifndef STEAM_PANEL_IMAGE_STORE_H
#define STEAM_PANEL_IMAGE_STORE_H
#include <stddef.h>

enum { IMAGE_FRIEND, IMAGE_CARD, IMAGE_BRIDGE };
int image_store_read(const char *folder, int kind, const char *key, void *pixels, size_t size);
int image_store_write(const char *folder, int kind, const char *key, const void *pixels, size_t size);

#endif
