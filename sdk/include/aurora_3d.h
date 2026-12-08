/* aurora_3d.h - 3D on the top screen, drawn by the PICA200 GPU.
 *
 * aurora_app.h includes this header, so an app needs nothing more. 3D needs
 * the GPU, which the OS's ARM11 core runs: an app started from the Home
 * Menu, Files or the Terminal has it (app_from_home()).
 *
 * A frame is drawn between g3d_begin() and g3d_end(), then shown by the next
 * app_loop() like any 2D drawing:
 *
 *   G3dMesh *cube = g3d_mesh_cube(1.0f, RGB(80, 200, 160));
 *   G3dCamera cam = {.position = {0, 1.5f, 4}, .target = {0, 0, 0}};
 *   float spin = 0;
 *
 *   while (app_loop()) {
 *     Mat4 m = mat4_rotate_y(spin += 0.02f);
 *     g3d_begin(&cam);
 *     g3d_draw(cube, &m);
 *     g3d_end();                                  // the 3D frame
 *     gfx_print(SCREEN_TOP, 8, 8, FONT_SMALL, COLOR_WHITE, "%d fps",
 *               app_fps());                       // 2D on top of it
 *   }
 *
 * Units are whatever the app likes (metres suit glTF models); +Y is up and
 * the camera looks along its own -Z, as in OpenGL and glTF.
 *
 * Stereoscopic 3D comes for free: when the 3D slider is up, g3d_end() draws
 * the scene once for each eye and app_loop() shows both. See g3d_stereo().
 *
 * Meshes with normals (the ready-made shapes, models, and an app's own
 * meshes that give them) are lit by the GPU every frame: one directional
 * light and an ambient colour (g3d_light()). Meshes outside the camera's
 * view are skipped before they reach the GPU.
 *
 * Also here: animated models (skins and clips, g3d_animator_), drawing into
 * textures (g3d_target_new()), and collision with a character body
 * (g3d_world_, g3d_body_move()). 2D drawn by the GPU, on either screen or
 * as a HUD inside a 3D frame, is in aurora_2d.h (g2d_, SDK 1.10). */
#ifndef AURORA_3D_H
#define AURORA_3D_H

#include "aurora_app.h" /* GfxImage, and the rest of the SDK */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Vectors and matrices ------------------------------------------------
 * The ARM9 has no floating-point unit, so float maths runs in software: fine
 * for the dozens of matrices a frame needs. Per-vertex work is the GPU's. */

#define G3D_PI 3.14159265f
/* Degrees to radians. */
#define G3D_DEG(d) ((float)(d) * (G3D_PI / 180.0f))

typedef struct {
  float x, y, z;
} Vec3;

/* Row-major: m[row][column]. Points are columns, so mat4_mul(a, b) applies b
 * first, then a. */
typedef struct {
  float m[4][4];
} Mat4;

static inline Vec3 vec3(float x, float y, float z) {
  Vec3 v = {x, y, z};
  return v;
}
static inline Vec3 vec3_add(Vec3 a, Vec3 b) {
  return vec3(a.x + b.x, a.y + b.y, a.z + b.z);
}
static inline Vec3 vec3_sub(Vec3 a, Vec3 b) {
  return vec3(a.x - b.x, a.y - b.y, a.z - b.z);
}
static inline Vec3 vec3_scale(Vec3 a, float s) {
  return vec3(a.x * s, a.y * s, a.z * s);
}
static inline float vec3_dot(Vec3 a, Vec3 b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}
static inline Vec3 vec3_cross(Vec3 a, Vec3 b) {
  return vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
              a.x * b.y - a.y * b.x);
}
static inline Vec3 vec3_lerp(Vec3 a, Vec3 b, float t) {
  return vec3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
              a.z + (b.z - a.z) * t);
}
float vec3_length(Vec3 a);
/* Length 1, or (0, 1, 0) for a zero vector. */
Vec3 vec3_normalize(Vec3 a);

Mat4 mat4_identity(void);
Mat4 mat4_mul(Mat4 a, Mat4 b);
Mat4 mat4_translate(float x, float y, float z);
Mat4 mat4_scale(float x, float y, float z);
/* Turns by `radians` about an axis, counterclockwise looking down the axis
 * towards the origin. `axis` need not be of length 1. */
Mat4 mat4_rotate_x(float radians);
Mat4 mat4_rotate_y(float radians);
Mat4 mat4_rotate_z(float radians);
Mat4 mat4_rotate(Vec3 axis, float radians);
/* The usual object transform: scaled, then turned by rotation.z (roll),
 * rotation.x (pitch) and rotation.y (yaw), in radians, then moved to
 * `position`. */
