/*
 * Infinite Mirror - H.264 SPS fix-up and quantiser (see h264_sps.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "h264_sps.h"

#include <stdbool.h>
#include <string.h>
#include <glib.h>

/*
 * Switch Frame Tap's encoder declares max_dec_frame_buffering = 1 in its SPS. The D3D12 (and D3D11)
 * decoders size their picture pool from it: 1 + 1 + 2 = 4 surfaces, the minimum. With one surface in
 * the DPB, one being decoded and two on their way to the screen, the decoder has to wait for a free
 * surface, which only comes back when the next frame arrives: every picture was held for one frame
 * interval, and for the whole gap when Wi-Fi delivers frames in bursts (measured: 55-190 ms; 3-4 ms
 * with the value raised). Some Android encoders declare the same minimum. The value is raised to
 * H264_DPB_FRAMES, or to what the stream's level allows if less; max_num_reorder_frames stays 0, so
 * pictures are still output immediately. */
typedef struct { const uint8_t *b; size_t n, p; bool bad; } bits_t;

static uint32_t rd(bits_t *r, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (r->p >= r->n * 8) { r->bad = true; return 0; }
        v = (v << 1) | ((r->b[r->p >> 3] >> (7 - (r->p & 7))) & 1);
        r->p++;
    }
    return v;
}

static uint32_t rd_ue(bits_t *r) {
    int z = 0;
    while (!r->bad && rd(r, 1) == 0) if (++z > 31) { r->bad = true; return 0; }
    return z ? (1u << z) - 1 + rd(r, z) : 0;
}

static int32_t rd_se(bits_t *r) {
    uint32_t k = rd_ue(r);
    return (k & 1) ? (int32_t) ((k + 1) / 2) : -(int32_t) (k / 2);
}

static void skip_hrd(bits_t *r) {
    uint32_t n = rd_ue(r) + 1;
    rd(r, 8);
    for (uint32_t i = 0; i < n && i < 32 && !r->bad; i++) { rd_ue(r); rd_ue(r); rd(r, 1); }
    rd(r, 20);
}

/* MaxDpbMbs of each level (H.264 table A-1): the level limits how many pictures the DPB may hold */
static uint32_t max_dpb_mbs(uint32_t level) {
    static const struct { uint8_t level; uint32_t mbs; } table[] = {
        { 10, 396 }, { 11, 900 }, { 12, 2376 }, { 13, 2376 }, { 20, 2376 }, { 21, 4752 }, { 22, 8100 }, { 30, 8100 },
        { 31, 18000 }, { 32, 20480 }, { 40, 32768 }, { 41, 32768 }, { 42, 34816 }, { 50, 110400 }, { 51, 184320 },
        { 52, 184320 }, { 60, 696320 }, { 61, 696320 }, { 62, 696320 }
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) if (table[i].level == level) return table[i].mbs;
    return 0;
}

/* a NAL's payload (after its header byte) without the emulation prevention bytes */
static size_t unescape(const uint8_t *nal, size_t len, uint8_t *rbsp, size_t size) {
    size_t n = 0;
    for (size_t i = 1, z = 0; i < len && n < size; i++) {
        if (z >= 2 && nal[i] == 3) { z = 0; continue; }
        rbsp[n++] = nal[i];
        z = nal[i] == 0 ? z + 1 : 0;
    }
    return n;
}

typedef struct {
    uint32_t level, frame_num_bits, poc_type, poc_bits;
    bool planes, poc_always_zero, frames_only;     /* colour planes coded apart; no delta_pic_order; no fields */
    uint64_t mbs;
} sps_t;

/* everything up to the VUI */
static void read_sps(bits_t *rp, sps_t *s) {
    bits_t r = *rp;
    memset(s, 0, sizeof *s);
    uint32_t profile = rd(&r, 8);
    rd(&r, 8);
    s->level = rd(&r, 8);
    rd_ue(&r);
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 ||
        profile == 135) {
        uint32_t cf = rd_ue(&r);
        if (cf == 3) s->planes = rd(&r, 1);
        rd_ue(&r); rd_ue(&r); rd(&r, 1);
        if (rd(&r, 1)) {
            for (int i = 0; i < (cf != 3 ? 8 : 12) && !r.bad; i++) {
                if (!rd(&r, 1)) continue;
                int last = 8, next = 8;
                for (int j = 0; j < (i < 6 ? 16 : 64) && !r.bad; j++) {
                    if (next) next = (last + rd_se(&r) + 256) % 256;
                    if (next) last = next;
                }
            }
        }
    }
    s->frame_num_bits = rd_ue(&r) + 4;
    s->poc_type = rd_ue(&r);
    if (s->poc_type == 0) s->poc_bits = rd_ue(&r) + 4;
    else if (s->poc_type == 1) {
        s->poc_always_zero = rd(&r, 1); rd_se(&r); rd_se(&r);
        uint32_t k = rd_ue(&r);
        for (uint32_t i = 0; i < k && i < 256 && !r.bad; i++) rd_se(&r);
    }
    rd_ue(&r); rd(&r, 1);
    s->mbs = (uint64_t) rd_ue(&r) + 1;
    s->mbs *= (uint64_t) rd_ue(&r) + 1;
    s->frames_only = rd(&r, 1);
    if (!s->frames_only) { rd(&r, 1); s->mbs *= 2; }      /* mb_adaptive */
    rd(&r, 1);
    if (rd(&r, 1)) { rd_ue(&r); rd_ue(&r); rd_ue(&r); rd_ue(&r); }
    if (s->frame_num_bits > 16 || s->poc_bits > 16) r.bad = true;
    *rp = r;
}

