/* glTF 2.0 for g3d_model_load() (aurora_3d.h), read with cgltf (lib/cgltf,
 * built by app_cgltf.c) into the loaders' common form (G3dSrc), which
 * app_g3d_model.c builds a model from. sdk/g3dconv.py does the same on a PC
 * and writes it to a .g3d file; the two follow the same rules:
 *
 * - every node, with its rest pose (a matrix split into move, turn and
 *   scale), and every node of the scene with a mesh gives one part per
 *   triangle primitive (strips and fans unrolled, broken triangles dropped),
 *   in the node's own space;
 * - normals from the file, or each vertex's faces' when it has none;
 * - colour: base colour factor x vertex colour + emission, to sRGB; alpha
 *   the factor's and the vertex's;
 * - texture coordinates of the base colour texture's set, t = 1 - v;
 * - up to four joints a vertex, weights rounded to add up to 255;
 * - animation channels moving a node's translation, rotation or scale. */
#include "app_g3d.h"

#include "cgltf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *result_text(cgltf_result r) {
  switch (r) {
    case cgltf_result_data_too_short: return "the model file is cut short";
    case cgltf_result_unknown_format: return "not a glTF, .glb or .g3d file";
    case cgltf_result_invalid_json:   return "the model's JSON is broken";
    case cgltf_result_invalid_gltf:   return "the model breaks the glTF rules";
    case cgltf_result_file_not_found: return "a file the model needs is missing";
    case cgltf_result_io_error:       return "a file the model needs could not be read";
    case cgltf_result_out_of_memory:  return "out of memory";
    case cgltf_result_legacy_gltf:    return "glTF 1.0 is not supported";
    default:                          return "the model could not be read";
  }
}

static const cgltf_accessor *attr(const cgltf_primitive *p,
                                  cgltf_attribute_type t, int index) {
  for (cgltf_size i = 0; i < p->attributes_count; i++)
    if (p->attributes[i].type == t && p->attributes[i].index == index)
      return p->attributes[i].data;
  return NULL;
}

static bool usable(const cgltf_primitive *p) {
  const cgltf_accessor *pos = attr(p, cgltf_attribute_type_position, 0);
  return (p->type == cgltf_primitive_type_triangles ||
          p->type == cgltf_primitive_type_triangle_strip ||
          p->type == cgltf_primitive_type_triangle_fan) &&
         pos && pos->count >= 3 && pos->count <= 65535u;
}

/* The primitive's triangles, three vertex numbers each (free() them), with
 * strips and fans unrolled and broken triangles dropped; NULL for none. */
static u32 *triangles(const cgltf_primitive *p, u32 nverts, u32 *ntri) {
  u32 n = p->indices ? (u32)p->indices->count : nverts;
  u32 nt = p->type == cgltf_primitive_type_triangles ? n / 3u
           : n >= 3u                                   ? n - 2u
                                                       : 0u;
  u32 *out = nt ? malloc(nt * 3u * sizeof(u32)) : NULL, k = 0;

  *ntri = 0;
  if (!out)
    return NULL;
  for (u32 t = 0; t < nt; t++) {
    u32 c[3], s[3];
    if (p->type == cgltf_primitive_type_triangles) {
      s[0] = t * 3u, s[1] = t * 3u + 1u, s[2] = t * 3u + 2u;
    } else if (p->type == cgltf_primitive_type_triangle_strip) {
      s[0] = t, s[1] = t + 1u + (t & 1u), s[2] = t + 2u - (t & 1u);
    } else {
      s[0] = 0, s[1] = t + 1u, s[2] = t + 2u;
    }
    for (int i = 0; i < 3; i++)
      c[i] = p->indices ? (u32)cgltf_accessor_read_index(p->indices, s[i])
                        : s[i];
    if (c[0] >= nverts || c[1] >= nverts || c[2] >= nverts || c[0] == c[1] ||
        c[1] == c[2] || c[0] == c[2])
      continue;
    out[k++] = c[0];
    out[k++] = c[1];
    out[k++] = c[2];
  }
  *ntri = k / 3u;
  if (!k) {
    free(out);
    return NULL;
  }
  return out;
}

