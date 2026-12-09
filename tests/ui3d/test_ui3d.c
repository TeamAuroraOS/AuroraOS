/* The 3D slider's pieces (src/os/Stereo2d.c) on the PC, against plain
 * references, and its banner depths against the real projection
 * (p3d_persp_stereo_tilt in src/os/P3d9.c). See README.md. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "p3d.h"
#include "stereo2d.h"

static int checks, fails;

#define CHECK(c, ...)                                                          \
  do {                                                                         \
    checks++;                                                                  \
    if (!(c)) {                                                                \
      fails++;                                                                 \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);                              \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
    }                                                                          \
  } while (0)

static uint32_t rng = 12345;
static uint32_t rnd(void) {
  rng = rng * 1103515245u + 12345u;
  return rng >> 8;
}

static uint8_t *fb(void) {
  uint8_t *p = aligned_alloc(16, S2D_FB);
  return p;
}

static void fill_random(uint8_t *p) {
  for (uint32_t i = 0; i < S2D_FB; i++)
    p[i] = (uint8_t)rnd();
}

static const uint8_t *px(const uint8_t *f, int x, int y) {
  return f + (uint32_t)x * S2D_COL + (uint32_t)(S2D_H - 1 - y) * 3u;
}
static uint8_t *pxw(uint8_t *f, int x, int y) {
  return f + (uint32_t)x * S2D_COL + (uint32_t)(S2D_H - 1 - y) * 3u;
}
static int same_px(const uint8_t *a, const uint8_t *b) {
  return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}
static int clampx(int x) { return x < 0 ? 0 : x >= S2D_W ? S2D_W - 1 : x; }

static void test_shift(void) {
  uint8_t *src = fb(), *dst = fb(), *gpu = fb();
  static const int shifts[] = {0, 1, 5, 8, -1, -5, -8, 399, -399, 400, -450};
  fill_random(src);
  for (unsigned k = 0; k < sizeof(shifts) / sizeof(shifts[0]); k++) {
    int s = shifts[k], bad = 0;
    memset(dst, 0xEE, S2D_FB);
    s2d_shift(dst, src, s);
    for (int x = 0; x < S2D_W && !bad; x++)
      for (int y = 0; y < S2D_H; y++)
        if (!same_px(px(dst, x, y), px(src, clampx(x - s), y))) {
          bad = 1;
          CHECK(0, "shift %d: pixel (%d,%d)", s, x, y);
          break;
        }
    CHECK(!bad, "shift %d", s);
    /* What Ui3d.c does: the bulk copied separately, then only the edges. */
    if (s > -S2D_W && s < S2D_W) {
      int n = s < 0 ? -s : s;
      memset(gpu, 0xEE, S2D_FB);
      memcpy(gpu + (s > 0 ? (uint32_t)n * S2D_COL : 0u),
             src + (s < 0 ? (uint32_t)n * S2D_COL : 0u),
             (uint32_t)(S2D_W - n) * S2D_COL);
      s2d_shift_edges(gpu, src, s);
      CHECK(!memcmp(gpu, dst, S2D_FB), "bulk + edges = shift, %d", s);
    }
  }
  free(src);
  free(dst);
  free(gpu);
}

/* A screen: wallpaper W, a card and some scattered pixels drawn over it, one
 * of them the wallpaper's own colour (which must count as wallpaper). */
