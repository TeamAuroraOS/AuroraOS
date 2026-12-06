// Scene 3D: the SDK's 3D, drawn by the GPU on the top screen.
//
// A textured cube spins over a tiled floor beside a sphere and a see-through
// glass block, with a glowing sprite overhead, lit by the GPU from a light
// that circles the scene. Labels drawn in 2D follow the objects
// (g3d_project), a map in the corner is the scene drawn from above into a
// texture (g3d_target_new), and the 3D slider gives stereoscopic 3D. The
// bottom screen shows the frame rate and what the GPU drew.
//
// Optional file in the app's data folder (SD:/Aurora/Apps/C/scene3d/):
//   model.g3d or model.glb   a glTF model (from Blender, say), or one made
//                            from it by sdk/g3dconv.py; its first clip plays
//
// Circle Pad (or the New 3DS's C-stick): turn the camera
// L / R (or ZL / ZR): closer / farther   A: pause the spin
// Y: stop or start the light   X: light test   START: quit
//
// The light test shows which part of the GPU lighting works: a red light
// with no ambient (each object red on the side towards the light, black on
// the other), a blue ambient with no light (everything evenly blue), then
// the steps of the lighting as colours (g3d_debug_view()).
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

#define LIGHT_TESTS 7
static const char *const light_tests[LIGHT_TESTS][2] = {
    {"normal", ""},
    {"1 red light, no ambient", "red towards the light, black away"},
    {"2 blue ambient, no light", "everything evenly blue"},
    {"3 normals as given", "smooth colours; floor green"},
    {"4 normals turned", "as 3; the cube's colours turn"},
    {"5 normals unit length", "as 4, a little brighter"},
    {"6 light strength", "white towards light, black away"}};

static void draw_bottom(const G3dModel *model, bool paused, int test) {
  int draws, tris, us;
  const Screen B = SCREEN_BOTTOM;
  g3d_stats(&draws, &tris, &us);
  gfx_gradient(B, 0, 0, 320, 240, RGB(30, 34, 46), RGB(14, 15, 20));
  gfx_print(B, 12, 10, FONT_TITLE, COLOR_WHITE, "Scene 3D");
  gfx_print(B, 200, 16, FONT_REGULAR, COLOR_AURORA, "%d fps", app_fps());
  gfx_print(B, 12, 52, FONT_SMALL, COLOR_GRAY,
            "%d draws (%d out of view), %d triangles", draws, g3d_culled(),
            tris);
  gfx_print(B, 12, 70, FONT_SMALL, COLOR_GRAY, "GPU %d.%d ms; 3D: %s",
            us / 1000, us / 100 % 10,
            g3d_stereo_on() ? "on (both eyes)" : "off - raise the 3D slider");
  if (model)
    gfx_print(B, 12, 88, FONT_SMALL, COLOR_GRAY,
              "Model: %d parts, %d triangles, %d clips",
              g3d_model_mesh_count(model), g3d_model_triangles(model),
              g3d_model_clip_count(model));
  else
    gfx_print(B, 12, 88, FONT_SMALL, COLOR_GRAY,
              "Put a model.g3d or model.glb in this app's data folder");
  gfx_print(B, 12, 106, FONT_SMALL, test ? COLOR_AURORA : COLOR_GRAY,
            "Light test (X): %s", light_tests[test][0]);
  if (test)
    gfx_print(B, 12, 124, FONT_SMALL, COLOR_AURORA, "Expected: %s",
              light_tests[test][1]);
  gfx_print(B, 12, 152, FONT_SMALL, COLOR_WHITE, "%s: camera",
            hid_cstick_present() ? "Circle Pad or C-stick" : "Circle Pad");
  gfx_print(B, 12, 170, FONT_SMALL, COLOR_WHITE, "L / R: closer / farther");
  gfx_print(B, 12, 188, FONT_SMALL, COLOR_WHITE,
            "A: %s the spin    Y: stop or start the light",
            paused ? "start" : "pause");
  gfx_print(B, 12, 214, FONT_SMALL, COLOR_GRAY,
            "START or HOME: back to the Home Menu");
}

