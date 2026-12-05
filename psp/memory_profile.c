#include "memory_profile.h"
#include <SDL.h>
#include <pspthreadman.h>
#include <stdint.h>

enum { BLOCKS = 8192, THREADS = 12 };
static SDL_SpinLock lock;
static MemoryProfile stats;
static struct { void *address; size_t bytes; MemoryGroup group; } blocks[BLOCKS];
static struct { SceUID id; MemoryGroup group; } threads[THREADS];

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);
void *__real_memalign(size_t align, size_t size);
void __real_free(void *ptr);

MemoryGroup memory_group_set(MemoryGroup group)
{
    SceUID id = sceKernelGetThreadId();
    MemoryGroup previous = MEM_GENERAL;
    int empty = -1;
    SDL_AtomicLock(&lock);
    for (int i = 0; i < THREADS; ++i) {
        if (threads[i].id == id && threads[i].group != MEM_GENERAL) {
            previous = threads[i].group;
            empty = i;
            break;
        }
        if (empty < 0 && threads[i].group == MEM_GENERAL) empty = i;
    }
    if (empty >= 0) {
        threads[empty].id = id;
        threads[empty].group = group;
    } else ++stats.missed;
    SDL_AtomicUnlock(&lock);
    return previous;
}

void memory_group_restore(MemoryGroup *prior)
{
    memory_group_set(*prior);
}

static unsigned bucket(uintptr_t address)
{
    return (unsigned)((address >> 3) * UINT32_C(2654435761) >> 19) & (BLOCKS - 1);
}

static size_t forget(uintptr_t address, MemoryGroup *group)
{
    if (!address) return 0;
    unsigned hole = bucket(address);
    size_t bytes = 0;
    SDL_AtomicLock(&lock);
    for (unsigned i = 0; i < BLOCKS; ++i, hole = (hole + 1) & (BLOCKS - 1)) {
        if (!blocks[hole].address) break;
        if ((uintptr_t)blocks[hole].address != address) continue;
        *group = blocks[hole].group;
        bytes = blocks[hole].bytes;
        stats.live[*group] -= bytes;
        blocks[hole].address = NULL;
        // Move entries whose probe sequence passed the deleted slot.
        for (unsigned scan = (hole + 1) & (BLOCKS - 1); blocks[scan].address;
                scan = (scan + 1) & (BLOCKS - 1)) {
            unsigned home = bucket((uintptr_t)blocks[scan].address);
            if (((hole - home) & (BLOCKS - 1)) >= ((scan - home) & (BLOCKS - 1))) continue;
            blocks[hole] = blocks[scan];
            hole = scan;
            blocks[hole].address = NULL;
        }
        break;
    }
    SDL_AtomicUnlock(&lock);
    return bytes;
}

static void remember(void *ptr, size_t bytes, MemoryGroup group)
{
    if (!ptr || !bytes) return;
    unsigned start = bucket((uintptr_t)ptr);
    SceUID id = sceKernelGetThreadId();
    SDL_AtomicLock(&lock);
    if (group == MEM_GROUPS) {
        group = MEM_GENERAL;
        for (int i = 0; i < THREADS; ++i) {
            if (threads[i].id == id && threads[i].group != MEM_GENERAL) {
                group = threads[i].group;
                break;
            }
        }
    }
    for (unsigned i = 0; i < BLOCKS; ++i) {
        unsigned index = (start + i) & (BLOCKS - 1);
        if (blocks[index].address) continue;
        blocks[index].address = ptr;
        blocks[index].bytes = bytes;
        blocks[index].group = group;
        stats.live[group] += bytes;
        if (stats.live[group] > stats.peak[group]) stats.peak[group] = stats.live[group];
        SDL_AtomicUnlock(&lock);
        return;
    }
    ++stats.missed;
    SDL_AtomicUnlock(&lock);
}

void *__wrap_malloc(size_t size)
{
    void *ptr = __real_malloc(size);
    remember(ptr, size, MEM_GROUPS);
    return ptr;
}

void *__wrap_calloc(size_t count, size_t size)
{
    void *ptr = __real_calloc(count, size);
    remember(ptr, count * size, MEM_GROUPS);
    return ptr;
}

void *__wrap_memalign(size_t align, size_t size)
{
    void *ptr = __real_memalign(align, size);
    remember(ptr, size, MEM_GROUPS);
    return ptr;
}

void *__wrap_realloc(void *ptr, size_t size)
{
    MemoryGroup prior = MEM_GROUPS;
    size_t old_size = forget((uintptr_t)ptr, &prior);
    void *updated = __real_realloc(ptr, size);
    if (updated) remember(updated, size, prior);
    else if (size && old_size) remember(ptr, old_size, prior);
    return updated;
}

void __wrap_free(void *ptr)
{
    MemoryGroup prior;
    forget((uintptr_t)ptr, &prior);
    __real_free(ptr);
}

int memory_profile_read(MemoryProfile *out)
{
    if (!SDL_AtomicTryLock(&lock)) return 0;
    *out = stats;
    SDL_AtomicUnlock(&lock);
    return 1;
}

size_t memory_profile_table_size(void)
{
    return sizeof(blocks) + sizeof(threads) + sizeof(stats) + sizeof(lock);
}
