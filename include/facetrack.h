#ifndef AURORA_FACETRACK_H
#define AURORA_FACETRACK_H

/* Finding the viewer's face in the inner camera's picture, for the New 3DS's
 * head-tracked 3D (FaceTrack.c, run by the ARM11 core in Cam11.c).
 *
 * Aurora's own code: a frontal-face LBP cascade (the KU Leuven model OpenCV
 * ships, BSD licence, in face_cascade.h) run over a small picture pyramid,
 * then the detections grouped. Nothing in it comes from Nintendo's QTM, which
 * uses a different, commercial face library; only the constants that turn a
 * face's place into a barrier position (barrier.h) were read from QTM.
 *
 * No hardware here: tests/facetrack runs it on the PC. */

#include <stdint.h>

#define FT_W 160 /* the camera's 320 x 240, halved */
#define FT_H 120

typedef struct {
  int found;
  int x, y, size; /* the face's square, in FT_W x FT_H pixels */
  int votes;      /* detections grouped into it */
  int cx16;       /* its centre across, in 1/16 pixels */
} FtFace;

typedef struct {
  uint8_t img[FT_W * FT_H];       /* this frame, halved */
  uint8_t lvl[FT_W * FT_H];       /* one pyramid level */
  uint32_t ii[(FT_W + 1) * (FT_H + 1)];
  FtFace last;                    /* where the face was, for the next search */
  int misses;                     /* frames since it was last found */
  uint32_t windows;               /* windows tried in the last frame */
  void (*tick)(void);             /* if set, run every 512 windows */
} FtState;

/* The camera's 320 x 240 YUYV (or UYVY when `luma_odd`) frame, top row
 * first, as luma at half size, each pixel the mean of four. `mirror` flips it
 * left to right. */
void ft_from_yuyv(uint8_t *dst, const uint32_t *yuyv, int luma_odd,
                  int mirror);

/* Looks for the face in s->img: near the last one first, then everywhere.
 * Fills `out` (found 0 when there is none) and returns out->found. */
int ft_detect(FtState *s, FtFace *out);
/* For the tests: the stages the window at (x, y) of s->img passes. */
int ft_window_stages(FtState *s, int x, int y);
void ft_reset(FtState *s); /* forgets the face; keeps `tick` */

/* The barrier position for a face centred `cx16` sixteenths of a pixel
 * across the halved picture, in 1/256 positions from 0 up to (not including) 12 * 256:
 * centre + gain * x, x running -0.5..0.5 across the picture (negated when
 * `reverse`), wrapped round the twelve positions. */
int ft_position_256(int cx16, int centre_256, int gain_256, int reverse);

#endif