typedef struct {
  G3dMesh *floor, *cube, *ball, *glass;
  G3dModel *model;
  G3dAnimator *anim;
  Vec3 lo, hi;
} Scene;

/* Everything but the 2D: drawn twice a frame, into the map and on the
 * screen. */
static void draw_scene(const Scene *sc, float spin, float t) {
  Mat4 m;
  g3d_draw(sc->floor, NULL);
  m = mat4_mul(mat4_translate(-1.4f, 0.9f + 0.15f * sinf(t * 2.0f), 0.0f),
               mat4_mul(mat4_rotate_y(spin), mat4_rotate_x(spin * 0.5f)));
  g3d_draw(sc->cube, &m);
  m = mat4_translate(1.4f, 0.6f, 0.4f);
  g3d_draw(sc->ball, &m);
  if (sc->model) {
    /* Scaled to about 1.5 units tall, standing on the floor behind. */
    float h = sc->hi.y - sc->lo.y, s = h > 0.0f ? 1.5f / h : 1.0f;
    m = mat4_mul(mat4_translate(0.0f, -sc->lo.y * s, -2.2f),
                 mat4_mul(mat4_rotate_y(spin * 0.5f), mat4_scale(s, s, s)));
    if (sc->anim)
      g3d_draw_animator(sc->anim, &m);
    else
      g3d_draw_model(sc->model, &m);
  }
  m = mat4_transform(vec3(0.2f, 0.8f, 1.6f), vec3(0.0f, spin * 0.3f, 0.0f),
                     vec3(1.0f, 1.0f, 1.0f));
  g3d_draw(sc->glass, &m); /* see-through: drawn after the solid meshes */
}

