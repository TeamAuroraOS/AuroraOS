#ifndef AURORA_STEREO2D_H
#define AURORA_STEREO2D_H

/* The pieces the OS builds a 3D picture of a flat screen from (Ui3d.c), kept
 * free of any hardware so they run on the PC too (tests/ui3d).
 *
 * Every buffer is the top screen's framebuffer layout: 400 columns of 240
 * pixels, each column 720 bytes, the pixel at (x, y) at x * 720 + (239 - y) * 3.
 * So a sideways shift moves whole columns, and the rows at the top of the
 * screen (y < h) are the last h * 3 bytes of every column.
 *
 * A shift is in pixels, positive to the right. A picture behind the screen has
 * its left eye's copy moved left and its right eye's moved right; one in front
 * of it the other way round. */

#include <stdint.h>

#define S2D_W   400
#define S2D_H   240
#define S2D_COL (S2D_H * 3)
#define S2D_FB  (S2D_W * S2D_COL)

/* dst = src moved `shift` columns; the columns it uncovers repeat the edge
 * column. dst and src must not overlap. */
void s2d_shift(uint8_t *dst, const uint8_t *src, int shift);

/* Only the columns s2d_shift() fills from the edge: what a copy of the
 * shifted part (made some other way, by the GPU) leaves to do. */
void s2d_shift_edges(uint8_t *dst, const uint8_t *src, int shift);

/* Every pixel of `m` that is not the wallpaper `w` at the same place, copied
 * into both `l` and `r` at that place: what the screen draws stays at the
 * screen's depth, over a wallpaper already in l and r at its own. Only rows
 * y >= `top` (the rows above are the bar's). Returns the number of pixels
 * copied. */
uint32_t s2d_overlay(uint8_t *l, uint8_t *r, const uint8_t *m,
                     const uint8_t *w, int top);

/* Rows y < h of `src`, moved `shift` columns into the same rows of `dst`,
 * the uncovered columns repeating the edge. dst may be src. */
void s2d_bar(uint8_t *dst, const uint8_t *src, int h, int shift);

/* A check value for rows y < h of column x, to tell whether a frame still has
 * the bar that was drawn (s2d_bar_hashes) without keeping its pixels. */
uint32_t s2d_bar_hash(const uint8_t *fb, int x, int h);
void s2d_bar_hashes(const uint8_t *fb, int h, uint32_t out[S2D_W]);
int s2d_bar_same(const uint8_t *fb, int h, const uint32_t ref[S2D_W]);

/* Where a 3D picture's eyes go so its depth fills the room between the bar
 * and the wallpaper. Everything drawn lies between `near` and `far` from the
 * camera (world units); `back_px` is how far behind the screen the farthest
 * point may appear and `front_px` how far in front the nearest may, both in
 * pixels per eye. `tan_half` and `aspect` are the camera's. Fills `eye` (the
 * offset per eye, world units; 0 for a flat picture) and `screen` (the depth
 * that lands on the screen), as p3d_persp_stereo_tilt() takes them. The eye
 * offset is held to a tenth of `near` so the eyes never see round the model. */
void s2d_converge(float near, float far, float back_px, float front_px,
                  float tan_half, float aspect, float *eye, float *screen);

/* The shift in pixels, per eye (the right eye's, the left is the negative), of
 * a point `depth` away under that projection: positive behind the screen. */
float s2d_disparity(float depth, float eye, float screen, float tan_half,
                    float aspect);

#endif
