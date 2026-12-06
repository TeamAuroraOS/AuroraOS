// Scene 3D: the SDK's 3D, drawn by the GPU on the top screen.
//
// A textured cube spins over a tiled floor beside a sphere and a see-through
// glass block, with a glowing sprite overhead. Labels drawn in 2D follow the
// objects (g3d_project), and the 3D slider gives stereoscopic 3D. The bottom
// screen shows the frame rate and what the GPU drew.
//
// Optional file in the app's data folder (SD:/Aurora/Apps/C/scene3d/):
//   model.glb   a glTF model (from Blender, say) shown on the right
//
// Circle Pad: turn the camera   L / R: closer / farther   A: pause the spin
// Y: switch the light   START: quit
#include <aurora_app.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* A texture drawn by the app itself: two colours in squares, with a border. */
static G3dTexture *checker(int size, int squares, uint32_t a, uint32_t b,
                           uint32_t border) {
  GfxImage *img = gfx_image_new(size, size);
  G3dTexture *t;
  if (!img)
    return NULL;
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++) {
      int cell = size / squares;
      bool edge = x < 2 || y < 2 || x >= size - 2 || y >= size - 2;
      uint32_t c = edge ? border : ((x / cell + y / cell) & 1) ? a : b;
      img->pixels[y * size + x] = 0xFF000000u | c;
    }
  t = g3d_texture_from_image(img);
  gfx_image_free(img);
  return t;
}

/* A soft round glow: white, fading out from the middle. */
static G3dTexture *glow(void) {
  GfxImage *img = gfx_image_new(64, 64);
  G3dTexture *t;
  if (!img)
    return NULL;
  for (int y = 0; y < 64; y++)
    for (int x = 0; x < 64; x++) {
      float dx = (x - 31.5f) / 32.0f, dy = (y - 31.5f) / 32.0f;
      float a = 1.0f - sqrtf(dx * dx + dy * dy);
      int ai = a <= 0.0f ? 0 : (int)(a * a * 255.0f);
      img->pixels[y * 64 + x] = ((uint32_t)ai << 24) | 0xFFF0B0u;
    }
  t = g3d_texture_from_image(img);
  gfx_image_free(img);
  return t;
}

static void fail(const char *what) {
  gfx_clear(SCREEN_TOP, RGB(40, 16, 20));
  gfx_print(SCREEN_TOP, 12, 12, FONT_TITLE, COLOR_WHITE, "Scene 3D");
  gfx_print(SCREEN_TOP, 12, 48, FONT_REGULAR, COLOR_WHITE, "%s:\n%s", what,
            g3d_error());
  gfx_print(SCREEN_TOP, 12, 210, FONT_SMALL, COLOR_GRAY,
            "START or HOME: back to the Home Menu");
  hid_wait(KEY_START);
  exit(0);
}

/* A label over a point of the world, in both eyes when the 3D is on. */
static void label(Vec3 at, const char *text) {
  float x, y;
  if (!g3d_project(at, &x, &y))
    return;
  for (int e = 0; e < g3d_eye_count(); e++) {
    int w = gfx_text_width(FONT_SMALL, text);
    g3d_select_eye(e);
    gfx_round_rect(SCREEN_TOP, (int)x - w / 2 - 4, (int)y - 9, w + 8, 18, 6,
                   RGB(20, 24, 36));
    gfx_print(SCREEN_TOP, (int)x - w / 2, (int)y - 7, FONT_SMALL,
              COLOR_AURORA, "%s", text);
  }
  g3d_select_eye(0);
}

static void draw_bottom(const G3dModel *model, bool paused) {
  int draws, tris, us;
  const Screen B = SCREEN_BOTTOM;
  g3d_stats(&draws, &tris, &us);
  gfx_gradient(B, 0, 0, 320, 240, RGB(30, 34, 46), RGB(14, 15, 20));
  gfx_print(B, 12, 10, FONT_TITLE, COLOR_WHITE, "Scene 3D");
  gfx_print(B, 200, 16, FONT_REGULAR, COLOR_AURORA, "%d fps", app_fps());
  gfx_print(B, 12, 52, FONT_SMALL, COLOR_GRAY,
            "%d draws, %d triangles, GPU %d.%d ms", draws, tris, us / 1000,
            us / 100 % 10);
  gfx_print(B, 12, 70, FONT_SMALL, COLOR_GRAY, "3D: %s",
            g3d_stereo_on() ? "on (both eyes)" : "off - raise the 3D slider");
  if (model)
    gfx_print(B, 12, 88, FONT_SMALL, COLOR_GRAY, "model.glb: %d parts, %d triangles",
              g3d_model_mesh_count(model), g3d_model_triangles(model));
  else
    gfx_print(B, 12, 88, FONT_SMALL, COLOR_GRAY,
              "Put a model.glb in this app's data folder to see it here");
  gfx_print(B, 12, 170, FONT_SMALL, COLOR_WHITE,
            "Circle Pad: camera    L / R: closer / farther");
  gfx_print(B, 12, 188, FONT_SMALL, COLOR_WHITE, "A: %s the spin    Y: move the light",
            paused ? "start" : "pause");
  gfx_print(B, 12, 214, FONT_SMALL, COLOR_GRAY, "START or HOME: back to the Home Menu");
}

