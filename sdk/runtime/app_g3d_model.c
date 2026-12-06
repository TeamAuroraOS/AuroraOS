/* Models for 3D apps (aurora_3d.h): built from the loaders' common form
 * (G3dSrc, from app_g3d_gltf.c or a .g3d file read here), their nodes, and
 * animators that play their clips and skins.
 *
 * A model without clips or skins is baked: every part in model space, drawn
 * with the app's transform alone. Otherwise each part keeps its node's own
 * space and is drawn with that node's matrix, and skinned parts are worked
 * out on the CPU from their joints, in fixed point as the 3D PlayTest's
 * anim.c does it: positions in 1/4096, matrices in 1/2^20 for positions and
 * 1/16384 for normals, 64-bit products. In soft float the same work would
 * take several times as long on the ARM9.
 *
 * The .g3d format is written by sdk/g3dconv.py; its layout is below, at
 * read_g3d(). */
#include "app_g3d.h"

#include <ctype.h>
#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Quaternions and node matrices ------------------------------------- */

static void q_norm(float q[4]) {
  float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (l < 1e-12f) {
    q[0] = q[1] = q[2] = 0.0f;
    q[3] = 1.0f;
    return;
  }
  l = 1.0f / l;
  for (int i = 0; i < 4; i++)
    q[i] *= l;
}

/* Along the shorter arc, renormalised: close to slerp for keys a frame or
 * two apart, and for fades. */
static void q_nlerp(float o[4], const float a[4], const float b[4], float t) {
  float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  float s = d < 0.0f ? -t : t;
  for (int i = 0; i < 4; i++)
    o[i] = a[i] * (1.0f - t) + b[i] * s;
  q_norm(o);
}

