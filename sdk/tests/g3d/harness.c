/* The SDK's 3D and 2D on a PC: the real sdk/runtime/app_g3d.c,
 * app_g3d_model.c, app_g3d_gltf.c, app_g3d_world.c, app_g2d.c, app_cgltf.c
 * and src/os/P3d9.c, built for
 * a 32-bit PC (GPU addresses are 32-bit pointers) by run.py, drawing through
 * pica.c's PICA200. The rest of the runtime and the OS (the 3D slider, the
 * screens, image decoding) are stand-ins below. It checks logic, matrices,
 * the shaders' words and the command lists' meaning, not the hardware: see
 * README.md. Pictures go to the output folder as BMPs. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include "app_g3d.h" /* the runtime's own types, to look inside */
#include "assets.h"
#include "font.h"

typedef uint8_t u8;
typedef uint32_t u32;

extern int pica_lists, pica_tris, pica_culled_tris;
int gpu_p3d(u32 list, u32 bytes, u32 dst, u32 clear);

/* ---- Stand-ins for the rest of the runtime and the OS ------------------- */

volatile uint8_t *g_fb_top;
u32 (*g_app_g3d_present)(u32 dirty);
void (*g_app_g3d_off)(void);

static u8 fb_top[400 * 240 * 3];
static u8 fb_bot[320 * 240 * 3];
static int slider = 0, capable = 1, stereo_state = 0;
static u32 micros;

uint8_t *gfx_framebuffer(Screen s) {
  if (s == SCREEN_BOTTOM)
    return fb_bot;
  return (uint32_t)(uintptr_t)g_fb_top == 0x23E80000u ? fb_top : (u8 *)g_fb_top;
}

/* A tiny stand-in for a Figtree font (FONT_REGULAR): "I" a bar two texels
 * wide and six high, "L" a bar with a foot, space an advance. */
static u8 fake_atlas[16 * 8];
static AssetGlyph fake_glyphs[96];
static const AssetFontHead fake_head = {0x20, 96, 8, 2, 12, 16, 8, 0};
static Font fake_font;
const Font *app_font(GfxFont f) {
  if (f != FONT_REGULAR)
    return NULL;
  if (!fake_font.head) {
    for (int y = 0; y < 6; y++) {
      fake_atlas[y * 16 + 0] = fake_atlas[y * 16 + 1] = 255; /* I */
      fake_atlas[y * 16 + 4] = 255;                          /* L */
    }
    for (int x = 4; x < 8; x++) fake_atlas[5 * 16 + x] = 255;
    fake_glyphs['I' - 0x20] = (AssetGlyph){1, 7, 2, 6, 5, 0, 0, 0};
    fake_glyphs['L' - 0x20] = (AssetGlyph){0, 7, 4, 6, 6, 0, 4, 0};
    fake_glyphs[0] = (AssetGlyph){0, 0, 0, 0, 3, 0, 0, 0};
    fake_font.head = &fake_head;
    fake_font.glyphs = fake_glyphs;
    fake_font.atlas = fake_atlas;
  }
  return &fake_font;
}
const u8 *app_mono_glyph(unsigned c) {
  return c >= 0x20u && c <= 0x7Eu ? font_data[c - 0x20u] : NULL;
}
void app_dirty(Screen s) { (void)s; }
bool app_from_home(void) { return true; }
int gpu_alive(void) { return 1; }
void gpu_wait_idle(void) {}
void os_cache_sync(void) {}
uint64_t sys_micros(void) { return micros += 1000; }
int stereo_capable(void) { return capable; }
u8 stereo_slider_raw(void) { return (u8)slider; }
int stereo_slider(u8 raw) { return raw; } /* the harness gives 0..255 */
int stereo_enable(int on, int pos) {
  (void)pos;
  stereo_state = on;
  return 1;
}
void gpu_3d_info(u32 *a, u32 *b, u32 *c, u32 *d, u32 *e, u32 *f) {
  *a = *b = *c = *d = *e = *f = 0;
}
static const char *img_err = "";
const char *gfx_image_error(void) { return img_err; }
GfxImage *gfx_image_load(const char *path) { (void)path; img_err = "no images on the host"; return NULL; }
GfxImage *gfx_image_load_memory(const void *d, size_t n) { (void)d; (void)n; img_err = "no images on the host"; return NULL; }
void gfx_image_free(GfxImage *img) { if (img) { free(img->pixels); free(img); } }
void *fs_read_file(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  void *d;
  long n;
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  d = malloc((size_t)n + 1);
  if (fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); fclose(f); return NULL; }
  fclose(f);
  *size = (size_t)n;
  return d;
}

/* ---- Pictures ------------------------------------------------------------ */

static char out_dir[256] = ".";

static void put32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* A framebuffer in the SDK's layout as a 400x240 24-bit BMP in out_dir. */
static void save_fb(const char *name, const u8 *fb) {
  static u8 bmp[54 + 400 * 240 * 3];
  char path[400];
  FILE *f;
  memset(bmp, 0, 54);
  bmp[0] = 'B'; bmp[1] = 'M';
  put32(bmp + 2, sizeof(bmp)); put32(bmp + 10, 54); put32(bmp + 14, 40);
  put32(bmp + 18, 400); put32(bmp + 22, 240);
  bmp[26] = 1; bmp[28] = 24;
  for (int y = 0; y < 240; y++) /* BMP rows bottom up, B G R */
    for (int x = 0; x < 400; x++)
      memcpy(bmp + 54 + ((239 - y) * 400 + x) * 3, fb + ((x * 240) + (239 - y)) * 3, 3);
  snprintf(path, sizeof(path), "%s/%s", out_dir, name);
  f = fopen(path, "wb");
  if (f) { fwrite(bmp, 1, sizeof(bmp), f); fclose(f); }
}

/* The bottom screen's framebuffer as a 320x240 BMP. */
static void save_bot(const char *name) {
  static u8 bmp[54 + 320 * 240 * 3];
  char path[400];
  FILE *f;
  memset(bmp, 0, 54);
  bmp[0] = 'B'; bmp[1] = 'M';
  put32(bmp + 2, sizeof(bmp)); put32(bmp + 10, 54); put32(bmp + 14, 40);
  put32(bmp + 18, 320); put32(bmp + 22, 240);
  bmp[26] = 1; bmp[28] = 24;
  for (int y = 0; y < 240; y++)
    for (int x = 0; x < 320; x++)
      memcpy(bmp + 54 + ((239 - y) * 320 + x) * 3, fb_bot + ((x * 240) + (239 - y)) * 3, 3);
  snprintf(path, sizeof(path), "%s/%s", out_dir, name);
  f = fopen(path, "wb");
  if (f) { fwrite(bmp, 1, sizeof(bmp), f); fclose(f); }
}

static void pixel(const u8 *fb, int x, int y, int rgb[3]) {
  const u8 *p = fb + ((x * 240) + (239 - y)) * 3;
  rgb[0] = p[2]; rgb[1] = p[1]; rgb[2] = p[0];
}

static int lum(const u8 *fb, int x, int y) {
  int c[3];
  pixel(fb, x, y, c);
  return c[0] + c[1] + c[2];
}

/* ---- Checks ---------------------------------------------------------------- */

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b, e) (fabsf((float)(a) - (float)(b)) <= (e))

