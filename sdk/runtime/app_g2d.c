/* 2D for C apps (aurora_2d.h): everything drawn is a quad, kept for the
 * frame; at its end (app_g2d_prepare(), from g2d_end() or g3d_end()) the
 * quads are sorted by layer and written as vertices into one buffer, in
 * runs that share a texture and a blend, which app_g3d.c's build() draws
 * with a vertex buffer each. The frames themselves (screens, targets, the
 * bottom screen's copy) are app_g3d.c's.
 *
 * A quad holds its four corners in the frame's pixels (the camera already
 * applied), its texture coordinates and the colours of its top and bottom
 * edges. Quads wholly off the frame are dropped when drawn. */
#include "app_g3d.h"
#include "assets.h"

#include <malloc.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most quads one batch draws: its indices are 16-bit, and every batch
 * uses the same pattern at the arena's start. */
#define MAXQ      4096u
#define IDX_BYTES (MAXQ * 6u * 2u)

typedef struct {
  const G3dTexture *tex;
  float x[4], y[4];        /* top left, top right, bottom right, bottom left */
  float s0, t0, s1, t1;
  u32 top, bottom;         /* 0xAARRGGBB of the top and bottom edges */
  s16 layer;
  u8 blend;
} Quad;

static Quad *g_q;
static u32 g_nq, g_qcap;
static s16 g_layer, g_first_layer;
static bool g_mixed;       /* some quad's layer differs from the first's */
static u8 g_blend = G3D_ALPHA;

static bool g_cam_on;
static G2dCamera g_cam;
static float g_c = 1.0f, g_s, g_z = 1.0f; /* cos, sin of the angle; zoom */

static u8 *g_mem;          /* the arena: indices, then vertices */
static u32 g_mem_cap;
static u32 *g_ord;
static u32 g_ord_cap;
static G2dBatch *g_bat;
static u32 g_bat_cap;
static int g_stat_quads, g_stat_batches;

static G3dTexture *g_white;
static G3dTexture *g_font[5];
static bool g_font_tried[5];

void app_g2d_reset(void) {
  g_nq = 0;
  g_layer = g_first_layer = 0;
  g_mixed = false;
  g_blend = G3D_ALPHA;
  g_cam_on = false;
}

/* ---- State --------------------------------------------------------- */

void g2d_layer(int layer) {
  g_layer = (s16)(layer < -32768 ? -32768 : layer > 32767 ? 32767 : layer);
}

void g2d_blend(G3dBlend mode) { g_blend = mode == G3D_ADD ? G3D_ADD : G3D_ALPHA; }

void g2d_camera(const G2dCamera *cam) {
  if (!cam) {
    g_cam_on = false;
    return;
  }
  g_cam = *cam;
  g_z = cam->zoom > 0.0f ? cam->zoom : 1.0f;
  g_c = cam->angle != 0.0f ? cosf(cam->angle) : 1.0f;
  g_s = cam->angle != 0.0f ? sinf(cam->angle) : 0.0f;
  g_cam_on = true;
}

/* y runs down the screen, so this turns clockwise for a positive angle. */
void g2d_to_screen(float x, float y, float *sx, float *sy) {
  float rx = x, ry = y;
  if (g_cam_on) {
    float dx = (x - g_cam.x) * g_z, dy = (y - g_cam.y) * g_z;
    rx = g_cam.screen_x + dx * g_c - dy * g_s;
    ry = g_cam.screen_y + dx * g_s + dy * g_c;
  }
  if (sx)
    *sx = rx;
  if (sy)
    *sy = ry;
}

void g2d_to_world(float sx, float sy, float *x, float *y) {
  float rx = sx, ry = sy;
  if (g_cam_on) {
    float dx = sx - g_cam.screen_x, dy = sy - g_cam.screen_y;
    rx = g_cam.x + (dx * g_c + dy * g_s) / g_z;
    ry = g_cam.y + (-dx * g_s + dy * g_c) / g_z;
  }
  if (x)
    *x = rx;
  if (y)
    *y = ry;
}

/* ---- Quads --------------------------------------------------------- */

static u32 argb(uint32_t color, int alpha) {
  u32 a = (u32)(alpha < 0 ? 0 : alpha > 255 ? 255 : alpha);
  return (a << 24) | (color & 0xFFFFFFu);
}

