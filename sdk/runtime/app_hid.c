/* Buttons from the HID pad, touch and the circle pad from TouchShared (the
 * ARM11 core samples both), and on a New 3DS the C-stick and ZL / ZR from
 * their own chip, read once per hid_scan(). */
#include "app_internal.h"
#include "crash.h"
#include "touch.h"
#include "user.h"

#include <stdlib.h>

extern void os_dcache_clean_range(const void *addr, u32 len);
extern void os_dcache_clean(void);
extern void os_cache_sync(void);

/* Raw ADC units from the rest point: the dead zone and a full push, as the
 * 3D Model screen uses them. */
#define CPAD_DEAD 150
#define CPAD_FULL 1000
/* How far (of 127) the pad must go to count as a KEY_CPAD_* press. */
#define CPAD_KEY 48

static u32 g_held, g_down, g_up;
static int g_tx = -1, g_ty = -1, g_cx, g_cy, g_sx, g_sy;
static int g_touch;            /* 0 not set up yet, 1 usable, -1 not */
static bool g_touch_ignore = true; /* a touch from before the app started */
static bool g_lid_resumed;
static u32 g_last_mod_flush;

bool app_modding_allowed(void) { return true; }

static u32 pad(void) {
  u32 mod_keys = 0;
  if (app_lid_wait())
    g_lid_resumed = true;
  if (app_from_home()) {
    volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
    bool was_open = false;
    for (;;) {
      __asm__ volatile("mcr p15, 0, %0, c7, c6, 1"
                       : : "r"(&menu->menu_open) : "memory");
      if (!menu->menu_open)
        break;
      if (!was_open) {
        /* Flush dirty ARM9 data to FCRAM so ARM11 mods read up-to-date RAM. */
        os_dcache_clean();
        was_open = true;
      }
      app_sock_tick();
      delay(60000);
    }
    if (was_open) {
      /* Pick up any memory/code modifications made while the sidebar was open. */
      os_cache_sync();
    }
    __asm__ volatile("mcr p15, 0, %0, c7, c6, 1"
                     : : "r"(&menu->mod_flush_seq) : "memory");
    u32 seq = menu->mod_flush_seq;
    if (seq != g_last_mod_flush) {
      g_last_mod_flush = seq;
      os_cache_sync();
    }
    mod_keys = menu->mod_keys & 0xFFFu;
  }
  return (~REG_HID_PAD & 0xFFFu) | mod_keys;
}

/* Whatever is held as the app starts (the A that launched it) is not a new
 * press. Also tells the core's system menu what capabilities this app has. */
void app_hid_init(void) {
  g_held = pad();
  if (app_from_home()) {
    volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
    g_last_mod_flush = menu->mod_flush_seq;
    menu->app_caps = AURORA_SYSTEM_MENU_CAP_HOME | AURORA_SYSTEM_MENU_CAP_MODDING;
    os_dcache_clean_range((const void *)&menu->app_caps,
                          sizeof(menu->app_caps));
  }
}

bool app_hid_system_menu_open(void) {
  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  if (!app_from_home())
    return false;
  __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(&menu->menu_open)
                   : "memory");
  return menu->menu_open != 0;
}

/* Return to Home chosen in the core's system menu leaves through exit(), so
 * the atexit functions and the OS return stub run as they do for HOME. */
void app_hid_home_menu_poll(void) {
  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  if (g_app_leaving || !app_from_home())
    return;
  __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(&menu->menu_open)
                   : "memory");
  if (menu->menu_open)
    return; /* ARM11 is still in the menu and cannot service app teardown yet */
  __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(&menu->action)
                   : "memory");
  if (menu->action == AURORA_SYSTEM_MENU_HOME) {
    menu->action = AURORA_SYSTEM_MENU_NONE;
    os_dcache_clean_range((const void *)&menu->action, sizeof(menu->action));
    exit(0);
  }
}

static int axis(int v) {
  int a = v < 0 ? -v : v;
  if (a <= CPAD_DEAD)
    return 0;
  a = (a - CPAD_DEAD) * 127 / (CPAD_FULL - CPAD_DEAD);
  if (a > 127)
    a = 127;
  return v < 0 ? -a : a;
}

