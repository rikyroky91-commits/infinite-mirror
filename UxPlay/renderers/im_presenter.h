/*
 * Infinite Mirror - Direct3D 12 video presenter ("imd3d12sink"), with optional
 * AMD FSR 3 frame generation. Copyright (C) 2026 Infinite Mirror contributors. GPL-3.0.
 */
#ifndef IM_PRESENTER_H
#define IM_PRESENTER_H

#include <glib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* registers the "imd3d12sink" element (Windows only, no-op elsewhere); safe to call more than once */
gboolean im_presenter_register (void);

#ifdef HAVE_IM_PRESENTER
/* "-nrtest" (im_nrtest.cpp): tries the DLSS 5 file on a drawn picture; 0 = it works */
int im_dlssnr_selftest (const wchar_t *runtime);
#endif

#ifdef __cplusplus
}
#endif

#endif
