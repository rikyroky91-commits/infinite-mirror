/*
 * Infinite Mirror - undoing an enlargement: the arithmetic (see unscale_math.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 */

#include "unscale_math.h"

#include <string.h>

/* pixel k of the picture sent = (1 - *part) * drawn[return value] + *part * drawn[return value + 1] */
static int source(int k, int drawn, int sent, int kind, float *part) {
    double x = kind == UNSCALE_CENTRE ? (k + 0.5) * drawn / sent - 0.5 :
               kind == UNSCALE_CORNER ? (double) k * drawn / sent : (double) k * (drawn - 1) / (sent - 1);
    if (x < 0) x = 0;
    if (x > drawn - 1) x = drawn - 1;
    int i = (int) x;
    if (i > drawn - 2) i = drawn - 2;
    *part = (float) (x - i);
    return i;
}

/* With A the enlargement, the rows of (A'A + e)^-1 A'. A'A only links neighbours, and its inverse fades away quickly:
 * HALF pixels on each side are plenty. */
void unscale_rows(int drawn, int sent, int kind, float *rows) {
    enum { HALF = 24, SIZE = 2 * HALF + 1 };
    for (int i = 0; i < drawn; i++) {
        int from = i - HALF, first = (int) ((i + 0.5) * sent / drawn - UNSCALE_TAPS / 2.0 + 0.5);
        if (from > drawn - SIZE) from = drawn - SIZE;
        if (from < 0) from = 0;
        if (first > sent - UNSCALE_TAPS) first = sent - UNSCALE_TAPS;
        if (first < 0) first = 0;
        const int size = drawn < SIZE ? drawn : SIZE;
        double diagonal[SIZE], beside[SIZE], x[SIZE];
        for (int j = 0; j < size; j++) {
            diagonal[j] = 0.01;                                /* e: keeps the noise of the compression down */
            beside[j] = 0;
            x[j] = from + j == i;
        }
        for (int k = (int) ((double) from * sent / drawn) - 3; k < sent; k++) {
            float part;
            if (k < 0) continue;
            int j = source(k, drawn, sent, kind, &part) - from;
            if (j >= size) break;
            if (j >= 0) diagonal[j] += (1 - part) * (1 - part);
            if (j + 1 >= 0 && j + 1 < size) diagonal[j + 1] += part * part;
            if (j >= 0 && j + 1 < size) beside[j] += part * (1 - part);
        }
        for (int j = 1; j < size; j++) {
            double f = beside[j - 1] / diagonal[j - 1];
            diagonal[j] -= f * beside[j - 1];
            x[j] -= f * x[j - 1];
        }
        for (int j = size - 1; j >= 0; j--) x[j] = (x[j] - (j + 1 < size ? beside[j] * x[j + 1] : 0)) / diagonal[j];

        float *row = rows + i * UNSCALE_ROW, sum = 0;
        row[0] = (float) first;
        for (int t = 0; t < UNSCALE_TAPS; t++) {
            float part;
            int j = source(first + t, drawn, sent, kind, &part) - from;
            double w = (j >= 0 && j < size ? x[j] * (1 - part) : 0) + (j + 1 >= 0 && j + 1 < size ? x[j + 1] * part : 0);
            row[1 + t] = (float) w;
            sum += (float) w;
        }
        for (int t = 0; t < UNSCALE_TAPS; t++) row[1 + t] /= sum;
    }
}

float unscale_misfit(const float *luma, int columns, int sent, int drawn, int kind, const float *rows, float *detail) {
    enum { MOST = 2160 };
    float game[MOST];
    double misfit = 0, fine = 0;
    if (drawn > MOST) return 0;
    for (int c = 0; c < columns; c++, luma += sent) {
        for (int i = 0; i < drawn; i++) {
            const float *row = rows + i * UNSCALE_ROW, *from = luma + (int) row[0];
            float sum = 0;
            for (int t = 0; t < UNSCALE_TAPS; t++) sum += row[1 + t] * from[t];
            game[i] = sum;
        }
        for (int k = 1; k < sent - 1; k++) {
            float part;
            int i = source(k, drawn, sent, kind, &part);
            float e = luma[k] - (1 - part) * game[i] - part * game[i + 1], d = luma[k] - (luma[k - 1] + luma[k + 1]) / 2;
            misfit += e * e;
            fine += d * d;
        }
    }
    const double n = (double) columns * (sent - 2);
    if (detail) *detail = (float) (fine / n);
    return (float) (misfit / n);
}
