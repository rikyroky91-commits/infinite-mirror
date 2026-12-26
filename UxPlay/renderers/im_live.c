/*
 * Infinite Mirror - what every live source that is not AirPlay has in common (see im_live.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "im_net.h"
#include "im_live.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include "h264_sps.h"
#include "im_clock.h"
#include "video_renderer.h"

#define MS 1000000LL     /* ns */

static logger_t *logger = NULL;
static im_live_options_t opt;
static const im_live_source_t *source = NULL;
static GMainLoop *loop = NULL;
static GMutex state_lock;            /* loop, source */
static volatile gint stop_flag = 0;
static volatile gint quit_flag = 0;

static gint64 now_ns(void) { return g_get_monotonic_time() * 1000; }

bool im_live_stopping(void) { return g_atomic_int_get(&stop_flag) != 0; }
bool im_live_quit_requested(void) { return g_atomic_int_get(&quit_flag) != 0; }

bool im_live_sleep_ms(int ms) {
    while (ms > 0 && !im_live_stopping()) {
        int step = ms > 100 ? 100 : ms;
        g_usleep((gulong) step * 1000);
        ms -= step;
    }
    return !im_live_stopping();
}

void im_live_report(const char *fmt, ...) {
    if (!opt.stats) return;
    /* one single write: lines of different threads must never mix */
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    strcat(line, "\n");
    fputs(line, stdout);
    fflush(stdout);
}

void im_live_log(int level, const char *fmt, ...) {
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (logger) logger_log(logger, level, "%s: %s", source ? source->name : "?", text);
}

static gboolean quit_loop_idle(gpointer data) {
    g_main_loop_quit((GMainLoop *) data);
    return G_SOURCE_REMOVE;
}

void im_live_quit(void) {
    g_atomic_int_set(&quit_flag, 1);
    g_atomic_int_set(&stop_flag, 1);
    g_mutex_lock(&state_lock);
    if (source && source->interrupt) source->interrupt();
    if (loop) {
        g_main_loop_ref(loop);
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, quit_loop_idle, loop, (GDestroyNotify) g_main_loop_unref);
    }
    g_mutex_unlock(&state_lock);
}

void im_live_request_keyframe(void) {
    g_mutex_lock(&state_lock);
    if (source && source->request_keyframe && !im_live_stopping()) source->request_keyframe();
    g_mutex_unlock(&state_lock);
}

void im_live_request_report(void) {
    g_mutex_lock(&state_lock);
    if (source && source->request_report && !im_live_stopping()) source->request_report();
    g_mutex_unlock(&state_lock);
}

/* ------------------------------------------------------------------ statistics, reported every second */

static GMutex stats_lock;            /* audio and video may come from different threads */
static struct {
    gint64 start, last_frame, max_gap, age_min, age_max, bytes, audio_max;
    unsigned int frames, audio_packets, audio_resync, qp_sum, qp_frames, qp_max;
    bool h265;
} st;

static void stats_frame(const im_live_frame_t *f, uint32_t wire_len, int qp) {
    if (!opt.stats) return;
    gint64 now = now_ns();
    g_mutex_lock(&stats_lock);
    if (!st.start) st.start = now;
    if (st.last_frame && now - st.last_frame > st.max_gap) st.max_gap = now - st.last_frame;
    st.last_frame = now;
    gint64 age = (gint64) f->age_us * 1000;
    if (age > 0 && age < 10000 * MS) {
        if (age > st.age_max) st.age_max = age;
        if (!st.age_min || age < st.age_min) st.age_min = age;
    }
    st.bytes += wire_len;
    st.frames++;
    st.h265 = f->h265;
    if (qp >= 0) {
        st.qp_sum += (unsigned int) qp;
        st.qp_frames++;
        if ((unsigned int) qp > st.qp_max) st.qp_max = (unsigned int) qp;
    }
    g_mutex_unlock(&stats_lock);
}

/* once a second from the main loop, also when nothing arrives: Android sends no pictures of a still screen */
static gboolean stats_report(gpointer unused) {
    (void) unused;
    gint64 now = now_ns();
    g_mutex_lock(&stats_lock);
    gint64 el = now - st.start;
    if (st.start && el >= 500 * MS) {
        double secs = (double) el / 1e9;
        /* how coarsely the device codes the picture: what the bitrate alone does not say (a still screen needs little) */
        if (st.qp_frames) im_live_report("@@QP %.1f %u", (double) st.qp_sum / st.qp_frames, st.qp_max);
        /* same layout as the AirPlay report; netmin/netmax carry the delay between capture and arrival
         * (Switch: capture + encode, measured by the console; Android: above the best one seen) */
        im_live_report("@@STATS kbps=%.0f fps=%.1f codec=%s gap=%.0f dropped=%u netmin=%.0f netmax=%.0f pc=%d"
                       " apk=%u alost=0 alate=%u amax=%d aconc=0 areord=0 atoolate=0 anodata=0 src=%s",
                       (double) st.bytes * 8.0 / 1000.0 / secs, st.frames / secs, st.h265 ? "H.265" : "H.264",
                       (double) st.max_gap / 1e6, video_renderer_take_dropped_frames(),
                       st.age_min ? (double) st.age_min / 1e6 : -1.0, st.age_max ? (double) st.age_max / 1e6 : -1.0,
                       video_renderer_take_pc_delay_ms(), st.audio_packets, st.audio_resync,
                       (int) (st.audio_max / MS), source ? source->tag : "?");
        gint64 last = st.last_frame;
        bool h265 = st.h265;
        memset(&st, 0, sizeof st);
        st.start = now;
        st.last_frame = last;
        st.h265 = h265;
    }
    g_mutex_unlock(&stats_lock);
    return G_SOURCE_CONTINUE;
}