static G3dTexture *checker(int size, int sq, uint32_t a, uint32_t b) {
  GfxImage img = {size, size, malloc(size * size * 4)};
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++)
      img.pixels[y * size + x] = 0xFF000000u | (((x / (size / sq) + y / (size / sq)) & 1) ? a : b);
  /* a marker in the image's top-left corner: red */
  for (int y = 0; y < size / 8; y++) for (int x = 0; x < size / 8; x++) img.pixels[y * size + x] = 0xFFFF0000u;
  G3dTexture *t = g3d_texture_from_image(&img);
  free(img.pixels);
  return t;
}

static G3dTexture *glow(void) {
  GfxImage img = {64, 64, malloc(64 * 64 * 4)};
  for (int y = 0; y < 64; y++)
    for (int x = 0; x < 64; x++) {
      float dx = (x - 31.5f) / 32, dy = (y - 31.5f) / 32, a = 1 - sqrtf(dx * dx + dy * dy);
      int ai = a <= 0 ? 0 : (int)(a * a * 255);
      img.pixels[y * 64 + x] = ((uint32_t)ai << 24) | 0xFFF0B0u;
    }
  G3dTexture *t = g3d_texture_from_image(&img);
  free(img.pixels);
  return t;
}

/* What app_present() would do after g3d_end(). */
static u32 present(u32 dirty) { return g_app_g3d_present ? g_app_g3d_present(dirty) : 0; }

static G3dCamera front_cam(float z) {
  G3dCamera c = {0};
  c.position = vec3(0, 0, z);
  c.target = vec3(0, 0, 0);
  return c;
}

/* ---- Scenes ----------------------------------------------------------------- */

static G3dTexture *tiles, *crate, *spark;
static G3dMesh *floor_m, *cube, *ball, *glass;
static G3dCamera cam;

static void scene(float spin) {
  Mat4 m;
  float sx, sy;
  g3d_begin(&cam);
  g3d_draw(floor_m, NULL);
  m = mat4_mul(mat4_translate(-1.4f, 0.9f, 0), mat4_mul(mat4_rotate_y(spin), mat4_rotate_x(spin * 0.5f)));
  g3d_draw(cube, &m);
  m = mat4_translate(1.4f, 0.6f, 0.4f);
  g3d_draw(ball, &m);
  m = mat4_transform(vec3(0.2f, 0.8f, 1.6f), vec3(0, spin * 0.3f, 0), vec3(1, 1, 1));
  g3d_draw(glass, &m);
  if (g3d_project(vec3(-1.4f, 2.1f, 0), &sx, &sy))
    g3d_sprite_part(spark, 0, 0, 64, 64, sx - 28, sy - 28, 56, 56, 220);
}

static void test_scene(void) {
  float yaw = 0.6f, pitch = 0.35f, dist = 6;
  tiles = checker(64, 4, 0x464C60, 0x343848);
  crate = checker(100, 2, 0xE6A046, 0xC87832); /* stretched to 128 */
  spark = glow();
  floor_m = g3d_mesh_plane(12, 12, 0xFFFFFF, 6);
  cube = g3d_mesh_cube(1.2f, 0xFFFFFF);
  ball = g3d_mesh_sphere(0.6f, 32, 0x64C8FF);
  glass = g3d_mesh_box(0.9f, 1.6f, 0.9f, 0x78FFC8);
  CHECK(tiles && crate && spark && floor_m && cube && ball && glass);
  CHECK(g3d_texture_width(crate) == 100 && g3d_texture_height(crate) == 100);
  g3d_mesh_texture(floor_m, tiles);
  g3d_mesh_texture(cube, crate);
  g3d_mesh_blend(glass, G3D_ALPHA);
  g3d_mesh_alpha(glass, 110);
  cam.target = vec3(0, 0.6f, 0);
  cam.position = vec3(sinf(yaw) * cosf(pitch) * dist, 0.6f + sinf(pitch) * dist, cosf(yaw) * cosf(pitch) * dist);
  cam.fov = 55;

  scene(0.7f);
  CHECK(g3d_end());
  CHECK(!g3d_stereo_on() && g3d_eye_count() == 1);
  save_fb("scene_2d.bmp", fb_top);
  CHECK(present(1) == 0);
  {
    float sx, sy;
    int rgb[3], d, t, us;
    CHECK(g3d_project(vec3(1.4f, 0.6f, 0.4f), &sx, &sy));
    pixel(fb_top, (int)sx, (int)sy, rgb);
    printf("sphere centre at %.1f,%.1f: %d %d %d\n", sx, sy, rgb[0], rgb[1], rgb[2]);
    CHECK(rgb[2] > rgb[0] + 60); /* blue */
    g3d_stats(&d, &t, &us);
    printf("stats: %d draws, %d triangles, %d culled\n", d, t, g3d_culled());
    CHECK(d == 4 && t == 2 + 12 + 32 * 16 * 2 + 12 && g3d_culled() == 0);
  }

  /* Stereo: slider at the top */
  slider = 255;
  scene(0.7f);
  CHECK(g3d_end());
  CHECK(g3d_stereo_on() && g3d_eye_count() == 2 && stereo_state == 1);
  {
    u32 right = present(1);
    CHECK(right != 0);
    save_fb("stereo_left.bmp", fb_top);
    save_fb("stereo_right.bmp", (const u8 *)(uintptr_t)right);
    g3d_select_eye(1);
    CHECK((u8 *)g_fb_top == (u8 *)(uintptr_t)right);
    g3d_select_eye(0);
    CHECK((uintptr_t)g_fb_top == 0x23E80000u);
    CHECK(present(2) == right); /* the bottom screen alone keeps both eyes */
    CHECK(present(1) == 0 && stereo_state == 0 && !g3d_stereo_on());
  }
  g3d_stereo(0);
  scene(0.7f);
  CHECK(g3d_end() && !g3d_stereo_on());
  g3d_stereo(1);
  slider = 0;

  /* Many draws: the command list grows */
  g3d_begin(&cam);
  for (int i = 0; i < 1500; i++) {
    Mat4 m = mat4_mul(mat4_translate((i % 40) * 0.3f - 6, 0.2f, (i / 40) * 0.3f - 6), mat4_scale(0.2f, 0.2f, 0.2f));
    g3d_draw(cube, &m);
  }
  CHECK(g3d_end());
  printf("1500 cubes: %d culled\n", g3d_culled());
  save_fb("many.bmp", fb_top);
}

static void test_orientation(void) {
  int rgb[3];
  G3dCamera fc = front_cam(3);
  G3dVertex q[4] = {{-1, 1, 0, 0, 0, 0xFFFFFF, 0, 0, 0}, {1, 1, 0, 1, 0, 0xFFFFFF, 0, 0, 0},
                    {1, -1, 0, 1, 1, 0xFFFFFF, 0, 0, 0}, {-1, -1, 0, 0, 1, 0xFFFFFF, 0, 0, 0}};
  uint16_t qi[6] = {0, 3, 2, 0, 2, 1};
  G3dMesh *quad = g3d_mesh_new(q, 4, qi, 6);
  float x0, y0;
  g3d_background(0, 0);
  g3d_mesh_texture(quad, tiles);
  g3d_texture_smooth(tiles, false);
  CHECK(g3d_mesh_triangles(quad) == 2);
  g3d_begin(&fc);
  g3d_draw(quad, NULL);
  g3d_sprite(crate, 0, 0, 100, 100);
  CHECK(g3d_end());
  save_fb("orientation.bmp", fb_top);
  g3d_project(vec3(-0.95f, 0.95f, 0), &x0, &y0);
  pixel(fb_top, (int)x0, (int)y0, rgb);
  CHECK(rgb[0] > 200 && rgb[1] < 40);
  g3d_project(vec3(0.95f, -0.95f, 0), &x0, &y0);
  pixel(fb_top, (int)x0, (int)y0, rgb);
  CHECK(!(rgb[0] > 200 && rgb[1] < 40));
  pixel(fb_top, 3, 3, rgb);
  CHECK(rgb[0] > 200 && rgb[1] < 40);
  pixel(fb_top, 96, 96, rgb);
  CHECK(!(rgb[0] > 200 && rgb[1] < 40));
  g3d_mesh_free(quad);
  g3d_background(0x284A6Eu, 0x0C0E1Au);
}

