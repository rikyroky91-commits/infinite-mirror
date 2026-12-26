/*
 * Infinite Mirror - undoing an enlargement: the arithmetic (im_unscale does it on the graphics card).
 *
 * The Nintendo Switch sends 1920x1080 also when the game draws less: it enlarges the picture with a 2-tap filter, which
 * blurs it, and an upscaler makes little of a blurred picture. But each pixel it sends is a known mix of two pixels of
 * the game, and it sends more pixels than the game drew: the game's own can be computed back (least squares).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#ifndef UNSCALE_MATH_H
#define UNSCALE_MATH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* which pixels lie on each other: the centres of the two pictures, their first pixels, or the first and the last */
enum { UNSCALE_CENTRE, UNSCALE_CORNER, UNSCALE_ENDS, UNSCALE_KINDS };

/* Along one side: every pixel drawn is the sum of UNSCALE_TAPS pixels sent. A row of the table: the first of them, then
 * their weights. drawn < sent <= 15/8 drawn, and drawn at least 2 * UNSCALE_TAPS. */
#define UNSCALE_TAPS 16
#define UNSCALE_ROW (1 + UNSCALE_TAPS)
void unscale_rows(int drawn, int sent, int kind, float *rows /* drawn * UNSCALE_ROW */);

/* How far a picture is from being such an enlargement: sent x columns brightness values, one column after the other.
 * Mean square of what is left after undoing and redoing it; *detail: mean square of its fine detail, to compare with. */
float unscale_misfit(const float *luma, int columns, int sent, int drawn, int kind, const float *rows, float *detail);

#ifdef __cplusplus
}
#endif
#endif
