/* 3D for apps (aurora_3d.h): maths, meshes, shapes, textures, render
 * targets, the camera, lighting, culling and stereoscopic 3D, drawn by the
 * PICA200 through the OS's own GPU path. Models and animation are in
 * app_g3d_model.c, glTF in app_g3d_gltf.c, collision in app_g3d_world.c.
 *
 * Each g3d_end() turns the frame's draw calls into a PICA200 command list
 * with src/os/P3d9.c and has the ARM11 core run it (gpu_p3d() in Gpu9.c):
 * clear, draw, copy out in the framebuffer layout, into the SDK's top-screen
 * backbuffer. With the 3D slider up it does that once for each eye, the right
 * eye's into a buffer of its own, and app_present() (app_gfx.c) shows both
 * with the bottom screen at one blank. A frame begun with g3d_begin_target()
 * is drawn into a texture instead. The setup follows the OS's 3D Model
 * screen (src/os/Model3D.c), the Home Menu's banners (src/os/Banner.c) and
 * the 3D PlayTest's render.c: the same state, and the same shader program,
 * plus a lit one (app_g3d_shader.h). See docs/stereo3d.md for P3D and
 * stereo, and sdk/README.md, "3D". */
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

enum { DRAW_MESH };

/* What the open frame is: 3D (meshes, then any 2D on top), or 2D only, on
 * a screen or a target. */
enum { MODE_3D, MODE_2D };

typedef struct {
  u8 kind;
  u8 blend;
  u8 alpha;
  u8 visible;          /* inside the view, worked out in g3d_end() */
  u8 mirror;           /* the transform turns windings round */
  u32 tint;            /* 0xRRGGBB */
  const G3dMesh *mesh;
  const G3dTexture *tex;
  float depth;         /* the centre's view z: more negative is farther */
  Mat4 model;
  float nm[3][4];      /* lit meshes: the normal matrix's rows */
} Draw;

static const char *g_err = "";
static int g_ready;        /* 0 not tried, 1 ready, -1 no GPU */
static u32 *g_list;
static u32 g_list_words;
static u8 *g_right;        /* the right eye's picture, 400x240 RGB8 */
static u8 *g_scratch;      /* where a target frame's screen copy goes */
static Draw *g_draw;
static u32 g_ndraw, g_cap;
static u16 *g_order;
static u32 g_order_cap;
static bool g_began;
static G3dTexture *g_target; /* the frame goes here, not to the screen */
static int g_mode;           /* MODE_3D or MODE_2D */
static Screen g_screen2d;    /* a 2D frame's screen */
static u32 g_bg2d;           /* g2d_background() */
static const G2dBatch *g_batch; /* the frame's 2D, from app_g2d_prepare() */
static u32 g_nbatch, g_arena;

static G3dCamera g_cam;
static Mat4 g_view;
static float g_tan_half, g_near, g_far, g_focus, g_aspect;

static u32 g_bg_top = 0x1A2238u, g_bg_bottom = 0x0A0C14u;
static Vec3 g_light_dir = {0.4f, 0.75f, 0.53f}; /* normalised on use */
static bool g_light_norm;
static float g_light_col[3] = {0.6f, 0.6f, 0.6f};
static float g_ambient[3] = {0.4f, 0.4f, 0.4f};
static float g_strength = 1.0f;
static int g_debug_view; /* 0, or a step of the lighting shown as colour */

static bool g_stereo;      /* the top screen is in stereo mode */
static bool g_frame_3d;    /* g3d_end() drew since the last present */
static int g_eye;

static int g_stat_draws, g_stat_tris, g_stat_us, g_stat_culled;

/* Back faces are counter-clockwise on screen from behind: the PICA200's
 * "back, counter-clockwise front" mode, as citro3d calls it (with the same
 * tilted projections). If a console shows the inside of closed shapes
 * instead of the outside, this is the value to change (to
 * P3D_CULL_FRONT_CCW). */
#define G3D_CULL_BACK P3D_CULL_BACK_CCW
#define G3D_CULL_FRONT P3D_CULL_FRONT_CCW
/* Render targets: whether the projection is turned upside down so a target
 * reads with its top at texture coordinate v = 0 (as images do). Worked out
 * from the screen's own layout, not yet seen on a console: if targets come
 * out upside down there, set it to 1. */
#define G3D_TARGET_FLIP_Y 0

void g3d_fail(const char *why) { g_err = why; }

const char *g3d_error(void) { return g_err; }

/* ---- Light -------------------------------------------------------------- */

static void light_norm(void) {
  if (!g_light_norm) {
    g_light_dir = vec3_normalize(g_light_dir);
    g_light_norm = true;
  }
}

void g3d_light(Vec3 towards, float ambient) {
  float a = ambient < 0.0f ? 0.0f : ambient > 1.0f ? 1.0f : ambient;
  g_light_dir = vec3_normalize(towards);
  g_light_norm = true;
  for (int i = 0; i < 3; i++) {
    g_ambient[i] = a;
    g_light_col[i] = 1.0f - a;
  }
}

void g3d_light_color(uint32_t light, uint32_t ambient) {
  for (int i = 0; i < 3; i++) {
    int sh = 16 - 8 * i;
    g_light_col[i] = (float)((light >> sh) & 0xFFu) * (1.0f / 255.0f);
    g_ambient[i] = (float)((ambient >> sh) & 0xFFu) * (1.0f / 255.0f);
  }
}

