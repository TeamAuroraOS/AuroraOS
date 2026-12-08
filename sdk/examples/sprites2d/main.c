// Sprites 2D: a little platformer drawn by the GPU on both screens, with
// the SDK's 2D (g2d_, SDK 1.10).
//
// The top screen is a 2D frame: a sky, clouds and hills scrolling at their
// own speeds behind a tilemap level (parallax), an animated hero from a
// sprite sheet, turning coins, and sparks added on top as light, all
// through a camera that follows the hero and zooms. A HUD goes over it
// after the camera is put away.
//
// The bottom screen is a second 2D frame: a map of the whole level drawn
// as hundreds of rectangles, the hero four times as big, and the numbers
// of both frames: everything on a screen goes to the GPU in a few draws.
//
// The pictures are inside the app (romfs/, made by make_art.py). The tiles
// are a .g3t file from sdk/g3dconv.py --2d, already in the GPU's layout;
// the rest are PNG files. Both load with g2d_texture_load().
//
// Circle Pad or D-pad: run (B held: faster)   A: jump   L / R: zoom
// Touch the map: go there   START: quit
#include <aurora_app.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TILE 16
#define LW 160 /* the level, in tiles */
#define LH 15

#define RUN 110.0f   /* pixels a second */
#define FAST 180.0f
#define JUMP 365.0f
#define GRAVITY 950.0f
#define HALF_W 5.0f  /* the hero's box: 10 x 20 above the feet */
#define HEIGHT 20.0f

/* Tiles: a sheet frame + 1, as G2dTilemap keeps them. */
enum { T_NONE, T_GRASS, T_EARTH, T_BRICK, T_PLATFORM, T_CRATE, T_BUSH,
       T_FLOWER, T_TUFT };

/* # ground (grass on top)   B bricks   = platform (jump up through it)
 * X crate   b f g bush, flower, grass (in front, not solid)
 * o coin   S where the hero starts */
static const char *const LEVEL[LH] = {
    "B..............................................................................................................................................................B",
    "B..............................................................................................................................................................B",
    "B..............................................................................................................................................................B",
    "B..............................................................................................................................................................B",
    "B.........................................o.......................................................o.........ooooo..............................oooo............B",
    "B.........................oooo...........o.o.................o...................................o.o........=====.............o................====............B",
    "B...................o.....====..........o...o...............o.o.......ooooo.....................o...o........................o.o.......oooo...........B........B",
    "B..................o.o.............................B.......o...o......=====.................................................o...o......====...........B........B",
    "B.................o...o................======......B..................................BB.......======.................................................B........B",
    "B................======...........fb.ff...........BBB......=====......................BB.............gg..b...b.bg..Xg......======.....................B........B",
    "B...........X...........bfg..fX.f.######..........BBB..........fbg.b.gg..g..XXb.......BB............##################...............X................B........B",
    "B...S...b...XX.b.g....##################.....g...fBBB....ggf...#################b..b.gBB.bbf.f......##################.ggfbf......fbXX...f....b.b..f..B..b.f.g.B",
    "B#################....##################....################...#################################....########################....###############################B",
    "B#################....##################....################...#################################....########################....###############################B",
    "B#################....##################....################...#################################....########################....###############################B"

};

#define MAX_COINS 64
#define MAX_SPARKS 256

typedef struct {
  float x, y;
  bool taken;
} Coin;

typedef struct {
  float x, y, vx, vy;
  float life, age;
  float size;
  uint32_t color;
  bool add; /* added light, else blended */
} Spark;

static G3dTexture *g_tiles, *g_hero, *g_coin, *g_spark, *g_far, *g_near,
    *g_clouds;
static G2dSheet g_hero_sheet, g_coin_sheet;
static G2dTilemap *g_map;
static Coin g_coins[MAX_COINS];
static int g_ncoins, g_got;
static Spark g_sparks[MAX_SPARKS];
static int g_nsparks;
static float g_start_x, g_start_y;

static struct {
  float x, y, vx, vy; /* x, y: the middle of the feet */
  bool ground, left;
  float coyote, buffer; /* seconds left to still jump, and of a jump asked */
  float run_t;          /* seconds running, for the animation */
} g_p;