/* ------------------------------------------------------------------ audio */

static GstElement *apipe = NULL, *asrc = NULL;
static GstClock *aclock = NULL;
static volatile gint a_restart = 1;  /* anchor the audio timeline again */
static GstClockTime a_next = 0;

static void audio_init(void) {
    if (!opt.audiosink || !*opt.audiosink) return;
    gchar *launch = g_strdup_printf("appsrc name=live_audio ! queue ! audioconvert ! audioresample ! volume name=live_volume ! "
                                    "%s sync=true", opt.audiosink);
    GError *err = NULL;
    apipe = gst_parse_launch(launch, &err);
    if (err) {
        im_live_log(LOGGER_ERR, "audio pipeline \"%s\" failed: %s", launch, err->message);
        g_clear_error(&err);
        if (apipe) { gst_object_unref(apipe); apipe = NULL; }
        g_free(launch);
        return;
    }
    g_free(launch);
    aclock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(apipe), aclock);
    asrc = gst_bin_get_by_name(GST_BIN(apipe), "live_audio");
    GstCaps *caps = gst_caps_from_string("audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved");
    g_object_set(asrc, "caps", caps, "is-live", TRUE, "format", GST_FORMAT_TIME, "stream-type", 0, NULL);
    gst_caps_unref(caps);
    gst_element_set_state(apipe, GST_STATE_PLAYING);
}

static void audio_destroy(void) {
    if (!apipe) return;
    gst_app_src_end_of_stream(GST_APP_SRC(asrc));
    gst_element_set_state(apipe, GST_STATE_NULL);
    gst_object_unref(asrc);
    gst_object_unref(apipe);
    gst_object_unref(aclock);
    apipe = asrc = NULL;
    aclock = NULL;
}

/* Samples are laid on one continuous timeline (no gaps, no clicks), anchored "jitter" ms after
 * the arrival of the first packet. It is re-anchored only when it runs dry (a stall longer than
 * the buffer) or holds too much (the device's clock ran faster than the PC's). */
void im_live_push_audio(const uint8_t *data, uint32_t n) {
    n &= ~3u;
    if (!apipe || !n) return;
    GstClockTime base = gst_element_get_base_time(apipe);
    GstClockTime now = gst_clock_get_time(aclock);
    if (now < base) return;
    now -= base;
    gint64 delay = (gint64) opt.jitter_ms * MS + (opt.video_sync ? opt.audio_delay_ns : 0);
    if (delay < 0) delay = 0;
    GstClockTime target = now + (GstClockTime) delay;
    GstClockTime dur = gst_util_uint64_scale(n / 4, GST_SECOND, 48000);
    bool restart = g_atomic_int_compare_and_exchange(&a_restart, 1, 0);
    bool resync = !restart && (a_next < now + 5 * MS || a_next > target + 80 * MS);
    if (restart || resync) a_next = target;
    GstBuffer *b = gst_buffer_new_allocate(NULL, n, NULL);
    if (!b) return;
    gst_buffer_fill(b, 0, data, n);
    GST_BUFFER_PTS(b) = a_next;
    GST_BUFFER_DURATION(b) = dur;
    a_next += dur;
    gint64 buffered = (gint64) (a_next - now);
    g_mutex_lock(&stats_lock);
    if (buffered > st.audio_max) st.audio_max = buffered;
    if (resync) st.audio_resync++;
    st.audio_packets++;
    g_mutex_unlock(&stats_lock);
    gst_app_src_push_buffer(GST_APP_SRC(asrc), b);
}

static gboolean audio_bus_cb(GstBus *bus, GstMessage *m, gpointer data) {
    (void) bus; (void) data;
    if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gst_message_parse_error(m, &e, NULL);
        im_live_log(LOGGER_ERR, "audio error: %s", e ? e->message : "?");
        if (e) g_error_free(e);
    }
    return TRUE;
}

/* ------------------------------------------------------------------ video */

