/* 3D for apps (aurora_3d.h): meshes, textures, a camera and stereoscopic 3D,
 * drawn by the PICA200 through the OS's own GPU path.
 *
 * Each g3d_end() turns the frame's draw calls into a PICA200 command list
 * with src/os/P3d9.c and has the ARM11 core run it (gpu_p3d() in Gpu9.c):
 * clear, draw, copy out in the framebuffer layout, into the SDK's top-screen
 * backbuffer. With the 3D slider up it does that once for each eye, the right
 * eye's into a buffer of its own, and app_present() (app_gfx.c) shows both
 * with the bottom screen at one blank. The setup follows the OS's 3D Model
 * screen (src/os/Model3D.c), the Home Menu's banners (src/os/Banner.c) and
 * the 3D PlayTest's render.c: the same shader, vertex layout and state. See
 * docs/stereo3d.md for P3D and stereo, and sdk/README.md, "3D". */
#include "app_g3d.h"
#include "gpu.h"
#include "p3d.h"
#include "stereo.h"

#include "app_g3d_shader.h"

#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern void os_cache_sync(void);

#define LIST_WORDS0   0x8000u  /* 128 KB to start with */
#define LIST_WORDS_MAX 0x40000u /* 1 MB: a list that needs more is refused */
#define EYE_FRAC      0.035f   /* eye separation over the focus distance */

/* ---- Vectors and matrices ---------------------------------------------- */

float vec3_length(Vec3 a) { return sqrtf(vec3_dot(a, a)); }

Vec3 vec3_normalize(Vec3 a) {
  float l = vec3_length(a);
  return l > 1e-12f ? vec3_scale(a, 1.0f / l) : vec3(0.0f, 1.0f, 0.0f);
}

Mat4 mat4_identity(void) {
  Mat4 m;
  memset(&m, 0, sizeof(m));
  m.m[0][0] = m.m[1][1] = m.m[2][2] = m.m[3][3] = 1.0f;
  return m;
}

Mat4 mat4_mul(Mat4 a, Mat4 b) {
  Mat4 t;
  for (int r = 0; r < 4; r++)
    for (int c = 0; c < 4; c++)
      t.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] +
                  a.m[r][2] * b.m[2][c] + a.m[r][3] * b.m[3][c];
  return t;
}

Mat4 mat4_translate(float x, float y, float z) {
  Mat4 m = mat4_identity();
  m.m[0][3] = x;
  m.m[1][3] = y;
  m.m[2][3] = z;
  return m;
}

Mat4 mat4_scale(float x, float y, float z) {
  Mat4 m = mat4_identity();
  m.m[0][0] = x;
  m.m[1][1] = y;
  m.m[2][2] = z;
  return m;
}

Mat4 mat4_rotate_x(float a) {
  Mat4 m = mat4_identity();
  float s = sinf(a), c = cosf(a);
  m.m[1][1] = c;
  m.m[1][2] = -s;
  m.m[2][1] = s;
  m.m[2][2] = c;
  return m;
}

Mat4 mat4_rotate_y(float a) {
  Mat4 m = mat4_identity();
  float s = sinf(a), c = cosf(a);
  m.m[0][0] = c;
  m.m[0][2] = s;
  m.m[2][0] = -s;
  m.m[2][2] = c;
  return m;
}

Mat4 mat4_rotate_z(float a) {
  Mat4 m = mat4_identity();
  float s = sinf(a), c = cosf(a);
  m.m[0][0] = c;
  m.m[0][1] = -s;
  m.m[1][0] = s;
  m.m[1][1] = c;
  return m;
}

/* Rodrigues' formula. */
Mat4 mat4_rotate(Vec3 axis, float a) {
  Mat4 m = mat4_identity();
  Vec3 u = vec3_normalize(axis);
  float s = sinf(a), c = cosf(a), k = 1.0f - c;
  m.m[0][0] = c + u.x * u.x * k;
  m.m[0][1] = u.x * u.y * k - u.z * s;
  m.m[0][2] = u.x * u.z * k + u.y * s;
  m.m[1][0] = u.y * u.x * k + u.z * s;
  m.m[1][1] = c + u.y * u.y * k;
  m.m[1][2] = u.y * u.z * k - u.x * s;
  m.m[2][0] = u.z * u.x * k - u.y * s;
  m.m[2][1] = u.z * u.y * k + u.x * s;
  m.m[2][2] = c + u.z * u.z * k;
  return m;
}

Mat4 mat4_transform(Vec3 p, Vec3 r, Vec3 s) {
  Mat4 m = mat4_mul(mat4_rotate_y(r.y),
                    mat4_mul(mat4_rotate_x(r.x), mat4_rotate_z(r.z)));
  for (int i = 0; i < 3; i++) {
    m.m[i][0] *= s.x;
    m.m[i][1] *= s.y;
    m.m[i][2] *= s.z;
  }
  m.m[0][3] = p.x;
  m.m[1][3] = p.y;
  m.m[2][3] = p.z;
  return m;
}

/* Cofactors, for any invertible matrix. */
Mat4 mat4_inverse(Mat4 m) {
  const float *a = &m.m[0][0];
  float inv[16], det;
  Mat4 o;

  inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] +
           a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
  inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] -
           a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
  inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] +
           a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
  inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] -
            a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
  inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] -
           a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
  inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] +
           a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
  inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] -
           a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
  inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] +
            a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
  inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] +
           a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
  inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] -
           a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
  inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] +
            a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
  inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] -
            a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
  inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] -
           a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
  inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] +
           a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
  inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] -
            a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
  inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] +
            a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];

  det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
  if (fabsf(det) < 1e-20f)
    return mat4_identity();
  det = 1.0f / det;
  for (int i = 0; i < 16; i++)
    (&o.m[0][0])[i] = inv[i] * det;
  return o;
}

