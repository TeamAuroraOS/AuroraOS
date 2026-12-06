/* The SDK's 3D on a PC: the real sdk/runtime/app_g3d.c, app_g3d_gltf.c,
 * app_cgltf.c and src/os/P3d9.c, built for a 32-bit PC (GPU addresses are
 * 32-bit pointers) by run.py. gpu_p3d() here decodes the PICA200 command list those build
 * (register writes, uniforms, attribute buffers, DrawElements, immediate
 * vertices, texture unit 0, the combiners, alpha/depth tests, blending) and
 * rasterises it into the 400x240 framebuffer layout the SDK's screens use,
 * so the frames can be looked at as BMPs. The rest of the runtime and the OS
 * (the 3D slider, the screens, image decoding) are stand-ins below. It checks
 * logic, matrices and the command lists' meaning, not the hardware: see
 * README.md. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include "aurora_app.h"

typedef uint8_t u8;
typedef uint32_t u32;

/* ---- Stubs for the rest of the runtime and the OS ---------------------- */

volatile uint8_t *g_fb_top;
u32 (*g_app_g3d_present)(u32 dirty);
void (*g_app_g3d_off)(void);

static u8 fb_top[400 * 240 * 3];
static int slider = 0, capable = 1, stereo_state = 0, enable_calls = 0;
static u32 micros;

uint8_t *gfx_framebuffer(Screen s) {
  (void)s;
  return (uint32_t)(uintptr_t)g_fb_top == 0x23E80000u ? fb_top : (u8 *)g_fb_top;
}
void app_dirty(Screen s) { (void)s; }
bool app_from_home(void) { return true; }
int gpu_alive(void) { return 1; }
void gpu_wait_idle(void) {}
void os_cache_sync(void) {}
uint64_t sys_micros(void) { return micros += 1000; }
int stereo_capable(void) { return capable; }
u8 stereo_slider_raw(void) { return (u8)slider; }
int stereo_slider(u8 raw) { return raw; } /* the harness gives 0..255 */
int stereo_enable(int on, int pos) {
  (void)pos;
  stereo_state = on;
  enable_calls++;
  return 1;
}
void gpu_3d_info(u32 *a, u32 *b, u32 *c, u32 *d, u32 *e, u32 *f) {
  *a = *b = *c = *d = *e = *f = 0;
}
static const char *img_err = "";
const char *gfx_image_error(void) { return img_err; }
GfxImage *gfx_image_load(const char *path) { (void)path; img_err = "no images on the host"; return NULL; }
GfxImage *gfx_image_load_memory(const void *d, size_t n) { (void)d; (void)n; img_err = "no images on the host"; return NULL; }
void gfx_image_free(GfxImage *img) { if (img) { free(img->pixels); free(img); } }
void *fs_read_file(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  void *d;
  long n;
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  d = malloc((size_t)n + 1);
  if (fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); fclose(f); return NULL; }
  fclose(f);
  *size = (size_t)n;
  return d;
}

/* ---- The PICA200, as far as the SDK uses it ---------------------------- */

static u32 regs[0x400];
static float unif[96][4];
static int unif_idx;
static float imm[3][4]; /* immediate attributes of the vertex being sent */
static int imm_attr;
static float imm_tri[3][3][4];
static int imm_n;
static int lists_run, tris_drawn;

typedef struct { float c[4]; float uv[2]; float col[4]; } V;

static float f24(u32 v) {
  u32 sign = (v >> 23) & 1, e = (v >> 16) & 0x7F, m = v & 0xFFFF;
  union { u32 u; float f; } x;
  if (!e && !m) return 0.0f;
  x.u = (sign << 31) | ((e - 63 + 127) << 23) | (m << 7);
  return x.f;
}

static float color_buf[240 * 400][4]; /* RGBA 0..1, in screen space x,y */
static float depth_buf[240 * 400];