static const G2dAnim IDLE = {0, 2, 2.0f, true};
static const G2dAnim RUNNING = {2, 4, 10.0f, true};
static const G2dAnim COIN = {0, 6, 10.0f, true};

static void fail(const char *what) {
  gfx_clear(SCREEN_TOP, RGB(40, 16, 20));
  gfx_print(SCREEN_TOP, 12, 12, FONT_TITLE, COLOR_WHITE, "Sprites 2D");
  gfx_print(SCREEN_TOP, 12, 48, FONT_REGULAR, COLOR_WHITE, "%s:\n%s", what,
            g3d_error());
  gfx_print(SCREEN_TOP, 12, 200, FONT_SMALL, COLOR_GRAY, "START: quit");
  hid_wait(KEY_START);
  exit(0);
}

static G3dTexture *load(const char *path) {
  G3dTexture *t = g2d_texture_load(path);
  if (!t)
    fail(path);
  return t;
}

/* ---- The level ----------------------------------------------------------- */

static int tile_at(int tx, int ty) {
  if (tx < 0 || tx >= LW)
    return T_BRICK; /* walls beyond both ends */
  return g2d_tilemap_get(g_map, tx, ty) & 0x3FFF;
}

static bool solid(int tx, int ty) {
  int t = tile_at(tx, ty);
  return t == T_GRASS || t == T_EARTH || t == T_BRICK || t == T_CRATE;
}

static void build_level(void) {
  G2dSheet tiles = g2d_sheet(g_tiles, TILE, TILE);
  g_map = g2d_tilemap_new(&tiles, LW, LH);
  if (!g_map)
    fail("The level");
  for (int y = 0; y < LH; y++)
    for (int x = 0; x < LW; x++) {
      int t = T_NONE;
      switch (LEVEL[y][x]) {
      case '#':
        t = y > 0 && LEVEL[y - 1][x] == '#' ? T_EARTH : T_GRASS;
        break;
      case 'B': t = T_BRICK; break;
      case '=': t = T_PLATFORM; break;
      case 'X': t = T_CRATE; break;
      case 'b': t = T_BUSH; break;
      case 'g': t = T_TUFT; break;
      case 'f': /* every other flower mirrored, for variety */
        t = T_FLOWER | ((x & 1) ? G2D_TILE_FLIP_X : 0);
        break;
      case 'o':
        if (g_ncoins < MAX_COINS)
          g_coins[g_ncoins++] = (Coin){x * TILE + 8.0f, y * TILE + 8.0f, false};
        break;
      case 'S':
        g_start_x = x * TILE + 8.0f;
        g_start_y = (y + 1) * TILE;
        break;
      }
      g2d_tilemap_set(g_map, x, y, t);
    }
}

/* ---- Sparks --------------------------------------------------------------- */

static float frand(float lo, float hi) {
  return lo + (hi - lo) * (float)rand() / (float)RAND_MAX;
}

static void spark(float x, float y, float vx, float vy, float life, float size,
                  uint32_t color, bool add) {
  if (g_nsparks < MAX_SPARKS)
    g_sparks[g_nsparks++] = (Spark){x, y, vx, vy, life, 0, size, color, add};
}

static void coin_burst(float x, float y) {
  for (int i = 0; i < 18; i++) {
    float a = frand(0, 6.2832f), v = frand(30, 120);
    spark(x, y, cosf(a) * v, sinf(a) * v - 40, frand(0.4f, 0.8f),
          frand(6, 14), i & 1 ? RGB(255, 190, 60) : RGB(255, 120, 30), true);
  }
}

static void dust(float x, float y, int n) {
  for (int i = 0; i < n; i++)
    spark(x + frand(-5, 5), y - 2, frand(-40, 40), frand(-30, -5),
          frand(0.3f, 0.5f), frand(5, 9), RGB(220, 200, 170), false);
}

static void update_sparks(float dt) {
  int n = 0;
  for (int i = 0; i < g_nsparks; i++) {
    Spark *s = &g_sparks[i];
    s->age += dt;
    if (s->age >= s->life)
      continue;
    s->vy += (s->add ? 120.0f : 40.0f) * dt;
    s->x += s->vx * dt;
    s->y += s->vy * dt;
    g_sparks[n++] = *s;
  }
  g_nsparks = n;
}

