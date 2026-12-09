/* The 3D slider on the Home Menu and the system screens: see ui3d.h.
 *
 * Every present to the top screen comes through gpu_present_hook. With the
 * screen in 3D the flat picture M is split into two, L and R:
 *   1. the wallpaper W, moved back_px to the left for L and to the right for R
 *      (the GPU copies the columns, the CPU repeats the edge);
 *   2. every pixel of M below the bar that is not W at that place, copied into
 *      both at the same place (s2d_overlay);
 *   3. the bar's rows of M, if they are still the bar the status bar drew,
 *      moved front_px the other way.
 * A picture whose eyes were drawn apart (a 3D banner) only has its bar moved.
 * Both go out with one GPU_OP_PRESENT_ST.
 *
 * While an animation runs (a slide between screens, a cross-fade) the frames
 * go out flat, as they are mostly moving content anyway, and the picture is
 * put together again once it has stopped. */
#include "ui3d.h"
#include "anim.h"
#include "barrier.h"
#include "camera.h"
#include "gpu.h"
#include "stereo.h"
#include "stereo2d.h"
#include "statusbar.h"
#include "timer.h"
#include "ui.h"

extern void os_dcache_flush(void);
extern void os_cache_sync(void);

/* The eyes the present reads: Model3D's two frames (its software backdrop and
 * its right eye), free whenever it is not running, and this is suspended
 * while it is. */
#define L_OUT 0x26D60000u /* 288,000 B -> 0x26DA6500 */
#define R_OUT 0x26DB0000u /*           -> 0x26DF6500 */

#define POLL_MS  50
#define OFF_POLLS 2 /* readings at 0 before 3D is left, against a jittery ADC */

static int ready;     /* ui3d_init() ran and the model can show 3D */
static int suspended; /* ui3d_suspend() count */
static int on;        /* the screen is in 3D because of this module */
static int level;     /* the slider, 0..256 */
static int back_px, front_px;
static int zero_polls;
static u32 poll_at, poll_ticks;

static int redo;       /* show the top screen again when nothing animates */
static int last_pair;  /* the last picture came as two eyes */
static int right_set;  /* ui3d_right_ready() since the last present */

static int bar_h;      /* the status bar's height, 0 before one is drawn */
static u32 bar_ref[S2D_W];

static u32 n_composed, n_pairs, last_us;

/* USER.dat's 3D byte (ui3d_config) and the head tracking it asks for. */
static u8 cfg_3d;
static int tracking;

static int active(void) { return ready && on && !suspended && level > 0; }

int ui3d_barrier_centre(void) {
  int c = (cfg_3d & UI3D_CFG_CENTRE) - 1;
  return c >= 0 && c < BARRIER_POSITIONS ? c : BARRIER_CENTRE_256 / 256;
}

int ui3d_new3ds(void) {
  StereoModel m = stereo_model();
  return m == STEREO_MODEL_N3DS || m == STEREO_MODEL_N3DS_XL;
}

int ui3d_tracking_wanted(void) {
  return !(cfg_3d & UI3D_CFG_NO_TRACK) && ui3d_new3ds();
}

void ui3d_config(u8 v) {
  cfg_3d = v;
  if (!on)
    return;
  /* In 3D now: the new centre at once, and tracking started or stopped. */
  gpu_wait_idle();
  stereo_enable(1, ui3d_barrier_centre());
  ui3d_track(ui3d_tracking_wanted());
}

void ui3d_track(int want) {
  volatile CamShared *cs = cam_shared();
  if (want && !ui3d_tracking_wanted())
    want = 0;
  if (want == tracking) {
    if (want) { /* the settings may have changed */
      cs->track_centre = ui3d_barrier_centre() * 256;
      cs->track_flags = (cfg_3d & UI3D_CFG_REVERSE) ? CAM_TRACK_REVERSE : 0u;
    }
    return;
  }
  if (want) {
    cs->track_centre = ui3d_barrier_centre() * 256;
    cs->track_gain = BARRIER_GAIN_256;
    cs->track_flags = (cfg_3d & UI3D_CFG_REVERSE) ? CAM_TRACK_REVERSE : 0u;
    camera_post(CAM_OP_TRACK, 0);
  } else {
    camera_post(CAM_OP_STOP, 0);
  }
  tracking = want;
}

int ui3d_track_info(Ui3dTrack *t) {
  volatile CamShared *cs = cam_shared();
  os_cache_sync();
  t->on = tracking && cs->tracking;
  t->found = (int)cs->track_found;
  t->x = cs->track_x;
  t->size = cs->track_size;
  t->pos256 = cs->track_pos;
  t->barrier = cs->track_barrier;
  t->frames = cs->track_frames;
  t->us = cs->track_us;
  return t->on;
}

int ui3d_level(void) { return active() ? level : 0; }
int ui3d_back_px(void) { return active() ? back_px : 0; }
int ui3d_front_px(void) { return active() ? front_px : 0; }

u32 ui3d_right_eye(void) { return active() ? R_OUT : 0u; }

void ui3d_right_ready(void) {
  if (active())
    right_set = 1;
}