static s16 get16(const u8 *p) { return (s16)(p[0] | (p[1] << 8)); }

/* ---- The New 3DS's C-stick and ZL / ZR ------------------------------------
 * A microcontroller on the third I2C bus (0x10148000, which nothing else
 * here uses), device address 0x54, from the 3D PlayTest's cstick.c. It has
 * no registers: a read returns its report from byte 0 (GBATEK "3DS I2C
 * New3DS C-Stick and ZL/ZR Buttons"; 3dbrew "I2C Registers", device 17):
 *
 *   0     status, 0x80..0x83 (0xFF when it is not answering properly)
 *   1     buttons: ZL 0x04, ZR 0x02
 *   2, 3  X and Y, signed, 0 at rest, +X right and +Y up
 *   5, 6  X and Y at a finer resolution, about -0x7F..0x7F
 *
 * Reading past byte 0x1A can hang the chip, so only seven bytes are read.
 * The chip holds SCL low while it gets ready, which the bus waits for since
 * I2C_init() (I2C_CNTEX bit 1). Every wait is bounded. */

#define CS_BUS      0x10148000u
#define CS_READ     0x55u /* 0x54, read */
#define CS_STOP     0x01u
#define CS_START    0x02u
#define CS_ERROR    0x04u
#define CS_ACK      0x10u
#define CS_RD       0x20u
#define CS_ENABLE   0x80u
#define CS_POLLS    200000u
#define CS_GIVE_UP  120 /* failed reads in a row: about two seconds */

typedef struct {
  volatile u8 data;
  volatile u8 cnt;
  volatile u16 cntex;
  volatile u16 scl;
} CsBus;

/* -2 not asked for yet, -1 asked for, 0 none or given up, 1 reading: the
 * chip is read only once an app has asked for it, so apps that do not use
 * it do not wait on its bus. */
static int g_cs = -2;
static int g_cs_misses;

static bool cs_idle(CsBus *b) {
  for (u32 i = 0; i < CS_POLLS; i++)
    if (!(b->cnt & CS_ENABLE))
      return true;
  return false;
}

static bool cs_report(u8 *out, int n) {
  CsBus *b = (CsBus *)CS_BUS;
  if (!cs_idle(b))
    return false;
  b->data = CS_READ;
  b->cnt = CS_ENABLE | CS_START;
  if (!cs_idle(b))
    return false;
  if (!(b->cnt & CS_ACK)) {
    b->cnt = CS_ENABLE | CS_ERROR | CS_STOP;
    cs_idle(b);
    return false;
  }
  /* Each byte but the last is acknowledged, asking for the next. */
  for (int i = 0; i < n; i++) {
    b->cnt = CS_ENABLE | CS_RD | (i + 1 < n ? CS_ACK : CS_STOP);
    if (!cs_idle(b))
      return false;
    out[i] = b->data;
  }
  return true;
}

static int cs_axis(int v, int dead, int full) {
  int a = v < 0 ? -v : v;
  if (a <= dead)
    return 0;
  a = (a - dead) * 127 / (full - dead);
  if (a > 127)
    a = 127;
  return v < 0 ? -a : a;
}

/* The finer bytes unless only the plain ones moved. */
static int cs_pick(int fine, int plain) {
  int a = cs_axis(fine, 10, 96), b = cs_axis(plain, 3, 24);
  int ma = a < 0 ? -a : a, mb = b < 0 ? -b : b;
  return ma >= mb ? a : b;
}

/* KEY_ZL, KEY_ZR and the KEY_CSTICK_* bits now held. */
static u32 cs_read(void) {
  u8 r[7];
  u32 keys = 0;
  if (g_cs == -1)
    g_cs = sys_is_new3ds() ? 1 : 0;
  if (g_cs <= 0)
    return 0;
  if (!cs_report(r, 7) || r[0] == 0xFF || (r[0] & 0xFCu) != 0x80u) {
    g_sx = g_sy = 0;
    if (++g_cs_misses >= CS_GIVE_UP)
      g_cs = 0; /* a chip that holds the bus would cost every frame a wait */
    return 0;
  }
  g_cs_misses = 0;
  g_sx = cs_pick((s8)r[5], (s8)r[2]);
  g_sy = cs_pick((s8)r[6], (s8)r[3]);
  if (r[1] & 0x04u)
    keys |= KEY_ZL;
  if (r[1] & 0x02u)
    keys |= KEY_ZR;
  if (g_sx >= CPAD_KEY)
    keys |= KEY_CSTICK_RIGHT;
  if (g_sx <= -CPAD_KEY)
    keys |= KEY_CSTICK_LEFT;
  if (g_sy >= CPAD_KEY)
    keys |= KEY_CSTICK_UP;
  if (g_sy <= -CPAD_KEY)
    keys |= KEY_CSTICK_DOWN;
  return keys;
}