static void make_screen(uint8_t *w, uint8_t *m, uint8_t *mask) {
  fill_random(w);
  memcpy(m, w, S2D_FB);
  memset(mask, 0, S2D_W * S2D_H);
  for (int x = 60; x < 341; x++)
    for (int y = 70; y < 171; y++) {
      uint8_t *p = pxw(m, x, y);
      p[0] = (uint8_t)(x * 3);
      p[1] = (uint8_t)(y * 5);
      p[2] = (uint8_t)(~p[0] ^ 0x5A);
      if (!same_px(p, px(w, x, y)))
        mask[y * S2D_W + x] = 1;
    }
  for (int i = 0; i < 500; i++) {
    int x = (int)(rnd() % S2D_W), y = (int)(rnd() % S2D_H);
    uint8_t *p = pxw(m, x, y);
    p[rnd() % 3] ^= (uint8_t)(1 + rnd() % 255);
    mask[y * S2D_W + x] = !same_px(p, px(w, x, y));
  }
  {
    /* Drawn, but the same as the wallpaper there. */
    uint8_t *p = pxw(m, 200, 120);
    memcpy(p, px(w, 200, 120), 3);
    mask[120 * S2D_W + 200] = 0;
  }
}

static void test_overlay(void) {
  uint8_t *w = fb(), *m = fb(), *l = fb(), *r = fb();
  uint8_t *mask = malloc(S2D_W * S2D_H);
  static const int tops[] = {0, 22, 36, 239, 240};
  make_screen(w, m, mask);
  for (unsigned k = 0; k < sizeof(tops) / sizeof(tops[0]); k++) {
    int top = tops[k], bad = 0;
    uint32_t want = 0, got;
    s2d_shift(l, w, -7);
    s2d_shift(r, w, 7);
    got = s2d_overlay(l, r, m, w, top);
    for (int y = top; y < S2D_H; y++)
      for (int x = 0; x < S2D_W; x++)
        want += mask[y * S2D_W + x];
    CHECK(got == want, "top %d: %u pixels copied, %u differ", top, got, want);
    for (int x = 0; x < S2D_W && bad < 3; x++)
      for (int y = 0; y < S2D_H && bad < 3; y++) {
        int content = y >= top && mask[y * S2D_W + x];
        const uint8_t *el = content ? px(m, x, y) : px(w, clampx(x + 7), y);
        const uint8_t *er = content ? px(m, x, y) : px(w, clampx(x - 7), y);
        if (!same_px(px(l, x, y), el) || !same_px(px(r, x, y), er)) {
          bad++;
          CHECK(0, "top %d: (%d,%d) %s", top, x, y,
                content ? "content not at the screen" : "wallpaper not behind");
        }
      }
    CHECK(!bad, "top %d: every pixel where it belongs", top);
  }
  free(w);
  free(m);
  free(l);
  free(r);
  free(mask);
}

static void test_bar(void) {
  uint8_t *src = fb(), *ref = fb(), *dst = fb();
  static const int hs[] = {22, 36, 1, 240};
  static const int shifts[] = {3, -3, 0, 12, -12};
  fill_random(src);
  for (unsigned i = 0; i < sizeof(hs) / sizeof(hs[0]); i++)
    for (unsigned j = 0; j < sizeof(shifts) / sizeof(shifts[0]); j++) {
      int h = hs[i], s = shifts[j], bad = 0;
      memcpy(ref, src, S2D_FB);
      memcpy(dst, src, S2D_FB);
      s2d_bar(dst, src, h, s); /* apart */
      for (int x = 0; x < S2D_W && !bad; x++)
        for (int y = 0; y < S2D_H; y++) {
          const uint8_t *e = y < h ? px(src, clampx(x - s), y) : px(src, x, y);
          if (!same_px(px(dst, x, y), e)) {
            bad = 1;
            CHECK(0, "bar h %d shift %d: (%d,%d)", h, s, x, y);
            break;
          }
        }
      CHECK(!bad, "bar h %d shift %d", h, s);
      s2d_bar(ref, ref, h, s); /* in place */
      CHECK(!memcmp(ref, dst, S2D_FB), "bar in place = apart, h %d shift %d",
            h, s);
    }
  free(src);
  free(ref);
  free(dst);
}

