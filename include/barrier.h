#ifndef AURORA_BARRIER_H
#define AURORA_BARRIER_H

/* The New 3DS's parallax mask: twelve liquid-crystal units (bits 0-11, 1 =
 * opaque) and the common electrode (bit 12) on the TCA6416A expander, written
 * as the pattern and its inverse in turn (Stereo11.c).
 *
 * The patterns are QTM's, in QTM's order (read from its table in a dump of the
 * console's own QTM module, 2026-12-08), so a position here is the position
 * QTM and System Settings mean: each step moves the slits by one unit, which
 * follows a head moving a sixth of the eyes' distance apart at the best
 * viewing distance. The pattern QTM shows with super-stable 3D off sits
 * between positions 5 and 6, with slits one unit narrower. */

#include <stdint.h>

#define BARRIER_POSITIONS 12

static const uint16_t barrier_patterns[BARRIER_POSITIONS] = {
    0x3F0, 0x7E0, 0xFC0, 0xF81, 0xF03, 0xE07,
    0xC0F, 0x81F, 0x03F, 0x07E, 0x0FC, 0x1F8,
};
#define BARRIER_FIXED 0xE0Fu

/* Head tracking, from the same dump: QTM turns where the eyes' midpoint is
 * across the inner camera's picture (x / width - 0.5: -0.5 at one edge, +0.5
 * at the other) into positions by
 *     position = centre + x * BARRIER_GAIN,
 * BARRIER_GAIN = 301 mm (the viewing distance it assumes) * 12
 *               * tan(66.4 deg / 2) (the camera's horizontal field of view)
 *               / 62 mm (the distance between the eyes) = 38.1,
 * so a head moving 10 mm (twelve positions are two eye distances) needs one
 * step; its default centre 6.5, which System Settings' calibration moves by up to
 * one either way. Aurora starts at 6, the position that looked sharpest
 * straight on on the first console tried; Settings moves it. Kept in 1/256
 * units. */
#define BARRIER_GAIN_256   9759 /* 38.12 * 256 */
#define BARRIER_CENTRE_256 (6 * 256)

static inline uint32_t barrier_pattern(int pos) {
  if (pos < 0 || pos >= BARRIER_POSITIONS)
    return BARRIER_FIXED;
  return barrier_patterns[pos];
}

#endif
