#ifndef AURORA_UI3D_H
#define AURORA_UI3D_H

/* The 3D slider on the Home Menu and the system screens (Ui3d.c).
 *
 * The OS draws its screens flat. With the slider up, every picture presented
 * to the top screen is split into three layers and shown in 3D:
 *   front   the status bar, standing out of the screen;
 *   middle  whatever a screen drew (cards, text, an app's banner), at the
 *           screen's own depth;
 *   back    the wallpaper, behind the screen.
 * A pixel is the wallpaper when it still matches the wallpaper picture at that
 * place, and the bar is the bar when its rows still match what the status bar
 * drew last. A 3D banner is drawn twice instead, one picture per eye, with its
 * own depth fitted between the bar and the wallpaper (Banner.c).
 *
 * Nothing changes for apps: the OS leaves 3D before one starts. */

#include "aurora.h"

/* How far the layers sit at the top of the slider, in pixels per eye. */
#define UI3D_BACK_PX   7 /* the wallpaper, behind the screen */
#define UI3D_FRONT_PX  3 /* the status bar, in front of it */
/* The share of that room a 3D banner's depth may use, /256: its nearest point
 * stays behind the bar and its farthest in front of the wallpaper. */
#define UI3D_BANNER_BACK  192
#define UI3D_BANNER_FRONT 170

void ui3d_init(void);

/* From ui_idle(): reads the slider (every 50 ms), switches the screen in and
 * out of 3D, and shows the top screen again when the depth changed. */
void ui3d_poll(void);

/* Counted. While above zero the screen stays 2D and the slider is not read:
 * Model3D (which runs its own 3D), the camera, the GPU test, Wi-Fi commands.
 * Coming back, the next ui3d_poll() picks the slider up again. */
void ui3d_suspend(int on);
/* Leaves 3D for good, before an app starts. */
void ui3d_off(void);

/* The slider, 0..256, while the top screen is in 3D; 0 when it is not. */
int ui3d_level(void);
/* The layers' shifts in pixels per eye at the slider's level. */
int ui3d_back_px(void);
int ui3d_front_px(void);

/* Where a 3D picture's right eye goes (a 400x240 RGB8 frame), or 0 when the
 * screen is not in 3D: draw the left eye into VRAM_TOP_LA as usual, the right
 * one here, then ui3d_right_ready() before the present. The status bar is
 * drawn into the left eye alone; the present puts it into both. */
u32 ui3d_right_eye(void);
void ui3d_right_ready(void);

/* The status bar just drew `h` rows at the top of VRAM_TOP_LA. */
void ui3d_bar_drawn(int h);

/* USER.dat byte 56 (USER_DAT_3D): the barrier's centre position plus one in
 * the low four bits (0, as in older files, for the default), and switches. */
#define UI3D_CFG_CENTRE   0x0Fu
#define UI3D_CFG_NO_TRACK 0x10u /* head tracking off: the centre position only */
#define UI3D_CFG_REVERSE  0x20u /* tracking the other way round */
void ui3d_config(u8 v);

/* The barrier position straight ahead, 0..11 (QTM's numbering, barrier.h). */
int ui3d_barrier_centre(void);

/* Head tracking: a New 3DS (or XL) with it switched on. ui3d_track() starts
 * or stops the front camera watching for the viewer's face; the core then
 * moves the barrier after every frame (Cam11.c). The OS's screens do this by
 * themselves; the 3D Model viewer calls it as it enters and leaves 3D. */
int ui3d_tracking_wanted(void);
int ui3d_new3ds(void); /* the mask, its positions and the camera for it */
void ui3d_track(int on);
typedef struct {
  int on, found, x, size, pos256, barrier;
  u32 frames, us;
} Ui3dTrack;
int ui3d_track_info(Ui3dTrack *t);

/* For Settings > About and the docs: presents seen and how long the last one
 * took to put together, in microseconds. */
void ui3d_stats(u32 *composed, u32 *pairs, u32 *last_us);

#endif
