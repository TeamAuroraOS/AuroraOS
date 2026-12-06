/* A PICA200 as far as the SDK's 3D uses it, for the host harness: gpu_p3d()
 * decodes the command list (register writes with their byte masks,
 * uniforms, the vertex shader's code and operand descriptors, attribute
 * buffers, DrawElements, immediate vertices, texture unit 0, the combiners,
 * alpha and depth tests, blending, face culling, the render target) and
 * draws it. The vertex shader is run by an interpreter of the instructions
 * the SDK's programs use (add dp3 dp4 mul max min rcp rsq mov end), so the
 * assembled words in app_g3d_shader.h are what is tested, not a copy of
 * their meaning.
 *
 * The screen target (GPU_P3D_COLOR) is drawn in screen space, undoing the
 * top screen's quarter turn, and copied into the SDK's framebuffer layout;
 * any other target is drawn into its memory in the texture layout, its row
 * 0 at the top of normalised device coordinates. Textures are sampled at
 * their first level, nearest texel. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;

#define SCREEN_COLOR 0x18100000u

static u32 regs[0x400];
static float unif[96][4];
static int unif_idx;
static u32 code[512], opdesc[128];
static int code_n, opdesc_n;
static u32 imm_words[3];
static float imm[16][4]; /* the immediate vertex being sent */
static int imm_attr;
static float imm_v[3][16][4];
static int imm_n;
int pica_lists, pica_tris, pica_culled_tris;

/* ---- The vertex shader -------------------------------------------------- */

static float sh_v[16][4], sh_r[16][4], sh_o[16][4];

static void sh_read(int reg, u32 sw, int neg, float out[4]) {
  const float *s = reg < 0x10 ? sh_v[reg] : reg < 0x20 ? sh_r[reg - 0x10]
                                                        : unif[reg - 0x20];
  for (int i = 0; i < 4; i++) {
    out[i] = s[(sw >> (6 - 2 * i)) & 3];
    if (neg)
      out[i] = -out[i];
  }
}

static void sh_write(int dst, u32 mask, const float v[4]) {
  float *d = dst < 0x10 ? sh_o[dst] : sh_r[dst - 0x10];
  for (int i = 0; i < 4; i++)
    if (mask & (8u >> i))
      d[i] = v[i];
}

static void run_shader(void) {
  int pc = (int)(regs[0x2BA] & 0xFFFF);
  memset(sh_o, 0, sizeof(sh_o));
  for (int n = 0; n < 512 && pc < code_n; n++, pc++) {
    u32 w = code[pc], op = w >> 26, d = opdesc[w & 0x7F];
    int dst = (int)((w >> 21) & 0x1F), s1 = (int)((w >> 12) & 0x7F),
        s2 = (int)((w >> 7) & 0x1F);
    float a[4], b[4], r[4];
    if (op == 0x22)
      return;
    sh_read(s1, (d >> 5) & 0xFF, (d >> 4) & 1, a);
    sh_read(s2, (d >> 14) & 0xFF, (d >> 13) & 1, b);
    switch (op) {
      case 0x00: for (int i = 0; i < 4; i++) r[i] = a[i] + b[i]; break;
      case 0x01: r[0] = r[1] = r[2] = r[3] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; break;
      case 0x02: r[0] = r[1] = r[2] = r[3] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; break;
      case 0x08: for (int i = 0; i < 4; i++) r[i] = a[i] * b[i]; break;
      case 0x0C: for (int i = 0; i < 4; i++) r[i] = a[i] > b[i] ? a[i] : b[i]; break;
      case 0x0D: for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? a[i] : b[i]; break;
      case 0x0E: r[0] = r[1] = r[2] = r[3] = 1.0f / a[0]; break;
      case 0x0F: r[0] = r[1] = r[2] = r[3] = 1.0f / sqrtf(a[0]); break;
      case 0x13: memcpy(r, a, sizeof(r)); break;
      default:
        printf("shader: opcode 0x%02X not emulated\n", op);
        exit(2);
    }
    sh_write(dst, d & 0xF, r);
  }
}

typedef struct {
  float c[4], uv[2], col[4];
} V;