static void draw_sparks(bool add) {
  g2d_blend(add ? G3D_ADD : G3D_ALPHA);
  for (int i = 0; i < g_nsparks; i++) {
    const Spark *s = &g_sparks[i];
    G2dSprite sp;
    float left = 1.0f - s->age / s->life;
    if (s->add != add)
      continue;
    sp = g2d_sprite(g_spark);
    sp.x = s->x;
    sp.y = s->y;
    sp.origin_x = sp.origin_y = 8;
    sp.scale_x = sp.scale_y = s->size * (0.5f + 0.5f * left) / 16.0f;
    sp.color = s->color;
    sp.alpha = (int)(left * (add ? 200 : 255));
    g2d_draw(&sp);
  }
  g2d_blend(G3D_ALPHA);
}

/* ---- The hero ------------------------------------------------------------- */

static void respawn(void) {
  memset(&g_p, 0, sizeof(g_p));
  g_p.x = g_start_x;
  g_p.y = g_start_y;
}

/* Puts the hero at the top of the ground in column tx, if it has any. */
static void go_to_column(int tx) {
  for (int ty = 1; ty < LH; ty++)
    if (solid(tx, ty) || tile_at(tx, ty) == T_PLATFORM) {
      if (solid(tx, ty - 1))
        return;
      g_p.x = tx * TILE + 8.0f;
      g_p.y = ty * TILE;
      g_p.vx = g_p.vy = 0;
      dust(g_p.x, g_p.y, 10);
      return;
    }
}

static void update_hero(float dt) {
  uint32_t held = hid_keys_held(), down = hid_keys_down();
  int cx, cy;
  float want = 0, accel, prev;
  bool was_ground = g_p.ground;

  hid_cpad(&cx, &cy);
  if (held & KEY_LEFT)
    cx = -127;
  if (held & KEY_RIGHT)
    cx = 127;
  if (cx < -24 || cx > 24)
    want = (float)cx / 127.0f * ((held & KEY_B) ? FAST : RUN);
  if (want < 0)
    g_p.left = true;
  else if (want > 0)
    g_p.left = false;
  accel = g_p.ground ? 900.0f : 520.0f;
  if (g_p.vx < want)
    g_p.vx = fminf(want, g_p.vx + accel * dt);
  else if (g_p.vx > want)
    g_p.vx = fmaxf(want, g_p.vx - accel * dt);

  /* Jumping: a moment's grace after leaving an edge, and a press just
   * before landing still counts. Letting go of A early jumps lower. */
  g_p.coyote = g_p.ground ? 0.08f : g_p.coyote - dt;
  g_p.buffer = (down & KEY_A) ? 0.1f : g_p.buffer - dt;
  if (g_p.buffer > 0 && g_p.coyote > 0) {
    g_p.vy = -JUMP;
    g_p.buffer = g_p.coyote = 0;
    dust(g_p.x, g_p.y, 6);
  }
  if (!(held & KEY_A) && g_p.vy < -140.0f)
    g_p.vy = -140.0f;
  g_p.vy = fminf(g_p.vy + GRAVITY * dt, 500.0f);

  /* Across, then up and down, each stopped by solid tiles. */
  g_p.x += g_p.vx * dt;
  {
    int top = (int)floorf((g_p.y - HEIGHT) / TILE);
    int bottom = (int)floorf((g_p.y - 0.01f) / TILE);
    for (int ty = top; ty <= bottom; ty++) {
      int r = (int)floorf((g_p.x + HALF_W) / TILE);
      int l = (int)floorf((g_p.x - HALF_W) / TILE);
      if (g_p.vx > 0 && solid(r, ty)) {
        g_p.x = r * TILE - HALF_W - 0.01f;
        g_p.vx = 0;
      } else if (g_p.vx < 0 && solid(l, ty)) {
        g_p.x = (l + 1) * TILE + HALF_W + 0.01f;
        g_p.vx = 0;
      }
    }
  }
  prev = g_p.y;
  g_p.y += g_p.vy * dt;
  g_p.ground = false;
  {
    int l = (int)floorf((g_p.x - HALF_W) / TILE);
    int r = (int)floorf((g_p.x + HALF_W - 0.01f) / TILE);
    for (int tx = l; tx <= r; tx++) {
      if (g_p.vy >= 0) {
        int ty = (int)floorf(g_p.y / TILE);
        bool platform = tile_at(tx, ty) == T_PLATFORM && prev <= ty * TILE + 0.5f;
        if (solid(tx, ty) || platform) {
          g_p.y = ty * TILE;
          g_p.vy = 0;
          g_p.ground = true;
        }
      } else {
        int ty = (int)floorf((g_p.y - HEIGHT) / TILE);
        if (solid(tx, ty)) {
          g_p.y = (ty + 1) * TILE + HEIGHT;
          g_p.vy = 0;
        }
      }
    }
  }
  if (g_p.ground && !was_ground)
    dust(g_p.x, g_p.y, 8);
  if (g_p.ground && fabsf(g_p.vx) > 20) {
    g_p.run_t += dt * fabsf(g_p.vx) / RUN;
    if (rand() % 8 == 0)
      dust(g_p.x - (g_p.left ? -4 : 4), g_p.y, 1);
  } else {
    g_p.run_t = 0;
  }
  if (g_p.y > LH * TILE + 64)
    respawn(); /* fell down a gap */

  for (int i = 0; i < g_ncoins; i++) {
    Coin *c = &g_coins[i];
    if (!c->taken && fabsf(c->x - g_p.x) < HALF_W + 6 &&
        c->y > g_p.y - HEIGHT - 6 && c->y < g_p.y + 6) {
      c->taken = true;
      g_got++;
      coin_burst(c->x, c->y);
    }
  }
}

