/* Shared by the 3D runtime's sources (app_g3d.c, app_g3d_gltf.c); apps see
 * only aurora_3d.h. */
#ifndef APP_G3D_H
#define APP_G3D_H

#include "app_internal.h"

/* What the GPU reads per vertex: the OS's GlbVertex layout, which the shader
 * (app_g3d_shader.h) takes as v0, v1 and v2. The texture coordinate's t runs
 * up from the image's bottom row (t = 1 - v), as the PICA200 stores the top
 * row first. Colours are 0..1, already lit and in sRGB. */
typedef struct {
  float pos[4]; /* w = 1 */
  float uv[2];
  float col[4];
} G3dGpuVtx;

struct G3dTexture {
  u8 *data;       /* every level, tiled RGBA8, 128-byte aligned */
  u16 w, h;       /* powers of two, 8..1024 */
  u16 img_w, img_h;
  u8 levels;      /* mipmaps after the first */
  u8 wrap_s, wrap_t; /* G3D_WRAP_* */
  bool smooth;
  bool translucent; /* some texel's alpha is under 250 */
};

#define G3D_WRAP_CLAMP  0u /* the PICA200's wrap modes */
#define G3D_WRAP_REPEAT 2u

struct G3dMesh {
  u8 *base;        /* vertices, then 16-bit indices; 16-byte aligned */
  G3dGpuVtx *vtx;
  u16 *idx;
  u32 nv, ni;
  Vec3 centre;     /* of the vertices, for sorting see-through meshes */
  const G3dTexture *tex;
  u8 blend;        /* G3dBlend */
  u8 alpha;        /* 0..255 */
  u8 cutoff;       /* G3D_CUTOUT: texels under this are left out */
  bool in_model;   /* freed with its model, not by g3d_mesh_free() */
};

struct G3dModel {
  G3dMesh *mesh;
  int nmesh;
  G3dTexture **tex;
  int ntex;
  Vec3 lo, hi;
  int triangles;
};

/* Sets g3d_error(). */
void g3d_fail(const char *why);
/* A mesh's memory for `nv` vertices and `ni` indices, filled in by the
 * caller; then g3d_mesh_done() for its centre. False with g3d_error(). */
bool g3d_mesh_init(G3dMesh *m, u32 nv, u32 ni);
void g3d_mesh_done(G3dMesh *m);
void g3d_mesh_release(G3dMesh *m);
/* The brightness g3d_light() gives a surface facing `n` (unit length). */
float g3d_light_level(Vec3 n);

#endif