void ui3d_bar_drawn(int h) {
  bar_h = h;
  s2d_bar_hashes((const u8 *)VRAM_TOP_LA, h, bar_ref);
}

void ui3d_stats(u32 *composed, u32 *pairs, u32 *us) {
  *composed = n_composed;
  *pairs = n_pairs;
  *us = last_us;
}

/* The wallpaper into `dst`, `shift` columns over: the GPU copies the bulk, so
 * the caller flushes the cache before the CPU touches dst. */
static void back_layer(u8 *dst, const u8 *w, int shift) {
  int n = shift < 0 ? -shift : shift;
  u32 len = (u32)(S2D_W - n) * S2D_COL;
  u32 d = (u32)dst + (shift > 0 ? (u32)n * S2D_COL : 0u);
  u32 s = (u32)w + (shift < 0 ? (u32)n * S2D_COL : 0u);
  if (!gpu_texcopy(s, d, len)) {
    os_dcache_flush();
    s2d_shift(dst, w, shift);
  }
}

static int hook(u32 top, u32 bot) {
  u8 *l, *r;
  const u8 *w;
  u32 t0;
  int pair = right_set;

  right_set = 0;
  if (!active())
    return 0;
  if (anim_busy()) {
    redo = 1; /* flat for now; again when it stops */
    last_pair = pair;
    return 0;
  }
  w = ui_wallpaper_top();
  if (!w)
    return 0;
  t0 = timer_ticks();
  gpu_wait_idle(); /* the last present has read L_OUT and R_OUT */
  /* What the GPU drew (the wallpaper, a banner) is read from RAM, and what the
   * CPU drew is in RAM before the GPU copies anything. */
  os_dcache_flush();
  if (pair) {
    /* Both eyes drawn: the bar is in the left one only, at the screen. */
    l = (u8 *)top;
    r = (u8 *)R_OUT;
    if (bar_h) {
      s2d_bar(r, l, bar_h, -front_px);
      s2d_bar(l, l, bar_h, front_px);
    }
    n_pairs++;
  } else {
    const u8 *m = (const u8 *)top;
    int h = bar_h && s2d_bar_same(m, bar_h, bar_ref) ? bar_h : 0;
    l = (u8 *)L_OUT;
    r = (u8 *)R_OUT;
    back_layer(l, w, -back_px);
    back_layer(r, w, back_px);
    os_dcache_flush(); /* drop lines the GPU wrote behind */
    s2d_shift_edges(l, w, -back_px);
    s2d_shift_edges(r, w, back_px);
    s2d_overlay(l, r, m, w, h);
    if (h) {
      s2d_bar(l, m, h, front_px);
      s2d_bar(r, m, h, -front_px);
    }
    n_composed++;
  }
  last_pair = pair;
  redo = 0;
  last_us = timer_us_since(t0);
  return gpu_present_st_async((u32)l, (u32)r, bot);
}

static void depths(void) {
  back_px = (UI3D_BACK_PX * level + 128) >> 8;
  front_px = (UI3D_FRONT_PX * level + 128) >> 8;
  if (level > 0 && back_px < 1)
    back_px = 1;
}

static void leave(void) {
  if (!on)
    return;
  ui3d_track(0);
  gpu_wait_idle();
  stereo_enable(0, STEREO_POS_FIXED);
  on = 0;
}

void ui3d_poll(void) {
  int was_b = back_px, was_f = front_px, now;
  if (!ready || suspended)
    return;
  if (timer_ticks() - poll_at < poll_ticks)
    goto again;
  poll_at = timer_ticks();
  now = stereo_slider(stereo_slider_raw());
  if (now > 0) {
    zero_polls = 0;
    level = now;
    depths();
    if (!on) {
      gpu_wait_idle();
      if (!stereo_enable(1, ui3d_barrier_centre()))
        return;
      on = 1;
      redo = 1;
      ui3d_track(1);
    } else if (back_px != was_b || front_px != was_f) {
      redo = 1;
    }
  } else if (on && ++zero_polls >= OFF_POLLS) {
    leave();
    level = 0;
    depths();
    redo = 1;
  }
again:
  /* A 3D banner draws its next frame by itself, with the new depth. */
  if (redo && !anim_busy() && !(last_pair && active())) {
    redo = 0;
    screen_present_top();
  }
}

void ui3d_suspend(int s) {
  if (s) {
    if (suspended++ == 0)
      leave();
    return;
  }
  if (suspended > 0 && --suspended == 0) {
    zero_polls = 0;
    poll_at = timer_ticks() - poll_ticks; /* read the slider at once */
    redo = 1;
    last_pair = 0;
  }
}

void ui3d_off(void) {
  leave();
  ui3d_track(0);
  ready = 0;
  gpu_present_hook = 0;
  g_ui_idle_hook = 0;
}

void ui3d_init(void) {
  if (!gpu_alive() || !stereo_capable())
    return;
  poll_ticks = timer_hz() / 1000u * POLL_MS;
  poll_at = timer_ticks() - poll_ticks;
  ready = 1;
  gpu_present_hook = hook;
  g_ui_idle_hook = ui3d_poll;
}
