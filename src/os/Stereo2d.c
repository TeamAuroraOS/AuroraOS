/* The pieces of the Home screen's and system screens' 3D: see stereo2d.h.
 * No hardware here, so tests/ui3d runs this file on the PC as it is. */
#include "stereo2d.h"

static void copy_bytes(uint8_t *d, const uint8_t *s, uint32_t n) {
  if (!(((uintptr_t)d | (uintptr_t)s | n) & 3u)) {
    uint32_t *dw = (uint32_t *)d;
    const uint32_t *sw = (const uint32_t *)s;
    for (n >>= 2; n; n--)
      *dw++ = *sw++;
    return;
  }
  while (n--)
    *d++ = *s++;
}

static int clamp_x(int x) { return x < 0 ? 0 : x >= S2D_W ? S2D_W - 1 : x; }

void s2d_shift_edges(uint8_t *dst, const uint8_t *src, int shift) {
  if (shift > 0) {
    int n = shift > S2D_W ? S2D_W : shift;
    for (int x = 0; x < n; x++)
      copy_bytes(dst + (uint32_t)x * S2D_COL, src, S2D_COL);
  } else if (shift < 0) {
    int n = -shift > S2D_W ? S2D_W : -shift;
    const uint8_t *edge = src + (uint32_t)(S2D_W - 1) * S2D_COL;
    for (int x = S2D_W - n; x < S2D_W; x++)
      copy_bytes(dst + (uint32_t)x * S2D_COL, edge, S2D_COL);
  }
}

void s2d_shift(uint8_t *dst, const uint8_t *src, int shift) {
  int n = shift < 0 ? -shift : shift;
  if (n < S2D_W) {
    uint32_t len = (uint32_t)(S2D_W - n) * S2D_COL;
    if (shift >= 0)
      copy_bytes(dst + (uint32_t)n * S2D_COL, src, len);
    else
      copy_bytes(dst, src + (uint32_t)n * S2D_COL, len);
  }
  s2d_shift_edges(dst, src, shift);
}

/* Four pixels are three words: whole groups that match are skipped at the
 * cost of six loads, and a group that does not is settled pixel by pixel so
 * no wallpaper pixel beside the content comes along at the screen's depth. */
uint32_t s2d_overlay(uint8_t *l, uint8_t *r, const uint8_t *m,
                     const uint8_t *w, int top) {
  uint32_t run, groups, copied = 0;
  if (top < 0)
    top = 0;
  if (top >= S2D_H)
    return 0;
  run = (uint32_t)(S2D_H - top) * 3u; /* rows top..239 start each column */
  groups = run / 12u;
  for (uint32_t x = 0; x < S2D_W; x++) {
    uint32_t base = x * S2D_COL, i = 0;
    const uint32_t *mw = (const uint32_t *)(m + base);
    const uint32_t *ww = (const uint32_t *)(w + base);
    for (uint32_t g = 0; g < groups; g++, mw += 3, ww += 3) {
      if (mw[0] == ww[0] && mw[1] == ww[1] && mw[2] == ww[2])
        continue;
      for (uint32_t p = 0; p < 12u; p += 3u) {
        uint32_t o = base + g * 12u + p;
        if (m[o] != w[o] || m[o + 1] != w[o + 1] || m[o + 2] != w[o + 2]) {
          l[o] = r[o] = m[o];
          l[o + 1] = r[o + 1] = m[o + 1];
          l[o + 2] = r[o + 2] = m[o + 2];
          copied++;
        }
      }
    }
    for (i = groups * 12u; i < run; i += 3u) {
      uint32_t o = base + i;
      if (m[o] != w[o] || m[o + 1] != w[o + 1] || m[o + 2] != w[o + 2]) {
        l[o] = r[o] = m[o];
        l[o + 1] = r[o + 1] = m[o + 1];
        l[o + 2] = r[o + 2] = m[o + 2];
        copied++;
      }
    }
  }
  return copied;
}