static void cs_want(void) {
  if (g_cs == -2) {
    g_cs = -1;
    if (app_core())
      g_held |= cs_read(); /* held as it starts: not a new press */
  }
}

void hid_cstick(int *x, int *y) {
  cs_want();
  if (x)
    *x = g_sx;
  if (y)
    *y = g_sy;
}

bool hid_cstick_present(void) {
  cs_want();
  return g_cs > 0 && g_cs_misses == 0;
}

/* The OS's calibration was in the image this app replaced, so it comes back
 * from USER.dat. */
static void touch_setup(void) {
  const u8 *d;
  TouchCal cal;

  g_touch = app_core() ? 1 : -1;
  if (g_touch < 0)
    return;
  d = app_user_dat();
  if (d && d[USER_DAT_TOUCH]) {
    cal.x_min = get16(d + USER_DAT_TOUCH + 1);
    cal.x_max = get16(d + USER_DAT_TOUCH + 3);
    cal.y_min = get16(d + USER_DAT_TOUCH + 5);
    cal.y_max = get16(d + USER_DAT_TOUCH + 7);
    touch_cal_set(&cal); /* keeps the default if these cannot be one */
  }
}

void hid_scan(void) {
  u32 cur = pad();
  int x, y;

  app_poll_home();
  crash_poll_arm11();
  if (!g_touch)
    touch_setup();
  if (g_touch > 0) {
    int now = touch_read(&x, &y, 0, 0);
    if (!now)
      g_touch_ignore = false;
    else if (g_touch_ignore)
      now = 0;
    if (now) {
      g_tx = x;
      g_ty = y;
      cur |= KEY_TOUCH;
    }
    cpad_read(&x, &y, 0, 0);
    g_cx = axis(x);
    g_cy = axis(y);
    if (g_cx >= CPAD_KEY)
      cur |= KEY_CPAD_RIGHT;
    if (g_cx <= -CPAD_KEY)
      cur |= KEY_CPAD_LEFT;
    if (g_cy >= CPAD_KEY)
      cur |= KEY_CPAD_UP;
    if (g_cy <= -CPAD_KEY)
      cur |= KEY_CPAD_DOWN;
    cur |= cs_read();
  }
  if (g_lid_resumed) {
    /* What is held as the lid opens is not a new press. */
    g_lid_resumed = false;
    g_held = cur;
  }
  g_down = cur & ~g_held;
  g_up = g_held & ~cur;
  g_held = cur;
}

uint32_t hid_keys_down(void) {
  app_hid_home_menu_poll();
  return g_down;
}
uint32_t hid_keys_held(void) {
  app_hid_home_menu_poll();
  return g_held;
}
uint32_t hid_keys_up(void) {
  app_hid_home_menu_poll();
  return g_up;
}

bool hid_touch_held(void) { return (g_held & KEY_TOUCH) != 0; }
bool hid_touch_down(void) { return (g_down & KEY_TOUCH) != 0; }
bool hid_touch_up(void) { return (g_up & KEY_TOUCH) != 0; }
int hid_touch_x(void) { return g_tx; }
int hid_touch_y(void) { return g_ty; }

bool hid_touch_in(int x, int y, int w, int h) {
  return g_tx >= 0 && touch_in(g_tx, g_ty, x, y, w, h);
}

void hid_cpad(int *x, int *y) {
  if (x)
    *x = g_cx;
  if (y)
    *y = g_cy;
}

uint32_t hid_wait(uint32_t keys) {
  while (app_loop()) {
    uint32_t k = g_down & keys;
    if (k)
      return k;
  }
  return 0;
}
