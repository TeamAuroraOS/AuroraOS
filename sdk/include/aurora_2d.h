/* aurora_2d.h - 2D drawn by the PICA200 GPU, on either screen (SDK 1.10).
 *
 * aurora_app.h includes this header. Like 3D it needs the GPU, so an app
 * started from the Home Menu, Files or the Terminal (app_from_home()).
 *
 * A 2D frame is drawn between g2d_begin() and g2d_end(), on the top screen,
 * the bottom screen or a texture (g2d_begin_target()), then shown by the
 * next app_loop() like any drawing:
 *
 *   G3dTexture *hero = g2d_texture_load("romfs:/hero.png");
 *   G2dSheet sheet = g2d_sheet(hero, 16, 16);
 *   G2dAnim walk = {.first = 0, .count = 4, .fps = 8, .loop = true};
 *   float t = 0;
 *
 *   while (app_loop()) {
 *     t += app_delta();
 *     g2d_begin(SCREEN_TOP);
 *     g2d_tilemap_draw(level, 0, 0);
 *     g2d_image_part(hero, g2d_sheet_frame(&sheet, g2d_anim_frame(&walk, t)),
 *                    100, 120);
 *     g2d_print(FONT_BOLD, 8, 8, COLOR_WHITE, "Score %d", score);
 *     g2d_end();
 *   }
 *
 * Everything drawn is a textured rectangle (a "quad"): images, sprites,
 * shapes, tiles and the letters of text. A frame's quads go to the GPU in
 * runs that share a texture, so thousands of them cost a few draws; keep a
 * game's sprites on few textures (sprite sheets, atlases) for that.
 *
 * Inside a 3D frame (between g3d_begin() and g3d_end()) the same calls draw
 * on top of the 3D, in the frame's pixels: a game's HUD. 2D shown with the
 * 3D slider up is the same picture for both eyes.
 *
 * A frame replaces the screen's picture: it starts from the background
 * colour (g2d_background()). Drawing with gfx_ on that screen after
 * g2d_end() goes on top of it.
 *
 * Coordinates are pixels, (0, 0) at the top left, x to the right and y
 * down, unless a camera is set (g2d_camera()). Angles are radians, turning
 * clockwise on the screen. Colours are 0xRRGGBB (RGB()), alpha 0..255.
 *
 * Textures are G3dTexture, shared with 3D. g2d_texture_load() keeps an
 * image's pixels exactly (it pads the image to the power-of-two size the
 * GPU needs instead of stretching it) and draws them sharp, as 2D wants;
 * g3d_texture_load()'s textures, render targets (g3d_target_new()) and
 * .g3t files work as well. Textures must stay until g2d_end() returns. */
#ifndef AURORA_2D_H
#define AURORA_2D_H

#include "aurora_3d.h" /* G3dTexture, and the rest of the SDK */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Frames --------------------------------------------------------- */

/* Starts a frame on SCREEN_TOP or SCREEN_BOTTOM. False (g3d_error() says
 * why) without the GPU. A frame begun and never ended is dropped. */
bool g2d_begin(Screen s);
/* Starts a frame drawn into `target` (g3d_target_new()): it is then a
 * texture like any other, for 2D or 3D. */
bool g2d_begin_target(G3dTexture *target);
/* The colour each 2D frame starts from, 0xRRGGBB; black by default. */
void g2d_background(uint32_t color);
/* Draws the frame. False when the GPU could not (g3d_error() says why); the
 * screen then holds whatever was there. */
bool g2d_end(void);

/* ---- Textures ------------------------------------------------------- */

/* A PNG (with alpha), JPEG or BMP file, or a .g3t file, at most 1024 x 1024
 * pixels, kept exactly and drawn sharp (g3d_texture_smooth() to smooth it).
 * NULL with g3d_error() on failure; g3d_texture_free() when done. */
G3dTexture *g2d_texture_load(const char *path);
/* The same from an image the app made or loaded. */
G3dTexture *g2d_texture_from_image(const GfxImage *img);

/* ---- How things are drawn ------------------------------------------- */

/* What follows is drawn above what has a lower layer; equal layers in the
 * order drawn. Each frame starts at 0. */
void g2d_layer(int layer);
/* G3D_ALPHA (each frame's start: alpha blending) or G3D_ADD (added on top:
 * glows, fire, light). */
void g2d_blend(G3dBlend mode);

/* A view of a world bigger than the screen: the world point (x, y) shows at
 * the screen point (screen_x, screen_y), magnified by zoom (0 means 1) and
 * turned by angle about that point. */
typedef struct {
  float x, y;
  float screen_x, screen_y;
  float zoom;
  float angle;
} G2dCamera;

/* What follows is drawn through `cam` (copied); NULL for none, as each
 * frame starts. A HUD is drawn after g2d_camera(NULL). */
void g2d_camera(const G2dCamera *cam);
/* World to screen and back, through the camera set now. */
void g2d_to_screen(float x, float y, float *screen_x, float *screen_y);
void g2d_to_world(float screen_x, float screen_y, float *x, float *y);

/* ---- Images and sprites --------------------------------------------- */

/* A part of a texture, in its own pixels. */
typedef struct {
  int x, y, w, h;
} G2dRect;