Vec3 mat4_apply(Mat4 m, Vec3 p) {
  float x = m.m[0][0] * p.x + m.m[0][1] * p.y + m.m[0][2] * p.z + m.m[0][3];
  float y = m.m[1][0] * p.x + m.m[1][1] * p.y + m.m[1][2] * p.z + m.m[1][3];
  float z = m.m[2][0] * p.x + m.m[2][1] * p.y + m.m[2][2] * p.z + m.m[2][3];
  float w = m.m[3][0] * p.x + m.m[3][1] * p.y + m.m[3][2] * p.z + m.m[3][3];
  if (w != 1.0f && fabsf(w) > 1e-12f) {
    w = 1.0f / w;
    x *= w;
    y *= w;
    z *= w;
  }
  return vec3(x, y, z);
}

Vec3 mat4_apply_dir(Mat4 m, Vec3 d) {
  return vec3(m.m[0][0] * d.x + m.m[0][1] * d.y + m.m[0][2] * d.z,
              m.m[1][0] * d.x + m.m[1][1] * d.y + m.m[1][2] * d.z,
              m.m[2][0] * d.x + m.m[2][1] * d.y + m.m[2][2] * d.z);
}

/* ---- State ------------------------------------------------------------- */

enum { DRAW_MESH, DRAW_SPRITE };

typedef struct {
  u8 kind;
  u8 blend;
  u8 alpha;
  u32 tint;            /* 0xRRGGBB */
  const G3dMesh *mesh; /* DRAW_MESH */
  const G3dTexture *tex; /* DRAW_SPRITE */
  float x, y, w, h, s0, t0, s1, t1;
  float depth;         /* the centre's view z: more negative is farther */
  Mat4 model;
} Draw;

static const char *g_err = "";
static int g_ready;        /* 0 not tried, 1 ready, -1 no GPU */
static u32 *g_list;
static u32 g_list_words;
static u8 *g_right;        /* the right eye's picture, 400x240 RGB8 */
static Draw *g_draw;
static u32 g_ndraw, g_cap;
static u16 *g_order;
static u32 g_order_cap;
static bool g_began;

static G3dCamera g_cam;
static Mat4 g_view;
static float g_tan_half, g_near, g_far, g_focus;

static u32 g_bg_top = 0x1A2238u, g_bg_bottom = 0x0A0C14u;
static Vec3 g_light_dir = {0.4f, 0.75f, 0.53f}; /* normalised on use */
static bool g_light_norm;
static float g_ambient = 0.4f;
static float g_strength = 1.0f;

static bool g_stereo;      /* the top screen is in stereo mode */
static bool g_frame_3d;    /* g3d_end() drew since the last present */
static int g_eye;

static int g_stat_draws, g_stat_tris, g_stat_us;

void g3d_fail(const char *why) { g_err = why; }

const char *g3d_error(void) { return g_err; }

/* ---- Light -------------------------------------------------------------- */

void g3d_light(Vec3 towards, float ambient) {
  g_light_dir = vec3_normalize(towards);
  g_light_norm = true;
  g_ambient = ambient < 0.0f ? 0.0f : ambient > 1.0f ? 1.0f : ambient;
}

float g3d_light_level(Vec3 n) {
  float d;
  if (!g_light_norm) {
    g_light_dir = vec3_normalize(g_light_dir);
    g_light_norm = true;
  }
  d = vec3_dot(n, g_light_dir);
  return g_ambient + (1.0f - g_ambient) * (d > 0.0f ? d : 0.0f);
}

static u32 scale8(u32 c, float l) {
  int v = (int)((float)(c & 0xFFu) * l + 0.5f);
  return v > 255 ? 255u : (u32)v;
}

uint32_t g3d_shade(uint32_t color, Vec3 normal) {
  float l = g3d_light_level(vec3_normalize(normal));
  return (scale8(color >> 16, l) << 16) | (scale8(color >> 8, l) << 8) |
         scale8(color, l);
}

/* ---- Meshes ------------------------------------------------------------- */

bool g3d_mesh_init(G3dMesh *m, u32 nv, u32 ni) {
  size_t vbytes = (size_t)nv * sizeof(G3dGpuVtx);
  memset(m, 0, sizeof(*m));
  if (!nv || nv > 65535u || !ni || ni % 3u) {
    g3d_fail(nv > 65535u ? "a mesh has more than 65,535 vertices"
                         : "a mesh needs whole triangles");
    return false;
  }
  m->base = memalign(16, vbytes + (size_t)ni * 2u + 16u);
  if (!m->base) {
    g3d_fail("out of memory");
    return false;
  }
  m->vtx = (G3dGpuVtx *)m->base;
  m->idx = (u16 *)(m->base + vbytes);
  m->nv = nv;
  m->ni = ni;
  m->alpha = 255;
  m->cutoff = 128;
  return true;
}

void g3d_mesh_done(G3dMesh *m) {
  float x = 0.0f, y = 0.0f, z = 0.0f;
  for (u32 i = 0; i < m->nv; i++) {
    x += m->vtx[i].pos[0];
    y += m->vtx[i].pos[1];
    z += m->vtx[i].pos[2];
  }
  m->centre = vec3_scale(vec3(x, y, z), 1.0f / (float)m->nv);
}