/* The lit shader: brighter towards the light, the light's colour, and unlit
 * meshes flat. */
static void test_lighting(void) {
  G3dCamera fc = front_cam(3);
  G3dMesh *s = g3d_mesh_sphere(1.0f, 32, 0xFFFFFF);
  float lx, ly, rx, ry;
  int c[3];
  g3d_background(0, 0);
  g3d_light(vec3(1, 0, 0), 0.2f);
  g3d_begin(&fc);
  g3d_draw(s, NULL);
  CHECK(g3d_end());
  g3d_project(vec3(-0.7f, 0, 0.7f), &lx, &ly);
  g3d_project(vec3(0.7f, 0, 0.7f), &rx, &ry);
  printf("lit from +X: left %d, right %d\n", lum(fb_top, (int)lx, (int)ly), lum(fb_top, (int)rx, (int)ry));
  CHECK(lum(fb_top, (int)rx, (int)ry) > lum(fb_top, (int)lx, (int)ly) + 300);
  /* the far side gets the ambient alone: 0.2 of white */
  pixel(fb_top, (int)lx, (int)ly, c);
  CHECK(NEAR(c[0], 51, 3) && NEAR(c[1], 51, 3) && NEAR(c[2], 51, 3));
  save_fb("lit_x.bmp", fb_top);

  g3d_light_color(0xFF0000, 0x000000);
  g3d_begin(&fc);
  g3d_draw(s, NULL);
  CHECK(g3d_end());
  pixel(fb_top, (int)rx, (int)ry, c);
  CHECK(c[0] > 120 && c[1] == 0 && c[2] == 0);
  pixel(fb_top, (int)lx, (int)ly, c);
  CHECK(c[0] == 0 && c[1] == 0 && c[2] == 0);

  /* The debugging views: |n| for views 1-3 (the transform is none), the
   * light's strength for 4. At (+-0.7, 0, 0.7) n is about (0.7, 0, 0.7). */
  for (int v = 1; v <= 4; v++) {
    int l[3];
    g3d_debug_view(v);
    g3d_begin(&fc);
    g3d_draw(s, NULL);
    CHECK(g3d_end());
    pixel(fb_top, (int)rx, (int)ry, c);
    pixel(fb_top, (int)lx, (int)ly, l);
    printf("debug view %d: right %d %d %d, left %d %d %d\n", v, c[0], c[1],
           c[2], l[0], l[1], l[2]);
    if (v < 4) {
      CHECK(NEAR(c[0], 178, 25) && c[1] < 25 && NEAR(c[2], 178, 25));
      CHECK(NEAR(l[0], 178, 25) && l[1] < 25 && NEAR(l[2], 178, 25));
    } else {
      CHECK(NEAR(c[0], 178, 25) && NEAR(c[1], 178, 25) && NEAR(c[2], 178, 25));
      CHECK(l[0] == 0 && l[1] == 0 && l[2] == 0);
    }
  }
  g3d_debug_view(0);

  g3d_mesh_lighting(s, false);
  g3d_begin(&fc);
  g3d_draw(s, NULL);
  CHECK(g3d_end());
  CHECK(lum(fb_top, (int)rx, (int)ry) == lum(fb_top, (int)lx, (int)ly) &&
        lum(fb_top, (int)rx, (int)ry) == 765);

  g3d_light(vec3(0.4f, 0.75f, 0.53f), 0.4f);
  g3d_mesh_free(s);
  g3d_background(0x284A6Eu, 0x0C0E1Au);
}

/* Back faces and the view's edges. */
static void test_culling(void) {
  G3dCamera c = {0};
  int before, top, front;
  float x, y, fx, fy;
  Mat4 m;
  c.position = vec3(0, 2.5f, 3);
  c.target = vec3(0, 0, 0);
  g3d_light(vec3(0, 1, 0), 0.2f); /* only the top lit */
  before = pica_culled_tris;
  g3d_begin(&c);
  g3d_draw(cube, NULL);
  CHECK(g3d_end());
  printf("cube: %d of 12 triangles culled as back faces\n", pica_culled_tris - before);
  CHECK(pica_culled_tris - before == 8); /* back, bottom, left, right */
  /* The top face, lit, is what shows at the top: had the winding been
   * wrong, the inside of the bottom face (dark) would. */
  g3d_project(vec3(0, 0.6f, -0.2f), &x, &y);
  g3d_project(vec3(0, 0.1f, 0.6f), &fx, &fy); /* the front face, unlit */
  top = lum(fb_top, (int)x, (int)y);
  front = lum(fb_top, (int)fx, (int)fy);
  printf("cube: top %d, front %d\n", top, front);
  CHECK(top > 3 * front && front > 0);
  save_fb("cull_cube.bmp", fb_top);
  /* A mirrored cube: culling turns round with the winding. */
  m = mat4_scale(-1, 1, 1);
  before = pica_culled_tris;
  g3d_begin(&c);
  g3d_draw(cube, &m);
  CHECK(g3d_end());
  CHECK(pica_culled_tris - before == 8);
  CHECK(lum(fb_top, (int)x, (int)y) > 3 * lum(fb_top, (int)fx, (int)fy));
  /* The sphere: the top lit too. */
  g3d_begin(&c);
  g3d_draw(ball, NULL);
  CHECK(g3d_end());
  g3d_project(vec3(0, 0.55f, 0.1f), &x, &y);
  CHECK(lum(fb_top, (int)x, (int)y) > 400);
  /* Behind the camera, and beside it: skipped before the GPU. */
  before = pica_tris;
  g3d_begin(&c);
  for (int i = 0; i < 50; i++) {
    m = mat4_translate((float)(i % 10) - 5, 0, 10 + (float)(i / 10));
    g3d_draw(cube, &m);
    m = mat4_translate(40 + (float)i, 0, 0);
    g3d_draw(cube, &m);
  }
  CHECK(g3d_end());
  CHECK(g3d_culled() == 100 && pica_tris == before + 2); /* the backdrop */
  g3d_light(vec3(0.4f, 0.75f, 0.53f), 0.4f);
}