Mat4 mat4_transform(Vec3 position, Vec3 rotation, Vec3 scale);
/* An inverse for transforms made of moves, turns and scales; the identity
 * for a matrix that has none. */
Mat4 mat4_inverse(Mat4 m);
/* A point, and a direction (which ignores the move), through `m`. */
Vec3 mat4_apply(Mat4 m, Vec3 p);
Vec3 mat4_apply_dir(Mat4 m, Vec3 d);

/* ---- The camera ------------------------------------------------------- */

typedef struct {
  Vec3 position; /* where the eye is */
  Vec3 target;   /* the point looked at */
  Vec3 up;       /* which way is up; (0, 0, 0) means (0, 1, 0) */
  float fov;     /* vertical field of view in degrees; 0 means 55 */
  float near_clip, far_clip; /* 0 means 0.1 and 100 */
  /* With the 3D slider up: the distance from the camera that sits on the
   * screen's surface (nearer pops out, farther goes in). 0 means the
   * distance to `target`. */
  float focus;
} G3dCamera;

/* ---- Meshes ---------------------------------------------------------- */

typedef struct G3dMesh G3dMesh;
typedef struct G3dTexture G3dTexture;
typedef struct G3dModel G3dModel;

typedef struct {
  float x, y, z;  /* position */
  float u, v;     /* texture coordinate: (0, 0) is the image's top left,
                     (1, 1) its bottom right */
  uint32_t color; /* 0xRRGGBB, multiplied with the texture; RGB() */
  float nx, ny, nz; /* the normal, for lighting: the way the surface faces,
                       any length. A mesh whose normals are all (0, 0, 0)
                       is drawn unlit, in its colours as they are. */
} G3dVertex;

/* How a mesh mixes with what is behind it. */
typedef enum {
  G3D_OPAQUE = 0, /* solid (the default) */
  G3D_CUTOUT,     /* solid, with texels of alpha under 128 left out: leaves,
                     fences, sprites in 3D */
  G3D_ALPHA,      /* see-through by the texture's alpha and the mesh's
                     alpha (g3d_mesh_alpha); drawn after the solid meshes,
                     far to near */
  G3D_ADD,        /* added on top, for glows, fire and sparks */
} G3dBlend;

/* A mesh from triangles: `indices` lists three vertex numbers a triangle,
 * or is NULL for vertices that are already three a triangle, counter-
 * clockwise seen from the front (as glTF has them). Up to 65,535
 * vertices. The data is copied; NULL with g3d_error() when it cannot be
 * made. Free with g3d_mesh_free(). */
G3dMesh *g3d_mesh_new(const G3dVertex *vertices, int nvertices,
                      const uint16_t *indices, int nindices);
/* Rewrites vertices first .. first + count - 1, for meshes that move or
 * change colour. Not between g3d_begin() and g3d_end(). */
bool g3d_mesh_update(G3dMesh *m, const G3dVertex *vertices, int first,
                     int count);
void g3d_mesh_free(G3dMesh *m);

/* What a mesh looks like. The texture is not copied: keep it until the
 * mesh is freed. NULL for none. */
void g3d_mesh_texture(G3dMesh *m, const G3dTexture *t);
void g3d_mesh_blend(G3dMesh *m, G3dBlend blend);
/* 0 (invisible) .. 255 (as drawn, the default); G3D_ALPHA and G3D_ADD
 * meshes only. */
void g3d_mesh_alpha(G3dMesh *m, int alpha);
int g3d_mesh_triangles(const G3dMesh *m);
/* Back faces (triangles turned away from the camera) not drawn: half the
 * work for closed shapes. On for the ready-made shapes and single-sided
 * glTF materials, off for meshes made with g3d_mesh_new(). */
void g3d_mesh_cull(G3dMesh *m, bool cull);
/* Lit by g3d_light() (meshes with normals, the default), or drawn in their
 * colours as they are, as for a sky or a glowing sign. */
void g3d_mesh_lighting(G3dMesh *m, bool lit);

/* Ready-made shapes, centred on the origin, with normals. Texture
 * coordinates run 0..1 across each face (`repeat` times across a plane). */
G3dMesh *g3d_mesh_cube(float size, uint32_t color);
G3dMesh *g3d_mesh_box(float width, float height, float depth,
                      uint32_t color);
/* Flat on the ground (the XZ plane), facing up. */
G3dMesh *g3d_mesh_plane(float width, float depth, uint32_t color,
                        float repeat);
