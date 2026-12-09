#ifndef UI_H
#define UI_H

#include "aurora.h"
#include "assets.h"

/* Each helper uses the asset pack when it loaded and falls back to the built-in
 * icons and 8x8 font otherwise. ui_init() must run before anything draws. */

#define UI_NO_ASSET 0xFFFFFFFFu

extern Font ui_small, ui_font, ui_bold, ui_title;
extern int ui_assets;
extern Color g_accent;

void ui_init(void);

/* Ends one pass of an input loop: collects any GPU blit still in flight, then
 * paces the loop. Every screen loop should call this instead of delay(). */
void ui_idle(void);
/* Run by ui_idle() after the collect: the 3D slider's poll (Ui3d.c). */
extern void (*g_ui_idle_hook)(void);
int ui_have(const Font *f);

int ui_tw(const Font *f, const char *s);
int ui_th(const Font *f);

/* `y` is the top of the text box with either font, so call sites keep their
 * layout whichever one is in use. */
void ui_text(volatile u8 *fb, int x, int y, int sh, const char *s, Color fg,
             Color bg, const Font *f);
void ui_text_mid(volatile u8 *fb, int cx, int y, int sh, const char *s, Color fg,
                 Color bg, const Font *f);

/* `s` copied into `out`, and if it is wider than `maxw`, or longer than `out`,
 * cut at a character and ended with "...". */
void ui_fit(char *out, int outsz, const Font *f, const char *s, int maxw);

void ui_text_fit(volatile u8 *fb, int x, int y, int sh, const char *s, int maxw,
                 Color fg, Color bg, const Font *f);
void ui_text_mid_fit(volatile u8 *fb, int cx, int y, int sh, const char *s,
                     int maxw, Color fg, Color bg, const Font *f);

/* An icon centred in a box-by-box square: pack art at its stored size, else the
 * built-in bitmap scaled to fit. Pass UI_NO_ASSET to force the bitmap. */
void ui_icon(volatile u8 *fb, int bx, int by, int box, int sh, u32 asset,
             const unsigned char *bits, Color tint);

void ui_wallpaper(volatile u8 *fb, int w, int h, int sh);
const u8 *ui_wallpaper_top(void);

/* Composes the cached backgrounds. Call ui_bg_invalidate() when the accent
 * colour changes. */
void ui_bg_build(void);
void ui_bg_invalidate(void);

/* Decodes two PNGs of exactly the screens' sizes into the wallpaper cache; the
 * card must be mounted. 0 if either fails. */
int ui_theme_load(const char *top_path, const char *bottom_path);
/* Rich theme loader: either path may be NULL (falls back to gradient using
 * bg_top_c..bg_bot_c), and PNG or JPEG of any resolution is scaled to fill. */
int ui_theme_load_ex(const char *top_path, const char *bottom_path,
                     Color bg_top_c, Color bg_bot_c);
void ui_theme_clear(void);

/* The cached background for one rectangle, to erase a widget before redrawing
 * it. */
void ui_wallpaper_rect(volatile u8 *fb, int x, int y, int w, int h, int sh);

/* Erase just the parts an opaque rounded rect will not cover when redrawn in
 * place: a `border`-wide frame around it, and its own blended corners. */
void ui_patch_round_rect(volatile u8 *fb, int x, int y, int w, int h, int r,
                         int border, int sh);

void ui_dialog(volatile u8 *fb, int w, int h, int sh, const char *title,
               const char *subtitle, Color title_color, int dim);

#endif
