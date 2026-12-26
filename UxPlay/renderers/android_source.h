/*
 * Infinite Mirror - Android source: mirrors a phone, or opens a desktop of its own on the PC (Samsung DeX,
 * Android 16+ desktop mode), with the PC's mouse and keyboard.
 *
 * Uses the unmodified server of scrcpy 5.2 (https://github.com/Genymobile/scrcpy, Apache-2.0) on the phone,
 * reached through adb: USB cable or Wi-Fi ("wireless debugging"). Nothing is installed on the phone.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef ANDROID_SOURCE_H
#define ANDROID_SOURCE_H

#include "im_live.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char device[128];          /* "auto", "auto:<last address>" or a serial / "ip:port" */
    bool desktop;              /* a new display with a desktop (DeX) instead of the phone's screen */
    int width, height, dpi;    /* desktop: its size */
    int max_size;              /* mirroring: longest side in pixels, 0 = the phone's own */
    int fps;
    int bitrate_kbps;
    bool h265;
    bool control;              /* mouse, keyboard and clipboard */
    bool screen_off;           /* the phone's own screen off while mirroring */
} android_options_t;

/* "device=auto,desktop=1920x1080/240,fps=60,bitrate=16000,codec=h265,control=1,screenoff=1";
 * false + message in why (why_size bytes) if something is wrong */
bool android_parse_options(const char *text, android_options_t *out, char *why, size_t why_size);

/* runs until the video window is closed or im_live_quit() */
void android_source_run(logger_t *logger, const android_options_t *android, const im_live_options_t *options);

#ifdef __cplusplus
}
#endif

#endif
