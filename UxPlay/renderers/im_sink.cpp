/*
 * Infinite Mirror - GStreamer element "imd3d12sink": Direct3D 12 frames from the pipeline to the presenter.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_presenter.h"

#ifndef _WIN32
gboolean im_presenter_register (void) { return FALSE; }
#else

#include "im_present.h"
#include <thread>

GST_DEBUG_CATEGORY_STATIC (im_sink_debug);
#define GST_CAT_DEFAULT im_sink_debug

typedef struct _ImSink {
    GstVideoSink parent;
    GstD3D12Device *device;
    GstVideoInfo info;
    Presenter *presenter;
    std::thread *warm_up;
    GMutex lock;
    gboolean fullscreen, keep_aspect, redraw, frame_generation, upscaling, rtx, hdr, neural_rendering;
    gfloat scale_x, scale_y, neural_intensity, sharpness;
    gint drawn_w, drawn_h;
} ImSink;

typedef struct _ImSinkClass {
    GstVideoSinkClass parent_class;
} ImSinkClass;

enum { PROP_0, PROP_FULLSCREEN, PROP_FORCE_ASPECT_RATIO, PROP_SCALE_X, PROP_SCALE_Y, PROP_REDRAW, PROP_FRAME_GENERATION,
       PROP_UPSCALING, PROP_RTX, PROP_HDR, PROP_SHARPNESS, PROP_DRAWN_SIZE, PROP_NEURAL_RENDERING, PROP_NEURAL_INTENSITY };

G_DEFINE_TYPE (ImSink, im_sink, GST_TYPE_VIDEO_SINK)
#define IM_SINK(o) ((ImSink *) (o))

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-raw(" GST_CAPS_FEATURE_MEMORY_D3D12_MEMORY "), format=(string){ RGBA, BGRA }, "
                     "width=(int)[1,16384], height=(int)[1,16384], framerate=(fraction)[0/1,2147483647/1]"));

static void im_sink_set_property (GObject *object, guint id, const GValue *value, GParamSpec *pspec) {
    ImSink *self = IM_SINK(object);
    g_mutex_lock(&self->lock);
    bool view = false;
    switch (id) {
    case PROP_FULLSCREEN:
        self->fullscreen = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetFullscreen(self->fullscreen);
        break;
    case PROP_FORCE_ASPECT_RATIO: self->keep_aspect = g_value_get_boolean(value); view = true; break;
    case PROP_SCALE_X: self->scale_x = g_value_get_float(value); view = true; break;
    case PROP_SCALE_Y: self->scale_y = g_value_get_float(value); view = true; break;
    case PROP_REDRAW: self->redraw = g_value_get_boolean(value); view = self->redraw; break;
    case PROP_FRAME_GENERATION:
        self->frame_generation = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetFrameGeneration(self->frame_generation);
        break;
    case PROP_UPSCALING:
        self->upscaling = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetUpscaling(self->upscaling);
        break;
    case PROP_RTX:
        self->rtx = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetRtx(self->rtx);
        break;
    case PROP_HDR:
        self->hdr = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetHdr(self->hdr);
        break;
    case PROP_SHARPNESS:
        self->sharpness = g_value_get_float(value);
        if (self->presenter) self->presenter->SetSharpness(self->sharpness);
        break;
    case PROP_DRAWN_SIZE: {
        const char *size = g_value_get_string(value);
        if (!size || sscanf(size, "%dx%d", &self->drawn_w, &self->drawn_h) != 2) self->drawn_w = self->drawn_h = 0;
        if (self->presenter) self->presenter->SetDrawnSize(self->drawn_w, self->drawn_h);
        break;
    }
    case PROP_NEURAL_RENDERING:
        self->neural_rendering = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetNeuralRendering(self->neural_rendering);
        break;
    case PROP_NEURAL_INTENSITY:
        self->neural_intensity = g_value_get_float(value);
        if (self->presenter) self->presenter->SetNeuralIntensity(self->neural_intensity);
        break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
    }
    if (view && self->presenter) {
        self->presenter->SetView(self->keep_aspect, self->scale_x, self->scale_y, self->redraw);
    }
    g_mutex_unlock(&self->lock);
}

static void im_sink_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec) {
    ImSink *self = IM_SINK(object);
    g_mutex_lock(&self->lock);
    switch (id) {
    case PROP_FULLSCREEN:
        g_value_set_boolean(value, self->presenter ? self->presenter->Fullscreen() : self->fullscreen);
        break;
    case PROP_FORCE_ASPECT_RATIO: g_value_set_boolean(value, self->keep_aspect); break;
    case PROP_SCALE_X: g_value_set_float(value, self->scale_x); break;
    case PROP_SCALE_Y: g_value_set_float(value, self->scale_y); break;
    case PROP_REDRAW: g_value_set_boolean(value, self->redraw); break;
    case PROP_FRAME_GENERATION: g_value_set_boolean(value, self->frame_generation); break;
    case PROP_UPSCALING: g_value_set_boolean(value, self->upscaling); break;
    case PROP_RTX: g_value_set_boolean(value, self->rtx); break;
    case PROP_HDR: g_value_set_boolean(value, self->hdr); break;
    case PROP_SHARPNESS: g_value_set_float(value, self->sharpness); break;
    case PROP_DRAWN_SIZE: g_value_take_string(value, g_strdup_printf("%dx%d", self->drawn_w, self->drawn_h)); break;
    case PROP_NEURAL_RENDERING: g_value_set_boolean(value, self->neural_rendering); break;
    case PROP_NEURAL_INTENSITY: g_value_set_float(value, self->neural_intensity); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
    }
    g_mutex_unlock(&self->lock);
}

static void im_sink_finalize (GObject *object) {
    ImSink *self = IM_SINK(object);
    g_mutex_clear(&self->lock);
    G_OBJECT_CLASS(im_sink_parent_class)->finalize(object);
}

static void im_sink_set_context (GstElement *element, GstContext *context) {
    gst_d3d12_handle_set_context(element, context, -1, &IM_SINK(element)->device);
    GST_ELEMENT_CLASS(im_sink_parent_class)->set_context(element, context);
}

static gboolean im_sink_query (GstBaseSink *sink, GstQuery *query) {
    if (GST_QUERY_TYPE(query) == GST_QUERY_CONTEXT &&
        gst_d3d12_handle_context_query(GST_ELEMENT(sink), query, IM_SINK(sink)->device)) {
        return TRUE;
    }
    return GST_BASE_SINK_CLASS(im_sink_parent_class)->query(sink, query);
}

static Presenter::Options options (ImSink *self) {
    Presenter::Options o;
    o.frame_generation = self->frame_generation;
    o.upscaling = self->upscaling;
    o.rtx = self->rtx;
    o.hdr = self->hdr;
    o.sharpness = self->sharpness;
    o.drawn_w = self->drawn_w;
    o.drawn_h = self->drawn_h;
    o.neural_rendering = self->neural_rendering;
    o.neural_intensity = self->neural_intensity;
    o.fullscreen = self->fullscreen;
    o.show_at_once = !gst_base_sink_get_sync(GST_BASE_SINK(self));
    return o;
}

static gboolean im_sink_start (GstBaseSink *sink) {
    ImSink *self = IM_SINK(sink);
    if (!gst_d3d12_ensure_element_data(GST_ELEMENT(sink), -1, &self->device)) {
        GST_ELEMENT_ERROR(sink, RESOURCE, NOT_FOUND, ("No Direct3D 12 device"), (NULL));
        return FALSE;
    }
    /* before the first frame there is time (the Switch or the phone is still being looked for) */
    g_mutex_lock(&self->lock);
    Presenter::Options o = options(self);
    g_mutex_unlock(&self->lock);
    GstD3D12Device *device = (GstD3D12Device *) gst_object_ref(self->device);
    self->warm_up = new std::thread([device, o] {
        Presenter::WarmUp(device, o);
        gst_object_unref(device);
    });
    return TRUE;
}