/* `segments` around (8..64; 0 means 24). */
G3dMesh *g3d_mesh_sphere(float radius, int segments, uint32_t color);

/* The light, used by every frame from the next g3d_end(): a direction
 * pointing towards it (as from the sun), and how bright the side facing
 * away from it is, 0 (black) .. 1 (as bright as the lit side). The default
 * comes from above, to the front and right, with an ambient of 0.4. */
void g3d_light(Vec3 towards_light, float ambient);
/* Coloured light: the light's colour and the ambient colour, 0xRRGGBB
 * (g3d_light() makes them white and grey). */
void g3d_light_color(uint32_t light, uint32_t ambient);
/* A debugging aid: lit meshes show one step of the GPU's lighting as their
 * colour. 0: off (lit as usual). 1: the normals as the vertices give them,
 * |x|, |y|, |z| as red, green, blue. 2: the same turned by each draw's
 * transform. 3: those made unit length. 4: the light's strength on the
 * surface, black (facing away) to white (facing it). */
void g3d_debug_view(int view);
/* `color` lit by that light for a surface facing `normal`, worked out on
 * the CPU: for baking light into an app's own colours. */
uint32_t g3d_shade(uint32_t color, Vec3 normal);

/* ---- Textures --------------------------------------------------------
 * Images whose width and height are powers of two from 8 to 1024 (8, 16,
 * 32, ... 1024) are used as they are; others are stretched to the next
 * power of two (and anything larger shrunk to 1024). A texture of
 * w x h pixels takes about w * h * 5.3 bytes of the heap. */

/* A PNG (with alpha), JPEG or BMP file. NULL with g3d_error() on failure. */
G3dTexture *g3d_texture_load(const char *path);
/* From an image in memory (gfx_image_load(), gfx_image_new()...); the
 * pixels are copied, so the image can be freed afterwards. */
G3dTexture *g3d_texture_from_image(const GfxImage *img);
void g3d_texture_free(G3dTexture *t);
/* Smoothed when magnified (the default), or sharp pixels for pixel art. */
void g3d_texture_smooth(G3dTexture *t, bool smooth);
/* Repeats past 0..1 (the default), or stretches the edge pixels. */
void g3d_texture_repeat(G3dTexture *t, bool repeat);
/* The size of the image it was made from. */
int g3d_texture_width(const G3dTexture *t);
int g3d_texture_height(const G3dTexture *t);

/* ---- Models ----------------------------------------------------------
 * glTF 2.0 files, binary (.glb) or text (.gltf, with its .bin and images
 * beside it), as Blender exports them: the scene's meshes with their node
 * transforms, base colours, vertex colours, emission, base colour textures
 * (PNG or JPEG) and alpha modes, the nodes themselves (for spawn points and
 * the like), skins and animation clips (played by g3d_animator_).
 *
 * Or .g3d files, which sdk/g3dconv.py makes from glTF on a PC: the same
 * model with its textures already in the GPU's layout, so it loads many
 * times faster (no JSON, no PNG or JPEG decoding). g3d_model_load() takes
 * either; textures likewise come as .g3t files from g3dconv.py. */

G3dModel *g3d_model_load(const char *path);
/* A .glb or .g3d file already in memory, e.g. built into the app. */
G3dModel *g3d_model_load_memory(const void *data, size_t size);
void g3d_model_free(G3dModel *m);
/* Each part has a material of its own; parts are meshes and can be
 * restyled with the g3d_mesh_ calls (but not freed). */
int g3d_model_mesh_count(const G3dModel *m);
G3dMesh *g3d_model_mesh(const G3dModel *m, int i);
/* The box around every vertex, in the model's own space. */
void g3d_model_bounds(const G3dModel *m, Vec3 *min, Vec3 *max);
int g3d_model_triangles(const G3dModel *m);
/* The model's nodes (glTF objects: meshes, empties, bones), by number or
 * name, with where each sits in the model at rest: empties named "Spawn",
 * "Coin.003" and so on place things in a level made in Blender. */
int g3d_model_node_count(const G3dModel *m);
const char *g3d_model_node_name(const G3dModel *m, int node);
/* -1 when there is none. Case is ignored. */
int g3d_model_node_find(const G3dModel *m, const char *name);
Mat4 g3d_model_node_matrix(const G3dModel *m, int node);

/* ---- Animation --------------------------------------------------------
 * A model's clips (glTF animations) moving its nodes and skins. A
 * G3dAnimator is one posed copy of a model, so many characters can share a
 * model, each with its own animator. Skinned vertices are worked out on the
 * CPU in fixed point, up to four bones a vertex. */