/* Drawing into a texture, then showing it as a sprite and on a mesh. */
static void test_target(void) {
  G3dTexture *t = g3d_target_new(128, 128);
  G3dCamera tc = front_cam(5), fc = front_cam(3);
  G3dMesh *red = g3d_mesh_cube(0.8f, 0xFF2020);
  G3dVertex q[4] = {{-1, 1, 0, 0, 0, 0xFFFFFF, 0, 0, 0}, {1, 1, 0, 1, 0, 0xFFFFFF, 0, 0, 0},
                    {1, -1, 0, 1, 1, 0xFFFFFF, 0, 0, 0}, {-1, -1, 0, 0, 1, 0xFFFFFF, 0, 0, 0}};
  uint16_t qi[6] = {0, 3, 2, 0, 2, 1};
  G3dMesh *quad = g3d_mesh_new(q, 4, qi, 6);
  Mat4 m = mat4_translate(-1.0f, 1.2f, 0); /* up and to the left */
  int c[3];
  float x, y;

  CHECK(t && !g3d_target_new(100, 100) && !g3d_target_new(512, 512));
  g3d_mesh_lighting(red, false);
  g3d_background(0x000000, 0x000000);
  g3d_begin_target(t, &tc);
  g3d_draw(red, &m);
  CHECK(g3d_end());
  g3d_mesh_texture(quad, t);
  g3d_background(0x202020, 0x202020);
  g3d_begin(&fc);
  g3d_sprite(t, 0, 0, 128, 128);
  m = mat4_translate(0.6f, 0, 0);
  g3d_draw(quad, &m);
  CHECK(g3d_end());
  save_fb("target.bmp", fb_top);
  /* The cube: in the target's upper left, so the sprite's. */
  pixel(fb_top, 40, 34, c);
  printf("target sprite, upper left: %d %d %d\n", c[0], c[1], c[2]);
  CHECK(c[0] > 200 && c[1] < 60);
  pixel(fb_top, 100, 100, c);
  CHECK(c[0] < 60);
  /* And on the quad (v = 0 at its top): its upper left too. */
  g3d_project(vec3(0.6f - 0.375f, 0.469f, 0), &x, &y); /* uv 40/128, 34/128 */
  pixel(fb_top, (int)x, (int)y, c);
  CHECK(c[0] > 200 && c[1] < 60);
  g3d_project(vec3(0.6f + 0.6f, -0.6f, 0), &x, &y);
  pixel(fb_top, (int)x, (int)y, c);
  CHECK(c[0] < 60);
  g3d_mesh_free(red);
  g3d_mesh_free(quad);
  g3d_texture_free(t);
  g3d_background(0x284A6Eu, 0x0C0E1Au);
}

/* A skinned bar bending and a spinning cube (make_models.py). */
static void test_animation(const char *path, const char *bmp) {
  G3dModel *m = g3d_model_load(path);
  G3dAnimator *a;
  int bend, spin, spawn, found = 0;
  Mat4 w;
  printf("%s: %s\n", path, m ? "loaded" : g3d_error());
  CHECK(m != NULL);
  if (!m)
    return;
  CHECK(g3d_model_mesh_count(m) == 2 && g3d_model_clip_count(m) == 2);
  bend = g3d_model_clip_find(m, "bend");
  spin = g3d_model_clip_find(m, "SPI");
  CHECK(bend == 0 && spin == 1 && g3d_model_clip_find(m, "jump") == -1);
  CHECK(NEAR(g3d_model_clip_length(m, bend), 1.0f, 1e-4f) &&
        NEAR(g3d_model_clip_length(m, spin), 2.0f, 1e-4f));
  spawn = g3d_model_node_find(m, "spawn");
  CHECK(spawn == 5 && !strcmp(g3d_model_node_name(m, spawn), "Spawn"));
  w = g3d_model_node_matrix(m, spawn);
  CHECK(NEAR(w.m[0][3], 1, 1e-5f) && NEAR(w.m[1][3], 0, 1e-5f) && NEAR(w.m[2][3], 2, 1e-5f));

  a = g3d_animator_new(m);
  CHECK(a != NULL);
  g3d_animator_play(a, bend, false, 0);
  g3d_animator_update(a, 0.5f);
  CHECK(!g3d_animator_done(a));
  g3d_animator_update(a, 0.75f);
  CHECK(g3d_animator_done(a) && NEAR(g3d_animator_time(a), 1.0f, 1e-5f));
  {
    /* The bar's top, (0, 2, 0) give or take its 0.1 half width, turned 90
     * degrees about Bone1 at (0, 1, 0): to (-1, 1, 0). */
    const G3dMesh *sk = NULL;
    for (int i = 0; i < m->nmesh; i++)
      if (m->part[i].skin >= 0)
        sk = &a->mesh[i];
    CHECK(sk != NULL);
    for (u32 v = 0; sk && v < sk->nv; v++)
      if (NEAR(sk->vtx[v].pos[0], -1.0f, 0.02f) && NEAR(sk->vtx[v].pos[1], 1.1f, 0.02f))
        found++;
    printf("bent bar: %d vertices at the top's new place\n", found);
    CHECK(found >= 4);
  }
  /* Spin at 0.5 s: 90 degrees about Y, the step still down, the cubic
   * scale 1.25 by 1.5 (glTF Appendix C). */
  g3d_animator_play(a, spin, true, 0);
  g3d_animator_update(a, 0.5f);
  w = g3d_animator_node_matrix(a, 4);
  CHECK(NEAR(w.m[1][3], 0.5f, 1e-4f) && NEAR(w.m[0][3], 2.0f, 1e-4f));
  {
    float sx = sqrtf(w.m[0][0] * w.m[0][0] + w.m[1][0] * w.m[1][0] + w.m[2][0] * w.m[2][0]);
    float sy = sqrtf(w.m[0][1] * w.m[0][1] + w.m[1][1] * w.m[1][1] + w.m[2][1] * w.m[2][1]);
    printf("spin at 0.5 s: scale %.3f %.3f, x axis -> %.3f %.3f %.3f\n", sx, sy,
           w.m[0][0] / sx, w.m[1][0] / sx, w.m[2][0] / sx);
    CHECK(NEAR(sx, 1.25f, 1e-3f) && NEAR(sy, 1.5f, 1e-3f));
    CHECK(NEAR(w.m[2][0] / sx, -1.0f, 1e-3f)); /* +X turned to -Z */
  }
  g3d_animator_update(a, 0.75f); /* 1.25 s: the step is up */
  w = g3d_animator_node_matrix(a, 4);
  CHECK(NEAR(w.m[1][3], 1.5f, 1e-4f));
  g3d_animator_update(a, 1.0f); /* 2.25 s: looped to 0.25 */
  CHECK(NEAR(g3d_animator_time(a), 0.25f, 1e-4f) && !g3d_animator_done(a));
  /* A fade back to Bend, half way */
  g3d_animator_play(a, bend, true, 0.5f);
  g3d_animator_update(a, 0.25f);
  g3d_animator_update(a, 0.0f);
  {
    G3dCamera c = {0};
    c.position = vec3(1, 1.5f, 6);
    c.target = vec3(1, 1, 0);
    g3d_begin(&c);
    g3d_draw_animator(a, NULL);
    CHECK(g3d_end());
    save_fb(bmp, fb_top);
  }
  g3d_animator_free(a);
  g3d_model_free(m);
}