void s2d_bar(uint8_t *dst, const uint8_t *src, int h, int shift) {
  uint32_t off, len;
  if (h <= 0)
    return;
  if (h > S2D_H)
    h = S2D_H;
  off = (uint32_t)(S2D_H - h) * 3u;
  len = (uint32_t)h * 3u;
  /* In place, a move right must take each column before the one it reads is
   * overwritten, so it runs right to left; a move left the other way. */
  if (shift > 0) {
    for (int x = S2D_W - 1; x >= 0; x--)
      copy_bytes(dst + (uint32_t)x * S2D_COL + off,
                 src + (uint32_t)clamp_x(x - shift) * S2D_COL + off, len);
  } else {
    for (int x = 0; x < S2D_W; x++)
      copy_bytes(dst + (uint32_t)x * S2D_COL + off,
                 src + (uint32_t)clamp_x(x - shift) * S2D_COL + off, len);
  }
}

uint32_t s2d_bar_hash(const uint8_t *fb, int x, int h) {
  const uint8_t *p, *end;
  uint32_t v = 2166136261u;
  if (h <= 0)
    return 0;
  if (h > S2D_H)
    h = S2D_H;
  p = fb + (uint32_t)x * S2D_COL + (uint32_t)(S2D_H - h) * 3u;
  end = fb + (uint32_t)(x + 1) * S2D_COL;
  while (p < end && ((uintptr_t)p & 3u))
    v = (v ^ *p++) * 16777619u;
  for (; p + 4 <= end; p += 4)
    v = (v ^ *(const uint32_t *)p) * 16777619u;
  while (p < end)
    v = (v ^ *p++) * 16777619u;
  return v;
}

void s2d_bar_hashes(const uint8_t *fb, int h, uint32_t out[S2D_W]) {
  for (int x = 0; x < S2D_W; x++)
    out[x] = s2d_bar_hash(fb, x, h);
}

int s2d_bar_same(const uint8_t *fb, int h, const uint32_t ref[S2D_W]) {
  for (int x = 0; x < S2D_W; x++)
    if (s2d_bar_hash(fb, x, h) != ref[x])
      return 0;
  return 1;
}

/* p3d_persp_stereo_tilt() moves a point `depth` away by
 * (eye / ta) * (1 / depth - 1 / screen) in NDC, 200 pixels to the unit, with
 * ta = tan_half * aspect; the right eye's copy moves right behind the screen. */
float s2d_disparity(float depth, float eye, float screen, float tan_half,
                    float aspect) {
  float ta = tan_half * aspect;
  if (depth <= 0.0f || screen <= 0.0f || ta <= 0.0f)
    return 0.0f;
  return 200.0f * (eye / ta) * (1.0f / screen - 1.0f / depth);
}

void s2d_converge(float near, float far, float back_px, float front_px,
                  float tan_half, float aspect, float *eye, float *screen) {
  float ta = tan_half * aspect, a, k, e;
  if (back_px < 0.0f)
    back_px = 0.0f;
  if (front_px < 0.0f)
    front_px = 0.0f;
  if (near <= 0.0f || ta <= 0.0f) {
    *eye = 0.0f;
    *screen = near > 0.0f ? near : 1.0f;
    return;
  }
  if (far < near)
    far = near;
  a = 1.0f / near - 1.0f / far;
  /* Flat, or no room asked for: everything on the screen. */
  if (a <= 0.0005f / near || back_px + front_px <= 0.0f) {
    *eye = 0.0f;
    *screen = 0.5f * (near + far);
    return;
  }
  /* The screen splits the depth in the ratio of the room on either side, so
   * a smaller eye offset (the cap) keeps both ends inside it. */
  *screen = 1.0f / (1.0f / far + a * back_px / (back_px + front_px));
  k = (back_px + front_px) / a; /* 200 * eye / ta */
  e = k * ta / 200.0f;
  if (e > 0.1f * near)
    e = 0.1f * near;
  *eye = e;
}
