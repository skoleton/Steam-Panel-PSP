#ifndef STEAM_PANEL_GPU_LIST_H
#define STEAM_PANEL_GPU_LIST_H

typedef struct {
    unsigned capacity, peak, restarts, expanded;
} PspGpuListInfo;

PspGpuListInfo psp_gpu_list_info(void);

#endif
