/*
 * Infinite Mirror - bridge to the DLSS 5 runtime (see dlss_bridge.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "dlss_bridge.h"

/* guard.S: calls fn with up to five arguments; IM_NR_CRASHED + *code if it raised an exception */
extern unsigned im_guarded_call (void *fn, void *const args[5], unsigned long *code);

#define NEURAL_RENDERING 18              /* NGX feature number */
#define APPLICATION_ID 0x24480451ull     /* the one the community's tools use; not checked */
#define NGX_API_VERSION 0x15

static HMODULE runtime = NULL;
static void *fn_init, *fn_create, *fn_evaluate, *fn_release, *fn_shutdown;
static BOOL crashed = FALSE;
static unsigned long error_code = 0;

static unsigned call (void *fn, void *a, void *b, void *c, void *d, void *e) {
    void *const args[5] = { a, b, c, d, e };
    if (crashed) return IM_NR_CRASHED;
    unsigned long code = 0;
    unsigned r = im_guarded_call(fn, args, &code);
    if (code) {
        crashed = TRUE;
        error_code = code;
        return IM_NR_CRASHED;
    }
    return r;
}

static void *find (const char *name) { return (void *) (UINT_PTR) GetProcAddress(runtime, name); }

static unsigned nr_open (const wchar_t *path, const wchar_t *data_folder, void *device, void *params) {
    error_code = 0;
    crashed = FALSE;
    if (!runtime) runtime = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!runtime) {
        error_code = GetLastError();
        return IM_NR_NOT_LOADED;
    }
    fn_init = find("NVSDK_NGX_D3D12_Init_Ext");
    fn_create = find("NVSDK_NGX_D3D12_CreateFeature");
    fn_evaluate = find("NVSDK_NGX_D3D12_EvaluateFeature");
    fn_release = find("NVSDK_NGX_D3D12_ReleaseFeature");
    fn_shutdown = find("NVSDK_NGX_D3D12_Shutdown1");
    if (!fn_init || !fn_create || !fn_evaluate || !fn_release) return IM_NR_NOT_RUNTIME;
    return call(fn_init, (void *) APPLICATION_ID, (void *) data_folder, device, (void *) (UINT_PTR) NGX_API_VERSION, params);
}

static unsigned nr_create (void *command_list, void *params, void **feature) {
    *feature = NULL;
    return call(fn_create, command_list, (void *) (UINT_PTR) NEURAL_RENDERING, params, feature, NULL);
}

static unsigned nr_evaluate (void *command_list, void *feature, void *params) {
    return call(fn_evaluate, command_list, feature, params, NULL, NULL);
}

static unsigned nr_release (void *feature) { return call(fn_release, feature, NULL, NULL, NULL, NULL); }

static void nr_close (void *device) {
    /* the runtime stays loaded: it may have started threads, and unloading it would pull the code from under them */
    if (runtime && fn_shutdown && !crashed) call(fn_shutdown, device, NULL, NULL, NULL, NULL);
}

static unsigned long nr_last_error (void) { return error_code; }

__declspec(dllexport) const im_nr_bridge_t *im_nr_get_bridge (void) {
    static const im_nr_bridge_t bridge = { IM_NR_API_VERSION, nr_open, nr_create, nr_evaluate, nr_release, nr_close,
                                           nr_last_error };
    return &bridge;
}