static void tex_fetch(float s, float t, float out[4]) {
  u32 cfg = regs[0x080];
  u32 dim = regs[0x082], w = dim >> 16, h = dim & 0xFFFF;
  u8 *base = (u8 *)(uintptr_t)(regs[0x085] << 3);
  u32 param = regs[0x083];
  int x, y;
  if (!(cfg & 1) || !w || !h) { out[0] = out[1] = out[2] = out[3] = 0; return; }
  if (((param >> 12) & 7) == 2) s -= floorf(s); else s = s < 0 ? 0 : s > 1 ? 1 : s;
  if (((param >> 8) & 7) == 2) t -= floorf(t); else t = t < 0 ? 0 : t > 1 ? 1 : t;
  x = (int)(s * w); y = (int)((1.0f - t) * h);
  if (x >= (int)w) x = w - 1;
  if (y >= (int)h) y = h - 1;
  if (y < 0) y = 0;
  {
    u32 mo = (x & 1u) | ((y & 1u) << 1) | ((x & 2u) << 1) | ((y & 2u) << 2) |
             ((x & 4u) << 2) | ((y & 4u) << 3);
    u32 ti = ((y >> 3) * (w >> 3) + (x >> 3)) * 64u + mo;
    u8 *d = base + ti * 4;
    out[0] = d[3] / 255.0f; out[1] = d[2] / 255.0f; out[2] = d[1] / 255.0f; out[3] = d[0] / 255.0f;
  }
}

static void source(int src, const float prim[4], const float tex[4], const float cst[4],
                   const float prev[4], float out[4]) {
  const float *p = src == 0 ? prim : src == 3 ? tex : src == 0xE ? cst : prev;
  memcpy(out, p, 16);
}

static void combine(const float prim[4], const float tex[4], float out[4]) {
  static const u32 stage_reg[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
  float prev[4] = {0, 0, 0, 0};
  for (int i = 0; i < 6; i++) {
    u32 r = stage_reg[i], src = regs[r], comb = regs[r + 2], k = regs[r + 3];
    float cst[4] = {(k & 0xFF) / 255.0f, ((k >> 8) & 0xFF) / 255.0f,
                    ((k >> 16) & 0xFF) / 255.0f, (k >> 24) / 255.0f};
    float a0[4], a1[4], c0[4], c1[4], res[4];
    source(src & 0xF, prim, tex, cst, prev, c0);
    source((src >> 4) & 0xF, prim, tex, cst, prev, c1);
    source((src >> 16) & 0xF, prim, tex, cst, prev, a0);
    source((src >> 20) & 0xF, prim, tex, cst, prev, a1);
    for (int c = 0; c < 3; c++)
      res[c] = (comb & 0xF) == 1 ? c0[c] * c1[c] : c0[c];
    res[3] = ((comb >> 16) & 0xF) == 1 ? a0[3] * a1[3] : a0[3];
    memcpy(prev, res, 16);
  }
  memcpy(out, prev, 16);
}

static int test(int func, float a, float b) {
  switch (func) {
    case 0: return 0; case 1: return 1; case 2: return a == b; case 3: return a != b;
    case 4: return a < b; case 5: return a <= b; case 6: return a > b; default: return a >= b;
  }
}

static float factor(int f, const float s[4], const float d[4], int c) {
  (void)d;
  switch (f) {
    case 0: return 0; case 1: return 1; case 6: return s[3]; case 7: return 1 - s[3];
    default: (void)c; return 1;
  }
}

static void fragment(int x, int y, float z, const float col[4], const float uv[2]) {
  float tex[4], out[4];
  u32 at = regs[0x104], dc = regs[0x107], bf = regs[0x101];
  int i = y * 400 + x;
  tex_fetch(uv[0], uv[1], tex);
  combine(col, tex, out);
  if ((at & 1) && !test((at >> 4) & 7, out[3] * 255.0f, (float)((at >> 8) & 0xFF)))
    return;
  if ((dc & 1) && !test((dc >> 4) & 7, z, depth_buf[i]))
    return;
  if (dc & 0x1000) depth_buf[i] = z;
  {
    int sf = (bf >> 16) & 0xF, df = (bf >> 20) & 0xF;
    for (int c = 0; c < 3; c++) {
      float v = out[c] * factor(sf, out, color_buf[i], c) + color_buf[i][c] * factor(df, out, color_buf[i], c);
      color_buf[i][c] = v > 1 ? 1 : v;
    }
  }
}

/* Screen position from clip space, undoing the top screen's quarter turn:
 * the target is 240 wide and 400 high, x along the screen's height. */
static void to_screen(const float c[4], float *sx, float *sy, float *z) {
  float iw = 1.0f / c[3];
  *sx = (1.0f - c[1] * iw) * 200.0f;
  *sy = (1.0f - c[0] * iw) * 120.0f;
  *z = -c[2] * iw;
}

static int clip_poly(V *in, int n, V *out, int plane) {
  /* plane 0: z <= 0 (far), 1: z >= -w (near) */
  int k = 0;
  for (int i = 0; i < n; i++) {
    V *a = &in[i], *b = &in[(i + 1) % n];
    float da = plane ? a->c[2] + a->c[3] : -a->c[2];
    float db = plane ? b->c[2] + b->c[3] : -b->c[2];
    if (da >= 0) out[k++] = *a;
    if ((da >= 0) != (db >= 0)) {
      float t = da / (da - db);
      V *o = &out[k++];
      for (int j = 0; j < 4; j++) o->c[j] = a->c[j] + (b->c[j] - a->c[j]) * t;
      for (int j = 0; j < 2; j++) o->uv[j] = a->uv[j] + (b->uv[j] - a->uv[j]) * t;
      for (int j = 0; j < 4; j++) o->col[j] = a->col[j] + (b->col[j] - a->col[j]) * t;
    }
  }
  return k;
}

static void raster(V *a, V *b, V *c) {
  float x[3], y[3], z[3], iw[3];
  V *v[3] = {a, b, c};
  for (int i = 0; i < 3; i++) { to_screen(v[i]->c, &x[i], &y[i], &z[i]); iw[i] = 1.0f / v[i]->c[3]; }
  float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
  if (fabsf(area) < 1e-9f) return;
  int x0 = (int)floorf(fminf(x[0], fminf(x[1], x[2]))), x1 = (int)ceilf(fmaxf(x[0], fmaxf(x[1], x[2])));
  int y0 = (int)floorf(fminf(y[0], fminf(y[1], y[2]))), y1 = (int)ceilf(fmaxf(y[0], fmaxf(y[1], y[2])));
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > 399) x1 = 399;
  if (y1 > 239) y1 = 239;
  for (int py = y0; py <= y1; py++)
    for (int px = x0; px <= x1; px++) {
      float cx = px + 0.5f, cy = py + 0.5f;
      float w0 = ((x[1] - cx) * (y[2] - cy) - (x[2] - cx) * (y[1] - cy)) / area;
      float w1 = ((x[2] - cx) * (y[0] - cy) - (x[0] - cx) * (y[2] - cy)) / area;
      float w2 = 1 - w0 - w1;
      if (w0 < 0 || w1 < 0 || w2 < 0) continue;
      float pw = w0 * iw[0] + w1 * iw[1] + w2 * iw[2];
      float col[4], uv[2];
      for (int j = 0; j < 4; j++) col[j] = (w0 * v[0]->col[j] * iw[0] + w1 * v[1]->col[j] * iw[1] + w2 * v[2]->col[j] * iw[2]) / pw;
      for (int j = 0; j < 2; j++) uv[j] = (w0 * v[0]->uv[j] * iw[0] + w1 * v[1]->uv[j] * iw[1] + w2 * v[2]->uv[j] * iw[2]) / pw;
      fragment(px, py, w0 * z[0] + w1 * z[1] + w2 * z[2], col, uv);
    }
}

