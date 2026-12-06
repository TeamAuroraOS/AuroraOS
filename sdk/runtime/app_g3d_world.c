/* Collision for 3D apps (aurora_3d.h): a world of triangles and a character
 * body that walks in it. From the 3D PlayTest's collide.c and its movement
 * in main.c, for any units: bounds in 1/256 of a unit in 32 bits.
 *
 * A grid over X and Z narrows each query to nearby triangles, their integer
 * bounds reject most of those, and only the rest get the float tests
 * (closest point, ray), which are slow on the ARM9's soft float. Floors are
 * triangles facing up or down within 53 degrees of vertical (either winding
 * counts); everything else is a wall. */
#include "app_g3d.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CELLS_MAX 160 /* along X or Z */
#define CAND_MAX  4096
#define WALKABLE  0.6f /* |normal.y| */

typedef struct {
  Vec3 v0, v1, v2, n;
  s32 lo[3], hi[3]; /* in 1/256, rounded outwards */
} CTri;

struct G3dWorld {
  CTri *tri;
  u32 ntri, cap;
  Vec3 bmin, bmax;
  float size;       /* the triangles' mean extent over X and Z */
  bool dirty;       /* triangles added since the grid was made */
  float x0, z0, cell;
  int nx, nz;
  u32 *start, *list;
  u32 *stamp, now;  /* one visit per triangle per query */
};

static u32 g_cand[CAND_MAX];