static bool in_scene(const cgltf_data *d, const cgltf_node *n) {
  const cgltf_scene *sc = d->scene ? d->scene : d->scenes_count ? d->scenes : 0;
  const cgltf_node *root = n;
  if (!sc)
    return true;
  while (root->parent)
    root = root->parent;
  for (cgltf_size i = 0; i < sc->nodes_count; i++)
    if (sc->nodes[i] == root)
      return true;
  return false;
}

/* glTF's column-major 4x4 as a Mat4. */
static Mat4 from_gltf(const float m[16]) {
  Mat4 o;
  for (int r = 0; r < 4; r++)
    for (int c = 0; c < 4; c++)
      o.m[r][c] = m[c * 4 + r];
  return o;
}

/* A node's rest pose; a matrix is split into move, turn and scale (no
 * shear), a mirroring one by a negative x scale. */
static void node_rest(const cgltf_node *n, G3dNode *o) {
  o->t = vec3(0, 0, 0);
  o->s = vec3(1, 1, 1);
  o->r[0] = o->r[1] = o->r[2] = 0.0f;
  o->r[3] = 1.0f;
  if (n->has_matrix) {
    Mat4 m = from_gltf(n->matrix);
    float sx = vec3_length(vec3(m.m[0][0], m.m[1][0], m.m[2][0]));
    float sy = vec3_length(vec3(m.m[0][1], m.m[1][1], m.m[2][1]));
    float sz = vec3_length(vec3(m.m[0][2], m.m[1][2], m.m[2][2]));
    float a[3][3], tr, *q = o->r;
    float det = m.m[0][0] * (m.m[1][1] * m.m[2][2] - m.m[1][2] * m.m[2][1]) -
                m.m[0][1] * (m.m[1][0] * m.m[2][2] - m.m[1][2] * m.m[2][0]) +
                m.m[0][2] * (m.m[1][0] * m.m[2][1] - m.m[1][1] * m.m[2][0]);
    if (det < 0.0f)
      sx = -sx;
    o->t = vec3(m.m[0][3], m.m[1][3], m.m[2][3]);
    o->s = vec3(sx, sy, sz);
    for (int r = 0; r < 3; r++) {
      a[r][0] = sx != 0.0f ? m.m[r][0] / sx : 0.0f;
      a[r][1] = sy != 0.0f ? m.m[r][1] / sy : 0.0f;
      a[r][2] = sz != 0.0f ? m.m[r][2] / sz : 0.0f;
    }
    /* Shepperd's method. */
    tr = a[0][0] + a[1][1] + a[2][2];
    if (tr > 0.0f) {
      float k = 0.5f / sqrtf(tr + 1.0f);
      q[3] = 0.25f / k;
      q[0] = (a[2][1] - a[1][2]) * k;
      q[1] = (a[0][2] - a[2][0]) * k;
      q[2] = (a[1][0] - a[0][1]) * k;
    } else if (a[0][0] > a[1][1] && a[0][0] > a[2][2]) {
      float k = 2.0f * sqrtf(1.0f + a[0][0] - a[1][1] - a[2][2]);
      q[3] = (a[2][1] - a[1][2]) / k;
      q[0] = 0.25f * k;
      q[1] = (a[0][1] + a[1][0]) / k;
      q[2] = (a[0][2] + a[2][0]) / k;
    } else if (a[1][1] > a[2][2]) {
      float k = 2.0f * sqrtf(1.0f + a[1][1] - a[0][0] - a[2][2]);
      q[3] = (a[0][2] - a[2][0]) / k;
      q[0] = (a[0][1] + a[1][0]) / k;
      q[1] = 0.25f * k;
      q[2] = (a[1][2] + a[2][1]) / k;
    } else {
      float k = 2.0f * sqrtf(1.0f + a[2][2] - a[0][0] - a[1][1]);
      q[3] = (a[1][0] - a[0][1]) / k;
      q[0] = (a[0][2] + a[2][0]) / k;
      q[1] = (a[1][2] + a[2][1]) / k;
      q[2] = 0.25f * k;
    }
    return;
  }
  if (n->has_translation)
    o->t = vec3(n->translation[0], n->translation[1], n->translation[2]);
  if (n->has_scale)
    o->s = vec3(n->scale[0], n->scale[1], n->scale[2]);
  if (n->has_rotation) {
    float l = 0.0f;
    for (int i = 0; i < 4; i++)
      l += n->rotation[i] * n->rotation[i];
    l = l > 1e-12f ? 1.0f / sqrtf(l) : 0.0f;
    for (int i = 0; i < 4; i++)
      o->r[i] = n->rotation[i] * l;
    if (l == 0.0f)
      o->r[3] = 1.0f;
  }
}

