/* The head tracker's face finder (src/os/FaceTrack.c) on the PC. See README.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "facetrack.h"
#include "face_cascade.h"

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

static uint32_t rng = 7;
static uint32_t rnd(void) {
  rng = rng * 1103515245u + 12345u;
  return rng >> 8;
}

static FtState st;

static void test_yuyv(void) {
  static uint32_t yuyv[320 * 240 / 2];
  static uint8_t out[FT_W * FT_H];
  for (int odd = 0; odd < 2; odd++)
    for (int mirror = 0; mirror < 2; mirror++) {
      int bad = 0;
      for (int y = 0; y < 240; y++)
        for (int x = 0; x < 160; x++) {
          uint32_t y0 = (uint32_t)(2 * x + y) & 0xFFu, y1 = (uint32_t)(2 * x + 1 + y) & 0xFFu;
          uint32_t u = 0x55, v = 0xAA;
          yuyv[y * 160 + x] = odd ? (u | y0 << 8 | v << 16 | y1 << 24)
                                  : (y0 | u << 8 | y1 << 16 | v << 24);
        }
      ft_from_yuyv(out, yuyv, odd, mirror);
      for (int y = 0; y < FT_H && !bad; y++)
        for (int x = 0; x < FT_W; x++) {
          int sx = 2 * x, sy = 2 * y, s = 0;
          for (int dy = 0; dy < 2; dy++)
            for (int dx = 0; dx < 2; dx++)
              s += (sx + dx + sy + dy) & 0xFF;
          int want = (s + 2) >> 2;
          int got = out[y * FT_W + (mirror ? FT_W - 1 - x : x)];
          if (got != want) {
            bad = 1;
            CHECK(0, "yuyv odd %d mirror %d: (%d,%d) %d, want %d", odd, mirror,
                  x, y, got, want);
            break;
          }
        }
      CHECK(!bad, "luma halved, order %d, mirror %d", odd, mirror);
    }
}

/* The cascade the plain way: every cell summed pixel by pixel. */
static int cell(const uint8_t *img, int w, int x, int y, int cw, int ch) {
  int s = 0;
  for (int j = 0; j < ch; j++)
    for (int i = 0; i < cw; i++)
      s += img[(y + j) * w + x + i];
  return s;
}

static int reference(const uint8_t *img, int w, int wx, int wy) {
  for (int st_ = 0; st_ < FC_STAGES; st_++) {
    int32_t sum = 0;
    for (int k = 0; k < fc_stages[st_].count; k++) {
      const FcWeak *wk = &fc_weaks[fc_stages[st_].first + k];
      const FcFeat *f = &fc_feats[wk->feat];
      int c[3][3];
      for (int r = 0; r < 3; r++)
        for (int q = 0; q < 3; q++)
          c[r][q] = cell(img, w, wx + f->x + q * f->w, wy + f->y + r * f->h,
                         f->w, f->h);
      int m = c[1][1];
      unsigned code = (c[0][0] >= m) << 7 | (c[0][1] >= m) << 6 |
                      (c[0][2] >= m) << 5 | (c[1][2] >= m) << 4 |
                      (c[2][2] >= m) << 3 | (c[2][1] >= m) << 2 |
                      (c[2][0] >= m) << 1 | (c[1][0] >= m);
      int bit = (wk->subset[code >> 5] >> (code & 31)) & 1;
      sum += wk->leaf[bit ? 0 : 1];
    }
    if (sum < fc_stages[st_].threshold)
      return st_;
  }
  return FC_STAGES;
}

/* Detections only where the plain evaluator also passes every stage: a
 * picture with a face-like blob made to pass, or not, both agree. */