static gboolean im_sink_stop (GstBaseSink *sink) {
    ImSink *self = IM_SINK(sink);
    if (self->warm_up) {
        self->warm_up->join();
        delete self->warm_up;
        self->warm_up = NULL;
    }
    g_mutex_lock(&self->lock);
    Presenter *p = self->presenter;
    self->presenter = NULL;
    g_mutex_unlock(&self->lock);
    delete p;
    gst_clear_object(&self->device);
    return TRUE;
}

static gboolean im_sink_set_caps (GstBaseSink *sink, GstCaps *caps) {
    ImSink *self = IM_SINK(sink);
    if (!gst_video_info_from_caps(&self->info, caps)) return FALSE;
    g_mutex_lock(&self->lock);
    bool need = self->presenter == NULL;
    Presenter::Options o = options(self);
    g_mutex_unlock(&self->lock);
    if (!need) return TRUE;
    Presenter *p = new Presenter(GST_ELEMENT(sink));
    if (!p->Init(self->device, GST_VIDEO_INFO_WIDTH(&self->info), GST_VIDEO_INFO_HEIGHT(&self->info), o)) {
        delete p;
        GST_ELEMENT_ERROR(sink, RESOURCE, FAILED, ("Could not start the Direct3D 12 presenter"), (NULL));
        return FALSE;
    }
    g_mutex_lock(&self->lock);
    p->SetView(self->keep_aspect, self->scale_x, self->scale_y, false);
    self->presenter = p;
    g_mutex_unlock(&self->lock);
    return TRUE;
}