void g3d_mesh_release(G3dMesh *m) {
  free(m->base);
  m->base = NULL;
}

static void put_vertex(G3dGpuVtx *o, const G3dVertex *v) {
  o->pos[0] = v->x;
  o->pos[1] = v->y;
  o->pos[2] = v->z;
  o->pos[3] = 1.0f;
  o->uv[0] = v->u;
  o->uv[1] = 1.0f - v->v;
  o->col[0] = (float)((v->color >> 16) & 0xFFu) * (1.0f / 255.0f);
  o->col[1] = (float)((v->color >> 8) & 0xFFu) * (1.0f / 255.0f);
  o->col[2] = (float)(v->color & 0xFFu) * (1.0f / 255.0f);
  o->col[3] = 1.0f;
}

G3dMesh *g3d_mesh_new(const G3dVertex *v, int nv, const uint16_t *idx,
                      int ni) {
  G3dMesh *m;
  if (!v || nv <= 0) {
    g3d_fail("a mesh needs vertices");
    return NULL;
  }
  if (!idx)
    ni = nv;
  if (ni <= 0) {
    g3d_fail("a mesh needs whole triangles");
    return NULL;
  }
  for (int i = 0; idx && i < ni; i++)
    if (idx[i] >= nv) {
      g3d_fail("an index is past the last vertex");
      return NULL;
    }
  m = malloc(sizeof(*m));
  if (!m) {
    g3d_fail("out of memory");
    return NULL;
  }
  if (!g3d_mesh_init(m, (u32)nv, (u32)ni)) {
    free(m);
    return NULL;
  }
  for (int i = 0; i < nv; i++)
    put_vertex(&m->vtx[i], &v[i]);
  for (int i = 0; i < ni; i++)
    m->idx[i] = idx ? idx[i] : (u16)i;
  g3d_mesh_done(m);
  return m;
}

bool g3d_mesh_update(G3dMesh *m, const G3dVertex *v, int first, int count) {
  if (!m || !v || first < 0 || count < 0 || (u32)first + (u32)count > m->nv) {
    g3d_fail("those vertices are not in the mesh");
    return false;
  }
  for (int i = 0; i < count; i++)
    put_vertex(&m->vtx[first + i], &v[i]);
  g3d_mesh_done(m);
  return true;
}

void g3d_mesh_free(G3dMesh *m) {
  if (!m || m->in_model)
    return;
  g3d_mesh_release(m);
  free(m);
}

void g3d_mesh_texture(G3dMesh *m, const G3dTexture *t) {
  if (m)
    m->tex = t;
}

void g3d_mesh_blend(G3dMesh *m, G3dBlend b) {
  if (m && (unsigned)b <= G3D_ADD)
    m->blend = (u8)b;
}

void g3d_mesh_alpha(G3dMesh *m, int a) {
  if (m)
    m->alpha = (u8)(a < 0 ? 0 : a > 255 ? 255 : a);
}

int g3d_mesh_triangles(const G3dMesh *m) { return m ? (int)(m->ni / 3u) : 0; }

/* ---- Shapes ------------------------------------------------------------- */

G3dMesh *g3d_mesh_box(float w, float h, float d, uint32_t color) {
  /* Each face: its normal, then the axes its u and v run along (u to the
   * right and v down, seen from outside). */
  static const s8 face[6][3][3] = {
      {{0, 0, 1}, {1, 0, 0}, {0, -1, 0}},  /* front, +Z */
      {{0, 0, -1}, {-1, 0, 0}, {0, -1, 0}}, /* back */
      {{1, 0, 0}, {0, 0, -1}, {0, -1, 0}},  /* right, +X */
      {{-1, 0, 0}, {0, 0, 1}, {0, -1, 0}},  /* left */
      {{0, 1, 0}, {1, 0, 0}, {0, 0, 1}},    /* top, +Y */
      {{0, -1, 0}, {1, 0, 0}, {0, 0, -1}},  /* bottom */
  };
  static const u8 quad[6] = {0, 1, 2, 0, 2, 3};
  G3dVertex v[24];
  u16 idx[36];
  float hx = w * 0.5f, hy = h * 0.5f, hz = d * 0.5f;

  for (int f = 0; f < 6; f++) {
    Vec3 n = vec3(face[f][0][0], face[f][0][1], face[f][0][2]);
    Vec3 u = vec3(face[f][1][0], face[f][1][1], face[f][1][2]);
    Vec3 vv = vec3(face[f][2][0], face[f][2][1], face[f][2][2]);
    uint32_t c = g3d_shade(color, n);
    for (int k = 0; k < 4; k++) {
      /* Corners top left, top right, bottom right, bottom left. */
      float su = (k == 1 || k == 2) ? 1.0f : -1.0f;
      float sv = (k >= 2) ? 1.0f : -1.0f;
      Vec3 p = vec3_add(n, vec3_add(vec3_scale(u, su), vec3_scale(vv, sv)));
      G3dVertex *o = &v[f * 4 + k];
      o->x = p.x * hx;
      o->y = p.y * hy;
      o->z = p.z * hz;
      o->u = su > 0.0f ? 1.0f : 0.0f;
      o->v = sv > 0.0f ? 1.0f : 0.0f;
      o->color = c;
    }
    for (int k = 0; k < 6; k++)
      idx[f * 6 + k] = (u16)(f * 4 + quad[k]);
  }
  return g3d_mesh_new(v, 24, idx, 36);
}