int main(void) {
  char path[300];
  G3dTexture *tiles, *crate, *spark;
  G3dMesh *floor, *cube, *ball, *glass;
  G3dModel *model = NULL;
  Vec3 model_lo, model_hi;
  float yaw = 0.6f, pitch = 0.35f, dist = 6.0f, spin = 0.0f, t = 0.0f;
  bool paused = false, warm = false;
  int frame = 0;

  if (!g3d_init())
    fail("No 3D here");

  /* The light is baked into meshes as they are made: set it first. */
  g3d_light(vec3(0.5f, 0.8f, 0.4f), 0.35f);
  g3d_background(RGB(40, 60, 110), RGB(12, 14, 26));

  tiles = checker(64, 4, RGB(70, 76, 96), RGB(52, 56, 72), RGB(90, 96, 120));
  crate = checker(128, 2, RGB(230, 160, 70), RGB(200, 120, 50), RGB(90, 50, 20));
  spark = glow();
  floor = g3d_mesh_plane(12.0f, 12.0f, COLOR_WHITE, 6.0f);
  cube = g3d_mesh_cube(1.2f, COLOR_WHITE);
  ball = g3d_mesh_sphere(0.6f, 32, RGB(100, 200, 255));
  glass = g3d_mesh_box(0.9f, 1.6f, 0.9f, RGB(120, 255, 200));
  if (!tiles || !crate || !spark || !floor || !cube || !ball || !glass)
    fail("Could not make the scene");
  g3d_mesh_texture(floor, tiles);
  g3d_mesh_texture(cube, crate);
  g3d_mesh_blend(glass, G3D_ALPHA);
  g3d_mesh_alpha(glass, 110);

  snprintf(path, sizeof(path), "%s/model.glb", app_dir());
  if (fs_exists(path)) {
    model = g3d_model_load(path);
    if (!model)
      fail("model.glb could not be loaded");
    g3d_model_bounds(model, &model_lo, &model_hi);
  }

  while (app_loop()) {
    uint32_t down = hid_keys_down(), held = hid_keys_held();
    int cx, cy;
    G3dCamera cam = {0};
    Mat4 m;

    if (down & KEY_START)
      break;
    if (down & KEY_A)
      paused = !paused;
    if (down & KEY_Y) {
      /* Only meshes made from now on see the new light. */
      warm = !warm;
      g3d_light(warm ? vec3(-0.7f, 0.6f, 0.3f) : vec3(0.5f, 0.8f, 0.4f), 0.35f);
      g3d_mesh_free(ball);
      ball = g3d_mesh_sphere(0.6f, 32, warm ? RGB(255, 170, 90) : RGB(100, 200, 255));
    }
    hid_cpad(&cx, &cy);
    yaw += (float)cx * 0.0004f;
    pitch += (float)cy * 0.0003f;
    pitch = pitch < 0.05f ? 0.05f : pitch > 1.3f ? 1.3f : pitch;
    if (held & KEY_L)
      dist = dist > 2.5f ? dist - 0.06f : dist;
    if (held & KEY_R)
      dist = dist < 14.0f ? dist + 0.06f : dist;
    if (!paused)
      spin += 0.02f;
    t += 1.0f / 60.0f;

    cam.target = vec3(0.0f, 0.6f, 0.0f);
    cam.position = vec3(sinf(yaw) * cosf(pitch) * dist, 0.6f + sinf(pitch) * dist,
                        cosf(yaw) * cosf(pitch) * dist);
    cam.fov = 55.0f;

    g3d_begin(&cam);
    g3d_draw(floor, NULL);
    m = mat4_mul(mat4_translate(-1.4f, 0.9f + 0.15f * sinf(t * 2.0f), 0.0f),
                 mat4_mul(mat4_rotate_y(spin), mat4_rotate_x(spin * 0.5f)));
    g3d_draw(cube, &m);
    m = mat4_translate(1.4f, 0.6f, 0.4f);
    g3d_draw(ball, &m);
    if (model) {
      /* Scaled to about 1.5 units tall, standing on the floor behind. */
      float h = model_hi.y - model_lo.y, s = h > 0.0f ? 1.5f / h : 1.0f;
      m = mat4_mul(mat4_translate(0.0f, -model_lo.y * s, -2.2f),
                   mat4_mul(mat4_rotate_y(spin * 0.5f), mat4_scale(s, s, s)));
      g3d_draw_model(model, &m);
    }
    m = mat4_transform(vec3(0.2f, 0.8f, 1.6f), vec3(0.0f, spin * 0.3f, 0.0f),
                       vec3(1.0f, 1.0f, 1.0f));
    g3d_draw(glass, &m); /* see-through: drawn after the solid meshes */
    {
      /* A glow that bobs over the cube: a sprite in screen pixels. */
      float sx, sy, size = 56.0f + 8.0f * sinf(t * 5.0f);
      if (g3d_project(vec3(-1.4f, 2.1f + 0.15f * sinf(t * 2.0f), 0.0f), &sx, &sy))
        g3d_sprite_part(spark, 0, 0, 64, 64, sx - size / 2, sy - size / 2, size,
                        size, 220);
    }
    if (!g3d_end()) {
      gfx_clear(SCREEN_TOP, RGB(40, 16, 20));
      gfx_print(SCREEN_TOP, 12, 12, FONT_REGULAR, COLOR_WHITE,
                "The GPU did not draw the frame:\n%s", g3d_error());
    } else {
      label(vec3(1.4f, 1.45f, 0.4f), "Sphere");
      label(vec3(0.2f, 1.9f, 1.6f), "Glass");
    }

    if (frame++ % 15 == 0) /* the bottom screen four times a second */
      draw_bottom(model, paused);
  }

  g3d_model_free(model);
  g3d_mesh_free(floor);
  g3d_mesh_free(cube);
  g3d_mesh_free(ball);
  g3d_mesh_free(glass);
  g3d_texture_free(tiles);
  g3d_texture_free(crate);
  g3d_texture_free(spark);
  return 0;
}