static void test_hash(void) {
  static uint32_t refh[S2D_W];
  uint8_t *f = fb();
  fill_random(f);
  s2d_bar_hashes(f, 22, refh);
  CHECK(s2d_bar_same(f, 22, refh), "the same bar matches");
  pxw(f, 100, 30)[1] ^= 1; /* below the bar */
  CHECK(s2d_bar_same(f, 22, refh), "a change below the bar is not the bar");
  for (int y = 0; y < 22; y++) {
    pxw(f, 399, y)[0] ^= 0x10;
    CHECK(!s2d_bar_same(f, 22, refh), "one channel changed at row %d", y);
    pxw(f, 399, y)[0] ^= 0x10;
  }
  pxw(f, 0, 0)[2] ^= 0x80;
  CHECK(!s2d_bar_same(f, 22, refh), "the top-left pixel");
  free(f);
}

/* Where the top screen shows a point: the projection's row 1 is the screen's
 * x after the tilt, 200 pixels to the unit, negative to the right. */
static float screen_x(const P3dMtx *m, float x, float y, float z) {
  float cx = m->m[1][0] * x + m->m[1][1] * y + m->m[1][2] * z + m->m[1][3];
  float cw = m->m[3][0] * x + m->m[3][1] * y + m->m[3][2] * z + m->m[3][3];
  return 200.0f - 200.0f * cx / cw;
}

static void test_converge(void) {
  const float aspect = 400.0f / 240.0f;
  static const float cases[][5] = {
      /* near, far, back_px, front_px, tan_half */
      {4.0f, 6.0f, 5.25f, 2.0f, 0.577f},   {1.0f, 30.0f, 5.25f, 2.0f, 0.414f},
      {10.0f, 10.5f, 5.25f, 2.0f, 0.577f}, {0.2f, 3.0f, 2.0f, 0.5f, 1.0f},
      {50.0f, 120.0f, 7.0f, 3.0f, 0.268f}, {2.0f, 2.0f, 5.0f, 2.0f, 0.577f},
      {3.0f, 9.0f, 5.0f, 0.0f, 0.577f},
  };
  for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
    float zn = cases[k][0], zf = cases[k][1], bp = cases[k][2],
          fp = cases[k][3], th = cases[k][4], e, s;
    float dn, df;
    s2d_converge(zn, zf, bp, fp, th, aspect, &e, &s);
    dn = s2d_disparity(zn, e, s, th, aspect);
    df = s2d_disparity(zf, e, s, th, aspect);
    CHECK(e >= 0.0f && e <= 0.1f * zn + 1e-5f, "case %u: eye %f within cap", k,
          e);
    CHECK(df <= bp + 0.01f && dn >= -fp - 0.01f,
          "case %u: far %+.3f px (<= %.2f), near %+.3f px (>= -%.2f)", k, df,
          bp, dn, fp);
    if (zf > zn * 1.01f && e < 0.1f * zn - 1e-4f)
      CHECK(fabsf(df - bp) < 0.02f && fabsf(dn + fp) < 0.02f,
            "case %u: fills the room: far %+.3f near %+.3f", k, df, dn);
    if (zf > zn * 1.01f && bp + fp > 0.0f)
      CHECK(fabsf(df * fp + dn * bp) < 0.02f * (bp + fp),
            "case %u: split in the room's ratio", k);
    /* The real matrices, both eyes, a point straight ahead and one off to
     * the side: their pictures differ by twice the disparity. */
    for (int far_end = 0; far_end < 2; far_end++)
      for (int side = 0; side < 2; side++) {
        P3dMtx lm, rm;
        float d = far_end ? zf : zn, x = side ? 0.3f * d : 0.0f;
        float want = s2d_disparity(d, e, s, th, aspect);
        p3d_persp_stereo_tilt(&lm, th, aspect, 0.05f, 200.0f, -e, s);
        p3d_persp_stereo_tilt(&rm, th, aspect, 0.05f, 200.0f, e, s);
        float xl = screen_x(&lm, x, 0.1f, -d), xr = screen_x(&rm, x, 0.1f, -d);
        CHECK(fabsf((xr - xl) - 2.0f * want) < 0.01f,
              "case %u depth %.2f side %d: eyes %.3f apart, want %.3f", k, d,
              side, xr - xl, 2.0f * want);
      }
    {
      /* The depth that lands on the screen does, and behind it the right
       * eye's picture is to the right. */
      P3dMtx lm, rm;
      p3d_persp_stereo_tilt(&lm, th, aspect, 0.05f, 200.0f, -e, s);
      p3d_persp_stereo_tilt(&rm, th, aspect, 0.05f, 200.0f, e, s);
      CHECK(fabsf(screen_x(&lm, 0, 0, -s) - screen_x(&rm, 0, 0, -s)) < 1e-3f,
            "case %u: the screen depth has no disparity", k);
      if (e > 0.0f)
        CHECK(screen_x(&rm, 0, 0, -2.0f * s) > screen_x(&lm, 0, 0, -2.0f * s),
              "case %u: behind the screen the right eye sees it further right",
              k);
    }
  }
  {
    float e, s;
    s2d_converge(5.0f, 5.0f, 5.0f, 2.0f, 0.577f, aspect, &e, &s);
    CHECK(e == 0.0f && s == 5.0f, "flat: eye %f screen %f", e, s);
    s2d_converge(5.0f, 9.0f, 0.0f, 0.0f, 0.577f, aspect, &e, &s);
    CHECK(e == 0.0f, "no room: flat");
    s2d_converge(0.0f, 9.0f, 5.0f, 2.0f, 0.577f, aspect, &e, &s);
    CHECK(e == 0.0f && s > 0.0f, "near 0: flat");
  }
}