static void vsh(const float pos[4], float clip[4]) {
  for (int r = 0; r < 4; r++)
    clip[r] = unif[r][0] * pos[0] + unif[r][1] * pos[1] + unif[r][2] * pos[2] + unif[r][3] * pos[3];
}

static void triangle(const float p[3][4], const float uv[3][2], const float col[3][4]) {
  V in[3], t1[9], t2[12];
  for (int i = 0; i < 3; i++) {
    vsh(p[i], in[i].c);
    memcpy(in[i].uv, uv[i], 8);
    memcpy(in[i].col, col[i], 16);
  }
  int n = clip_poly(in, 3, t1, 0);
  n = clip_poly(t1, n, t2, 1);
  for (int i = 1; i + 1 < n; i++) raster(&t2[0], &t2[i], &t2[i + 1]);
  tris_drawn++;
}

static void draw_elements(void) {
  u8 *base = (u8 *)(uintptr_t)(regs[0x200] << 3);
  u32 off = regs[0x203], stride = (regs[0x205] >> 16) & 0xFFF;
  u32 icfg = regs[0x227], count = regs[0x228];
  uint16_t *idx = (uint16_t *)(base + (icfg & 0x0FFFFFFF));
  for (u32 i = 0; i + 2 < count; i += 3) {
    float p[3][4], uv[3][2], col[3][4];
    for (int k = 0; k < 3; k++) {
      const float *v = (const float *)(base + off + idx[i + k] * stride);
      memcpy(p[k], v, 16); memcpy(uv[k], v + 4, 8); memcpy(col[k], v + 6, 16);
    }
    triangle(p, uv, col);
  }
}