static GstFlowReturn im_sink_show_frame (GstVideoSink *vsink, GstBuffer *buffer) {
    ImSink *self = IM_SINK(vsink);
    Presenter *p = self->presenter;
    if (!p) return GST_FLOW_NOT_NEGOTIATED;
    if (p->Closed()) return GST_FLOW_OK;
    GstMemory *mem = gst_buffer_peek_memory(buffer, 0);
    if (!gst_is_d3d12_memory(mem) || !gst_d3d12_device_is_equal(GST_D3D12_MEMORY_CAST(mem)->device, self->device)) {
        GST_ELEMENT_ERROR(vsink, STREAM, FAILED, ("The frame is not on this Direct3D 12 device"), (NULL));
        return GST_FLOW_ERROR;
    }
    GstD3D12Frame frame;
    if (!gst_d3d12_frame_map(&frame, &self->info, buffer, GST_MAP_READ_D3D12, GST_D3D12_FRAME_MAP_FLAG_NONE)) {
        GST_ELEMENT_ERROR(vsink, STREAM, FAILED, ("Could not map the video frame"), (NULL));
        return GST_FLOW_ERROR;
    }
    p->Frame(&frame);
    gst_d3d12_frame_unmap(&frame);
    return GST_FLOW_OK;
}

static void im_sink_class_init (ImSinkClass *klass) {
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *base_class = GST_BASE_SINK_CLASS(klass);
    GstVideoSinkClass *video_class = GST_VIDEO_SINK_CLASS(klass);

    object_class->set_property = im_sink_set_property;
    object_class->get_property = im_sink_get_property;
    object_class->finalize = im_sink_finalize;
    GParamFlags rw = (GParamFlags) (G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
    g_object_class_install_property(object_class, PROP_FULLSCREEN,
        g_param_spec_boolean("fullscreen", "Fullscreen", "Borderless full screen", FALSE, rw));
    g_object_class_install_property(object_class, PROP_FORCE_ASPECT_RATIO,
        g_param_spec_boolean("force-aspect-ratio", "Force aspect ratio", "Keep the picture's proportions", TRUE, rw));
    g_object_class_install_property(object_class, PROP_SCALE_X,
        g_param_spec_float("scale-x", "Scale X", "Horizontal zoom around the centre", 0.01f, 100.0f, 1.0f, rw));
    g_object_class_install_property(object_class, PROP_SCALE_Y,
        g_param_spec_float("scale-y", "Scale Y", "Vertical zoom around the centre", 0.01f, 100.0f, 1.0f, rw));
    g_object_class_install_property(object_class, PROP_REDRAW,
        g_param_spec_boolean("redraw-on-update", "Redraw on update", "Redraw at once when the view changes", TRUE, rw));
    g_object_class_install_property(object_class, PROP_FRAME_GENERATION,
        g_param_spec_boolean("frame-generation", "Frame generation",
                             "AMD FSR 3 frame generation (needs the FidelityFX DLLs next to the program)", FALSE, rw));
    g_object_class_install_property(object_class, PROP_UPSCALING,
        g_param_spec_boolean("upscaling", "Upscaling",
                             "Upscaling with sharpening when the picture is shown bigger than it arrives",
                             FALSE, rw));
    g_object_class_install_property(object_class, PROP_RTX,
        g_param_spec_boolean("rtx-upscaling", "RTX upscaling",
                             "Upscale with NVIDIA RTX Video Super Resolution where it works, otherwise with FSR 1", TRUE, rw));
    g_object_class_install_property(object_class, PROP_HDR,
        g_param_spec_boolean("sdr-to-hdr", "SDR to HDR",
                             "Convert the picture to HDR10 while the screen has HDR switched on", FALSE, rw));
    g_object_class_install_property(object_class, PROP_SHARPNESS,
        g_param_spec_float("sharpness", "Sharpness", "Sharpening of the upscaled picture: 0 = none, 1 = normal", 0, 3, 1, rw));
    g_object_class_install_property(object_class, PROP_DRAWN_SIZE,
        g_param_spec_string("drawn-size", "Drawn size",
                            "WIDTHxHEIGHT the game draws at, when the console enlarged it before sending: the enlargement is undone",
                            NULL, rw));
    g_object_class_install_property(object_class, PROP_NEURAL_RENDERING,
        g_param_spec_boolean("neural-rendering", "Neural rendering",
                             "NVIDIA DLSS 5 Neural Rendering with the runtime named by IM_DLSSNR_RUNTIME", FALSE, rw));
    g_object_class_install_property(object_class, PROP_NEURAL_INTENSITY,
        g_param_spec_float("neural-intensity", "Neural intensity", "How much of DLSS 5's changes to show",
                           0.0f, 2.0f, 1.0f, rw));

    element_class->set_context = im_sink_set_context;
    gst_element_class_set_static_metadata(element_class, "Infinite Mirror Direct3D 12 sink", "Sink/Video",
                                          "Shows Direct3D 12 frames, with optional upscaling, frame generation and neural rendering",
                                          "Infinite Mirror");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    base_class->start = im_sink_start;
    base_class->stop = im_sink_stop;
    base_class->set_caps = im_sink_set_caps;
    base_class->query = im_sink_query;
    video_class->show_frame = im_sink_show_frame;
}

static void im_sink_init (ImSink *self) {
    g_mutex_init(&self->lock);
    self->device = NULL;
    self->presenter = NULL;
    self->fullscreen = FALSE;
    self->keep_aspect = TRUE;
    self->redraw = TRUE;
    self->frame_generation = FALSE;
    self->upscaling = FALSE;
    self->neural_rendering = self->hdr = FALSE;
    self->rtx = TRUE;
    self->drawn_w = self->drawn_h = 0;
    self->scale_x = self->scale_y = self->neural_intensity = self->sharpness = 1.0f;
    gst_video_info_init(&self->info);
}

gboolean im_presenter_register (void) {
    static gsize once = 0;
    static gboolean ok = FALSE;
    if (g_once_init_enter(&once)) {
        GST_DEBUG_CATEGORY_INIT(im_sink_debug, "imd3d12sink", 0, "Infinite Mirror Direct3D 12 sink");
        ok = gst_element_register(NULL, "imd3d12sink", GST_RANK_NONE, im_sink_get_type());
        g_once_init_leave(&once, 1);
    }
    return ok;
}

#endif /* _WIN32 */