/* The shader's outputs as the output map names them. */
static void outputs(V *o) {
  memset(o, 0, sizeof(*o));
  for (int reg = 0; reg < 7; reg++) {
    u32 map = regs[0x050 + reg];
    for (int j = 0; j < 4; j++) {
      u32 sem = (map >> (8 * j)) & 0x1F;
      float v = sh_o[reg][j];
      if (sem <= 3)
        o->c[sem] = v;
      else if (sem >= 8 && sem <= 0xB)
        o->col[sem - 8] = v;
      else if (sem == 0xC || sem == 0xD)
        o->uv[sem - 0xC] = v;
    }
  }
}

static int input_count(void) { return (int)(regs[0x2B9] & 0xF) + 1; }

/* ---- Targets and fragments ---------------------------------------------- */

static float screen[240 * 400][4]; /* RGBA, screen space (400 x 240) */
static float depth_buf[512 * 512];
static u32 tgt_color, tgt_w, tgt_h;

static void target(void) {
  u32 dim = regs[0x11E];
  tgt_color = regs[0x11D] << 3;
  tgt_w = dim & 0x7FF;
  tgt_h = ((dim >> 12) & 0x3FF) + 1;
}

static int on_screen(void) { return tgt_color == SCREEN_COLOR; }

static u8 *texel(u8 *base, u32 w, u32 x, u32 y) {
  u32 mo = (x & 1u) | ((y & 1u) << 1) | ((x & 2u) << 1) | ((y & 2u) << 2) |
           ((x & 4u) << 2) | ((y & 4u) << 3);
  return base + (((y >> 3) * (w >> 3) + (x >> 3)) * 64u + mo) * 4u;
}

