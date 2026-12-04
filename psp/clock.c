#include <psprtc.h>
#include <time.h>

/* Read the PSP's UTC RTC directly instead of passing through the older
   sceKernelLibcGettimeofday shim in the SDK. No date is synthesized. */
time_t __wrap_time(time_t *out)
{
    const ScePspDateTime epoch = { .year = 1970, .month = 1, .day = 1 };
    u64 utc, unix_epoch;
    time_t result = (time_t)-1;
    unsigned int resolution = sceRtcGetTickResolution();
    if (resolution && sceRtcGetCurrentTick(&utc) == 0 &&
        sceRtcGetTick(&epoch, &unix_epoch) == 0 && utc >= unix_epoch)
        result = (time_t)((utc - unix_epoch) / resolution);
    if (out) *out = result;
    return result;
}