Mat4 g3d_trs(Vec3 t, const float q[4], Vec3 s) {
  Mat4 m = mat4_identity();
  float x = q[0], y = q[1], z = q[2], w = q[3];
  float r[3][3] = {
      {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
      {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
      {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
  for (int i = 0; i < 3; i++) {
    m.m[i][0] = r[i][0] * s.x;
    m.m[i][1] = r[i][1] * s.y;
    m.m[i][2] = r[i][2] * s.z;
  }
  m.m[0][3] = t.x;
  m.m[1][3] = t.y;
  m.m[2][3] = t.z;
  return m;
}

/* Parents before children, by depth; false for a loop of parents. */
static bool node_order(const G3dNode *n, int count, int *order) {
  int *depth = malloc((size_t)(count ? count : 1) * sizeof(int)), k = 0;
  if (!depth)
    return false;
  for (int i = 0; i < count; i++) {
    int d = 0;
    for (int p = n[i].parent; p >= 0; p = n[p].parent)
      if (++d > count) {
        free(depth);
        return false;
      }
    depth[i] = d;
  }
  for (int dd = 0; k < count && dd <= count; dd++)
    for (int i = 0; i < count; i++)
      if (depth[i] == dd)
        order[k++] = i;
  free(depth);
  return true;
}

static void world_matrices(const G3dModel *m, const Vec3 *t,
                           const float (*r)[4], const Vec3 *s, Mat4 *out) {
  for (int k = 0; k < m->nnode; k++) {
    int i = m->order[k], p = m->node[i].parent;
    Mat4 l = g3d_trs(t[i], r[i], s[i]);
    out[i] = p >= 0 ? mat4_mul(out[p], l) : l;
  }
}

/* ---- Skinning ------------------------------------------------------------ */

/* A fixed-point value with `frac` fraction bits as a float, by building the
 * bits: much cheaper than libgcc's conversion. */
static inline float fix2f(int32_t v, int frac) {
  union {
    uint32_t u;
    float f;
  } r;
  uint32_t a, s = 0;
  int lz;
  if (!v)
    return 0.0f;
  a = (uint32_t)v;
  if (v < 0) {
    s = 0x80000000u;
    a = 0u - a;
  }
  lz = __builtin_clz(a);
  a <<= lz; /* the leading one in bit 31 */
  r.u = s | ((uint32_t)(127 + 31 - lz - frac) << 23) | ((a >> 8) & 0x7FFFFFu);
  return r.f;
}

static int32_t fixq(float v, float one) {
  float f = v * one;
  if (f > 2147483520.0f)
    f = 2147483520.0f;
  if (f < -2147483520.0f)
    f = -2147483520.0f;
  return (int32_t)(f < 0.0f ? f - 0.5f : f + 0.5f);
}

static int32_t g_mp[256][12], g_mn[256][9];

/* Part `p` posed by the node matrices `world` into `out`'s vertices, and
 * its bounds. */
static void skin_part(const G3dModel *m, const G3dPart *p, const Mat4 *world,
                      G3dMesh *out) {
  const G3dSkin *sk = &m->skin[p->skin];
  int32_t lo[3] = {INT32_MAX, INT32_MAX, INT32_MAX};
  int32_t hi[3] = {INT32_MIN, INT32_MIN, INT32_MIN};
  const bool lit = out->lit;

  for (int j = 0; j < sk->njoints; j++) {
    Mat4 jm = mat4_mul(world[sk->joint[j]], sk->ibm[j]);
    const float(*a)[4] = jm.m;
    float c[3][3], len = 0.0f;
    for (int r = 0; r < 3; r++) {
      for (int k = 0; k < 3; k++)
        g_mp[j][r * 4 + k] = fixq(a[r][k], 1048576.0f);
      g_mp[j][r * 4 + 3] = fixq(a[r][3], 4096.0f);
    }
    /* Normals use the inverse transpose (the cofactors), brought back to
     * about unit size. */
    c[0][0] = a[1][1] * a[2][2] - a[1][2] * a[2][1];
    c[0][1] = a[1][2] * a[2][0] - a[1][0] * a[2][2];
    c[0][2] = a[1][0] * a[2][1] - a[1][1] * a[2][0];
    c[1][0] = a[0][2] * a[2][1] - a[0][1] * a[2][2];
    c[1][1] = a[0][0] * a[2][2] - a[0][2] * a[2][0];
    c[1][2] = a[0][1] * a[2][0] - a[0][0] * a[2][1];
    c[2][0] = a[0][1] * a[1][2] - a[0][2] * a[1][1];
    c[2][1] = a[0][2] * a[1][0] - a[0][0] * a[1][2];
    c[2][2] = a[0][0] * a[1][1] - a[0][1] * a[1][0];
    for (int k = 0; k < 3; k++)
      len += sqrtf(c[0][k] * c[0][k] + c[1][k] * c[1][k] + c[2][k] * c[2][k]);
    len = len > 1e-12f ? 3.0f / len : 0.0f;
    if (a[0][0] * c[0][0] + a[0][1] * c[0][1] + a[0][2] * c[0][2] < 0.0f)
      len = -len;
    for (int r = 0; r < 3; r++)
      for (int k = 0; k < 3; k++)
        g_mn[j][r * 3 + k] = fixq(c[r][k] * len, 16384.0f);
  }

  for (u32 v = 0; v < out->nv; v++) {
    const int32_t *ps = &p->pos[v * 3];
    const int16_t *ns = &p->nrm[v * 3];
    const uint8_t *jw = &p->jw[v * 8];
    int32_t x = 0, y = 0, z = 0, nx = 0, ny = 0, nz = 0;
    G3dGpuVtx *o = &out->vtx[v];

    for (int k = 0; k < 4; k++) {
      int32_t w = jw[4 + k];
      const int32_t *mp, *mn;
      int32_t tx, ty, tz, tnx = 0, tny = 0, tnz = 0;
      if (!w)
        continue;
      mp = g_mp[jw[k]];
      mn = g_mn[jw[k]];
      tx = (int32_t)(((int64_t)mp[0] * ps[0] + (int64_t)mp[1] * ps[1] +
                      (int64_t)mp[2] * ps[2]) >> 20) + mp[3];
      ty = (int32_t)(((int64_t)mp[4] * ps[0] + (int64_t)mp[5] * ps[1] +
                      (int64_t)mp[6] * ps[2]) >> 20) + mp[7];
      tz = (int32_t)(((int64_t)mp[8] * ps[0] + (int64_t)mp[9] * ps[1] +
                      (int64_t)mp[10] * ps[2]) >> 20) + mp[11];
      if (lit) {
        tnx = (mn[0] * ns[0] + mn[1] * ns[1] + mn[2] * ns[2]) >> 14;
        tny = (mn[3] * ns[0] + mn[4] * ns[1] + mn[5] * ns[2]) >> 14;
        tnz = (mn[6] * ns[0] + mn[7] * ns[1] + mn[8] * ns[2]) >> 14;
      }
      if (w == 255) {
        x = tx, y = ty, z = tz, nx = tnx, ny = tny, nz = tnz;
        break;
      }
      /* w * 257 / 65536 is w / 255 to within 1 part in 65000. */
      w *= 257;
      x += (int32_t)(((int64_t)tx * w) >> 16);
      y += (int32_t)(((int64_t)ty * w) >> 16);
      z += (int32_t)(((int64_t)tz * w) >> 16);
      nx += (int32_t)(((int64_t)tnx * w) >> 16);
      ny += (int32_t)(((int64_t)tny * w) >> 16);
      nz += (int32_t)(((int64_t)tnz * w) >> 16);
    }
    o->pos[0] = fix2f(x, 12);
    o->pos[1] = fix2f(y, 12);
    o->pos[2] = fix2f(z, 12);
    if (lit) {
      o->nrm[0] = fix2f(nx, 14);
      o->nrm[1] = fix2f(ny, 14);
      o->nrm[2] = fix2f(nz, 14);
    }
    if (x < lo[0]) lo[0] = x;
    if (y < lo[1]) lo[1] = y;
    if (z < lo[2]) lo[2] = z;
    if (x > hi[0]) hi[0] = x;
    if (y > hi[1]) hi[1] = y;
    if (z > hi[2]) hi[2] = z;
  }
  {
    Vec3 a = vec3(fix2f(lo[0], 12), fix2f(lo[1], 12), fix2f(lo[2], 12));
    Vec3 b = vec3(fix2f(hi[0], 12), fix2f(hi[1], 12), fix2f(hi[2], 12));
    out->centre = vec3_scale(vec3_add(a, b), 0.5f);
    out->radius = vec3_length(vec3_sub(b, a)) * 0.5f + 1e-3f;
  }
}

/* ---- Building ------------------------------------------------------------ */

static Vec3 tf_point(const Mat4 *m, const float *p) {
  return vec3(m->m[0][0] * p[0] + m->m[0][1] * p[1] + m->m[0][2] * p[2] +
                  m->m[0][3],
              m->m[1][0] * p[0] + m->m[1][1] * p[1] + m->m[1][2] * p[2] +
                  m->m[1][3],
              m->m[2][0] * p[0] + m->m[2][1] * p[1] + m->m[2][2] * p[2] +
                  m->m[2][3]);
}

static void grow(G3dModel *md, Vec3 p) {
  md->lo = vec3(fminf(md->lo.x, p.x), fminf(md->lo.y, p.y), fminf(md->lo.z, p.z));
  md->hi = vec3(fmaxf(md->hi.x, p.x), fmaxf(md->hi.y, p.y), fmaxf(md->hi.z, p.z));
}

void g3d_src_free(G3dSrc *s, bool textures_too) {
  if (!s)
    return;
  for (int i = 0; s->part && i < s->npart; i++) {
    G3dSrcPart *p = &s->part[i];
    free(p->pos);
    free(p->nrm);
    free(p->uv);
    free(p->col);
    free(p->jw);
    free(p->idx);
  }
  free(s->part);
  for (int i = 0; textures_too && s->tex && i < s->ntex; i++)
    g3d_texture_free(s->tex[i]);
  free(s->tex);
  free(s->node);
  for (int i = 0; s->skin && i < s->nskin; i++) {
    free(s->skin[i].joint);
    free(s->skin[i].ibm);
  }
  free(s->skin);
  for (int i = 0; s->clip && i < s->nclip; i++) {
    for (u32 k = 0; k < s->clip[i].nchan; k++) {
      free(s->clip[i].chan[k].time);
      free(s->clip[i].chan[k].val);
    }
    free(s->clip[i].chan);
  }
  free(s->clip);
  memset(s, 0, sizeof(*s));
}

void g3d_model_free(G3dModel *m) {
  G3dSrc owned;
  if (!m)
    return;
  for (int i = 0; i < m->nmesh; i++) {
    g3d_mesh_release(&m->mesh[i]);
    free(m->part[i].pos);
    free(m->part[i].nrm);
    free(m->part[i].jw);
  }
  free(m->mesh);
  free(m->part);
  free(m->order);
  free(m->rest);
  /* The rest is laid out as the loaders' form; free it the same way. */
  memset(&owned, 0, sizeof(owned));
  owned.tex = m->tex;
  owned.ntex = m->ntex;
  owned.node = m->node;
  owned.skin = m->skin;
  owned.nskin = m->nskin;
  owned.clip = m->clip;
  owned.nclip = m->nclip;
  g3d_src_free(&owned, true);
  free(m);
}

/* Checks what the loaders could not: indices in range. */
static bool src_ok(const G3dSrc *s) {
  for (int i = 0; i < s->nnode; i++)
    if (s->node[i].parent < -1 || s->node[i].parent >= s->nnode)
      return false;
  for (int i = 0; i < s->nskin; i++) {
    if (s->skin[i].njoints < 1 || s->skin[i].njoints > 256)
      return false;
    for (int j = 0; j < s->skin[i].njoints; j++)
      if (s->skin[i].joint[j] < 0 || s->skin[i].joint[j] >= s->nnode)
        return false;
  }
  for (int i = 0; i < s->npart; i++) {
    const G3dSrcPart *p = &s->part[i];
    if (p->node < -1 || p->node >= s->nnode || p->skin < -1 ||
        p->skin >= s->nskin || p->tex < -1 || p->tex >= s->ntex ||
        !p->nv || p->nv > 65535u || !p->ni || p->ni % 3u ||
        (p->skin >= 0 && !p->jw))
      return false;
    for (u32 k = 0; k < p->ni; k++)
      if (p->idx[k] >= p->nv)
        return false;
    for (u32 v = 0; p->skin >= 0 && v < p->nv; v++)
      for (int k = 0; k < 4; k++)
        if (p->jw[v * 8 + 4 + k] &&
            p->jw[v * 8 + k] >= s->skin[p->skin].njoints)
          return false;
  }
  for (int i = 0; i < s->nclip; i++)
    for (u32 k = 0; k < s->clip[i].nchan; k++)
      if (s->clip[i].chan[k].node < 0 || s->clip[i].chan[k].node >= s->nnode)
        return false;
  return true;
}

G3dModel *g3d_model_build(G3dSrc *src) {
  G3dModel *md;
  Vec3 *t = NULL, *sc = NULL;
  float(*r)[4] = NULL;
  bool ok = true;

  if (!src_ok(src)) {
    g3d_fail("the model refers to parts it does not have");
    return NULL;
  }
  if (!src->npart) {
    g3d_fail("the model has no triangles");
    return NULL;
  }
  md = calloc(1, sizeof(*md));
  if (!md) {
    g3d_fail("out of memory");
    return NULL;
  }
  /* The model takes the textures, nodes, skins and clips. */
  md->tex = src->tex, md->ntex = src->ntex;
  md->node = src->node, md->nnode = src->nnode;
  md->skin = src->skin, md->nskin = src->nskin;
  md->clip = src->clip, md->nclip = src->nclip;
  src->tex = NULL, src->node = NULL, src->skin = NULL, src->clip = NULL;
  src->ntex = src->nnode = src->nskin = src->nclip = 0;

  md->mesh = calloc((size_t)src->npart, sizeof(G3dMesh));
  md->part = calloc((size_t)src->npart, sizeof(G3dPart));
  md->order = malloc((size_t)(md->nnode ? md->nnode : 1) * sizeof(int));
  md->rest = malloc((size_t)(md->nnode ? md->nnode : 1) * sizeof(Mat4));
  t = malloc((size_t)(md->nnode ? md->nnode : 1) * sizeof(Vec3));
  sc = malloc((size_t)(md->nnode ? md->nnode : 1) * sizeof(Vec3));
  r = malloc((size_t)(md->nnode ? md->nnode : 1) * sizeof(*r));
  if (!md->mesh || !md->part || !md->order || !md->rest || !t || !sc || !r) {
    g3d_fail("out of memory");
    ok = false;
  } else if (!node_order(md->node, md->nnode, md->order)) {
    g3d_fail("the model's nodes are their own parents");
    ok = false;
  }
  if (ok) {
    for (int i = 0; i < md->nnode; i++) {
      t[i] = md->node[i].t;
      sc[i] = md->node[i].s;
      memcpy(r[i], md->node[i].r, sizeof(r[i]));
    }
    world_matrices(md, t, (const float(*)[4])r, sc, md->rest);
    md->animated = md->nclip > 0;
    for (int i = 0; i < src->npart; i++)
      if (src->part[i].skin >= 0)
        md->animated = true;
  }
  md->lo = vec3(1e30f, 1e30f, 1e30f);
  md->hi = vec3(-1e30f, -1e30f, -1e30f);

  for (int i = 0; ok && i < src->npart; i++) {
    const G3dSrcPart *sp = &src->part[i];
    G3dMesh *m = &md->mesh[md->nmesh];
    G3dPart *p = &md->part[md->nmesh];
    const bool skinned = sp->skin >= 0;
    const bool baked = !md->animated && !skinned;
    Mat4 node = sp->node >= 0 ? md->rest[sp->node] : mat4_identity();
    float nm[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

    if (!g3d_mesh_init(m, sp->nv, sp->ni)) {
      ok = false;
      break;
    }
    m->in_model = true;
    m->tex = sp->tex >= 0 ? md->tex[sp->tex] : NULL;
    m->blend = sp->blend;
    m->cutoff = sp->cutoff;
    m->cull = !sp->double_sided;
    p->node = baked || skinned ? -1 : sp->node;
    p->skin = sp->skin;
    if (baked) {
      /* The normal matrix: cofactors, as the shader renormalises. */
      const float(*a)[4] = node.m;
      nm[0][0] = a[1][1] * a[2][2] - a[1][2] * a[2][1];
      nm[0][1] = a[1][2] * a[2][0] - a[1][0] * a[2][2];
      nm[0][2] = a[1][0] * a[2][1] - a[1][1] * a[2][0];
      nm[1][0] = a[0][2] * a[2][1] - a[0][1] * a[2][2];
      nm[1][1] = a[0][0] * a[2][2] - a[0][2] * a[2][0];
      nm[1][2] = a[0][1] * a[2][0] - a[0][0] * a[2][1];
      nm[2][0] = a[0][1] * a[1][2] - a[0][2] * a[1][1];
      nm[2][1] = a[0][2] * a[1][0] - a[0][0] * a[1][2];
      nm[2][2] = a[0][0] * a[1][1] - a[0][1] * a[1][0];
      /* A mirrored node (negative scale) turns its triangles' winding
       * round as well as its normals. */
      if (a[0][0] * nm[0][0] + a[0][1] * nm[0][1] + a[0][2] * nm[0][2] < 0.0f) {
        for (int y = 0; y < 3; y++)
          for (int x = 0; x < 3; x++)
            nm[y][x] = -nm[y][x];
        m->cull = false;
      }
    }

    for (u32 v = 0; v < sp->nv; v++) {
      G3dGpuVtx *o = &m->vtx[v];
      const float *ps = &sp->pos[v * 3], *ns = &sp->nrm[v * 3];
      Vec3 pw = baked ? tf_point(&node, ps) : vec3(ps[0], ps[1], ps[2]);
      Vec3 n = vec3(ns[0], ns[1], ns[2]);
      if (baked)
        n = vec3(nm[0][0] * n.x + nm[0][1] * n.y + nm[0][2] * n.z,
                 nm[1][0] * n.x + nm[1][1] * n.y + nm[1][2] * n.z,
                 nm[2][0] * n.x + nm[2][1] * n.y + nm[2][2] * n.z);
      n = sp->unlit ? vec3(0, 0, 0) : vec3_normalize(n);
      o->pos[0] = pw.x;
      o->pos[1] = pw.y;
      o->pos[2] = pw.z;
      o->pos[3] = 1.0f;
      o->uv[0] = sp->uv[v * 2];
      o->uv[1] = sp->uv[v * 2 + 1];
      memcpy(o->col, &sp->col[v * 4], 4 * sizeof(float));
      o->nrm[0] = n.x;
      o->nrm[1] = n.y;
      o->nrm[2] = n.z;
      if (!skinned)
        grow(md, sp->node >= 0 && !baked ? tf_point(&node, ps) : pw);
    }
    memcpy(m->idx, sp->idx, sp->ni * sizeof(u16));
    g3d_mesh_done(m);

    if (skinned) {
      p->pos = malloc(sp->nv * 3u * sizeof(s32));
      p->nrm = malloc(sp->nv * 3u * sizeof(s16));
      p->jw = malloc(sp->nv * 8u);
      if (!p->pos || !p->nrm || !p->jw) {
        g3d_fail("out of memory");
        md->nmesh++;
        ok = false;
        break;
      }
      for (u32 v = 0; v < sp->nv * 3u; v++) {
        float n = m->lit ? sp->nrm[v] : 0.0f;
        p->pos[v] = fixq(sp->pos[v], 4096.0f);
        p->nrm[v] = (s16)fixq(n < -1.0f ? -1.0f : n > 1.0f ? 1.0f : n, 16383.0f);
      }
      memcpy(p->jw, sp->jw, sp->nv * 8u);
      skin_part(md, p, md->rest, m);
      grow(md, vec3_sub(m->centre, vec3(m->radius, m->radius, m->radius)));
      grow(md, vec3_add(m->centre, vec3(m->radius, m->radius, m->radius)));
    }
    md->triangles += (int)(sp->ni / 3u);
    md->nmesh++;
  }
  free(t);
  free(sc);
  free(r);
  if (!ok) {
    g3d_model_free(md);
    return NULL;
  }
  return md;
}

/* ---- The .g3d format ------------------------------------------------------
 * Little-endian, every block a multiple of 4 bytes:
 *
 *   "G3DM", u32 version (1)
 *   u32 textures; each: u16 width, height, image width, height; u8 mipmap
 *     levels after the first, wrap (bit 0 repeats across, bit 1 down),
 *     flags (bit 0 smooth), 0; u32 bytes; the tiled RGBA8 levels (the
 *     PICA200's layout, as app_g3d.c's tile()), padded to 4
 *   u32 nodes; each: char name[32]; s32 parent; f32 t[3], r[4], s[3]
 *   u32 skins; each: u32 joints; s32 node[joints]; f32 ibm[joints][16]
 *     (row-major)
 *   u32 parts; each: s32 node, skin, texture; u8 blend, cutoff, unlit,
 *     double-sided; u32 vertices, indices; f32 position[v][3],
 *     normal[v][3], uv[v][2] (t = 1 - v), colour[v][4] (sRGB, alpha);
 *     skinned: u8 joints and weights[v][8]; u16 index[i], padded to 4
 *   u32 clips; each: char name[32]; f32 length; u32 channels; each: s32
 *     node; u8 path (0 t, 1 r, 2 s), interpolation (0 linear, 1 step,
 *     2 cubic), 0, 0; u32 keys; f32 time[keys]; f32 value[keys][n], n
 *     3 or 4 (three times that for cubic) */

typedef struct {
  const u8 *p;
  size_t left;
  bool bad;
} Rd;

static const void *take(Rd *r, size_t n) {
  const void *p = r->p;
  size_t padded = (n + 3u) & ~(size_t)3u;
  if (r->bad || padded > r->left) {
    r->bad = true;
    return NULL;
  }
  r->p += padded;
  r->left -= padded;
  return p;
}

static u32 rd32(Rd *r) {
  const u8 *p = take(r, 4);
  return p ? (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
                 ((u32)p[3] << 24)
           : 0;
}

/* `n` bytes copied into a new block (freed with the source). */
static void *dup(Rd *r, size_t n) {
  const void *p = take(r, n);
  void *o = p ? malloc(n ? n : 1u) : NULL;
  if (p && !o)
    r->bad = true;
  if (o)
    memcpy(o, p, n);
  return o;
}

static bool count_ok(Rd *r, u32 n, u32 each) {
  if (r->bad || (u64)n * each > r->left) {
    r->bad = true;
    return false;
  }
  return true;
}

static bool read_g3d(const u8 *data, size_t size, G3dSrc *s) {
  Rd rd = {data, size, false}, *r = &rd;
  u32 n;

  memset(s, 0, sizeof(*s));
  take(r, 4);
  if (rd32(r) != 1u) {
    g3d_fail("a .g3d file of a version this SDK does not read");
    return false;
  }

  n = rd32(r);
  if (count_ok(r, n, 12)) {
    s->tex = calloc(n ? n : 1u, sizeof(G3dTexture *));
    if (!s->tex)
      r->bad = true;
  }
  for (u32 i = 0; !r->bad && i < n; i++) {
    const u8 *h = take(r, 12);
    u32 bytes = rd32(r);
    const u8 *d = take(r, bytes);
    G3dTexture *t;
    if (!h || !d)
      break;
    t = g3d_texture_from_tiled(d, bytes, h[0] | (h[1] << 8), h[2] | (h[3] << 8),
                               h[4] | (h[5] << 8), h[6] | (h[7] << 8), h[8]);
    if (!t) {
      g3d_src_free(s, true);
      return false;
    }
    t->wrap_s = (h[9] & 1u) ? G3D_WRAP_REPEAT : G3D_WRAP_CLAMP;
    t->wrap_t = (h[9] & 2u) ? G3D_WRAP_REPEAT : G3D_WRAP_CLAMP;
    t->smooth = (h[10] & 1u) != 0;
    s->tex[s->ntex++] = t;
  }

  n = rd32(r);
  if (count_ok(r, n, 72)) {
    s->node = calloc(n ? n : 1u, sizeof(G3dNode));
    if (!s->node)
      r->bad = true;
  }
  for (u32 i = 0; !r->bad && i < n; i++) {
    const char *name = take(r, 32);
    const float *f;
    G3dNode *o = &s->node[i];
    o->parent = (int)rd32(r);
    f = take(r, 40);
    if (!name || !f)
      break;
    memcpy(o->name, name, 31);
    o->name[31] = '\0';
    o->t = vec3(f[0], f[1], f[2]);
    memcpy(o->r, f + 3, sizeof(o->r));
    q_norm(o->r);
    o->s = vec3(f[7], f[8], f[9]);
    s->nnode++;
  }

  n = rd32(r);
  if (count_ok(r, n, 4)) {
    s->skin = calloc(n ? n : 1u, sizeof(G3dSkin));
    if (!s->skin)
      r->bad = true;
  }
  for (u32 i = 0; !r->bad && i < n; i++) {
    G3dSkin *o = &s->skin[i];
    u32 j = rd32(r);
    if (!count_ok(r, j, 68))
      break;
    o->njoints = (int)j;
    o->joint = dup(r, j * 4u);
    o->ibm = dup(r, j * 64u);
    s->nskin++;
  }

  n = rd32(r);
  if (count_ok(r, n, 28)) {
    s->part = calloc(n ? n : 1u, sizeof(G3dSrcPart));
    if (!s->part)
      r->bad = true;
  }
  for (u32 i = 0; !r->bad && i < n; i++) {
    G3dSrcPart *p = &s->part[i];
    const u8 *f;
    p->node = (int)rd32(r);
    p->skin = (int)rd32(r);
    p->tex = (int)rd32(r);
    f = take(r, 4);
    p->nv = rd32(r);
    p->ni = rd32(r);
    if (!f || !count_ok(r, p->nv, 48) || !count_ok(r, p->ni, 2))
      break;
    s->npart++;
    p->blend = f[0] <= G3D_ADD ? f[0] : G3D_OPAQUE;
    p->cutoff = f[1];
    p->unlit = f[2] != 0;
    p->double_sided = f[3] != 0;
    p->pos = dup(r, p->nv * 12u);
    p->nrm = dup(r, p->nv * 12u);
    p->uv = dup(r, p->nv * 8u);
    p->col = dup(r, p->nv * 16u);
    if (p->skin >= 0)
      p->jw = dup(r, p->nv * 8u);
    p->idx = dup(r, p->ni * 2u);
  }

  n = rd32(r);
  if (count_ok(r, n, 44)) {
    s->clip = calloc(n ? n : 1u, sizeof(G3dClip));
    if (!s->clip)
      r->bad = true;
  }
  for (u32 i = 0; !r->bad && i < n; i++) {
    G3dClip *c = &s->clip[i];
    const char *name = take(r, 32);
    const float *len = take(r, 4);
    u32 nc = rd32(r);
    if (!name || !len || !count_ok(r, nc, 12))
      break;
    s->nclip++;
    memcpy(c->name, name, 31);
    c->name[31] = '\0';
    c->length = *len;
    c->chan = calloc(nc ? nc : 1u, sizeof(G3dChan));
    if (!c->chan) {
      r->bad = true;
      break;
    }
    for (u32 k = 0; !r->bad && k < nc; k++) {
      G3dChan *ch = &c->chan[k];
      const u8 *f;
      u32 comps, per;
      ch->node = (int)rd32(r);
      f = take(r, 4);
      ch->nkeys = rd32(r);
      if (!f || !ch->nkeys || !count_ok(r, ch->nkeys, 4))
        break;
      ch->path = f[0] <= G3D_PATH_S ? f[0] : G3D_PATH_T;
      ch->interp = f[1] <= G3D_INTERP_CUBIC ? f[1] : G3D_INTERP_LINEAR;
      comps = ch->path == G3D_PATH_R ? 4u : 3u;
      per = ch->interp == G3D_INTERP_CUBIC ? 3u : 1u;
      c->nchan++;
      ch->time = dup(r, ch->nkeys * 4u);
      if (!count_ok(r, ch->nkeys, comps * per * 4u))
        break;
      ch->val = dup(r, ch->nkeys * comps * per * 4u);
    }
  }
  if (r->bad) {
    g3d_src_free(s, true);
    g3d_fail("the .g3d file is cut short or broken");
    return false;
  }
  return true;
}

/* ---- Loading ------------------------------------------------------------- */

static G3dModel *load(const void *data, size_t size, const char *path) {
  G3dSrc src;
  G3dModel *m;
  bool ok = size >= 8 && !memcmp(data, "G3DM", 4)
                ? read_g3d(data, size, &src)
                : g3d_gltf_read(data, size, path, &src);
  if (!ok)
    return NULL;
  m = g3d_model_build(&src);
  g3d_src_free(&src, true); /* whatever the model did not take */
  return m;
}

G3dModel *g3d_model_load_memory(const void *data, size_t size) {
  if (!data || !size) {
    g3d_fail("no model data");
    return NULL;
  }
  return load(data, size, NULL);
}

G3dModel *g3d_model_load(const char *path) {
  size_t size = 0;
  void *data = path ? fs_read_file(path, &size) : NULL;
  G3dModel *m;
  if (!data) {
    g3d_fail("cannot read the model file");
    return NULL;
  }
  m = load(data, size, path);
  free(data);
  return m;
}

/* ---- Models ---------------------------------------------------------------- */

int g3d_model_mesh_count(const G3dModel *m) { return m ? m->nmesh : 0; }

G3dMesh *g3d_model_mesh(const G3dModel *m, int i) {
  return m && i >= 0 && i < m->nmesh ? &m->mesh[i] : NULL;
}

void g3d_model_bounds(const G3dModel *m, Vec3 *min, Vec3 *max) {
  if (min)
    *min = m ? m->lo : vec3(0, 0, 0);
  if (max)
    *max = m ? m->hi : vec3(0, 0, 0);
}

int g3d_model_triangles(const G3dModel *m) { return m ? m->triangles : 0; }

int g3d_model_node_count(const G3dModel *m) { return m ? m->nnode : 0; }

const char *g3d_model_node_name(const G3dModel *m, int i) {
  return m && i >= 0 && i < m->nnode ? m->node[i].name : "";
}

static bool same_name(const char *a, const char *b) {
  for (; *a && *b; a++, b++)
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
      return false;
  return !*a && !*b;
}

static bool has_name(const char *hay, const char *needle) {
  size_t n = strlen(needle);
  if (!n)
    return false;
  for (; *hay; hay++) {
    size_t k = 0;
    while (k < n && hay[k] &&
           tolower((unsigned char)hay[k]) == tolower((unsigned char)needle[k]))
      k++;
    if (k == n)
      return true;
  }
  return false;
}

int g3d_model_node_find(const G3dModel *m, const char *name) {
  for (int i = 0; m && name && i < m->nnode; i++)
    if (same_name(m->node[i].name, name))
      return i;
  return -1;
}

Mat4 g3d_model_node_matrix(const G3dModel *m, int i) {
  return m && i >= 0 && i < m->nnode ? m->rest[i] : mat4_identity();
}

int g3d_model_clip_count(const G3dModel *m) { return m ? m->nclip : 0; }

const char *g3d_model_clip_name(const G3dModel *m, int c) {
  return m && c >= 0 && c < m->nclip ? m->clip[c].name : "";
}

float g3d_model_clip_length(const G3dModel *m, int c) {
  return m && c >= 0 && c < m->nclip ? m->clip[c].length : 0.0f;
}

int g3d_model_clip_find(const G3dModel *m, const char *name) {
  for (int i = 0; m && name && i < m->nclip; i++)
    if (same_name(m->clip[i].name, name))
      return i;
  for (int i = 0; m && name && i < m->nclip; i++)
    if (has_name(m->clip[i].name, name))
      return i;
  return -1;
}

void g3d_draw_model(const G3dModel *m, const Mat4 *transform) {
  Mat4 t = transform ? *transform : mat4_identity();
  if (!m)
    return;
  for (int i = 0; i < m->nmesh; i++) {
    if (m->part[i].node >= 0) {
      Mat4 w = mat4_mul(t, m->rest[m->part[i].node]);
      g3d_draw(&m->mesh[i], &w);
    } else {
      g3d_draw(&m->mesh[i], &t);
    }
  }
}

/* ---- Animators ------------------------------------------------------------ */

void g3d_animator_free(G3dAnimator *a) {
  if (!a)
    return;
  for (int i = 0; a->mesh && i < a->m->nmesh; i++)
    free(a->mesh[i].base);
  free(a->mesh);
  free(a->world);
  free(a->t);
  free(a->s);
  free(a->r);
  free(a->bt);
  free(a->bs);
  free(a->br);
  free(a);
}

static void pose_rest(const G3dModel *m, Vec3 *t, float (*r)[4], Vec3 *s) {
  for (int i = 0; i < m->nnode; i++) {
    t[i] = m->node[i].t;
    s[i] = m->node[i].s;
    memcpy(r[i], m->node[i].r, sizeof(r[i]));
  }
}

G3dAnimator *g3d_animator_new(const G3dModel *m) {
  G3dAnimator *a;
  size_t nn;
  if (!m) {
    g3d_fail("no model");
    return NULL;
  }
  nn = (size_t)(m->nnode ? m->nnode : 1);
  a = calloc(1, sizeof(*a));
  if (!a) {
    g3d_fail("out of memory");
    return NULL;
  }
  a->m = m;
  a->clip = a->from = -1;
  a->speed = 1.0f;
  a->mesh = calloc((size_t)(m->nmesh ? m->nmesh : 1), sizeof(G3dMesh));
  a->world = malloc(nn * sizeof(Mat4));
  a->t = malloc(nn * sizeof(Vec3));
  a->s = malloc(nn * sizeof(Vec3));
  a->r = malloc(nn * sizeof(*a->r));
  a->bt = malloc(nn * sizeof(Vec3));
  a->bs = malloc(nn * sizeof(Vec3));
  a->br = malloc(nn * sizeof(*a->br));
  if (!a->mesh || !a->world || !a->t || !a->s || !a->r || !a->bt || !a->bs ||
      !a->br) {
    g3d_animator_free(a);
    g3d_fail("out of memory");
    return NULL;
  }
  memcpy(a->world, m->rest, (size_t)m->nnode * sizeof(Mat4));
  pose_rest(m, a->t, a->r, a->s);
  /* Each skinned part gets vertices of its own to pose. */
  for (int i = 0; i < m->nmesh; i++) {
    const G3dMesh *src = &m->mesh[i];
    size_t bytes = (size_t)src->nv * sizeof(G3dGpuVtx) + src->ni * 2u;
    if (m->part[i].skin < 0)
      continue;
    a->mesh[i] = *src;
    a->mesh[i].base = memalign(16, bytes + 16u);
    if (!a->mesh[i].base) {
      g3d_animator_free(a);
      g3d_fail("out of memory");
      return NULL;
    }
    memcpy(a->mesh[i].base, src->base, bytes);
    a->mesh[i].vtx = (G3dGpuVtx *)a->mesh[i].base;
    a->mesh[i].idx = (u16 *)(a->mesh[i].base + (size_t)src->nv * sizeof(G3dGpuVtx));
  }
  return a;
}

void g3d_animator_play(G3dAnimator *a, int clip, bool loop, float fade) {
  if (!a)
    return;
  if (clip < -1 || clip >= a->m->nclip)
    clip = -1;
  if (clip == a->clip && !a->done) {
    a->loop = loop;
    return;
  }
  /* Fades go from the pose as it stands now. */
  memcpy(a->bt, a->t, (size_t)a->m->nnode * sizeof(Vec3));
  memcpy(a->bs, a->s, (size_t)a->m->nnode * sizeof(Vec3));
  memcpy(a->br, a->r, (size_t)a->m->nnode * sizeof(*a->r));
  a->from = a->clip;
  a->clip = clip;
  a->loop = loop;
  a->time = 0.0f;
  a->done = false;
  a->posed = false;
  a->fade = 0.0f;
  a->fade_len = fade > 0.0f ? fade : 0.0f;
}

void g3d_animator_speed(G3dAnimator *a, float speed) {
  if (a)
    a->speed = speed;
}

int g3d_animator_clip(const G3dAnimator *a) { return a ? a->clip : -1; }
float g3d_animator_time(const G3dAnimator *a) { return a ? a->time : 0.0f; }
bool g3d_animator_done(const G3dAnimator *a) { return a && a->done; }

Mat4 g3d_animator_node_matrix(const G3dAnimator *a, int node) {
  return a && node >= 0 && node < a->m->nnode ? a->world[node]
                                              : mat4_identity();
}

/* The key at or before `t` and how far towards the next one. */
static u32 key_at(const G3dChan *c, float t, float *frac) {
  u32 lo = 0, hi = c->nkeys - 1u;
  *frac = 0.0f;
  if (c->nkeys < 2u || t <= c->time[0])
    return 0;
  if (t >= c->time[hi])
    return hi;
  while (hi - lo > 1u) {
    u32 mid = (lo + hi) / 2u;
    if (c->time[mid] <= t)
      lo = mid;
    else
      hi = mid;
  }
  {
    float span = c->time[lo + 1u] - c->time[lo];
    *frac = span > 0.0f ? (t - c->time[lo]) / span : 0.0f;
  }
  return lo;
}

/* One channel's value at `t` (glTF 2.0, Appendix C for cubic splines). */
static void sample(const G3dChan *c, float t, float out[4]) {
  const u32 comps = c->path == G3D_PATH_R ? 4u : 3u;
  float f;
  u32 k = key_at(c, t, &f);

  if (c->interp == G3D_INTERP_CUBIC) {
    const float *v0 = c->val + (k * 3u + 1u) * comps;
    if (f <= 0.0f || k + 1u >= c->nkeys) {
      memcpy(out, v0, comps * sizeof(float));
    } else {
      const float *b0 = c->val + (k * 3u + 2u) * comps;
      const float *a1 = c->val + ((k + 1u) * 3u) * comps;
      const float *v1 = c->val + ((k + 1u) * 3u + 1u) * comps;
      float dt = c->time[k + 1u] - c->time[k], f2 = f * f, f3 = f2 * f;
      float h00 = 2 * f3 - 3 * f2 + 1, h10 = (f3 - 2 * f2 + f) * dt;
      float h01 = -2 * f3 + 3 * f2, h11 = (f3 - f2) * dt;
      for (u32 i = 0; i < comps; i++)
        out[i] = h00 * v0[i] + h10 * b0[i] + h01 * v1[i] + h11 * a1[i];
    }
  } else {
    const float *v0 = c->val + k * comps;
    if (c->interp == G3D_INTERP_STEP || f <= 0.0f || k + 1u >= c->nkeys) {
      memcpy(out, v0, comps * sizeof(float));
    } else if (c->path == G3D_PATH_R) {
      q_nlerp(out, v0, v0 + 4, f);
      return;
    } else {
      for (u32 i = 0; i < comps; i++)
        out[i] = v0[i] + (v0[comps + i] - v0[i]) * f;
    }
  }
  if (c->path == G3D_PATH_R)
    q_norm(out);
}

void g3d_animator_update(G3dAnimator *a, float dt) {
  const G3dModel *m;
  bool still;
  if (!a)
    return;
  m = a->m;
  if (a->clip >= 0 && !a->done) {
    float len = m->clip[a->clip].length;
    a->time += dt * a->speed;
    if (a->loop && len > 0.0f) {
      a->time = fmodf(a->time, len);
      if (a->time < 0.0f)
        a->time += len;
    } else if (a->time >= len) {
      a->time = len;
      a->done = true;
    } else if (a->time < 0.0f) {
      a->time = 0.0f;
    }
  }

  /* No clip moving and no fade: the pose stands still, so once it has been
   * worked out (skinning is most of the cost) there is nothing to do. */
  still = (a->clip < 0 || a->done) && a->fade >= a->fade_len;
  if (still && a->posed)
    return;

  pose_rest(m, a->t, a->r, a->s);
  if (a->clip >= 0) {
    const G3dClip *c = &m->clip[a->clip];
    for (u32 i = 0; i < c->nchan; i++) {
      const G3dChan *ch = &c->chan[i];
      float v[4];
      sample(ch, a->time, v);
      if (ch->path == G3D_PATH_T)
        a->t[ch->node] = vec3(v[0], v[1], v[2]);
      else if (ch->path == G3D_PATH_S)
        a->s[ch->node] = vec3(v[0], v[1], v[2]);
      else
        memcpy(a->r[ch->node], v, sizeof(a->r[0]));
    }
  }
  if (a->fade < a->fade_len) {
    float w = a->fade / a->fade_len;
    for (int i = 0; i < m->nnode; i++) {
      a->t[i] = vec3_lerp(a->bt[i], a->t[i], w);
      a->s[i] = vec3_lerp(a->bs[i], a->s[i], w);
      q_nlerp(a->r[i], a->br[i], a->r[i], w);
    }
    a->fade += dt > 0.0f ? dt : 0.0f;
  }

  world_matrices(m, a->t, (const float(*)[4])a->r, a->s, a->world);
  for (int i = 0; i < m->nmesh; i++)
    if (m->part[i].skin >= 0 && a->mesh[i].base)
      skin_part(m, &m->part[i], a->world, &a->mesh[i]);
  a->posed = still;
}

void g3d_draw_animator(const G3dAnimator *a, const Mat4 *transform) {
  Mat4 t = transform ? *transform : mat4_identity();
  const G3dModel *m;
  if (!a)
    return;
  m = a->m;
  for (int i = 0; i < m->nmesh; i++) {
    if (m->part[i].skin >= 0) {
      G3dMesh *sk = &a->mesh[i];
      /* Restyling the model's part (g3d_mesh_ calls) carries over. */
      sk->tex = m->mesh[i].tex;
      sk->blend = m->mesh[i].blend;
      sk->alpha = m->mesh[i].alpha;
      sk->cull = m->mesh[i].cull;
      sk->lit = m->mesh[i].lit;
      g3d_draw(sk, &t);
    } else if (m->part[i].node >= 0) {
      Mat4 w = mat4_mul(t, a->world[m->part[i].node]);
      g3d_draw(&m->mesh[i], &w);
    } else {
      g3d_draw(&m->mesh[i], &t);
    }
  }
}
