/*
 * Infinite Mirror - H.264 SPS fix-up, so that hardware decoders do not hold every picture.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef H264_SPS_H
#define H264_SPS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#define H264_DPB_FRAMES 4   /* the value max_dec_frame_buffering is raised to */

/* Rewrites one SPS NAL (header byte + escaped payload, no start code) into out.
 * Returns the new size, or 0 if the SPS needs no change or cannot be read. */
size_t h264_fix_sps(const uint8_t *nal, size_t len, uint8_t *out, size_t out_size, uint32_t *old_value);

/* Returns the Annex-B access unit with every SPS fixed, in a buffer that stays valid until the next call,
 * or data itself when nothing changes. *n is updated; *old_value (may be NULL) = the value replaced.
 * Not reentrant: one stream at a time. */
uint8_t *h264_fix_access_unit(uint8_t *data, uint32_t *n, uint32_t *old_value);

#ifdef __cplusplus
}
#endif

#endif