void g3d_debug_view(int view) {
  g_debug_view = view >= 1 && view <= 4 ? view : 0;
}

uint32_t g3d_shade(uint32_t color, Vec3 normal) {
  float d;
  u32 out = 0;
  light_norm();
  d = vec3_dot(vec3_normalize(normal), g_light_dir);
  if (d < 0.0f)
    d = 0.0f;
  for (int i = 0; i < 3; i++) {
    int sh = 16 - 8 * i;
    float l = g_ambient[i] + g_light_col[i] * d;
    int v = (int)((float)((color >> sh) & 0xFFu) * l + 0.5f);
    out |= (u32)(v > 255 ? 255 : v) << sh;
  }
  return out;
}

/* ---- Colour ------------------------------------------------------------- */

static float srgb_tab[257];
static bool srgb_ready;

float g3d_srgb(float l) {
  float f;
  int i;
  if (!srgb_ready) {
    for (i = 0; i <= 256; i++) {
      float x = (float)i / 256.0f;
      srgb_tab[i] = x <= 0.0031308f ? 12.92f * x
                                    : 1.055f * powf(x, 1.0f / 2.4f) - 0.055f;
    }
    srgb_ready = true;
  }
  if (l <= 0.0f)
    return 0.0f;
  if (l >= 1.0f)
    return 1.0f;
  f = l * 256.0f;
  i = (int)f;
  f -= (float)i;
  return srgb_tab[i] + (srgb_tab[i + 1] - srgb_tab[i]) * f;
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

/* The bounding box's centre, and the sphere about it holding every vertex;
 * whether there are normals to light with. */
void g3d_mesh_done(G3dMesh *m) {
  Vec3 lo = vec3(1e30f, 1e30f, 1e30f), hi = vec3(-1e30f, -1e30f, -1e30f);
  float r2 = 0.0f;
  bool normals = false;
  for (u32 i = 0; i < m->nv; i++) {
    const float *p = m->vtx[i].pos, *n = m->vtx[i].nrm;
    lo = vec3(fminf(lo.x, p[0]), fminf(lo.y, p[1]), fminf(lo.z, p[2]));
    hi = vec3(fmaxf(hi.x, p[0]), fmaxf(hi.y, p[1]), fmaxf(hi.z, p[2]));
    if (n[0] != 0.0f || n[1] != 0.0f || n[2] != 0.0f)
      normals = true;
  }
  m->centre = vec3_scale(vec3_add(lo, hi), 0.5f);
  for (u32 i = 0; i < m->nv; i++) {
    Vec3 d = vec3_sub(vec3(m->vtx[i].pos[0], m->vtx[i].pos[1],
                           m->vtx[i].pos[2]), m->centre);
    float l = vec3_dot(d, d);
    if (l > r2)
      r2 = l;
  }
  m->radius = sqrtf(r2) * 1.001f + 1e-4f;
  m->lit = normals;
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
  o->nrm[0] = v->nx;
  o->nrm[1] = v->ny;
  o->nrm[2] = v->nz;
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
  bool lit;
  if (!m || !v || first < 0 || count < 0 || (u32)first + (u32)count > m->nv) {
    g3d_fail("those vertices are not in the mesh");
    return false;
  }
  for (int i = 0; i < count; i++)
    put_vertex(&m->vtx[first + i], &v[i]);
  lit = m->lit;
  g3d_mesh_done(m);
  m->lit = m->lit && lit; /* keep g3d_mesh_lighting(m, false) */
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

void g3d_mesh_cull(G3dMesh *m, bool cull) {
  if (m)
    m->cull = cull;
}

void g3d_mesh_lighting(G3dMesh *m, bool lit) {
  bool normals = false;
  if (!m)
    return;
  for (u32 i = 0; i < m->nv && !normals; i++)
    normals = m->vtx[i].nrm[0] != 0.0f || m->vtx[i].nrm[1] != 0.0f ||
              m->vtx[i].nrm[2] != 0.0f;
  m->lit = lit && normals;
}

/* ---- Shapes ------------------------------------------------------------- */

static G3dMesh *shape(const G3dVertex *v, int nv, const u16 *idx, int ni) {
  G3dMesh *m = g3d_mesh_new(v, nv, idx, ni);
  if (m)
    m->cull = true;
  return m;
}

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
  /* Corners top left, top right, bottom right, bottom left, as seen from
   * outside: counter-clockwise is top left, bottom left, bottom right. */
  static const u8 quad[6] = {0, 3, 2, 0, 2, 1};
  G3dVertex v[24];
  u16 idx[36];
  float hx = w * 0.5f, hy = h * 0.5f, hz = d * 0.5f;

  for (int f = 0; f < 6; f++) {
    Vec3 n = vec3(face[f][0][0], face[f][0][1], face[f][0][2]);
    Vec3 u = vec3(face[f][1][0], face[f][1][1], face[f][1][2]);
    Vec3 vv = vec3(face[f][2][0], face[f][2][1], face[f][2][2]);
    for (int k = 0; k < 4; k++) {
      float su = (k == 1 || k == 2) ? 1.0f : -1.0f;
      float sv = (k >= 2) ? 1.0f : -1.0f;
      Vec3 p = vec3_add(n, vec3_add(vec3_scale(u, su), vec3_scale(vv, sv)));
      G3dVertex *o = &v[f * 4 + k];
      o->x = p.x * hx;
      o->y = p.y * hy;
      o->z = p.z * hz;
      o->u = su > 0.0f ? 1.0f : 0.0f;
      o->v = sv > 0.0f ? 1.0f : 0.0f;
      o->color = color;
      o->nx = n.x;
      o->ny = n.y;
      o->nz = n.z;
    }
    for (int k = 0; k < 6; k++)
      idx[f * 6 + k] = (u16)(f * 4 + quad[k]);
  }
  return shape(v, 24, idx, 36);
}

G3dMesh *g3d_mesh_cube(float size, uint32_t color) {
  return g3d_mesh_box(size, size, size, color);
}

G3dMesh *g3d_mesh_plane(float w, float d, uint32_t color, float repeat) {
  const float hx = w * 0.5f, hz = d * 0.5f, r = repeat > 0.0f ? repeat : 1.0f;
  const G3dVertex v[4] = {{-hx, 0.0f, -hz, 0.0f, 0.0f, color, 0, 1, 0},
                          {hx, 0.0f, -hz, r, 0.0f, color, 0, 1, 0},
                          {hx, 0.0f, hz, r, r, color, 0, 1, 0},
                          {-hx, 0.0f, hz, 0.0f, r, color, 0, 1, 0}};
  static const u16 idx[6] = {0, 2, 1, 0, 3, 2};
  return shape(v, 4, idx, 6);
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
      o->color = color;
      o->nx = n.x;
      o->ny = n.y;
      o->nz = n.z;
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
  m = shape(v, nv, idx, ni);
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

/* A texture from w x h pixels, 0xAARRGGBB: stretched to powers of two
 * (3D), or with `pad` placed at the top left of them, the rest clear (2D:
 * every pixel kept as it is). Mipmaps down to 8 x 8 either way. */
static G3dTexture *from_argb(const u32 *src, int iw, int ih, bool pad) {
  u32 tw, th, w2, h2, total = 0, levels = 0;
  u32 *lv = NULL, *next = NULL;
  G3dTexture *t;
  u8 *dst;

  if (!src || iw <= 0 || ih <= 0) {
    g3d_fail("no image");
    return NULL;
  }
  tw = pot(iw);
  th = pot(ih);
  if (pad && ((u32)iw > tw || (u32)ih > th)) {
    g3d_fail("an image for 2D is at most 1024 x 1024 pixels");
    return NULL;
  }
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
  if (pad) {
    memset(lv, 0, (size_t)tw * th * 4u);
    for (int y = 0; y < ih; y++)
      memcpy(lv + (u32)y * tw, src + (u32)y * (u32)iw, (size_t)iw * 4u);
  } else {
    resample(src, (u32)iw, (u32)ih, lv, tw, th);
  }
  for (u32 i = 0; i < tw * th; i++)
    if ((lv[i] >> 24) < 250u) {
      t->translucent = true;
      break;
    }
  t->w = (u16)tw;
  t->h = (u16)th;
  t->img_w = (u16)iw;
  t->img_h = (u16)ih;
  t->levels = (u8)(levels - 1u);
  t->wrap_s = t->wrap_t = pad ? G3D_WRAP_CLAMP : G3D_WRAP_REPEAT;
  t->smooth = !pad; /* 2D: sharp pixels */
  t->padded = pad;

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

G3dTexture *g3d_texture_from_image(const GfxImage *img) {
  return img ? from_argb(img->pixels, img->w, img->h, false)
             : from_argb(NULL, 0, 0, false);
}

G3dTexture *g2d_texture_from_image(const GfxImage *img) {
  return img ? from_argb(img->pixels, img->w, img->h, true)
             : from_argb(NULL, 0, 0, true);
}

G3dTexture *app_g3d_texture_padded(const u32 *argb, int w, int h) {
  return from_argb(argb, w, h, true);
}

G3dTexture *g3d_texture_from_tiled(const u8 *data, u32 bytes, u32 w, u32 h,
                                   u32 img_w, u32 img_h, u32 levels) {
  u32 need = 0, w2 = w, h2 = h;
  G3dTexture *t;
  if (w < 8u || h < 8u || w > 1024u || h > 1024u || (w & (w - 1u)) ||
      (h & (h - 1u))) {
    g3d_fail("a texture's size is not a power of two from 8 to 1024");
    return NULL;
  }
  for (u32 i = 0; i <= levels; i++, w2 >>= 1, h2 >>= 1) {
    if (w2 < 8u || h2 < 8u) {
      g3d_fail("a texture has too many mipmaps");
      return NULL;
    }
    need += w2 * h2 * 4u;
  }
  if (bytes < need) {
    g3d_fail("a texture is cut short");
    return NULL;
  }
  t = calloc(1, sizeof(*t));
  if (t)
    t->data = memalign(128, need);
  if (!t || !t->data) {
    free(t);
    g3d_fail("out of memory");
    return NULL;
  }
  memcpy(t->data, data, need);
  t->w = (u16)w;
  t->h = (u16)h;
  t->img_w = (u16)img_w;
  t->img_h = (u16)img_h;
  t->levels = (u8)levels;
  t->wrap_s = t->wrap_t = G3D_WRAP_REPEAT;
  t->smooth = true;
  for (u32 i = 0; i < w * h; i++)
    if (t->data[i * 4u] < 250u) {
      t->translucent = true;
      break;
    }
  return t;
}

static u32 get32(const u8 *p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

/* A .g3t file (sdk/g3dconv.py): "G3DT", version 1, then the texture as a
 * .g3d file stores one (app_g3d_model.c): u16 w, h, image w, h; u8 levels,
 * wrap (bit 0 across, bit 1 down), flags (bit 0 smooth, bit 1 padded: the
 * image at the top left, unstretched, as g2d_texture_load() makes it), 0;
 * u32 bytes; the tiled levels. */
static G3dTexture *load_g3t(const u8 *d, size_t n) {
  G3dTexture *t;
  u32 bytes;
  if (n < 28 || get32(d + 4) != 1u) {
    g3d_fail("not a .g3t file this SDK reads");
    return NULL;
  }
  bytes = get32(d + 20);
  if (bytes > n - 24u) {
    g3d_fail("the .g3t file is cut short");
    return NULL;
  }
  t = g3d_texture_from_tiled(d + 24, bytes, d[8] | (d[9] << 8),
                             d[10] | (d[11] << 8), d[12] | (d[13] << 8),
                             d[14] | (d[15] << 8), d[16]);
  if (t) {
    t->wrap_s = (d[17] & 1u) ? G3D_WRAP_REPEAT : G3D_WRAP_CLAMP;
    t->wrap_t = (d[17] & 2u) ? G3D_WRAP_REPEAT : G3D_WRAP_CLAMP;
    t->smooth = (d[18] & 1u) != 0;
    t->padded = (d[18] & 2u) != 0;
  }
  return t;
}

static G3dTexture *texture_load(const char *path, bool pad) {
  GfxImage *img;
  G3dTexture *t;
  size_t n = 0;
  u8 *d = path ? fs_read_file(path, &n) : NULL;

  if (d && n >= 4 && !memcmp(d, "G3DT", 4)) {
    t = load_g3t(d, n);
    free(d);
    return t;
  }
  free(d);
  img = gfx_image_load(path);
  if (!img) {
    g3d_fail(gfx_image_error());
    return NULL;
  }
  t = from_argb(img->pixels, img->w, img->h, pad);
  gfx_image_free(img);
  return t;
}

G3dTexture *g3d_texture_load(const char *path) { return texture_load(path, false); }
G3dTexture *g2d_texture_load(const char *path) { return texture_load(path, true); }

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

/* The P3D op clears GPU_P3D_DEPTH, which is 240 x 400 x 4 bytes: a target
 * shares it, so it holds at most that many pixels (and a power of two). */
G3dTexture *g3d_target_new(int w, int h) {
  G3dTexture *t;
  if (w < 8 || h < 8 || w > 512 || h > 512 || (w & (w - 1)) ||
      (h & (h - 1)) || w * h > 65536) {
    g3d_fail("a target's sides are powers of two from 8 to 512, at most "
             "65,536 pixels");
    return NULL;
  }
  t = calloc(1, sizeof(*t));
  if (t)
    t->data = memalign(128, (size_t)w * (size_t)h * 4u);
  if (!t || !t->data) {
    free(t);
    g3d_fail("out of memory");
    return NULL;
  }
  memset(t->data, 0, (size_t)w * (size_t)h * 4u);
  t->w = t->img_w = (u16)w;
  t->h = t->img_h = (u16)h;
  t->wrap_s = t->wrap_t = G3D_WRAP_CLAMP;
  t->smooth = true;
  t->target = true;
  return t;
}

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

static void begin(G3dTexture *target, const G3dCamera *cam) {
  Vec3 back, right, up;
  float fov;

  g_began = g3d_init(); /* a frame never ended is dropped */
  g_ndraw = 0;
  g_mode = MODE_3D;
  app_g2d_reset();
  g_target = target && target->target ? target : NULL;
  if (target && !g_target) {
    g3d_fail("that texture is not a target (g3d_target_new())");
    g_began = false;
  }
  g_aspect = g_target ? (float)g_target->w / (float)g_target->h
                      : (float)SCREEN_TOP_WIDTH / (float)SCREEN_HEIGHT;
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

void g3d_begin(const G3dCamera *cam) { begin(NULL, cam); }

void g3d_begin_target(G3dTexture *target, const G3dCamera *cam) {
  if (!target) {
    g3d_fail("no target");
    g_began = false;
    return;
  }
  begin(target, cam);
}

static Draw *add(void) {
  if (!g_began)
    return NULL;
  if (g_mode == MODE_2D) {
    g3d_fail("a 2D frame draws no meshes: use g3d_begin() for 3D");
    return NULL;
  }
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
  d->tex = m->tex;
  d->blend = m->blend;
  d->tint = color & 0xFFFFFFu;
  alpha = alpha * m->alpha / 255;
  d->alpha = (u8)(alpha < 0 ? 0 : alpha > 255 ? 255 : alpha);
  d->model = transform ? *transform : mat4_identity();
  if (g_target && m->tex == g_target) {
    g3d_fail("a target cannot be drawn with while drawing into it");
    d->tex = NULL;
  }
}

void g3d_draw(const G3dMesh *m, const Mat4 *transform) {
  g3d_draw_tinted(m, transform, 0xFFFFFFu, 255);
}

void g3d_sprite_part(const G3dTexture *t, int sx, int sy, int sw, int sh,
                     float x, float y, float w, float h, int alpha) {
  if (!g_began)
    return;
  app_g2d_screen_quad(t, (float)sx, (float)sy, (float)sw, (float)sh, x, y, w,
                      h, alpha);
}

void g3d_sprite(const G3dTexture *t, float x, float y, float w, float h) {
  if (t)
    g3d_sprite_part(t, 0, 0, t->img_w, t->img_h, x, y, w, h, 255);
}

bool app_g3d_frame(float *w, float *h, const G3dTexture **target) {
  if (w)
    *w = g_target ? (float)g_target->w
         : (g_mode == MODE_2D && g_screen2d == SCREEN_BOTTOM)
             ? (float)SCREEN_BOTTOM_WIDTH
             : (float)SCREEN_TOP_WIDTH;
  if (h)
    *h = g_target ? (float)g_target->h : (float)SCREEN_HEIGHT;
  if (target)
    *target = g_target;
  return g_began;
}

bool g3d_project(Vec3 world, float *x, float *y) {
  Vec3 p = mat4_apply(g_view, world);
  float sw = g_target ? g_target->w : (float)SCREEN_TOP_WIDTH;
  float sh = g_target ? g_target->h : (float)SCREEN_HEIGHT;
  if (p.z > -1e-6f)
    return false;
  if (x)
    *x = (1.0f + p.x / (-p.z * g_tan_half * g_aspect)) * 0.5f * sw;
  if (y)
    *y = (1.0f - p.y / (-p.z * g_tan_half)) * 0.5f * sh;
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

/* Two triangles in pixels: (x0, y0) top left, colours top and bottom,
 * texture corners s0, t0 at the top left and s1, t1 bottom right. */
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
                  (t->levels ? P3D_TEX_MIP_LINEAR : 0u) |
                  P3D_TEX_WRAP_S(t->wrap_s) | P3D_TEX_WRAP_T(t->wrap_t));
}

static u32 abgr(u32 rgb, u32 a) {
  return ((rgb >> 16) & 0xFFu) | (rgb & 0xFF00u) | ((rgb & 0xFFu) << 16) |
         (a << 24);
}

/* Inputs for vertex buffers (four, as G3dGpuVtx) and for immediate
 * vertices (three: the backdrop and sprites send no normal). */
static void inputs(P3dList *l, int n) {
  static const u8 fmt[4] = {P3D_FMT_FLOAT4, P3D_FMT_FLOAT2, P3D_FMT_FLOAT4,
                            P3D_FMT_FLOAT3};
  p3d_inputs(l, fmt, (u32)n);
}

typedef struct {
  int inputs;   /* 3 or 4, as last set */
  int lit;      /* -1 unknown, else the entry point running */
  int cull;     /* -1 unknown, else the mode set */
  u32 back;     /* the cull mode that drops back faces in this frame */
} State;

static void draw_mesh(P3dList *l, State *st, const Draw *d, const Mat4 *vp) {
  const G3dMesh *m = d->mesh;
  const int see_through = d->blend == G3D_ALPHA || d->blend == G3D_ADD;
  const int lit = m->lit ? 1 : 0;
  const int entry = !lit           ? (int)G3D_SHADER_MAIN
                    : g_debug_view ? (int)G3D_SHADER_DEBUG_MAIN(g_debug_view)
                                   : (int)G3D_SHADER_LIT_MAIN;
  const int back = d->mirror ? (int)(st->back ^ 3u) : (int)st->back;
  const int cull = m->cull ? back : P3D_CULL_NONE;
  P3dMtx mvp;
  Mat4 t = mat4_mul(*vp, d->model);

  if (st->inputs != 4) {
    inputs(l, 4);
    st->inputs = 4;
  }
  if (st->lit != entry) {
    p3d_entry(l, (u32)entry);
    st->lit = entry;
  }
  if (st->cull != cull) {
    p3d_cull(l, (u32)cull);
    st->cull = cull;
  }
  if (d->tex) {
    bind(l, d->tex);
    p3d_stage0(l, 1, d->blend == G3D_OPAQUE ? P3D_ALPHA_ONE : P3D_ALPHA_TEXTURE);
  } else {
    p3d_texture_off(l);
    p3d_stage0(l, 0, d->blend == G3D_OPAQUE ? P3D_ALPHA_ONE : P3D_ALPHA_VERTEX);
  }
  p3d_fragment(l, 1, !see_through, d->blend == G3D_CUTOUT ? m->cutoff : -1);
  p3d_stage1_tint(l, abgr(d->tint, see_through ? d->alpha : 255u));
  to_p3d(&mvp, &t);
  p3d_uniform(l, G3D_SHADER_UNIF_MVP, &mvp);
  if (lit)
    for (int r = 0; r < 3; r++)
      p3d_uniform_vec(l, G3D_SHADER_UNIF_NRM + (u32)r, d->nm[r]);
  p3d_buffers(l, (u32)m->base);
  p3d_buffer0(l, 0, sizeof(G3dGpuVtx), 4);
  p3d_draw_elements(l, m->nv * (u32)sizeof(G3dGpuVtx), m->ni);
}

/* Far to near, for the see-through meshes in view. */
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
    if (d->kind != DRAW_MESH || !d->visible ||
        (d->blend != G3D_ALPHA && d->blend != G3D_ADD))
      continue;
    for (j = n; j > 0 && g_draw[g_order[j - 1]].depth > d->depth; j--)
      g_order[j] = g_order[j - 1];
    g_order[j] = (u16)i;
    n++;
  }
  return n;
}

/* The projection for the frame: the top screen's (turned a quarter, with
 * the eye's offset), or a target's, upright. */
static Mat4 projection(float eye) {
  Mat4 m;
  if (!g_target) {
    P3dMtx p;
    p3d_persp_stereo_tilt(&p, g_tan_half, g_aspect, g_near, g_far, eye,
                          g_focus);
    memcpy(&m, &p, sizeof(m));
    return m;
  }
  memset(&m, 0, sizeof(m));
  m.m[0][0] = 1.0f / (g_tan_half * g_aspect);
  m.m[1][1] = (G3D_TARGET_FLIP_Y ? -1.0f : 1.0f) / g_tan_half;
  m.m[2][2] = g_near / (g_near - g_far);
  m.m[2][3] = g_near * g_far / (g_near - g_far);
  m.m[3][2] = -1.0f;
  return m;
}

/* Pixels, (0, 0) at the top left, for the backdrop and the sprites. */
static void pixels(P3dMtx *o) {
  if (!g_target) {
    p3d_ortho_tilt(o, 0.0f, SCREEN_TOP_WIDTH, SCREEN_HEIGHT, 0.0f, 1.0f,
                   -1.0f);
    return;
  }
  memset(o, 0, sizeof(*o));
  o->m[0][0] = 2.0f / (float)g_target->w;
  o->m[0][3] = -1.0f;
  o->m[1][1] = (G3D_TARGET_FLIP_Y ? 2.0f : -2.0f) / (float)g_target->h;
  o->m[1][3] = G3D_TARGET_FLIP_Y ? -1.0f : 1.0f;
  o->m[2][2] = -0.5f; /* as p3d_ortho_tilt() with near 1, far -1 */
  o->m[2][3] = -0.5f;
  o->m[3][3] = 1.0f;
}

/* One eye's list (or a target's): the backdrop, the solid meshes as drawn,
 * the see-through ones far to near, then the sprites. Returns its size in
 * bytes, 0 when it did not fit. */
static u32 build(P3dList *l, float eye, u32 nblend) {
  const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  P3dMtx ortho;
  Mat4 vp;
  float top[4], bot[4], v[4];
  State st = {3, 0, -1, G3D_CULL_BACK};

  if (g_target && G3D_TARGET_FLIP_Y)
    st.back = G3D_CULL_FRONT; /* the flip turns windings round */
  vp = mat4_mul(projection(eye), g_view);
  pixels(&ortho);

  p3d_begin(l, g_list, g_list_words);
  if (g_target)
    p3d_target_at(l, (u32)g_target->data, GPU_P3D_DEPTH, g_target->w,
                  g_target->h);
  else
    p3d_target(l);
  p3d_shader(l, &g3d_shader);
  inputs(l, 3);
  p3d_vertex_colour(l);

  /* The light, for the lit program. */
  light_norm();
  v[0] = g_light_dir.x, v[1] = g_light_dir.y, v[2] = g_light_dir.z, v[3] = 0;
  p3d_uniform_vec(l, G3D_SHADER_UNIF_LIGHT_DIR, v);
  v[0] = g_light_col[0], v[1] = g_light_col[1], v[2] = g_light_col[2];
  p3d_uniform_vec(l, G3D_SHADER_UNIF_LIGHT_COL, v);
  v[0] = g_ambient[0], v[1] = g_ambient[1], v[2] = g_ambient[2];
  p3d_uniform_vec(l, G3D_SHADER_UNIF_AMBIENT, v);
  p3d_uniform_vec(l, G3D_SHADER_UNIF_ZERO, zero);

  if (g_mode == MODE_3D && g_bg_top != g_bg_bottom) {
    float w = g_target ? g_target->w : (float)SCREEN_TOP_WIDTH;
    float h = g_target ? g_target->h : (float)SCREEN_HEIGHT;
    colour4(top, g_bg_top);
    colour4(bot, g_bg_bottom);
    p3d_depth(l, 0);
    p3d_texture_off(l);
    p3d_stage0(l, 0, P3D_ALPHA_ONE);
    p3d_uniform(l, G3D_SHADER_UNIF_MVP, &ortho);
    quad(l, 0.0f, 0.0f, w, h, top, bot, 0.0f, 0.0f, 0.0f, 0.0f);
  }

  p3d_depth(l, 1); /* also sets culling off */
  st.cull = P3D_CULL_NONE;
  for (u32 i = 0; i < g_ndraw; i++)
    if (g_draw[i].kind == DRAW_MESH && g_draw[i].visible &&
        (g_draw[i].blend == G3D_OPAQUE || g_draw[i].blend == G3D_CUTOUT))
      draw_mesh(l, &st, &g_draw[i], &vp);
  for (u32 k = 0; k < nblend; k++) {
    const Draw *d = &g_draw[g_order[k]];
    p3d_blend(l, d->blend == G3D_ADD);
    draw_mesh(l, &st, d, &vp);
  }
  p3d_blend(l, 0);
  if (st.cull != P3D_CULL_NONE)
    p3d_cull(l, P3D_CULL_NONE);
  if (st.lit != (int)G3D_SHADER_MAIN)
    p3d_entry(l, G3D_SHADER_MAIN);

  /* The 2D: runs of quads in vertex buffers, each run one texture and one
   * blend, in pixels, over everything, with no depth test. The texture is
   * multiplied by each vertex's colour and alpha (tint and fade). */
  if (g_nbatch) {
    const G3dTexture *bound = NULL;
    int blend = -1;
    if (st.inputs != 3) {
      inputs(l, 3);
      st.inputs = 3;
    }
    p3d_uniform(l, G3D_SHADER_UNIF_MVP, &ortho);
    p3d_fragment(l, 0, 0, -1);
    p3d_stage0(l, 1, P3D_ALPHA_TEXTURE);
    p3d_stage1_tint(l, abgr(0xFFFFFFu, 255u));
    p3d_buffers(l, g_arena);
    for (u32 i = 0; i < g_nbatch; i++) {
      const G2dBatch *b = &g_batch[i];
      if (b->blend != blend) {
        blend = b->blend;
        p3d_blend(l, blend == G3D_ADD);
      }
      if (b->tex != bound) {
        bound = b->tex;
        bind(l, bound);
      }
      p3d_buffer0(l, b->vtx_offset, sizeof(G2dGpuVtx), 3);
      p3d_draw_elements(l, 0, b->quads * 6u);
    }
    p3d_blend(l, 0);
  }

  p3d_flush(l);
  return p3d_end(l);
}

static bool run_eye(float eye, u32 nblend, u32 dst) {
  P3dList l;
  u32 bytes;
  u32 bg = g_mode == MODE_2D ? g_bg2d : g_bg_bottom;
  u32 clear = ((bg & 0xFFFFFFu) << 8) | 0xFFu; /* 0xRRGGBBAA */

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
  if (g_target) {
    /* The op clears its own render target, not this one: the target is
     * cleared here, in its own layout (bytes A, B, G, R). */
    u32 *p = (u32 *)g_target->data, n = (u32)g_target->w * g_target->h;
    for (u32 i = 0; i < n; i++)
      p[i] = clear;
  }
  /* The GPU reads the list, the meshes and textures from memory and writes
   * `dst` (and a target): nothing may stay in the data cache, either
   * unwritten or to be read instead of what the GPU wrote. */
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

/* The largest scale the matrix gives a length, for bounding spheres. */
static float max_scale(const Mat4 *m) {
  float s = 0.0f;
  for (int c = 0; c < 3; c++) {
    float l = m->m[0][c] * m->m[0][c] + m->m[1][c] * m->m[1][c] +
              m->m[2][c] * m->m[2][c];
    if (l > s)
      s = l;
  }
  return sqrtf(s);
}

/* The normal matrix: the inverse transpose of the upper 3x3. */
static void normal_matrix(const Mat4 *m, float nm[3][4]) {
  const float(*a)[4] = m->m;
  float c[3][3], det, k;
  c[0][0] = a[1][1] * a[2][2] - a[1][2] * a[2][1];
  c[0][1] = a[1][2] * a[2][0] - a[1][0] * a[2][2];
  c[0][2] = a[1][0] * a[2][1] - a[1][1] * a[2][0];
  c[1][0] = a[0][2] * a[2][1] - a[0][1] * a[2][2];
  c[1][1] = a[0][0] * a[2][2] - a[0][2] * a[2][0];
  c[1][2] = a[0][1] * a[2][0] - a[0][0] * a[2][1];
  c[2][0] = a[0][1] * a[1][2] - a[0][2] * a[1][1];
  c[2][1] = a[0][2] * a[1][0] - a[0][0] * a[1][2];
  c[2][2] = a[0][0] * a[1][1] - a[0][1] * a[1][0];
  det = a[0][0] * c[0][0] + a[0][1] * c[0][1] + a[0][2] * c[0][2];
  /* The shader makes the result unit length again, so only the sign of the
   * determinant matters (a mirrored mesh's normals turn round). */
  k = det < 0.0f ? -1.0f : 1.0f;
  for (int r = 0; r < 3; r++) {
    for (int cc = 0; cc < 3; cc++)
      nm[r][cc] = c[r][cc] * k;
    nm[r][3] = 0.0f;
  }
}

/* What is in view (a sphere test against the view's six planes, widened by
 * the eyes' offset in 3D), each draw's depth, and the lit draws' normal
 * matrices. */
static void prepare(float pad) {
  const float tx = g_tan_half * g_aspect, ty = g_tan_half;
  const float kx = sqrtf(1.0f + tx * tx), ky = sqrtf(1.0f + ty * ty);
  int tris = 0, culled = 0;

  for (u32 i = 0; i < g_ndraw; i++) {
    Draw *d = &g_draw[i];
    Vec3 c;
    float r;
    d->visible = 1;
    if (d->kind != DRAW_MESH)
      continue;
    c = mat4_apply(g_view, mat4_apply(d->model, d->mesh->centre));
    r = d->mesh->radius * max_scale(&d->model) + pad;
    d->depth = c.z;
    if (c.z - r > -g_near || c.z + r < -g_far ||
        c.x + c.z * tx > r * kx || -c.x + c.z * tx > r * kx ||
        c.y + c.z * ty > r * ky || -c.y + c.z * ty > r * ky) {
      d->visible = 0;
      culled++;
      continue;
    }
    {
      const float(*a)[4] = d->model.m;
      float det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                  a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                  a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
      d->mirror = det < 0.0f;
    }
    if (d->mesh->lit)
      normal_matrix(&d->model, d->nm);
    tris += (int)(d->mesh->ni / 3u);
  }
  g_stat_tris = tris;
  g_stat_culled = culled;
}

bool g3d_end(void) {
  int level = 0;
  u32 nblend, t0;
  bool want, ok;
  float eye = 0.0f;

  if (!g_began)
    return false;
  if (g_mode == MODE_2D) {
    g3d_fail("a 2D frame ends with g2d_end()");
    return false;
  }
  g_began = false;
  g_nbatch = app_g2d_prepare(&g_batch, &g_arena);

  if (g_target) {
    if (!g_scratch)
      g_scratch = memalign(16, TOP_FB_SIZE);
    if (!g_scratch) {
      g3d_fail("out of memory");
      return false;
    }
    prepare(0.0f);
    nblend = sort_blended();
    t0 = (u32)sys_micros();
    ok = run_eye(0.0f, nblend, (u32)g_scratch);
    g_stat_us = (int)((u32)sys_micros() - t0);
    g_stat_draws = (int)g_ndraw;
    g_target = NULL;
    return ok;
  }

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
  if (g_stereo)
    eye = g_strength * EYE_FRAC * g_focus * 0.5f * (float)level / 256.0f;
  prepare(eye);
  nblend = sort_blended();

  select_left();
  t0 = (u32)sys_micros();
  {
    u32 left = (u32)gfx_framebuffer(SCREEN_TOP); /* once its present is done */
    if (g_stereo)
      ok = run_eye(-eye, nblend, left) && run_eye(eye, nblend, (u32)g_right);
    else
      ok = run_eye(0.0f, nblend, left);
  }
  g_stat_us = (int)((u32)sys_micros() - t0);
  g_stat_draws = (int)g_ndraw;
  g_frame_3d = ok;
  app_dirty(SCREEN_TOP);
  return ok;
}

/* ---- 2D frames (the drawing is in app_g2d.c) ---------------------------- */

static bool begin2d(Screen s, G3dTexture *target) {
  g_began = false; /* a frame never ended is dropped */
  if (target && !target->target) {
    g3d_fail("that texture is not a target (g3d_target_new())");
    return false;
  }
  if (!target && s != SCREEN_TOP && s != SCREEN_BOTTOM) {
    g3d_fail("2D frames are on SCREEN_TOP or SCREEN_BOTTOM");
    return false;
  }
  if (!g3d_init())
    return false;
  g_began = true;
  g_ndraw = 0;
  g_mode = MODE_2D;
  g_target = target;
  g_screen2d = s;
  app_g2d_reset();
  return true;
}

bool g2d_begin(Screen s) { return begin2d(s, NULL); }

bool g2d_begin_target(G3dTexture *target) {
  if (!target) {
    g3d_fail("no target");
    g_began = false;
    return false;
  }
  return begin2d(SCREEN_TOP, target);
}

void g2d_background(uint32_t color) { g_bg2d = color & 0xFFFFFFu; }

/* The top screen's frame goes straight to its framebuffer, as 3D does. The
 * bottom screen's is drawn the same way, in the top screen's layout, into
 * the scratch buffer: both screens keep a column of 240 pixels after
 * another, so its first 320 columns are the bottom screen's picture. A
 * target's frame copies to the scratch buffer too (the op always copies
 * somewhere). */
bool g2d_end(void) {
  u32 dst, t0;
  bool ok;
  if (!g_began)
    return false;
  if (g_mode != MODE_2D) {
    g3d_fail("a 3D frame ends with g3d_end()");
    return false;
  }
  g_began = false;
  g_nbatch = app_g2d_prepare(&g_batch, &g_arena);
  if (g_target || g_screen2d == SCREEN_BOTTOM) {
    if (!g_scratch)
      g_scratch = memalign(16, TOP_FB_SIZE);
    if (!g_scratch) {
      g3d_fail("out of memory");
      g_target = NULL;
      return false;
    }
    dst = (u32)g_scratch;
  } else {
    select_left();
    dst = (u32)gfx_framebuffer(SCREEN_TOP);
  }
  t0 = (u32)sys_micros();
  ok = run_eye(0.0f, 0, dst);
  g_stat_us = (int)((u32)sys_micros() - t0);
  if (ok && !g_target && g_screen2d == SCREEN_BOTTOM)
    memcpy(gfx_framebuffer(SCREEN_BOTTOM), g_scratch, BOT_FB_SIZE);
  else if (ok && !g_target)
    app_dirty(SCREEN_TOP); /* drawn without g3d_end(): 3D goes off */
  g_target = NULL;
  g_mode = MODE_3D;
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

int g3d_culled(void) { return g_stat_culled; }