int main(void) {
  char path[300];
  G3dTexture *tiles, *crate, *spark, *map;
  Scene sc = {0};
  float yaw = 0.6f, pitch = 0.35f, dist = 6.0f, spin = 0.0f, t = 0.0f;
  float sun = 0.8f;
  bool paused = false, sun_moves = true;
  int frame = 0, test = 0;

  if (!g3d_init())
    fail("No 3D here");
  hid_cstick_present(); /* read the New 3DS's C-stick and ZL / ZR too */

  g3d_background(RGB(40, 60, 110), RGB(12, 14, 26));

  tiles = checker(64, 4, RGB(110, 116, 140), RGB(80, 86, 106),
                  RGB(140, 146, 170));
  crate = checker(128, 2, RGB(230, 160, 70), RGB(200, 120, 50), RGB(90, 50, 20));
  spark = glow();
  map = g3d_target_new(128, 128);
  sc.floor = g3d_mesh_plane(12.0f, 12.0f, COLOR_WHITE, 6.0f);
  sc.cube = g3d_mesh_cube(1.2f, COLOR_WHITE);
  sc.ball = g3d_mesh_sphere(0.6f, 32, RGB(100, 200, 255));
  sc.glass = g3d_mesh_box(0.9f, 1.6f, 0.9f, RGB(120, 255, 200));
  if (!tiles || !crate || !spark || !map || !sc.floor || !sc.cube ||
      !sc.ball || !sc.glass)
    fail("Could not make the scene");
  g3d_mesh_texture(sc.floor, tiles);
  g3d_mesh_texture(sc.cube, crate);
  g3d_mesh_blend(sc.glass, G3D_ALPHA);
  g3d_mesh_alpha(sc.glass, 110);

  snprintf(path, sizeof(path), "%s/model.g3d", app_dir());
  if (!fs_exists(path))
    snprintf(path, sizeof(path), "%s/model.glb", app_dir());
  if (fs_exists(path)) {
    sc.model = g3d_model_load(path);
    if (!sc.model)
      fail("The model could not be loaded");
    g3d_model_bounds(sc.model, &sc.lo, &sc.hi);
    if (g3d_model_clip_count(sc.model) > 0 &&
        (sc.anim = g3d_animator_new(sc.model)) != NULL)
      g3d_animator_play(sc.anim, 0, true, 0.0f);
  }

  while (app_loop()) {
    uint32_t down = hid_keys_down(), held = hid_keys_held();
    float dt = app_delta(); /* seconds since the last frame */
    int cx, cy, sx, sy;
    G3dCamera cam = {0}, top = {0};

    if (down & KEY_START)
      break;
    if (down & KEY_A)
      paused = !paused;
    if (down & KEY_Y)
      sun_moves = !sun_moves;
    if (down & KEY_X)
      test = (test + 1) % LIGHT_TESTS, frame = 0; /* bottom screen now */
    g3d_debug_view(test >= 3 ? test - 2 : 0);
    hid_cpad(&cx, &cy);
    hid_cstick(&sx, &sy);
    if (sx || sy)
      cx = sx, cy = sy;
    yaw += (float)cx / 127.0f * 1.6f * dt;
    pitch += (float)cy / 127.0f * 1.2f * dt;
    pitch = pitch < 0.05f ? 0.05f : pitch > 1.3f ? 1.3f : pitch;
    if (held & (KEY_L | KEY_ZL))
      dist = dist > 2.5f ? dist - 3.6f * dt : dist;
    if (held & (KEY_R | KEY_ZR))
      dist = dist < 14.0f ? dist + 3.6f * dt : dist;
    if (!paused)
      spin += 1.2f * dt;
    t += dt;
    /* The light goes round the scene; the GPU lights every mesh with
     * normals each frame. */
    if (sun_moves)
      sun += 0.5f * dt;
    /* Low over the scene, so each object has a clear dark side. */
    g3d_light(vec3(cosf(sun), 0.35f, sinf(sun)), 0.15f);
    /* After g3d_light(), which sets white light and a grey ambient. */
    if (test == 1)
      g3d_light_color(RGB(255, 0, 0), RGB(0, 0, 0));
    else if (test == 2)
      g3d_light_color(RGB(0, 0, 0), RGB(0, 0, 255));
    else
      g3d_light_color(RGB(255, 240, 220), RGB(40, 46, 70));
    if (sc.anim)
      g3d_animator_update(sc.anim, dt);

    /* The map: the scene from straight above, into a texture. */
    top.position = vec3(0.0f, 12.0f, 0.01f);
    top.target = vec3(0.0f, 0.0f, 0.0f);
    top.fov = 50.0f;
    g3d_begin_target(map, &top);
    draw_scene(&sc, spin, t);
    g3d_end();

    cam.target = vec3(0.0f, 0.6f, 0.0f);
    cam.position = vec3(sinf(yaw) * cosf(pitch) * dist,
                        0.6f + sinf(pitch) * dist, cosf(yaw) * cosf(pitch) * dist);
    cam.fov = 55.0f;

    g3d_begin(&cam);
    draw_scene(&sc, spin, t);
    {
      /* A glow that bobs over the cube: a sprite in screen pixels. */
      float gx, gy, size = 56.0f + 8.0f * sinf(t * 5.0f);
      if (g3d_project(vec3(-1.4f, 2.1f + 0.15f * sinf(t * 2.0f), 0.0f), &gx, &gy))
        g3d_sprite_part(spark, 0, 0, 64, 64, gx - size / 2, gy - size / 2,
                        size, size, 220);
    }
    g3d_sprite_part(map, 0, 0, 128, 128, 400 - 92, 6, 86, 86, 230);
    if (!g3d_end()) {
      gfx_clear(SCREEN_TOP, RGB(40, 16, 20));
      gfx_print(SCREEN_TOP, 12, 12, FONT_REGULAR, COLOR_WHITE,
                "The GPU did not draw the frame:\n%s", g3d_error());
    } else {
      label(vec3(1.4f, 1.45f, 0.4f), "Sphere");
      label(vec3(0.2f, 1.9f, 1.6f), "Glass");
    }

    if (frame++ % 15 == 0) /* the bottom screen four times a second */
      draw_bottom(sc.model, paused, test);
  }

  g3d_animator_free(sc.anim);
  g3d_model_free(sc.model);
  g3d_mesh_free(sc.floor);
  g3d_mesh_free(sc.cube);
  g3d_mesh_free(sc.ball);
  g3d_mesh_free(sc.glass);
  g3d_texture_free(tiles);
  g3d_texture_free(crate);
  g3d_texture_free(spark);
  g3d_texture_free(map);
  return 0;
}
