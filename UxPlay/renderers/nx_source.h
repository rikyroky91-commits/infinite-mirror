/*
 * Infinite Mirror - Nintendo Switch source.
 *
 * Receives the stream of the Switch Frame Tap sysmodule (also shipped by NXBeam) for
 * Atmosphere-modded consoles, over the network, and plays it with the same video renderer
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

#include <stdbool.h>
#include <stdint.h>
#include "../lib/logger.h"

typedef struct {
    const char *target;        /* "auto", "auto:<last ip>", "<ip>" or "<ip>:<port>" */
    const char *audiosink;     /* NULL = no audio */
    bool video_sync;           /* true: timestamped video (paced); false: every frame shown at once */
    int64_t audio_delay_ns;    /* extra audio delay ("-vsync <ms>", matches the video sink ts-offset) */
    unsigned int jitter_ms;    /* audio buffer against network jitter (and video too, when synced) */
    bool stats;                /* print "@@" reports for the GUI */
} nx_options_t;

/* Runs until the video window is closed or the process is asked to stop.
 * The video renderer must already be initialised and started (H.264 only). */
int nx_source_run(logger_t *logger, const nx_options_t *options);

/* asks the console for a keyframe (thread-safe; no-op when not connected) */
void nx_source_request_keyframe(void);

/* asks the Nintendo Switch source to stop and exit cleanly (thread-safe) */
void nx_source_quit(void);
bool nx_source_quit_requested(void);

#ifdef __cplusplus
}
#endif

#endif
