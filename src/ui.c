#include "ui.h"
#include "anim.h"
#include "assets.h"
#include "icons.h"
#include "font.h"
#include "gpu.h"
#include "timer.h"
#include "image.h"
#include <string.h>

Color g_accent = COLOR_AURORA;

extern void delay(volatile u32 cycles);
extern void os_dcache_flush(void);

#define UI_FRAME_US 1000u

void (*g_ui_idle_hook)(void) = 0;

void ui_idle(void) {
  static u32 frame_ticks;
  u32 t0;

  anim_flush(); /* a transition left waiting on a screen that never presented */
  gpu_wait_idle();
  g_blit_src = 0; /* collected here, so the per-draw guard stays a bare compare */
  if (g_ui_idle_hook)
    g_ui_idle_hook();
  if (!timer_calibrated()) {
    delay(7000); /* no calibrated timer: roughly a millisecond of nops */
    return;
  }
  /* Converted once. timer_us_since() divides, and the ARM9 has no divider, so
   * doing that per iteration of a spin loop would cost more than the wait. */
  if (!frame_ticks) {
    frame_ticks =
        (u32)(((unsigned long long)UI_FRAME_US * timer_hz()) / 1000000u);
    if (!frame_ticks)
      frame_ticks = 1;
  }
  t0 = timer_ticks();
  while (timer_ticks() - t0 < frame_ticks)
    ;
}

#define UI_NO_ASSET 0xFFFFFFFFu

Font ui_small, ui_font, ui_bold, ui_title;
int ui_assets;

void ui_init(void) {
  ui_assets = assets_load();
  if (!ui_assets)
    return;
  if (!asset_font(ASSET_FONT_SMALL, &ui_small) ||
      !asset_font(ASSET_FONT_UI, &ui_font) ||
      !asset_font(ASSET_FONT_BOLD, &ui_bold) ||
      !asset_font(ASSET_FONT_TITLE, &ui_title))
    ui_assets = 0;
}

int ui_have(const Font *f) { return ui_assets && f->head != 0; }

/* Characters, not bytes: the fallback font draws one cell per UTF-8 sequence. */
static int utf8_chars(const char *s) {
  int n = 0;
  for (; *s; s++)
    if (((unsigned char)*s & 0xC0u) != 0x80u)
      n++;
  return n;
}

int ui_tw(const Font *f, const char *s) {
  return ui_have(f) ? text_width(f, s) : utf8_chars(s) * FONT_WIDTH;
}

int ui_th(const Font *f) {
  return ui_have(f) ? text_line_height(f) : FONT_HEIGHT;
}

void ui_text(volatile u8 *fb, int x, int y, int sh, const char *s,
                    Color fg, Color bg, const Font *f) {
  if (ui_have(f))
    draw_text(fb, x, y + text_ascent(f), sh, s, fg, f);
  else
    draw_string(fb, x, y, sh, s, fg, bg);
}

void ui_text_mid(volatile u8 *fb, int cx, int y, int sh, const char *s,
                        Color fg, Color bg, const Font *f) {
  ui_text(fb, cx - ui_tw(f, s) / 2, y, sh, s, fg, bg, f);
}

#define UI_FIT_MAX 512 /* longest text ui_fit measures, in bytes */

void ui_fit(char *out, int outsz, const Font *f, const char *s, int maxw) {
  int cut[UI_FIT_MAX + 1];
  int n = 0, chars = 0, lo, hi;

  if (outsz <= 0)
    return;
  while (s[n] && n < UI_FIT_MAX)
    n++;
  if (n < outsz && !s[n]) {
    memcpy(out, s, (u32)n);
    out[n] = 0;
    if (ui_tw(f, out) <= maxw)
      return;
  }
  if (outsz < 4) {
    out[0] = 0;
    return;
  }

  /* cut[k] is where the k-th character starts; keeping k characters keeps
   * cut[k] bytes, and the ellipsis must still fit the buffer. */
  cut[0] = 0;
  for (int i = 0; i < n; i++)
    if (((unsigned char)s[i] & 0xC0u) != 0x80u) {
      if (i > outsz - 4)
        break;
      cut[chars++] = i;
    }
  cut[chars] = n <= outsz - 4 ? n : cut[chars > 0 ? chars - 1 : 0];

  /* Wider with every character kept, so the longest prefix that fits is a
   * binary search. */
  lo = 0;
  hi = chars;
  while (lo < hi) {
    int mid = (lo + hi + 1) / 2;
    memcpy(out, s, (u32)cut[mid]);
    memcpy(out + cut[mid], "...", 4);
    if (ui_tw(f, out) <= maxw)
      lo = mid;
    else
      hi = mid - 1;
  }
  memcpy(out, s, (u32)cut[lo]);
  memcpy(out + cut[lo], "...", 4);
}