static void tex_fetch(float s, float t, float out[4]) {
  u32 cfg = regs[0x080];
  u32 dim = regs[0x082], w = dim >> 16, h = dim & 0xFFFF;
  u8 *base = (u8 *)(uintptr_t)(regs[0x085] << 3);
  u32 param = regs[0x083];
  int x, y;
  if (!(cfg & 1) || !w || !h) {
    out[0] = out[1] = out[2] = out[3] = 0;
    return;
  }
  if (((param >> 12) & 7) == 2) s -= floorf(s); else s = s < 0 ? 0 : s > 1 ? 1 : s;
  if (((param >> 8) & 7) == 2) t -= floorf(t); else t = t < 0 ? 0 : t > 1 ? 1 : t;
  x = (int)(s * w);
  y = (int)((1.0f - t) * h);
  if (x >= (int)w) x = (int)w - 1;
  if (y >= (int)h) y = (int)h - 1;
  if (y < 0) y = 0;
  {
    u8 *d = texel(base, w, (u32)x, (u32)y);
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

static float factor(int f, const float s[4]) {
  switch (f) {
    case 0: return 0; case 1: return 1; case 6: return s[3]; case 7: return 1 - s[3];
    default: return 1;
  }
}

static void fragment(int x, int y, float z, const float col[4], const float uv[2]) {
  float tex[4], out[4], dst[4];
  u32 at = regs[0x104], dc = regs[0x107], bf = regs[0x101];
  int i = y * (on_screen() ? 400 : (int)tgt_w) + x;
  u8 *t = NULL;
  float c[4];
  for (int k = 0; k < 4; k++)
    c[k] = col[k] < 0 ? 0 : col[k] > 1 ? 1 : col[k]; /* the PICA clamps */
  tex_fetch(uv[0], uv[1], tex);
  combine(c, tex, out);
  if ((at & 1) && !test((at >> 4) & 7, out[3] * 255.0f, (float)((at >> 8) & 0xFF)))
    return;
  if ((dc & 1) && !test((dc >> 4) & 7, z, depth_buf[i]))
    return;
  if (dc & 0x1000)
    depth_buf[i] = z;
  if (on_screen()) {
    memcpy(dst, screen[i], 16);
  } else {
    t = texel((u8 *)(uintptr_t)tgt_color, tgt_w, (u32)x, (u32)y);
    dst[0] = t[3] / 255.0f; dst[1] = t[2] / 255.0f; dst[2] = t[1] / 255.0f; dst[3] = t[0] / 255.0f;
  }
  {
    int sf = (bf >> 16) & 0xF, df = (bf >> 20) & 0xF;
    for (int k = 0; k < 3; k++) {
      float v = out[k] * factor(sf, out) + dst[k] * factor(df, out);
      dst[k] = v > 1 ? 1 : v;
    }
  }
  if (on_screen()) {
    memcpy(screen[i], dst, 16);
  } else {
    t[3] = (u8)(dst[0] * 255.0f + 0.5f); t[2] = (u8)(dst[1] * 255.0f + 0.5f);
    t[1] = (u8)(dst[2] * 255.0f + 0.5f); t[0] = 255;
  }
}

/* Window position from clip space. The screen target is 240 wide and 400
 * high with x along the screen's height: drawn here in screen space
 * instead, undoing the quarter turn the tilted projections add. */
static void window(const float c[4], float *wx, float *wy, float *z) {
  float iw = 1.0f / c[3];
  if (on_screen()) {
    *wx = (1.0f - c[1] * iw) * 200.0f;
    *wy = (1.0f - c[0] * iw) * 120.0f;
  } else {
    *wx = (c[0] * iw + 1.0f) * 0.5f * (float)tgt_w;
    *wy = (1.0f - c[1] * iw) * 0.5f * (float)tgt_h;
  }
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
  int W = on_screen() ? 400 : (int)tgt_w, H = on_screen() ? 240 : (int)tgt_h;
  for (int i = 0; i < 3; i++) {
    window(v[i]->c, &x[i], &y[i], &z[i]);
    iw[i] = 1.0f / v[i]->c[3];
  }
  float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
  if (fabsf(area) < 1e-9f) return;
  int x0 = (int)floorf(fminf(x[0], fminf(x[1], x[2]))), x1 = (int)ceilf(fmaxf(x[0], fmaxf(x[1], x[2])));
  int y0 = (int)floorf(fminf(y[0], fminf(y[1], y[2]))), y1 = (int)ceilf(fmaxf(y[0], fmaxf(y[1], y[2])));
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > W - 1) x1 = W - 1;
  if (y1 > H - 1) y1 = H - 1;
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

/* Triangles counter-clockwise in normalised device coordinates (y up) are
 * front faces; the cull register drops the back (2) or front (1) ones. */
static void triangle(V in[3]) {
  V t1[9], t2[12];
  int n, mode = (int)(regs[0x040] & 3);
  pica_tris++;
  if (mode && in[0].c[3] > 0 && in[1].c[3] > 0 && in[2].c[3] > 0) {
    float x[3], y[3], a;
    for (int i = 0; i < 3; i++) {
      x[i] = in[i].c[0] / in[i].c[3];
      y[i] = in[i].c[1] / in[i].c[3];
    }
    a = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    if ((mode == 2 && a < 0) || (mode == 1 && a > 0)) {
      pica_culled_tris++;
      return;
    }
  }
  n = clip_poly(in, 3, t1, 0);
  n = clip_poly(t1, n, t2, 1);
  for (int i = 1; i + 1 < n; i++) raster(&t2[0], &t2[i], &t2[i + 1]);
}

/* Attribute i (format nibble from ATTR_FORMAT) at `p` into v[i]. */
static int attr_size(int i) {
  u32 f = (i < 8 ? regs[0x201] >> (i * 4) : regs[0x202] >> ((i - 8) * 4)) & 0xF;
  int comps = (int)(f >> 2) + 1, type = (int)(f & 3);
  static const int sizes[4] = {1, 1, 2, 4};
  return comps * sizes[type];
}

static void draw_elements(void) {
  u8 *base = (u8 *)(uintptr_t)(regs[0x200] << 3);
  u32 off = regs[0x203], stride = (regs[0x205] >> 16) & 0xFF;
  u32 nattr = regs[0x205] >> 28;
  u32 icfg = regs[0x227], count = regs[0x228];
  uint16_t *idx = (uint16_t *)(base + (icfg & 0x0FFFFFFF));
  int n = input_count();
  u32 sum = 0;
  for (u32 a = 0; a < nattr; a++)
    sum += (u32)attr_size((int)a);
  if (sum != stride) {
    printf("attribute buffer: stride %u, attributes %u bytes\n", stride, sum);
    exit(2);
  }
  for (u32 i = 0; i + 2 < count; i += 3) {
    V tri[3];
    for (int k = 0; k < 3; k++) {
      const u8 *v = base + off + idx[i + k] * stride;
      memset(sh_v, 0, sizeof(sh_v));
      for (int a = 0; a < n; a++) {
        int comps = attr_size(a) / 4;
        sh_v[a][3] = 1.0f;
        memcpy(sh_v[a], v, (size_t)comps * 4);
        v += attr_size(a);
      }
      run_shader();
      outputs(&tri[k]);
    }
    triangle(tri);
  }
}

static float f24(u32 v) {
  u32 sign = (v >> 23) & 1, e = (v >> 16) & 0x7F, m = v & 0xFFFF;
  union { u32 u; float f; } x;
  if (!e && !m) return 0.0f;
  x.u = (sign << 31) | ((e - 63 + 127) << 23) | (m << 7);
  return x.f;
}

static void write_reg(u32 reg, u32 mask, u32 v) {
  u32 m = 0;
  for (int b = 0; b < 4; b++) if (mask & (1u << b)) m |= 0xFFu << (b * 8);
  if (reg == 0x2C0) { unif_idx = (int)(v & 0xFF) * 4; return; }
  if (reg == 0x2C1) {
    union { u32 u; float f; } x;
    x.u = v;
    unif[unif_idx / 4][3 - unif_idx % 4] = x.f; /* w, z, y, x */
    unif_idx++;
    return;
  }
  if (reg == 0x2CB) { code_n = (int)v; return; }
  if (reg == 0x2CC) { if (code_n < 512) code[code_n++] = v; return; }
  if (reg == 0x2D5) { opdesc_n = (int)v; return; }
  if (reg == 0x2D6) { if (opdesc_n < 128) opdesc[opdesc_n++] = v; return; }
  if (reg >= 0x233 && reg <= 0x235) {
    imm_words[reg - 0x233] = v;
    if (reg == 0x235) {
      u32 x = imm_words[2] & 0xFFFFFF, y = ((imm_words[2] >> 24) | (imm_words[1] << 8)) & 0xFFFFFF;
      u32 z = ((imm_words[1] >> 16) | (imm_words[0] << 16)) & 0xFFFFFF, w = imm_words[0] >> 8;
      imm[imm_attr][0] = f24(x); imm[imm_attr][1] = f24(y);
      imm[imm_attr][2] = f24(z); imm[imm_attr][3] = f24(w);
      if (++imm_attr == input_count()) {
        imm_attr = 0;
        memcpy(imm_v[imm_n], imm, sizeof(imm));
        if (++imm_n == 3) {
          V tri[3];
          for (int k = 0; k < 3; k++) {
            memset(sh_v, 0, sizeof(sh_v));
            memcpy(sh_v, imm_v[k], sizeof(imm_v[k]));
            run_shader();
            outputs(&tri[k]);
          }
          triangle(tri);
          imm_n = 0;
        }
      }
    }
    return;
  }
  if (reg == 0x232) { imm_attr = 0; imm_n = 0; }
  regs[reg] = (regs[reg] & ~m) | (v & m);
  if (reg >= 0x11C && reg <= 0x11E) target();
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
  pica_lists++;
}

/* GPU_OP_P3D: clear the screen target and the depth buffer, run the list,
 * copy the screen target out in the framebuffer layout (column x, rows
 * bottom to top, B G R). */
int gpu_p3d(u32 list, u32 bytes, u32 dst, u32 clear) {
  u8 *fb = (u8 *)(uintptr_t)dst;
  for (int i = 0; i < 240 * 400; i++) {
    screen[i][0] = (clear >> 24) / 255.0f; screen[i][1] = ((clear >> 16) & 0xFF) / 255.0f;
    screen[i][2] = ((clear >> 8) & 0xFF) / 255.0f; screen[i][3] = 1;
  }
  memset(depth_buf, 0, sizeof(depth_buf));
  run_list((const u32 *)(uintptr_t)list, bytes / 4);
  for (int y = 0; y < 240; y++)
    for (int x = 0; x < 400; x++) {
      u8 *p = fb + ((x * 240) + (239 - y)) * 3;
      const float *c = screen[y * 400 + x];
      p[2] = (u8)(c[0] * 255.0f + 0.5f); p[1] = (u8)(c[1] * 255.0f + 0.5f); p[0] = (u8)(c[2] * 255.0f + 0.5f);
    }
  return 1;
}