/* ---- Textures ------------------------------------------------------------ */

typedef struct {
  const cgltf_data *data;
  const char *dir; /* the model file's folder, NULL for one in memory */
  int *by_image;   /* the texture made from each image, or -1 */
  G3dSrc *src;
} Ctx;

/* The bytes of an image: in a buffer view (.glb), a data: URI, or a file
 * beside the model (.gltf). Returns what to free() in *owned. */
static const u8 *image_bytes(Ctx *c, const cgltf_image *im, size_t *len,
                             void **owned) {
  *owned = NULL;
  if (im->buffer_view && im->buffer_view->buffer->data) {
    const cgltf_buffer_view *bv = im->buffer_view;
    *len = bv->size;
    return (const u8 *)bv->buffer->data + bv->offset;
  }
  if (!im->uri)
    return NULL;
  if (!strncmp(im->uri, "data:", 5)) {
    const char *b64 = strstr(im->uri, ";base64,");
    cgltf_options opt;
    size_t n;
    if (!b64)
      return NULL;
    b64 += 8;
    n = strlen(b64);
    *len = n / 4u * 3u - (n >= 1 && b64[n - 1] == '=') - (n >= 2 && b64[n - 2] == '=');
    memset(&opt, 0, sizeof(opt));
    if (cgltf_load_buffer_base64(&opt, *len, b64, owned) != cgltf_result_success)
      return NULL;
    return *owned;
  }
  if (c->dir) {
    char path[460], name[200]; /* the folder (256) and the name */
    snprintf(name, sizeof(name), "%s", im->uri);
    cgltf_decode_uri(name);
    snprintf(path, sizeof(path), "%s%s", c->dir, name);
    *owned = fs_read_file(path, len);
    return *owned;
  }
  return NULL;
}

/* The index in src->tex of the texture for `tv`, made the first time an
 * image is used; -1 when it cannot be (the part keeps its colours). */
static int texture(Ctx *c, const cgltf_texture_view *tv) {
  const cgltf_texture *tx = tv->texture;
  const cgltf_image *im = tx ? tx->image : NULL;
  size_t idx, len = 0;
  void *owned;
  const u8 *bytes;
  GfxImage *img;
  G3dTexture *t;

  if (!im)
    return -1;
  idx = (size_t)(im - c->data->images);
  if (c->by_image[idx] != -2)
    return c->by_image[idx];
  c->by_image[idx] = -1;
  bytes = image_bytes(c, im, &len, &owned);
  img = bytes ? gfx_image_load_memory(bytes, len) : NULL;
  free(owned);
  if (!img)
    return -1;
  t = g3d_texture_from_image(img);
  gfx_image_free(img);
  if (!t)
    return -1;
  if (tx->sampler) {
    /* GL_CLAMP_TO_EDGE stretches the edge; repeat and mirrored repeat (not
     * offered: it repeats) the default. GL_NEAREST: sharp pixels. */
    t->wrap_s = tx->sampler->wrap_s == 33071 ? G3D_WRAP_CLAMP : G3D_WRAP_REPEAT;
    t->wrap_t = tx->sampler->wrap_t == 33071 ? G3D_WRAP_CLAMP : G3D_WRAP_REPEAT;
    t->smooth = tx->sampler->mag_filter != 9728;
  }
  c->src->tex[c->src->ntex] = t;
  c->by_image[idx] = c->src->ntex++;
  return c->by_image[idx];
}