static void test_collision(void) {
  G3dWorld *w = g3d_world_new();
  G3dMesh *ground = g3d_mesh_plane(20, 20, 0xFFFFFF, 1);
  G3dHit hit;
  G3dBody b = {0};
  float h;
  int i;
  CHECK(w && g3d_world_add_mesh(w, ground, NULL));
  CHECK(g3d_world_add_box(w, vec3(1, 0, -1), vec3(2, 0.2f, 1)));     /* a step */
  CHECK(g3d_world_add_box(w, vec3(4, 0, -2), vec3(4.5f, 2, 2)));     /* a wall */
  CHECK(g3d_world_add_box(w, vec3(-3, 0, -1), vec3(-2, 1, 1)));      /* too high */
  CHECK(g3d_world_triangles(w) == 2 + 36);
  CHECK(g3d_world_ray(w, vec3(0, 5, 0), vec3(0, -5, 0), &hit));
  CHECK(NEAR(hit.t, 0.5f, 1e-4f) && NEAR(hit.point.y, 0, 1e-4f) && NEAR(hit.normal.y, 1, 1e-4f));
  CHECK(g3d_world_ray(w, vec3(0, 1, 0), vec3(10, 1, 0), &hit));
  CHECK(NEAR(hit.point.x, 4, 1e-3f) && NEAR(hit.normal.x, -1, 1e-4f));
  CHECK(!g3d_world_ray(w, vec3(0, 5, 0), vec3(0, 3, 0), NULL));
  CHECK(g3d_world_ground(w, vec3(1.5f, 1, 0), 0, 2, &h) && NEAR(h, 0.2f, 1e-4f));
  CHECK(!g3d_world_ground(w, vec3(30, 1, 0), 0, 2, &h));
  {
    Vec3 c = vec3(3.9f, 1, 0);
    CHECK(g3d_world_push_sphere(w, &c, 0.3f));
    CHECK(NEAR(c.x, 3.7f, 1e-3f) && NEAR(c.y, 1, 1e-4f));
    c = vec3(0, 2, 0);
    CHECK(!g3d_world_push_sphere(w, &c, 0.3f));
  }

  b.on_ground = true;
  for (i = 0; i < 120; i++) { /* two seconds at 2 a second, towards the wall */
    g3d_body_move(&b, w, vec3(2, 0, 0), 0, 1.0f / 60);
    if (b.position.x > 1.4f && b.position.x < 1.6f)
      CHECK(NEAR(b.position.y, 0.2f, 1e-3f)); /* on the step */
  }
  printf("body after the step and the wall: %.3f %.3f %.3f %s\n", b.position.x,
         b.position.y, b.position.z, b.on_ground ? "on the ground" : "in the air");
  CHECK(b.position.x > 3.6f && b.position.x < 3.75f && NEAR(b.position.y, 0, 1e-3f) && b.on_ground);
  for (i = 0; i < 240; i++) /* back past the start, into the high box */
    g3d_body_move(&b, w, vec3(-2, 0, 0), 0, 1.0f / 60);
  printf("body at the high box: %.3f %.3f\n", b.position.x, b.position.y);
  CHECK(b.position.x > -1.75f && b.position.x < -1.6f && NEAR(b.position.y, 0, 1e-3f));
  b.velocity.y = 6; /* a jump */
  g3d_body_move(&b, w, vec3(0, 0, 0), 10, 1.0f / 60);
  CHECK(!b.on_ground && b.position.y > 0);
  for (i = 0; i < 120 && !b.on_ground; i++)
    g3d_body_move(&b, w, vec3(0, 0, 0), 10, 1.0f / 60);
  printf("landed after %d frames\n", i);
  CHECK(b.on_ground && NEAR(b.position.y, 0, 1e-3f) && i > 30 && i < 60);
  /* A jump onto the high box from beside it */
  b.velocity.y = 6;
  for (i = 0; i < 120; i++) {
    g3d_body_move(&b, w, vec3(-1.5f, 0, 0), 10, 1.0f / 60);
    if (b.on_ground)
      break;
  }
  printf("after jumping onto the box: %.3f %.3f\n", b.position.x, b.position.y);
  CHECK(NEAR(b.position.y, 1, 1e-3f) && b.on_ground);
  /* A ceiling: a slab 2.5 up over (6, 0, 6); a jump stops under it */
  CHECK(g3d_world_add_box(w, vec3(5, 2.5f, 5), vec3(7, 2.7f, 7)));
  b.position = vec3(6, 0, 6);
  b.velocity = vec3(0, 6, 0);
  b.on_ground = true;
  {
    float top_y = 0;
    for (i = 0; i < 120; i++) {
      g3d_body_move(&b, w, vec3(0, 0, 0), 10, 1.0f / 60);
      if (b.position.y > top_y)
        top_y = b.position.y;
      if (b.on_ground && i > 2)
        break;
    }
    printf("under the slab: highest feet %.3f\n", top_y);
    CHECK(NEAR(top_y, 2.5f - 1.8f, 1e-3f) && b.on_ground);
  }
  /* Off the edge of the world: falls */
  b.position = vec3(9.5f, 0, 5);
  b.velocity = vec3(0, 0, 0);
  b.on_ground = true;
  for (i = 0; i < 60; i++)
    g3d_body_move(&b, w, vec3(3, 0, 0), 0, 1.0f / 60);
  CHECK(!b.on_ground && b.position.y < -1);
  g3d_mesh_free(ground);
  g3d_world_free(w);
}

/* A .g3d file from g3dconv.py against the same .glb read on the console. */
static void compare(const char *glb, const char *g3d, const char *bmp) {
  G3dModel *a = g3d_model_load(glb), *b = g3d_model_load(g3d);
  int bad = 0;
  printf("%s vs %s: %s, %s\n", glb, g3d, a ? "loaded" : g3d_error(), b ? "loaded" : g3d_error());
  CHECK(a && b);
  if (!a || !b) {
    g3d_model_free(a);
    g3d_model_free(b);
    return;
  }
  CHECK(a->nmesh == b->nmesh && a->triangles == b->triangles && a->nnode == b->nnode &&
        a->nclip == b->nclip && a->nskin == b->nskin && a->animated == b->animated);
  for (int i = 0; i < a->nmesh && i < b->nmesh; i++) {
    const G3dMesh *x = &a->mesh[i], *y = &b->mesh[i];
    if (x->nv != y->nv || x->ni != y->ni || memcmp(x->idx, y->idx, x->ni * 2) ||
        x->blend != y->blend || x->cull != y->cull || x->lit != y->lit) {
      bad++;
      continue;
    }
    for (u32 v = 0; v < x->nv; v++) {
      const float *p = (const float *)&x->vtx[v], *q = (const float *)&y->vtx[v];
      for (int k = 0; k < 13; k++)
        if (!NEAR(p[k], q[k], k >= 6 && k < 10 ? 0.004f : 1e-4f)) {
          if (bad < 4)
            printf("  part %d vertex %u value %d: %f vs %f\n", i, v, k, p[k], q[k]);
          bad++;
          break;
        }
    }
  }
  for (int i = 0; i < a->nclip && i < b->nclip; i++)
    CHECK(!strcmp(a->clip[i].name, b->clip[i].name) && a->clip[i].nchan == b->clip[i].nchan);
  printf("  %d parts differ\n", bad);
  CHECK(bad == 0);
  if (b->ntex) {
    const u8 *t = b->tex[0]->data;
    printf("  .g3d texture %ux%u, first texel A %u B %u G %u R %u\n", b->tex[0]->w, b->tex[0]->h, t[0], t[1], t[2], t[3]);
    CHECK(t[0] == 255 && t[3] == 255 && t[2] == 0 && t[1] == 0); /* red */
  }
  {
    Vec3 lo, hi, c;
    float r;
    G3dCamera mc = {0};
    g3d_model_bounds(b, &lo, &hi);
    c = vec3_scale(vec3_add(lo, hi), 0.5f);
    r = vec3_length(vec3_sub(hi, lo)) * 0.5f;
    mc.target = c;
    mc.position = vec3_add(c, vec3(r * 1.2f, r * 0.9f, r * 1.6f));
    mc.far_clip = r * 10;
    mc.near_clip = r * 0.01f;
    g3d_begin(&mc);
    g3d_draw_model(b, NULL);
    CHECK(g3d_end());
    save_fb(bmp, fb_top);
  }
  g3d_model_free(a);
  g3d_model_free(b);
}


/* ---- 2D ---------------------------------------------------------------------- */

#define IS(c, r, g, b) (NEAR((c)[0], r, 3) && NEAR((c)[1], g, 3) && NEAR((c)[2], b, 3))