G3dMesh *g3d_mesh_cube(float size, uint32_t color) {
  return g3d_mesh_box(size, size, size, color);
}

G3dMesh *g3d_mesh_plane(float w, float d, uint32_t color, float repeat) {
  const uint32_t c = g3d_shade(color, vec3(0.0f, 1.0f, 0.0f));
  const float hx = w * 0.5f, hz = d * 0.5f, r = repeat > 0.0f ? repeat : 1.0f;
  const G3dVertex v[4] = {{-hx, 0.0f, -hz, 0.0f, 0.0f, c},
                          {hx, 0.0f, -hz, r, 0.0f, c},
                          {hx, 0.0f, hz, r, r, c},
                          {-hx, 0.0f, hz, 0.0f, r, c}};
  static const u16 idx[6] = {0, 2, 1, 0, 3, 2};
  return g3d_mesh_new(v, 4, idx, 6);
}

G3dMesh *g3d_mesh_sphere(float radius, int seg, uint32_t color) {
  int rings, nv, ni, k = 0;
  G3dVertex *v;
  u16 *idx;
  G3dMesh *m;

  if (seg <= 0)
    seg = 24;
  seg = seg < 8 ? 8 : seg > 64 ? 64 : seg;
  rings = seg / 2;
  nv = (seg + 1) * (rings + 1);
  ni = seg * rings * 6;
  v = malloc((size_t)nv * sizeof(*v));
  idx = malloc((size_t)ni * sizeof(*idx));
  if (!v || !idx) {
    free(v);
    free(idx);
    g3d_fail("out of memory");
    return NULL;
  }
  for (int r = 0; r <= rings; r++) {
    float lat = G3D_PI * (float)r / (float)rings; /* 0 at the top */
    float y = cosf(lat), ring = sinf(lat);
    for (int s = 0; s <= seg; s++) {
      float lon = 2.0f * G3D_PI * (float)s / (float)seg;
      Vec3 n = vec3(ring * sinf(lon), y, ring * cosf(lon));
      G3dVertex *o = &v[r * (seg + 1) + s];
      o->x = n.x * radius;
      o->y = n.y * radius;
      o->z = n.z * radius;
      o->u = (float)s / (float)seg;
      o->v = (float)r / (float)rings;
      o->color = g3d_shade(color, n);
    }
  }
  for (int r = 0; r < rings; r++)
    for (int s = 0; s < seg; s++) {
      u16 a = (u16)(r * (seg + 1) + s), b = (u16)(a + seg + 1);
      idx[k++] = a;
      idx[k++] = b;
      idx[k++] = (u16)(a + 1);
      idx[k++] = (u16)(a + 1);
      idx[k++] = b;
      idx[k++] = (u16)(b + 1);
    }
  m = g3d_mesh_new(v, nv, idx, ni);
  free(v);
  free(idx);
  return m;
}

/* ---- Textures ----------------------------------------------------------- */

static u32 pot(int n) {
  u32 p = 8;
  while (p < (u32)n && p < 1024u)
    p <<= 1;
  return p;
}

/* `src` (sw x sh) to `dst` (dw x dh), 0xAARRGGBB: each texel the average of
 * the source texels it covers (or the one it falls in, when stretching),
 * weighted by alpha so clear texels do not darken their neighbours' edges. */
static void resample(const u32 *src, u32 sw, u32 sh, u32 *dst, u32 dw,
                     u32 dh) {
  for (u32 y = 0; y < dh; y++) {
    u32 y0 = y * sh / dh, y1 = (y + 1u) * sh / dh;
    if (y1 <= y0)
      y1 = y0 + 1u;
    for (u32 x = 0; x < dw; x++) {
      u32 x0 = x * sw / dw, x1 = (x + 1u) * sw / dw, r = 0, g = 0, b = 0,
          a = 0, n = 0;
      if (x1 <= x0)
        x1 = x0 + 1u;
      for (u32 yy = y0; yy < y1; yy++)
        for (u32 xx = x0; xx < x1; xx++) {
          u32 c = src[yy * sw + xx], w = (c >> 24) + 1u;
          r += ((c >> 16) & 0xFFu) * w;
          g += ((c >> 8) & 0xFFu) * w;
          b += (c & 0xFFu) * w;
          a += w;
          n++;
        }
      dst[y * dw + x] = (((a - n) / n) << 24) | ((r / a) << 16) |
                        ((g / a) << 8) | (b / a);
    }
  }
}

/* The PICA200's texel order: 8x8 tiles left to right, top to bottom,
 * Morton order inside each, every texel stored A, B, G, R (as Glb.c). */
static void tile(const u32 *src, u32 w, u32 h, u8 *dst) {
  for (u32 y = 0; y < h; y++)
    for (u32 x = 0; x < w; x++) {
      u32 mo = (x & 1u) | ((y & 1u) << 1) | ((x & 2u) << 1) | ((y & 2u) << 2) |
               ((x & 4u) << 2) | ((y & 4u) << 3);
      u32 t = ((y >> 3) * (w >> 3) + (x >> 3)) * 64u + mo;
      u32 c = src[y * w + x];
      u8 *d = dst + t * 4u;
      d[0] = (u8)(c >> 24);
      d[1] = (u8)c;
      d[2] = (u8)(c >> 8);
      d[3] = (u8)(c >> 16);
    }
}