/* One quad: corners in world (through the camera when `cam`) or in the
 * frame's pixels, texture corners for the top left and bottom right. */
static void push(const G3dTexture *t, const float px[4], const float py[4],
                 float s0, float t0, float s1, float t1, u32 top, u32 bottom,
                 bool cam) {
  const G3dTexture *target;
  float fw, fh, x[4], y[4], x0, x1, y0, y1;
  Quad *q;

  if (!t)
    return;
  if (!app_g3d_frame(&fw, &fh, &target)) {
    g3d_fail("2D drawing needs a frame: g2d_begin() or g3d_begin()");
    return;
  }
  if (t == target) {
    g3d_fail("a target cannot be drawn with while drawing into it");
    return;
  }
  if (!((top | bottom) >> 24))
    return; /* wholly clear */
  for (int i = 0; i < 4; i++) {
    if (cam)
      g2d_to_screen(px[i], py[i], &x[i], &y[i]);
    else
      x[i] = px[i], y[i] = py[i];
  }
  x0 = x1 = x[0];
  y0 = y1 = y[0];
  for (int i = 1; i < 4; i++) {
    x0 = x[i] < x0 ? x[i] : x0;
    x1 = x[i] > x1 ? x[i] : x1;
    y0 = y[i] < y0 ? y[i] : y0;
    y1 = y[i] > y1 ? y[i] : y1;
  }
  if (x1 <= 0.0f || y1 <= 0.0f || x0 >= fw || y0 >= fh)
    return; /* off the frame */
  if (g_nq == g_qcap) {
    u32 cap = g_qcap ? g_qcap * 2u : 256u;
    Quad *n = realloc(g_q, cap * sizeof(Quad));
    if (!n) {
      g3d_fail("out of memory: too much 2D in one frame");
      return;
    }
    g_q = n;
    g_qcap = cap;
  }
  q = &g_q[g_nq];
  q->tex = t;
  memcpy(q->x, x, sizeof(x));
  memcpy(q->y, y, sizeof(y));
  q->s0 = s0, q->t0 = t0, q->s1 = s1, q->t1 = t1;
  q->top = top;
  q->bottom = bottom;
  q->layer = g_layer;
  q->blend = g_blend;
  if (!g_nq)
    g_first_layer = g_layer;
  else if (g_layer != g_first_layer)
    g_mixed = true;
  g_nq++;
}

/* An axis-aligned rectangle of texels src* drawn at x, y, w, h. */
static void rect_quad(const G3dTexture *t, float sx, float sy, float sw,
                      float sh, float x, float y, float w, float h, u32 top,
                      u32 bottom, bool cam) {
  const float px[4] = {x, x + w, x + w, x}, py[4] = {y, y, y + h, y + h};
  float s0, t0, s1, t1;
  if (!t)
    return;
  g3d_texel_uv(t, sx, sy, &s0, &t0);
  g3d_texel_uv(t, sx + sw, sy + sh, &s1, &t1);
  push(t, px, py, s0, t0, s1, t1, top, bottom, cam);
}

void app_g2d_screen_quad(const G3dTexture *t, float sx, float sy, float sw,
                         float sh, float x, float y, float w, float h,
                         int alpha) {
  u32 c = argb(0xFFFFFFu, alpha);
  if (t && t->img_w && t->img_h)
    rect_quad(t, sx, sy, sw, sh, x, y, w, h, c, c, false);
}

/* ---- Images and sprites -------------------------------------------- */

static G2dRect whole(const G3dTexture *t, G2dRect r) {
  if (r.w <= 0 || r.h <= 0) {
    r.x = r.y = 0;
    r.w = t->img_w;
    r.h = t->img_h;
  }
  return r;
}

void g2d_image(const G3dTexture *t, float x, float y) {
  if (t)
    g2d_image_scaled(t, whole(t, (G2dRect){0, 0, 0, 0}), x, y, t->img_w,
                     t->img_h);
}

void g2d_image_part(const G3dTexture *t, G2dRect src, float x, float y) {
  if (t) {
    src = whole(t, src);
    g2d_image_scaled(t, src, x, y, (float)src.w, (float)src.h);
  }
}

