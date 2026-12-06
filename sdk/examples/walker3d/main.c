// Walker 3D: a character walking around a level, with the SDK's collision
// (g3d_world_, g3d_body_move) and animation (g3d_animator_).
//
// The level and the character come from the app's data folder
// (SD:/Aurora/Apps/C/walker3d/) when they are there, as glTF (.glb) or as
// .g3d files made from it by sdk/g3dconv.py:
//   level.g3d or level.glb    the level; an empty named "Spawn" is where
//                             the character starts
//   player.g3d or player.glb  the character, facing +Z, feet at its origin;
//                             clips named like "idle", "walk", "run" and
//                             "jump" play when it does those
// Without them it walks a level of boxes as a box with a head.
//
// Circle Pad: walk (B held: run)   A: jump
// C-stick or D-pad: turn the camera   L: camera behind   START: quit
#include <aurora_app.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define WALK  2.6f   /* units a second */
#define RUN   5.0f
#define JUMP  6.2f
#define CAM_DIST 4.5f

typedef struct {
  G3dModel *level;
  G3dMesh *boxes[16];
  Mat4 box_at[16];
  int nboxes;
  G3dWorld *world;
  Vec3 spawn;
} Level;

typedef struct {
  G3dModel *model;
  G3dAnimator *anim;
  int idle, walk, run, jump;
  float scale, facing;
  G3dMesh *body, *head; /* without a model */
  G3dBody b;
} Player;

static void fail(const char *what) {
  gfx_clear(SCREEN_TOP, RGB(40, 16, 20));
  gfx_print(SCREEN_TOP, 12, 12, FONT_TITLE, COLOR_WHITE, "Walker 3D");
  gfx_print(SCREEN_TOP, 12, 48, FONT_REGULAR, COLOR_WHITE, "%s:\n%s", what,
            g3d_error());
  hid_wait(KEY_START);
  exit(0);
}

/* level.g3d, else level.glb, in the data folder; NULL when neither. */
static G3dModel *load(const char *name) {
  char path[300];
  snprintf(path, sizeof(path), "%s/%s.g3d", app_dir(), name);
  if (!fs_exists(path))
    snprintf(path, sizeof(path), "%s/%s.glb", app_dir(), name);
  if (!fs_exists(path))
    return NULL;
  {
    G3dModel *m = g3d_model_load(path);
    if (!m)
      fail(path);
    return m;
  }
}

/* A box of the built-in level, solid and drawn. */
static void add_box(Level *lv, Vec3 lo, Vec3 hi, uint32_t color) {
  Vec3 size = vec3_sub(hi, lo), mid = vec3_scale(vec3_add(lo, hi), 0.5f);
  G3dMesh *m;
  if (lv->nboxes == 16)
    return;
  m = g3d_mesh_box(size.x, size.y, size.z, color);
  if (!m)
    fail("Could not make the level");
  lv->boxes[lv->nboxes] = m;
  lv->box_at[lv->nboxes++] = mat4_translate(mid.x, mid.y, mid.z);
  g3d_world_add_box(lv->world, lo, hi);
}

static void make_level(Level *lv) {
  lv->world = g3d_world_new();
  if (!lv->world)
    fail("Could not make the level");
  lv->level = load("level");
  if (lv->level) {
    int spawn = g3d_model_node_find(lv->level, "Spawn");
    g3d_world_add_model(lv->world, lv->level, NULL);
    if (spawn >= 0) {
      Mat4 m = g3d_model_node_matrix(lv->level, spawn);
      lv->spawn = vec3(m.m[0][3], m.m[1][3], m.m[2][3]);
    }
    return;
  }
  /* The ground, steps up to a platform, a wall and some pillars. */
  add_box(lv, vec3(-15, -1, -15), vec3(15, 0, 15), RGB(90, 150, 90));
  for (int i = 0; i < 5; i++)
    add_box(lv, vec3(3 + i * 0.8f, 0, -2), vec3(3.8f + i * 0.8f, 0.25f * (i + 1), 2),
            RGB(200, 180, 140));
  add_box(lv, vec3(7, 0, -4), vec3(11, 1.25f, 4), RGB(200, 180, 140));
  add_box(lv, vec3(-8, 0, -6), vec3(-7, 3, 6), RGB(160, 120, 200));
  for (int i = 0; i < 4; i++)
    add_box(lv, vec3(-4 + i * 2.5f, 0, -8), vec3(-3 + i * 2.5f, 2.5f, -7),
            RGB(220, 120, 90));
  lv->spawn = vec3(0, 0, 3);
}