G3dTexture *g3d_texture_from_image(const GfxImage *img) {
  u32 tw, th, w2, h2, total = 0, levels = 0;
  u32 *lv = NULL, *next = NULL;
  G3dTexture *t;
  u8 *dst;

  if (!img || !img->pixels || img->w <= 0 || img->h <= 0) {
    g3d_fail("no image");
    return NULL;
  }
  tw = pot(img->w);
  th = pot(img->h);
  for (w2 = tw, h2 = th; w2 >= 8u && h2 >= 8u; w2 >>= 1, h2 >>= 1) {
    total += w2 * h2 * 4u;
    levels++;
  }
  t = calloc(1, sizeof(*t));
  if (t)
    t->data = memalign(128, total);
  lv = malloc((size_t)tw * th * 4u);
  next = malloc((size_t)(tw / 2u) * (th / 2u) * 4u + 4u);
  if (!t || !t->data || !lv || !next) {
    if (t)
      free(t->data);
    free(t);
    free(lv);
    free(next);
    g3d_fail("out of memory");
    return NULL;
  }
  resample(img->pixels, (u32)img->w, (u32)img->h, lv, tw, th);
  for (u32 i = 0; i < tw * th; i++)
    if ((lv[i] >> 24) < 250u) {
      t->translucent = true;
      break;
    }
  t->w = (u16)tw;
  t->h = (u16)th;
  t->img_w = (u16)img->w;
  t->img_h = (u16)img->h;
  t->levels = (u8)(levels - 1u);
  t->wrap_s = t->wrap_t = G3D_WRAP_REPEAT;
  t->smooth = true;

  dst = t->data;
  for (w2 = tw, h2 = th; levels--; w2 >>= 1, h2 >>= 1) {
    tile(lv, w2, h2, dst);
    dst += w2 * h2 * 4u;
    if (levels) {
      u32 *s = lv;
      resample(lv, w2, h2, next, w2 / 2u, h2 / 2u);
      lv = next;
      next = s;
    }
  }
  free(lv);
  free(next);
  return t;
}

G3dTexture *g3d_texture_load(const char *path) {
  GfxImage *img = gfx_image_load(path);
  G3dTexture *t;
  if (!img) {
    g3d_fail(gfx_image_error());
    return NULL;
  }
  t = g3d_texture_from_image(img);
  gfx_image_free(img);
  return t;
}

void g3d_texture_free(G3dTexture *t) {
  if (t) {
    free(t->data);
    free(t);
  }
}

void g3d_texture_smooth(G3dTexture *t, bool smooth) {
  if (t)
    t->smooth = smooth;
}

void g3d_texture_repeat(G3dTexture *t, bool repeat) {
  if (t)
    t->wrap_s = t->wrap_t = repeat ? G3D_WRAP_REPEAT : G3D_WRAP_CLAMP;
}

int g3d_texture_width(const G3dTexture *t) { return t ? t->img_w : 0; }
int g3d_texture_height(const G3dTexture *t) { return t ? t->img_h : 0; }

/* ---- Stereo -------------------------------------------------------------- */

static void select_left(void) {
  g_fb_top = VRAM_TOP_BACK;
  g_eye = 0;
}

static void stereo_off(void) {
  select_left();
  if (!g_stereo)
    return;
  gpu_wait_idle();
  stereo_enable(0, STEREO_POS_FIXED);
  g_stereo = false;
}

/* app_present(): the right eye's picture while the top screen is in stereo.
 * A top screen drawn without a 3D frame (a 2D menu) goes back to 2D. */
static u32 present_hook(u32 dirty) {
  select_left();
  if (!g_stereo) {
    g_frame_3d = false;
    return 0;
  }
  if ((dirty & 1u) && !g_frame_3d) {
    stereo_off();
    return 0;
  }
  g_frame_3d = false;
  return (u32)g_right;
}

static void leave(void) { stereo_off(); }

void g3d_stereo(float strength) {
  g_strength = strength < 0.0f ? 0.0f : strength > 2.0f ? 2.0f : strength;
}

bool g3d_stereo_on(void) { return g_stereo; }

int g3d_eye_count(void) { return g_stereo ? 2 : 1; }

void g3d_select_eye(int eye) {
  if (eye == 1 && g_stereo && g_right) {
    g_fb_top = g_right;
    g_eye = 1;
  } else {
    select_left();
  }
  app_dirty(SCREEN_TOP);
}

/* ---- Frames -------------------------------------------------------------- */

bool g3d_init(void) {
  if (g_ready)
    return g_ready > 0;
  if (!app_from_home() || !gpu_alive()) {
    g_ready = -1;
    g3d_fail("3D needs the GPU, which the OS's ARM11 core runs: start the "
             "app from the Home Menu, Files or the Terminal");
    return false;
  }
  g_list_words = LIST_WORDS0;
  g_list = memalign(16, g_list_words * 4u);
  if (!g_list) {
    g3d_fail("out of memory");
    return false; /* tried again next time */
  }
  g_app_g3d_present = present_hook;
  g_app_g3d_off = stereo_off;
  atexit(leave);
  g_ready = 1;
  return true;
}

void g3d_background(uint32_t top, uint32_t bottom) {
  g_bg_top = top & 0xFFFFFFu;
  g_bg_bottom = bottom & 0xFFFFFFu;
}