static void test_cascade(void) {
  int agree = 1, deepest = 0;
  for (int t = 0; t < 20; t++) {
    FtFace f;
    /* Smooth noise, which the early stages pass now and then. */
    for (int i = 0; i < FT_W * FT_H; i++)
      st.img[i] = (uint8_t)(rnd() & 0xFF);
    for (int pass = 0; pass < 2; pass++)
      for (int y = 1; y < FT_H - 1; y++)
        for (int x = 1; x < FT_W - 1; x++)
          st.img[y * FT_W + x] =
              (uint8_t)((st.img[y * FT_W + x] * 4 + st.img[y * FT_W + x - 1] +
                         st.img[y * FT_W + x + 1] + st.img[(y - 1) * FT_W + x] +
                         st.img[(y + 1) * FT_W + x]) / 8);
    ft_reset(&st);
    ft_detect(&st, &f);
    CHECK(st.windows > 1000, "a full search tries windows (%u)", st.windows);
    /* At level 0 the detector's windows are the picture's own pixels. */
    for (int k = 0; k < 300; k++) {
      int x = (int)(rnd() % (FT_W - FC_WIN_W + 1)),
          y = (int)(rnd() % (FT_H - FC_WIN_H + 1));
      int ref = reference(st.img, FT_W, x, y);
      int got = ft_window_stages(&st, x, y);
      if (ref != got && agree) {
        agree = 0;
        CHECK(0, "window %d,%d: %d stages, the plain way %d", x, y, got, ref);
      }
      deepest = ref > deepest ? ref : deepest;
    }
  }
  CHECK(agree, "cascade agrees with the plain evaluator");
  CHECK(deepest >= 1, "some windows got past the first stage (%d)", deepest);
}

static void test_position(void) {
  int p;
  p = ft_position_256(FT_W * 8, 6 * 256, 9759, 0);
  CHECK(p == 6 * 256, "centred face: the centre (%d)", p);
  p = ft_position_256(FT_W * 16, 6 * 256, 9759, 0);
  CHECK(p == ((6 * 256 + 9759 / 2) % (12 * 256)),
        "right edge: centre + half the gain (%d)", p);
  p = ft_position_256(0, 6 * 256, 9759, 0);
  {
    int want = (6 * 256 - 9759 / 2) % (12 * 256);
    if (want < 0)
      want += 12 * 256;
    CHECK(p == want, "left edge wraps round (%d, want %d)", p, want);
  }
  CHECK(ft_position_256(FT_W * 16, 6 * 256, 9759, 1) ==
            ft_position_256(0, 6 * 256, 9759, 0),
        "reverse mirrors");
  for (int cx = 0; cx <= FT_W * 16; cx += 7) {
    int q = ft_position_256(cx, 3 * 256 + 100, 9759, cx & 1);
    if (q < 0 || q >= 12 * 256) {
      CHECK(0, "position %d out of range at %d", q, cx);
      break;
    }
  }
  /* QTM's x runs -0.5..0.5, so a face moving 1/38 of the whole picture
   * (about 10 mm of head at 30 cm) moves the barrier by one. */
  p = ft_position_256(FT_W * 8 + 67, 0, 9759, 0); /* 4.2 px */
  CHECK(p > 245 && p < 265, "four pixels right of centre is about one step (%d)", p);
}

static int load_pgm(const char *path) {
  FILE *f = fopen(path, "rb");
  char m[3];
  int w, h, mx;
  if (!f)
    return 0;
  if (fscanf(f, "%2s %d %d %d", m, &w, &h, &mx) != 4 || w != FT_W ||
      h != FT_H) {
    fclose(f);
    return 0;
  }
  fgetc(f);
  if (fread(st.img, 1, sizeof(st.img), f) != sizeof(st.img)) {
    fclose(f);
    return 0;
  }
  fclose(f);
  return 1;
}

int main(int argc, char **argv) {
  test_yuyv();
  test_cascade();
  test_position();
  for (int i = 1; i < argc; i++) {
    FtFace f;
    if (!load_pgm(argv[i])) {
      printf("%s: not a %dx%d PGM\n", argv[i], FT_W, FT_H);
      continue;
    }
    ft_reset(&st);
    ft_detect(&st, &f);
    printf("%s: %s", argv[i], f.found ? "face" : "no face");
    if (f.found)
      printf(" at %d,%d size %d (%d votes), barrier %.2f", f.x, f.y, f.size,
             f.votes, ft_position_256(f.cx16, 6 * 256, 9759, 0) / 256.0);
    printf(", %u windows\n", st.windows);
  }
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