void ui_text_fit(volatile u8 *fb, int x, int y, int sh, const char *s, int maxw,
                 Color fg, Color bg, const Font *f) {
  char buf[UI_FIT_MAX + 4];
  ui_fit(buf, (int)sizeof(buf), f, s, maxw);
  ui_text(fb, x, y, sh, buf, fg, bg, f);
}

void ui_text_mid_fit(volatile u8 *fb, int cx, int y, int sh, const char *s,
                     int maxw, Color fg, Color bg, const Font *f) {
  char buf[UI_FIT_MAX + 4];
  ui_fit(buf, (int)sizeof(buf), f, s, maxw);
  ui_text_mid(fb, cx, y, sh, buf, fg, bg, f);
}

void ui_icon(volatile u8 *fb, int bx, int by, int box, int sh, u32 asset,
                    const unsigned char *bits, Color tint) {
  if (asset != UI_NO_ASSET && draw_asset_boxed(fb, bx, by, box, box, sh, asset,
                                               tint))
    return;
  if (bits) {
    int s = box / ICON_SIZE;
    if (s < 1)
      s = 1;
    draw_icon_scaled(fb, bx + (box - ICON_SIZE * s) / 2,
                     by + (box - ICON_SIZE * s) / 2, sh, bits, tint, s);
  }
}

/* Somewhere clear of the app-return descriptor at 0x25008000 and the image
 * decoder buffers from 0x25100000. Live for as long as the OS runs. */
#define UI_BG_TOP_ADDR 0x25010000u /* 400x240x3 = 288,000 -> 0x25056500 */
#define UI_BG_BOT_ADDR 0x25060000u /* 320x240x3 = 230,400 -> 0x25098400 */

static u8 *const bg_top = (u8 *)UI_BG_TOP_ADDR;
static u8 *const bg_bot = (u8 *)UI_BG_BOT_ADDR;
static int bg_ready;
static int theme_active;

static Color custom_bg_top = COLOR_HM_BG_TOP;
static Color custom_bg_bot = COLOR_HM_BG_BOT;
static int theme_has_top;
static int theme_has_bot;

/* Copies or aspect-fills (cover) any PNG/JPEG into the column-major BGR
 * wallpaper buffer `dst` (want_w x want_h). */
static int theme_copy_scaled(const char *path, u8 *dst, int want_w, int want_h) {
  Image img;
  if (!path || !path[0] || image_load(path, &img) != IMG_OK ||
      img.w <= 0 || img.h <= 0)
    return 0;

  if (img.w == want_w && img.h == want_h) {
    for (int x = 0; x < want_w; x++) {
      for (int y = 0; y < want_h; y++) {
        const u8 *src = img.rgb + ((u32)y * (u32)want_w + (u32)x) * 3u;
        u8 *p = dst + ((u32)x * (u32)want_h + (u32)(want_h - 1 - y)) * 3u;
        p[0] = src[2];
        p[1] = src[1];
        p[2] = src[0];
      }
    }
    return 1;
  }

  /* Cover-crop so any aspect ratio fills the screen with no black bars. */
  int crop_w = img.w, crop_h = img.h;
  int off_x = 0, off_y = 0;
  if ((s64)img.w * want_h > (s64)want_w * img.h) {
    crop_w = (int)(((s64)img.h * want_w) / want_h);
    if (crop_w < 1) crop_w = 1;
    off_x = (img.w - crop_w) / 2;
  } else {
    crop_h = (int)(((s64)img.w * want_h) / want_w);
    if (crop_h < 1) crop_h = 1;
    off_y = (img.h - crop_h) / 2;
  }

  for (int x = 0; x < want_w; x++) {
    int sx = off_x + (int)(((s64)x * crop_w) / want_w);
    if (sx >= img.w) sx = img.w - 1;
    for (int y = 0; y < want_h; y++) {
      int sy = off_y + (int)(((s64)y * crop_h) / want_h);
      if (sy >= img.h) sy = img.h - 1;
      const u8 *src = img.rgb + ((u32)sy * (u32)img.w + (u32)sx) * 3u;
      u8 *p = dst + ((u32)x * (u32)want_h + (u32)(want_h - 1 - y)) * 3u;
      p[0] = src[2];
      p[1] = src[1];
      p[2] = src[0];
    }
  }
  return 1;
}

static void bg_compose_colors(u8 *dst, int w, int h, Color top_c, Color bot_c);