size_t h264_fix_sps(const uint8_t *nal, size_t len, uint8_t *out, size_t out_size, uint32_t *old_value) {
    static uint8_t rbsp[1024], bits[1024];
    if (len < 4 || len > sizeof(rbsp)) return 0;
    size_t rn = unescape(nal, len, rbsp, sizeof rbsp);
    bits_t r = { rbsp, rn, 0, false };
    sps_t sps;
    read_sps(&r, &sps);
    if (!rd(&r, 1)) return 0;                           /* no VUI */
    if (rd(&r, 1) && rd(&r, 8) == 255) rd(&r, 32);
    if (rd(&r, 1)) rd(&r, 1);
    if (rd(&r, 1)) { rd(&r, 4); if (rd(&r, 1)) rd(&r, 24); }
    if (rd(&r, 1)) { rd_ue(&r); rd_ue(&r); }
    if (rd(&r, 1)) { rd(&r, 32); rd(&r, 32); rd(&r, 1); }
    bool nal_hrd = rd(&r, 1);
    if (nal_hrd) skip_hrd(&r);
    bool vcl_hrd = rd(&r, 1);
    if (vcl_hrd) skip_hrd(&r);
    if (nal_hrd || vcl_hrd) rd(&r, 1);
    rd(&r, 1);
    if (!rd(&r, 1)) return 0;                           /* no bitstream restriction: pool is already large */
    rd(&r, 1); rd_ue(&r); rd_ue(&r); rd_ue(&r); rd_ue(&r);
    uint32_t reorder = rd_ue(&r);
    size_t at = r.p;
    uint32_t dpb = rd_ue(&r);
    uint32_t limit = max_dpb_mbs(sps.level), target = H264_DPB_FRAMES;
    if (limit && limit / sps.mbs < target) target = (uint32_t) (limit / sps.mbs);
    if (r.bad || reorder != 0 || dpb >= target) return 0;
    *old_value = dpb;

    /* copy the bits before max_dec_frame_buffering, then the new value, stop bit and alignment */
    memset(bits, 0, sizeof(bits));
    size_t bp = 0;
    bits_t c = { rbsp, rn, 0, false };
    while (bp < at) { uint32_t v = rd(&c, 1); if (v) bits[bp >> 3] |= 0x80 >> (bp & 7); bp++; }
    uint32_t v = target + 1;
    int nb = 0;
    while ((v >> nb) > 1) nb++;
    bp += nb;                                             /* nb leading zeros */
    for (int i = nb; i >= 0; i--, bp++) if ((v >> i) & 1) bits[bp >> 3] |= 0x80 >> (bp & 7);
    bits[bp >> 3] |= 0x80 >> (bp & 7);                    /* rbsp_stop_one_bit */
    bp++;
    size_t bn = (bp + 7) / 8;
    if (bn + 8 > sizeof(bits)) return 0;

    if (out_size < 1) return 0;
    size_t on = 0;
    out[on++] = nal[0];
    for (size_t i = 0, z = 0; i < bn; i++) {              /* add emulation prevention bytes back */
        if (z >= 2 && bits[i] <= 3) {
            if (on >= out_size) return 0;
            out[on++] = 3;
            z = 0;
        }
        if (on >= out_size) return 0;
        out[on++] = bits[i];
        z = bits[i] == 0 ? z + 1 : 0;
    }
    return on;
}