void g3d_begin(const G3dCamera *cam) {
  Vec3 back, right, up;
  float fov;

  g_began = g3d_init();
  g_ndraw = 0;
  if (cam) {
    g_cam = *cam;
  } else {
    memset(&g_cam, 0, sizeof(g_cam));
    g_cam.position = vec3(0.0f, 0.0f, 5.0f);
  }
  fov = g_cam.fov > 1.0f && g_cam.fov < 170.0f ? g_cam.fov : 55.0f;
  g_tan_half = tanf(G3D_DEG(fov) * 0.5f);
  g_near = g_cam.near_clip > 0.0f ? g_cam.near_clip : 0.1f;
  g_far = g_cam.far_clip > g_near ? g_cam.far_clip : 100.0f;
  if (g_far <= g_near)
    g_far = g_near * 1000.0f;

  back = vec3_sub(g_cam.position, g_cam.target);
  if (vec3_dot(back, back) < 1e-12f)
    back = vec3(0.0f, 0.0f, 1.0f);
  g_focus = g_cam.focus > 0.0f ? g_cam.focus : vec3_length(back);
  if (g_focus < g_near)
    g_focus = g_near;
  back = vec3_normalize(back);
  up = g_cam.up;
  if (vec3_dot(up, up) < 1e-12f)
    up = vec3(0.0f, 1.0f, 0.0f);
  right = vec3_cross(up, back);
  if (vec3_dot(right, right) < 1e-12f) /* looking straight along `up` */
    right = vec3_cross(fabsf(back.z) < 0.9f ? vec3(0, 0, 1) : vec3(1, 0, 0),
                       back);
  right = vec3_normalize(right);
  up = vec3_cross(back, right);

  g_view = mat4_identity();
  {
    const Vec3 rows[3] = {right, up, back};
    for (int r = 0; r < 3; r++) {
      g_view.m[r][0] = rows[r].x;
      g_view.m[r][1] = rows[r].y;
      g_view.m[r][2] = rows[r].z;
      g_view.m[r][3] = -vec3_dot(rows[r], g_cam.position);
    }
  }
}

static Draw *add(void) {
  if (!g_began)
    return NULL;
  if (g_ndraw == g_cap) {
    u32 cap = g_cap ? g_cap * 2u : 64u;
    Draw *d = realloc(g_draw, cap * sizeof(Draw));
    if (!d) {
      g3d_fail("out of memory: too many draws");
      return NULL;
    }
    g_draw = d;
    g_cap = cap;
  }
  return &g_draw[g_ndraw++];
}

void g3d_draw_tinted(const G3dMesh *m, const Mat4 *transform, uint32_t color,
                     int alpha) {
  Draw *d;
  if (!m || !m->base || !(d = add()))
    return;
  d->kind = DRAW_MESH;
  d->mesh = m;
  d->blend = m->blend;
  d->tint = color & 0xFFFFFFu;
  alpha = alpha * m->alpha / 255;
  d->alpha = (u8)(alpha < 0 ? 0 : alpha > 255 ? 255 : alpha);
  d->model = transform ? *transform : mat4_identity();
}

void g3d_draw(const G3dMesh *m, const Mat4 *transform) {
  g3d_draw_tinted(m, transform, 0xFFFFFFu, 255);
}

void g3d_draw_model(const G3dModel *model, const Mat4 *transform) {
  if (!model)
    return;
  for (int i = 0; i < model->nmesh; i++)
    g3d_draw(&model->mesh[i], transform);
}

void g3d_sprite_part(const G3dTexture *t, int sx, int sy, int sw, int sh,
                     float x, float y, float w, float h, int alpha) {
  Draw *d;
  if (!t || !t->img_w || !t->img_h || !(d = add()))
    return;
  d->kind = DRAW_SPRITE;
  d->tex = t;
  d->x = x;
  d->y = y;
  d->w = w;
  d->h = h;
  d->s0 = (float)sx / (float)t->img_w;
  d->s1 = (float)(sx + sw) / (float)t->img_w;
  d->t0 = 1.0f - (float)sy / (float)t->img_h;
  d->t1 = 1.0f - (float)(sy + sh) / (float)t->img_h;
  d->alpha = (u8)(alpha < 0 ? 0 : alpha > 255 ? 255 : alpha);
  d->blend = G3D_ALPHA;
}

void g3d_sprite(const G3dTexture *t, float x, float y, float w, float h) {
  if (t)
    g3d_sprite_part(t, 0, 0, t->img_w, t->img_h, x, y, w, h, 255);
}

bool g3d_project(Vec3 world, float *x, float *y) {
  Vec3 p = mat4_apply(g_view, world);
  float aspect = (float)SCREEN_TOP_WIDTH / (float)SCREEN_HEIGHT;
  if (p.z > -1e-6f)
    return false;
  if (x)
    *x = (1.0f + p.x / (-p.z * g_tan_half * aspect)) * 0.5f *
         (float)SCREEN_TOP_WIDTH;
  if (y)
    *y = (1.0f - p.y / (-p.z * g_tan_half)) * 0.5f * (float)SCREEN_HEIGHT;
  return true;
}

/* ---- Command lists ------------------------------------------------------- */

static void to_p3d(P3dMtx *o, const Mat4 *m) { memcpy(o, m, sizeof(*o)); }

static void colour4(float o[4], u32 rgb) {
  o[0] = (float)((rgb >> 16) & 0xFFu) * (1.0f / 255.0f);
  o[1] = (float)((rgb >> 8) & 0xFFu) * (1.0f / 255.0f);
  o[2] = (float)(rgb & 0xFFu) * (1.0f / 255.0f);
  o[3] = 1.0f;
}