void g2d_image_scaled(const G3dTexture *t, G2dRect src, float x, float y,
                      float w, float h) {
  const u32 white = 0xFFFFFFFFu;
  if (!t)
    return;
  src = whole(t, src);
  rect_quad(t, (float)src.x, (float)src.y, (float)src.w, (float)src.h, x, y,
            w, h, white, white, true);
}

G2dSprite g2d_sprite(const G3dTexture *t) {
  G2dSprite s;
  memset(&s, 0, sizeof(s));
  s.texture = t;
  s.scale_x = s.scale_y = 1.0f;
  s.color = 0xFFFFFFu;
  s.alpha = 255;
  return s;
}

void g2d_draw(const G2dSprite *sp) {
  const G3dTexture *t;
  G2dRect r;
  float lx[4], ly[4], px[4], py[4], s0, t0, s1, t1, w, h;
  u32 col;

  if (!sp || !(t = sp->texture))
    return;
  r = whole(t, sp->src);
  w = (float)r.w;
  h = (float)r.h;
  lx[0] = lx[3] = -sp->origin_x * sp->scale_x;
  lx[1] = lx[2] = (w - sp->origin_x) * sp->scale_x;
  ly[0] = ly[1] = -sp->origin_y * sp->scale_y;
  ly[2] = ly[3] = (h - sp->origin_y) * sp->scale_y;
  if (sp->angle != 0.0f) {
    float c = cosf(sp->angle), s = sinf(sp->angle);
    for (int i = 0; i < 4; i++) {
      px[i] = sp->x + lx[i] * c - ly[i] * s;
      py[i] = sp->y + lx[i] * s + ly[i] * c;
    }
  } else {
    for (int i = 0; i < 4; i++) {
      px[i] = sp->x + lx[i];
      py[i] = sp->y + ly[i];
    }
  }
  g3d_texel_uv(t, (float)r.x, (float)r.y, &s0, &t0);
  g3d_texel_uv(t, (float)(r.x + r.w), (float)(r.y + r.h), &s1, &t1);
  if (sp->flip & G2D_FLIP_X) {
    float k = s0;
    s0 = s1;
    s1 = k;
  }
  if (sp->flip & G2D_FLIP_Y) {
    float k = t0;
    t0 = t1;
    t1 = k;
  }
  col = argb(sp->color, sp->alpha);
  push(t, px, py, s0, t0, s1, t1, col, col, true);
}

/* ---- Shapes ---------------------------------------------------------- */

/* An 8 x 8 white texture: shapes are its middle, multiplied by a colour. */
static const G3dTexture *white(void) {
  if (!g_white) {
    u32 px[64];
    for (int i = 0; i < 64; i++)
      px[i] = 0xFFFFFFFFu;
    g_white = app_g3d_texture_padded(px, 8, 8);
  }
  return g_white;
}

static void shape(const float px[4], const float py[4], u32 top, u32 bottom) {
  const G3dTexture *t = white();
  if (t)
    push(t, px, py, 0.5f, 0.5f, 0.5f, 0.5f, top, bottom, true);
}

void g2d_rect_gradient(float x, float y, float w, float h, uint32_t top,
                       uint32_t bottom, int alpha) {
  const float px[4] = {x, x + w, x + w, x}, py[4] = {y, y, y + h, y + h};
  if (w > 0.0f && h > 0.0f)
    shape(px, py, argb(top, alpha), argb(bottom, alpha));
}

void g2d_rect(float x, float y, float w, float h, uint32_t color, int alpha) {
  g2d_rect_gradient(x, y, w, h, color, color, alpha);
}

void g2d_rect_outline(float x, float y, float w, float h, float width,
                      uint32_t color, int alpha) {
  if (width <= 0.0f || w <= 0.0f || h <= 0.0f)
    return;
  if (width * 2.0f >= w || width * 2.0f >= h) {
    g2d_rect(x, y, w, h, color, alpha);
    return;
  }
  g2d_rect(x, y, w, width, color, alpha);
  g2d_rect(x, y + h - width, w, width, color, alpha);
  g2d_rect(x, y + width, width, h - 2.0f * width, color, alpha);
  g2d_rect(x + w - width, y + width, width, h - 2.0f * width, color, alpha);
}