static int cur_w = 0, cur_h = 0;
static int cur_codec = -1;           /* -1 = no renderer chosen, 0 = H.264, 1 = H.265 */
static bool codec_failed = false;
static im_clock_t video_clock;

static bool choose_codec(bool h265, int w, int h) {
    if (cur_codec == (int) h265) return true;
    if (codec_failed) return false;
    video_geometry_t g = { w, h, 0, 0, w, h };
    if (video_renderer_choose_codec_and_size(false, h265, &g) < 0) {
        im_live_log(LOGGER_ERR, "no %s video renderer", h265 ? "H.265" : "H.264");
        codec_failed = true;         /* say it once, not for every frame */
        return false;
    }
    cur_codec = h265;
    cur_w = cur_h = 0;
    return true;
}

void im_live_prepare_video(bool h265) { choose_codec(h265, 1280, 720); }

void im_live_push_video(const im_live_frame_t *f) {
    if (!choose_codec(f->h265, f->width, f->height)) return;
    if (f->width != cur_w || f->height != cur_h) {
        im_live_log(LOGGER_INFO, "video %dx%d", f->width, f->height);
        cur_w = f->width;
        cur_h = f->height;
    }
    uint8_t *data = f->data;
    uint32_t n = f->len;
    int qp = f->h265 ? -1 : h264_picture_qp(data, n);
    if (!f->h265) {
        static bool logged = false;
        uint32_t old = 0;
        data = h264_fix_access_unit(data, &n, &old);
        if (data != f->data && !logged) {
            logged = true;
            im_live_log(LOGGER_INFO, "SPS max_dec_frame_buffering raised from %u (so the hardware decoder does not "
                        "hold every frame)", old);
        }
    }

    im_live_frame_t s = *f;
    gint64 arrival = g_get_real_time();
    gint64 shown = arrival;
    if (f->capture_us >= 0) {
        /* the device's clock, translated: frames keep the rhythm they were captured with, whatever the network
         * did to them, and the delay above the best one seen shows how long each was stuck on the way */
        shown = im_clock_to_local(&video_clock, f->capture_us, arrival);
        if (!s.age_us) s.age_us = (uint32_t) (arrival - shown) + 1;
    }
    int len = (int) n;
    int nal_count = 1;
    uint64_t pts = 0;
    if (opt.video_sync) {
        /* paced: shown "jitter" ms after its time (the pipeline clock is the real-time clock) */
        pts = (uint64_t) (shown * 1000 + (gint64) opt.jitter_ms * MS);
    }
    video_renderer_render_buffer(data, &len, &nal_count, &pts);
    stats_frame(&s, f->len, qp);
}

void im_live_reset_stream(void) {
    g_atomic_int_set(&a_restart, 1);
    im_clock_reset(&video_clock);
    g_mutex_lock(&stats_lock);
    memset(&st, 0, sizeof st);
    g_mutex_unlock(&stats_lock);
}

/* ------------------------------------------------------------------ run */

static gpointer source_thread(gpointer data) {
    ((const im_live_source_t *) data)->run();
    return NULL;
}

void im_live_run(logger_t *render_logger, const im_live_options_t *options, const im_live_source_t *src) {
    logger = render_logger;
    opt = *options;
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_atomic_int_set(&stop_flag, g_atomic_int_get(&quit_flag) ? 1 : 0);
    cur_codec = -1;
    codec_failed = false;
    cur_w = cur_h = 0;
    im_live_reset_stream();
    g_mutex_lock(&state_lock);
    source = src;
    loop = g_main_loop_new(NULL, FALSE);
    g_mutex_unlock(&state_lock);
    guint vwatch = video_renderer_listen(loop, 0);
    guint vwatch2 = opt.h265 ? video_renderer_listen(loop, 1) : 0;
    audio_init();
    guint awatch = 0;
    if (apipe) {
        GstBus *bus = gst_element_get_bus(apipe);
        awatch = gst_bus_add_watch(bus, audio_bus_cb, NULL);
        gst_object_unref(bus);
    }
    guint report = opt.stats ? g_timeout_add(1000, stats_report, NULL) : 0;
    GThread *thread = g_thread_new(src->tag, source_thread, (gpointer) src);

    if (!im_live_quit_requested()) {
        g_main_loop_run(loop);   /* ends when the video window is closed or the pipeline fails */
    }

    g_atomic_int_set(&stop_flag, 1);
    if (src->interrupt) src->interrupt();
    g_thread_join(thread);
    if (vwatch) g_source_remove(vwatch);
    if (vwatch2) g_source_remove(vwatch2);
    if (awatch) g_source_remove(awatch);
    if (report) g_source_remove(report);
    audio_destroy();
    g_mutex_lock(&state_lock);
    GMainLoop *old_loop = loop;
    loop = NULL;
    source = NULL;
    g_mutex_unlock(&state_lock);
    g_main_loop_unref(old_loop);
#ifdef _WIN32
    WSACleanup();
#endif
}