int ui_theme_load(const char *top_path, const char *bottom_path) {
  theme_active = 0;
  theme_has_top = 0;
  theme_has_bot = 0;
  bg_ready = 0;
  if (!top_path || !bottom_path ||
      !theme_copy_scaled(top_path, bg_top, TOP_SCREEN_WIDTH, TOP_SCREEN_HEIGHT) ||
      !theme_copy_scaled(bottom_path, bg_bot, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT))
    return 0;
  theme_active = 1;
  theme_has_top = 1;
  theme_has_bot = 1;
  bg_ready = 1;
  return 1;
}

int ui_theme_load_ex(const char *top_path, const char *bottom_path,
                     Color bg_top_c, Color bg_bot_c) {
  custom_bg_top = bg_top_c;
  custom_bg_bot = bg_bot_c;
  theme_has_top = (top_path && top_path[0])
                      ? theme_copy_scaled(top_path, bg_top, TOP_SCREEN_WIDTH,
                                          TOP_SCREEN_HEIGHT)
                      : 0;
  theme_has_bot = (bottom_path && bottom_path[0])
                      ? theme_copy_scaled(bottom_path, bg_bot, BOT_SCREEN_WIDTH,
                                          BOT_SCREEN_HEIGHT)
                      : 0;
  theme_active = 1;
  if (!theme_has_top)
    bg_compose_colors(bg_top, TOP_SCREEN_WIDTH, TOP_SCREEN_HEIGHT,
                      custom_bg_top, custom_bg_bot);
  if (!theme_has_bot)
    bg_compose_colors(bg_bot, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
                      custom_bg_top, custom_bg_bot);
  bg_ready = 1;
  return 1;
}

void ui_theme_clear(void) {
  theme_active = 0;
  theme_has_top = 0;
  theme_has_bot = 0;
  custom_bg_top = COLOR_HM_BG_TOP;
  custom_bg_bot = COLOR_HM_BG_BOT;
  bg_ready = 0;
}

/* The theme gradient with the pack's pattern tinted over it, or diagonal facets
 * without the pack. Per-pixel and slow, so it runs once. */
static void bg_compose_colors(u8 *dst, int w, int h, Color top_c, Color bot_c) {
  const Asset *a = asset_get(ASSET_WALLPAPER);
  Color ramp[TOP_SCREEN_HEIGHT];
  u8 ar = g_accent.r, ag = g_accent.g, ab = g_accent.b;

  for (int i = 0; i < h; i++) {
    int tt = (h > 1) ? (i * 255) / (h - 1) : 0;
    ramp[i].r = (u8)((top_c.r * (255 - tt) + bot_c.r * tt) / 255);
    ramp[i].g = (u8)((top_c.g * (255 - tt) + bot_c.g * tt) / 255);
    ramp[i].b = (u8)((top_c.b * (255 - tt) + bot_c.b * tt) / 255);
  }

  for (int px = 0; px < w; px++) {
    u8 *p = dst + ((u32)px * (u32)h + (u32)(h - 1)) * 3u;
    const u8 *s = (a && px < (int)a->w) ? a->data + px : 0;
    for (int py = 0; py < h; py++) {
      Color c = ramp[py];
      int al = (s && py < (int)a->h) ? s[(u32)py * a->w] : 0;
      if (!al) {
        if (!a) {
          int d1 = px - py, d2 = px + py - h;
          if ((d1 % 46 == 0 && d1 >= -h && d1 < TOP_SCREEN_WIDTH) ||
              (d2 % 46 == 0 && d2 >= -h && d2 < TOP_SCREEN_WIDTH))
            c = COLOR_HM_FACET;
        }
        p[0] = c.b;
        p[1] = c.g;
        p[2] = c.r;
      } else {
        int a8 = al + (al >> 7), inv = 256 - a8;
        p[0] = (u8)((ab * a8 + c.b * inv) >> 8);
        p[1] = (u8)((ag * a8 + c.g * inv) >> 8);
        p[2] = (u8)((ar * a8 + c.r * inv) >> 8);
      }
      p -= 3;
    }
  }
}

void ui_bg_build(void) {
  if (theme_active) {
    if (!theme_has_top)
      bg_compose_colors(bg_top, TOP_SCREEN_WIDTH, TOP_SCREEN_HEIGHT,
                        custom_bg_top, custom_bg_bot);
    if (!theme_has_bot)
      bg_compose_colors(bg_bot, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
                        custom_bg_top, custom_bg_bot);
    bg_ready = 1;
    return;
  }
  bg_compose_colors(bg_top, TOP_SCREEN_WIDTH, TOP_SCREEN_HEIGHT,
                    COLOR_HM_BG_TOP, COLOR_HM_BG_BOT);
  bg_compose_colors(bg_bot, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
                    COLOR_HM_BG_TOP, COLOR_HM_BG_BOT);
  bg_ready = 1;
}