/* A w x h image: red top left, green top right, blue bottom left, white
 * bottom right, a quarter each; padded (2D) or stretched (3D). */
static G3dTexture *quads_image(int w, int h, bool pad) {
  GfxImage img = {w, h, malloc((size_t)w * h * 4)};
  G3dTexture *t;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      img.pixels[y * w + x] = y < h / 2 ? (x < w / 2 ? 0xFFFF0000u : 0xFF00FF00u)
                                        : (x < w / 2 ? 0xFF0000FFu : 0xFFFFFFFFu);
  t = pad ? g2d_texture_from_image(&img) : g3d_texture_from_image(&img);
  free(img.pixels);
  return t;
}

static void test_2d(void) {
  int c[3], q, b;
  float x, y;
  G3dTexture *img = quads_image(12, 10, true), *t;

  /* A padded texture keeps its size: 12 x 10 in a 16 x 16 texture. */
  CHECK(img && img->padded && img->w == 16 && img->h == 16 && img->img_w == 12 &&
        img->img_h == 10 && !img->smooth);

  /* Drawing outside a frame does nothing. */
  g2d_rect(0, 0, 10, 10, 0xFFFFFFu, 255);
  CHECK(strstr(g3d_error(), "frame") != NULL);

  /* Shapes and an image, pixel exact. */
  g2d_background(0x000000u);
  CHECK(g2d_begin(SCREEN_TOP));
  g2d_rect(10, 10, 20, 20, 0xFF0000u, 255);
  g2d_image(img, 100, 50);
  g2d_rect(-50, -50, 10, 10, 0xFFFFFFu, 255);   /* off the screen: dropped */
  CHECK(g2d_end());
  g2d_stats(&q, &b);
  CHECK(q == 2 && b == 2);
  save_fb("2d_basic.bmp", fb_top);
  pixel(fb_top, 15, 15, c); CHECK(IS(c, 255, 0, 0));
  pixel(fb_top, 9, 15, c);  CHECK(IS(c, 0, 0, 0));
  pixel(fb_top, 30, 15, c); CHECK(IS(c, 0, 0, 0));
  pixel(fb_top, 100, 50, c); CHECK(IS(c, 255, 0, 0));
  pixel(fb_top, 111, 50, c); CHECK(IS(c, 0, 255, 0));
  pixel(fb_top, 100, 59, c); CHECK(IS(c, 0, 0, 255));
  pixel(fb_top, 111, 59, c); CHECK(IS(c, 255, 255, 255));
  pixel(fb_top, 112, 50, c); CHECK(IS(c, 0, 0, 0)); /* the padding is not drawn */
  pixel(fb_top, 100, 60, c); CHECK(IS(c, 0, 0, 0));

  /* Batching: the same texture over and over is one draw; 5000 quads are
   * two (4096 a batch); alternating textures are a draw each. */
  CHECK(g2d_begin(SCREEN_TOP));
  for (int i = 0; i < 5000; i++)
    g2d_rect((float)(i % 390), (float)(i / 390 % 230), 4, 4, 0x808080u, 255);
  CHECK(g2d_end());
  g2d_stats(&q, &b);
  CHECK(q == 5000 && b == 2);
  CHECK(g2d_begin(SCREEN_TOP));
  for (int i = 0; i < 6; i++) {
    g2d_rect(i * 20.0f, 0, 10, 10, 0x808080u, 255);
    g2d_image(img, i * 20.0f, 20);
  }
  CHECK(g2d_end());
  g2d_stats(&q, &b);
  CHECK(q == 12 && b == 12);

  /* Layers: higher on top whatever the order; equal layers in order. */
  CHECK(g2d_begin(SCREEN_TOP));
  g2d_layer(1);
  g2d_rect(50, 50, 40, 40, 0xFF0000u, 255);
  g2d_layer(0);
  g2d_rect(60, 60, 40, 40, 0x0000FFu, 255);
  g2d_rect(70, 70, 40, 40, 0x00FF00u, 255);
  CHECK(g2d_end());
  pixel(fb_top, 75, 75, c); CHECK(IS(c, 255, 0, 0));   /* red over both */
  pixel(fb_top, 95, 95, c); CHECK(IS(c, 0, 255, 0));   /* green over blue */
  pixel(fb_top, 65, 95, c); CHECK(IS(c, 0, 0, 255));

  /* A sprite turned a quarter clockwise about its centre: its red top left
   * goes to the top right; flipped across, the red is top right too. */
  {
    G2dSprite sp = g2d_sprite(img);
    sp.x = 200; sp.y = 120;
    sp.origin_x = 6; sp.origin_y = 5;
    sp.scale_x = sp.scale_y = 4;
    sp.angle = G3D_PI / 2;
    CHECK(g2d_begin(SCREEN_TOP));
    g2d_draw(&sp);
    sp.angle = 0; sp.flip = G2D_FLIP_X; sp.x = 300;
    g2d_draw(&sp);
    CHECK(g2d_end());
    save_fb("2d_sprite.bmp", fb_top);
    /* Turned: 40 wide, 48 high about (200, 120); top right quarter red. */
    pixel(fb_top, 200 + 15, 120 - 18, c); CHECK(IS(c, 255, 0, 0));
    pixel(fb_top, 200 - 15, 120 - 18, c); CHECK(IS(c, 0, 0, 255));
    pixel(fb_top, 200 + 15, 120 + 18, c); CHECK(IS(c, 0, 255, 0));
    /* Flipped: 48 x 40 about (300, 120). */
    pixel(fb_top, 300 + 18, 120 - 15, c); CHECK(IS(c, 255, 0, 0));
    pixel(fb_top, 300 - 18, 120 - 15, c); CHECK(IS(c, 0, 255, 0));
  }

  /* Tint and alpha over black; added light. */
  {
    G2dSprite sp = g2d_sprite(img);
    sp.x = 20; sp.y = 150; sp.scale_x = sp.scale_y = 4;
    sp.color = 0x00FFFFu; sp.alpha = 128;
    CHECK(g2d_begin(SCREEN_TOP));
    g2d_draw(&sp);                                   /* white corner: cyan, half */
    g2d_blend(G3D_ADD);
    g2d_rect(200, 150, 30, 30, 0x006400u, 255);
    g2d_rect(215, 150, 30, 30, 0x006400u, 255);
    CHECK(g2d_end());
    pixel(fb_top, 20 + 40, 150 + 30, c);
    CHECK(NEAR(c[0], 0, 3) && NEAR(c[1], 128, 3) && NEAR(c[2], 128, 3));
    pixel(fb_top, 205, 160, c); CHECK(IS(c, 0, 100, 0));
    pixel(fb_top, 220, 160, c); CHECK(IS(c, 0, 200, 0));
  }

  /* A gradient and a line. */
  CHECK(g2d_begin(SCREEN_TOP));
  g2d_rect_gradient(0, 0, 400, 240, 0xFF0000u, 0x0000FFu, 255);
  g2d_line(10, 200, 390, 200, 4, 0x00FF00u, 255);
  CHECK(g2d_end());
  pixel(fb_top, 50, 0, c); CHECK(c[0] > 250 && c[2] < 5);
  pixel(fb_top, 50, 239, c); CHECK(c[2] > 250 && c[0] < 5);
  pixel(fb_top, 200, 200, c); CHECK(IS(c, 0, 255, 0));

  /* The camera: world (100, 0) at the screen's top left, twice the size. */
  {
    G2dCamera cam2 = {100, 0, 0, 0, 2, 0};
    CHECK(g2d_begin(SCREEN_TOP));
    g2d_camera(&cam2);
    g2d_rect(110, 10, 5, 5, 0xFFFF00u, 255);
    g2d_to_screen(110, 10, &x, &y);
    CHECK(NEAR(x, 20, 1e-3f) && NEAR(y, 20, 1e-3f));
    g2d_to_world(20, 20, &x, &y);
    CHECK(NEAR(x, 110, 1e-3f) && NEAR(y, 10, 1e-3f));
    g2d_camera(NULL);
    g2d_rect(390, 230, 5, 5, 0x00FFFFu, 255);       /* the HUD, past the camera */
    CHECK(g2d_end());
    pixel(fb_top, 21, 21, c); CHECK(IS(c, 255, 255, 0));
    pixel(fb_top, 29, 29, c); CHECK(IS(c, 255, 255, 0));
    pixel(fb_top, 31, 31, c); CHECK(IS(c, 0, 0, 0));
    pixel(fb_top, 392, 232, c); CHECK(IS(c, 0, 255, 255));
    /* Turned a quarter: to_world undoes to_screen. */
    cam2.angle = G3D_PI / 2; cam2.screen_x = 200; cam2.screen_y = 120;
    CHECK(g2d_begin(SCREEN_TOP));
    g2d_camera(&cam2);
    g2d_to_screen(130, 40, &x, &y);
    g2d_to_world(x, y, &x, &y);
    CHECK(NEAR(x, 130, 1e-3f) && NEAR(y, 40, 1e-3f));
    g2d_to_screen(110, 0, &x, &y);                /* +x turns to +y: down */
    CHECK(NEAR(x, 200, 1e-3f) && NEAR(y, 140, 1e-3f));
    CHECK(g2d_end());
  }

  /* Sheets, animations, tilemaps. */
  {
    GfxImage im = {32, 16, malloc(32 * 16 * 4)};
    G2dSheet sh;
    G2dTilemap *map;
    G2dCamera cam2 = {37, 21, 0, 0, 1, 0};
    G2dAnim a = {2, 3, 10, true}, once = {0, 4, 4, false};
    for (int yy = 0; yy < 16; yy++)
      for (int xx = 0; xx < 32; xx++)
        im.pixels[yy * 32 + xx] = xx < 16 ? (xx < 8 ? 0xFFFF0000u : 0xFFFF8000u) : 0xFF0000FFu;
    t = g2d_texture_from_image(&im);
    free(im.pixels);
    sh = g2d_sheet(t, 16, 16);
    CHECK(sh.columns == 2 && sh.count == 2);
    CHECK(g2d_sheet_frame(&sh, 1).x == 16 && g2d_sheet_frame(&sh, 3).x == 16);
    CHECK(g2d_anim_frame(&a, 0) == 2 && g2d_anim_frame(&a, 0.15f) == 3 &&
          g2d_anim_frame(&a, 0.35f) == 2);
    CHECK(g2d_anim_frame(&once, 10) == 3 && g2d_anim_done(&once, 1.0f) &&
          !g2d_anim_done(&once, 0.9f));
    map = g2d_tilemap_new(&sh, 100, 100);
    CHECK(map != NULL);
    for (int ty = 0; ty < 100; ty++)
      for (int tx = 0; tx < 100; tx++)
        g2d_tilemap_set(map, tx, ty, ((tx + ty) & 1) + 1);
    g2d_tilemap_set(map, 4, 2, 1 | G2D_TILE_FLIP_X);
    g2d_tilemap_set(map, 5, 2, 0);
    CHECK(g2d_tilemap_get(map, 0, 0) == 1 && g2d_tilemap_get(map, -1, 0) == 0);
    CHECK(g2d_begin(SCREEN_TOP));
    g2d_camera(&cam2);                     /* world (37, 21) at the top left */
    g2d_tilemap_draw(map, 0, 0);
    CHECK(g2d_end());
    g2d_stats(&q, &b);
    printf("tilemap: %d tiles drawn of 10000, %d draw\n", q, b);
    CHECK(q > 300 && q <= 26 * 17 && b == 1);
    save_fb("2d_tilemap.bmp", fb_top);
    /* Tile (4, 2) is world 64..80 x 32..48, the screen's 27..43 x 11..27:
     * flipped, so orange (the frame's right half) on its left. */
    pixel(fb_top, 30, 15, c); CHECK(IS(c, 255, 128, 0));
    pixel(fb_top, 39, 15, c); CHECK(IS(c, 255, 0, 0));
    pixel(fb_top, 50, 15, c); CHECK(IS(c, 0, 0, 0));      /* (5, 2): none */
    pixel(fb_top, 65, 5, c); CHECK(IS(c, 0, 0, 255));     /* (6, 1): blue */
    pixel(fb_top, 20, 5, c); CHECK(IS(c, 255, 128, 0));   /* (3, 1): unflipped, orange right */
    g2d_tilemap_free(map);
    g3d_texture_free(t);
  }

  /* Text: FONT_MONO magnified, and a Figtree-style atlas font. */
  CHECK(g2d_begin(SCREEN_TOP));
  x = g2d_text(FONT_MONO, 10, 10, 3, 0xFFFFFFu, 255, "AB\nA");
  CHECK(NEAR(x, 48, 1e-3f));
  x = g2d_print(FONT_REGULAR, 100, 100, 0xFFFF00u, "I L");
  CHECK(NEAR(x, 5 + 3 + 6, 1e-3f));
  CHECK(g2d_end());
  save_fb("2d_text.bmp", fb_top);
  {
    int lit = 0;
    for (int yy = 10; yy < 34; yy++)
      for (int xx = 10; xx < 34; xx++)
        lit += lum(fb_top, xx, yy) > 600;
    CHECK(lit > 40 && lit < 24 * 24);                 /* an A's pixels */
    lit = 0;
    for (int yy = 34; yy < 58; yy++)
      for (int xx = 10; xx < 34; xx++)
        lit += lum(fb_top, xx, yy) > 600;
    CHECK(lit > 40);                                 /* the second line */
  }
  /* "I": two texels from x 101, rows from 101 (baseline 108 minus 7). */
  pixel(fb_top, 101, 101, c); CHECK(IS(c, 255, 255, 0));
  pixel(fb_top, 102, 106, c); CHECK(IS(c, 255, 255, 0));
  pixel(fb_top, 103, 103, c); CHECK(IS(c, 0, 0, 0));
  pixel(fb_top, 101, 107, c); CHECK(IS(c, 0, 0, 0));
  /* "L" after "I " (advances 5 and 3): its foot along row 106. */
  pixel(fb_top, 108, 101, c); CHECK(IS(c, 255, 255, 0));
  pixel(fb_top, 111, 106, c); CHECK(IS(c, 255, 255, 0));
  pixel(fb_top, 111, 104, c); CHECK(IS(c, 0, 0, 0));

  /* The bottom screen: its own 320 x 240, the top left where it should be;
   * the top screen is left alone. */
  memset(fb_bot, 0x11, sizeof(fb_bot));
  g2d_background(0x202040u);
  CHECK(g2d_begin(SCREEN_BOTTOM));
  g2d_image(img, 0, 0);
  g2d_rect(300, 220, 20, 20, 0x00FF00u, 255);
  g2d_rect(318, 0, 10, 10, 0xFFFFFFu, 255);          /* past the right edge */
  CHECK(g2d_end());
  save_bot("2d_bottom.bmp");
  pixel(fb_bot, 0, 0, c); CHECK(IS(c, 255, 0, 0));
  pixel(fb_bot, 11, 0, c); CHECK(IS(c, 0, 255, 0));
  pixel(fb_bot, 0, 9, c); CHECK(IS(c, 0, 0, 255));
  pixel(fb_bot, 319, 239, c); CHECK(IS(c, 0, 255, 0));
  pixel(fb_bot, 319, 5, c); CHECK(IS(c, 255, 255, 255));
  pixel(fb_bot, 160, 120, c); CHECK(IS(c, 0x20, 0x20, 0x40));
  pixel(fb_top, 101, 101, c); CHECK(IS(c, 255, 255, 0)); /* still the text frame */

  /* A target, drawn in 2D, then shown: its top left is the top left. */
  t = g3d_target_new(64, 64);
  CHECK(g2d_begin_target(t));
  g2d_rect(0, 0, 16, 16, 0xFF0000u, 255);
  g2d_image(t, 0, 0);                                 /* itself: refused */
  CHECK(strstr(g3d_error(), "target") != NULL);
  CHECK(g2d_end());
  g2d_background(0x000000u);
  CHECK(g2d_begin(SCREEN_TOP));
  g2d_image(t, 300, 100);
  CHECK(g2d_end());
  pixel(fb_top, 304, 104, c); CHECK(IS(c, 255, 0, 0));
  pixel(fb_top, 304, 150, c); CHECK(IS(c, 0x20, 0x20, 0x40)); /* the target's background */
  pixel(fb_top, 304, 170, c); CHECK(IS(c, 0, 0, 0));

  /* 2D inside a 3D frame: over the 3D, with the frame's pixels. A 2D frame
   * draws no meshes, and each kind of frame ends with its own end. */
  g3d_begin(&cam);
  g3d_draw(floor_m, NULL);
  g2d_rect(0, 200, 400, 40, 0x102030u, 255);
  g2d_print(FONT_MONO, 4, 4, 0xFFFFFFu, "HUD");
  CHECK(!g2d_end());
  CHECK(g3d_end());
  save_fb("2d_hud.bmp", fb_top);
  pixel(fb_top, 200, 220, c); CHECK(IS(c, 0x10, 0x20, 0x30));
  CHECK(g2d_begin(SCREEN_TOP));
  g3d_draw(floor_m, NULL);
  CHECK(strstr(g3d_error(), "2D frame") != NULL);
  CHECK(!g3d_end());
  CHECK(g2d_end());

  g3d_texture_free(t);
  g3d_texture_free(img);

  /* A stretched (3D) texture still draws whole in 2D. */
  img = quads_image(12, 10, false);
  CHECK(!img->padded && img->w == 16 && img->h == 16);
  CHECK(g2d_begin(SCREEN_TOP));
  g2d_image(img, 100, 50);
  CHECK(g2d_end());
  pixel(fb_top, 101, 51, c); CHECK(IS(c, 255, 0, 0));
  pixel(fb_top, 110, 58, c); CHECK(IS(c, 255, 255, 255));
  pixel(fb_top, 112, 50, c); CHECK(IS(c, 0, 0, 0));
  g3d_texture_free(img);
}