void g2d_line(float x0, float y0, float x1, float y1, float width,
              uint32_t color, int alpha) {
  float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy), nx, ny;
  u32 c = argb(color, alpha);
  if (len < 1e-6f || width <= 0.0f)
    return;
  nx = -dy / len * width * 0.5f;
  ny = dx / len * width * 0.5f;
  {
    const float px[4] = {x0 + nx, x1 + nx, x1 - nx, x0 - nx};
    const float py[4] = {y0 + ny, y1 + ny, y1 - ny, y0 - ny};
    shape(px, py, c, c);
  }
}

/* ---- Text ------------------------------------------------------------ */

/* FONT_MONO's glyphs in a 128 x 64 texture, 16 across from ' '. */
static G3dTexture *mono_texture(void) {
  u32 *px = malloc(128u * 64u * 4u);
  G3dTexture *t;
  if (!px)
    return NULL;
  for (u32 i = 0; i < 128u * 64u; i++)
    px[i] = 0x00FFFFFFu;
  for (unsigned c = 0x20; c <= 0x7E; c++) {
    const u8 *g = app_mono_glyph(c);
    int gx = (int)((c - 0x20u) % 16u) * 8, gy = (int)((c - 0x20u) / 16u) * 8;
    for (int r = 0; g && r < 8; r++)
      for (int k = 0; k < 8; k++)
        if (g[r] & (0x80u >> k))
          px[(u32)(gy + r) * 128u + (u32)(gx + k)] = 0xFFFFFFFFu;
  }
  t = app_g3d_texture_padded(px, 128, 64);
  free(px);
  return t;
}

/* A Figtree font's atlas (coverage, a byte a texel) as white texels with
 * that alpha, smoothed, so magnified text stays even. */
static G3dTexture *atlas_texture(const Font *f) {
  int w = f->head->atlas_w, h = f->head->atlas_h;
  u32 *px;
  G3dTexture *t;
  if (w <= 0 || h <= 0 || w > 1024 || h > 1024)
    return NULL;
  px = malloc((size_t)w * (size_t)h * 4u);
  if (!px)
    return NULL;
  for (int i = 0; i < w * h; i++)
    px[i] = ((u32)f->atlas[i] << 24) | 0xFFFFFFu;
  t = app_g3d_texture_padded(px, w, h);
  free(px);
  if (t)
    t->smooth = true;
  return t;
}

/* The font's texture, made the first time; NULL when it cannot be. */
static const G3dTexture *font_texture(GfxFont font, const Font *f) {
  int i = f ? (int)font : (int)FONT_MONO;
  if (i < 0 || i > 4)
    return NULL;
  if (!g_font_tried[i]) {
    g_font_tried[i] = true;
    g_font[i] = f ? atlas_texture(f) : mono_texture();
  }
  return g_font[i];
}

static unsigned utf8_next(const char **s) {
  const unsigned char *p = (const unsigned char *)*s;
  unsigned c = p[0];
  if (c >= 0xC0u && c < 0xE0u && (p[1] & 0xC0u) == 0x80u) {
    *s += 2;
    return ((c & 0x1Fu) << 6) | (p[1] & 0x3Fu);
  }
  if (c >= 0xE0u && c < 0xF0u && (p[1] & 0xC0u) == 0x80u &&
      (p[2] & 0xC0u) == 0x80u) {
    *s += 3;
    return ((c & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
  }
  *s += 1;
  return c;
}

static float mono_text(const G3dTexture *t, float x, float y, float scale,
                       u32 col, const char *s) {
  float cx = x, widest = 0.0f, cell = 8.0f * scale;
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '\n') {
      widest = cx - x > widest ? cx - x : widest;
      cx = x;
      y += cell;
    } else if (c == '\t') {
      cx = x + (floorf((cx - x) / (4.0f * cell)) + 1.0f) * 4.0f * cell;
    } else if ((c & 0xC0u) != 0x80u) { /* continuation bytes take no cell */
      if (c > 0x20u && c <= 0x7Eu && t)
        rect_quad(t, (float)((c - 0x20u) % 16u * 8u),
                  (float)((c - 0x20u) / 16u * 8u), 8.0f, 8.0f, cx, y, cell,
                  cell, col, col, true);
      cx += cell;
    }
  }
  return cx - x > widest ? cx - x : widest;
}

