/* Shared by the 3D and 2D runtime's sources (app_g3d.c, app_g3d_model.c,
 * app_g3d_gltf.c, app_g3d_world.c, app_g2d.c); apps see only aurora_3d.h
 * and aurora_2d.h. */
#ifndef APP_G3D_H
#define APP_G3D_H

#include "app_internal.h"

/* What the GPU reads per vertex, as the shaders take it (app_g3d_shader.h):
 * v0 position, v1 texture coordinate, v2 colour, v3 normal. The texture
 * coordinate's t runs up from the image's bottom row (t = 1 - v), as the
 * PICA200 stores the top row first. Colours are 0..1 in sRGB, not yet lit.
 * A mesh drawn unlit has a zero normal. */
typedef struct {
  float pos[4]; /* w = 1 */
  float uv[2];
  float col[4];
  float nrm[3];
} G3dGpuVtx;

struct G3dTexture {
  u8 *data;       /* every level, tiled RGBA8, 128-byte aligned */
  u16 w, h;       /* powers of two, 8..1024 */
  u16 img_w, img_h;
  u8 levels;      /* mipmaps after the first */
  u8 wrap_s, wrap_t; /* G3D_WRAP_* */
  bool smooth;
  bool translucent; /* some texel's alpha is under 250 */
  bool target;    /* g3d_target_new(): drawn into by the GPU */
  bool padded;    /* the image sits at the top left of w x h, unstretched
                     (g2d_texture_load()) */
};

/* Where the texel (x, y) of a texture's image is, as texture coordinates:
 * an image stretched to w x h (g3d_texture_load()) spans 0..1 whatever its
 * size; a padded one or a target is counted in texels of w x h. */
static inline void g3d_texel_uv(const G3dTexture *t, float x, float y,
                                float *s, float *u) {
  float w = (t->padded || t->target) ? (float)t->w : (float)t->img_w;
  float h = (t->padded || t->target) ? (float)t->h : (float)t->img_h;
  *s = x / w;
  *u = 1.0f - y / h; /* the top row is stored first: t runs up */
}

/* ---- 2D (app_g2d.c) and the frames it shares with 3D (app_g3d.c) ----- */

/* What the GPU reads per 2D vertex: the shaders' first three inputs, as the
 * OS's own 3D sends them. */
typedef struct {
  float pos[4]; /* pixels, z 0, w 1 */
  float uv[2];
  float col[4]; /* 0..1 with alpha */
} G2dGpuVtx;

/* A run of quads with one texture and blend: `quads` of them from
 * vtx_offset bytes after the arena's start. The arena starts with the
 * indices every batch shares (offset 0). */
typedef struct {
  const G3dTexture *tex;
  u32 vtx_offset;
  u32 quads;
  u8 blend;
} G2dBatch;

/* app_g3d.c: whether a frame (2D or 3D) is open, with its size in pixels
 * and the target it draws into (NULL for a screen). */
bool app_g3d_frame(float *w, float *h, const G3dTexture **target);
/* A padded texture from 0xAARRGGBB pixels (for fonts and shapes too). */
G3dTexture *app_g3d_texture_padded(const u32 *argb, int w, int h);

/* app_g2d.c: each frame's start; then, once at its end, the quads sorted by
 * layer and written as vertices. Returns the batches (0 with none). */
void app_g2d_reset(void);
u32 app_g2d_prepare(const G2dBatch **batches, u32 *arena);
/* g3d_sprite_part(): a quad in the frame's pixels, past any camera. */
void app_g2d_screen_quad(const G3dTexture *t, float sx, float sy, float sw,
                         float sh, float x, float y, float w, float h,
                         int alpha);

#define G3D_WRAP_CLAMP  0u /* the PICA200's wrap modes */
#define G3D_WRAP_REPEAT 2u

struct G3dMesh {
  u8 *base;        /* vertices, then 16-bit indices; 16-byte aligned */
  G3dGpuVtx *vtx;
  u16 *idx;
  u32 nv, ni;
  Vec3 centre;     /* of the bounding box, for culling and sorting */
  float radius;    /* of a sphere about `centre` holding every vertex */
  const G3dTexture *tex;
  u8 blend;        /* G3dBlend */
  u8 alpha;        /* 0..255 */
  u8 cutoff;       /* G3D_CUTOUT: texels under this are left out */
  bool lit;        /* normals: lit by the GPU each frame */
  bool cull;       /* back faces (clockwise on screen) are dropped */
  bool in_model;   /* freed with its model, not by g3d_mesh_free() */
};

/* ---- Models: what glTF files and .g3d files both become --------------- */