/* run.py passes the output folder; the models are in it. */
/* g3dconv.py --2d against g2d_texture_from_image() of the same pixels: the
   same texture, byte for byte, and the same settings. */
static void test_g3t_2d(void) {
  char path[400];
  size_t n = 0;
  u32 *raw;
  G3dTexture *a, *b;
  GfxImage img;
  u32 bytes = 0;
  snprintf(path, sizeof(path), "%s/sheet2d.argb", out_dir);
  raw = fs_read_file(path, &n);
  CHECK(raw && n >= 8);
  if (!raw)
    return;
  img.w = (int)raw[0];
  img.h = (int)raw[1];
  img.pixels = raw + 2;
  a = g2d_texture_from_image(&img);
  snprintf(path, sizeof(path), "%s/sheet2d.g3t", out_dir);
  b = g2d_texture_load(path);
  printf("--2d .g3t: %s, %s\n", a ? "built" : g3d_error(), b ? "loaded" : g3d_error());
  CHECK(a && b);
  if (a && b) {
    for (u32 w = a->w, h = a->h, l = 0; l <= a->levels; l++, w >>= 1, h >>= 1)
      bytes += w * h * 4u;
    printf("  %ux%u (%ux%u), %u mipmaps, padded %d/%d, smooth %d/%d\n", b->w, b->h, b->img_w,
           b->img_h, b->levels, a->padded, b->padded, a->smooth, b->smooth);
    CHECK(a->w == 32 && a->h == 16 && b->w == a->w && b->h == a->h && b->img_w == 20 &&
          b->img_h == 12 && b->levels == a->levels && b->padded && !b->smooth &&
          b->wrap_s == G3D_WRAP_CLAMP && b->wrap_t == G3D_WRAP_CLAMP &&
          b->translucent == a->translucent && a->translucent);
    CHECK(b->levels == a->levels && !memcmp(a->data, b->data, bytes));
  }
  g3d_texture_free(a);
  g3d_texture_free(b);
  free(raw);
}