/* The whole picture, as Ui3d.c builds it, written out for a look. */
static void write_pair(const char *dir) {
  uint8_t *w = fb(), *m = fb(), *l = fb(), *r = fb();
  uint8_t *mask = malloc(S2D_W * S2D_H);
  static uint32_t refh[S2D_W];
  char path[512];
  FILE *f;
  /* A smooth wallpaper with stripes, so its shift shows. */
  for (int x = 0; x < S2D_W; x++)
    for (int y = 0; y < S2D_H; y++) {
      uint8_t *p = pxw(w, x, y);
      int stripe = ((x + y / 2) / 12) & 1;
      p[0] = (uint8_t)(90 + y / 3 + stripe * 40); /* B */
      p[1] = (uint8_t)(40 + x / 8);
      p[2] = (uint8_t)(30 + stripe * 30);
    }
  memcpy(m, w, S2D_FB);
  (void)mask;
  for (int x = 0; x < S2D_W; x++)
    for (int y = 0; y < 22; y++) {
      uint8_t *p = pxw(m, x, y);
      p[0] = p[1] = p[2] = (uint8_t)(x % 50 < 25 ? 30 : 230);
    }
  s2d_bar_hashes(m, 22, refh);
  for (int x = 110; x < 290; x++)
    for (int y = 80; y < 160; y++) {
      uint8_t *p = pxw(m, x, y);
      p[0] = 240;
      p[1] = (uint8_t)(200 - (y - 80));
      p[2] = 250;
    }
  s2d_shift(l, w, -7);
  s2d_shift(r, w, 7);
  s2d_overlay(l, r, m, w, s2d_bar_same(m, 22, refh) ? 22 : 0);
  s2d_bar(l, m, 22, 3);
  s2d_bar(r, m, 22, -3);
  snprintf(path, sizeof(path), "%s/left.rgb", dir);
  if ((f = fopen(path, "wb"))) {
    fwrite(l, 1, S2D_FB, f);
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/right.rgb", dir);
  if ((f = fopen(path, "wb"))) {
    fwrite(r, 1, S2D_FB, f);
    fclose(f);
  }
  free(w);
  free(m);
  free(l);
  free(r);
  free(mask);
}

int main(int argc, char **argv) {
  test_shift();
  test_overlay();
  test_bar();
  test_hash();
  test_converge();
  if (argc > 1)
    write_pair(argv[1]);
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
