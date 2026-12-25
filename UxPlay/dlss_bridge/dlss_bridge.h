/*
 * Infinite Mirror - the DLL that talks to NVIDIA's DLSS 5 Neural Rendering runtime (nvngx_dlssnr.dll).
 *
 * Why a DLL of its own: the runtime answers only to callers whose file path contains "nvngx.dll", as the game
 * runtime's does; this one is named "nvngx.dll_dlssnr.dll". It also catches a crash inside the runtime (a file
 * made for other graphics cards can fault), so the video goes on without DLSS 5 instead of closing.
 * The approach is the one of video2dlssnr (https://github.com/DaniilSokolyuk/video2dlssnr, MIT).
 *
 * Nothing from NVIDIA is included: the user provides the runtime.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_DLSS_BRIDGE_H
#define IM_DLSS_BRIDGE_H

#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IM_NR_API_VERSION 1
#define IM_NR_OK 1u                      /* NVSDK_NGX_Result_Success; 0xBAD..... are NGX errors */
#define IM_NR_CRASHED 0xE00000FFu        /* the runtime faulted; it must not be called again */
#define IM_NR_NOT_LOADED 0xE0000001u     /* Windows could not load it: see im_nr_last_error */
#define IM_NR_NOT_RUNTIME 0xE0000002u    /* the DLL lacks the functions of a DLSS 5 runtime */
#define IM_NR_FAILED(r) ((r) != IM_NR_OK)

/* void * instead of Direct3D and NGX types, so that no NVIDIA header is needed */
typedef struct im_nr_bridge_s {
    unsigned version;
    /* loads the runtime and starts it on the device. params: a block allocated by the driver */
    unsigned (*open) (const wchar_t *runtime, const wchar_t *data_folder, void *device, void *params);
    unsigned (*create) (void *command_list, void *params, void **feature);
    unsigned (*evaluate) (void *command_list, void *feature, void *params);
    unsigned (*release) (void *feature);
    void (*close) (void *device);
    unsigned long (*last_error) (void);         /* GetLastError() of a failed load, or the exception's code */
} im_nr_bridge_t;

typedef const im_nr_bridge_t *(*im_nr_get_bridge_t) (void);
#define IM_NR_GET_BRIDGE "im_nr_get_bridge"

#ifdef __cplusplus
}
#endif

#endif