/* ---- Parts --------------------------------------------------------------- */

static Vec3 read3(const cgltf_accessor *a, cgltf_size i, Vec3 dflt) {
  float f[4] = {dflt.x, dflt.y, dflt.z, 0.0f};
  if (a)
    cgltf_accessor_read_float(a, i, f, 4);
  return vec3(f[0], f[1], f[2]);
}

/* Up to four influences, weights rounded to add up to 255 (as the 3D
 * PlayTest's player.c). */
static void weights(u8 *jw, const cgltf_accessor *ja, const cgltf_accessor *wa,
                    cgltf_size i, cgltf_size njoints) {
  cgltf_uint j[4] = {0, 0, 0, 0};
  float w[4] = {0, 0, 0, 0}, sum = 0.0f;
  int q[4], qs = 0, big = 0;

  memset(jw, 0, 8);
  jw[4] = 255;
  if (!ja || !wa)
    return;
  cgltf_accessor_read_uint(ja, i, j, 4);
  cgltf_accessor_read_float(wa, i, w, 4);
  for (int k = 0; k < 4; k++) {
    if (j[k] >= njoints || !(w[k] > 0.0f))
      w[k] = 0.0f;
    sum += w[k];
  }
  if (!(sum > 1e-6f))
    return;
  for (int k = 0; k < 4; k++) {
    q[k] = (int)(w[k] / sum * 255.0f + 0.5f);
    qs += q[k];
    if (q[k] > q[big])
      big = k;
  }
  q[big] += 255 - qs;
  for (int k = 0; k < 4; k++) {
    jw[k] = (u8)(q[k] ? j[k] : 0);
    jw[4 + k] = (u8)q[k];
  }
}