typedef struct G3dAnimator G3dAnimator;

int g3d_model_clip_count(const G3dModel *m);
const char *g3d_model_clip_name(const G3dModel *m, int clip);
float g3d_model_clip_length(const G3dModel *m, int clip); /* seconds */
/* The clip named `name`, or else the first whose name contains it ("walk"
 * finds "Armature|Walk"); case is ignored. -1 when there is none. */
int g3d_model_clip_find(const G3dModel *m, const char *name);

/* The model must stay until the animator is freed. Starts at rest. */
G3dAnimator *g3d_animator_new(const G3dModel *m);
void g3d_animator_free(G3dAnimator *a);
/* Plays `clip` from its start, fading from what was playing over
 * `fade_seconds` (0 cuts). Clip -1 goes back to the rest pose. Playing the
 * clip that is already playing changes nothing. */
void g3d_animator_play(G3dAnimator *a, int clip, bool loop,
                       float fade_seconds);
/* 1 is as made, 2 twice as fast, 0 paused. */
void g3d_animator_speed(G3dAnimator *a, float speed);
/* Moves time on by `seconds` (app_delta()) and poses the model. */
void g3d_animator_update(G3dAnimator *a, float seconds);
int g3d_animator_clip(const G3dAnimator *a);
float g3d_animator_time(const G3dAnimator *a);
/* A clip that does not loop has reached its end. */
bool g3d_animator_done(const G3dAnimator *a);
/* Where a node is now, in the model's space: to hold a sword in a hand,
 * draw it with mat4_mul(transform, g3d_animator_node_matrix(a, hand)). */
Mat4 g3d_animator_node_matrix(const G3dAnimator *a, int node);
void g3d_draw_animator(const G3dAnimator *a, const Mat4 *transform);

/* ---- Drawing a frame ------------------------------------------------- */

/* Starts the GPU side; g3d_begin() calls it the first time. False when the
 * GPU is not there (the app was not started from the Home Menu, Files or the
 * Terminal), with the reason in g3d_error(). */
bool g3d_init(void);
/* Why the last thing that failed did. */
const char *g3d_error(void);

/* What is behind everything: a gradient from `top` to `bottom`, 0xRRGGBB
 * (both the same for a plain colour). Dark blue by default. */
void g3d_background(uint32_t top, uint32_t bottom);

/* Starts a frame seen through `cam`. */
void g3d_begin(const G3dCamera *cam);
/* Starts a frame drawn into `target` (g3d_target_new()) instead of the
 * screen, never in stereo: a mirror, a security camera, a map. g3d_end()
 * draws it; the target is then a texture like any other. */
void g3d_begin_target(G3dTexture *target, const G3dCamera *cam);
/* `transform` places the mesh in the world; NULL for none. Meshes, models
 * and textures must stay until g3d_end() has returned. */
void g3d_draw(const G3dMesh *m, const Mat4 *transform);
/* Multiplied by `color` (0xRRGGBB) and `alpha` (0..255, G3D_ALPHA and
 * G3D_ADD meshes only) for this draw only: a flash when hit, a fade. */
void g3d_draw_tinted(const G3dMesh *m, const Mat4 *transform, uint32_t color,
                     int alpha);
void g3d_draw_model(const G3dModel *model, const Mat4 *transform);
/* 2D on top of the 3D, drawn by the GPU: an image (or the part sx, sy, sw,
 * sh of it, in its own pixels) stretched to the rectangle x, y, w, h in
 * top-screen pixels, with alpha 0..255. Since SDK 1.10 these are g2d_
 * drawing (aurora_2d.h), which can do much more inside a 3D frame: text,
 * shapes, sprite sheets, layers. gfx_ drawing after g3d_end() also works. */
void g3d_sprite(const G3dTexture *t, float x, float y, float w, float h);
void g3d_sprite_part(const G3dTexture *t, int sx, int sy, int sw, int sh,
                     float x, float y, float w, float h, int alpha);
/* Draws the frame into the top screen, for the next app_loop() to show.
 * False when the GPU could not (g3d_error() says why); the top screen then
 * holds whatever was there. */
bool g3d_end(void);

/* A texture to draw into with g3d_begin_target(): width and height powers
 * of two from 8 to 512, at most 65,536 pixels (256 x 256, 512 x 128...).
 * Free with g3d_texture_free(). */
G3dTexture *g3d_target_new(int width, int height);

/* Where a point in the world lands on the top screen, in pixels, for
 * labels and pointers drawn in 2D; false when it is behind the camera. Uses
 * the camera of the last g3d_begin(). */