static int hero_frame(float t) {
  if (!g_p.ground)
    return g_p.vy < 0 ? 6 : 7;
  if (fabsf(g_p.vx) > 20)
    return g2d_anim_frame(&RUNNING, g_p.run_t);
  return g2d_anim_frame(&IDLE, t);
}

static G2dSprite hero_sprite(float t) {
  G2dSprite s = g2d_sprite(g_hero);
  s.src = g2d_sheet_frame(&g_hero_sheet, hero_frame(t));
  s.origin_x = 8;
  s.origin_y = 24; /* the feet */
  s.x = g_p.x;
  s.y = g_p.y;
  s.flip = g_p.left ? G2D_FLIP_X : 0;
  return s;
}

/* ---- Drawing -------------------------------------------------------------- */

/* A picture repeated across the screen, moved by `scroll` pixels. */
static void strip(const G3dTexture *t, float scroll, float y, int w) {
  float x = -fmodf(scroll, (float)w);
  if (x > 0)
    x -= w;
  for (; x < 400; x += w)
    g2d_image(t, floorf(x), y);
}

static void shadowed(GfxFont f, float x, float y, uint32_t c, const char *s) {
  g2d_text(f, x + 1, y + 1, 1, RGB(20, 16, 30), 160, s);
  g2d_text(f, x, y, 1, c, 255, s);
}

