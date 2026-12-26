/*
 * Infinite Mirror - Nintendo Switch source.
 *
 * Receives the stream of the Switch Frame Tap sysmodule (also shipped by NXBeam) for
 * Atmosphere-modded consoles, over the network or a USB cable, and plays it with the same video renderer
 * used for AirPlay. Written from the published wire format ("SFTR" v2); no code of those
 * projects is included.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef NX_SOURCE_H
#define NX_SOURCE_H

#ifdef __cplusplus
extern "C" {
#endif

#include "im_live.h"

/* console: on the network "auto", "auto:<last ip>", "<ip>" or "<ip>:<port>"; "usb" on the cable; "any" or
 * "any:<last ip>" wherever it is. Runs until the video window is closed or
 * im_live_quit(). The video renderer must already be initialised and started (H.264 only). */
void nx_source_run(logger_t *logger, const char *console, const im_live_options_t *options);

#ifdef __cplusplus
}
#endif

#endif