float g2d_text(GfxFont font, float x, float y, float scale, uint32_t color,
               int alpha, const char *text) {
  const Font *f = font == FONT_MONO ? NULL : app_font(font);
  const G3dTexture *t;
  u32 col = argb(color, alpha);
  float cx = x, base, widest = 0.0f;

  if (!text)
    return 0.0f;
  if (scale <= 0.0f)
    scale = 1.0f;
  t = font_texture(font, f);
  if (f && !t) { /* no texture for the font: the 8 x 8 one instead */
    f = NULL;
    t = font_texture(FONT_MONO, NULL);
  }
  if (!f)
    return mono_text(t, x, y, scale, col, text);
  base = y + (float)f->head->ascent * scale;
  while (*text) {
    unsigned cp;
    const AssetGlyph *g;
    if (*text == '\n') {
      text++;
      widest = cx - x > widest ? cx - x : widest;
      cx = x;
      base += (float)f->head->line_height * scale;
      continue;
    }
    cp = utf8_next(&text) - f->head->first; /* wraps high below the first */
    if (cp >= f->head->count)
      continue;
    g = &f->glyphs[cp];
    if (g->w && g->h)
      rect_quad(t, g->ax, g->ay, g->w, g->h, cx + (float)g->left * scale,
                base - (float)g->top * scale, (float)g->w * scale,
                (float)g->h * scale, col, col, true);
    cx += (float)g->adv * scale;
  }
  return cx - x > widest ? cx - x : widest;
}

float g2d_print(GfxFont font, float x, float y, uint32_t color,
                const char *fmt, ...) {
  static char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  return g2d_text(font, x, y, 1.0f, color, 255, buf);
}

/* ---- Sprite sheets and animation ------------------------------------- */

G2dSheet g2d_sheet(const G3dTexture *t, int frame_w, int frame_h) {
  G2dSheet s;
  memset(&s, 0, sizeof(s));
  s.texture = t;
  s.frame_w = frame_w > 0 ? frame_w : 1;
  s.frame_h = frame_h > 0 ? frame_h : 1;
  if (t) {
    int rows = t->img_h / s.frame_h;
    s.columns = t->img_w / s.frame_w;
    s.count = s.columns * rows;
  }
  return s;
}

G2dRect g2d_sheet_frame(const G2dSheet *s, int frame) {
  G2dRect r = {0, 0, 0, 0};
  if (!s || s->columns <= 0 || s->count <= 0)
    return r;
  frame %= s->count;
  if (frame < 0)
    frame += s->count;
  r.x = s->margin + (frame % s->columns) * (s->frame_w + s->spacing);
  r.y = s->margin + (frame / s->columns) * (s->frame_h + s->spacing);
  r.w = s->frame_w;
  r.h = s->frame_h;
  return r;
}

int g2d_anim_frame(const G2dAnim *a, float seconds) {
  float n;
  if (!a)
    return 0;
  if (a->count <= 1 || a->fps <= 0.0f || seconds <= 0.0f)
    return a->first;
  n = floorf(seconds * a->fps);
  if (a->loop)
    n = fmodf(n, (float)a->count);
  else if (n > (float)(a->count - 1))
    n = (float)(a->count - 1);
  return a->first + (int)n;
}

bool g2d_anim_done(const G2dAnim *a, float seconds) {
  return a && !a->loop && a->fps > 0.0f &&
         seconds * a->fps >= (float)(a->count > 0 ? a->count : 0);
}

/* ---- Tilemaps -------------------------------------------------------- */

struct G2dTilemap {
  G2dSheet sheet;
  int w, h;
  u16 *tile;
};

G2dTilemap *g2d_tilemap_new(const G2dSheet *tiles, int w, int h) {
  G2dTilemap *m;
  if (!tiles || w <= 0 || h <= 0 || w > 32768 || h > 32768 ||
      (long long)w * h > 4194304LL) {
    g3d_fail("a tilemap is 1 to 32768 tiles a side, 4M tiles at most");
    return NULL;
  }
  m = calloc(1, sizeof(*m));
  if (m)
    m->tile = calloc((size_t)w * (size_t)h, sizeof(u16));
  if (!m || !m->tile) {
    free(m);
    g3d_fail("out of memory");
    return NULL;
  }
  m->sheet = *tiles;
  m->w = w;
  m->h = h;
  return m;
}