static void draw_top(const G2dCamera *cam, float t, float zoom) {
  char line[64];
  g2d_begin(SCREEN_TOP);

  /* The background, without the camera: each layer scrolls slower the
   * further away it is. */
  g2d_layer(-10);
  g2d_rect_gradient(0, 0, 400, 240, RGB(98, 160, 230), RGB(200, 228, 250), 255);
  for (int i = 0; i < 4; i++) {
    float x = fmodf(i * 140.0f - cam->x * 0.08f + t * 6.0f, 560.0f);
    if (x < -80)
      x += 560;
    g2d_image(g_clouds, floorf(x - 80), 20.0f + (i * 37) % 60);
  }
  strip(g_far, cam->x * 0.25f, 96, 256);
  strip(g_near, cam->x * 0.5f, 148, 256);

  /* The world, through the camera. Layers keep the order whatever order
   * things are drawn in. */
  g2d_camera(cam);
  g2d_layer(0);
  g2d_tilemap_draw(g_map, 0, 0);
  g2d_layer(1);
  for (int i = 0; i < g_ncoins; i++)
    if (!g_coins[i].taken) {
      float bob = sinf(t * 3 + i) * 1.5f;
      g2d_image_part(g_coin,
                     g2d_sheet_frame(&g_coin_sheet,
                                     g2d_anim_frame(&COIN, t + i * 0.13f)),
                     g_coins[i].x - 6, g_coins[i].y - 6 + bob);
    }
  g2d_layer(3);
  draw_sparks(false);
  draw_sparks(true);
  g2d_layer(2);
  {
    G2dSprite s = hero_sprite(t);
    g2d_draw(&s);
  }

  /* The HUD, in screen pixels again. */
  g2d_camera(NULL);
  g2d_layer(10);
  g2d_image_part(g_coin, g2d_sheet_frame(&g_coin_sheet, 0), 10, 10);
  snprintf(line, sizeof(line), "%d / %d", g_got, g_ncoins);
  shadowed(FONT_BOLD, 28, 8, COLOR_WHITE, line);
  snprintf(line, sizeof(line), "%d fps   zoom %.1f", app_fps(), (double)zoom);
  shadowed(FONT_SMALL, 400 - 10 - gfx_text_width(FONT_SMALL, line), 10,
           COLOR_WHITE, line);
  if (g_got == g_ncoins) {
    const char *msg = "Every coin!";
    float s = 2.0f + 0.15f * sinf(t * 6);
    float w = gfx_text_width(FONT_TITLE, msg) * s;
    g2d_text(FONT_TITLE, 200 - w / 2 + 2, 90 + 2, s, RGB(60, 30, 0), 140, msg);
    g2d_text(FONT_TITLE, 200 - w / 2, 90, s, RGB(255, 214, 80), 255, msg);
  }
  if (!g2d_end())
    fail("Drawing the top screen");
}

static uint32_t map_color(int t) {
  switch (t) {
  case T_GRASS: return RGB(110, 210, 90);
  case T_EARTH: return RGB(120, 80, 54);
  case T_BRICK: return RGB(150, 140, 165);
  case T_PLATFORM: return RGB(214, 160, 100);
  case T_CRATE: return RGB(196, 134, 66);
  default: return 0;
  }
}

#define MAP_X 0
#define MAP_Y 62
#define MAP_S 2 /* pixels a tile */

static void draw_bottom(const G2dCamera *cam, float t, float zoom, int top_q,
                        int top_b, int top_us) {
  static int my_q, my_b, my_us;
  char line[96];
  g2d_begin(SCREEN_BOTTOM);
  g2d_rect_gradient(0, 0, 320, 240, RGB(34, 38, 58), RGB(14, 15, 22), 255);
  g2d_print(FONT_TITLE, 12, 8, COLOR_WHITE, "Sprites 2D");
  g2d_print(FONT_SMALL, 12, 34, COLOR_AURORA,
            "Both screens drawn by the GPU: g2d_");

  /* The whole level, a rectangle a tile. */
  g2d_rect(MAP_X, MAP_Y - 2, 320, LH * MAP_S + 4, RGB(8, 10, 16), 255);
  for (int y = 0; y < LH; y++)
    for (int x = 0; x < LW; x++) {
      uint32_t c = map_color(tile_at(x, y));
      if (c)
        g2d_rect(MAP_X + x * MAP_S, MAP_Y + y * MAP_S, MAP_S,
                 tile_at(x, y) == T_PLATFORM ? 1 : MAP_S, c, 255);
    }
  for (int i = 0; i < g_ncoins; i++)
    if (!g_coins[i].taken)
      g2d_rect(MAP_X + g_coins[i].x / TILE * MAP_S - 1,
               MAP_Y + g_coins[i].y / TILE * MAP_S - 1, 2, 2,
               RGB(255, 210, 60), 255);
  {
    float half = 200.0f / zoom, vh = 120.0f / zoom;
    float s = (float)MAP_S / TILE;
    g2d_rect_outline(MAP_X + (cam->x - half) * s, MAP_Y + (cam->y - vh) * s,
                     2 * half * s, 2 * vh * s, 1, COLOR_WHITE, 200);
    g2d_rect(MAP_X + g_p.x * s - 1, MAP_Y + (g_p.y - 10) * s - 1, 3, 3,
             RGB(100, 232, 200), (int)(160 + 95 * sinf(t * 10)));
  }
  g2d_print(FONT_SMALL, 12, MAP_Y + LH * MAP_S + 6, COLOR_GRAY,
            "Touch the map to go there");

  /* The hero four times as big: sharp pixels. */
  {
    G2dSprite s = hero_sprite(t);
    s.x = 276;
    s.y = 222;
    s.scale_x = s.scale_y = 4;
    g2d_rect(232, 116, 88, 112, RGB(20, 22, 34), 255);
    g2d_rect_outline(232, 116, 88, 112, 2, RGB(70, 76, 104), 255);
    g2d_draw(&s);
  }

  snprintf(line, sizeof(line),
           "Top: %d quads in %d draws\nThis screen: %d in %d\n"
           "GPU: %d.%d + %d.%d ms\nSparks: %d",
           top_q, top_b, my_q, my_b, top_us / 1000, top_us / 100 % 10,
           my_us / 1000, my_us / 100 % 10, g_nsparks);
  g2d_print(FONT_SMALL, 12, 116, COLOR_WHITE, "%s", line);
  g2d_print(FONT_SMALL, 12, 188, COLOR_GRAY,
            "Pad: run (B: faster)  A: jump\nL/R: zoom   START: quit");
  if (!g2d_end())
    fail("Drawing the bottom screen");
  g2d_stats(&my_q, &my_b);
  g3d_stats(NULL, NULL, &my_us);
}

