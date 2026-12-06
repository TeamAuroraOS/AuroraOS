/* glTF 2.0 models for g3d_model_load() (aurora_3d.h), read with cgltf
 * (lib/cgltf, built by app_cgltf.c). The scene is baked once: every mesh
 * node's triangles in the model's space, colours lit by g3d_light() and
 * turned from glTF's linear colour into sRGB, one G3dMesh per primitive, and
 * one G3dTexture per image a base colour texture uses. Like the 3D PlayTest's
 * room loader (sdk/examples/3D-PlayTest/scene.c) and the OS's own Glb.c. */
#include "app_g3d.h"

#include "cgltf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Colour ------------------------------------------------------------- */

static float srgb_tab[257];
static bool srgb_ready;

/* Linear 0..1 to sRGB 0..1. */
static float srgb(float l) {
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

/* ---- Reading ------------------------------------------------------------ */

static const char *result_text(cgltf_result r) {
  switch (r) {
    case cgltf_result_data_too_short: return "the model file is cut short";
    case cgltf_result_unknown_format: return "not a glTF or .glb file";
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

static Vec3 read3(const cgltf_accessor *a, cgltf_size i, Vec3 dflt) {
  float f[4] = {dflt.x, dflt.y, dflt.z, 0.0f};
  if (a)
    cgltf_accessor_read_float(a, i, f, 4);
  return vec3(f[0], f[1], f[2]);
}

/* ---- Textures ------------------------------------------------------------ */

typedef struct {
  G3dModel *model;
  const cgltf_data *data;
  const char *dir; /* the model file's folder, "" for one in memory */
  G3dTexture **by_image; /* one per glTF image, made when first used */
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

static const G3dTexture *texture(Ctx *c, const cgltf_texture_view *tv) {
  const cgltf_texture *tx = tv->texture;
  const cgltf_image *im = tx ? tx->image : NULL;
  size_t idx, len = 0;
  void *owned;
  const u8 *bytes;
  GfxImage *img;
  G3dTexture *t;

  if (!im)
    return NULL;
  idx = (size_t)(im - c->data->images);
  if (c->by_image[idx])
    return c->by_image[idx];
  bytes = image_bytes(c, im, &len, &owned);
  img = bytes ? gfx_image_load_memory(bytes, len) : NULL;
  free(owned);
  if (!img)
    return NULL; /* drawn with its colours alone */
  t = g3d_texture_from_image(img);
  gfx_image_free(img);
  if (!t)
    return NULL;
  if (tx->sampler) {
    /* GL_CLAMP_TO_EDGE stretches the edge; repeat and mirrored repeat (not
     * offered: it repeats) the default. GL_NEAREST: sharp pixels. */
    t->wrap_s = tx->sampler->wrap_s == 33071 ? G3D_WRAP_CLAMP : G3D_WRAP_REPEAT;
    t->wrap_t = tx->sampler->wrap_t == 33071 ? G3D_WRAP_CLAMP : G3D_WRAP_REPEAT;
    t->smooth = tx->sampler->mag_filter != 9728;
  }
  c->by_image[idx] = t;
  c->model->tex[c->model->ntex++] = t;
  return t;
}

/* ---- Meshes -------------------------------------------------------------- */

typedef struct {
  float rgba[4]; /* linear */
  float emissive[3];
  bool unlit;
  u8 blend, cutoff;
  const cgltf_texture_view *tex;
} Mat;

static void material(const cgltf_material *m, Mat *o) {
  o->rgba[0] = o->rgba[1] = o->rgba[2] = 0.8f;
  o->rgba[3] = 1.0f;
  o->emissive[0] = o->emissive[1] = o->emissive[2] = 0.0f;
  o->unlit = false;
  o->blend = G3D_OPAQUE;
  o->cutoff = 128;
  o->tex = NULL;
  if (!m)
    return;
  if (m->has_pbr_metallic_roughness) {
    for (int i = 0; i < 4; i++)
      o->rgba[i] = m->pbr_metallic_roughness.base_color_factor[i];
    if (m->pbr_metallic_roughness.base_color_texture.texture)
      o->tex = &m->pbr_metallic_roughness.base_color_texture;
  }
  for (int i = 0; i < 3; i++)
    o->emissive[i] =
        m->emissive_factor[i] *
        (m->has_emissive_strength ? m->emissive_strength.emissive_strength
                                  : 1.0f);
  o->unlit = m->unlit != 0;
  if (m->alpha_mode == cgltf_alpha_mode_blend) {
    o->blend = G3D_ALPHA;
  } else if (m->alpha_mode == cgltf_alpha_mode_mask) {
    float c = m->alpha_cutoff * 255.0f + 0.5f;
    o->blend = G3D_CUTOUT;
    o->cutoff = (u8)(c < 1.0f ? 1.0f : c > 255.0f ? 255.0f : c);
  }
}

/* The upper 3x3's inverse transpose, for normals. */
static void normal_matrix(float nm[3][3], const float m[16]) {
  /* glTF matrices are column-major: m[c * 4 + r]. */
#define A(r, c) m[(c) * 4 + (r)]
  float c00 = A(1, 1) * A(2, 2) - A(1, 2) * A(2, 1);
  float c01 = A(1, 2) * A(2, 0) - A(1, 0) * A(2, 2);
  float c02 = A(1, 0) * A(2, 1) - A(1, 1) * A(2, 0);
  float c10 = A(0, 2) * A(2, 1) - A(0, 1) * A(2, 2);
  float c11 = A(0, 0) * A(2, 2) - A(0, 2) * A(2, 0);
  float c12 = A(0, 1) * A(2, 0) - A(0, 0) * A(2, 1);
  float c20 = A(0, 1) * A(1, 2) - A(0, 2) * A(1, 1);
  float c21 = A(0, 2) * A(1, 0) - A(0, 0) * A(1, 2);
  float c22 = A(0, 0) * A(1, 1) - A(0, 1) * A(1, 0);
  float det = A(0, 0) * c00 + A(0, 1) * c01 + A(0, 2) * c02;
#undef A
  float k = fabsf(det) > 1e-20f ? 1.0f / det : 1.0f;
  /* The cofactor matrix over the determinant is the inverse transpose. */
  nm[0][0] = c00 * k, nm[0][1] = c01 * k, nm[0][2] = c02 * k;
  nm[1][0] = c10 * k, nm[1][1] = c11 * k, nm[1][2] = c12 * k;
  nm[2][0] = c20 * k, nm[2][1] = c21 * k, nm[2][2] = c22 * k;
}

static Vec3 xform_point(const float m[16], Vec3 p) {
  return vec3(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
              m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
              m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]);
}

static void grow(G3dModel *md, Vec3 p) {
  md->lo = vec3(fminf(md->lo.x, p.x), fminf(md->lo.y, p.y), fminf(md->lo.z, p.z));
  md->hi = vec3(fmaxf(md->hi.x, p.x), fmaxf(md->hi.y, p.y), fmaxf(md->hi.z, p.z));
}

static bool primitive(Ctx *c, const cgltf_primitive *pr, const float wm[16]) {
  const cgltf_accessor *pos = attr(pr, cgltf_attribute_type_position, 0);
  const cgltf_accessor *nrm = attr(pr, cgltf_attribute_type_normal, 0);
  const cgltf_accessor *col = attr(pr, cgltf_attribute_type_color, 0);
  const cgltf_accessor *uv;
  G3dModel *md = c->model;
  G3dMesh *m = &md->mesh[md->nmesh];
  u32 nv = (u32)pos->count, nt, *tri;
  float nm[3][3];
  Vec3 *fn = NULL;
  Mat mt;

  tri = triangles(pr, nv, &nt);
  if (!tri)
    return true; /* nothing to draw: skipped */
  material(pr->material, &mt);
  uv = attr(pr, cgltf_attribute_type_texcoord, mt.tex ? mt.tex->texcoord : 0);
  if (!g3d_mesh_init(m, nv, nt * 3u)) {
    free(tri);
    return false;
  }
  m->in_model = true;
  m->blend = mt.blend;
  m->cutoff = mt.cutoff;
  if (mt.tex && uv)
    m->tex = texture(c, mt.tex);

  normal_matrix(nm, wm);
  if (!nrm && (fn = calloc(nv, sizeof(Vec3))) != NULL)
    for (u32 t = 0; t < nt; t++) {
      Vec3 a = xform_point(wm, read3(pos, tri[t * 3], vec3(0, 0, 0)));
      Vec3 b = xform_point(wm, read3(pos, tri[t * 3 + 1], vec3(0, 0, 0)));
      Vec3 cc = xform_point(wm, read3(pos, tri[t * 3 + 2], vec3(0, 0, 0)));
      Vec3 f = vec3_cross(vec3_sub(b, a), vec3_sub(cc, a));
      for (int k = 0; k < 3; k++)
        fn[tri[t * 3 + k]] = vec3_add(fn[tri[t * 3 + k]], f);
    }

  for (u32 i = 0; i < nv; i++) {
    G3dGpuVtx *o = &m->vtx[i];
    Vec3 p = xform_point(wm, read3(pos, i, vec3(0, 0, 0))), n = vec3(0, 1, 0);
    float vc[4] = {1.0f, 1.0f, 1.0f, 1.0f}, l, t[2] = {0.0f, 0.0f};
    if (nrm) {
      Vec3 a = read3(nrm, i, vec3(0, 1, 0));
      n = vec3(nm[0][0] * a.x + nm[0][1] * a.y + nm[0][2] * a.z,
               nm[1][0] * a.x + nm[1][1] * a.y + nm[1][2] * a.z,
               nm[2][0] * a.x + nm[2][1] * a.y + nm[2][2] * a.z);
    } else if (fn) {
      n = fn[i];
    }
    n = vec3_normalize(n);
    if (col)
      cgltf_accessor_read_float(col, i, vc, cgltf_num_components(col->type));
    l = mt.unlit ? 1.0f : g3d_light_level(n);
    if (uv)
      cgltf_accessor_read_float(uv, i, t, 2);
    o->pos[0] = p.x;
    o->pos[1] = p.y;
    o->pos[2] = p.z;
    o->pos[3] = 1.0f;
    o->uv[0] = t[0];
    o->uv[1] = 1.0f - t[1];
    for (int k = 0; k < 3; k++)
      o->col[k] = srgb(mt.rgba[k] * vc[k] * l + mt.emissive[k]);
    o->col[3] = mt.rgba[3] * vc[3];
    grow(md, p);
  }
  for (u32 k = 0; k < nt * 3u; k++)
    m->idx[k] = (u16)tri[k];
  g3d_mesh_done(m);
  md->triangles += (int)nt;
  md->nmesh++;
  free(tri);
  free(fn);
  return true;
}

void g3d_model_free(G3dModel *m) {
  if (!m)
    return;
  for (int i = 0; i < m->nmesh; i++)
    g3d_mesh_release(&m->mesh[i]);
  for (int i = 0; i < m->ntex; i++)
    g3d_texture_free(m->tex[i]);
  free(m->mesh);
  free(m->tex);
  free(m);
}

/* `path` is the .gltf's own path for its other files, NULL for memory. */
static G3dModel *load(const void *bytes, size_t size, const char *path) {
  cgltf_options opt;
  cgltf_data *d = NULL;
  cgltf_result r;
  G3dModel *md;
  Ctx c;
  char dir[256] = "";
  size_t nprim = 0;
  bool ok = true;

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
    return NULL;
  }

  for (cgltf_size i = 0; i < d->nodes_count; i++)
    if (d->nodes[i].mesh && in_scene(d, &d->nodes[i]))
      for (cgltf_size k = 0; k < d->nodes[i].mesh->primitives_count; k++)
        nprim += usable(&d->nodes[i].mesh->primitives[k]);
  if (!nprim) {
    cgltf_free(d);
    g3d_fail("the model has no triangles");
    return NULL;
  }

  md = calloc(1, sizeof(*md));
  if (md) {
    md->mesh = calloc(nprim, sizeof(G3dMesh));
    md->tex = calloc(d->images_count ? d->images_count : 1u, sizeof(G3dTexture *));
  }
  memset(&c, 0, sizeof(c));
  c.by_image = calloc(d->images_count ? d->images_count : 1u, sizeof(G3dTexture *));
  if (!md || !md->mesh || !md->tex || !c.by_image) {
    if (md) {
      free(md->mesh);
      free(md->tex);
    }
    free(md);
    free(c.by_image);
    cgltf_free(d);
    g3d_fail("out of memory");
    return NULL;
  }
  if (path) {
    const char *slash = strrchr(path, '/');
    if (slash && (size_t)(slash - path + 1) < sizeof(dir))
      memcpy(dir, path, (size_t)(slash - path + 1));
  }
  c.model = md;
  c.data = d;
  c.dir = path ? dir : NULL;
  md->lo = vec3(1e30f, 1e30f, 1e30f);
  md->hi = vec3(-1e30f, -1e30f, -1e30f);

  for (cgltf_size i = 0; i < d->nodes_count && ok; i++) {
    const cgltf_node *n = &d->nodes[i];
    float wm[16];
    if (!n->mesh || !in_scene(d, n))
      continue;
    cgltf_node_transform_world(n, wm);
    for (cgltf_size k = 0; k < n->mesh->primitives_count && ok; k++)
      if (usable(&n->mesh->primitives[k]))
        ok = primitive(&c, &n->mesh->primitives[k], wm);
  }
  free(c.by_image);
  cgltf_free(d);
  if (!ok || !md->nmesh) {
    if (ok)
      g3d_fail("the model has no triangles");
    g3d_model_free(md);
    return NULL;
  }
  return md;
}

G3dModel *g3d_model_load_memory(const void *glb, size_t size) {
  if (!glb || !size) {
    g3d_fail("no model data");
    return NULL;
  }
  return load(glb, size, NULL);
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