void ui_bg_invalidate(void) { bg_ready = 0; }

static const u8 *bg_for(int w) {
  if (!bg_ready)
    ui_bg_build();
  return (w >= TOP_SCREEN_WIDTH) ? bg_top : bg_bot;
}

/* Copy a run, in words once the two sides reach a common alignment. Both
 * buffers share the same layout, so they share the same alignment too. */
static void copy_run(volatile u8 *d, const u8 *s, u32 n) {
  while (n && ((u32)d & 3u)) {
    *d++ = *s++;
    n--;
  }
  volatile u32 *dw = (volatile u32 *)d;
  const u32 *sw = (const u32 *)s;
  u32 words = n >> 2;
  for (u32 i = 0; i < words; i++)
    dw[i] = sw[i];
  d += words << 2;
  s += words << 2;
  for (n &= 3u; n; n--)
    *d++ = *s++;
}

const u8 *ui_wallpaper_top(void) { return bg_for(TOP_SCREEN_WIDTH); }

void ui_wallpaper(volatile u8 *fb, int w, int h, int sh) {
  const u8 *bg = bg_for(w);
  u32 size = (u32)w * (u32)h * 3u;

  screen_touch(fb);
  /* Flush by index before the GPU writes, so blended drawing cannot read the
   * previous frame back from the cache and nothing dirty can overwrite the
   * GPU's output. */
  os_dcache_flush();
  if (gpu_alive() && gpu_texcopy((u32)bg, (u32)fb, size))
    return;
  copy_run(fb, bg, size);
  (void)sh;
}

/* In this column-major framebuffer a rect is w runs of h*3 bytes at the same
 * offset in both buffers, so it is a straight copy. */
void ui_wallpaper_rect(volatile u8 *fb, int x, int y, int w, int h, int sh) {
  const u8 *bg;

  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < 0) {
    h += y;
    y = 0;
  }
  if (y + h > sh)
    h = sh - y;
  if (w <= 0 || h <= 0)
    return;

  screen_touch(fb);
  bg = bg_for(screen_fb_width(fb));
  for (int col = 0; col < w; col++) {
    u32 base = ((u32)(x + col) * (u32)sh + (u32)(sh - y - h)) * 3u;
    copy_run(fb + base, bg + base, (u32)h * 3u);
  }
}

/* Erases a `border`-wide frame and the blended corners of a rounded rect about
 * to be redrawn in place; blending corners over themselves would harden them. */
void ui_patch_round_rect(volatile u8 *fb, int x, int y, int w, int h, int r,
                         int border, int sh) {
  if (border > 0) {
    ui_wallpaper_rect(fb, x - border, y - border, w + 2 * border, border, sh);
    ui_wallpaper_rect(fb, x - border, y + h, w + 2 * border, border, sh);
    ui_wallpaper_rect(fb, x - border, y, border, h, sh);
    ui_wallpaper_rect(fb, x + w, y, border, h, sh);
  }
  if (r > 0) {
    ui_wallpaper_rect(fb, x, y, r, r, sh);
    ui_wallpaper_rect(fb, x + w - r, y, r, r, sh);
    ui_wallpaper_rect(fb, x, y + h - r, r, r, sh);
    ui_wallpaper_rect(fb, x + w - r, y + h - r, r, r, sh);
  }
}

/* Drawn rather than blitted, so it works at any size. On the bottom screen
 * the card pops up when it is presented. */
void ui_dialog(volatile u8 *fb, int w, int h, int sh, const char *title,
                      const char *subtitle, Color title_color, int dim) {
  static const Color scrim = {0x00, 0x00, 0x00};
  static const Color card_top = COLOR_PANEL_TOP;
  static const Color card_bot = COLOR_PANEL_BOT;
  int dw = w - 56, dh = 92;
  int dx = (w - dw) / 2, dy = (h - dh) / 2;

  if (fb == VRAM_BOT_A)
    anim_popup(dx, dy, dw, dh);
  if (dim)
    draw_filled_rect_alpha(fb, 0, 0, w, h, sh, scrim, 150);
  anim_popup_behind();
  draw_gradient_round_rect(fb, dx, dy, dw, dh, 14, sh, card_top, card_bot);
  ui_text_mid_fit(fb, w / 2, dy + 24, sh, title, dw - 24, title_color, card_top,
                  &ui_title);
  if (subtitle && subtitle[0])
    ui_text_mid_fit(fb, w / 2, dy + 54, sh, subtitle, dw - 24, COLOR_HM_TEXT2,
                    card_bot, &ui_font);
}