static float clampf(float v, float lo, float hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

static s32 lo8(float v) {
  return (s32)clampf(floorf(v * 256.0f) - 1.0f, -2.1e9f, 2.1e9f);
}

static s32 hi8(float v) {
  return (s32)clampf(ceilf(v * 256.0f) + 1.0f, -2.1e9f, 2.1e9f);
}

G3dWorld *g3d_world_new(void) {
  G3dWorld *w = calloc(1, sizeof(*w));
  if (!w) {
    g3d_fail("out of memory");
    return NULL;
  }
  w->bmin = vec3(1e30f, 1e30f, 1e30f);
  w->bmax = vec3(-1e30f, -1e30f, -1e30f);
  return w;
}

static void drop_grid(G3dWorld *w) {
  free(w->start);
  free(w->list);
  free(w->stamp);
  w->start = w->list = w->stamp = NULL;
}

void g3d_world_free(G3dWorld *w) {
  if (!w)
    return;
  drop_grid(w);
  free(w->tri);
  free(w);
}

int g3d_world_triangles(const G3dWorld *w) { return w ? (int)w->ntri : 0; }

static bool add_tri(G3dWorld *w, Vec3 a, Vec3 b, Vec3 c) {
  Vec3 n = vec3_cross(vec3_sub(b, a), vec3_sub(c, a));
  float l = vec3_length(n);
  CTri *t;
  if (l < 1e-12f)
    return true;
  if (w->ntri == w->cap) {
    u32 cap = w->cap ? w->cap * 2u : 256u;
    CTri *nt = realloc(w->tri, cap * sizeof(CTri));
    if (!nt) {
      g3d_fail("out of memory");
      return false;
    }
    w->tri = nt;
    w->cap = cap;
  }
  t = &w->tri[w->ntri++];
  t->v0 = a;
  t->v1 = b;
  t->v2 = c;
  t->n = vec3_scale(n, 1.0f / l);
  t->lo[0] = lo8(fminf(a.x, fminf(b.x, c.x)));
  t->lo[1] = lo8(fminf(a.y, fminf(b.y, c.y)));
  t->lo[2] = lo8(fminf(a.z, fminf(b.z, c.z)));
  t->hi[0] = hi8(fmaxf(a.x, fmaxf(b.x, c.x)));
  t->hi[1] = hi8(fmaxf(a.y, fmaxf(b.y, c.y)));
  t->hi[2] = hi8(fmaxf(a.z, fmaxf(b.z, c.z)));
  w->size += (t->hi[0] - t->lo[0] + t->hi[2] - t->lo[2]) * (0.5f / 256.0f);
  for (int k = 0; k < 3; k++) {
    Vec3 p = k == 0 ? a : k == 1 ? b : c;
    w->bmin = vec3(fminf(w->bmin.x, p.x), fminf(w->bmin.y, p.y),
                   fminf(w->bmin.z, p.z));
    w->bmax = vec3(fmaxf(w->bmax.x, p.x), fmaxf(w->bmax.y, p.y),
                   fmaxf(w->bmax.z, p.z));
  }
  w->dirty = true;
  return true;
}

bool g3d_world_add_mesh(G3dWorld *w, const G3dMesh *m, const Mat4 *transform) {
  Mat4 t = transform ? *transform : mat4_identity();
  if (!w || !m || !m->base)
    return false;
  for (u32 i = 0; i + 2 < m->ni; i += 3) {
    Vec3 p[3];
    for (int k = 0; k < 3; k++) {
      const float *v = m->vtx[m->idx[i + k]].pos;
      p[k] = mat4_apply(t, vec3(v[0], v[1], v[2]));
    }
    if (!add_tri(w, p[0], p[1], p[2]))
      return false;
  }
  return true;
}

bool g3d_world_add_model(G3dWorld *w, const G3dModel *m,
                         const Mat4 *transform) {
  Mat4 t = transform ? *transform : mat4_identity();
  if (!w || !m)
    return false;
  for (int i = 0; i < m->nmesh; i++) {
    Mat4 pm = m->part[i].node >= 0 ? mat4_mul(t, m->rest[m->part[i].node]) : t;
    if (!g3d_world_add_mesh(w, &m->mesh[i], &pm))
      return false;
  }
  return true;
}

bool g3d_world_add_box(G3dWorld *w, Vec3 lo, Vec3 hi) {
  /* Corner k has bit 0 for +x, bit 1 for +y, bit 2 for +z. */
  static const u8 quad[6][4] = {{0, 2, 6, 4}, {1, 5, 7, 3}, {0, 4, 5, 1},
                                {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 6, 7, 5}};
  Vec3 c[8];
  if (!w)
    return false;
  for (int k = 0; k < 8; k++)
    c[k] = vec3(k & 1 ? hi.x : lo.x, k & 2 ? hi.y : lo.y, k & 4 ? hi.z : lo.z);
  for (int f = 0; f < 6; f++)
    if (!add_tri(w, c[quad[f][0]], c[quad[f][1]], c[quad[f][2]]) ||
        !add_tri(w, c[quad[f][0]], c[quad[f][2]], c[quad[f][3]]))
      return false;
  return true;
}

/* ---- The grid ------------------------------------------------------------ */

static int cell_x(const G3dWorld *w, float x) {
  int c = (int)((x - w->x0) / w->cell);
  return c < 0 ? 0 : c >= w->nx ? w->nx - 1 : c;
}

static int cell_z(const G3dWorld *w, float z) {
  int c = (int)((z - w->z0) / w->cell);
  return c < 0 ? 0 : c >= w->nz ? w->nz - 1 : c;
}

/* Cells about as big as the average triangle, at most CELLS_MAX a side. */
static bool build(G3dWorld *w) {
  float ex = w->bmax.x - w->bmin.x, ez = w->bmax.z - w->bmin.z;
  u32 ncell, total;
  u32 *fill;

  drop_grid(w);
  w->dirty = false;
  if (!w->ntri)
    return true;
  w->cell = w->size / (float)w->ntri;
  if (ex / w->cell > CELLS_MAX - 2)
    w->cell = ex / (CELLS_MAX - 2);
  if (ez / w->cell > CELLS_MAX - 2)
    w->cell = ez / (CELLS_MAX - 2);
  if (!(w->cell > 1e-6f))
    w->cell = 1.0f;
  w->x0 = w->bmin.x - w->cell * 0.5f;
  w->z0 = w->bmin.z - w->cell * 0.5f;
  w->nx = (int)(ex / w->cell) + 2;
  w->nz = (int)(ez / w->cell) + 2;
  ncell = (u32)(w->nx * w->nz);

  w->start = calloc(ncell + 1u, sizeof(u32));
  w->stamp = calloc(w->ntri, sizeof(u32));
  fill = calloc(ncell, sizeof(u32));
  if (!w->start || !w->stamp || !fill) {
    free(fill);
    drop_grid(w);
    w->dirty = true;
    g3d_fail("out of memory");
    return false;
  }
  for (int pass = 0; pass < 2; pass++) {
    for (u32 i = 0; i < w->ntri; i++) {
      const CTri *t = &w->tri[i];
      int x0 = cell_x(w, t->lo[0] / 256.0f), x1 = cell_x(w, t->hi[0] / 256.0f);
      int z0 = cell_z(w, t->lo[2] / 256.0f), z1 = cell_z(w, t->hi[2] / 256.0f);
      for (int z = z0; z <= z1; z++)
        for (int x = x0; x <= x1; x++) {
          u32 c = (u32)(z * w->nx + x);
          if (pass)
            w->list[w->start[c] + fill[c]++] = i;
          else
            w->start[c + 1u]++;
        }
    }
    if (pass)
      break;
    for (u32 c = 0; c < ncell; c++)
      w->start[c + 1u] += w->start[c];
    total = w->start[ncell];
    w->list = malloc((total ? total : 1u) * sizeof(u32));
    if (!w->list) {
      free(fill);
      drop_grid(w);
      w->dirty = true;
      g3d_fail("out of memory");
      return false;
    }
  }
  free(fill);
  w->now = 0;
  return true;
}

static bool ready(G3dWorld *w) {
  if (!w)
    return false;
  if (w->dirty && !build(w))
    return false;
  return w->ntri && w->start;
}

static void stamp_next(G3dWorld *w) {
  if (++w->now == 0u) {
    memset(w->stamp, 0, w->ntri * sizeof(u32));
    w->now = 1u;
  }
}

/* Adds the triangles of the cells under the box lo..hi (1/256) whose bounds
 * meet it and that this query has not taken yet. */
static u32 gather(G3dWorld *w, const s32 lo[3], const s32 hi[3], u32 n) {
  int cx0 = cell_x(w, lo[0] / 256.0f), cx1 = cell_x(w, hi[0] / 256.0f);
  int cz0 = cell_z(w, lo[2] / 256.0f), cz1 = cell_z(w, hi[2] / 256.0f);
  for (int z = cz0; z <= cz1; z++)
    for (int x = cx0; x <= cx1; x++) {
      u32 c = (u32)(z * w->nx + x);
      for (u32 k = w->start[c]; k < w->start[c + 1u]; k++) {
        u32 i = w->list[k];
        const CTri *t = &w->tri[i];
        if (w->stamp[i] == w->now || t->hi[0] < lo[0] || t->lo[0] > hi[0] ||
            t->hi[1] < lo[1] || t->lo[1] > hi[1] || t->hi[2] < lo[2] ||
            t->lo[2] > hi[2])
          continue;
        w->stamp[i] = w->now;
        if (n < CAND_MAX)
          g_cand[n++] = i;
      }
    }
  return n;
}

/* ---- Tests ---------------------------------------------------------------- */

static bool walkable(const CTri *t) { return fabsf(t->n.y) >= WALKABLE; }

/* The height of t's plane over (x, z), if (x, z) is inside t seen from
 * above. */
static bool height_at(const CTri *t, float x, float z, float *y) {
  float d = (t->v1.z - t->v2.z) * (t->v0.x - t->v2.x) +
            (t->v2.x - t->v1.x) * (t->v0.z - t->v2.z);
  float a, b, c;
  if (fabsf(d) < 1e-12f)
    return false;
  a = ((t->v1.z - t->v2.z) * (x - t->v2.x) +
       (t->v2.x - t->v1.x) * (z - t->v2.z)) / d;
  b = ((t->v2.z - t->v0.z) * (x - t->v2.x) +
       (t->v0.x - t->v2.x) * (z - t->v2.z)) / d;
  c = 1.0f - a - b;
  if (a < -1e-4f || b < -1e-4f || c < -1e-4f)
    return false;
  *y = a * t->v0.y + b * t->v1.y + c * t->v2.y;
  return true;
}

/* The highest walkable surface under `at`, sampled over `radius`, from
 * up above it to down below it; -1e30 when there is none. */
static float ground(G3dWorld *w, Vec3 at, float radius, float up, float down) {
  const float r = radius * 0.5f;
  const float sx[5] = {0.0f, r, -r, 0.0f, 0.0f}, sz[5] = {0.0f, 0.0f, 0.0f, r, -r};
  const int ns = radius > 0.0f ? 5 : 1;
  float top = at.y + up, bottom = at.y - down, best = -1e30f;
  s32 lo[3] = {lo8(at.x - r), lo8(bottom), lo8(at.z - r)};
  s32 hi[3] = {hi8(at.x + r), hi8(top), hi8(at.z + r)};
  u32 n;

  stamp_next(w);
  n = gather(w, lo, hi, 0);
  for (u32 k = 0; k < n; k++) {
    const CTri *t = &w->tri[g_cand[k]];
    if (!walkable(t))
      continue;
    for (int s = 0; s < ns; s++) {
      float y;
      if (height_at(t, at.x + sx[s], at.z + sz[s], &y) && y <= top &&
          y >= bottom && y > best)
        best = y;
    }
  }
  return best;
}

/* The lowest floor-like surface over `at` (sampled over `radius`), from
 * `at` to `up` above it: what a jump bumps its head on. -1e30 for none. */
static float ceiling(G3dWorld *w, Vec3 at, float radius, float up) {
  const float r = radius * 0.5f;
  const float sx[5] = {0.0f, r, -r, 0.0f, 0.0f}, sz[5] = {0.0f, 0.0f, 0.0f, r, -r};
  float best = 1e30f;
  s32 lo[3] = {lo8(at.x - r), lo8(at.y), lo8(at.z - r)};
  s32 hi[3] = {hi8(at.x + r), hi8(at.y + up), hi8(at.z + r)};
  u32 n;

  stamp_next(w);
  n = gather(w, lo, hi, 0);
  for (u32 k = 0; k < n; k++) {
    const CTri *t = &w->tri[g_cand[k]];
    if (!walkable(t))
      continue;
    for (int s = 0; s < 5; s++) {
      float y;
      if (height_at(t, at.x + sx[s], at.z + sz[s], &y) && y >= at.y &&
          y <= at.y + up && y < best)
        best = y;
    }
  }
  return best < 1e29f ? best : -1e30f;
}

bool g3d_world_ground(G3dWorld *w, Vec3 at, float up, float down,
                      float *height) {
  float g;
  if (!ready(w))
    return false;
  g = ground(w, at, 0.0f, up, down);
  if (g <= -1e29f)
    return false;
  if (height)
    *height = g;
  return true;
}

/* Ericson, Real-Time Collision Detection, 5.1.5. */
static Vec3 closest_on_tri(Vec3 p, const CTri *t) {
  Vec3 a = t->v0, b = t->v1, c = t->v2;
  Vec3 ab = vec3_sub(b, a), ac = vec3_sub(c, a), ap = vec3_sub(p, a), bp, cp;
  float d1 = vec3_dot(ab, ap), d2 = vec3_dot(ac, ap), d3, d4, d5, d6, va, vb,
        vc, den;

  if (d1 <= 0.0f && d2 <= 0.0f)
    return a;
  bp = vec3_sub(p, b);
  d3 = vec3_dot(ab, bp);
  d4 = vec3_dot(ac, bp);
  if (d3 >= 0.0f && d4 <= d3)
    return b;
  vc = d1 * d4 - d3 * d2;
  if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
    return vec3_add(a, vec3_scale(ab, d1 / (d1 - d3)));
  cp = vec3_sub(p, c);
  d5 = vec3_dot(ab, cp);
  d6 = vec3_dot(ac, cp);
  if (d6 >= 0.0f && d5 <= d6)
    return c;
  vb = d5 * d2 - d1 * d6;
  if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
    return vec3_add(a, vec3_scale(ac, d2 / (d2 - d6)));
  va = d3 * d6 - d5 * d4;
  if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
    return vec3_add(b, vec3_scale(vec3_sub(c, b),
                                  (d4 - d3) / ((d4 - d3) + (d5 - d6))));
  den = 1.0f / (va + vb + vc);
  return vec3_add(a, vec3_add(vec3_scale(ab, vb * den), vec3_scale(ac, vc * den)));
}

bool g3d_world_push_sphere(G3dWorld *w, Vec3 *centre, float radius) {
  float r2 = radius * radius;
  bool touched = false;
  if (!centre || !ready(w) || !(radius > 0.0f))
    return false;
  for (int iter = 0; iter < 4; iter++) {
    Vec3 c = *centre;
    s32 lo[3] = {lo8(c.x - radius), lo8(c.y - radius), lo8(c.z - radius)};
    s32 hi[3] = {hi8(c.x + radius), hi8(c.y + radius), hi8(c.z + radius)};
    bool moved = false;
    u32 n;
    stamp_next(w);
    n = gather(w, lo, hi, 0);
    for (u32 k = 0; k < n; k++) {
      const CTri *t = &w->tri[g_cand[k]];
      float plane = vec3_dot(vec3_sub(c, t->v0), t->n), d2;
      Vec3 d;
      if (plane > radius || plane < -radius)
        continue;
      d = vec3_sub(c, closest_on_tri(c, t));
      d2 = vec3_dot(d, d);
      if (d2 >= r2)
        continue;
      if (d2 < 1e-12f) /* the centre on the triangle: out along its normal */
        d = vec3_scale(t->n, plane < 0.0f ? -1e-3f : 1e-3f), d2 = 1e-6f;
      c = vec3_add(c, vec3_scale(d, (radius - sqrtf(d2)) / sqrtf(d2)));
      moved = touched = true;
    }
    *centre = c;
    if (!moved)
      break;
  }
  return touched;
}

/* Moller and Trumbore, either side facing; t along from->to. */
static bool ray_tri(Vec3 o, Vec3 dir, const CTri *t, float *at) {
  Vec3 e1 = vec3_sub(t->v1, t->v0), e2 = vec3_sub(t->v2, t->v0);
  Vec3 pv = vec3_cross(dir, e2), tv, qv;
  float det = vec3_dot(e1, pv), inv, u, v;
  if (fabsf(det) < 1e-12f)
    return false;
  inv = 1.0f / det;
  tv = vec3_sub(o, t->v0);
  u = vec3_dot(tv, pv) * inv;
  if (u < 0.0f || u > 1.0f)
    return false;
  qv = vec3_cross(tv, e1);
  v = vec3_dot(dir, qv) * inv;
  if (v < 0.0f || u + v > 1.0f)
    return false;
  *at = vec3_dot(e2, qv) * inv;
  return *at >= 0.0f;
}

/* The fraction of from->to before the first triangle (1 when clear), and
 * which one. */
static float ray(G3dWorld *w, Vec3 from, Vec3 to, int *which) {
  Vec3 dir = vec3_sub(to, from);
  float len = vec3_length(dir), best = 1.0f;
  int steps = (int)(len / (w->cell * 0.5f)) + 1;

  *which = -1;
  if (steps > 4096)
    steps = 4096;
  stamp_next(w);
  /* In pieces of half a cell, so each gathers only triangles near the
   * line; the stamps keep one test per triangle. */
  for (int s = 0; s < steps; s++) {
    float t0 = (float)s / (float)steps, t1 = (float)(s + 1) / (float)steps;
    Vec3 a = vec3_add(from, vec3_scale(dir, t0)),
         b = vec3_add(from, vec3_scale(dir, t1));
    s32 lo[3] = {lo8(fminf(a.x, b.x)), lo8(fminf(a.y, b.y)),
                 lo8(fminf(a.z, b.z))};
    s32 hi[3] = {hi8(fmaxf(a.x, b.x)), hi8(fmaxf(a.y, b.y)),
                 hi8(fmaxf(a.z, b.z))};
    u32 n;
    if (t0 >= best)
      break;
    n = gather(w, lo, hi, 0);
    for (u32 k = 0; k < n; k++) {
      float at;
      if (ray_tri(from, dir, &w->tri[g_cand[k]], &at) && at < best) {
        best = at;
        *which = (int)g_cand[k];
      }
    }
  }
  return best;
}

bool g3d_world_ray(G3dWorld *w, Vec3 from, Vec3 to, G3dHit *hit) {
  int which;
  float t;
  if (!ready(w))
    return false;
  t = ray(w, from, to, &which);
  if (which < 0)
    return false;
  if (hit) {
    Vec3 n = w->tri[which].n, dir = vec3_sub(to, from);
    hit->t = t;
    hit->point = vec3_add(from, vec3_scale(dir, t));
    hit->normal = vec3_dot(n, dir) > 0.0f ? vec3_scale(n, -1.0f) : n;
  }
  return true;
}

/* ---- The body ------------------------------------------------------------- */

/* Sphere centres up the capsule, no further apart than the radius. */
static int spheres(float radius, float height, float step, float *y) {
  float y0 = step + radius, y1 = height - radius;
  int n;
  if (y1 < y0)
    y1 = y0;
  n = (int)((y1 - y0) / radius) + 2;
  if (n > 8)
    n = 8;
  for (int i = 0; i < n; i++)
    y[i] = y0 + (y1 - y0) * (float)i / (float)(n - 1);
  return n;
}

static u32 body_cands(G3dWorld *w, Vec3 feet, float radius, float height,
                      float step) {
  float m = radius * 1.2f;
  s32 lo[3] = {lo8(feet.x - m), lo8(feet.y + step), lo8(feet.z - m)};
  s32 hi[3] = {hi8(feet.x + m), hi8(feet.y + height), hi8(feet.z + m)};
  stamp_next(w);
  return gather(w, lo, hi, 0);
}

/* The capsule moved out of walls, keeping it upright: contacts from straight
 * above or below are floors and ceilings, left to the ground test. */
static Vec3 push(G3dWorld *w, Vec3 feet, float radius, float height,
                 float step) {
  float ys[8], r2 = radius * radius;
  int ns = spheres(radius, height, step, ys);

  for (int iter = 0; iter < 3; iter++) {
    u32 n = body_cands(w, feet, radius, height, step);
    bool moved = false;
    for (u32 k = 0; k < n; k++) {
      const CTri *t = &w->tri[g_cand[k]];
      for (int s = 0; s < ns; s++) {
        Vec3 c = vec3(feet.x, feet.y + ys[s], feet.z), d;
        float dist2, dist, hl, amount, plane;
        s32 ylo = lo8(c.y - radius), yhi = hi8(c.y + radius);
        if (t->hi[1] < ylo || t->lo[1] > yhi)
          continue;
        /* Off the triangle's plane by more than the radius: no contact,
         * found for a tenth of the closest point's cost. */
        plane = vec3_dot(vec3_sub(c, t->v0), t->n);
        if (plane > radius || plane < -radius)
          continue;
        d = vec3_sub(c, closest_on_tri(c, t));
        dist2 = vec3_dot(d, d);
        if (dist2 >= r2 || dist2 < 1e-12f)
          continue;
        dist = sqrtf(dist2);
        hl = sqrtf(d.x * d.x + d.z * d.z) / dist;
        if (hl < 0.25f)
          continue;
        amount = (radius - dist) / hl;
        if (amount > radius)
          amount = radius;
        amount /= dist * hl;
        feet.x += d.x * amount;
        feet.z += d.z * amount;
        moved = true;
      }
    }
    if (!moved)
      break;
  }
  return feet;
}

void g3d_body_move(G3dBody *b, G3dWorld *w, Vec3 walk, float accel,
                   float dt) {
  float r, h, step, g, k, sp, want;
  Vec3 old, np;

  if (!b || !(dt > 0.0f))
    return;
  r = b->radius > 0.0f ? b->radius : 0.3f;
  h = b->height > 0.0f ? b->height : 1.8f;
  step = b->step > 0.0f ? b->step : 0.3f;
  g = b->gravity != 0.0f ? b->gravity : 16.0f;
  k = accel > 0.0f ? clampf(accel * dt, 0.0f, 1.0f) : 1.0f;
  old = b->position;
  b->velocity.x += (walk.x - b->velocity.x) * k;
  b->velocity.z += (walk.z - b->velocity.z) * k;
  if (b->on_ground && b->velocity.y > 0.0f)
    b->on_ground = false; /* a jump */
  if (!b->on_ground)
    b->velocity.y -= g * dt;

  np = vec3(old.x + b->velocity.x * dt, old.y, old.z + b->velocity.z * dt);
  if (!ready(w)) {
    /* Nothing to collide with: falls for ever. */
    np.y = old.y + b->velocity.y * dt;
    b->position = np;
    return;
  }
  /* The world does not move, so standing still cannot run into it. */
  if (!b->on_ground || b->velocity.x != 0.0f || b->velocity.z != 0.0f)
    np = push(w, np, r, h, step);
  np.y = old.y + b->velocity.y * dt;

  if (b->on_ground) {
    /* A step up or down keeps the body on the ground; deeper, it falls. */
    float gy = ground(w, vec3(np.x, old.y, np.z), r, step, step);
    if (gy > -1e29f) {
      np.y = gy;
      b->velocity.y = 0.0f;
    } else {
      np.y = old.y;
      b->on_ground = false;
    }
  } else if (b->velocity.y <= 0.0f) {
    /* Landing takes a ledge up to a step above the feet, as walking does. */
    float gy = ground(w, vec3(np.x, old.y, np.z), r, step,
                      old.y - np.y + 0.05f * h);
    if (gy > -1e29f) {
      np.y = gy;
      b->velocity.y = 0.0f;
      b->on_ground = true;
    }
  } else {
    /* Rising: a ceiling over the head ends the jump there. */
    float cy = ceiling(w, vec3(np.x, old.y + h, np.z), r, np.y - old.y + 1e-3f);
    if (cy > -1e29f) {
      np.y = cy - h;
      b->velocity.y = 0.0f;
    }
  }

  /* After a wall, the velocity is what was left of it: along the wall. */
  sp = sqrtf((np.x - old.x) * (np.x - old.x) + (np.z - old.z) * (np.z - old.z));
  want = sqrtf(b->velocity.x * b->velocity.x + b->velocity.z * b->velocity.z) * dt;
  if (sp < 0.98f * want) {
    b->velocity.x = (np.x - old.x) / dt;
    b->velocity.z = (np.z - old.z) / dt;
  }
  b->position = np;
}
