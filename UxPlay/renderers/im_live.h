/*
 * Infinite Mirror - what every live source that is not AirPlay has in common.
 *
 * A source (Nintendo Switch, Android) only finds its device, reads its protocol and hands over compressed
 * pictures and PCM audio. This module does the rest: the audio pipeline, the video renderer, the "@@STATS"
 * reports for the GUI, stopping cleanly.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef IM_LIVE_H
#define IM_LIVE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include "../lib/logger.h"

typedef struct {
    const char *audiosink;     /* NULL = no audio */
    bool video_sync;           /* true: paced video; false: every frame shown at once */
    int64_t audio_delay_ns;    /* extra audio delay ("-vsync <ms>", matches the video sink ts-offset) */
    unsigned int jitter_ms;    /* audio buffer against network jitter (and video too, when synced) */
    bool h265;                 /* the video renderer was initialised for H.265 too */
    bool stats;                /* print "@@" reports for the GUI */
} im_live_options_t;

typedef struct {
    const char *name;                 /* "Nintendo Switch", "Android": used in the log */
    const char *tag;                  /* "nx", "android": "src=" field of the statistics */
    void (*run)(void);                /* reads the device until im_live_stopping(); own thread */
    void (*interrupt)(void);          /* wakes run() up when it is blocked on the device */
    void (*request_keyframe)(void);   /* may be NULL */
    void (*request_report)(void);     /* may be NULL: the device's own settings and log */
} im_live_source_t;

/* Runs until the video window is closed or im_live_quit(). The video renderer must already be
 * initialised and started. */
void im_live_run(logger_t *logger, const im_live_options_t *options, const im_live_source_t *source);

/* asks the source to stop and the program to exit cleanly (thread-safe) */
void im_live_quit(void);
bool im_live_quit_requested(void);
void im_live_request_keyframe(void);
void im_live_request_report(void);

/* ---- for the sources */
bool im_live_stopping(void);
/* sleeps, waking up early when stopping; false = stopping */
bool im_live_sleep_ms(int ms);
/* one "@@..." line for the GUI (nothing without "-stats") */
void im_live_report(const char *fmt, ...);
/* one line in the log, prefixed with the source's name. level = LOGGER_INFO, LOGGER_ERR... */
void im_live_log(int level, const char *fmt, ...);

typedef struct {
    uint8_t *data;             /* Annex-B access unit */
    uint32_t len;
    int width, height;
    bool h265;
    int64_t capture_us;        /* device clock when the picture was captured, -1 = unknown */
    uint32_t age_us;           /* capture -> sent, measured by the device; 0 = unknown */
} im_live_frame_t;
/* Gets decoder and window going before the first picture, when the codec is known: until they are, a device that
 * is already sending finds nobody reading. Not needed for im_live_push_video(). */
void im_live_prepare_video(bool h265);
void im_live_push_video(const im_live_frame_t *frame);
/* S16LE, 48 kHz, stereo */
void im_live_push_audio(const uint8_t *data, uint32_t len);
/* the device went away: start timing and statistics from scratch */
void im_live_reset_stream(void);

#ifdef __cplusplus
}
#endif

#endif