typedef struct {
  char name[32];
  int parent;      /* -1 for a root */
  Vec3 t, s;       /* rest pose */
  float r[4];      /* rotation quaternion x, y, z, w */
} G3dNode;

enum { G3D_PATH_T, G3D_PATH_R, G3D_PATH_S };
enum { G3D_INTERP_LINEAR, G3D_INTERP_STEP, G3D_INTERP_CUBIC };

typedef struct {
  int node, path, interp;
  u32 nkeys;
  float *time; /* seconds */
  float *val;  /* 3 or 4 floats a key, three times that for cubic */
} G3dChan;

typedef struct {
  char name[32];
  float length;
  G3dChan *chan;
  u32 nchan;
} G3dClip;

typedef struct {
  int njoints;   /* up to 256 */
  int *joint;    /* node of each joint */
  Mat4 *ibm;     /* inverse bind matrices */
} G3dSkin;

/* One part of a model: its mesh is G3dModel.mesh[i]. */
typedef struct {
  int node;  /* drawn with this node's matrix; -1: baked into model space */
  int skin;  /* -1, or the skin it follows (its mesh holds the rest pose) */
  /* For skinning, in fixed point: positions in 1/4096, normals in 1/16384,
   * joints 0-3 then weights 0-3 adding up to 255. */
  s32 *pos;
  s16 *nrm;
  u8 *jw;
} G3dPart;

struct G3dModel {
  G3dMesh *mesh;
  G3dPart *part;
  int nmesh;
  G3dTexture **tex;
  int ntex;
  G3dNode *node;
  int nnode;
  int *order;      /* nodes, parents first */
  Mat4 *rest;      /* each node's matrix in model space at rest */
  G3dSkin *skin;
  int nskin;
  G3dClip *clip;
  int nclip;
  Vec3 lo, hi;     /* at rest */
  int triangles;
  bool animated;   /* parts follow their nodes (it has clips or skins) */
};

struct G3dAnimator {
  const G3dModel *m;
  G3dMesh *mesh;   /* per part: a skinned copy, or base == NULL */
  Mat4 *world;     /* each node's matrix in model space, posed */
  Vec3 *t, *s, *bt, *bs; /* the pose, and the one faded from */
  float (*r)[4], (*br)[4];
  int clip, from;
  float time, from_time, speed, fade, fade_len;
  bool loop, from_loop, done;
  bool posed; /* the meshes hold the pose, which is standing still */
};

/* The loaders' common form, before GPU buffers (app_g3d_model.c builds a
 * G3dModel from it). Every part is in its node's own space. */
typedef struct {
  int node, skin, tex;  /* tex: -1 or into Src.tex */
  u8 blend, cutoff;
  bool unlit, double_sided;
  u32 nv, ni;
  float *pos, *nrm, *uv, *col; /* 3, 3, 2, 4 a vertex; uv with t = 1 - v,
                                  col in sRGB with alpha */
  u8 *jw;   /* skinned parts: 8 a vertex */
  u16 *idx;
} G3dSrcPart;

typedef struct {
  G3dSrcPart *part;
  int npart;
  G3dTexture **tex;
  int ntex;
  G3dNode *node;
  int nnode;
  G3dSkin *skin;
  int nskin;
  G3dClip *clip;
  int nclip;
} G3dSrc;

/* Sets g3d_error(). */
void g3d_fail(const char *why);
/* A mesh's memory for `nv` vertices and `ni` indices, filled in by the
 * caller; then g3d_mesh_done() for its bounds. False with g3d_error(). */
bool g3d_mesh_init(G3dMesh *m, u32 nv, u32 ni);
void g3d_mesh_done(G3dMesh *m);
void g3d_mesh_release(G3dMesh *m);
/* Linear 0..1 to sRGB 0..1. */
float g3d_srgb(float linear);
/* A texture from tiled data already made (.g3d and .g3t files): `data` is
 * every level, copied. */
G3dTexture *g3d_texture_from_tiled(const u8 *data, u32 bytes, u32 w, u32 h,
                                   u32 img_w, u32 img_h, u32 levels);
/* Builds the model, taking the textures; frees nothing of `src`. */
G3dModel *g3d_model_build(G3dSrc *src);
void g3d_src_free(G3dSrc *src, bool textures_too);
/* glTF (app_g3d_gltf.c) to the common form; `path` is the file's own path
 * for its other files, NULL for one in memory. */
bool g3d_gltf_read(const void *bytes, size_t size, const char *path,
                   G3dSrc *out);
/* Node matrices: local from TRS, and the world matrices in `order`. */
Mat4 g3d_trs(Vec3 t, const float r[4], Vec3 s);

#endif
