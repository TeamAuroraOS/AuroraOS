/* Finding the viewer's face for head-tracked 3D: see facetrack.h.
 * No hardware here, so tests/facetrack runs this file on the PC as it is. */
#include "facetrack.h"
#include "face_cascade.h"

#define STRIDE (FT_W + 1)
#define MAX_LEVELS 16
#define MAX_CAND 192
#define MAX_GROUP 24

/* 1.1 ** level, in 1/256: the pyramid's scales. */
static const uint16_t level_scale[MAX_LEVELS] = {
    256, 282, 310, 341, 375, 412, 454, 499,
    549, 604, 664, 730, 803, 884, 972, 1069,
};

void ft_from_yuyv(uint8_t *dst, const uint32_t *yuyv, int luma_odd,
                  int mirror) {
  for (int y = 0; y < FT_H; y++) {
    const uint32_t *r0 = yuyv + (uint32_t)(2 * y) * 160u; /* 320 px = 160 words */
    const uint32_t *r1 = r0 + 160;
    uint8_t *o = dst + y * FT_W;
    for (int x = 0; x < FT_W; x++) {
      uint32_t a = r0[x], b = r1[x], s;
      if (luma_odd)
        s = ((a >> 8) & 0xFFu) + (a >> 24) + ((b >> 8) & 0xFFu) + (b >> 24);
      else
        s = (a & 0xFFu) + ((a >> 16) & 0xFFu) + (b & 0xFFu) +
            ((b >> 16) & 0xFFu);
      o[mirror ? FT_W - 1 - x : x] = (uint8_t)((s + 2u) >> 2);
    }
  }
}

void ft_reset(FtState *s) {
  s->last.found = 0;
  s->misses = 1000;
  s->windows = 0;
}

/* s->img scaled down by `scale`/256 into s->lvl (nearest pixel), and its
 * integral image into s->ii. */
static void make_level(FtState *s, int w, int h, int scale) {
  for (int y = 0; y < h; y++) {
    int sy = (y * scale + scale / 2) >> 8;
    const uint8_t *src = s->img + (sy < FT_H ? sy : FT_H - 1) * FT_W;
    uint8_t *o = s->lvl + y * w;
    for (int x = 0; x < w; x++) {
      int sx = (x * scale + scale / 2) >> 8;
      o[x] = src[sx < FT_W ? sx : FT_W - 1];
    }
  }
  for (int x = 0; x <= w; x++)
    s->ii[x] = 0;
  for (int y = 0; y < h; y++) {
    uint32_t row = 0;
    uint32_t *line = s->ii + (y + 1) * STRIDE, *above = line - STRIDE;
    const uint8_t *src = s->lvl + y * w;
    line[0] = 0;
    for (int x = 0; x < w; x++) {
      row += src[x];
      line[x + 1] = above[x + 1] + row;
    }
  }
}

/* The cascade on the window at (wx, wy) of the current level: how many
 * stages pass, FC_STAGES for a face. The LBP code of a feature compares the eight cells round the
 * middle one of its 3 x 3 grid with it, clockwise from the top left, as
 * OpenCV's LBP evaluator does. */
static int window(const uint32_t *ii, int wx, int wy) {
  for (int st = 0; st < FC_STAGES; st++) {
    const FcStage *sg = &fc_stages[st];
    int32_t sum = 0;
    for (int k = 0; k < sg->count; k++) {
      const FcWeak *wk = &fc_weaks[sg->first + k];
      const FcFeat *f = &fc_feats[wk->feat];
      const uint32_t *p0 = ii + (wy + f->y) * STRIDE + wx + f->x;
      const int dy = f->h * STRIDE, dx = f->w;
      uint32_t p[16];
      for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
          p[r * 4 + c] = p0[r * dy + c * dx];
#define CELL(r, c)                                                             \
  (p[(r) * 4 + (c)] - p[(r) * 4 + (c) + 1] - p[((r) + 1) * 4 + (c)] +          \
   p[((r) + 1) * 4 + (c) + 1])
      uint32_t m = CELL(1, 1);
      unsigned code = (CELL(0, 0) >= m ? 128u : 0u) |
                      (CELL(0, 1) >= m ? 64u : 0u) |
                      (CELL(0, 2) >= m ? 32u : 0u) |
                      (CELL(1, 2) >= m ? 16u : 0u) |
                      (CELL(2, 2) >= m ? 8u : 0u) |
                      (CELL(2, 1) >= m ? 4u : 0u) |
                      (CELL(2, 0) >= m ? 2u : 0u) |
                      (CELL(1, 0) >= m ? 1u : 0u);
#undef CELL
      sum += wk->leaf[(wk->subset[code >> 5] >> (code & 31u)) & 1u ? 0 : 1];
    }
    if (sum < sg->threshold)
      return st;
  }
  return FC_STAGES;
}

int ft_window_stages(FtState *s, int x, int y) {
  make_level(s, FT_W, FT_H, 256);
  return window(s->ii, x, y);
}

typedef struct {
  int x, y, size;
} Cand;

static int iabs(int v) { return v < 0 ? -v : v; }

