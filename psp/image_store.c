#include "image_store.h"
#include <pspiofilemgr.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t image_hash(const char *key)
{
    uint64_t value = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)key; *p; ++p)
        value = (value ^ *p) * UINT64_C(1099511628211);
    return value;
}

static void image_path(const char *folder, int kind, uint64_t hash, unsigned bank, char *path, size_t size)
{
    // Use two independently indexed slots to avoid evicting current images on a collision.
    unsigned slots = kind == IMAGE_CARD ? 512 : 256;
    unsigned index = (unsigned)(hash >> (bank * 32)) % slots;
    snprintf(path, size, "%s/ImageCache/%d-%03x.dat", folder, kind, bank * slots + index);
}

int image_store_read(const char *folder, int kind, const char *key, void *pixels, size_t size)
{
    char path[420];
    uint64_t hash = image_hash(key), saved;
    for (unsigned bank = 0; bank < 2; ++bank) {
        image_path(folder, kind, hash, bank, path, sizeof(path));
        FILE *file = fopen(path, "rb");
        if (!file) continue;
        int ok = fread(&saved, sizeof(saved), 1, file) == 1 && hash == saved &&
            fread(pixels, 1, size, file) == size && fgetc(file) == EOF;
        fclose(file);
        if (ok) return 1;
    }
    return 0;
}

int image_store_write(const char *folder, int kind, const char *key, const void *pixels, size_t size)
{
    char path[420], tmp[428], directory[420];
    uint64_t hash = image_hash(key);
    snprintf(directory, sizeof(directory), "%s/ImageCache", folder);
    sceIoMkdir(directory, 0777);
    unsigned bank;
    for (bank = 0; bank < 2; ++bank) {
        image_path(folder, kind, hash, bank, path, sizeof(path));
        FILE *existing = fopen(path, "rb");
        if (!existing) break;
        uint64_t saved;
        int reuse = fread(&saved, sizeof(saved), 1, existing) != 1 || saved == hash;
        fclose(existing);
        if (reuse) break;
    }
    if (bank == 2) image_path(folder, kind, hash, 0, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *file = fopen(tmp, "wb");
    if (!file) return 0;
    int ok = fwrite(&hash, sizeof(hash), 1, file) == 1 && fwrite(pixels, 1, size, file) == size;
    if (fclose(file)) ok = 0;
    if (ok) {
        sceIoRemove(path);
        ok = sceIoRename(tmp, path) >= 0;
    }
    if (!ok) sceIoRemove(tmp);
    return ok;
}