static void write_reg(u32 reg, u32 mask, u32 v) {
  u32 m = 0;
  for (int b = 0; b < 4; b++) if (mask & (1u << b)) m |= 0xFFu << (b * 8);
  if (reg == 0x2C0) { unif_idx = (v & 0xFF) * 4; return; }
  if (reg == 0x2C1) {
    /* f32 words: w, z, y, x per vector */
    int vec = unif_idx / 4, comp = 3 - unif_idx % 4;
    union { u32 u; float f; } x; x.u = v;
    unif[vec][comp] = x.f;
    unif_idx++;
    return;
  }
  if (reg == 0x233 || reg == 0x234 || reg == 0x235) {
    static u32 w3[3];
    w3[reg - 0x233] = v;
    if (reg == 0x235) {
      u32 x = w3[2] & 0xFFFFFF, y = ((w3[2] >> 24) | (w3[1] << 8)) & 0xFFFFFF;
      u32 z = ((w3[1] >> 16) | (w3[0] << 16)) & 0xFFFFFF, w = w3[0] >> 8;
      imm[imm_attr][0] = f24(x); imm[imm_attr][1] = f24(y); imm[imm_attr][2] = f24(z); imm[imm_attr][3] = f24(w);
      if (++imm_attr == 3) {
        imm_attr = 0;
        memcpy(imm_tri[imm_n][0], imm[0], 16);
        memcpy(imm_tri[imm_n][1], imm[1], 16);
        memcpy(imm_tri[imm_n][2], imm[2], 16);
        if (++imm_n == 3) {
          float p[3][4], uv[3][2], col[3][4];
          for (int k = 0; k < 3; k++) { memcpy(p[k], imm_tri[k][0], 16); memcpy(uv[k], imm_tri[k][1], 8); memcpy(col[k], imm_tri[k][2], 16); }
          triangle(p, uv, col);
          imm_n = 0;
        }
      }
    }
    return;
  }
  if (reg == 0x232) { imm_attr = 0; imm_n = 0; }
  regs[reg] = (regs[reg] & ~m) | (v & m);
  if (reg == 0x22F) draw_elements();
}

static void run_list(const u32 *l, u32 words) {
  u32 i = 0;
  while (i + 1 < words) {
    u32 p0 = l[i], hdr = l[i + 1];
    u32 reg = hdr & 0x3FF, mask = (hdr >> 16) & 0xF, n = ((hdr >> 20) & 0xFF) + 1, seq = hdr >> 31;
    write_reg(reg, mask, p0);
    for (u32 k = 1; k < n; k++) write_reg(seq ? reg + k : reg, mask, l[i + 1 + k]);
    i += 2 + (n - 1) + ((n - 1) & 1);
    if (reg == 0x010) break; /* finalize */
  }
  lists_run++;
}

int gpu_p3d(u32 list, u32 bytes, u32 dst, u32 clear) {
  u8 *fb = (u8 *)(uintptr_t)dst;
  for (int i = 0; i < 240 * 400; i++) {
    color_buf[i][0] = (clear >> 24) / 255.0f; color_buf[i][1] = ((clear >> 16) & 0xFF) / 255.0f;
    color_buf[i][2] = ((clear >> 8) & 0xFF) / 255.0f; color_buf[i][3] = 1;
    depth_buf[i] = 0;
  }
  run_list((const u32 *)(uintptr_t)list, bytes / 4);
  /* The SDK's framebuffer layout: column x, rows bottom to top, B G R. */
  for (int y = 0; y < 240; y++)
    for (int x = 0; x < 400; x++) {
      u8 *p = fb + ((x * 240) + (239 - y)) * 3;
      const float *c = color_buf[y * 400 + x];
      p[2] = (u8)(c[0] * 255.0f + 0.5f); p[1] = (u8)(c[1] * 255.0f + 0.5f); p[0] = (u8)(c[2] * 255.0f + 0.5f);
    }
  return 1;
}

/* ---- Pictures ---------------------------------------------------------- */

static char out_dir[256] = ".";