/* OpenCV's test for two detections of one face: corners within a fifth of
 * the mean size of each other. */
static int similar(const Cand *a, const Cand *b) {
  int delta = (a->size + b->size) / 10;
  return iabs(a->x - b->x) <= delta && iabs(a->y - b->y) <= delta &&
         iabs(a->x + a->size - b->x - b->size) <= delta &&
         iabs(a->y + a->size - b->y - b->size) <= delta;
}

/* Searches levels lo..hi over the base-picture rectangle (rx, ry, rw, rh). */
static int search(FtState *s, int lo, int hi, int rx, int ry, int rw, int rh,
                  int min_votes, FtFace *out) {
  static Cand cand[MAX_CAND];
  static Cand mean[MAX_GROUP];
  static int votes[MAX_GROUP], sx[MAX_GROUP], sy[MAX_GROUP], ss[MAX_GROUP];
  int nc = 0, ng = 0, best = -1;

  for (int l = lo; l <= hi && l < MAX_LEVELS; l++) {
    int sc = level_scale[l];
    int w = (FT_W * 256) / sc, h = (FT_H * 256) / sc;
    int step = 1;
    int x0, y0, x1, y1;
    if (w < FC_WIN_W || h < FC_WIN_H)
      break;
    x0 = (rx * 256) / sc;
    y0 = (ry * 256) / sc;
    x1 = ((rx + rw) * 256) / sc - FC_WIN_W;
    y1 = ((ry + rh) * 256) / sc - FC_WIN_H;
    if (x0 < 0)
      x0 = 0;
    if (y0 < 0)
      y0 = 0;
    if (x1 > w - FC_WIN_W)
      x1 = w - FC_WIN_W;
    if (y1 > h - FC_WIN_H)
      y1 = h - FC_WIN_H;
    if (x1 < x0 || y1 < y0)
      continue;
    make_level(s, w, h, sc);
    for (int y = y0; y <= y1; y += step)
      for (int x = x0; x <= x1; x += step) {
        if ((++s->windows & 511u) == 0u && s->tick)
          s->tick();
        if (window(s->ii, x, y) == FC_STAGES && nc < MAX_CAND) {
          cand[nc].x = (x * sc) >> 8;
          cand[nc].y = (y * sc) >> 8;
          cand[nc].size = (FC_WIN_W * sc) >> 8;
          nc++;
        }
      }
  }

  for (int i = 0; i < nc; i++) {
    int g = 0;
    while (g < ng && !similar(&cand[i], &mean[g]))
      g++;
    if (g == ng) {
      if (ng == MAX_GROUP)
        continue;
      votes[g] = sx[g] = sy[g] = ss[g] = 0;
      ng++;
    }
    votes[g]++;
    sx[g] += cand[i].x;
    sy[g] += cand[i].y;
    ss[g] += cand[i].size;
    mean[g].x = sx[g] / votes[g];
    mean[g].y = sy[g] / votes[g];
    mean[g].size = ss[g] / votes[g];
  }
  for (int g = 0; g < ng; g++) {
    if (votes[g] < min_votes)
      continue;
    if (best < 0 || votes[g] > votes[best] ||
        (votes[g] == votes[best] && mean[g].size > mean[best].size))
      best = g;
  }
  out->found = best >= 0;
  if (best >= 0) {
    out->x = mean[best].x;
    out->y = mean[best].y;
    out->size = mean[best].size;
    out->votes = votes[best];
    /* The centre to a sixteenth of a pixel: a pixel here is a quarter of a
     * barrier position, so the mean of the detections is worth keeping. */
    out->cx16 = (sx[best] * 16 + ss[best] * 8) / votes[best];
  }
  return out->found;
}

static int level_for(int size) {
  int l = 0;
  while (l + 1 < MAX_LEVELS && ((FC_WIN_W * level_scale[l + 1]) >> 8) <= size)
    l++;
  return l;
}

int ft_detect(FtState *s, FtFace *out) {
  s->windows = 0;
  out->found = 0;
  /* Near the last face, at sizes close to its own. */
  if (s->last.found && s->misses < 4) {
    const FtFace *f = &s->last;
    int m = f->size / 2, l = level_for(f->size);
    if (search(s, l > 0 ? l - 1 : 0, l + 1, f->x - m, f->y - m,
               f->size + 2 * m, f->size + 2 * m, 2, out)) {
      s->last = *out;
      s->misses = 0;
      return 1;
    }
  }
  if (search(s, 0, MAX_LEVELS - 1, 0, 0, FT_W, FT_H, 3, out)) {
    s->last = *out;
    s->misses = 0;
    return 1;
  }
  s->misses++;
  if (s->misses >= 4)
    s->last.found = 0;
  return 0;
}

int ft_position_256(int cx16, int centre_256, int gain_256, int reverse) {
  /* The offset from the middle over the width, -0.5 at the left edge and
   * +0.5 at the right as in QTM, times the gain, in one division. */
  int d = cx16 - FT_W * 8, p;
  if (reverse)
    d = -d;
  p = centre_256 + (d * gain_256) / (FT_W * 16);
  p %= 12 * 256;
  if (p < 0)
    p += 12 * 256;
  return p;
}