static bool part(Ctx *c, const cgltf_node *n, const cgltf_primitive *pr,
                 G3dSrcPart *o) {
  const cgltf_data *d = c->data;
  const cgltf_accessor *pos = attr(pr, cgltf_attribute_type_position, 0);
  const cgltf_accessor *nrm = attr(pr, cgltf_attribute_type_normal, 0);
  const cgltf_accessor *col = attr(pr, cgltf_attribute_type_color, 0);
  const cgltf_material *mt = pr->material;
  const cgltf_texture_view *tv = NULL;
  const cgltf_accessor *uv, *ja = NULL, *wa = NULL;
  float base[4] = {0.8f, 0.8f, 0.8f, 1.0f}, emis[3] = {0, 0, 0};
  u32 nv = (u32)pos->count, nt, *tri;

  memset(o, 0, sizeof(*o));
  tri = triangles(pr, nv, &nt);
  if (!tri)
    return true; /* nothing to draw: left out */
  o->node = (int)(n - d->nodes);
  o->skin = n->skin ? (int)(n->skin - d->skins) : -1;
  o->tex = -1;
  o->blend = G3D_OPAQUE;
  o->cutoff = 128;
  if (mt) {
    if (mt->has_pbr_metallic_roughness) {
      memcpy(base, mt->pbr_metallic_roughness.base_color_factor, sizeof(base));
      if (mt->pbr_metallic_roughness.base_color_texture.texture)
        tv = &mt->pbr_metallic_roughness.base_color_texture;
    }
    for (int i = 0; i < 3; i++)
      emis[i] = mt->emissive_factor[i] *
                (mt->has_emissive_strength
                     ? mt->emissive_strength.emissive_strength
                     : 1.0f);
    o->unlit = mt->unlit != 0;
    o->double_sided = mt->double_sided != 0;
    if (mt->alpha_mode == cgltf_alpha_mode_blend) {
      o->blend = G3D_ALPHA;
    } else if (mt->alpha_mode == cgltf_alpha_mode_mask) {
      float k = mt->alpha_cutoff * 255.0f + 0.5f;
      o->blend = G3D_CUTOUT;
      o->cutoff = (u8)(k < 1.0f ? 1.0f : k > 255.0f ? 255.0f : k);
    }
  }
  /* Emission glows whatever the light: such a part is drawn unlit. */
  if (emis[0] > 0.01f || emis[1] > 0.01f || emis[2] > 0.01f)
    o->unlit = true;
  uv = attr(pr, cgltf_attribute_type_texcoord, tv ? tv->texcoord : 0);
  if (tv && uv)
    o->tex = texture(c, tv);
  if (o->skin >= 0) {
    ja = attr(pr, cgltf_attribute_type_joints, 0);
    wa = attr(pr, cgltf_attribute_type_weights, 0);
  }

  o->nv = nv;
  o->ni = nt * 3u;
  o->pos = malloc(nv * 12u);
  o->nrm = calloc(nv, 12u);
  o->uv = malloc(nv * 8u);
  o->col = malloc(nv * 16u);
  o->idx = malloc(o->ni * 2u);
  if (o->skin >= 0)
    o->jw = malloc(nv * 8u);
  if (!o->pos || !o->nrm || !o->uv || !o->col || !o->idx ||
      (o->skin >= 0 && !o->jw)) {
    free(tri);
    g3d_fail("out of memory");
    return false;
  }

  for (u32 i = 0; i < nv; i++) {
    Vec3 p = read3(pos, i, vec3(0, 0, 0));
    float vc[4] = {1.0f, 1.0f, 1.0f, 1.0f}, t[2] = {0.0f, 0.0f};
    o->pos[i * 3] = p.x;
    o->pos[i * 3 + 1] = p.y;
    o->pos[i * 3 + 2] = p.z;
    if (nrm) {
      Vec3 a = vec3_normalize(read3(nrm, i, vec3(0, 1, 0)));
      o->nrm[i * 3] = a.x;
      o->nrm[i * 3 + 1] = a.y;
      o->nrm[i * 3 + 2] = a.z;
    }
    if (col)
      cgltf_accessor_read_float(col, i, vc, cgltf_num_components(col->type));
    if (uv)
      cgltf_accessor_read_float(uv, i, t, 2);
    o->uv[i * 2] = t[0];
    o->uv[i * 2 + 1] = 1.0f - t[1];
    for (int k = 0; k < 3; k++)
      o->col[i * 4 + k] = g3d_srgb(base[k] * vc[k] + emis[k]);
    o->col[i * 4 + 3] = base[3] * vc[3];
    if (o->skin >= 0)
      weights(&o->jw[i * 8u], ja, wa, i, n->skin->joints_count);
  }
  if (!nrm) {
    /* Each vertex: the sum of its faces' normals, weighted by area. */
    for (u32 k = 0; k < nt; k++) {
      const float *a = &o->pos[tri[k * 3] * 3], *b = &o->pos[tri[k * 3 + 1] * 3],
                  *cc = &o->pos[tri[k * 3 + 2] * 3];
      Vec3 f = vec3_cross(vec3(b[0] - a[0], b[1] - a[1], b[2] - a[2]),
                          vec3(cc[0] - a[0], cc[1] - a[1], cc[2] - a[2]));
      for (int j = 0; j < 3; j++) {
        float *nn = &o->nrm[tri[k * 3 + j] * 3];
        nn[0] += f.x;
        nn[1] += f.y;
        nn[2] += f.z;
      }
    }
    for (u32 i = 0; i < nv; i++) {
      Vec3 a = vec3_normalize(vec3(o->nrm[i * 3], o->nrm[i * 3 + 1],
                                   o->nrm[i * 3 + 2]));
      o->nrm[i * 3] = a.x;
      o->nrm[i * 3 + 1] = a.y;
      o->nrm[i * 3 + 2] = a.z;
    }
  }
  for (u32 k = 0; k < o->ni; k++)
    o->idx[k] = (u16)tri[k];
  free(tri);
  return true;
}