static void put32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* A framebuffer in the SDK's layout as a 400x240 24-bit BMP in out_dir. */
static void save_fb(const char *name, const u8 *fb) {
  static u8 bmp[54 + 400 * 240 * 3];
  char path[400];
  FILE *f;
  memset(bmp, 0, 54);
  bmp[0] = 'B'; bmp[1] = 'M';
  put32(bmp + 2, sizeof(bmp)); put32(bmp + 10, 54); put32(bmp + 14, 40);
  put32(bmp + 18, 400); put32(bmp + 22, 240);
  bmp[26] = 1; bmp[28] = 24;
  for (int y = 0; y < 240; y++) /* BMP rows bottom up, B G R */
    for (int x = 0; x < 400; x++)
      memcpy(bmp + 54 + ((239 - y) * 400 + x) * 3, fb + ((x * 240) + (239 - y)) * 3, 3);
  snprintf(path, sizeof(path), "%s/%s", out_dir, name);
  f = fopen(path, "wb");
  if (f) { fwrite(bmp, 1, sizeof(bmp), f); fclose(f); }
}

static void pixel(const u8 *fb, int x, int y, int rgb[3]) {
  const u8 *p = fb + ((x * 240) + (239 - y)) * 3;
  rgb[0] = p[2]; rgb[1] = p[1]; rgb[2] = p[0];
}

/* ---- Scenes ------------------------------------------------------------- */

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static G3dTexture *checker(int size, int sq, uint32_t a, uint32_t b) {
  GfxImage img = {size, size, malloc(size * size * 4)};
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++)
      img.pixels[y * size + x] = 0xFF000000u | (((x / (size / sq) + y / (size / sq)) & 1) ? a : b);
  /* a marker in the image's top-left corner: red */
  for (int y = 0; y < size / 8; y++) for (int x = 0; x < size / 8; x++) img.pixels[y * size + x] = 0xFFFF0000u;
  G3dTexture *t = g3d_texture_from_image(&img);
  free(img.pixels);
  return t;
}

static G3dTexture *glow(void) {
  GfxImage img = {64, 64, malloc(64 * 64 * 4)};
  for (int y = 0; y < 64; y++)
    for (int x = 0; x < 64; x++) {
      float dx = (x - 31.5f) / 32, dy = (y - 31.5f) / 32, a = 1 - sqrtf(dx * dx + dy * dy);
      int ai = a <= 0 ? 0 : (int)(a * a * 255);
      img.pixels[y * 64 + x] = ((uint32_t)ai << 24) | 0xFFF0B0u;
    }
  G3dTexture *t = g3d_texture_from_image(&img);
  free(img.pixels);
  return t;
}

/* What app_present() would do after g3d_end(). */
static u32 present(u32 dirty) { return g_app_g3d_present ? g_app_g3d_present(dirty) : 0; }

/* run.py passes the output folder, then .glb files to load and draw. */
int main(int argc, char **argv) {
  if (argc > 1)
    snprintf(out_dir, sizeof(out_dir), "%s", argv[1]);
  G3dCamera cam = {0};
  g_fb_top = (volatile uint8_t *)(uintptr_t)0x23E80000u;

  CHECK(g3d_init());
  g3d_light(vec3(0.5f, 0.8f, 0.4f), 0.35f);
  g3d_background(0x284A6Eu, 0x0C0E1Au);

  /* Math */
  {
    Mat4 m = mat4_transform(vec3(1, 2, 3), vec3(0.3f, 1.1f, -0.4f), vec3(2, 0.5f, 1.5f));
    Mat4 i = mat4_mul(m, mat4_inverse(m));
    float err = 0;
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) err += fabsf(i.m[r][c] - (r == c));
    CHECK(err < 1e-4f);
    Vec3 p = mat4_apply(mat4_rotate_y(G3D_PI / 2), vec3(1, 0, 0));
    CHECK(fabsf(p.x) < 1e-5f && fabsf(p.z + 1) < 1e-5f); /* +X turns to -Z, counterclockwise from above */
    Vec3 q = mat4_apply(mat4_rotate(vec3(0, 2, 0), G3D_PI / 2), vec3(1, 0, 0));
    CHECK(fabsf(q.x - p.x) < 1e-5f && fabsf(q.z - p.z) < 1e-5f);
  }

  G3dTexture *tiles = checker(64, 4, 0x46 << 16 | 0x4C << 8 | 0x60, 0x343848);
  G3dTexture *crate = checker(100, 2, 0xE6A046, 0xC87832); /* stretched to 128 */
  G3dTexture *spark = glow();
  G3dMesh *floor = g3d_mesh_plane(12, 12, 0xFFFFFF, 6);
  G3dMesh *cube = g3d_mesh_cube(1.2f, 0xFFFFFF);
  G3dMesh *ball = g3d_mesh_sphere(0.6f, 32, 0x64C8FF);
  G3dMesh *glass = g3d_mesh_box(0.9f, 1.6f, 0.9f, 0x78FFC8);
  CHECK(tiles && crate && spark && floor && cube && ball && glass);
  CHECK(g3d_texture_width(crate) == 100 && g3d_texture_height(crate) == 100);
  g3d_mesh_texture(floor, tiles);
  g3d_mesh_texture(cube, crate);
  g3d_mesh_blend(glass, G3D_ALPHA);
  g3d_mesh_alpha(glass, 110);

  float yaw = 0.6f, pitch = 0.35f, dist = 6, spin = 0.7f;
  cam.target = vec3(0, 0.6f, 0);
  cam.position = vec3(sinf(yaw) * cosf(pitch) * dist, 0.6f + sinf(pitch) * dist, cosf(yaw) * cosf(pitch) * dist);
  cam.fov = 55;