/* Two triangles in screen pixels: (x0, y0) top left, colours top and
 * bottom, texture corners s0, t0 at the top left and s1, t1 bottom right. */
static void quad(P3dList *l, float x0, float y0, float x1, float y1,
                 const float top[4], const float bot[4], float s0, float t0,
                 float s1, float t1) {
  const float a[4] = {x0, y0, 0.0f, 1.0f}, b[4] = {x1, y0, 0.0f, 1.0f},
              c[4] = {x1, y1, 0.0f, 1.0f}, d[4] = {x0, y1, 0.0f, 1.0f};
  const float ua[4] = {s0, t0, 0.0f, 1.0f}, ub[4] = {s1, t0, 0.0f, 1.0f},
              uc[4] = {s1, t1, 0.0f, 1.0f}, ud[4] = {s0, t1, 0.0f, 1.0f};
  p3d_draw_begin(l, P3D_TRIANGLES);
  p3d_vertex3(l, a, ua, top);
  p3d_vertex3(l, b, ub, top);
  p3d_vertex3(l, c, uc, bot);
  p3d_vertex3(l, a, ua, top);
  p3d_vertex3(l, c, uc, bot);
  p3d_vertex3(l, d, ud, bot);
  p3d_draw_end(l);
}

static void bind(P3dList *l, const G3dTexture *t) {
  p3d_texture(l, (u32)t->data, t->w, t->h, t->levels,
              (t->smooth ? P3D_TEX_MAG_LINEAR : 0u) | P3D_TEX_MIN_LINEAR |
                  P3D_TEX_MIP_LINEAR | P3D_TEX_WRAP_S(t->wrap_s) |
                  P3D_TEX_WRAP_T(t->wrap_t));
}

static u32 abgr(u32 rgb, u32 a) {
  return ((rgb >> 16) & 0xFFu) | (rgb & 0xFF00u) | ((rgb & 0xFFu) << 16) |
         (a << 24);
}

static void draw_mesh(P3dList *l, const Draw *d, const Mat4 *vp) {
  const G3dMesh *m = d->mesh;
  const int see_through = d->blend == G3D_ALPHA || d->blend == G3D_ADD;
  P3dMtx mvp;
  Mat4 t = mat4_mul(*vp, d->model);

  if (m->tex) {
    bind(l, m->tex);
    p3d_stage0(l, 1, d->blend == G3D_OPAQUE ? P3D_ALPHA_ONE : P3D_ALPHA_TEXTURE);
  } else {
    p3d_texture_off(l);
    p3d_stage0(l, 0, d->blend == G3D_OPAQUE ? P3D_ALPHA_ONE : P3D_ALPHA_VERTEX);
  }
  p3d_fragment(l, 1, !see_through, d->blend == G3D_CUTOUT ? m->cutoff : -1);
  p3d_stage1_tint(l, abgr(d->tint, see_through ? d->alpha : 255u));
  to_p3d(&mvp, &t);
  p3d_uniform(l, G3D_SHADER_UNIF_MVP, &mvp);
  p3d_buffers(l, (u32)m->base);
  p3d_buffer0(l, 0, sizeof(G3dGpuVtx), 3);
  p3d_draw_elements(l, m->nv * (u32)sizeof(G3dGpuVtx), m->ni);
}

/* Far to near, for the see-through meshes. */
static u32 sort_blended(void) {
  u32 n = 0;
  if (g_order_cap < g_ndraw) {
    u16 *o = realloc(g_order, g_ndraw * sizeof(u16));
    if (!o)
      return 0;
    g_order = o;
    g_order_cap = g_ndraw;
  }
  for (u32 i = 0; i < g_ndraw && i < 65535u; i++) {
    const Draw *d = &g_draw[i];
    u32 j;
    if (d->kind != DRAW_MESH || (d->blend != G3D_ALPHA && d->blend != G3D_ADD))
      continue;
    for (j = n; j > 0 && g_draw[g_order[j - 1]].depth > d->depth; j--)
      g_order[j] = g_order[j - 1];
    g_order[j] = (u16)i;
    n++;
  }
  return n;
}

/* One eye's list: the backdrop, the solid meshes as drawn, the see-through
 * ones far to near, then the sprites. Returns its size in bytes, 0 when it
 * did not fit. */