/* ---- Skins and clips ----------------------------------------------------- */

static bool skins(const cgltf_data *d, G3dSrc *s) {
  s->skin = calloc(d->skins_count ? d->skins_count : 1u, sizeof(G3dSkin));
  if (!s->skin) {
    g3d_fail("out of memory");
    return false;
  }
  for (cgltf_size i = 0; i < d->skins_count; i++) {
    const cgltf_skin *sk = &d->skins[i];
    G3dSkin *o = &s->skin[i];
    cgltf_size n = sk->joints_count;
    s->nskin++;
    if (!n || n > 256u) {
      g3d_fail(n ? "a skin has more than 256 joints" : "a skin has no joints");
      return false;
    }
    o->njoints = (int)n;
    o->joint = malloc(n * sizeof(int));
    o->ibm = malloc(n * sizeof(Mat4));
    if (!o->joint || !o->ibm) {
      g3d_fail("out of memory");
      return false;
    }
    for (cgltf_size j = 0; j < n; j++) {
      float m[16];
      o->joint[j] = (int)(sk->joints[j] - d->nodes);
      o->ibm[j] = mat4_identity();
      if (sk->inverse_bind_matrices &&
          cgltf_accessor_read_float(sk->inverse_bind_matrices, j, m, 16))
        o->ibm[j] = from_gltf(m);
    }
  }
  return true;
}

static bool chan(G3dChan *o, const cgltf_animation_channel *ch,
                 const cgltf_data *d) {
  const cgltf_animation_sampler *sm = ch->sampler;
  size_t comps, per, need;

  if (!ch->target_node || !sm || !sm->input || !sm->output ||
      !sm->input->count)
    return false;
  if (ch->target_path == cgltf_animation_path_type_translation)
    o->path = G3D_PATH_T;
  else if (ch->target_path == cgltf_animation_path_type_rotation)
    o->path = G3D_PATH_R;
  else if (ch->target_path == cgltf_animation_path_type_scale)
    o->path = G3D_PATH_S;
  else
    return false; /* morph target weights are not played */
  comps = o->path == G3D_PATH_R ? 4 : 3;
  o->interp = sm->interpolation == cgltf_interpolation_type_step
                  ? G3D_INTERP_STEP
              : sm->interpolation == cgltf_interpolation_type_cubic_spline
                  ? G3D_INTERP_CUBIC
                  : G3D_INTERP_LINEAR;
  per = o->interp == G3D_INTERP_CUBIC ? 3 : 1;
  o->nkeys = (u32)sm->input->count;
  need = (size_t)o->nkeys * comps * per;
  if (cgltf_num_components(sm->output->type) != comps ||
      sm->output->count * comps != need)
    return false;
  o->node = (int)(ch->target_node - d->nodes);
  o->time = malloc(o->nkeys * sizeof(float));
  o->val = malloc(need * sizeof(float));
  if (!o->time || !o->val) {
    free(o->time);
    free(o->val);
    o->time = o->val = NULL;
    return false;
  }
  cgltf_accessor_unpack_floats(sm->input, o->time, o->nkeys);
  cgltf_accessor_unpack_floats(sm->output, o->val, need);
  return true;
}

static bool clips(const cgltf_data *d, G3dSrc *s) {
  s->clip = calloc(d->animations_count ? d->animations_count : 1u,
                   sizeof(G3dClip));
  if (!s->clip)
    return false;
  for (cgltf_size a = 0; a < d->animations_count; a++) {
    const cgltf_animation *an = &d->animations[a];
    G3dClip *c = &s->clip[s->nclip];
    c->chan = calloc(an->channels_count ? an->channels_count : 1u,
                     sizeof(G3dChan));
    if (!c->chan)
      return false;
    snprintf(c->name, sizeof(c->name), "%s",
             an->name ? an->name : "clip");
    for (cgltf_size k = 0; k < an->channels_count; k++)
      if (chan(&c->chan[c->nchan], &an->channels[k], d)) {
        G3dChan *o = &c->chan[c->nchan++];
        if (o->time[o->nkeys - 1] > c->length)
          c->length = o->time[o->nkeys - 1];
      }
    if (!c->nchan) {
      free(c->chan);
      memset(c, 0, sizeof(*c));
      continue;
    }
    s->nclip++;
  }
  return true;
}