#define SCENE() do { \
    Mat4 m; \
    g3d_begin(&cam); \
    g3d_draw(floor, NULL); \
    m = mat4_mul(mat4_translate(-1.4f, 0.9f, 0), mat4_mul(mat4_rotate_y(spin), mat4_rotate_x(spin * 0.5f))); \
    g3d_draw(cube, &m); \
    m = mat4_translate(1.4f, 0.6f, 0.4f); g3d_draw(ball, &m); \
    m = mat4_transform(vec3(0.2f, 0.8f, 1.6f), vec3(0, spin * 0.3f, 0), vec3(1, 1, 1)); \
    g3d_draw(glass, &m); \
    float sx, sy; \
    if (g3d_project(vec3(-1.4f, 2.1f, 0), &sx, &sy)) g3d_sprite_part(spark, 0, 0, 64, 64, sx - 28, sy - 28, 56, 56, 220); \
  } while (0)

  /* 2D */
  SCENE();
  CHECK(g3d_end());
  CHECK(!g3d_stereo_on() && g3d_eye_count() == 1);
  save_fb("scene_2d.bmp", fb_top);
  CHECK(present(1) == 0);
  {
    /* The sphere's centre, projected, should be the sphere's colour. */
    float sx, sy;
    int rgb[3];
    CHECK(g3d_project(vec3(1.4f, 0.6f, 0.4f), &sx, &sy));
    pixel(fb_top, (int)sx, (int)sy, rgb);
    printf("sphere centre at %.1f,%.1f: %d %d %d\n", sx, sy, rgb[0], rgb[1], rgb[2]);
    CHECK(rgb[2] > rgb[0] + 60); /* blue */
    int d, t, us;
    g3d_stats(&d, &t, &us);
    printf("stats: %d draws, %d triangles\n", d, t);
    CHECK(d == 5 && t == 2 + 12 + 32 * 16 * 2 + 12);
  }

  /* Stereo: slider at the top */
  slider = 255;
  SCENE();
  CHECK(g3d_end());
  CHECK(g3d_stereo_on() && g3d_eye_count() == 2 && stereo_state == 1);
  {
    u32 right = present(1);
    CHECK(right != 0);
    save_fb("stereo_left.bmp", fb_top);
    save_fb("stereo_right.bmp", (const u8 *)(uintptr_t)right);
    /* The HUD eye switch */
    g3d_select_eye(1);
    CHECK((u8 *)g_fb_top == (u8 *)(uintptr_t)right);
    g3d_select_eye(0);
    CHECK((uintptr_t)g_fb_top == 0x23E80000u);
    /* A bottom-only present keeps both eyes */
    CHECK(present(2) == right);
    /* A top frame drawn without 3D turns stereo off */
    CHECK(present(1) == 0 && stereo_state == 0 && !g3d_stereo_on());
  }
  /* Strength 0: no stereo even with the slider up */
  g3d_stereo(0);
  SCENE();
  CHECK(g3d_end() && !g3d_stereo_on());
  g3d_stereo(1);
  slider = 0;

  /* Many draws: the command list grows */
  {
    g3d_begin(&cam);
    for (int i = 0; i < 1500; i++) {
      Mat4 m = mat4_mul(mat4_translate((i % 40) * 0.3f - 6, 0.2f, (i / 40) * 0.3f - 6), mat4_scale(0.2f, 0.2f, 0.2f));
      g3d_draw(cube, &m);
    }
    bool ok = g3d_end();
    printf("1500 cubes: %s %s\n", ok ? "ok" : "failed", g3d_error());
    CHECK(ok);
    save_fb("many.bmp", fb_top);
  }

  /* Texture orientation: the image's top left (red) at uv (0, 0). */
  {
    int rgb[3];
    g3d_background(0, 0);
    G3dCamera fc = {0};
    fc.position = vec3(0, 0, 3);
    fc.target = vec3(0, 0, 0);
    G3dVertex q[4] = {{-1, 1, 0, 0, 0, 0xFFFFFF}, {1, 1, 0, 1, 0, 0xFFFFFF},
                      {1, -1, 0, 1, 1, 0xFFFFFF}, {-1, -1, 0, 0, 1, 0xFFFFFF}};
    uint16_t qi[6] = {0, 1, 2, 0, 2, 3};
    G3dMesh *quad = g3d_mesh_new(q, 4, qi, 6);
    g3d_mesh_texture(quad, tiles);
    g3d_texture_smooth(tiles, false);
    g3d_begin(&fc);
    g3d_draw(quad, NULL);
    g3d_sprite(crate, 0, 0, 100, 100);
    CHECK(g3d_end());
    save_fb("orientation.bmp", fb_top);
    float x0, y0;
    g3d_project(vec3(-0.95f, 0.95f, 0), &x0, &y0);
    pixel(fb_top, (int)x0, (int)y0, rgb);
    printf("quad top left %d %d %d\n", rgb[0], rgb[1], rgb[2]);
    CHECK(rgb[0] > 200 && rgb[1] < 40);
    g3d_project(vec3(0.95f, -0.95f, 0), &x0, &y0);
    pixel(fb_top, (int)x0, (int)y0, rgb);
    CHECK(!(rgb[0] > 200 && rgb[1] < 40));
    pixel(fb_top, 3, 3, rgb);
    printf("sprite top left %d %d %d\n", rgb[0], rgb[1], rgb[2]);
    CHECK(rgb[0] > 200 && rgb[1] < 40);
    pixel(fb_top, 96, 96, rgb);
    CHECK(!(rgb[0] > 200 && rgb[1] < 40));
    g3d_mesh_free(quad);
    g3d_background(0x284A6Eu, 0x0C0E1Au);
  }

  /* glTF models */
  for (int a = 2; a < argc; a++) {
    G3dModel *md = g3d_model_load(argv[a]);
    printf("%s: %s\n", argv[a], md ? "loaded" : g3d_error());
    CHECK(md != NULL);
    if (md) {
      Vec3 lo, hi;
      char name[64];
      g3d_model_bounds(md, &lo, &hi);
      printf("  %d parts, %d triangles, bounds %.2f %.2f %.2f .. %.2f %.2f %.2f\n",
             g3d_model_mesh_count(md), g3d_model_triangles(md), lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
      Vec3 c = vec3_scale(vec3_add(lo, hi), 0.5f);
      float r = vec3_length(vec3_sub(hi, lo)) * 0.5f;
      G3dCamera mc = {0};
      mc.target = c;
      mc.position = vec3_add(c, vec3(r * 1.2f, r * 0.9f, r * 1.6f));
      mc.far_clip = r * 10;
      mc.near_clip = r * 0.01f;
      g3d_begin(&mc);
      g3d_draw_model(md, NULL);
      CHECK(g3d_end());
      snprintf(name, sizeof(name), "model%d.bmp", a - 1);
      save_fb(name, fb_top);
      g3d_model_free(md);
    }
  }

  g3d_mesh_free(floor); g3d_mesh_free(cube); g3d_mesh_free(ball); g3d_mesh_free(glass);
  g3d_texture_free(tiles); g3d_texture_free(crate); g3d_texture_free(spark);
  printf("%d lists run, %d triangles; %s\n", lists_run, tris_drawn, fails ? "FAILED" : "all checks passed");
  return fails != 0;
}