bool g3d_project(Vec3 world, float *x, float *y);

/* ---- Stereoscopic 3D -------------------------------------------------
 * With the 3D slider up, on a model with a 3D screen, g3d_end() draws one
 * picture for each eye and app_loop() shows both; with it down, one. Text
 * and shapes drawn with gfx_ on SCREEN_TOP after g3d_end() go to the left
 * eye's picture, so draw a HUD once for each eye:
 *
 *   for (int e = 0; e < g3d_eye_count(); e++) {
 *     g3d_select_eye(e);
 *     gfx_print(SCREEN_TOP, 8, 8, FONT_SMALL, COLOR_WHITE, "Score %d", s);
 *   }
 *   g3d_select_eye(0);
 *
 * A frame that draws on SCREEN_TOP without g3d_end() turns the 3D off
 * until the next g3d_end(), so 2D screens look right. */

/* How deep the 3D is with the slider at the top: 1 (the default) is
 * comfortable, 0 turns 3D off for the app. */
void g3d_stereo(float strength);
/* True when the last g3d_end() drew a picture for each eye. */
bool g3d_stereo_on(void);
/* 2 while the 3D is on, else 1. */
int g3d_eye_count(void);
/* Where gfx_ drawing on SCREEN_TOP goes: eye 0 (left, and the only one in
 * 2D) or 1 (right). app_loop() goes back to 0. */
void g3d_select_eye(int eye);

/* The last g3d_end(): draw calls (meshes and models' parts; 2D is counted
 * by g2d_stats()), triangles and the microseconds the GPU took (both
 * eyes). Any pointer may be NULL. */
void g3d_stats(int *draws, int *triangles, int *gpu_us);
/* Of those draws, how many were skipped as out of the camera's view. */
int g3d_culled(void);

/* ---- Collision --------------------------------------------------------
 * A world of triangles, from meshes, models and boxes, with a grid that
 * keeps each test to the triangles nearby. Triangles are copied in, so the
 * meshes can be freed afterwards. Units are the scene's; the tests assume
 * +Y is up. */

typedef struct G3dWorld G3dWorld;

G3dWorld *g3d_world_new(void);
void g3d_world_free(G3dWorld *w);
/* Every triangle of a mesh or model where `transform` puts it (NULL for
 * none); a model's animated parts in their rest pose. False when out of
 * memory. */
bool g3d_world_add_mesh(G3dWorld *w, const G3dMesh *m, const Mat4 *transform);
bool g3d_world_add_model(G3dWorld *w, const G3dModel *m,
                         const Mat4 *transform);
bool g3d_world_add_box(G3dWorld *w, Vec3 min, Vec3 max);
int g3d_world_triangles(const G3dWorld *w);

typedef struct {
  float t;      /* 0..1 along the ray */
  Vec3 point;
  Vec3 normal;  /* of the triangle hit, facing back along the ray */
} G3dHit;

/* The first triangle on the line from `from` to `to`; false when it is
 * clear. `hit` may be NULL. */
bool g3d_world_ray(G3dWorld *w, Vec3 from, Vec3 to, G3dHit *hit);
/* The highest floor (a surface within 53 degrees of level) under `at`,
 * at most `up` above it and `down` below; false when there is none. */
bool g3d_world_ground(G3dWorld *w, Vec3 at, float up, float down,
                      float *height);
/* Moves a sphere out of every triangle it overlaps; true if it touched. */
bool g3d_world_push_sphere(G3dWorld *w, Vec3 *centre, float radius);

/* A character: an upright capsule that walks, steps up ledges, slides
 * along walls, falls and lands. Fill it in, then call g3d_body_move()
 * every frame. */
typedef struct {
  Vec3 position;  /* the feet */
  Vec3 velocity;  /* units a second; set velocity.y to jump */
  float radius;   /* 0 means 0.3 */
  float height;   /* 0 means 1.8 */
  float step;     /* the highest ledge walked up; 0 means 0.3 */
  float gravity;  /* 0 means 16 units a second a second */
  bool on_ground; /* set by g3d_body_move() */
} G3dBody;

/* Moves the body for `seconds`: horizontally towards `walk` (a velocity;
 * its y is ignored) at `accel` (how quickly it gets there, about 10 on the
 * ground; 0 means instantly), then down with gravity, against the world. */
void g3d_body_move(G3dBody *b, G3dWorld *w, Vec3 walk, float accel,
                   float seconds);

#ifdef __cplusplus
}
#endif

#endif