void g2d_tilemap_free(G2dTilemap *m) {
  if (m) {
    free(m->tile);
    free(m);
  }
}

void g2d_tilemap_set(G2dTilemap *m, int x, int y, int tile) {
  if (m && x >= 0 && y >= 0 && x < m->w && y < m->h)
    m->tile[y * m->w + x] = (u16)tile;
}

int g2d_tilemap_get(const G2dTilemap *m, int x, int y) {
  return m && x >= 0 && y >= 0 && x < m->w && y < m->h ? m->tile[y * m->w + x]
                                                       : 0;
}

void g2d_tilemap_fill(G2dTilemap *m, const uint16_t *tiles) {
  if (m && tiles)
    memcpy(m->tile, tiles, (size_t)m->w * (size_t)m->h * sizeof(u16));
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void g2d_tilemap_draw(const G2dTilemap *m, float ox, float oy) {
  const G3dTexture *t;
  float fw, fh, tw, th, wx0 = 0, wy0 = 0, wx1 = 0, wy1 = 0;
  int tx0, ty0, tx1, ty1;

  if (!m || !(t = m->sheet.texture) || m->sheet.count <= 0)
    return;
  if (!app_g3d_frame(&fw, &fh, NULL)) {
    g3d_fail("2D drawing needs a frame: g2d_begin() or g3d_begin()");
    return;
  }
  tw = (float)m->sheet.frame_w;
  th = (float)m->sheet.frame_h;
  /* The world the frame shows: its corners through the camera. */
  {
    const float sx[4] = {0.0f, fw, fw, 0.0f}, sy[4] = {0.0f, 0.0f, fh, fh};
    for (int i = 0; i < 4; i++) {
      float wx, wy;
      g2d_to_world(sx[i], sy[i], &wx, &wy);
      if (!i || wx < wx0)
        wx0 = wx;
      if (!i || wx > wx1)
        wx1 = wx;
      if (!i || wy < wy0)
        wy0 = wy;
      if (!i || wy > wy1)
        wy1 = wy;
    }
  }
  if (wx1 < ox || wy1 < oy || wx0 >= ox + tw * (float)m->w ||
      wy0 >= oy + th * (float)m->h)
    return;
  tx0 = clampi((int)floorf((wx0 - ox) / tw), 0, m->w - 1);
  tx1 = clampi((int)floorf((wx1 - ox) / tw), 0, m->w - 1);
  ty0 = clampi((int)floorf((wy0 - oy) / th), 0, m->h - 1);
  ty1 = clampi((int)floorf((wy1 - oy) / th), 0, m->h - 1);
  for (int ty = ty0; ty <= ty1; ty++)
    for (int tx = tx0; tx <= tx1; tx++) {
      u16 v = m->tile[ty * m->w + tx];
      G2dRect r;
      float x = ox + (float)tx * tw, y = oy + (float)ty * th, s0, t0, s1, t1;
      if (!(v & 0x3FFFu))
        continue;
      r = g2d_sheet_frame(&m->sheet, (int)(v & 0x3FFFu) - 1);
      g3d_texel_uv(t, (float)r.x, (float)r.y, &s0, &t0);
      g3d_texel_uv(t, (float)(r.x + r.w), (float)(r.y + r.h), &s1, &t1);
      if (v & G2D_TILE_FLIP_X) {
        float k = s0;
        s0 = s1;
        s1 = k;
      }
      if (v & G2D_TILE_FLIP_Y) {
        float k = t0;
        t0 = t1;
        t1 = k;
      }
      {
        const float px[4] = {x, x + tw, x + tw, x};
        const float py[4] = {y, y, y + th, y + th};
        push(t, px, py, s0, t0, s1, t1, 0xFFFFFFFFu, 0xFFFFFFFFu, true);
      }
    }
}

/* ---- The frame's end -------------------------------------------------- */

static int by_layer(const void *a, const void *b) {
  u32 i = *(const u32 *)a, j = *(const u32 *)b;
  int d = (int)g_q[i].layer - (int)g_q[j].layer;
  return d ? d : (i < j ? -1 : i > j);
}

static void colour(float o[4], u32 c) {
  o[0] = (float)((c >> 16) & 0xFFu) * (1.0f / 255.0f);
  o[1] = (float)((c >> 8) & 0xFFu) * (1.0f / 255.0f);
  o[2] = (float)(c & 0xFFu) * (1.0f / 255.0f);
  o[3] = (float)(c >> 24) * (1.0f / 255.0f);
}

/* Room for the indices and `nq` quads' vertices; the indices are written
 * whenever the arena is new. */
static bool arena(u32 nq) {
  u32 need = IDX_BYTES + nq * 4u * (u32)sizeof(G2dGpuVtx);
  u16 *idx;
  if (need <= g_mem_cap)
    return true;
  free(g_mem);
  g_mem_cap = need + need / 2u;
  g_mem = memalign(16, g_mem_cap);
  if (!g_mem) {
    g_mem_cap = 0;
    return false;
  }
  idx = (u16 *)g_mem;
  for (u32 q = 0; q < MAXQ; q++) {
    u16 v = (u16)(q * 4u);
    idx[q * 6u + 0] = v;
    idx[q * 6u + 1] = (u16)(v + 1u);
    idx[q * 6u + 2] = (u16)(v + 2u);
    idx[q * 6u + 3] = v;
    idx[q * 6u + 4] = (u16)(v + 2u);
    idx[q * 6u + 5] = (u16)(v + 3u);
  }
  return true;
}

u32 app_g2d_prepare(const G2dBatch **out, u32 *base) {
  G2dGpuVtx *v;
  u32 nb = 0;

  *out = NULL;
  *base = 0;
  g_stat_quads = (int)g_nq;
  g_stat_batches = 0;
  if (!g_nq)
    return 0;
  if (g_ord_cap < g_nq) {
    u32 *o = realloc(g_ord, g_nq * sizeof(u32));
    if (!o) {
      g3d_fail("out of memory for the frame's 2D");
      return 0;
    }
    g_ord = o;
    g_ord_cap = g_nq;
  }
  for (u32 i = 0; i < g_nq; i++)
    g_ord[i] = i;
  if (g_mixed)
    qsort(g_ord, g_nq, sizeof(u32), by_layer); /* ties in drawing order */
  if (!arena(g_nq)) {
    g3d_fail("out of memory for the frame's 2D");
    return 0;
  }
  v = (G2dGpuVtx *)(g_mem + IDX_BYTES);
  for (u32 k = 0; k < g_nq; k++) {
    const Quad *q = &g_q[g_ord[k]];
    const float s[4] = {q->s0, q->s1, q->s1, q->s0};
    const float t[4] = {q->t0, q->t0, q->t1, q->t1};
    float top[4], bot[4];
    G2dBatch *b = nb ? &g_bat[nb - 1] : NULL;
    if (!b || b->tex != q->tex || b->blend != q->blend || b->quads == MAXQ) {
      if (nb == g_bat_cap) {
        u32 cap = g_bat_cap ? g_bat_cap * 2u : 32u;
        G2dBatch *n = realloc(g_bat, cap * sizeof(G2dBatch));
        if (!n) {
          g3d_fail("out of memory for the frame's 2D");
          break;
        }
        g_bat = n;
        g_bat_cap = cap;
      }
      b = &g_bat[nb++];
      b->tex = q->tex;
      b->blend = q->blend;
      b->quads = 0;
      b->vtx_offset = IDX_BYTES + k * 4u * (u32)sizeof(G2dGpuVtx);
    }
    b->quads++;
    colour(top, q->top);
    colour(bot, q->bottom);
    for (int i = 0; i < 4; i++, v++) {
      v->pos[0] = q->x[i];
      v->pos[1] = q->y[i];
      v->pos[2] = 0.0f;
      v->pos[3] = 1.0f;
      v->uv[0] = s[i];
      v->uv[1] = t[i];
      memcpy(v->col, i < 2 ? top : bot, sizeof(top));
    }
  }
  g_stat_batches = (int)nb;
  *out = g_bat;
  *base = (u32)g_mem;
  return nb;
}

void g2d_stats(int *quads, int *batches) {
  if (quads)
    *quads = g_stat_quads;
  if (batches)
    *batches = g_stat_batches;
}