uint8_t *h264_fix_access_unit(uint8_t *data, uint32_t *n, uint32_t *old_value) {
    static uint8_t *fixed = NULL;
    static size_t fixed_size = 0;
    uint32_t len = *n;
    bool any = false;
    for (uint32_t i = 0; i + 4 < len; i++) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
        int type = data[i + 3] & 31;
        if (type == 7) { any = true; break; }
        if (type >= 1 && type <= 5) break;                 /* the picture starts here: no SPS before it */
    }
    if (!any) return data;
    size_t need = (size_t) len + (size_t) len / 3 + 4096;
    if (fixed_size < need) {
        g_free(fixed);
        fixed_size = need;
        fixed = (uint8_t *) g_malloc(fixed_size);
    }
    size_t on = 0;
    bool changed = false;
    uint32_t i = 0;
    while (i + 3 <= len) {
        /* find this NAL's start code and the next one */
        if (!(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)) { i++; continue; }
        uint32_t start = i + 3, j = start;
        while (j + 3 <= len && !(data[j] == 0 && data[j + 1] == 0 && (data[j + 2] == 1 ||
               (data[j + 2] == 0 && j + 3 < len && data[j + 3] == 1)))) j++;
        uint32_t end = j + 3 <= len ? j : len;
        size_t nal_len = (size_t) (end - start);
        if (on + 4 + nal_len + 64 > fixed_size) return data; /* never write past fixed_size */
        memcpy(fixed + on, "\0\0\0\1", 4);
        on += 4;
        uint32_t old = 0;
        size_t fn = (data[start] & 31) == 7 ? h264_fix_sps(data + start, nal_len, fixed + on, fixed_size - on, &old) : 0;
        if (fn) {
            on += fn;
            changed = true;
            if (old_value) *old_value = old;
        } else {
            memcpy(fixed + on, data + start, nal_len);
            on += nal_len;
        }
        i = end;
    }
    if (!changed) return data;
    *n = (uint32_t) on;
    return fixed;
}

/* ------------------------------------------------------------------ how coarsely a picture is coded */

typedef struct {
    bool known, cabac, bottom_poc, redundant, weighted;
    int32_t qp;
} pps_t;

static void read_pps(bits_t *r, pps_t *p) {
    memset(p, 0, sizeof *p);
    rd_ue(r); rd_ue(r);                                    /* ids */
    p->cabac = rd(r, 1);
    p->bottom_poc = rd(r, 1);
    if (rd_ue(r)) return;                                  /* slice groups: nobody uses them */
    rd_ue(r); rd_ue(r);                                    /* references */
    p->weighted = rd(r, 1); rd(r, 2);
    p->qp = 26 + rd_se(r); rd_se(r); rd_se(r);
    rd(r, 2);                                              /* deblocking, constrained intra */
    p->redundant = rd(r, 1);
    p->known = !r->bad;
}

static int slice_qp(bits_t *r, uint8_t header, const sps_t *sps, const pps_t *pps) {
    bool idr = (header & 31) == 5;
    rd_ue(r);
    uint32_t type = rd_ue(r) % 5;                          /* 0 P, 1 B, 2 I */
    if (type == 1 || type > 2) return -1;
    rd_ue(r);
    if (sps->planes) rd(r, 2);
    rd(r, (int) sps->frame_num_bits);
    bool field = false;
    if (!sps->frames_only && rd(r, 1)) { field = true; rd(r, 1); }
    if (idr) rd_ue(r);
    if (sps->poc_type == 0) {
        rd(r, (int) sps->poc_bits);
        if (pps->bottom_poc && !field) rd_se(r);
    } else if (sps->poc_type == 1 && !sps->poc_always_zero) {
        rd_se(r);
        if (pps->bottom_poc && !field) rd_se(r);
    }
    if (pps->redundant) rd_ue(r);
    if (type == 0) {
        if (pps->weighted) return -1;
        if (rd(r, 1)) rd_ue(r);                            /* another number of references */
        if (rd(r, 1)) while (!r->bad && rd_ue(r) != 3) rd_ue(r);                 /* another order of them */
    }
    if ((header >> 5) & 3) {                               /* a reference picture: how the others are kept */
        if (idr) rd(r, 2);
        else if (rd(r, 1)) {
            uint32_t op;
            while (!r->bad && (op = rd_ue(r)) != 0) {
                if (op != 5) rd_ue(r);
                if (op == 3) rd_ue(r);
            }
        }
    }
    if (pps->cabac && type != 2) rd_ue(r);
    int32_t qp = pps->qp + rd_se(r);
    return r->bad || qp < 0 || qp > 51 ? -1 : (int) qp;
}

int h264_picture_qp(const uint8_t *data, uint32_t n) {
    static sps_t sps;
    static pps_t pps;
    static bool have_sps = false;
    uint8_t rbsp[512];
    for (uint32_t i = 0; i + 4 < n; i++) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
        const uint8_t *nal = data + i + 3;
        int type = nal[0] & 31;
        if (type != 7 && type != 8 && type != 1 && type != 5) { i += 3; continue; }
        bits_t r = { rbsp, unescape(nal, n - i - 3, rbsp, sizeof rbsp), 0, false };
        if (type == 7) {
            read_sps(&r, &sps);
            have_sps = !r.bad;
            pps.known = false;
        } else if (type == 8) {
            read_pps(&r, &pps);
        } else {
            return have_sps && pps.known ? slice_qp(&r, nal[0], &sps, &pps) : -1;
        }
        i += 3;
    }
    return -1;
}