/* ---- The file ------------------------------------------------------------ */

bool g3d_gltf_read(const void *bytes, size_t size, const char *path,
                   G3dSrc *s) {
  cgltf_options opt;
  cgltf_data *d = NULL;
  cgltf_result r;
  Ctx c;
  char dir[256] = "";
  size_t nprim = 0;
  bool ok = true;

  memset(s, 0, sizeof(*s));
  memset(&opt, 0, sizeof(opt));
  r = cgltf_parse(&opt, bytes, size, &d);
  if (r == cgltf_result_success)
    r = cgltf_load_buffers(&opt, d, path ? path : "");
  if (r == cgltf_result_success)
    r = cgltf_validate(d);
  if (r != cgltf_result_success) {
    if (d)
      cgltf_free(d);
    g3d_fail(result_text(r));
    return false;
  }

  for (cgltf_size i = 0; i < d->nodes_count; i++)
    if (d->nodes[i].mesh && in_scene(d, &d->nodes[i]))
      for (cgltf_size k = 0; k < d->nodes[i].mesh->primitives_count; k++)
        nprim += usable(&d->nodes[i].mesh->primitives[k]);
  if (!nprim) {
    cgltf_free(d);
    g3d_fail("the model has no triangles");
    return false;
  }

  memset(&c, 0, sizeof(c));
  s->node = calloc(d->nodes_count ? d->nodes_count : 1u, sizeof(G3dNode));
  s->part = calloc(nprim, sizeof(G3dSrcPart));
  s->tex = calloc(d->images_count ? d->images_count : 1u, sizeof(G3dTexture *));
  c.by_image = malloc((d->images_count ? d->images_count : 1u) * sizeof(int));
  if (!s->node || !s->part || !s->tex || !c.by_image) {
    ok = false;
    g3d_fail("out of memory");
  }
  for (cgltf_size i = 0; ok && i < d->images_count; i++)
    c.by_image[i] = -2; /* not tried yet */
  if (path) {
    const char *slash = strrchr(path, '/');
    if (slash && (size_t)(slash - path + 1) < sizeof(dir))
      memcpy(dir, path, (size_t)(slash - path + 1));
  }
  c.data = d;
  c.dir = path ? dir : NULL;
  c.src = s;

  for (cgltf_size i = 0; ok && i < d->nodes_count; i++) {
    const cgltf_node *n = &d->nodes[i];
    G3dNode *o = &s->node[i];
    snprintf(o->name, sizeof(o->name), "%s", n->name ? n->name : "");
    o->parent = n->parent ? (int)(n->parent - d->nodes) : -1;
    node_rest(n, o);
    s->nnode++;
  }
  if (ok && !skins(d, s))
    ok = false;
  for (cgltf_size i = 0; ok && i < d->nodes_count; i++) {
    const cgltf_node *n = &d->nodes[i];
    if (!n->mesh || !in_scene(d, n))
      continue;
    for (cgltf_size k = 0; ok && k < n->mesh->primitives_count; k++) {
      const cgltf_primitive *pr = &n->mesh->primitives[k];
      if (!usable(pr))
        continue;
      ok = part(&c, n, pr, &s->part[s->npart]);
      if (s->part[s->npart].nv) /* one with triangles */
        s->npart++;
    }
  }
  if (ok && !clips(d, s)) {
    g3d_fail("out of memory");
    ok = false;
  }
  free(c.by_image);
  cgltf_free(d);
  if (!ok) {
    g3d_src_free(s, true);
    return false;
  }
  return true;
}