static void make_player(Player *p, Vec3 at) {
  p->model = load("player");
  p->idle = p->walk = p->run = p->jump = -1;
  p->scale = 1.0f;
  if (p->model) {
    Vec3 lo, hi;
    g3d_model_bounds(p->model, &lo, &hi);
    /* Units unknown: a character is about 1.8 tall. */
    if (hi.y - lo.y > 1e-3f && (hi.y - lo.y < 0.5f || hi.y - lo.y > 4.0f))
      p->scale = 1.8f / (hi.y - lo.y);
    p->anim = g3d_animator_new(p->model);
    p->idle = g3d_model_clip_find(p->model, "idle");
    p->walk = g3d_model_clip_find(p->model, "walk");
    p->run = g3d_model_clip_find(p->model, "run");
    p->jump = g3d_model_clip_find(p->model, "jump");
    if (p->run < 0)
      p->run = p->walk;
  } else {
    p->body = g3d_mesh_box(0.5f, 1.2f, 0.35f, RGB(70, 130, 230));
    p->head = g3d_mesh_sphere(0.25f, 16, RGB(250, 210, 170));
    if (!p->body || !p->head)
      fail("Could not make the player");
  }
  p->b.position = at;
  p->b.radius = 0.3f;
  p->b.height = 1.8f;
  p->b.step = 0.3f;
  p->b.on_ground = false;
}

static void draw_player(const Player *p) {
  Mat4 place = mat4_mul(mat4_translate(p->b.position.x, p->b.position.y,
                                       p->b.position.z),
                        mat4_rotate_y(p->facing));
  if (p->model) {
    Mat4 m = mat4_mul(place, mat4_scale(p->scale, p->scale, p->scale));
    if (p->anim)
      g3d_draw_animator(p->anim, &m);
    else
      g3d_draw_model(p->model, &m);
  } else {
    Mat4 m = mat4_mul(place, mat4_translate(0, 0.6f, 0));
    g3d_draw(p->body, &m);
    m = mat4_mul(place, mat4_translate(0, 1.5f, 0));
    g3d_draw(p->head, &m);
  }
}

static float wrap_pi(float a) {
  while (a > G3D_PI)
    a -= 2 * G3D_PI;
  while (a < -G3D_PI)
    a += 2 * G3D_PI;
  return a;
}

