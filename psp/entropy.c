#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern unsigned int sctrlKernelRand(void);

/* The PSPSDK fallback seeds a Mersenne Twister with the time. Use ARK's
   SystemCtrlForUser hardware random source for mbedTLS instead. */
int getentropy(void *buffer, size_t size)
{
    unsigned char *out = buffer;
    if (size > 256) { errno = EIO; return -1; }
    if (!size) return 0;
    uint32_t first = sctrlKernelRand();
    uint32_t second = sctrlKernelRand();
    if (first == second && second == sctrlKernelRand()) {
        errno = EIO;
        return -1;
    }
    for (size_t offset = 0; offset < size;) {
        uint32_t word = offset == 0 ? first : offset == sizeof(first) ? second : sctrlKernelRand();
        size_t count = size - offset < sizeof(word) ? size - offset : sizeof(word);
        memcpy(out + offset, &word, count);
        offset += count;
    }
    return 0;
}