/* The whole image, its top left at (x, y). */
void g2d_image(const G3dTexture *t, float x, float y);
/* The part `src` of it. */
void g2d_image_part(const G3dTexture *t, G2dRect src, float x, float y);
/* The part `src` stretched to w x h. */
void g2d_image_scaled(const G3dTexture *t, G2dRect src, float x, float y,
                      float w, float h);

#define G2D_FLIP_X 1 /* mirrored left to right */
#define G2D_FLIP_Y 2 /* upside down */

/* An image drawn with every option. g2d_sprite() fills one in: the whole
 * image, its origin at its top left, scale 1, no turn, untinted, opaque. */
typedef struct {
  const G3dTexture *texture;
  G2dRect src;            /* w or h 0: the whole image */
  float x, y;             /* where the origin goes */
  float origin_x, origin_y; /* the point of `src` that is placed, turned
                               about and scaled from, in its pixels */
  float scale_x, scale_y; /* negative mirrors */
  float angle;
  uint32_t color;         /* multiplied with the image: RGB(255, 255, 255)
                             leaves it as it is */
  int alpha;
  int flip;               /* G2D_FLIP_X | G2D_FLIP_Y */
} G2dSprite;

G2dSprite g2d_sprite(const G3dTexture *t);
void g2d_draw(const G2dSprite *s);

/* ---- Shapes --------------------------------------------------------- */

void g2d_rect(float x, float y, float w, float h, uint32_t color, int alpha);
/* From `top` at the top edge to `bottom` at the bottom. */
void g2d_rect_gradient(float x, float y, float w, float h, uint32_t top,
                       uint32_t bottom, int alpha);
/* An outline `width` pixels thick, inside the rectangle. */
void g2d_rect_outline(float x, float y, float w, float h, float width,
                      uint32_t color, int alpha);
void g2d_line(float x0, float y0, float x1, float y1, float width,
              uint32_t color, int alpha);

/* ---- Text ----------------------------------------------------------- */

/* Text in one of the fonts gfx_print() uses (FONT_MONO, FONT_SMALL,
 * FONT_REGULAR, FONT_BOLD, FONT_TITLE), printf-formatted, (x, y) its top
 * left, "\n" starting a line. Returns the widest line's width. Each font's
 * letters become a texture the first time it is drawn with. */
float g2d_print(GfxFont font, float x, float y, uint32_t color,
                const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
/* The same, unformatted, magnified by `scale` (FONT_MONO at 2 or 3 stays
 * crisp) and with alpha. */
float g2d_text(GfxFont font, float x, float y, float scale, uint32_t color,
               int alpha, const char *text);
/* gfx_text_width() and gfx_line_height() give the sizes at scale 1. */

/* ---- Sprite sheets and animation ------------------------------------ */

/* A texture cut into equal frames, numbered across then down from 0. */
typedef struct {
  const G3dTexture *texture;
  int frame_w, frame_h;
  int columns;            /* frames across */
  int count;              /* frames in all */
  int margin, spacing;    /* pixels around the edge and between frames */
} G2dSheet;

/* As many frame_w x frame_h frames as fit in the image, no margins. */
G2dSheet g2d_sheet(const G3dTexture *t, int frame_w, int frame_h);
/* Frame `frame`'s part of the texture (frames past the end repeat). */
G2dRect g2d_sheet_frame(const G2dSheet *s, int frame);

/* Frames first .. first + count - 1 of a sheet at fps frames a second, once
 * or over and over. */
typedef struct {
  int first, count;
  float fps;
  bool loop;
} G2dAnim;

/* The frame to show `seconds` after the animation started. */
int g2d_anim_frame(const G2dAnim *a, float seconds);
/* True once a non-looping animation has shown its last frame for its time. */
bool g2d_anim_done(const G2dAnim *a, float seconds);

/* ---- Tilemaps ------------------------------------------------------- */

/* A grid of tiles from a sheet. A tile is 0 for none, or a sheet frame + 1,
 * with G2D_TILE_FLIP_X / _Y added to mirror it. */
typedef struct G2dTilemap G2dTilemap;

#define G2D_TILE_FLIP_X 0x8000
#define G2D_TILE_FLIP_Y 0x4000

/* w x h tiles, all none; the sheet is copied, its texture must stay. */
G2dTilemap *g2d_tilemap_new(const G2dSheet *tiles, int w, int h);
void g2d_tilemap_free(G2dTilemap *m);
void g2d_tilemap_set(G2dTilemap *m, int x, int y, int tile);
/* 0 outside the map. */
int g2d_tilemap_get(const G2dTilemap *m, int x, int y);
/* w * h tiles, a row at a time from the top. */
void g2d_tilemap_fill(G2dTilemap *m, const uint16_t *tiles);
/* The map with its top left at (x, y), through the camera; only the tiles
 * on screen are drawn, so a map can be any size. */
void g2d_tilemap_draw(const G2dTilemap *m, float x, float y);

/* ---- Counts --------------------------------------------------------- */

/* The last 2D frame's (or 3D frame's 2D part's) quads and the GPU draws
 * they took. */
void g2d_stats(int *quads, int *batches);

#ifdef __cplusplus
}
#endif

#endif