int main(void) {
  Level lv = {0};
  Player p = {0};
  float yaw = 0.0f, pitch = 0.35f, cam_dist = CAM_DIST;
  int frame = 0;

  if (!g3d_init())
    fail("No 3D here");
  hid_cstick_present(); /* the New 3DS's C-stick turns the camera */
  g3d_background(RGB(120, 170, 230), RGB(200, 225, 245));
  g3d_light(vec3(0.5f, 1.0f, 0.3f), 0.35f); /* sets white and grey */
  g3d_light_color(RGB(255, 245, 230), RGB(90, 100, 120));
  make_level(&lv);
  make_player(&p, lv.spawn);

  while (app_loop()) {
    uint32_t down = hid_keys_down(), held = hid_keys_held();
    float dt = app_delta();
    int px, py, sx, sy;
    float mx, my, mag, speed;
    Vec3 wish, target;
    G3dCamera cam = {0};
    G3dHit hit;

    if (down & KEY_START)
      break;

    /* The camera: the C-stick or the D-pad turn it; L puts it behind. */
    hid_cstick(&sx, &sy);
    if (held & KEY_LEFT) sx = -127;
    if (held & KEY_RIGHT) sx = 127;
    if (held & KEY_UP) sy = 127;
    if (held & KEY_DOWN) sy = -127;
    yaw -= (float)sx / 127.0f * 2.2f * dt;
    pitch += (float)sy / 127.0f * 1.4f * dt;
    pitch = pitch < -0.1f ? -0.1f : pitch > 1.2f ? 1.2f : pitch;
    if (down & KEY_L)
      yaw = p.facing + G3D_PI;

    /* Walking: up on the Circle Pad is away from the camera. */
    hid_cpad(&px, &py);
    mx = (float)px / 127.0f;
    my = (float)py / 127.0f;
    mag = sqrtf(mx * mx + my * my);
    if (mag > 1.0f)
      mx /= mag, my /= mag, mag = 1.0f;
    speed = (held & KEY_B) ? RUN : WALK;
    wish = vec3((-sinf(yaw) * my + cosf(yaw) * mx) * speed, 0,
                (-cosf(yaw) * my - sinf(yaw) * mx) * speed);
    if (mag > 0.1f) {
      float turn = wrap_pi(atan2f(wish.x, wish.z) - p.facing);
      float max = 10.0f * dt;
      p.facing = wrap_pi(p.facing + (turn > max ? max : turn < -max ? -max : turn));
    }
    if ((down & KEY_A) && p.b.on_ground)
      p.b.velocity.y = JUMP;
    g3d_body_move(&p.b, lv.world, wish, p.b.on_ground ? 12.0f : 3.0f, dt);
    if (p.b.position.y < -20.0f) { /* fell off: back to the start */
      p.b.position = lv.spawn;
      p.b.velocity = vec3(0, 0, 0);
    }

    /* The clip for what the character is doing. */
    if (p.anim) {
      float v = sqrtf(p.b.velocity.x * p.b.velocity.x +
                      p.b.velocity.z * p.b.velocity.z);
      int want = !p.b.on_ground && p.jump >= 0 ? p.jump
                 : v > 3.5f && p.run >= 0      ? p.run
                 : v > 0.3f && p.walk >= 0     ? p.walk
                                               : p.idle;
      g3d_animator_play(p.anim, want, want != p.jump, 0.2f);
      g3d_animator_update(p.anim, dt);
    }

    /* The camera follows; a wall between it and the player pulls it in. */
    target = vec3_add(p.b.position, vec3(0, 1.4f, 0));
    {
      Vec3 back = vec3(sinf(yaw) * cosf(pitch), sinf(pitch), cosf(yaw) * cosf(pitch));
      Vec3 want = vec3_add(target, vec3_scale(back, CAM_DIST + 0.3f));
      float allowed = CAM_DIST;
      if (g3d_world_ray(lv.world, target, want, &hit))
        allowed = hit.t * (CAM_DIST + 0.3f) - 0.3f;
      if (allowed < 0.4f)
        allowed = 0.4f;
      cam_dist = allowed < cam_dist ? allowed : cam_dist + (allowed - cam_dist) * 3.0f * dt;
      cam.position = vec3_add(target, vec3_scale(back, cam_dist));
    }
    cam.target = target;
    cam.fov = 60.0f;
    cam.far_clip = 200.0f;

    g3d_begin(&cam);
    if (lv.level)
      g3d_draw_model(lv.level, NULL);
    for (int i = 0; i < lv.nboxes; i++)
      g3d_draw(lv.boxes[i], &lv.box_at[i]);
    draw_player(&p);
    g3d_end();

    if (frame++ % 15 == 0) {
      const Screen B = SCREEN_BOTTOM;
      gfx_gradient(B, 0, 0, 320, 240, RGB(30, 34, 46), RGB(14, 15, 20));
      gfx_print(B, 12, 10, FONT_TITLE, COLOR_WHITE, "Walker 3D");
      gfx_print(B, 220, 16, FONT_REGULAR, COLOR_AURORA, "%d fps", app_fps());
      gfx_print(B, 12, 52, FONT_SMALL, COLOR_GRAY, "Level: %s, %d triangles to collide with",
                lv.level ? "from the data folder" : "built in",
                g3d_world_triangles(lv.world));
      gfx_print(B, 12, 70, FONT_SMALL, COLOR_GRAY, "Player: %s%s",
                p.model ? "from the data folder" : "built in",
                p.model && !g3d_model_clip_count(p.model) ? ", no clips" : "");
      gfx_print(B, 12, 88, FONT_SMALL, COLOR_GRAY, "Position %d, %d, %d (in 1/100)  %s",
                (int)(p.b.position.x * 100), (int)(p.b.position.y * 100),
                (int)(p.b.position.z * 100), p.b.on_ground ? "on the ground" : "in the air");
      gfx_print(B, 12, 160, FONT_SMALL, COLOR_WHITE, "Circle Pad: walk    B: run    A: jump");
      gfx_print(B, 12, 178, FONT_SMALL, COLOR_WHITE, "%s: camera    L: camera behind",
                hid_cstick_present() ? "C-stick or D-pad" : "D-pad");
      gfx_print(B, 12, 214, FONT_SMALL, COLOR_GRAY, "START or HOME: back to the Home Menu");
    }
  }

  g3d_animator_free(p.anim);
  g3d_model_free(p.model);
  g3d_mesh_free(p.body);
  g3d_mesh_free(p.head);
  for (int i = 0; i < lv.nboxes; i++)
    g3d_mesh_free(lv.boxes[i]);
  g3d_model_free(lv.level);
  g3d_world_free(lv.world);
  return 0;
}