static u32 build(P3dList *l, float eye, u32 nblend) {
  static const u8 inputs[3] = {P3D_FMT_FLOAT4, P3D_FMT_FLOAT2, P3D_FMT_FLOAT4};
  const float aspect = (float)SCREEN_TOP_WIDTH / (float)SCREEN_HEIGHT;
  P3dMtx proj, ortho;
  Mat4 vp;
  float top[4], bot[4];

  p3d_persp_stereo_tilt(&proj, g_tan_half, aspect, g_near, g_far, eye,
                        g_focus);
  {
    Mat4 pm;
    memcpy(&pm, &proj, sizeof(pm));
    vp = mat4_mul(pm, g_view);
  }
  p3d_ortho_tilt(&ortho, 0.0f, SCREEN_TOP_WIDTH, SCREEN_HEIGHT, 0.0f, 1.0f,
                 -1.0f);

  p3d_begin(l, g_list, g_list_words);
  p3d_target(l);
  p3d_shader(l, &g3d_shader);
  p3d_inputs(l, inputs, 3);
  p3d_vertex_colour(l);

  if (g_bg_top != g_bg_bottom) {
    colour4(top, g_bg_top);
    colour4(bot, g_bg_bottom);
    p3d_depth(l, 0);
    p3d_texture_off(l);
    p3d_stage0(l, 0, P3D_ALPHA_ONE);
    p3d_uniform(l, G3D_SHADER_UNIF_MVP, &ortho);
    quad(l, 0.0f, 0.0f, SCREEN_TOP_WIDTH, SCREEN_HEIGHT, top, bot, 0.0f, 0.0f,
         0.0f, 0.0f);
  }

  p3d_depth(l, 1);
  for (u32 i = 0; i < g_ndraw; i++)
    if (g_draw[i].kind == DRAW_MESH &&
        (g_draw[i].blend == G3D_OPAQUE || g_draw[i].blend == G3D_CUTOUT))
      draw_mesh(l, &g_draw[i], &vp);
  for (u32 k = 0; k < nblend; k++) {
    const Draw *d = &g_draw[g_order[k]];
    p3d_blend(l, d->blend == G3D_ADD);
    draw_mesh(l, d, &vp);
  }
  p3d_blend(l, 0);

  for (u32 i = 0; i < g_ndraw; i++) {
    const Draw *d = &g_draw[i];
    float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (d->kind != DRAW_SPRITE)
      continue;
    p3d_uniform(l, G3D_SHADER_UNIF_MVP, &ortho);
    p3d_fragment(l, 0, 0, -1);
    bind(l, d->tex);
    p3d_stage0(l, 1, P3D_ALPHA_TEXTURE);
    p3d_stage1_tint(l, abgr(0xFFFFFFu, d->alpha));
    quad(l, d->x, d->y, d->x + d->w, d->y + d->h, white, white, d->s0, d->t0,
         d->s1, d->t1);
  }

  p3d_flush(l);
  return p3d_end(l);
}

static bool run_eye(float eye, u32 nblend, u32 dst) {
  P3dList l;
  u32 bytes;
  u32 clear = ((g_bg_bottom & 0xFFFFFFu) << 8) | 0xFFu; /* 0xRRGGBBAA */

  for (;;) {
    bytes = build(&l, eye, nblend);
    if (bytes)
      break;
    if (g_list_words >= LIST_WORDS_MAX) {
      g3d_fail("too much to draw in one frame");
      return false;
    }
    free(g_list);
    g_list_words *= 2u;
    g_list = memalign(16, g_list_words * 4u);
    if (!g_list) {
      g_list_words = LIST_WORDS0;
      g_list = memalign(16, g_list_words * 4u);
      g3d_fail("out of memory for the GPU's command list");
      return false;
    }
  }
  /* The GPU reads the list, the meshes and textures from memory and writes
   * `dst`: nothing may stay in the data cache, either unwritten or to be
   * read instead of the new frame. */
  os_cache_sync();
  if (!gpu_p3d((u32)g_list, bytes, dst, clear)) {
    u32 stereo, writes, state, runs, waits, stat;
    gpu_3d_info(&stereo, &writes, &state, &runs, &waits, &stat);
    g3d_fail(state == GPU_P3D_CLEAR_TIMEOUT  ? "the GPU's clear timed out"
             : state == GPU_P3D_LIST_TIMEOUT ? "the GPU never finished the frame"
             : state == GPU_P3D_COPY_TIMEOUT ? "the copy to the screen timed out"
                                             : "the GPU did not answer");
    return false;
  }
  return true;
}

bool g3d_end(void) {
  int level = 0, tris = 0;
  u32 nblend, t0;
  bool want, ok;

  if (!g_began)
    return false;
  g_began = false;

  for (u32 i = 0; i < g_ndraw; i++) {
    Draw *d = &g_draw[i];
    if (d->kind == DRAW_MESH) {
      Vec3 c = mat4_apply(d->model, d->mesh->centre);
      d->depth = g_view.m[2][0] * c.x + g_view.m[2][1] * c.y +
                 g_view.m[2][2] * c.z + g_view.m[2][3];
      tris += (int)(d->mesh->ni / 3u);
    }
  }
  nblend = sort_blended();

  /* The 3D slider, read once a frame. */
  if (g_strength > 0.0f && stereo_capable())
    level = stereo_slider(stereo_slider_raw());
  want = level > 0;
  if (want && !g_right) {
    g_right = memalign(16, TOP_FB_SIZE);
    if (!g_right)
      want = false;
  }
  if (want != g_stereo) {
    if (want) {
      gpu_wait_idle();
      if (stereo_enable(1, STEREO_POS_FIXED))
        g_stereo = true;
    } else {
      stereo_off();
    }
  }

  select_left();
  t0 = (u32)sys_micros();
  {
    u32 left = (u32)gfx_framebuffer(SCREEN_TOP); /* once its present is done */
    if (g_stereo) {
      float eye = g_strength * EYE_FRAC * g_focus * 0.5f * (float)level / 256.0f;
      ok = run_eye(-eye, nblend, left) && run_eye(eye, nblend, (u32)g_right);
    } else {
      ok = run_eye(0.0f, nblend, left);
    }
  }
  g_stat_us = (int)((u32)sys_micros() - t0);
  g_stat_draws = (int)g_ndraw;
  g_stat_tris = tris;
  g_frame_3d = ok;
  app_dirty(SCREEN_TOP);
  return ok;
}

void g3d_stats(int *draws, int *triangles, int *gpu_us) {
  if (draws)
    *draws = g_stat_draws;
  if (triangles)
    *triangles = g_stat_tris;
  if (gpu_us)
    *gpu_us = g_stat_us;
}
