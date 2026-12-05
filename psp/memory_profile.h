#ifndef STEAM_PANEL_MEMORY_PROFILE_H
#define STEAM_PANEL_MEMORY_PROFILE_H
#include <stddef.h>

typedef enum {
    MEM_GENERAL, MEM_FONT, MEM_HTTPS, MEM_IMAGE, MEM_JSON, MEM_TEXTURE, MEM_GROUPS
} MemoryGroup;

typedef struct {
    size_t live[MEM_GROUPS], peak[MEM_GROUPS];
    unsigned missed;
} MemoryProfile;

MemoryGroup memory_group_set(MemoryGroup group);
void memory_group_restore(MemoryGroup *prior);
int memory_profile_read(MemoryProfile *out);
size_t memory_profile_table_size(void);

#define MEMORY_SCOPE(group) \
    MemoryGroup memory_prior __attribute__((cleanup(memory_group_restore))) = memory_group_set(group)
#endif