int main(int argc, char **argv) {
  char p1[400], p2[400];
  static const char *const names[] = {"test_room", "player", "anim_test"};
  if (argc > 1)
    snprintf(out_dir, sizeof(out_dir), "%s", argv[1]);
  g_fb_top = (volatile uint8_t *)(uintptr_t)0x23E80000u;

  CHECK(g3d_init());
  g3d_background(0x284A6Eu, 0x0C0E1Au);
  {
    Mat4 m = mat4_transform(vec3(1, 2, 3), vec3(0.3f, 1.1f, -0.4f), vec3(2, 0.5f, 1.5f));
    Mat4 i = mat4_mul(m, mat4_inverse(m));
    float err = 0;
    Vec3 p, q;
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) err += fabsf(i.m[r][c] - (r == c));
    CHECK(err < 1e-4f);
    p = mat4_apply(mat4_rotate_y(G3D_PI / 2), vec3(1, 0, 0));
    CHECK(fabsf(p.x) < 1e-5f && fabsf(p.z + 1) < 1e-5f);
    q = mat4_apply(mat4_rotate(vec3(0, 2, 0), G3D_PI / 2), vec3(1, 0, 0));
    CHECK(fabsf(q.x - p.x) < 1e-5f && fabsf(q.z - p.z) < 1e-5f);
  }

  test_scene();
  test_orientation();
  test_lighting();
  test_culling();
  test_target();
  test_2d();
  test_g3t_2d();
  snprintf(p1, sizeof(p1), "%s/anim_test.glb", out_dir);
  test_animation(p1, "anim_glb.bmp");
  snprintf(p1, sizeof(p1), "%s/anim_test.g3d", out_dir);
  test_animation(p1, "anim_g3d.bmp");
  test_collision();
  for (int k = 0; k < 3; k++) {
    char bmp[64];
    snprintf(p1, sizeof(p1), "%s/%s.glb", out_dir, names[k]);
    snprintf(p2, sizeof(p2), "%s/%s.g3d", out_dir, names[k]);
    snprintf(bmp, sizeof(bmp), "model_%s.bmp", names[k]);
    compare(p1, p2, bmp);
  }

  g3d_mesh_free(floor_m); g3d_mesh_free(cube); g3d_mesh_free(ball); g3d_mesh_free(glass);
  g3d_texture_free(tiles); g3d_texture_free(crate); g3d_texture_free(spark);
  printf("%d lists run, %d triangles; %s\n", pica_lists, pica_tris, fails ? "FAILED" : "all checks passed");
  return fails != 0;
}
