#include "favorites.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static uint64_t steam_id(const char *text)
{
    uint64_t id = 0;
    for (int i = 0; i < 17; ++i) {
        if (text[i] < '0' || text[i] > '9') return 0;
        id = 10 * id + (unsigned)(text[i] - '0');
    }
    return text[17] ? 0 : id;
}

static int find(const FavoriteFriends *favorites, uint64_t id)
{
    int first = 0, end = favorites->count;
    while (first < end) {
        int index = first + (end - first) / 2;
        if (favorites->ids[index] < id) first = index + 1;
        else end = index;
    }
    return first;
}

int favorites_contains(const FavoriteFriends *favorites, const char *text)
{
    uint64_t id = steam_id(text);
    int index = find(favorites, id);
    return id && index < favorites->count && favorites->ids[index] == id;
}

static int insert(FavoriteFriends *favorites, uint64_t id, int index)
{
    if (favorites->count == MAX_FRIENDS) return 0;
    memmove(favorites->ids + index + 1, favorites->ids + index,
        (size_t)(favorites->count - index) * sizeof(id));
    favorites->ids[index] = id;
    ++favorites->count;
    return 1;
}

int favorites_toggle(FavoriteFriends *favorites, const char *text)
{
    uint64_t id = steam_id(text);
    if (!id) return 0;
    int index = find(favorites, id);
    if (index >= favorites->count || favorites->ids[index] != id)
        return insert(favorites, id, index);
    --favorites->count;
    memmove(favorites->ids + index, favorites->ids + index + 1,
        (size_t)(favorites->count - index) * sizeof(id));
    return 1;
}

void favorites_read(FavoriteFriends *favorites, const char *path)
{
    FILE *file = fopen(path, "r");
    if (!file) {
        char backup[432];
        snprintf(backup, sizeof(backup), "%s.bak", path);
        file = fopen(backup, "r");
    }
    if (!file) return;
    char line[64];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        uint64_t id = steam_id(line);
        if (!id) continue;
        int index = find(favorites, id);
        if (index >= favorites->count || favorites->ids[index] != id) insert(favorites, id, index);
    }
    fclose(file);
}

int favorites_write(const FavoriteFriends *favorites, const char *path)
{
    char temporary[432], backup[432];
    snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    snprintf(backup, sizeof(backup), "%s.bak", path);
    FILE *file = fopen(temporary, "w");
    if (!file) return 0;
    int ok = 1;
    for (int i = 0; i < favorites->count && ok; ++i)
        ok = fprintf(file, "%017" PRIu64 "\n", favorites->ids[i]) == 18;
    if (fclose(file)) ok = 0;
    if (ok && rename(temporary, path) == 0) {
        remove(backup);
        return 1;
    }
    // FAT implementations may reject renaming over an existing file.
    file = ok ? fopen(path, "r") : NULL;
    if (file) {
        fclose(file);
        remove(backup);
        if (rename(path, backup) == 0) {
            if (rename(temporary, path) == 0) {
                remove(backup);
                return 1;
            }
            rename(backup, path);
        }
    }
    remove(temporary);
    return 0;
}