int main(void) {
  G2dCamera cam = {0};
  float t = 0, zoom = 1;

  if (!app_from_home())
    fail("No GPU");
  g_tiles = load("romfs:/tiles.g3t");
  g_hero = load("romfs:/hero.png");
  g_coin = load("romfs:/coin.png");
  g_spark = load("romfs:/spark.png");
  g3d_texture_smooth(g_spark, true); /* a soft glow, not pixels */
  g_far = load("romfs:/hills_far.png");
  g_near = load("romfs:/hills_near.png");
  g_clouds = load("romfs:/clouds.png");
  g_hero_sheet = g2d_sheet(g_hero, 16, 24);
  g_coin_sheet = g2d_sheet(g_coin, 12, 12);
  build_level();
  respawn();
  cam.x = g_p.x;
  cam.y = LH * TILE / 2.0f;

  while (app_loop()) {
    float dt = app_delta();
    uint32_t held = hid_keys_held();
    int top_q, top_b, top_us;
    if (hid_keys_down() & KEY_START)
      break;
    t += dt;

    if (held & KEY_R)
      zoom = fminf(2.5f, zoom + dt * 1.5f);
    if (held & KEY_L)
      zoom = fmaxf(1.0f, zoom - dt * 1.5f);
    if (hid_touch_down() || hid_touch_held()) {
      int x = hid_touch_x() - MAP_X, y = hid_touch_y() - MAP_Y;
      if (x >= 0 && x < LW * MAP_S && y >= -8 && y < LH * MAP_S + 8 &&
          hid_touch_down())
        go_to_column(x / MAP_S);
    }
    update_hero(dt);
    update_sparks(dt);

    /* The camera eases after the hero and stays inside the level. */
    {
      float half = 200.0f / zoom, vh = 120.0f / zoom;
      float gx = fminf(fmaxf(g_p.x + (g_p.left ? -30 : 30), half), LW * TILE - half);
      float gy = fminf(fmaxf(g_p.y - 40, vh), LH * TILE - vh);
      float k = 1.0f - expf(-dt * 6.0f);
      cam.x += (gx - cam.x) * k;
      cam.y += (gy - cam.y) * k;
      cam.x = fminf(fmaxf(cam.x, half), LW * TILE - half);
      cam.y = fminf(fmaxf(cam.y, vh), LH * TILE - vh);
      cam.screen_x = 200;
      cam.screen_y = 120;
      cam.zoom = zoom;
    }

    draw_top(&cam, t, zoom);
    g2d_stats(&top_q, &top_b);
    g3d_stats(NULL, NULL, &top_us);
    draw_bottom(&cam, t, zoom, top_q, top_b, top_us);
  }
  g2d_tilemap_free(g_map);
  return 0;
}
