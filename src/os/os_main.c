#include "amenu.h"
#include "banner.h"
#include "camera.h"
#include "appicon.h"
#include "aurora.h"
#include "account.h"
#include "assets.h"
#include "ui3d.h"
#include "theme.h"
#include "ui.h"
#include "anim.h"
#include "model3d.h"
#include "files.h"
#include "fileops.h"
#include "fwdump.h"
#include "fileview.h"
#include "model.h"
#include "rendertest.h"
#include "screenshot.h"
#include "sdmmc.h"
#include "statusbar.h"
#include "system_menu.h"
#include "store.h"
#include "terminal.h"
#include "touchcal.h"
#include "timer.h"
#include "uisound.h"
#include "update.h"
#include "audio.h"
#include "container.h"
#include "crash.h"
#include "crash_shared.h"
#include "font.h"
#include "gpu.h"
#include "homemenu.h"
#include "i2c.h"
#include "icons.h"
#include "keyboard.h"
#include "lang.h"
#include "power.h"
#include "touch.h"
#include "user.h"
#include "wifi.h"
#include "ff.h"
#include "image.h"
#include "lid.h"

void delay(volatile u32 cycles) {
  while (cycles--)
    __asm__ volatile("nop");
}

/* Set by whichever get_keys() call waited for the lid, and kept until
 * get_keys_down() acts on it: screens also call get_keys() directly. */
static int lid_resumed;

static bool g_sd_initialized;
static bool g_sd_previous;

void sdcard_poll(void) {
  bool present = (sdmmc_read16(REG_SDSTATUS0) & TMIO_STAT0_SIGSTATE) != 0;
  if (!g_sd_initialized) {
    g_sd_previous = present;
    g_sd_initialized = true;
    return;
  }
  if (present == g_sd_previous) {
    return;
  }

  g_sd_previous = present;
  if (!present) {
    crash_with_reason(CRASH_SD_EJECT, CRASH_CPU_ARM9);
  }
}

/* HID pad bits 0..9 are A/B/Select/Start/D-pad/R/L; 10 and 11 are X and Y. */
u32 get_keys(void) {
  sdcard_poll();
  if (aurora_lid_is_closed()) {
    ui_sound_lid_closed();
    aurora_lid_wait_open();
    lid_resumed = 1;
  }
  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  return (~REG_HID_PAD & 0xFFFu) | (menu->mod_keys & 0xFFFu);
}

/* Only directions repeat while held; everything else is edge-triggered, so
 * holding A cannot relaunch an app. */
#define KEY_REPEAT_MASK (BUTTON_DUP | BUTTON_DDOWN | BUTTON_DLEFT | BUTTON_DRIGHT)
#define KEY_REPEAT_DELAY_US 350000u
#define KEY_REPEAT_RATE_US   70000u

static u32 prev_keys = 0;
static u32 prev_physical_keys = 0;
static u32 last_physical_down = 0;
static int system_menu_from_chord;
static void brightness_pull(void);
static u32 prev_cpad_dirs = 0;
static int cpad_nav_enabled = 1;
static u32 repeat_mark;
static u32 repeat_wait;

#define SCREENSHOT_KEYS (BUTTON_L | BUTTON_R)
#define CPAD_MENU_ON  420
#define CPAD_MENU_OFF 260

static u32 cpad_directions(void) {
  int x, y;
  u32 dirs = 0;

  if (!cpad_nav_enabled) {
    prev_cpad_dirs = 0;
    return 0;
  }
  if (!cpad_read(&x, &y, NULL, NULL)) {
    prev_cpad_dirs = 0;
    return 0;
  }

  if (x >= CPAD_MENU_ON ||
      ((prev_cpad_dirs & BUTTON_DRIGHT) && x >= CPAD_MENU_OFF))
    dirs |= BUTTON_DRIGHT;
  else if (x <= -CPAD_MENU_ON ||
           ((prev_cpad_dirs & BUTTON_DLEFT) && x <= -CPAD_MENU_OFF))
    dirs |= BUTTON_DLEFT;

  if (y >= CPAD_MENU_ON ||
      ((prev_cpad_dirs & BUTTON_DUP) && y >= CPAD_MENU_OFF))
    dirs |= BUTTON_DUP;
  else if (y <= -CPAD_MENU_ON ||
           ((prev_cpad_dirs & BUTTON_DDOWN) && y <= -CPAD_MENU_OFF))
    dirs |= BUTTON_DDOWN;

  prev_cpad_dirs = dirs;
  return dirs;
}

u32 get_keys_down(void) {
  crash_poll_arm11();
  u32 physical = get_keys();
  u32 cpad = cpad_directions();
  ui_sound_song_tick();
  if (lid_resumed) {
    /* What is held as the lid opens is not a new press. */
    prev_physical_keys = physical;
    prev_keys = physical | cpad;
    last_physical_down = 0;
    lid_resumed = 0;
    return 0;
  }
  if (physical & (BUTTON_DLEFT | BUTTON_DRIGHT))
    cpad &= ~(u32)(BUTTON_DLEFT | BUTTON_DRIGHT);
  if (physical & (BUTTON_DUP | BUTTON_DDOWN))
    cpad &= ~(u32)(BUTTON_DUP | BUTTON_DDOWN);
  u32 cur = physical | cpad;
  u32 physical_down = physical & ~prev_physical_keys;
  u32 down = cur & ~prev_keys;
  u32 held = cur & prev_keys & KEY_REPEAT_MASK;

  /* Every screen polls here, so screenshots are handled once. The shoulder
   * buttons are then swallowed so the screen does not act on them. */
  if ((cur & SCREENSHOT_KEYS) == SCREENSHOT_KEYS && (down & SCREENSHOT_KEYS)) {
    screenshot_take();
    down &= ~(u32)SCREENSHOT_KEYS;
  }

  if (down & KEY_REPEAT_MASK) {
    repeat_mark = timer_ticks();
    repeat_wait = KEY_REPEAT_DELAY_US;
  } else if (held && timer_calibrated() &&
             timer_us_since(repeat_mark) >= repeat_wait) {
    down |= held;
    repeat_mark = timer_ticks();
    repeat_wait = KEY_REPEAT_RATE_US;
  }

  last_physical_down = physical_down;
  prev_physical_keys = physical;
  prev_keys = cur;

  /* Every OS screen reads its input here, so the chord works on all of them.
   * Not while the core runs a Wi-Fi command: the menu's presents and pop-up
   * need the core. */
  {
    const u32 chord = BUTTON_L | BUTTON_DDOWN | BUTTON_SELECT;
    if (!system_menu_from_chord && !wifi_direct_active() &&
        (physical & chord) == chord && (physical_down & chord)) {
      system_menu_from_chord = 1;
      home_system_menu();
      system_menu_from_chord = 0;
      brightness_pull();
      down &= ~chord;
    }
  }
  if (home_navigation_requested())
    down = BUTTON_B;
  return down;
}

u32 get_keys_physical_down(void) { return last_physical_down; }

void set_cpad_nav_enabled(int enabled) {
  cpad_nav_enabled = enabled != 0;
  prev_cpad_dirs = 0;
}

static u32 str_len(const char *s) {
  u32 n = 0;
  while (*s++)
    n++;
  return n;
}

static int g_accent_idx = 0;
static u8 g_brightness = 3;
#define BR_LEVELS 5
static const char *const br_labels[BR_LEVELS] = {"1 / 5", "2 / 5", "3 / 5",
                                                 "4 / 5", "5 / 5"};

static UserConfig g_cfg;
static int g_brightness_unsaved;

/* The level also goes to the shared block, where the Aurora Menu reads and
 * changes it. */
static void brightness_to(u8 level) {
  g_brightness = level;
  aurora_system_menu_shared()->brightness = level;
  audio_set_brightness(level);
}

/* The Aurora Menu changed the level: keep it like Settings would. It is saved
 * from the Home Menu's loop, since a screen underneath may hold the card. */
static void brightness_pull(void) {
  u32 level = aurora_system_menu_shared()->brightness;
  if (level <= 4u && level != g_brightness) {
    g_brightness = (u8)level;
    g_cfg.brightness = (u8)level;
    g_brightness_unsaved = 1;
  }
}


enum { ACT_LAUNCH, ACT_MUSIC, ACT_FILES, ACT_CUBE, ACT_STORE, ACT_CAMERA };

/* A long name is cut for display, but the path always holds all of it. C apps
 * go in their own folder (sdk/). */
#define APPS_DIR     "Aurora/Apps"
#define C_APPS_DIR   AURORA_C_APPS_DIR
#define MAX_APPS     160
#define APP_NAME_MAX 64
#define APP_PATH_MAX (sizeof(C_APPS_DIR) + FF_LFN_BUF + 1)
static char app_name[MAX_APPS][APP_NAME_MAX]; /* file name minus ".bin" */
static char app_path[MAX_APPS][APP_PATH_MAX]; /* "Aurora/Apps/Name.bin" */
static unsigned char app_icon[MAX_APPS][ICON_SIZE * ICON_ROW_BYTES];
static int  app_has_icon[MAX_APPS];
static u16 app_color_icon[MAX_APPS][1024];
static u8 app_color_valid[MAX_APPS], app_color_anim[MAX_APPS];
static u32 app_banner[MAX_APPS];
static char app_kind[MAX_APPS]; /* aurora_magic_kind(): 'C' for a C app */
static int  app_count;

/* The SD apps, then the built-in screens. */
static HomeApp home_apps[MAX_APPS];
static int home_count;

/* Relocatable app hand-off + return stubs (src/os/os_launch.s), and the end of
 * the OS's loadable image (src/os/os.ld) for the return snapshot. */
extern const unsigned char os_launch_stub[];
extern const unsigned char os_launch_stub_end[];
extern const unsigned char os_return_stub[];
extern const unsigned char os_return_stub_end[];
extern const unsigned char _os_image_end[];
extern void os_cache_sync(void);

/* Does not present. */
static void hm_status_bar(void) { status_bar_draw(); }

/* Does not present. */
static void hm_top_static(void) {
  ui_wallpaper(VRAM_TOP_LA, TOP_SCREEN_WIDTH, TOP_SCREEN_HEIGHT,
               TOP_SCREEN_HEIGHT);
  hm_status_bar();
}

/* Slides a screen in, and slides back to the caller, which then redraws. */
static void open_screen(void (*screen)(void)) {
  anim_transition(ANIM_PUSH, ANIM_BOTH);
  screen();
  anim_transition(ANIM_POP, ANIM_BOTH);
}

/* A message card over whatever the bottom screen shows, until A, B or a tap. */
static void notice(const char *title, const char *subtitle) {
  ui_dialog(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
            BOT_SCREEN_HEIGHT, title, subtitle, g_accent, 1);
  screen_present_bottom();
  for (;;) {
    u32 k = get_keys_down();
    int tx, ty;
    if ((k & (BUTTON_A | BUTTON_B)) || touch_tap(&tx, &ty)) {
      ui_sound_close(k);
      break;
    }
    ui_idle();
  }
  anim_transition(ANIM_FADE, ANIM_BOT);
}

/* Shared with os_setup.c, so a saved index means the same everywhere. */
#define accent_presets aurora_accent_presets
#define accent_names   aurora_accent_names
#define ACCENT_COUNT   AURORA_ACCENT_COUNT

static void settings_header(u32 asset, const unsigned char *icon,
                            const char *title, Color icon_color);

static int theme_id_eq(const char *a, const char *b) {
  while (*a && *a == *b) { a++; b++; }
  return *a == *b;
}

static u32 col_rgb24(Color c) {
  return ((u32)c.r << 16) | ((u32)c.g << 8) | c.b;
}

static void theme_sync_menu_accent(void) {
  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  menu->accent_rgb    = col_rgb24(g_accent);
  menu->panel_top_rgb = col_rgb24(g_theme.panel_top);
  menu->panel_bot_rgb = col_rgb24(g_theme.panel_bot);
  menu->slot_top_rgb  = col_rgb24(g_theme.slot_top);
  menu->slot_bot_rgb  = col_rgb24(g_theme.slot_bot);
  menu->text_rgb      = col_rgb24(g_theme.text);
  menu->text_dim_rgb  = col_rgb24(g_theme.text_dim);
  os_cache_sync();
}

static void theme_caps_text(char *out, u32 caps) {
  char *p = out;
  const char *tags[5] = {"TOP", "BOT", "BGM", "SFX", "COL"};
  u32 bits[5] = {THEME_CAP_TOP_IMG, THEME_CAP_BOT_IMG, THEME_CAP_BGM,
                 THEME_CAP_SFX, THEME_CAP_COLORS};
  int first = 1;
  for (int i = 0; i < 5; i++) {
    if (caps & bits[i]) {
      if (!first) *p++ = ' ';
      first = 0;
      const char *t = tags[i];
      while (*t) *p++ = *t++;
    }
  }
  *p = '\0';
}

static void theme_screen(void) {
  static ThemeEntry entries[THEME_MAX];
  int count = theme_scan_entries(entries, THEME_MAX);
  int sel = 0, dirty = 1;
  for (int i = 0; i < count; i++) {
    if ((!g_theme.id[0] && !entries[i].id[0]) ||
        (g_theme.id[0] && theme_id_eq(g_theme.id, entries[i].id))) {
      sel = i;
      break;
    }
  }
  settings_header(ASSET_ICON_DISPLAY_64, icon_brightness_bits, L(STR_THEME), g_accent);
  while (1) {
    u32 k = get_keys_down();
    int tx, ty, activate = 0, top = sel >= 4 ? sel - 3 : 0;
    if (dirty) {
      dirty = 0;
      ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
                   BOT_SCREEN_HEIGHT);
      if (count == 1) {
        ui_text_mid(VRAM_BOT_A, BOT_SCREEN_WIDTH / 2, 66, BOT_SCREEN_HEIGHT,
                    L(STR_NO_THEMES), COLOR_HM_TEXT2, COLOR_HM_BG_BOT,
                    &ui_font);
      } else {
        for (int r = 0; r < 4 && top + r < count; r++) {
          int i = top + r, y = 10 + r * 48;
          Color bg = i == sel ? g_accent : COLOR_PANEL_BOT;
          Color sub = i == sel ? COLOR_WHITE : COLOR_HM_TEXT2;
          char meta[64];
          draw_filled_round_rect(VRAM_BOT_A, 10, y, BOT_SCREEN_WIDTH - 20, 42,
                                 7, BOT_SCREEN_HEIGHT, bg);
          ui_text_fit(VRAM_BOT_A, 20, y + 6, BOT_SCREEN_HEIGHT,
                      entries[i].title, BOT_SCREEN_WIDTH - 40,
                      COLOR_WHITE, bg, &ui_bold);
          theme_caps_text(meta, entries[i].caps);
          if (!meta[0]) {
            const char *a = entries[i].author[0] ? entries[i].author : "Default";
            int n = 0;
            while (a[n] && n < 63) { meta[n] = a[n]; n++; }
            meta[n] = '\0';
          }
          ui_text_fit(VRAM_BOT_A, 20, y + 24, BOT_SCREEN_HEIGHT,
                      meta, BOT_SCREEN_WIDTH - 40, sub, bg, &ui_small);
        }
      }
      ui_text_mid(VRAM_BOT_A, BOT_SCREEN_WIDTH / 2, BOT_SCREEN_HEIGHT - 21,
                  BOT_SCREEN_HEIGHT, L(STR_THEME_HINT), COLOR_HM_TEXT2,
                  COLOR_HM_BG_BOT, &ui_small);
      screen_present_bottom();
    }
    if ((k & BUTTON_DUP) && sel > 0) {
      sel--;
      dirty = 1;
      ui_sound_move();
    }
    if ((k & BUTTON_DDOWN) && sel + 1 < count) {
      sel++;
      dirty = 1;
      ui_sound_move();
    }
    if (touch_tap(&tx, &ty) && count > 1) {
      int row = (ty - 10) / 48;
      if (ty >= 10 && row >= 0 && row < 4 && top + row < count) {
        sel = top + row;
        activate = 1;
        dirty = 1;
      }
    }
    if ((k & BUTTON_A) || activate) {
      ui_sound_select();
      if (theme_select(entries[sel].id, aurora_accent_presets[g_cfg.accent])) {
        theme_sync_menu_accent();
        return;
      }
      notice(L(STR_THEME_FAILED), entries[sel].title);
      dirty = 1;
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      return;
    }
    ui_idle();
  }
}

static void settings_header(u32 asset, const unsigned char *icon,
                            const char *title, Color icon_color) {
  hm_top_static();
  ui_icon(VRAM_TOP_LA, (TOP_SCREEN_WIDTH - 96) / 2, 44, 96, TOP_SCREEN_HEIGHT,
          asset, icon, icon_color);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 148, TOP_SCREEN_HEIGHT, title,
              COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  screen_present_top();
}

typedef enum {
  SET_WIFI = 0,
  SET_ACCOUNT,
  SET_ACCENT,
  SET_THEME,
  SET_CLOCK,
  SET_BRIGHTNESS,
  SET_FULL_POWER,
  SET_CAMERA,
  SET_AUTOBOOT,
  SET_STARTUP_SOUND,
  SET_HOME_MUSIC,
  SET_SHOP_MUSIC,
  SET_SYSTEM_MUSIC,
  SET_MENU_SOUNDS,
  SET_3D_TRACK,
  SET_3D_CENTRE,
  SET_3D_DIR,
  SET_TOUCHCAL,
  SET_WIFITEST,
  SET_GPUTEST,
  SET_MODELTEST,
  SET_CLEAR_CACHE,
  SET_UPDATE,
  SET_ABOUT,
  SET_CRASH,
  SET_RESET,
  SET_COUNT
} SettingId;

#define ROW_X    12
#define ROW_W    (BOT_SCREEN_WIDTH - 24)
#define ROW_H    34
#define ROW_STEP 42
#define ROW_Y0   8
#define SET_VISIBLE 5

/* The network Settings > Wi-Fi keeps (SD:/Aurora/wifi/network.txt). */
#define WIFI_PASS_MAX 64 /* WPA2: 8 to 63 characters, and the NUL */
static char wifi_saved_ssid[33];
static char wifi_saved_pass[WIFI_PASS_MAX];
static void wifi_saved_load(void);

/* icon == NULL draws the accent swatch instead. */
static void settings_content(int id, u32 *asset, const unsigned char **icon,
                             const char **name, const char **value) {
  static char ssid[40];
  *asset = UI_NO_ASSET;
  switch (id) {
    case SET_WIFI:
      *asset = ASSET_ICON_WIFI_32;
      *icon = icon_wifi_bits; *name = L(STR_WIFI); *value = L(STR_OFF);
      if (wifi_saved_ssid[0]) {
        ui_fit(ssid, sizeof(ssid), &ui_font, wifi_saved_ssid, ROW_W - 150);
        *value = ssid;
      }
      break;
    case SET_ACCOUNT:
      *asset = ASSET_ICON_USER_32;
      *icon = 0; *name = L(STR_AC_TITLE); *value = L(STR_AC_NOT_LINKED);
      if (account_linked()) {
        ui_fit(ssid, sizeof(ssid), &ui_font,
               account_name()[0] ? account_name() : "?", ROW_W - 190);
        *value = ssid;
      }
      break;
    case SET_ACCENT:
      *icon = NULL; *name = L(STR_ACCENT_COLOR);
      *value = accent_names[g_accent_idx]; break;
    case SET_THEME:
      *asset = ASSET_ICON_DISPLAY_32;
      *icon = icon_brightness_bits; *name = L(STR_THEME);
      if (g_theme.id[0]) {
        ui_fit(ssid, sizeof(ssid), &ui_font, g_theme.title, ROW_W - 155);
        *value = ssid;
      } else {
        *value = "Aurora";
      }
      break;
    case SET_CLOCK: {
      static char now_text[8];
      RtcTime t;
      *icon = NULL; *name = L(STR_CLOCK); *value = "--:--";
      if (rtc_read(&t)) {
        rtc_format_time(&t, now_text);
        *value = now_text;
      }
      break;
    }
    case SET_BRIGHTNESS:
      *asset = ASSET_ICON_DISPLAY_32;
      *icon = icon_brightness_bits; *name = L(STR_BRIGHTNESS);
      *value = br_labels[g_brightness < BR_LEVELS ? g_brightness : 3]; break;
    case SET_FULL_POWER:
      *asset = ASSET_ICON_CPU_32;
      *icon = icon_boot_bits; *name = L(STR_FULL_POWER);
      *value = !aurora_is_new3ds() ? "---" : L(g_cfg.power_off ? STR_OFF : STR_ON);
      break;
    case SET_CAMERA:
      *asset = ASSET_APP_CAMERA_32;
      *icon = icon_camera_bits; *name = "Camera";
      *value = L(g_cfg.camera_on ? STR_ON : STR_OFF);
      break;
    case SET_AUTOBOOT:
      *asset = ASSET_ICON_FILE_AURORA_32;
      *icon = icon_boot_bits; *name = "Autoboot";
      *value = L(g_cfg.autoboot ? STR_ON : STR_OFF);
      break;
    case SET_STARTUP_SOUND: {
      int off = g_cfg.sound_off & USER_SOUND_STARTUP_OFF;
      *asset = off ? ASSET_ICON_VOLUME_MUTE_32 : ASSET_ICON_VOLUME_HIGH_32;
      *icon = icon_music_bits; *name = L(STR_STARTUP_SOUND);
      *value = L(off ? STR_OFF : STR_ON); break;
    }
    case SET_HOME_MUSIC:
      *asset = ASSET_ICON_MUSIC_32;
      *icon = icon_music_bits; *name = L(STR_HOME_MUSIC);
      *value = L((g_cfg.sound_off & USER_SOUND_HOME_OFF) ? STR_OFF : STR_ON);
      break;
    case SET_SHOP_MUSIC:
      *asset = ASSET_ICON_MUSIC_32;
      *icon = icon_music_bits; *name = L(STR_SHOP_MUSIC);
      *value = L((g_cfg.sound_off & USER_SOUND_SHOP_OFF) ? STR_OFF : STR_ON);
      break;
    case SET_SYSTEM_MUSIC:
      *asset = ASSET_ICON_MUSIC_32;
      *icon = icon_music_bits; *name = L(STR_SYSTEM_MUSIC);
      *value = L((g_cfg.sound_off & USER_SOUND_SYSTEM_OFF) ? STR_OFF : STR_ON);
      break;
    case SET_MENU_SOUNDS: {
      int off = g_cfg.sound_off & USER_SOUND_MENU_OFF;
      *asset = off ? ASSET_ICON_VOLUME_MUTE_32 : ASSET_ICON_VOLUME_LOW_32;
      *icon = icon_music_bits; *name = L(STR_MENU_SOUNDS);
      *value = L(off ? STR_OFF : STR_ON); break;
    }
    case SET_3D_TRACK:
      *asset = ASSET_ICON_CUBE_32;
      *icon = icon_cube_bits; *name = L(STR_HEAD_TRACKING);
      *value = !ui3d_new3ds() ? "---"
               : L((g_cfg.screen3d & UI3D_CFG_NO_TRACK) ? STR_OFF : STR_ON);
      break;
    case SET_3D_CENTRE: {
      static char num[4];
      int c = ui3d_barrier_centre();
      *asset = ASSET_ICON_CUBE_32;
      *icon = icon_cube_bits; *name = L(STR_3D_CENTRE);
      num[0] = (char)(c >= 10 ? '1' : '0' + c);
      num[1] = c >= 10 ? (char)('0' + c - 10) : 0;
      num[2] = 0;
      *value = ui3d_new3ds() ? num : "---";
      break;
    }
    case SET_3D_DIR:
      *asset = ASSET_ICON_CUBE_32;
      *icon = icon_cube_bits; *name = L(STR_TRACK_DIR);
      *value = !ui3d_new3ds() ? "---"
               : L((g_cfg.screen3d & UI3D_CFG_REVERSE) ? STR_REVERSED
                                                         : STR_NORMAL);
      break;
    case SET_TOUCHCAL:
      *asset = ASSET_ICON_CONSOLE_32;
      *icon = icon_boot_bits; *name = L(STR_TOUCH_CAL);
      *value = touch_cal_is_default() ? L(STR_DEFAULT) : L(STR_CUSTOM); break;
    case SET_WIFITEST:
      *asset = ASSET_ICON_GLOBE_32;
      *icon = icon_wifi_bits; *name = L(STR_WIFI_TEST); *value = ""; break;
    case SET_GPUTEST:
      *asset = ASSET_ICON_MONITOR_32;
      *icon = icon_boot_bits; *name = L(STR_GPU_TEST);
      *value = gpu_alive() ? "Ready" : "---"; break;
    case SET_MODELTEST:
      *asset = ASSET_ICON_CUBE_32;
      *icon = icon_cube_bits; *name = "3D Model Test";
      *value = ""; break;
    case SET_CLEAR_CACHE:
      *asset = ASSET_ICON_SETTINGS_32;
      *icon = icon_settings_bits; *name = "Clear Cache";
      *value = ""; break;
    case SET_UPDATE:
      *asset = ASSET_ICON_FILE_AURORA_32;
      *icon = icon_boot_bits; *name = "System Update";
      *value = ""; break;
    case SET_ABOUT:
      *asset = ASSET_ICON_INFO_32;
      *icon = icon_settings_bits; *name = L(STR_ABOUT); *value = AURORA_VERSION; break;
    case SET_RESET:
      *asset = ASSET_ICON_SETTINGS_32;
      *icon = icon_power_bits; *name = L(STR_RESET); *value = ""; break;
    default: /* SET_CRASH */
      *asset = ASSET_ICON_REPORT_32;
      *icon = icon_power_bits; *name = L(STR_DEBUG_CRASH); *value = ""; break;
  }
}

static char *hm_str_copy(char *dst, const char *src);

/* A clock face of radius r centred on (cx, cy), hands at ten past two. */
static void clock_glyph(volatile u8 *fb, int cx, int cy, int r, int sh) {
  draw_round_ring(fb, cx - r, cy - r, 2 * r, 2 * r, r, r > 16 ? 4 : 2, sh,
                  COLOR_WHITE);
  draw_filled_round_rect(fb, cx - 1, cy - r * 6 / 10, 3, r * 6 / 10 + 1, 1, sh,
                         COLOR_WHITE);
  draw_filled_round_rect(fb, cx - 1, cy - 1, r * 7 / 10, 3, 1, sh,
                         COLOR_WHITE);
}

/* Settings > Clock: Aurora's offset from the RTC, which stays as it is. */
#define CK_BOX_W 96
#define CK_BOX_H 64
#define CK_GAP   28
#define CK_BOX_Y 72
#define CK_BOX_X(i) ((BOT_SCREEN_WIDTH - 2 * CK_BOX_W - CK_GAP) / 2 + \
                     (i) * (CK_BOX_W + CK_GAP))

static AnimVal ck_ring;

static void clock_top(void) {
  char tb[8], db[16];
  RtcTime t;
  if (rtc_read(&t)) {
    rtc_format_time(&t, tb);
    rtc_format_date(&t, db);
  } else {
    hm_str_copy(tb, "--:--");
    db[0] = 0;
  }
  hm_top_static();
  clock_glyph(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 78, 34, TOP_SCREEN_HEIGHT);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 124, TOP_SCREEN_HEIGHT, tb,
              COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 152, TOP_SCREEN_HEIGHT, db,
              COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_font);
  ui_text_mid_fit(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 196, TOP_SCREEN_HEIGHT,
                  L(STR_CLOCK_HINT), TOP_SCREEN_WIDTH - 24, COLOR_HM_TEXT2,
                  COLOR_HM_BG_BOT, &ui_small);
  screen_present_top();
}

static void clock_bottom(void) {
  RtcTime t;
  int have = rtc_read(&t);
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  for (int i = 0; i < 2; i++) {
    char v[4] = {'-', '-', 0, 0};
    int x = CK_BOX_X(i), n = i ? t.min : t.hour;
    if (have) {
      v[0] = (char)('0' + n / 10);
      v[1] = (char)('0' + n % 10);
    }
    ui_text_mid(VRAM_BOT_A, x + CK_BOX_W / 2, CK_BOX_Y - 24, BOT_SCREEN_HEIGHT,
                L(i ? STR_MINUTE : STR_HOUR), COLOR_HM_TEXT2, COLOR_HM_BG_TOP,
                &ui_small);
    draw_gradient_round_rect(VRAM_BOT_A, x, CK_BOX_Y, CK_BOX_W, CK_BOX_H, 12,
                             BOT_SCREEN_HEIGHT, COLOR_HM_SLOT_TOP,
                             COLOR_HM_SLOT_BOT);
    ui_text_mid(VRAM_BOT_A, x + CK_BOX_W / 2,
                CK_BOX_Y + (CK_BOX_H - ui_th(&ui_title)) / 2,
                BOT_SCREEN_HEIGHT, v, COLOR_WHITE, COLOR_HM_SLOT, &ui_title);
  }
  draw_round_ring(VRAM_BOT_A, anim_px(&ck_ring), CK_BOX_Y - 3, CK_BOX_W + 6,
                  CK_BOX_H + 6, 15, 4, BOT_SCREEN_HEIGHT, g_accent);
  ui_text_mid_fit(VRAM_BOT_A, BOT_SCREEN_WIDTH / 2, BOT_SCREEN_HEIGHT - 26,
                  BOT_SCREEN_HEIGHT, L(STR_CLOCK_KEYS), BOT_SCREEN_WIDTH - 16,
                  COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_small);
  screen_present_bottom();
}

/* Up and Down move the focused box; the change shows at once and is kept
 * with A. Offsets wrap to between UTC-12 and UTC+14 worth of shift. */
static void clock_screen(void) {
  int focus = 0, off = g_rtc_offset, kept = g_rtc_offset, tick = 0, last = -1;
  u32 frame_at = 0;
  ck_ring.bounce = 1;
  anim_jump(&ck_ring, CK_BOX_X(0) - 3);
  clock_top();
  clock_bottom();
  for (;;) {
    u32 k = get_keys_down();
    int redraw = 0, tx, ty;
    RtcTime t;

    if (k & (BUTTON_DLEFT | BUTTON_DRIGHT)) {
      focus = !focus;
      anim_to(&ck_ring, CK_BOX_X(focus) - 3);
      redraw = 1;
    }
    if (k & BUTTON_DUP) {
      off += focus ? 1 : 60;
      redraw = 2;
    }
    if (k & BUTTON_DDOWN) {
      off -= focus ? 1 : 60;
      redraw = 2;
    }
    if (redraw)
      ui_sound_move();
    if (touch_tap(&tx, &ty))
      for (int i = 0; i < 2; i++)
        if (touch_in(tx, ty, CK_BOX_X(i), CK_BOX_Y, CK_BOX_W, CK_BOX_H)) {
          if (focus != i)
            anim_to(&ck_ring, CK_BOX_X(i) - 3);
          focus = i;
          off += (ty < CK_BOX_Y + CK_BOX_H / 2 ? 1 : -1) * (i ? 1 : 60);
          redraw = 2;
          ui_sound_select();
        }
    if (k & BUTTON_X) {
      off = 0;
      redraw = 2;
      ui_sound_move();
    }
    if (off >= 14 * 60)
      off -= 24 * 60;
    if (off < -12 * 60)
      off += 24 * 60;
    if (k & BUTTON_A) {
      ui_sound_select();
      g_rtc_offset = off;
      g_cfg.clock_offset = (s16)off;
      user_config_save(&g_cfg);
      return;
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      g_rtc_offset = kept;
      return;
    }
    if (redraw == 2)
      g_rtc_offset = off;
    if (++tick >= 96) { /* the minute turning over */
      tick = 0;
      if (rtc_read(&t) && t.min != last) {
        last = t.min;
        redraw = 2;
      }
    }
    if (redraw == 2)
      clock_top();
    if (redraw && !anim_moving(&ck_ring))
      clock_bottom();
    int ms = anim_frame(&frame_at);
    if (ms && anim_step(&ck_ring, ms))
      clock_bottom();
    ui_idle();
  }
}

static char *snd_cpy(char *dst, const char *src);
static void snd_u32(char *out, u32 v);

/* Settings > Brightness: five bars, each step shown at once on both
 * screens; A keeps the level, B puts the old one back. */
#define BR_BAR_W    40
#define BR_GAP      12
#define BR_BASE     150 /* bottom edge of every bar */
#define BR_BAR_H(i) (36 + (i) * 18)
#define BR_X(i) ((BOT_SCREEN_WIDTH - BR_LEVELS * BR_BAR_W -                   \
                  (BR_LEVELS - 1) * BR_GAP) / 2 + (i) * (BR_BAR_W + BR_GAP))

static void bright_top(int level) {
  char line[48], num[12], *p = line;
  hm_top_static();
  ui_icon(VRAM_TOP_LA, (TOP_SCREEN_WIDTH - 96) / 2, 30, 96, TOP_SCREEN_HEIGHT,
          ASSET_ICON_DISPLAY_64, icon_brightness_bits, COLOR_WHITE);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 130, TOP_SCREEN_HEIGHT,
              L(STR_BRIGHTNESS), COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 166, TOP_SCREEN_HEIGHT,
              br_labels[level], COLOR_WHITE, COLOR_HM_BG_BOT, &ui_font);
  ui_text_mid_fit(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 194, TOP_SCREEN_HEIGHT,
                  L(STR_BRIGHT_HINT), TOP_SCREEN_WIDTH - 24, COLOR_HM_TEXT2,
                  COLOR_HM_BG_BOT, &ui_small);
  /* What the core read back from the LCD registers after the last change,
   * so a level that does not show on the panel can be told from one that
   * never reached it. */
  if (audio_alive()) {
    p = snd_cpy(p, "Backlight PWM ");
    snd_u32(num, audio_diag(5) & 0x3FFu);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " / ");
    snd_u32(num, audio_diag(7) & 0x3FFu);
    p = snd_cpy(p, num);
    if (audio_diag(4) & 1u)
      snd_cpy(p, ", ABL on");
    ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 214, TOP_SCREEN_HEIGHT,
                line, COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_small);
  }
  screen_present_top();
}

static void bright_bottom(int level) {
  volatile u8 *fb = VRAM_BOT_A;
  ui_wallpaper(fb, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT, BOT_SCREEN_HEIGHT);
  for (int i = 0; i < BR_LEVELS; i++) {
    int h = BR_BAR_H(i), x = BR_X(i), y = BR_BASE - h;
    if (i <= level)
      draw_filled_round_rect(fb, x, y, BR_BAR_W, h, 10, BOT_SCREEN_HEIGHT,
                             g_accent);
    else
      draw_gradient_round_rect(fb, x, y, BR_BAR_W, h, 10, BOT_SCREEN_HEIGHT,
                               COLOR_HM_SLOT_TOP, COLOR_HM_SLOT_BOT);
    if (i == level)
      draw_round_ring(fb, x - 3, y - 3, BR_BAR_W + 6, h + 6, 13, 4,
                      BOT_SCREEN_HEIGHT, COLOR_WHITE);
  }
  ui_text_mid(fb, BOT_SCREEN_WIDTH / 2, BR_BASE + 16, BOT_SCREEN_HEIGHT,
              br_labels[level], COLOR_WHITE, COLOR_HM_BG_BOT, &ui_bold);
  ui_text_mid_fit(fb, BOT_SCREEN_WIDTH / 2, BOT_SCREEN_HEIGHT - 26,
                  BOT_SCREEN_HEIGHT, L(STR_BRIGHT_KEYS), BOT_SCREEN_WIDTH - 16,
                  COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_small);
  screen_present_bottom();
}

static void bright_set(int level) {
  brightness_to((u8)level);
  bright_top(level);
  bright_bottom(level);
}

static void brightness_screen(void) {
  int level = g_brightness < BR_LEVELS ? g_brightness : 3;
  int kept = level;
  bright_top(level);
  bright_bottom(level);
  for (;;) {
    u32 k = get_keys_down();
    int next = level, tx, ty, tapped = 0;
    if ((k & (BUTTON_DLEFT | BUTTON_DDOWN)) && level > 0)
      next = level - 1;
    if ((k & (BUTTON_DRIGHT | BUTTON_DUP)) && level < BR_LEVELS - 1)
      next = level + 1;
    if (touch_tap(&tx, &ty))
      for (int i = 0; i < BR_LEVELS; i++)
        if (touch_in(tx, ty, BR_X(i) - BR_GAP / 2, BR_BASE - BR_BAR_H(4) - 8,
                     BR_BAR_W + BR_GAP, BR_BAR_H(4) + 16)) {
          next = i;
          tapped = 1;
        }
    if (tapped)
      ui_sound_select();
    else if (next != level)
      ui_sound_move();
    if (next != level) {
      level = next;
      bright_set(level);
    }
    if (k & BUTTON_A) {
      ui_sound_select();
      g_cfg.brightness = (u8)level;
      user_config_save(&g_cfg);
      return;
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      if (level != kept)
        brightness_to((u8)kept);
      return;
    }
    ui_idle();
  }
}

static AnimList set_list = {.count = 1, .visible = SET_VISIBLE,
                            .step = ROW_STEP};

/* Settings is grouped like the 3DS's System Settings: the first screen has
 * the Aurora Account row, four group tiles and Close, and each group is a
 * list of the rows below. */
typedef struct {
  StringId title;
  u32 asset32, asset64;
  const unsigned char *icon;
  const u8 *ids;
  u8 n;
} SetGroup;

static const u8 grp_internet[] = {SET_WIFI, SET_WIFITEST};
static const u8 grp_display[] = {SET_THEME,         SET_ACCENT,
                                 SET_BRIGHTNESS,    SET_3D_TRACK,
                                 SET_3D_CENTRE,     SET_3D_DIR,
                                 SET_STARTUP_SOUND, SET_HOME_MUSIC,
                                 SET_SHOP_MUSIC,    SET_SYSTEM_MUSIC,
                                 SET_MENU_SOUNDS};
static const u8 grp_data[] = {SET_CLEAR_CACHE, SET_RESET};
static const u8 grp_other[] = {SET_CLOCK,   SET_FULL_POWER, SET_CAMERA,
                               SET_AUTOBOOT, SET_TOUCHCAL,  SET_UPDATE,
                               SET_ABOUT,   SET_MODELTEST,  SET_GPUTEST,
                               SET_CRASH};

#define SET_GROUPS 4
static const SetGroup set_groups[SET_GROUPS] = {
    {STR_GRP_INTERNET, ASSET_ICON_GLOBE_32, ASSET_ICON_GLOBE_64,
     icon_wifi_bits, grp_internet, sizeof(grp_internet)},
    {STR_GRP_DISPLAY, ASSET_ICON_DISPLAY_32, ASSET_ICON_DISPLAY_64,
     icon_brightness_bits, grp_display, sizeof(grp_display)},
    {STR_GRP_DATA, ASSET_ICON_FOLDER_32, ASSET_ICON_FOLDER_64,
     icon_settings_bits, grp_data, sizeof(grp_data)},
    {STR_GRP_OTHER, ASSET_ICON_WRENCH_32, ASSET_ICON_WRENCH_64,
     icon_settings_bits, grp_other, sizeof(grp_other)},
};

/* The group whose list is open, and the row that is chosen in it. */
static const u8 *set_ids = grp_internet;
static int set_n = sizeof(grp_internet);
static int set_cur;

static void settings_row(int y, int id) {
  const unsigned char *icon;
  const char *name, *value;
  u32 asset;
  settings_content(id, &asset, &icon, &name, &value);

  draw_gradient_round_rect(VRAM_BOT_A, ROW_X, y, ROW_W, ROW_H, 8,
                           BOT_SCREEN_HEIGHT, COLOR_HM_SLOT_TOP,
                           COLOR_HM_SLOT_BOT);
  if (id == SET_CLOCK)
    clock_glyph(VRAM_BOT_A, ROW_X + 6 + ROW_H / 2, y + ROW_H / 2, 9,
                BOT_SCREEN_HEIGHT);
  else if (icon || asset != UI_NO_ASSET)
    ui_icon(VRAM_BOT_A, ROW_X + 6, y, ROW_H, BOT_SCREEN_HEIGHT, asset, icon,
            COLOR_WHITE);
  else
    draw_filled_round_rect(VRAM_BOT_A, ROW_X + 11, y + 9, 16, 16, 4,
                           BOT_SCREEN_HEIGHT, g_accent);
  ui_text(VRAM_BOT_A, ROW_X + 44, y + (ROW_H - ui_th(&ui_font)) / 2,
          BOT_SCREEN_HEIGHT, name, COLOR_WHITE, COLOR_HM_SLOT, &ui_font);
  if (value && value[0])
    ui_text(VRAM_BOT_A, ROW_X + ROW_W - 26 - ui_tw(&ui_font, value),
            y + (ROW_H - ui_th(&ui_font)) / 2, BOT_SCREEN_HEIGHT, value,
            COLOR_HM_TEXT2, COLOR_HM_SLOT, &ui_font);
  ui_text(VRAM_BOT_A, ROW_X + ROW_W - 12, y + (ROW_H - ui_th(&ui_font)) / 2,
          BOT_SCREEN_HEIGHT, ">", COLOR_HM_TEXT2, COLOR_HM_SLOT, &ui_font);
}

/* The list where its animation has it. */
static void settings_paint(void) {
  int scroll = anim_px(&set_list.scroll);

  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  for (int i = 0; i < set_n; i++) {
    int y = ROW_Y0 + i * ROW_STEP - scroll;
    if (y + ROW_H > 0 && y < BOT_SCREEN_HEIGHT)
      settings_row(y, set_ids[i]);
  }
  draw_round_ring(VRAM_BOT_A, ROW_X - 3,
                  ROW_Y0 + anim_px(&set_list.ring) - scroll - 3, ROW_W + 6,
                  ROW_H + 6, 11, 4, BOT_SCREEN_HEIGHT, g_accent);
  screen_present_bottom();
}

/* `sel` is a row of the open group, not a SettingId. */
static void settings_draw(int sel) {
  set_cur = sel;
  anim_list_jump(&set_list, sel);
  settings_paint();
}

static int is_sound_row(int id) {
  return id == SET_STARTUP_SOUND || id == SET_HOME_MUSIC ||
         id == SET_SHOP_MUSIC || id == SET_SYSTEM_MUSIC ||
         id == SET_MENU_SOUNDS;
}

/* The sound rows switch in place, with A, a tap, Left or Right. The click
 * comes after the switch, so turning menu sounds on is heard and turning them
 * off is not. */
static void sound_toggle(int id) {
  g_cfg.sound_off ^= id == SET_STARTUP_SOUND ? USER_SOUND_STARTUP_OFF
                     : id == SET_HOME_MUSIC  ? USER_SOUND_HOME_OFF
                     : id == SET_SHOP_MUSIC  ? USER_SOUND_SHOP_OFF
                     : id == SET_SYSTEM_MUSIC ? USER_SOUND_SYSTEM_OFF
                                              : USER_SOUND_MENU_OFF;
  ui_sound_config(g_cfg.sound_off);
  ui_sound_select();
  user_config_save(&g_cfg);
  if (id == SET_SYSTEM_MUSIC)
    ui_sound_song_start(UI_SONG_SETTINGS, 0);
  settings_draw(set_cur);
}

/* New models only: 804 MHz with the L2 cache, or the 268 MHz of an Old 3DS. */
static void full_power_toggle(void) {
  if (!aurora_is_new3ds())
    return;
  g_cfg.power_off ^= 1u;
  if (g_cfg.power_off)
    aurora_n3ds_standard();
  else
    aurora_n3ds_hardware();
  ui_sound_select();
  user_config_save(&g_cfg);
  settings_draw(set_cur);
}

/* Permission allowing C SDK apps to access the camera (default OFF). */
static void camera_perm_toggle(void) {
  g_cfg.camera_on ^= 1u;
  cam_shared()->app_allowed = g_cfg.camera_on ? 1u : 0u;
  os_cache_sync();
  ui_sound_select();
  user_config_save(&g_cfg);
  settings_draw(set_cur);
}

static void autoboot_toggle(void) {
  g_cfg.autoboot ^= 1u;
  ui_sound_select();
  user_config_save(&g_cfg);
  settings_draw(set_cur);
}

/* The 3D rows (New 3DS): head tracking on or off, the barrier's position
 * straight ahead (Left / Right, or A for the next), and which way tracking
 * moves it. They apply at once, so the screen in 3D shows the change. */
static void screen3d_change(int id, int dir) {
  u8 v = g_cfg.screen3d;
  if (!ui3d_new3ds())
    return;
  if (id == SET_3D_TRACK) {
    v ^= UI3D_CFG_NO_TRACK;
  } else if (id == SET_3D_DIR) {
    v ^= UI3D_CFG_REVERSE;
  } else {
    int c = ui3d_barrier_centre() + dir;
    c = (c + 12) % 12;
    v = (u8)((v & ~UI3D_CFG_CENTRE) | (u8)(c + 1));
  }
  g_cfg.screen3d = v;
  ui3d_config(v);
  if (id == SET_3D_CENTRE)
    ui_sound_move();
  else
    ui_sound_select();
  user_config_save(&g_cfg);
  settings_draw(set_cur);
}

#define SW_SIZE 40
#define SW_GAP  12
#define SW_COLS 5
#define SW_W    (SW_COLS * SW_SIZE + (SW_COLS - 1) * SW_GAP)
#define SW_X    ((BOT_SCREEN_WIDTH - SW_W) / 2)
#define SW_Y    48

static int sw_x(int i) { return SW_X + (i % SW_COLS) * (SW_SIZE + SW_GAP); }
static int sw_y(int i) { return SW_Y + (i / SW_COLS) * (SW_SIZE + SW_GAP); }

static AnimVal sw_ring_x, sw_ring_y;

/* Does not present. */
static void accent_top(int sel) {
  const char *t = L(STR_ACCENT_COLOR);
  ui_wallpaper_rect(VRAM_TOP_LA, 0, 36, TOP_SCREEN_WIDTH, 150,
                    TOP_SCREEN_HEIGHT);
  draw_filled_round_rect(VRAM_TOP_LA, (TOP_SCREEN_WIDTH - 96) / 2, 40, 96, 96,
                         16, TOP_SCREEN_HEIGHT, accent_presets[sel]);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 146, TOP_SCREEN_HEIGHT, t,
              COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 170, TOP_SCREEN_HEIGHT,
              accent_names[sel], COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_font);
}

/* The palette, ring where its animation has it. Does not present. */
static void accent_paint(void) {
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  ui_text(VRAM_BOT_A, 12, 14, BOT_SCREEN_HEIGHT, L(STR_PICK_ACCENT),
          COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_font);
  for (int i = 0; i < ACCENT_COUNT; i++) {
    int x = sw_x(i), y = sw_y(i);
    draw_filled_round_rect(VRAM_BOT_A, x, y, SW_SIZE, SW_SIZE, 10,
                           BOT_SCREEN_HEIGHT, accent_presets[i]);
    if (i == g_accent_idx)
      draw_filled_round_rect(VRAM_BOT_A, x + SW_SIZE / 2 - 5,
                             y + SW_SIZE / 2 - 5, 10, 10, 3, BOT_SCREEN_HEIGHT,
                             COLOR_WHITE);
  }
  draw_round_ring(VRAM_BOT_A, anim_px(&sw_ring_x), anim_px(&sw_ring_y),
                  SW_SIZE + 6, SW_SIZE + 6, 13, 4, BOT_SCREEN_HEIGHT,
                  COLOR_WHITE);
  ui_text(VRAM_BOT_A, 12, BOT_SCREEN_HEIGHT - 22, BOT_SCREEN_HEIGHT,
          L(STR_A_APPLY_B_BACK), COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_small);
}

static void accent_bottom(void) {
  accent_paint();
  screen_present_bottom();
}

static void accent_draw(int sel) {
  hm_top_static();
  accent_top(sel);
  screen_present_top();
  sw_ring_x.bounce = sw_ring_y.bounce = 1;
  anim_jump(&sw_ring_x, sw_x(sel) - 3);
  anim_jump(&sw_ring_y, sw_y(sel) - 3);
  accent_bottom();
}

static void accent_screen(void) {
  int sel = g_accent_idx;
  int rows = (ACCENT_COUNT + SW_COLS - 1) / SW_COLS;
  u32 frame_at = 0;
  accent_draw(sel);
  while (1) {
    u32 k = get_keys_down();
    int prev = sel;
    int col = sel % SW_COLS, row = sel / SW_COLS;
    if ((k & BUTTON_DLEFT) && col > 0)
      sel--;
    if ((k & BUTTON_DRIGHT) && col < SW_COLS - 1 && sel + 1 < ACCENT_COUNT)
      sel++;
    if ((k & BUTTON_DUP) && row > 0)
      sel -= SW_COLS;
    if ((k & BUTTON_DDOWN) && row < rows - 1 && sel + SW_COLS < ACCENT_COUNT)
      sel += SW_COLS;
    int apply = 0;
    int tx, ty;
    if (touch_tap(&tx, &ty)) {
      for (int i = 0; i < ACCENT_COUNT; i++) {
        if (touch_in(tx, ty, sw_x(i), sw_y(i), SW_SIZE, SW_SIZE)) {
          sel = i;
          apply = 1;
          break;
        }
      }
    }

    if (sel != prev) {
      if (!apply)
        ui_sound_move();
      anim_to(&sw_ring_x, sw_x(sel) - 3);
      anim_to(&sw_ring_y, sw_y(sel) - 3);
      if (!anim_moving(&sw_ring_x) && !anim_moving(&sw_ring_y))
        accent_bottom();
      anim_xfade_begin(ANIM_TOP);
      accent_top(sel);
      anim_xfade_area(ANIM_TOP, (TOP_SCREEN_WIDTH - 96) / 2, 40, 96, 96);
      anim_xfade_area(ANIM_TOP, 20, 142, TOP_SCREEN_WIDTH - 40, 44);
      anim_xfade_start(ANIM_TOP, sel > prev ? 1 : -1);
      screen_present_top();
    }
    if ((k & BUTTON_A) || apply) {
      ui_sound_select();
      g_accent = accent_presets[sel];
      g_accent_idx = sel;
      g_cfg.accent = (u8)sel;
      user_config_save(&g_cfg);
      theme_sync_menu_accent();
      ui_bg_invalidate(); /* the accent tints the wallpaper: recompose it */
      ui_bg_build();
      anim_transition(ANIM_FADE, ANIM_BOTH);
      accent_draw(sel);
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      return;
    }
    int ms = anim_frame(&frame_at);
    if (ms) {
      int moved = anim_step(&sw_ring_x, ms), show = 0;
      if (anim_step(&sw_ring_y, ms) | moved) {
        accent_paint();
        show |= ANIM_BOT;
      }
      if (anim_xfade_frame(ANIM_TOP))
        show |= ANIM_TOP;
      anim_present(show);
    }
    ui_idle();
  }
}

static char *snd_cpy(char *dst, const char *src) {
  while ((*dst = *src)) {
    dst++;
    src++;
  }
  return dst;
}

static void snd_u32(char *out, u32 v) {
  char tmp[12];
  int i = 0;
  if (v == 0)
    tmp[i++] = '0';
  while (v) {
    tmp[i++] = (char)('0' + v % 10);
    v /= 10;
  }
  int p = 0;
  while (i)
    out[p++] = tmp[--i];
  out[p] = '\0';
}

/* a.b.c.d at p; returns the end. */
static char *wifi_ip(char *p, u32 ip) {
  for (int i = 3; i >= 0; i--) {
    snd_u32(p, (ip >> (i * 8)) & 0xFFu);
    while (*p)
      p++;
    if (i)
      *p++ = '.';
  }
  *p = '\0';
  return p;
}

static void snd_hex(char *out, u32 v) {
  static const char d[] = "0123456789ABCDEF";
  out[0] = '0';
  out[1] = 'x';
  for (int i = 0; i < 8; i++)
    out[2 + i] = d[(v >> ((7 - i) * 4)) & 0xF];
  out[10] = '\0';
}


/* Wi-Fi Test. GPL-2.0: part of the Wi-Fi driver (ath6kl-derived; credit
 * Octoblimp). See docs/wifi.md "License and credits". */
static void wifi_hex4(char *out, u32 v) {
  static const char d[] = "0123456789ABCDEF";
  for (int i = 0; i < 4; i++)
    out[i] = d[(v >> ((3 - i) * 4)) & 0xF];
  out[4] = '\0';
}

static void wifitest_draw(const WifiShared *w);

static int wifi_load_firmware(u32 main_type) {
  static FATFS fwfs;
  ((WifiFw *)WIFI_FW_ADDR)->magic = 0;
  if (f_mount(&fwfs, "", 1) != FR_OK) {
    f_mount(NULL, "", 0);
    return 0;
  }
  int ok = wifi_fw_stage(main_type);
  f_mount(NULL, "", 0);
  return ok;
}

/* The recipe L and R boot with; Y cycles it. */
static u32 wifi_opts = 0;
static int wifi_preset = 0;

/* A command's progress, then its outcome, right of the title. */
static char wifi_status[40];

static void wifitest_draw(const WifiShared *w) {
  clear_screen(VRAM_BOT_A, BOT_FB_SIZE, COLOR_HM_BG);
  draw_string(VRAM_BOT_A, 8, 6, BOT_SCREEN_HEIGHT, L(STR_WIFI_TEST),
              COLOR_HM_TEXT2, COLOR_HM_BG);
  if (wifi_status[0]) {
    int n = 0;
    while (wifi_status[n])
      n++;
    draw_string(VRAM_BOT_A, BOT_SCREEN_WIDTH - 8 - n * 8, 6, BOT_SCREEN_HEIGHT,
                wifi_status, COLOR_AURORA, COLOR_HM_BG);
  }

  /* Room for the longest line any values can make (about 90 characters):
   * WifiShared holds whatever was in FCRAM until a core writes it. */
  char line[128], num[16], *p;
  int alive = audio_alive();

  p = snd_cpy(line, alive ? "core v" : "core? v");
  snd_u32(num, audio_version());
  p = snd_cpy(p, num);
  p = snd_cpy(p, " ph ");
  snd_u32(num, w->phase);
  p = snd_cpy(p, num);
  p = snd_cpy(p, " clk ");
  wifi_hex4(num, w->clk);
  p = snd_cpy(p, num);
  p = snd_cpy(p, " t/o ");
  snd_u32(num, w->timeouts);
  snd_cpy(p, num);
  Color pc = (w->phase == WIFI_PH_DONE) ? COLOR_AURORA : COLOR_ORANGE;
  draw_string(VRAM_BOT_A, 8, 22, BOT_SCREEN_HEIGHT, line, pc, COLOR_HM_BG);

  draw_string(VRAM_BOT_A, 8, 38, BOT_SCREEN_HEIGHT,
              "idx  arg      resp      s0/s1", COLOR_HM_TEXT2, COLOR_HM_BG);

  u32 n = w->nlog;
  u32 nmax = (w->boot_step != WIFI_BOOT_NONE) ? 4u : 8u; /* room for the boot lines */
  if (n > nmax)
    n = nmax;
  for (u32 i = 0; i < n; i++) {
    const WifiCmd *e = &w->log[i];
    p = snd_cpy(line, "C");
    snd_u32(num, (u32)(e->cmd & 0x3F));
    if ((e->cmd & 0x3F) < 10) {
      *p++ = '0';
      *p = '\0';
    }
    p = snd_cpy(p, num);
    *p++ = ' ';
    wifi_hex4(num, (u16)(e->arg >> 16));
    p = snd_cpy(p, num);
    wifi_hex4(num, (u16)e->arg);
    p = snd_cpy(p, num);
    *p++ = ' ';
    snd_hex(num, e->resp);
    p = snd_cpy(p, num);
    *p++ = ' ';
    wifi_hex4(num, e->stat0);
    p = snd_cpy(p, num);
    *p++ = '/';
    wifi_hex4(num, e->stat1);
    snd_cpy(p, num);
    int good = (e->ok == 1) && (e->resp != 0) && (e->resp != 0xFFFFFFFF);
    draw_string(VRAM_BOT_A, 8, 52 + (int)i * 13, BOT_SCREEN_HEIGHT, line,
                good ? COLOR_AURORA : (e->ok == 2 ? COLOR_ORANGE : COLOR_HM_TEXT2),
                COLOR_HM_BG);
  }

  if (w->boot_step != WIFI_BOOT_NONE) {
    p = snd_cpy(line, "hb ");
    snd_hex(num, w->hb);
    p = snd_cpy(p, num + 2);
    p = snd_cpy(p, " sl ");
    snd_hex(num, w->soc_sleep);
    p = snd_cpy(p, num + 2);
    p = snd_cpy(p, " sc ");
    snd_hex(num, w->soc_scratch);
    snd_cpy(p, num + 2);
    draw_string(VRAM_BOT_A, 8, 122, BOT_SCREEN_HEIGHT, line, COLOR_HM_TEXT2,
               COLOR_HM_BG);

    p = snd_cpy(line, "drop ");
    snd_u32(num, w->htc_drained & 0xFFFFu);
    p = snd_cpy(p, num);
    *p++ = '/';
    wifi_hex4(num, w->htc_drained >> 16);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " cc ");
    snd_hex(num, w->htc_regs2);
    p = snd_cpy(p, num + 2);
    p = snd_cpy(p, " t ");
    snd_u32(num, w->htc_try);
    p = snd_cpy(p, num);
    *p++ = '/';
    snd_u32(num, w->htc_err);
    snd_cpy(p, num);
    draw_string(VRAM_BOT_A, 8, 136, BOT_SCREEN_HEIGHT, line, COLOR_HM_TEXT2,
               COLOR_HM_BG);

    p = snd_cpy(line, "tr ");
    snd_u32(num, w->trace >> 24);
    p = snd_cpy(p, num);
    *p++ = '/';
    snd_u32(num, w->trace & 0xFFFFu);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " f ");
    wifi_hex4(num, w->fail_cmd);
    p = snd_cpy(p, num);
    *p++ = ' ';
    snd_hex(num, w->fail_stat);
    p = snd_cpy(p, num + 2);
    p = snd_cpy(p, " @");
    snd_u32(num, (w->fail_at >> 28) & 0xFu);
    p = snd_cpy(p, num);
    *p++ = ':';
    snd_u32(num, w->fail_at & 0xFFFFFFu);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " x ");
    snd_u32(num, w->bmi_extra);
    p = snd_cpy(p, num);
    *p++ = '/';
    snd_u32(num, w->bmi_bc);
    snd_cpy(p, num);
    draw_string(VRAM_BOT_A, 8, 108, BOT_SCREEN_HEIGHT, line, COLOR_HM_TEXT2,
               COLOR_HM_BG);

    if (w->wmi_stage != WIFI_WMI_NONE) {
      /* The scan: networks found, events, the last command error, the
       * strongest network's name. */
      static const char *const st[] = {"-", "setup", "scanning", "done",
                                       "timeout"};
      int best = -1;
      for (u32 i = 0; i < w->bss_count && i < WIFI_BSS_MAX; i++)
        if (best < 0 || w->bss[i].rssi > w->bss[best].rssi)
          best = (int)i;
      p = snd_cpy(line, w->fw_assert ? "ASSERT " : "scan ");
      p = snd_cpy(p, w->wmi_stage <= WIFI_WMI_TIMEOUT ? st[w->wmi_stage] : "?");
      *p++ = ' ';
      snd_u32(num, w->bss_count);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " nets ");
      if (best >= 0) {
        u32 n = w->bss[best].ssid_len;
        for (u32 k = 0; k < n && k < 16; k++) {
          char ch = (char)w->bss[best].ssid[k];
          *p++ = (ch >= 32 && ch < 127) ? ch : '?';
        }
      } else if (w->wmi_errors) {
        p = snd_cpy(p, "err ");
        wifi_hex4(num, w->wmi_cmderr & 0xFFFFu);
        p = snd_cpy(p, num);
      }
      *p = 0;
      Color sc = w->bss_count ? COLOR_AURORA : COLOR_ORANGE;
      if (w->conn_stage != WIFI_CONN_NONE) {
        /* A join replaces it: how far it got, the address, pings. */
        static const char *const cs[] = {
            "-",      "noreq", "notfound", "secured", "assoc",
            "failed", "keys",  "badpass", "linked",  "dhcp", "nodhcp", "ip",
            "arp",    "ping",  "noping",   "done"};
        p = snd_cpy(line, "join ");
        p = snd_cpy(p, w->conn_stage <= WIFI_CONN_DONE ? cs[w->conn_stage]
                                                        : "?");
        if (w->ip) {
          *p++ = ' ';
          p = wifi_ip(p, w->ip);
        } else if (w->conn_reason) {
          p = snd_cpy(p, " r");
          snd_u32(num, w->conn_reason & 0xFFu);
          p = snd_cpy(p, num);
        }
        if (w->ping_sent) {
          *p++ = ' ';
          snd_u32(num, w->ping_ok);
          p = snd_cpy(p, num);
          *p++ = '/';
          snd_u32(num, w->ping_sent);
          p = snd_cpy(p, num);
        }
        *p = 0;
        sc = w->conn_stage == WIFI_CONN_DONE ? COLOR_AURORA : COLOR_ORANGE;
      }
      draw_string(VRAM_BOT_A, 8, 150, BOT_SCREEN_HEIGHT, line, sc,
                  COLOR_HM_BG);
    } else {
      /* The CMD53 write styles; style 2 is CMD52. */
      static const int styles[4] = {0, 1, 3, 4};
      p = snd_cpy(line, "s ");
      for (int i = 0; i < 4; i++) {
        snd_hex(num, w->htc_snap[styles[i]]);
        p = snd_cpy(p, num + 2);
        *p++ = ' ';
      }
      *p = 0;
      draw_string(VRAM_BOT_A, 8, 150, BOT_SCREEN_HEIGHT, line, COLOR_HM_TEXT2,
                  COLOR_HM_BG);
    }
  }

  /* Parse the CIS for the CISTPL_MANFID (0x20) tuple: manufacturer + card ID.
   * Atheros vendor = 0x0271. */
  {
    u32 manf = 0, card = 0;
    int found = 0, pos = 0;
    for (int g = 0; g < 24 && pos + 1 < 48; g++) {
      u8 code = w->cis[pos];
      if (code == 0xFF)
        break; /* end of CIS */
      if (code == 0x00) {
        pos++;
        continue;
      } /* null tuple */
      u8 link = w->cis[pos + 1];
      if (code == 0x20 && pos + 5 < 48) {
        manf = w->cis[pos + 2] | ((u32)w->cis[pos + 3] << 8);
        card = w->cis[pos + 4] | ((u32)w->cis[pos + 5] << 8);
        found = 1;
        break;
      }
      pos += 2 + link;
    }
    if (found && manf == 0x0271)
      p = snd_cpy(line, "ATHEROS ");
    else
      p = snd_cpy(line, "id ");
    wifi_hex4(num, manf);
    p = snd_cpy(p, num);
    *p++ = ':';
    wifi_hex4(num, card);
    p = snd_cpy(p, num);
    p = snd_cpy(p, "  fn1 ");
    p = snd_cpy(p, (w->ior & 0x02) ? "RDY" : "no");
    p = snd_cpy(p, "  wc ");
    wifi_hex4(num, w->wificnt & 0xFFu);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " o ");
    snd_u32(num, wifi_opts);
    p = snd_cpy(p, num);
    Color mc = (found && manf == 0x0271) ? COLOR_AURORA : COLOR_WHITE;
    draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 72, BOT_SCREEN_HEIGHT, line,
                mc, COLOR_HM_BG);
  }

  /* Boot progress, or the probe's diag-window reads. */
  if (w->boot_step != WIFI_BOOT_NONE) {
    static const char *const bl[] = {"NONE", "NOFW", "BADVER", "HI",
                                     "STUB", "MAIN", "DONE"};
    u32 bs = w->boot_step;
    p = snd_cpy(line, "FW T");
    snd_u32(num, w->fw_type);
    p = snd_cpy(p, num);
    *p++ = ' ';
    p = snd_cpy(p, bs <= WIFI_BOOT_DONE ? bl[bs] : "?");
    p = snd_cpy(p, " rdy ");
    snd_u32(num, w->boot_ready);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " s ");
    snd_u32(num, w->bmi_sends);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " nc ");
    snd_u32(num, w->bmi_nocred);
    p = snd_cpy(p, num);
    if (w->boot_tries > 1) {
      p = snd_cpy(p, " b ");
      snd_u32(num, w->boot_tries);
      p = snd_cpy(p, num);
    }
    p = snd_cpy(p, " pl ");
    snd_u32(num, w->bmi_polls);
    p = snd_cpy(p, num);
    *p = 0;
    Color bc = w->boot_ready == 1  ? COLOR_AURORA
               : (bs == WIFI_BOOT_NOFW || bs == WIFI_BOOT_BADVER) ? COLOR_ORANGE
                                                                  : COLOR_HM_TEXT2;
    draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 58, BOT_SCREEN_HEIGHT, line,
                bc, COLOR_HM_BG);

    if (w->htc_ready) {
      p = snd_cpy(line, "HTC id ");
      wifi_hex4(num, w->htc_msgid);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " cr ");
      snd_u32(num, w->htc_credits);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " sz ");
      snd_u32(num, w->htc_credsz);
      p = snd_cpy(p, num);
      if (w->htc_stage >= WIFI_HTC_CONNECTED) {
        p = snd_cpy(p, " ep ");
        snd_u32(num, w->htc_ep);
        p = snd_cpy(p, num);
      }
      *p = 0;
    } else {
      /* mb is fw_dbrd: the stub readback, or a mailbox 0 peek if nothing was
       * flagged while waiting for HTC_READY. */
      p = snd_cpy(line, "r ");
      snd_hex(num, w->htc_regs);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " mb ");
      snd_hex(num, w->fw_dbrd);
      snd_cpy(p, num);
    }
    draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 44, BOT_SCREEN_HEIGHT, line,
                (w->htc_msgid == 1) ? COLOR_AURORA : COLOR_HM_TEXT2, COLOR_HM_BG);
  } else {
    p = snd_cpy(line, "diag ");
    snd_hex(num, w->diag_a);
    p = snd_cpy(p, num);
    *p++ = ' ';
    snd_hex(num, w->diag_b);
    snd_cpy(p, num);
    int ok = (w->diag_a != 0 && w->diag_a != 0xFFFFFFFF) ||
             (w->diag_b != 0 && w->diag_b != 0xFFFFFFFF);
    draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 44, BOT_SCREEN_HEIGHT, line,
                ok ? COLOR_AURORA : COLOR_ORANGE, COLOR_HM_BG);
  }
  if (w->boot_step != WIFI_BOOT_NONE) {
    if (w->wmi_event) {
      p = snd_cpy(line, "WMI ");
      wifi_hex4(num, w->wmi_event);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " MAC ");
      for (int i = 0; i < 6; i++) {
        u32 b = (i < 4) ? ((w->wmi_mac0 >> (i * 8)) & 0xFFu)
                        : ((w->wmi_mac1 >> ((i - 4) * 8)) & 0xFFu);
        wifi_hex4(num, b);
        p = snd_cpy(p, num + 2); /* the low two digits */
      }
      *p = 0;
    } else {
      p = snd_cpy(line, "HTC ep ");
      snd_u32(num, w->htc_ep);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " st ");
      snd_u32(num, w->htc_status);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " sg ");
      snd_u32(num, w->htc_stage);
      p = snd_cpy(p, num);
      p = snd_cpy(p, " r ");
      snd_hex(num, w->htc_regs);
      snd_cpy(p, num);
    }
    draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 30, BOT_SCREEN_HEIGHT, line,
                (w->wmi_event == 0x1001) ? COLOR_AURORA : COLOR_ORANGE,
                COLOR_HM_BG);
  } else {
    p = snd_cpy(line, "BMI ver ");
    snd_hex(num, w->bmi_ver);
    p = snd_cpy(p, num);
    p = snd_cpy(p, " ty ");
    snd_hex(num, w->bmi_type);
    snd_cpy(p, num);
    int bmi_ok = w->bmi_ver != 0 && w->bmi_ver != 0xFFFFFFFF;
    draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 30, BOT_SCREEN_HEIGHT, line,
                bmi_ok ? COLOR_AURORA : COLOR_HM_TEXT2, COLOR_HM_BG);
  }

  draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 15, BOT_SCREEN_HEIGHT,
              "A:Probe R:T4 L:T1 Y:opt B", COLOR_HM_TEXT2,
              COLOR_HM_BG);
  screen_present_bottom();
}

/* Set while Settings > Wi-Fi runs a command: draws its progress, with CPU
 * drawing only, in place of the test screen. */
static void (*wifi_run_draw)(const WifiShared *w, u32 ms);

/* 1 while a command whose wait was abandoned is still running: the core would
 * skip a command posted on top of it. */
static int wifi_core_busy(WifiShared *w) {
  if (wifi_direct_off())
    return 0;
  if (!wifi_run_draw) {
    snd_cpy(wifi_status, "core still busy");
    wifitest_draw(w);
  }
  return 1;
}

/* Posts a probe (boot 0) or a boot with the staged firmware, and waits for
 * the core, redrawing every half second with `label` and the seconds waited.
 * B once sets *stop and keeps waiting; B again stops waiting. Returns 1 when
 * the core finished. */
static int wifi_run(WifiShared *w, int boot, u32 opts, u32 max_ms, int *stop,
                    u32 *waited_ms, const char *label) {
  u32 shown = 0xFFFFFFFFu, polled = 0xFFFFFFFFu;
  int done = 0;

  *waited_ms = 0;
  if (wifi_core_busy(w))
    return 0;
  wifi_direct_on();
  if (boot)
    wifi_boot(opts);
  else
    wifi_probe();

  u32 t0 = timer_ticks();
  for (;;) {
    u32 ms = timer_us_since(t0) / 1000u;
    if (ms / 20u != polled) { /* wifi_get flushes the caches */
      polled = ms / 20u;
      wifi_get(w);
      if (wifi_done()) {
        done = 1;
        break;
      }
    }
    if (ms >= max_ms || *stop >= 2)
      break;
    if (wifi_run_draw) {
      if (ms / 100u != shown) {
        shown = ms / 100u;
        wifi_run_draw(w, ms);
      }
    } else if (ms / 500u != shown) {
      shown = ms / 500u;
      char *p = wifi_status, num[12];
      p = snd_cpy(p, *stop ? "stop " : "");
      p = snd_cpy(p, label);
      *p++ = ' ';
      snd_u32(num, ms / 1000u);
      p = snd_cpy(p, num);
      snd_cpy(p, "s");
      wifitest_draw(w);
    }
    if (get_keys_down() & BUTTON_B)
      (*stop)++;
    ui_idle();
  }
  *waited_ms = timer_us_since(t0) / 1000u;
  wifi_direct_off();
  wifi_get(w);
  return done;
}

/* A, R and L: one command, its outcome left on screen. */
static void wifi_run_one(WifiShared *w, int boot, u32 main_type, u32 opts) {
  int stop = 0;
  u32 ms;
  char label[16], *p = label;
  if (boot) {
    if (!wifi_load_firmware(main_type)) {
      snd_cpy(wifi_status, "no firmware");
      wifitest_draw(w);
      return;
    }
    p = snd_cpy(p, main_type == WIFI_FW_TYPE4 ? "T4 o" : "T1 o");
    snd_u32(p, opts);
  } else {
    snd_cpy(p, "probe");
  }
  int done = wifi_run(w, boot, opts, boot ? 300000u : 30000u, &stop, &ms, label);
  if (done)
    wifi_status[0] = '\0';
  else
    snd_cpy(wifi_status, "core still busy");
  wifitest_draw(w);
}

static void wifi_test_screen(void) {
  settings_header(ASSET_ICON_GLOBE_64, icon_wifi_bits, L(STR_WIFI_TEST),
                  COLOR_WHITE);
  static WifiShared w;
  wifi_status[0] = '\0';
  wifi_get(&w);
  wifitest_draw(&w); /* lets the screen's slide run before the core is busy */
  wifi_run_one(&w, 0, 0, 0);
  while (1) {
    u32 k = get_keys_down();
    int tx, ty;
    if (k & (BUTTON_A | BUTTON_R | BUTTON_L))
      wifi_status[0] = '\0';
    if ((k & BUTTON_A) || touch_tap(&tx, &ty)) {
      ui_sound_select();
      wifi_run_one(&w, 0, 0, 0);
    }
    if (k & BUTTON_R)
      wifi_run_one(&w, 1, WIFI_FW_TYPE4, wifi_opts);
    if (k & BUTTON_L)
      wifi_run_one(&w, 1, WIFI_FW_TYPE1, wifi_opts);
    if (k & BUTTON_Y) {
      /* 0 (default) boots with the firmware patch registered, connects every
       * service and scans actively; 64 scans passively, 32 connects WMI
       * control alone, 16 skips the stub_data rewrite. */
      static const u32 presets[] = {0, WIFI_OPT_PASSIVE, WIFI_OPT_CTRL_ONLY,
                                    WIFI_OPT_NO_STUB2};
      wifi_preset = (wifi_preset + 1) % 4;
      wifi_opts = presets[wifi_preset];
      wifitest_draw(&w);
    }
    if (k & BUTTON_B) {
      wifi_direct_off(); /* stays direct if the core is still busy */
      ui_sound_back();
      return;
    }
    ui_idle();
  }
}

/* Settings > Wi-Fi: search, pick a network, type a secured one's password,
 * join an open one. GPL-2.0: part of the Wi-Fi driver (docs/wifi.md "License
 * and credits"). The network is kept in SD:/Aurora/wifi/network.txt
 * (WIFI_NET_FILE). */

static FATFS wifi_fs;

static int wifi_len(const char *s) {
  int n = 0;
  while (s[n])
    n++;
  return n;
}

static int wifi_streq(const char *a, const char *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

static void wifi_wipe(char *s, int n) {
  volatile char *v = s;
  for (int i = 0; i < n; i++)
    v[i] = 0;
}

/* `line` starting with `key`: the rest of it into `out`. */
static int wifi_kv(const char *line, const char *key, char *out, int size) {
  int k = 0, n = 0;
  for (; key[k]; k++)
    if (line[k] != key[k])
      return 0;
  while (line[k + n] && n < size - 1) {
    out[n] = line[k + n];
    n++;
  }
  out[n] = '\0';
  return 1;
}

#define WIFI_SAVED_MAX 8

typedef struct {
  char ssid[33];
  char pass[WIFI_PASS_MAX];
} WifiProfile;

static WifiProfile wifi_profiles[WIFI_SAVED_MAX];
static int wifi_profile_count;

static int wifi_profile_find(const char *ssid) {
  for (int i = 0; i < wifi_profile_count; i++)
    if (wifi_streq(wifi_profiles[i].ssid, ssid))
      return i;
  return -1;
}

static int wifi_profiles_write_fs(void) {
  static FIL f;
  static char buf[WIFI_SAVED_MAX * 112 + 16];
  char *p = buf;
  for (int i = 0; i < wifi_profile_count; i++) {
    p = snd_cpy(p, "ssid=");
    p = snd_cpy(p, wifi_profiles[i].ssid);
    p = snd_cpy(p, "\r\npassword=");
    p = snd_cpy(p, wifi_profiles[i].pass);
    p = snd_cpy(p, "\r\n");
  }
  UINT n = (UINT)(p - buf), bw = 0;
  int ok = 0;
  if (f_open(&f, WIFI_NETS_FILE, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
    ok = (n == 0) || (f_write(&f, buf, n, &bw) == FR_OK && bw == n);
    ok = f_close(&f) == FR_OK && ok;
  }
  wifi_wipe(buf, sizeof(buf));
  return ok;
}

static int wifi_active_write_fs(const char *ssid, const char *pass) {
  static FIL f;
  static char buf[160];
  char *p = snd_cpy(buf, "ssid=");
  p = snd_cpy(p, ssid);
  p = snd_cpy(p, "\r\npassword=");
  p = snd_cpy(p, pass);
  p = snd_cpy(p, "\r\n");
  UINT n = (UINT)(p - buf), bw = 0;
  int ok = 0;
  if (f_open(&f, WIFI_NET_FILE, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
    ok = f_write(&f, buf, n, &bw) == FR_OK && bw == n;
    ok = f_close(&f) == FR_OK && ok;
  }
  wifi_wipe(buf, sizeof(buf));
  return ok;
}

static void wifi_saved_load(void) {
  static FIL f;
  static char buf[WIFI_SAVED_MAX * 112 + 64];
  UINT br = 0;
  wifi_saved_ssid[0] = '\0';
  wifi_saved_pass[0] = '\0';
  wifi_profile_count = 0;
  if (f_mount(&wifi_fs, "", 1) == FR_OK) {
    /* 1. Active network (WIFI_NET_FILE, also read by C SDK apps) */
    if (f_open(&f, WIFI_NET_FILE, FA_READ) == FR_OK) {
      if (f_read(&f, buf, 255, &br) != FR_OK)
        br = 0;
      f_close(&f);
      buf[br] = '\0';
      for (char *l = buf; *l;) {
        char *e = l;
        while (*e && *e != '\r' && *e != '\n')
          e++;
        int more = *e != '\0';
        *e = '\0';
        if (!wifi_kv(l, "ssid=", wifi_saved_ssid, sizeof(wifi_saved_ssid)))
          wifi_kv(l, "password=", wifi_saved_pass, sizeof(wifi_saved_pass));
        l = more ? e + 1 : e;
      }
      wifi_wipe(buf, 256);
    }
    /* 2. Multi-network list (WIFI_NETS_FILE) */
    if (f_open(&f, WIFI_NETS_FILE, FA_READ) == FR_OK) {
      if (f_read(&f, buf, sizeof(buf) - 1, &br) != FR_OK)
        br = 0;
      f_close(&f);
      buf[br] = '\0';
      char cur_ssid[33], cur_pass[WIFI_PASS_MAX];
      cur_ssid[0] = '\0';
      cur_pass[0] = '\0';
      for (char *l = buf; *l;) {
        char *e = l;
        while (*e && *e != '\r' && *e != '\n')
          e++;
        int more = *e != '\0';
        *e = '\0';
        char tmp_ssid[33];
        if (wifi_kv(l, "ssid=", tmp_ssid, sizeof(tmp_ssid))) {
          if (cur_ssid[0] && wifi_profile_find(cur_ssid) < 0 &&
              wifi_profile_count < WIFI_SAVED_MAX) {
            hm_str_copy(wifi_profiles[wifi_profile_count].ssid, cur_ssid);
            hm_str_copy(wifi_profiles[wifi_profile_count].pass, cur_pass);
            wifi_profile_count++;
          }
          hm_str_copy(cur_ssid, tmp_ssid);
          cur_pass[0] = '\0';
        } else {
          wifi_kv(l, "password=", cur_pass, sizeof(cur_pass));
        }
        l = more ? e + 1 : e;
      }
      if (cur_ssid[0] && wifi_profile_find(cur_ssid) < 0 &&
          wifi_profile_count < WIFI_SAVED_MAX) {
        hm_str_copy(wifi_profiles[wifi_profile_count].ssid, cur_ssid);
        hm_str_copy(wifi_profiles[wifi_profile_count].pass, cur_pass);
        wifi_profile_count++;
      }
      wifi_wipe(cur_pass, sizeof(cur_pass));
      wifi_wipe(buf, sizeof(buf));
    }
  }
  f_mount(NULL, "", 0);
  /* Ensure legacy single saved network is always present in the list. */
  if (wifi_saved_ssid[0] && wifi_profile_find(wifi_saved_ssid) < 0 &&
      wifi_profile_count < WIFI_SAVED_MAX) {
    hm_str_copy(wifi_profiles[wifi_profile_count].ssid, wifi_saved_ssid);
    hm_str_copy(wifi_profiles[wifi_profile_count].pass, wifi_saved_pass);
    wifi_profile_count++;
  }
}

static int wifi_saved_store(const char *ssid, const char *pass) {
  int idx = wifi_profile_find(ssid);
  if (idx >= 0) {
    /* Move existing network to slot 0 (most recently used) and update pass */
    for (int i = idx; i > 0; i--)
      wifi_profiles[i] = wifi_profiles[i - 1];
  } else {
    if (wifi_profile_count < WIFI_SAVED_MAX)
      wifi_profile_count++;
    for (int i = wifi_profile_count - 1; i > 0; i--)
      wifi_profiles[i] = wifi_profiles[i - 1];
  }
  wifi_kv(ssid, "", wifi_profiles[0].ssid, sizeof(wifi_profiles[0].ssid));
  wifi_kv(pass, "", wifi_profiles[0].pass, sizeof(wifi_profiles[0].pass));

  int ok = 0;
  if (f_mount(&wifi_fs, "", 1) == FR_OK) {
    f_mkdir("Aurora");
    f_mkdir("Aurora/wifi");
    ok = wifi_active_write_fs(ssid, pass);
    wifi_profiles_write_fs();
  }
  f_mount(NULL, "", 0);
  if (ok) {
    wifi_kv(ssid, "", wifi_saved_ssid, sizeof(wifi_saved_ssid));
    wifi_kv(pass, "", wifi_saved_pass, sizeof(wifi_saved_pass));
  }
  return ok;
}

static int wifi_saved_forget_one(const char *ssid) {
  int idx = wifi_profile_find(ssid);
  if (idx >= 0) {
    wifi_wipe(wifi_profiles[idx].pass, sizeof(wifi_profiles[idx].pass));
    for (int i = idx; i + 1 < wifi_profile_count; i++)
      wifi_profiles[i] = wifi_profiles[i + 1];
    wifi_profile_count--;
  }
  int was_active = wifi_saved_ssid[0] && wifi_streq(ssid, wifi_saved_ssid);
  int ok = 0;
  if (f_mount(&wifi_fs, "", 1) == FR_OK) {
    f_mkdir("Aurora");
    f_mkdir("Aurora/wifi");
    ok = wifi_profiles_write_fs();
    if (was_active) {
      if (wifi_profile_count > 0) {
        ok = wifi_active_write_fs(wifi_profiles[0].ssid,
                                  wifi_profiles[0].pass) && ok;
      } else {
        FRESULT fr = f_unlink(WIFI_NET_FILE);
        ok = (fr == FR_OK || fr == FR_NO_FILE) && ok;
      }
    }
  }
  f_mount(NULL, "", 0);
  if (was_active) {
    if (wifi_profile_count > 0) {
      hm_str_copy(wifi_saved_ssid, wifi_profiles[0].ssid);
      hm_str_copy(wifi_saved_pass, wifi_profiles[0].pass);
    } else {
      wifi_wipe(wifi_saved_ssid, sizeof(wifi_saved_ssid));
      wifi_wipe(wifi_saved_pass, sizeof(wifi_saved_pass));
    }
  }
  return ok;
}

typedef struct {
  char ssid[33];
  int rssi;    /* dBm; 0 when the last search did not see it */
  int secured; /* privacy bit; for a saved network unseen, a password kept */
  int sec;     /* WIFI_SEC_*: the best any of its access points offers */
} WifiNet;

static WifiNet wn[WIFI_BSS_MAX + WIFI_SAVED_MAX];
static int wn_count, wn_searched;
static AnimList wn_list = {.count = 1, .visible = SET_VISIBLE,
                           .step = ROW_STEP};

static int wn_find(const char *ssid) {
  for (int i = 0; i < wn_count; i++)
    if (wifi_streq(wn[i].ssid, ssid))
      return i;
  return -1;
}

/* All saved networks are listed whether the last search saw them or not. */
static void wn_add_saved(void) {
  for (int i = 0; i < wifi_profile_count; i++) {
    if (wifi_profiles[i].ssid[0] && wn_find(wifi_profiles[i].ssid) < 0 &&
        wn_count < WIFI_BSS_MAX + WIFI_SAVED_MAX) {
      WifiNet *n = &wn[wn_count++];
      hm_str_copy(n->ssid, wifi_profiles[i].ssid);
      n->rssi = 0;
      n->secured = wifi_profiles[i].pass[0] != '\0';
      n->sec = n->secured ? WIFI_SEC_WPA2 : WIFI_SEC_OPEN;
    }
  }
  wn_list.count = 1 + wn_count;
}

/* Drops what was listed only because it was saved. */
static void wn_drop_unseen(void) {
  int j = 0;
  for (int i = 0; i < wn_count; i++)
    if (wn[i].rssi)
      wn[j++] = wn[i];
  wn_count = j;
  wn_list.count = 1 + wn_count;
}

/* One entry per name, strongest first; hidden networks are left out. */
static void wn_build(const WifiShared *w) {
  wn_count = 0;
  for (u32 i = 0; i < w->bss_count && i < WIFI_BSS_MAX; i++) {
    const WifiBss *b = &w->bss[i];
    u32 len = b->ssid_len < 32u ? b->ssid_len : 32u;
    char s[33];
    for (u32 k = 0; k < len; k++)
      s[k] = (char)b->ssid[k];
    s[len] = '\0';
    if (!s[0])
      continue;
    int j = wn_find(s);
    if (j < 0) {
      j = wn_count++;
      hm_str_copy(wn[j].ssid, s);
      wn[j].rssi = b->rssi;
      wn[j].secured = 0;
      wn[j].sec = b->sec;
    }
    if (b->rssi > wn[j].rssi)
      wn[j].rssi = b->rssi;
    if (b->caps & 0x10u)
      wn[j].secured = 1;
    if (b->sec == WIFI_SEC_WPA2 || b->sec == WIFI_SEC_OPEN)
      wn[j].sec = b->sec;
  }
  for (int i = 1; i < wn_count; i++)
    for (int j = i; j > 0 && wn[j].rssi > wn[j - 1].rssi; j--) {
      WifiNet t = wn[j];
      wn[j] = wn[j - 1];
      wn[j - 1] = t;
    }
  wn_add_saved();
}

/* The top screen's three lines, the first in `wifi_msg_color`. */
static char wifi_msg[3][80];
static Color wifi_msg_color;
static const char *wifi_top_hint;

static void wifi_say(Color c, const char *a, const char *a2, const char *b,
                     const char *d) {
  wifi_msg_color = c;
  snd_cpy(snd_cpy(wifi_msg[0], a), a2 ? a2 : "");
  snd_cpy(wifi_msg[1], b);
  snd_cpy(wifi_msg[2], d);
}

static void wifi_say_saved(void) {
  if (wifi_saved_ssid[0])
    wifi_say(COLOR_WHITE, L(STR_WF_SAVED_NET), wifi_saved_ssid,
             L(wifi_saved_pass[0] ? STR_WF_WITH_PASS : STR_WF_OPEN),
             L(STR_WF_PICK_SAVED));
  else
    wifi_say(COLOR_WHITE, L(STR_WF_NO_SAVED), 0, L(STR_WF_SEARCH_PICK), "");
}

static void wifi_top(void) {
  hm_top_static();
  ui_icon(VRAM_TOP_LA, (TOP_SCREEN_WIDTH - 96) / 2, 32, 96, TOP_SCREEN_HEIGHT,
          ASSET_ICON_WIFI_64, icon_wifi_bits, COLOR_WHITE);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 130, TOP_SCREEN_HEIGHT,
              L(STR_WIFI), COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  for (int i = 0; i < 3; i++)
    ui_text_mid_fit(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 164 + i * 19,
                    TOP_SCREEN_HEIGHT, wifi_msg[i], TOP_SCREEN_WIDTH - 24,
                    i ? COLOR_HM_TEXT2 : wifi_msg_color, COLOR_HM_BG_BOT,
                    &ui_font);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 224, TOP_SCREEN_HEIGHT,
              wifi_top_hint ? wifi_top_hint : L(STR_WF_HINT),
              COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_small);
  screen_present_top();
}

static void wifi_bars(int x, int y, int rssi) {
  static const Color off = {0x50, 0x50, 0x56};
  int lit = !rssi ? 0 : rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : 1;
  for (int i = 0; i < 4; i++) {
    int h = 6 + i * 4;
    draw_filled_rect(VRAM_BOT_A, x + i * 6, y + 18 - h, 4, h,
                     BOT_SCREEN_HEIGHT, i < lit ? COLOR_WHITE : off);
  }
}

static void wifi_lock(int x, int y) {
  draw_round_ring(VRAM_BOT_A, x + 1, y, 8, 10, 4, 2, BOT_SCREEN_HEIGHT,
                  COLOR_HM_TEXT2);
  draw_filled_round_rect(VRAM_BOT_A, x, y + 6, 10, 8, 2, BOT_SCREEN_HEIGHT,
                         COLOR_HM_TEXT2);
}

static const char *wifi_sec_tag(int sec);

/* Row 0 is the search button, then the networks. */
static void wifi_row(int y, int i) {
  int ty = y + (ROW_H - ui_th(&ui_font)) / 2;
  if (i == 0) {
    draw_filled_round_rect(VRAM_BOT_A, ROW_X, y, ROW_W, ROW_H, 8,
                           BOT_SCREEN_HEIGHT, g_accent);
    ui_icon(VRAM_BOT_A, ROW_X + 6, y, ROW_H, BOT_SCREEN_HEIGHT,
            ASSET_ICON_WIFI_32, icon_wifi_bits, COLOR_WHITE);
    ui_text(VRAM_BOT_A, ROW_X + 44, y + (ROW_H - ui_th(&ui_bold)) / 2,
            BOT_SCREEN_HEIGHT,
            L(wn_searched ? STR_WF_SEARCH_AGAIN : STR_WF_SEARCH), COLOR_WHITE,
            g_accent, &ui_bold);
    return;
  }
  const WifiNet *n = &wn[i - 1];
  int right = ROW_X + ROW_W - 12;
  draw_gradient_round_rect(VRAM_BOT_A, ROW_X, y, ROW_W, ROW_H, 8,
                           BOT_SCREEN_HEIGHT, COLOR_HM_SLOT_TOP,
                           COLOR_HM_SLOT_BOT);
  if (n->rssi) {
    wifi_bars(right - 22, y + 8, n->rssi);
    right -= 30;
  }
  if (n->secured) {
    wifi_lock(right - 10, y + 10);
    right -= 18;
  }
  const char *tag = n->secured ? wifi_sec_tag(n->sec) : 0;
  if (tag) {
    int tw = ui_tw(&ui_small, tag);
    ui_text(VRAM_BOT_A, right - tw, y + (ROW_H - ui_th(&ui_small)) / 2,
            BOT_SCREEN_HEIGHT, tag, COLOR_HM_TEXT2, COLOR_HM_SLOT, &ui_small);
    right -= tw + 8;
  } else if (wifi_saved_ssid[0] && wifi_streq(n->ssid, wifi_saved_ssid)) {
    const char *lbl = "Active";
    int tw = ui_tw(&ui_small, lbl);
    ui_text(VRAM_BOT_A, right - tw, y + (ROW_H - ui_th(&ui_small)) / 2,
            BOT_SCREEN_HEIGHT, lbl, g_accent, COLOR_HM_SLOT, &ui_small);
    right -= tw + 8;
  } else if (wifi_profile_find(n->ssid) >= 0) {
    int tw = ui_tw(&ui_small, L(STR_WF_SAVED_TAG));
    ui_text(VRAM_BOT_A, right - tw, y + (ROW_H - ui_th(&ui_small)) / 2,
            BOT_SCREEN_HEIGHT, L(STR_WF_SAVED_TAG), COLOR_HM_TEXT2,
            COLOR_HM_SLOT, &ui_small);
    right -= tw + 8;
  }
  ui_text_fit(VRAM_BOT_A, ROW_X + 12, ty, BOT_SCREEN_HEIGHT, n->ssid,
              right - ROW_X - 12, COLOR_WHITE, COLOR_HM_SLOT, &ui_font);
}

/* Security AuroraOS cannot join, as a short tag; 0 when it can. */
static const char *wifi_sec_tag(int sec) {
  switch (sec) {
    case WIFI_SEC_WEP: return "WEP";
    case WIFI_SEC_WPA1: return "WPA";
    case WIFI_SEC_WPA3: return "WPA3";
    case WIFI_SEC_EAP: return "802.1X";
    case WIFI_SEC_TKIP: return "TKIP";
    default: return 0;
  }
}

static void wifi_paint(void) {
  int scroll = anim_px(&wn_list.scroll);
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  for (int i = 0; i < wn_list.count; i++) {
    int y = ROW_Y0 + i * ROW_STEP - scroll;
    if (y + ROW_H > 0 && y < BOT_SCREEN_HEIGHT)
      wifi_row(y, i);
  }
  if (wn_count == 0)
    ui_text_mid(VRAM_BOT_A, BOT_SCREEN_WIDTH / 2, ROW_Y0 + ROW_STEP + 10,
                BOT_SCREEN_HEIGHT,
                L(wn_searched ? STR_WF_NONE_FOUND : STR_WF_NONE_YET),
                COLOR_HM_TEXT2, COLOR_HM_BG_TOP, &ui_font);
  draw_round_ring(VRAM_BOT_A, ROW_X - 3,
                  ROW_Y0 + anim_px(&wn_list.ring) - scroll - 3, ROW_W + 6,
                  ROW_H + 6, 11, 4, BOT_SCREEN_HEIGHT, g_accent);
  screen_present_bottom();
}

/* What a command is doing, drawn while it runs: the core is busy, so with the
 * CPU only, into the framebuffer on screen. */
static char wifi_job_title[64];
static const char *wifi_job_hint;
static int wifi_job_drawn;

static const char *wifi_progress(const WifiShared *w, u32 ms) {
  if (ms < 1000u || w->boot_step < WIFI_BOOT_DONE)
    return L(STR_WF_P_CHIP);
  if (w->htc_stage < WIFI_HTC_WMI)
    return L(STR_WF_P_FW);
  switch (w->conn_stage) {
    case WIFI_CONN_NONE:
      return L(STR_WF_P_LOOK);
    case WIFI_CONN_ASSOC:
      return L(STR_WF_P_JOIN);
    case WIFI_CONN_KEYS:
      return L(STR_WF_P_PASS);
    case WIFI_CONN_LINKED:
    case WIFI_CONN_DHCP:
      return L(STR_WF_P_ADDR);
    case WIFI_CONN_IP:
    case WIFI_CONN_ARP:
      return L(STR_WF_P_ROUTER);
    case WIFI_CONN_PING:
      return L(STR_WF_P_PING);
    default:
      return L(STR_WF_P_FINISH);
  }
}

static void wifi_progress_draw(const WifiShared *w, u32 ms) {
  static const s8 dx[8] = {0, 14, 20, 14, 0, -14, -20, -14};
  static const s8 dy[8] = {-20, -14, 0, 14, 20, 14, 0, -14};
  static const Color dim = {0x44, 0x44, 0x48};
  volatile u8 *fb = VRAM_BOT_A;
  const int sh = BOT_SCREEN_HEIGHT, cx = BOT_SCREEN_WIDTH / 2, cy = 136;
  if (!wifi_job_drawn) {
    wifi_job_drawn = 1;
    ui_wallpaper_rect(fb, 0, 0, BOT_SCREEN_WIDTH, sh, sh);
    ui_text_mid_fit(fb, cx, 34, sh, wifi_job_title, BOT_SCREEN_WIDTH - 24,
                    COLOR_WHITE, COLOR_HM_BG_TOP, &ui_bold);
    ui_text_mid(fb, cx, 214, sh, wifi_job_hint, COLOR_HM_TEXT2,
                COLOR_HM_BG_BOT, &ui_small);
  }
  ui_wallpaper_rect(fb, 0, 62, BOT_SCREEN_WIDTH, 24, sh);
  ui_text_mid_fit(fb, cx, 64, sh, wifi_progress(w, ms), BOT_SCREEN_WIDTH - 24,
                  COLOR_HM_TEXT2, COLOR_HM_BG_TOP, &ui_font);
  int lit = (int)(ms / 100u) % 8;
  ui_wallpaper_rect(fb, cx - 26, cy - 26, 52, 52, sh);
  for (int i = 0; i < 8; i++) {
    int age = (lit - i + 8) % 8;
    Color c = age == 0 ? g_accent : age < 3 ? COLOR_HM_TEXT2 : dim;
    draw_filled_round_rect(fb, cx + dx[i] - 3, cy + dy[i] - 3, 7, 7, 3, sh, c);
  }
  char t[16], *p = t;
  snd_u32(p, ms / 1000u);
  while (*p)
    p++;
  snd_cpy(p, " s");
  ui_wallpaper_rect(fb, 0, 176, BOT_SCREEN_WIDTH, 22, sh);
  ui_text_mid(fb, cx, 178, sh, t, COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_font);
  screen_present_bottom();
}

/* After waiting was stopped: the core is still on the command, so the screen
 * stays drawn directly until it is done. B leaves anyway. */
static int wifi_job_wait(WifiShared *w, u32 *waited) {
  u32 t0 = timer_ticks(), shown = 0xFFFFFFFFu, base = *waited;
  hm_str_copy(wifi_job_title, L(STR_WF_STILL));
  wifi_job_hint = L(STR_WF_LEAVE);
  wifi_job_drawn = 0;
  for (;;) {
    wifi_get(w);
    if (wifi_direct_off())
      return 1;
    u32 ms = timer_us_since(t0) / 1000u;
    *waited = base + ms;
    if (ms / 100u != shown) {
      shown = ms / 100u;
      wifi_progress_draw(w, base + ms);
    }
    if (get_keys_down() & BUTTON_B)
      return 0;
    ui_idle();
  }
}

/* A boot that scans and, given `ssid`, joins it. 1 once the core is done, 0
 * if B left first (the screen then still drawn directly), -1 without the
 * firmware on the card. */
static int wifi_job(WifiShared *w, const char *ssid, const char *pass) {
  int stop = 0;
  u32 waited = 0;
  if (!wifi_load_firmware(WIFI_FW_TYPE4))
    return -1;
  snd_cpy(snd_cpy(wifi_job_title,
                  L(ssid ? STR_WF_CONNECTING : STR_WF_SEARCHING)),
          ssid ? ssid : "");
  wifi_job_hint = L(STR_WF_WAIT);
  wifi_job_drawn = 0;
  if (ssid)
    wifi_request(ssid, pass);
  ui_sound_loading_start(0);
  wifi_run_draw = wifi_progress_draw;
  int done = wifi_run(w, 1, ssid ? WIFI_OPT_CONNECT | WIFI_OPT_STAY : 0u,
                      180000u, &stop, &waited, "");
  wifi_run_draw = 0;
  if (!done)
    done = wifi_job_wait(w, &waited);
  ui_sound_loading_stop();
  if (ssid)
    wifi_request_clear();
  if (!done)
    return 0;
  wifi_get(w);
  return 1;
}

static const char *wifi_reason(u32 r) {
  switch (r) {
    case 1: return L(STR_WF_R1);
    case 2: return L(STR_WF_R2);
    case 4: return L(STR_WF_R4);
    case 5: return L(STR_WF_R5);
    case 6: return L(STR_WF_R6);
    case 7: return L(STR_WF_R7);
    default: return "";
  }
}

/* Whether the chip came up and scanned; says so on the top screen if not. */
static int wifi_chip_ok(const WifiShared *w) {
  if (w->fw_assert)
    wifi_say(COLOR_RED, L(STR_WF_FW_STOPPED), 0, L(STR_WF_TRY), "");
  else if (w->wmi_event != 0x1001u)
    wifi_say(COLOR_RED, L(STR_WF_NO_START), 0, L(STR_WF_TRY),
             L(STR_WF_TEST_HINT));
  else
    return 1;
  return 0;
}

/* What a network's security is, when AuroraOS cannot join it. */
static const char *wifi_sec_text(u32 sec) {
  switch (sec) {
    case WIFI_SEC_WEP: return L(STR_WF_SEC_WEP);
    case WIFI_SEC_WPA1: return L(STR_WF_SEC_WPA1);
    case WIFI_SEC_WPA3: return L(STR_WF_SEC_WPA3);
    case WIFI_SEC_EAP: return L(STR_WF_SEC_EAP);
    case WIFI_SEC_TKIP: return L(STR_WF_SEC_TKIP);
    default: return L(STR_WF_SEC_OTHER);
  }
}

static void wifi_say_result(const WifiShared *w, const char *ssid) {
  char a[64], b[64], *p;
  a[0] = b[0] = '\0';
  if (!wifi_chip_ok(w))
    return;
  switch (w->conn_stage) {
    case WIFI_CONN_DONE:
    case WIFI_CONN_NOPING:
      p = wifi_ip(snd_cpy(a, L(STR_WF_ADDRESS)), w->ip);
      p = wifi_ip(snd_cpy(p, L(STR_WF_ROUTER)), w->gw);
      if (w->ping_ok) {
        p = snd_cpy(b, L(STR_WF_PING));
        snd_u32(p, w->ping_ok);
        p = snd_cpy(p + wifi_len(p), L(STR_WF_OF));
        snd_u32(p, w->ping_sent);
        p = snd_cpy(p + wifi_len(p), L(STR_WF_ANSWERED));
        snd_u32(p, (w->ping_best_us + 500u) / 1000u);
        snd_cpy(p + wifi_len(p), " ms");
      } else {
        snd_cpy(b, L(STR_WF_NO_PINGS));
      }
      wifi_say(COLOR_AURORA, L(STR_WF_CONNECTED), ssid, a, b);
      break;
    case WIFI_CONN_NODHCP:
      /* Reason 3 is the core's own disconnect at the end. */
      wifi_say(COLOR_ORANGE, L(STR_WF_NO_ADDR), ssid,
               L((w->conn_reason & 0xFFu) && (w->conn_reason & 0xFFu) != 3u
                     ? STR_WF_DROPPED
                     : STR_WF_NO_DHCP),
               L(STR_WF_TRY));
      break;
    case WIFI_CONN_FAILED:
      p = snd_cpy(a, L(STR_WF_REASON));
      snd_u32(p, w->conn_reason & 0xFFu);
      p = snd_cpy(p + wifi_len(p), " ");
      snd_cpy(p, wifi_reason(w->conn_reason & 0xFFu));
      wifi_say(COLOR_RED, L(STR_WF_NOT_JOINED), ssid, a, L(STR_WF_TRY));
      break;
    case WIFI_CONN_NOTFOUND:
      wifi_say(COLOR_RED, L(STR_WF_NOT_FOUND), ssid, L(STR_WF_24GHZ),
               L(STR_WF_CHANNELS));
      break;
    case WIFI_CONN_BADPASS:
      wifi_say(COLOR_RED, L(STR_WF_BADPASS), ssid, L(STR_WF_REFUSED),
               L(STR_WF_PICK_CHANGE));
      break;
    case WIFI_CONN_SECURED:
      if ((w->conn_stage == WIFI_CONN_SECURED) &&
          (w->sec == WIFI_SEC_WPA2 || w->sec == WIFI_SEC_OPEN))
        wifi_say(COLOR_ORANGE, L(STR_WF_NEEDS_PASS), ssid, L(STR_WF_PICK_TYPE),
                 "");
      else
        wifi_say(COLOR_ORANGE, L(STR_WF_CANNOT), ssid, wifi_sec_text(w->sec),
                 L(STR_WF_JOINS));
      break;
    case WIFI_CONN_KEYS:
      wifi_say(COLOR_ORANGE, L(STR_WF_KEYS), ssid, L(STR_WF_TRY), "");
      break;
    default:
      wifi_say(COLOR_ORANGE, L(STR_WF_EARLY), ssid, L(STR_WF_TRY), "");
      break;
  }
}

static int wifi_do_search(WifiShared *w) {
  wifi_say(COLOR_WHITE, L(STR_WF_SEARCHING_NETS), 0, L(STR_WF_20S), "");
  wifi_top_hint = "";
  wifi_top();
  wifi_top_hint = 0;
  int r = wifi_job(w, 0, 0);
  if (r < 0) {
    wifi_say(COLOR_RED, L(STR_WF_NO_FW), 0, L(STR_WF_REOPEN), "");
    return 1;
  }
  if (!r)
    return 0;
  if (!wifi_chip_ok(w))
    return 1;
  wn_searched = 1;
  wn_build(w);
  char a[32], *p = a;
  int n = 0;
  for (int i = 0; i < wn_count; i++)
    n += wn[i].rssi != 0;
  snd_u32(p, (u32)n);
  snd_cpy(p + wifi_len(p), L(n == 1 ? STR_WF_FOUND1 : STR_WF_FOUNDN));
  wifi_say(n ? COLOR_AURORA : COLOR_ORANGE, n ? a : L(STR_WF_NONE_FOUND), 0,
           L(n ? STR_WF_PICK_YOURS : STR_WF_HIDDEN), "");
  return 1;
}

static int wifi_connect(WifiShared *w, const char *ssid, const char *pass,
                        int saved);

/* A secured network: its password on the keyboard, kept with it, then the
 * join. 0 when B left a command still running. */
static int wifi_password(WifiShared *w, const char *ssid) {
  static char pass[WIFI_PASS_MAX];
  int r = 1;
  pass[0] = '\0';
  int pidx = wifi_profile_find(ssid);
  if (pidx >= 0)
    hm_str_copy(pass, wifi_profiles[pidx].pass);
  wifi_say(COLOR_WHITE, L(STR_WF_PASS_FOR), ssid, L(STR_WF_CAPS), "");
  wifi_top_hint = L(STR_WF_KB_HINT);
  anim_transition(ANIM_PUSH, ANIM_BOTH);
  wifi_top();
  int ok = keyboard_edit(pass, WIFI_PASS_MAX, KB_PASSWORD,
                         L(STR_WF_PASSWORD), g_accent);
  anim_transition(ANIM_POP, ANIM_BOTH);
  wifi_top_hint = 0;
  while (get_keys() & (BUTTON_B | BUTTON_A | BUTTON_START | BUTTON_SELECT))
    ui_idle();
  get_keys_down();
  int n = (int)wifi_len(pass);
  if (!ok)
    wifi_say_saved();
  else if (n < 8 || n > 64)
    wifi_say(COLOR_ORANGE, L(STR_WF_PASS_LEN), 0, L(STR_WF_PASS_HEX), "");
  else
    r = wifi_connect(w, ssid, pass, wifi_saved_store(ssid, pass));
  wifi_wipe(pass, sizeof(pass));
  wn_add_saved();
  return r;
}

/* 0 when B left a command still running. force_edit=1 opens the keyboard even
 * for a saved secured network (X button) so its password can be updated. */
static int wifi_do_pick(WifiShared *w, int i, int force_edit) {
  static char ssid[33];
  hm_str_copy(ssid, wn[i].ssid);
  if (wn[i].secured && wifi_sec_tag(wn[i].sec)) {
    wifi_say(COLOR_ORANGE, L(STR_WF_CANNOT), ssid,
             wifi_sec_text((u32)wn[i].sec), L(STR_WF_JOINS));
    return 1;
  }
  int pidx = wifi_profile_find(ssid);
  if (!force_edit && pidx >= 0) {
    /* Already saved: switch active network and connect immediately. */
    static char pass[WIFI_PASS_MAX];
    hm_str_copy(pass, wifi_profiles[pidx].pass);
    int r = wifi_connect(w, ssid, pass, wifi_saved_store(ssid, pass));
    wifi_wipe(pass, sizeof(pass));
    wn_add_saved();
    return r;
  }
  if (wn[i].secured)
    return wifi_password(w, ssid);
  return wifi_connect(w, ssid, "", wifi_saved_store(ssid, ""));
}

static int wifi_connect(WifiShared *w, const char *ssid, const char *pass,
                        int saved) {
  wifi_say(COLOR_WHITE, L(STR_WF_CONNECTING), ssid, L(STR_WF_30S),
           saved ? "" : L(STR_WF_NOT_SAVED));
  wifi_top_hint = "";
  wifi_top();
  wifi_top_hint = 0;
  int r = wifi_job(w, ssid, pass);
  if (r < 0) {
    wifi_say(COLOR_RED, L(STR_WF_NO_FW), 0, L(STR_WF_REOPEN), "");
    return 1;
  }
  if (!r)
    return 0;
  if (w->bss_count) {
    wn_searched = 1;
    wn_build(w);
  }
  wifi_say_result(w, ssid);
  return 1;
}

int wifi_net_join(char *ssid, int ssid_size, char *why, int why_size,
                  void (*tick)(u32 ms)) {
  static WifiShared w;
  wifi_saved_load();
  wifi_kv(wifi_saved_ssid, "", ssid, ssid_size);
  if (!wifi_saved_ssid[0]) {
    wifi_kv("no network saved: pick one in Settings > Wi-Fi", "", why,
            why_size);
    return 0;
  }
  if (!wifi_direct_off()) {
    wifi_kv("the Wi-Fi chip is still busy", "", why, why_size);
    return 0;
  }
  if (!wifi_load_firmware(WIFI_FW_TYPE4)) {
    wifi_kv("no Wi-Fi firmware in /Aurora/wifi (Settings > Wi-Fi copies it)",
            "", why, why_size);
    return 0;
  }
  wifi_request(wifi_saved_ssid, wifi_saved_pass);
  wifi_direct_on();
  wifi_boot(WIFI_OPT_CONNECT | WIFI_OPT_STAY);
  int done = wifi_wait(tick, 180000u);
  wifi_direct_off();
  wifi_request_clear();
  if (!done) {
    wifi_kv("the Wi-Fi chip did not finish in time", "", why, why_size);
    return 0;
  }
  wifi_get(&w);
  if (w.session)
    return 1;
  wifi_join_why(&w, wifi_saved_ssid, why, (u32)why_size);
  return 0;
}

static void wifi_screen(void) {
  static WifiShared w;
  int sel = 0;
  u32 frame_at = 0;
  wifi_saved_load();
  if (!wn_searched)
    wn_count = 0;
  wn_drop_unseen();
  wn_add_saved();
  wifi_say_saved();
  if (!fwdump_present()) {
    wifi_say(COLOR_ORANGE, L(STR_WF_NO_FW), 0, L(STR_WF_CAN_COPY), "");
    wifi_top();
    anim_list_jump(&wn_list, sel);
    wifi_paint();
    if (fv_confirm(L(STR_WF_FW_REQUIRED), L(STR_WF_COPY_Q), L(STR_YES),
                   L(STR_NOT_NOW)) &&
        fwdump_run())
      wifi_say(COLOR_WHITE, L(STR_WF_COPIED), 0, L(STR_WF_SEARCH_PICK), "");
  }
  wifi_top();
  anim_list_jump(&wn_list, sel);
  wifi_paint();
  for (;;) {
    u32 k = get_keys_down();
    int prev = sel, activate = 0, tx, ty;
    if ((k & BUTTON_DUP) && sel > 0)
      sel--;
    if ((k & BUTTON_DDOWN) && sel < wn_list.count - 1)
      sel++;
    if (touch_tap(&tx, &ty)) {
      int top = anim_list_top(&wn_list, sel);
      for (int r = 0; r < SET_VISIBLE && top + r < wn_list.count; r++) {
        int y = ROW_Y0 + r * ROW_STEP;
        if (touch_in(tx, ty, ROW_X - 3, y - 3, ROW_W + 6, ROW_H + 6)) {
          sel = top + r;
          activate = 1;
          break;
        }
      }
    }
    if (sel != prev) {
      if (!activate)
        ui_sound_move();
      anim_list_to(&wn_list, sel);
      if (!anim_list_moving(&wn_list))
        wifi_paint();
    }
    int redraw = 0;
    if ((k & BUTTON_A) || activate) {
      ui_sound_select();
      if (!(sel == 0 ? wifi_do_search(&w) : wifi_do_pick(&w, sel - 1, 0))) {
        wifi_direct_off(); /* stays direct while the core is busy */
        return;
      }
      redraw = 1;
    }
    if ((k & BUTTON_X) && sel > 0 && wn[sel - 1].secured) {
      ui_sound_select();
      if (!wifi_do_pick(&w, sel - 1, 1)) {
        wifi_direct_off();
        return;
      }
      redraw = 1;
    }
    if ((k & BUTTON_Y) && sel > 0 && wifi_profile_find(wn[sel - 1].ssid) >= 0) {
      static char was[33];
      ui_sound_select();
      hm_str_copy(was, wn[sel - 1].ssid);
      if (wifi_saved_forget_one(was)) {
        wn_drop_unseen();
        wn_add_saved();
        wifi_say(COLOR_WHITE, L(STR_WF_FORGOT), was, "", "");
      } else {
        wifi_say(COLOR_RED, L(STR_WF_SD_FAIL), 0, "", "");
      }
      redraw = 1;
    }
    if (redraw) {
      if (sel > wn_list.count - 1)
        sel = wn_list.count - 1;
      wifi_top();
      anim_list_jump(&wn_list, sel);
      wifi_paint();
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      return;
    }
    int ms = anim_frame(&frame_at);
    if (ms && anim_list_step(&wn_list, ms))
      wifi_paint();
    ui_idle();
  }
}

static const char *wifi_saved_name(void) {
  wifi_saved_load();
  return wifi_saved_ssid;
}

static const SetupWifi setup_wifi = {wifi_screen, wifi_saved_name};

/* GPU Test. GPL-2.0: part of the PICA200 driver (docs/gpu.md "License and
 * credits").
 *
 * The framebuffers start at 0x18300000, so the first VRAM bank is free for
 * the blit test. */

#define GPU_SCRATCH 0x18000000u

static const char *const gpu_step_names[] = {
    "NONE", "CLOCK", "QUIESCE", "IDLE", "ID", "ARMED", "STARTED", "DONE"};
static const char *const gpu_err_names[] = {"ok", "NOINIT", "BADARG", "TIMEOUT",
                                            "BUSY"};

/* A recognisable gradient to blit. The framebuffer is column-major. */
static void gpu_paint_scratch(void) {
  volatile u8 *s = (volatile u8 *)GPU_SCRATCH;
  for (int col = 0; col < TOP_SCREEN_WIDTH; col++) {
    u8 r = (u8)(col * 255 / (TOP_SCREEN_WIDTH - 1));
    for (int row = 0; row < TOP_SCREEN_HEIGHT; row++) {
      u32 o = (u32)(col * TOP_SCREEN_HEIGHT + row) * BYTES_PER_PIXEL;
      s[o + 0] = (u8)(row * 255 / (TOP_SCREEN_HEIGHT - 1)); /* b */
      s[o + 1] = 0x30;                                      /* g */
      s[o + 2] = r;                                         /* r */
    }
  }
}


static u32 bench_op_us = 0;   /* one GPU round trip, however small the work */
static u32 bench_cpu_us = 0;  /* CPU filling the bottom screen with a shade */
static u32 bench_psc_us = 0;  /* GPU doing a whole-screen solid fill */
static u32 bench_blit_us = 0; /* GPU moving a finished screen to the panel */
static u32 bench_bg_us = 0;   /* painting the background from its cache */
static u32 bench_patch_us = 0;/* one list-row background patch */
static u32 bench_card_us = 0; /* one list-row card, the gradient round rect */

extern void os_mpu_enable(void);

static int mpu_on;

/* CP15 c1: bit 0 MPU, bit 2 D-cache, bit 12 I-cache. c2 (cacheable) and c3
 * (bufferable) hold a bit per region; c6,n is region n's base, size and
 * enable. */
static u32 cp15_c1(void) {
  u32 v;
  __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
  return v;
}
static u32 cp15_c2(void) {
  u32 v;
  __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(v));
  return v;
}
static u32 cp15_c3(void) {
  u32 v;
  __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(v));
  return v;
}
static u32 cp15_region(int n) {
  u32 v = 0;
  switch (n) {
    case 0: __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(v)); break;
    case 1: __asm__ volatile("mrc p15, 0, %0, c6, c1, 0" : "=r"(v)); break;
    case 2: __asm__ volatile("mrc p15, 0, %0, c6, c2, 0" : "=r"(v)); break;
    case 3: __asm__ volatile("mrc p15, 0, %0, c6, c3, 0" : "=r"(v)); break;
    case 4: __asm__ volatile("mrc p15, 0, %0, c6, c4, 0" : "=r"(v)); break;
    case 5: __asm__ volatile("mrc p15, 0, %0, c6, c5, 0" : "=r"(v)); break;
    case 6: __asm__ volatile("mrc p15, 0, %0, c6, c6, 0" : "=r"(v)); break;
    default: __asm__ volatile("mrc p15, 0, %0, c6, c7, 0" : "=r"(v)); break;
  }
  return v;
}

static void gpu_run_bench(void) {
  const u32 back = (u32)VRAM_BOT_BACK;
  u32 t0;

  if (!timer_calibrated())
    return;

  /* 64 tiny blits: what remains is the cost of any GPU request. */
  t0 = timer_ticks();
  for (int i = 0; i < 64; i++)
    gpu_texcopy(back, back + 0x1000u, 16u);
  bench_op_us = timer_us_since(t0) / 64u;

  t0 = timer_ticks();
  draw_vgradient(VRAM_BOT_A, 0, 0, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
                 BOT_SCREEN_HEIGHT, COLOR_HM_BG_TOP, COLOR_HM_BG_BOT);
  bench_cpu_us = timer_us_since(t0);

  t0 = timer_ticks();
  gpu_fill(back, back + BOT_FB_SIZE, 0x00161616u, GPU_FILL_24);
  bench_psc_us = timer_us_since(t0);

  t0 = timer_ticks();
  gpu_texcopy(back, (u32)VRAM_BOT_PHYS, BOT_FB_SIZE);
  bench_blit_us = timer_us_since(t0);

  t0 = timer_ticks();
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  bench_bg_us = timer_us_since(t0);

  t0 = timer_ticks();
  ui_patch_round_rect(VRAM_BOT_A, 10, 40, 300, 30, 8, 2, BOT_SCREEN_HEIGHT);
  bench_patch_us = timer_us_since(t0);

  t0 = timer_ticks();
  draw_gradient_round_rect(VRAM_BOT_A, 10, 40, 300, 30, 8, BOT_SCREEN_HEIGHT,
                           COLOR_HM_SLOT_TOP, COLOR_HM_SLOT_BOT);
  bench_card_us = timer_us_since(t0);
}

static void gputest_draw(const GpuShared *g, const char *last, int lastok) {
  clear_screen(VRAM_BOT_A, BOT_FB_SIZE, COLOR_HM_BG);
  draw_string(VRAM_BOT_A, 8, 6, BOT_SCREEN_HEIGHT, L(STR_GPU_TEST),
              COLOR_HM_TEXT2, COLOR_HM_BG);

  char line[48], num[16], *p;
  int y = 28;

  p = snd_cpy(line, "core v");
  snd_u32(num, audio_version());
  p = snd_cpy(p, num);
  p = snd_cpy(p, "  gpu ");
  p = snd_cpy(p, gpu_alive() ? (g->ready ? "ready" : "seen") : "---");
  draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line,
              g->ready ? COLOR_AURORA : COLOR_ORANGE, COLOR_HM_BG);
  y += 18;

  p = snd_cpy(line, "HW ID ");
  snd_hex(num, g->hw_id);
  p = snd_cpy(p, num);
  int id_ok = g->hw_id != 0 && g->hw_id != 0xFFFFFFFF;
  draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line,
              id_ok ? COLOR_AURORA : COLOR_ORANGE, COLOR_HM_BG);
  y += 18;

  p = snd_cpy(line, "step ");
  p = snd_cpy(p, g->step < 8 ? gpu_step_names[g->step] : "?");
  p = snd_cpy(p, "  err ");
  p = snd_cpy(p, g->err < 5 ? gpu_err_names[g->err] : "?");
  draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line,
              g->err ? COLOR_ORANGE : COLOR_HM_TEXT2, COLOR_HM_BG);
  y += 18;

  p = snd_cpy(line, "busy ");
  snd_hex(num, g->busy_before);
  p = snd_cpy(p, num);
  *p++ = '>';
  snd_hex(num, g->busy_after);
  snd_cpy(p, num);
  draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_HM_TEXT2,
              COLOR_HM_BG);
  y += 18;

  p = snd_cpy(line, "ctl ");
  snd_hex(num, g->ctl_after);
  p = snd_cpy(p, num);
  p = snd_cpy(p, " wait ");
  snd_u32(num, g->waits);
  p = snd_cpy(p, num);
  p = snd_cpy(p, " ops ");
  snd_u32(num, g->ops);
  snd_cpy(p, num);
  draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_HM_TEXT2,
              COLOR_HM_BG);
  y += 18;

  if (last) {
    p = snd_cpy(line, "last: ");
    snd_cpy(p, last);
    draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line,
                lastok ? COLOR_AURORA : COLOR_ORANGE, COLOR_HM_BG);
  }

  if (bench_op_us || bench_cpu_us) {
    p = snd_cpy(line, "op ");
    snd_u32(num, bench_op_us);
    p = snd_cpy(p, num);
    p = snd_cpy(p, "us  psc ");
    snd_u32(num, bench_psc_us);
    p = snd_cpy(p, num);
    p = snd_cpy(p, "us");
    draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_AURORA,
                COLOR_HM_BG);
    y += 14;
    p = snd_cpy(line, "cpu bg ");
    snd_u32(num, bench_cpu_us);
    p = snd_cpy(p, num);
    p = snd_cpy(p, "us  blit ");
    snd_u32(num, bench_blit_us);
    p = snd_cpy(p, num);
    snd_cpy(p, "us");
    draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_AURORA,
                COLOR_HM_BG);
    y += 14;
    p = snd_cpy(line, "bg paint ");
    snd_u32(num, bench_bg_us);
    p = snd_cpy(p, num);
    p = snd_cpy(p, "us  edge ");
    snd_u32(num, bench_patch_us);
    p = snd_cpy(p, num);
    p = snd_cpy(p, "us  card ");
    snd_u32(num, bench_card_us);
    p = snd_cpy(p, num);
    snd_cpy(p, "us");
    draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_AURORA,
                COLOR_HM_BG);
  }

  y += 16;
  p = snd_cpy(line, mpu_on ? "on  c1 " : "OFF c1 ");
  snd_hex(num, cp15_c1());
  p = snd_cpy(p, num);
  p = snd_cpy(p, " c2 ");
  snd_hex(num, cp15_c2());
  p = snd_cpy(p, num);
  p = snd_cpy(p, " c3 ");
  snd_hex(num, cp15_c3());
  snd_cpy(p, num);
  draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_WHITE,
              COLOR_HM_BG);
  for (int grp = 0; grp < 4; grp++) {
    y += 14;
    p = line;
    for (int i = 0; i < 2; i++) {
      snd_hex(num, cp15_region(grp * 2 + i));
      p = snd_cpy(p, num);
      p = snd_cpy(p, " ");
    }
    *p = 0;
    draw_string(VRAM_BOT_A, 8, y, BOT_SCREEN_HEIGHT, line, COLOR_WHITE,
                COLOR_HM_BG);
  }

  draw_string(VRAM_BOT_A, 8, BOT_SCREEN_HEIGHT - 15, BOT_SCREEN_HEIGHT,
              "X:Fill Y:Blit L:Bench R:Render B:Back", COLOR_HM_TEXT2,
              COLOR_HM_BG);
  screen_present_bottom();
}

/* Whether the GPU came up with the boot or later, and when. */
static int gpu_up, gpu_tries;
static u32 gpu_late_ms;

/* When each step of this boot ended, in timer ticks, for GPU Test. */
enum {
  BT_START, BT_CORE, BT_UI, BT_WAIT, BT_GPU, BT_VSYNC, BT_CONFIG, BT_BG,
  BT_APPS, BT_MENU, BT_COUNT
};
static u32 boot_t[BT_COUNT];
static const char *const boot_names[BT_COUNT] = {
    "", "core", "ui", "wait", "gpu", "vsync", "config", "bg", "apps", "menu"};

static void boot_mark(int i) { boot_t[i] = timer_ticks(); }

static u32 boot_ms(u32 from, u32 to) {
  return (u32)(((unsigned long long)(to - from) * 1000u) / timer_hz());
}

/* Appends lines on how long each step of the boot took and how the ARM11 core
 * and the GPU started. */
static void core_status(char *p, char *end) {
  char line[200], num[12], *q = line;
  int ms = audio_ready_ms();
  q = snd_cpy(q, "\nBoot ");
  snd_u32(num, boot_ms(boot_t[BT_START], boot_t[BT_MENU]));
  q = snd_cpy(q, num);
  q = snd_cpy(q, " ms:");
  for (int i = BT_CORE; i < BT_COUNT; i++) {
    q = snd_cpy(q, i == BT_VSYNC ? "\n" : (i == BT_CORE ? " " : ", "));
    q = snd_cpy(q, boot_names[i]);
    q = snd_cpy(q, " ");
    snd_u32(num, boot_ms(boot_t[i - 1], boot_t[i]));
    q = snd_cpy(q, num);
  }
  if (ms < 0) {
    q = snd_cpy(q, "\nCore not answering yet");
  } else if (ms == 0) {
    q = snd_cpy(q, "\nCore already running");
  } else {
    snd_u32(num, (u32)ms);
    q = snd_cpy(q, "\nCore answered after ");
    q = snd_cpy(q, num);
    q = snd_cpy(q, " ms");
  }
  if (!gpu_up) {
    q = snd_cpy(q, ", GPU off");
  } else if (!gpu_late_ms) {
    q = snd_cpy(q, ", GPU at boot");
  } else {
    snd_u32(num, gpu_late_ms);
    q = snd_cpy(q, ", GPU from ");
    q = snd_cpy(q, num);
    q = snd_cpy(q, " ms");
  }
  for (q = line; *q && p < end - 1;)
    *p++ = *q++;
  *p = 0;
}

static void gputest_top(void) {
  char st[480], *line = st, *e = st;
  int y = 124;
  anim_status(st, (int)sizeof(st));
  while (*e)
    e++;
  core_status(e, st + sizeof(st));
  {
    /* The 3D slider's last picture: how long it took to put together. */
    u32 nc, np, us;
    char num[12];
    ui3d_stats(&nc, &np, &us);
    while (*e)
      e++;
    if (e + 72 < st + sizeof(st)) {
      if (e > st && e[-1] != '\n')
        *e++ = '\n';
      e = snd_cpy(e, "3D layers ");
      snd_u32(num, nc);
      e = snd_cpy(e, num);
      e = snd_cpy(e, ", eyes ");
      snd_u32(num, np);
      e = snd_cpy(e, num);
      e = snd_cpy(e, ", last ");
      snd_u32(num, us);
      e = snd_cpy(e, num);
      snd_cpy(e, " us");
    }
  }
  hm_top_static();
  ui_icon(VRAM_TOP_LA, (TOP_SCREEN_WIDTH - 64) / 2, 30, 64, TOP_SCREEN_HEIGHT,
          ASSET_ICON_MONITOR_64, icon_boot_bits, COLOR_WHITE);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, 98, TOP_SCREEN_HEIGHT,
              L(STR_GPU_TEST), COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  for (char *p = st;; p++) {
    if (*p == '\n' || !*p) {
      char end = *p;
      *p = 0;
      ui_text_mid_fit(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, y, TOP_SCREEN_HEIGHT,
                      line, TOP_SCREEN_WIDTH - 24, COLOR_HM_TEXT2,
                      COLOR_HM_BG_BOT, &ui_small);
      y += 16;
      line = p + 1;
      if (!end)
        break;
    }
  }
  screen_present_top();
}

static void gpu_test_run(void);

/* Flat while it runs: it starts the GPU again and times plain presents. */
static void gpu_test_screen(void) {
  ui3d_suspend(1);
  gpu_test_run();
  ui3d_suspend(0);
}

static void gpu_test_run(void) {
  gputest_top();
  static GpuShared g;
  const char *last = 0;
  int lastok = 0;
  static const u32 fill_colors[] = {0x00301060u, 0x00104030u, 0x00603010u};
  int fill_idx = 0;

  int ok = gpu_init(); /* keeps the vsync method, so the top shows the boot's */
  gpu_get(&g);
  last = ok ? "init" : "init failed";
  lastok = ok;
  gputest_draw(&g, last, lastok);

  while (1) {
    u32 k = get_keys_down();

    if (k & BUTTON_A) {
      ui_sound_select();
      lastok = gpu_init();
      anim_vsync_setup(1); /* measured again, and the present counts restart */
      gputest_top();
      last = lastok ? "init" : "init failed";
    } else if (k & BUTTON_X) {
      /* Straight to the panel, so it shows without a present. */
      lastok = gpu_clear_fb(gpu_front(0), TOP_FB_SIZE, fill_colors[fill_idx]);
      fill_idx = (fill_idx + 1) % 3;
      last = lastok ? "PSC fill" : "PSC fill failed";
    } else if (k & BUTTON_Y) {
      gpu_paint_scratch();
      lastok = gpu_texcopy(GPU_SCRATCH, gpu_front(0), TOP_FB_SIZE);
      last = lastok ? "PPF blit" : "PPF blit failed";
    } else if (k & BUTTON_L) {
      gpu_run_bench();
      last = "benchmark";
      lastok = 1;
    } else if (k & BUTTON_R) {
      render_test_screen();
      gputest_top();
      last = "render test";
      lastok = 1;
    } else if (k & BUTTON_B) {
      ui_sound_back();
      return;
    } else {
      ui_idle();
      continue;
    }

    gpu_get(&g);
    gputest_draw(&g, last, lastok);
  }
}

static char *about_u32(char *p, u32 v) {
  char tmp[12];
  int n = 0;
  if (!v)
    *p++ = '0';
  while (v) {
    tmp[n++] = (char)('0' + v % 10u);
    v /= 10u;
  }
  while (n--)
    *p++ = tmp[n];
  return p;
}

static char *about_str(char *p, const char *s) {
  while (*s)
    *p++ = *s++;
  return p;
}

/* 2^21 sectors to a GB, so this is a shift rather than a 64-bit divide. */
static char *about_gb(char *p, unsigned long long sectors) {
  u32 tenths = (u32)((sectors * 10ull + (1ull << 20)) >> 21);
  p = about_u32(p, tenths / 10u);
  *p++ = '.';
  *p++ = (char)('0' + tenths % 10u);
  return p;
}

#define ABOUT_ROWS 5
#define ABOUT_Y    14
#define ABOUT_STEP 32

static void about_top(void) {
  volatile u8 *fb = VRAM_TOP_LA;
  const int sh = TOP_SCREEN_HEIGHT;
  static const char *const credits[] = {
      "Wi-Fi driver: Octoblimp (GPL-2.0)",
      "GPU driver: Linux 3DS PICA200 (GPL-2.0)",
      "Clock switch: fastboot3DS, libn3ds (GPL-3.0)",
      "Font: Figtree (SIL OFL 1.1)",
  };

  ui_wallpaper(fb, TOP_SCREEN_WIDTH, sh, sh);
  hm_status_bar();
  ui_icon(fb, (TOP_SCREEN_WIDTH - 64) / 2, 30, 64, sh, ASSET_ICON_INFO_64,
          icon_settings_bits, g_accent);
  ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, 98, sh, "AuroraOS", COLOR_WHITE,
              COLOR_HM_BG_BOT, &ui_title);
  ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, 124, sh, AURORA_VERSION,
              COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_font);
  draw_gradient_round_rect(fb, 40, 150, TOP_SCREEN_WIDTH - 80, 82, 11, sh,
                           COLOR_PANEL_TOP, COLOR_PANEL_BOT);
  for (int i = 0; i < 4; i++)
    ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, 157 + i * 18, sh, credits[i],
                COLOR_WHITE, COLOR_PANEL_TOP, &ui_small);
  screen_present_top();
}

#define ABOUT_BTN_W  136
#define ABOUT_BTN_H  36
#define ABOUT_BTN_Y  (BOT_SCREEN_HEIGHT - ABOUT_BTN_H - 12)
#define ABOUT_MORE_X 12
#define ABOUT_BACK_X (BOT_SCREEN_WIDTH - 12 - ABOUT_BTN_W)

static void about_button(int x, const char *label, int primary) {
  static const Color ink_dark = {0x12, 0x12, 0x16};
  volatile u8 *fb = VRAM_BOT_A;
  const int sh = BOT_SCREEN_HEIGHT;

  if (primary)
    draw_filled_round_rect(fb, x, ABOUT_BTN_Y, ABOUT_BTN_W, ABOUT_BTN_H, 10, sh,
                           g_accent);
  else
    draw_gradient_round_rect(fb, x, ABOUT_BTN_Y, ABOUT_BTN_W, ABOUT_BTN_H, 10,
                             sh, COLOR_HM_SLOT_TOP, COLOR_HM_SLOT_BOT);
  ui_text_mid(fb, x + ABOUT_BTN_W / 2,
              ABOUT_BTN_Y + (ABOUT_BTN_H - ui_th(&ui_bold)) / 2, sh, label,
              primary ? ink_dark : COLOR_WHITE,
              primary ? g_accent : COLOR_HM_SLOT, &ui_bold);
}

static void about_bottom(const char *sd) {
  static const Color rule = {0x30, 0x30, 0x34};
  volatile u8 *fb = VRAM_BOT_A;
  const int sh = BOT_SCREEN_HEIGHT;
  const int px = 12, pw = BOT_SCREEN_WIDTH - 24;
  const int ph = 12 + (ABOUT_ROWS - 1) * ABOUT_STEP + ui_th(&ui_font) + 12;
  const char *label[ABOUT_ROWS] = {L(STR_VERSION), L(STR_CONSOLE),
                                   L(STR_BATTERY), L(STR_SD_CARD),
                                   L(STR_LICENSE)};
  const char *value[ABOUT_ROWS];
  char bat[40], *p = bat;
  int pct = battery_percent();

  if (pct < 0) {
    p = about_str(p, "---");
  } else {
    p = about_u32(p, (u32)pct);
    *p++ = '%';
    if (battery_charging() > 0) {
      p = about_str(p, ", ");
      p = about_str(p, L(STR_CHARGING));
    }
  }
  *p = 0;

  value[0] = AURORA_VERSION;
  value[1] = aurora_is_new3ds() ? "New 3DS/2DS" : "Old 3DS/2DS";
  value[2] = bat;
  value[3] = sd;
  value[4] = "GPL-3.0";

  ui_wallpaper(fb, BOT_SCREEN_WIDTH, sh, sh);
  draw_gradient_round_rect(fb, px, ABOUT_Y, pw, ph, 12, sh, COLOR_PANEL_TOP,
                           COLOR_PANEL_BOT);
  for (int i = 0; i < ABOUT_ROWS; i++) {
    int y = ABOUT_Y + 12 + i * ABOUT_STEP;
    if (i)
      draw_filled_rect(fb, px + 12, y - 8, pw - 24, 1, sh, rule);
    ui_text(fb, px + 14, y, sh, label[i], COLOR_HM_TEXT2, COLOR_PANEL_TOP,
            &ui_font);
    ui_text(fb, px + pw - 14 - ui_tw(&ui_font, value[i]), y, sh, value[i],
            COLOR_WHITE, COLOR_PANEL_TOP, &ui_font);
  }
  about_button(ABOUT_MORE_X, L(STR_MORE_INFO), 1);
  about_button(ABOUT_BACK_X, L(STR_BACK), 0);
  screen_present_bottom();
}

/* The printed serial lives in encrypted NAND, so More Info shows the eMMC CID
 * instead. */
#define INFO_ROWS 4
#define INFO_X    50
#define INFO_Y    100
#define INFO_STEP 30
#define INFO_W    (TOP_SCREEN_WIDTH - 2 * INFO_X)

typedef struct {
  u32 asset;
  const char *name;
  const char *role;
} Person;

static const Person team[] = {
    {ASSET_PERSON_DISLOPIK_40, "DisLoPik", "CEO"},
    {ASSET_PERSON_STAR_40,     "Star",     "Founder"},
    {ASSET_PERSON_ATEXBG_40,   "AtexBg",   "Low-level Developer"},
    {ASSET_PERSON_SAIITANAA_40,"Saiitanaa","Low-level Developer"},
    {ASSET_PERSON_CRACKY_40,   "Cracky",   "Low-level Developer"},
    {ASSET_PERSON_KYAERO_40,   "Kyaero",   "Interface Designer"},
    {ASSET_PERSON_SECRET_40,   "Secret",   "Drivers and GPIO"},
    {ASSET_PERSON_LEWECK_40,   "LeweckBanana", "Song Artist"},
};

#define TEAM_COUNT ((int)(sizeof(team) / sizeof(team[0])))
#define TEAM_X     16
#define TEAM_Y0    8
#define TEAM_STEP  45
#define TEAM_AV    40
#define TEAM_VISIBLE 5
#define TEAM_MAX_SCROLL (TEAM_COUNT - TEAM_VISIBLE)

/* The eMMC CID as GodMode9 prints it: the 16 bytes in order. `out` takes 33
 * bytes. */
static const char *info_cid(char *out) {
  static const char digits[] = "0123456789ABCDEF";
  u8 cid[16];

  if (!sdmmc_nand_cid(cid))
    return L(STR_NOT_AVAILABLE);
  for (int i = 0; i < 16; i++) {
    out[i * 2] = digits[cid[i] >> 4];
    out[i * 2 + 1] = digits[cid[i] & 0xF];
  }
  out[32] = 0;
  return out;
}

static void info_top(void) {
  static const Color rule = {0x30, 0x30, 0x34};
  volatile u8 *fb = VRAM_TOP_LA;
  const int sh = TOP_SCREEN_HEIGHT;
  const char *label[INFO_ROWS] = {L(STR_VERSION), L(STR_SOFTWARE_UPDATE),
                                  L(STR_EMMC_CID), L(STR_DEVICE)};
  const char *value[INFO_ROWS];
  char cid[33];

  value[0] = AURORA_VERSION;
  value[1] = L(STR_UPDATE_SUPPORTED);
  value[2] = info_cid(cid);
  value[3] = aurora_is_new3ds() ? "New Nintendo 3DS" : "Nintendo 3DS";

  ui_wallpaper(fb, TOP_SCREEN_WIDTH, sh, sh);
  hm_status_bar();
  draw_filled_round_rect(fb, INFO_X, 46, INFO_W, 38, 10, sh, COLOR_HM_BAR);
  ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, 46 + (38 - ui_th(&ui_bold)) / 2, sh,
              "Aurora for Nintendo 3DS", COLOR_WHITE, COLOR_HM_BAR, &ui_bold);

  for (int i = 0; i < INFO_ROWS; i++) {
    char shown[64];
    int y = INFO_Y + i * INFO_STEP;
    int lw = ui_tw(&ui_font, label[i]);
    int avail = INFO_W - lw - 16;
    /* The CID is 32 characters, which only fits at the smaller size. */
    const Font *vf = ui_tw(&ui_font, value[i]) > avail ? &ui_small : &ui_font;

    if (i)
      draw_filled_rect(fb, INFO_X, y - 8, INFO_W, 1, sh, rule);
    ui_text(fb, INFO_X, y, sh, label[i], COLOR_WHITE, COLOR_HM_BG_BOT,
            &ui_font);
    ui_fit(shown, (int)sizeof(shown), vf, value[i], avail);
    ui_text(fb, INFO_X + INFO_W - ui_tw(vf, shown),
            y + (ui_th(&ui_font) - ui_th(vf)) / 2, sh, shown, COLOR_HM_TEXT2,
            COLOR_HM_BG_BOT, vf);
  }
  ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, sh - 24, sh,
              L(STR_ABOUT_SCROLL_HINT),
              COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_small);
  screen_present_top();
}

static void info_bottom(int scroll) {
  volatile u8 *fb = VRAM_BOT_A;
  const int sh = BOT_SCREEN_HEIGHT;

  ui_wallpaper(fb, BOT_SCREEN_WIDTH, sh, sh);
  draw_gradient_round_rect(fb, 8, 2, BOT_SCREEN_WIDTH - 16, sh - 6, 14, sh,
                           COLOR_PANEL_TOP, COLOR_PANEL_BOT);
  for (int i = scroll; i < TEAM_COUNT && i < scroll + TEAM_VISIBLE; i++) {
    int y = TEAM_Y0 + (i - scroll) * TEAM_STEP;
    /* A disc under the face, so the row still reads without the asset pack. */
    draw_filled_round_rect(fb, TEAM_X, y, TEAM_AV, TEAM_AV, TEAM_AV / 2, sh,
                           COLOR_HM_SLOT);
    ui_icon(fb, TEAM_X, y, TEAM_AV, sh, team[i].asset, 0, COLOR_WHITE);
    ui_text(fb, TEAM_X + TEAM_AV + 14, y + 2, sh, team[i].name, COLOR_WHITE,
            COLOR_PANEL_TOP, &ui_bold);
    ui_text(fb, TEAM_X + TEAM_AV + 14, y + 22, sh, team[i].role,
            COLOR_HM_TEXT2, COLOR_PANEL_TOP, &ui_small);
  }
  screen_present_bottom();
}

static void info_screen(void) {
  int scroll = 0, touch_scroll = 0, touch_last_y = 0;
  info_top();
  info_bottom(scroll);
  for (;;) {
    u32 k = get_keys_down();
    int tx, ty;
    int redraw = 0;
    if (k & (BUTTON_A | BUTTON_B)) {
      ui_sound_close(k);
      return;
    }
    if ((k & BUTTON_DUP) && scroll > 0) {
      scroll--;
      redraw = 1;
      ui_sound_move();
    } else if ((k & BUTTON_DDOWN) && scroll < TEAM_MAX_SCROLL) {
      scroll++;
      redraw = 1;
      ui_sound_move();
    }
    if (touch_tap(&tx, &ty)) {
      if (!touch_in(tx, ty, 8, 2, BOT_SCREEN_WIDTH - 16,
                    BOT_SCREEN_HEIGHT - 8)) {
        ui_sound_back();
        return;
      }
      touch_scroll = 1;
      touch_last_y = ty;
    }
    if (touch_scroll) {
      if (!touch_read(&tx, &ty, NULL, NULL)) {
        touch_scroll = 0;
      } else if (touch_last_y - ty >= 24 && scroll < TEAM_MAX_SCROLL) {
        scroll++;
        touch_last_y = ty;
        redraw = 1;
      } else if (ty - touch_last_y >= 24 && scroll > 0) {
        scroll--;
        touch_last_y = ty;
        redraw = 1;
      }
    }
    if (redraw)
      info_bottom(scroll);
    ui_idle();
  }
}

static void about_screen(void) {
  static FATFS afs;
  FFREE_SCAN scan = {0};
  FATFS *fs = NULL;
  DWORD free_clst = 0;
  FRESULT fr;
  char sd[48];
  int scan_done = 0;

  sd[0] = '.';
  sd[1] = '.';
  sd[2] = '.';
  sd[3] = 0;
  about_top();
  about_bottom("...");
  fr = f_mount(&afs, "", 1);
  if (fr == FR_OK) {
    fs = &afs;
  } else {
    char *p = about_str(sd, L(STR_NO_CARD));
    *p = 0;
    scan_done = 1;
    about_bottom(sd);
  }

  while (1) {
    u32 k = get_keys_down();
    int tx, ty, more = (k & BUTTON_A) != 0;

    if (!scan_done && fs) {
      int done = 0;
      fr = f_getfree_step(fs, &scan, &free_clst, 4, &done);
      if (fr != FR_OK) {
        char *p = about_str(sd, "---");
        *p = 0;
        scan_done = 1;
        about_bottom(sd);
      } else if (done) {
        char *p = sd;
        p = about_gb(p, (unsigned long long)free_clst * fs->csize);
        p = about_str(p, " / ");
        p = about_gb(p, (unsigned long long)(fs->n_fatent - 2u) * fs->csize);
        p = about_str(p, " GB ");
        p = about_str(p, L(STR_FREE));
        *p = 0;
        scan_done = 1;
        about_bottom(sd);
      }
    }

    if (touch_tap(&tx, &ty)) {
      if (touch_in(tx, ty, ABOUT_MORE_X, ABOUT_BTN_Y, ABOUT_BTN_W, ABOUT_BTN_H))
        more = 1;
      else if (touch_in(tx, ty, ABOUT_BACK_X, ABOUT_BTN_Y, ABOUT_BTN_W,
                        ABOUT_BTN_H))
        k |= BUTTON_B;
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      break;
    }
    if (more) {
      ui_sound_select();
      open_screen(info_screen);
      about_top();
      about_bottom(sd);
    }
    ui_idle();
  }
  f_mount(NULL, "", 0);
}

/* A new calibration is in use as soon as it is accepted; saving only decides
 * whether it survives a restart. */
static void touch_cal_screen(void) {
  TouchCal cal;
  int ok;

  if (!touch_calibrate(&cal))
    return;
  g_cfg.touch = cal;
  g_cfg.touch_set = 1;
  ok = user_config_save(&g_cfg);
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  ui_dialog(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT, BOT_SCREEN_HEIGHT,
            L(ok ? STR_CAL_SAVED : STR_CAL_SAVE_FAILED), "", g_accent, 0);
  screen_present_bottom();
  for (;;) {
    u32 k = get_keys_down();
    int tx, ty;
    if ((k & (BUTTON_A | BUTTON_B)) || touch_tap(&tx, &ty)) {
      ui_sound_close(k);
      return;
    }
    ui_idle();
  }
}

static void account_open(void) { account_screen(g_cfg.name); }

static void os_launch_app(const char *path);
static void os_boot_system(const char *path);
static void update_open(void) {
  update_screen(os_launch_app, os_boot_system);
  ui_sound_song_start(UI_SONG_SETTINGS, 0); /* a failed launch stopped it */
}

static void reset_screen(void) {
  int confirmed = 0;
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  ui_dialog(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT, BOT_SCREEN_HEIGHT,
            L(STR_RESET_ASK), L(STR_RESET_HINT), g_accent, 0);
  screen_present_bottom();
  while (!confirmed) {
    u32 k = get_keys_down();
    if (k & BUTTON_B) {
      ui_sound_back();
      return;
    }
    if (k & BUTTON_A) {
      ui_sound_select();
      confirmed = 1;
    } else {
      ui_idle();
    }
  }

  FATFS fs;
  FRESULT fr = f_mount(&fs, "", 1);
  if (fr == FR_OK) {
    fr = f_unlink(USER_DAT_PATH);
    f_mount(NULL, "", 0);
    if (fr == FR_OK)
      g_cfg.setup_done = 0;
  }
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  ui_dialog(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT, BOT_SCREEN_HEIGHT,
            L(fr == FR_OK ? STR_RESET : STR_RESET_FAILED),
            fr == FR_OK ? L(STR_RESET_DONE) : L(STR_RESET_FAILED), g_accent,
            0);
  screen_present_bottom();
  for (;;) {
    int tx, ty;
    u32 k = get_keys_down();
    if ((k & (BUTTON_A | BUTTON_B)) || touch_tap(&tx, &ty)) {
      ui_sound_close(k);
      return;
    }
    ui_idle();
  }
}

static void settings_group_header(const SetGroup *g) {
  settings_header(g->asset64, g->icon, L(g->title), COLOR_WHITE);
}

/* One group's list; B goes back to the group menu. */
static void settings_group(const SetGroup *g) {
  set_ids = g->ids;
  set_n = g->n;
  set_list.count = g->n;
  settings_group_header(g);
  int sel = 0;
  u32 frame_at = 0;
  settings_draw(sel);
  while (1) {
    u32 k = get_keys_down();
    int prev = sel;
    int activate = 0;

    if ((k & BUTTON_DUP) && sel > 0)
      sel--;
    if ((k & BUTTON_DDOWN) && sel < set_n - 1)
      sel++;

    int tx, ty;
    if (touch_tap(&tx, &ty)) {
      int top = anim_list_top(&set_list, sel);
      for (int r = 0; r < SET_VISIBLE && top + r < set_n; r++) {
        int y = ROW_Y0 + r * ROW_STEP;
        if (touch_in(tx, ty, ROW_X - 3, y - 3, ROW_W + 6, ROW_H + 6)) {
          sel = top + r;
          activate = 1;
          break;
        }
      }
    }

    set_cur = sel;
    if (sel != prev) {
      if (!activate)
        ui_sound_move();
      anim_list_to(&set_list, sel);
      if (!anim_list_moving(&set_list))
        settings_paint();
    }
    int id = set_ids[sel];
    if (id == SET_BRIGHTNESS && (k & (BUTTON_DLEFT | BUTTON_DRIGHT))) {
      u8 level = g_brightness;
      if ((k & BUTTON_DRIGHT) && level < 4) level++;
      if ((k & BUTTON_DLEFT) && level > 0) level--;
      if (level != g_brightness)
        ui_sound_move();
      g_cfg.brightness = level;
      brightness_to(level);
      user_config_save(&g_cfg);
      settings_draw(sel);
    }
    if (is_sound_row(id) && (k & (BUTTON_DLEFT | BUTTON_DRIGHT)))
      sound_toggle(id);
    if (id == SET_FULL_POWER && (k & (BUTTON_DLEFT | BUTTON_DRIGHT)))
      full_power_toggle();
    if (id == SET_CAMERA && (k & (BUTTON_DLEFT | BUTTON_DRIGHT)))
      camera_perm_toggle();
    if (id == SET_AUTOBOOT && (k & (BUTTON_DLEFT | BUTTON_DRIGHT)))
      autoboot_toggle();
    if ((id == SET_3D_TRACK || id == SET_3D_DIR || id == SET_3D_CENTRE) &&
        (k & (BUTTON_DLEFT | BUTTON_DRIGHT)))
      screen3d_change(id, (k & BUTTON_DLEFT) ? -1 : 1);
    if ((k & BUTTON_A) || activate) {
      void (*sub)(void) = 0;
      switch (id) {
        case SET_WIFI:     sub = wifi_screen; break;
        case SET_ACCOUNT:  sub = account_open; break;
        case SET_ACCENT:   sub = accent_screen; break;
        case SET_THEME:    sub = theme_screen; break;
        case SET_CLOCK:    sub = clock_screen; break;
        case SET_BRIGHTNESS: sub = brightness_screen; break;
        case SET_FULL_POWER: full_power_toggle(); break;
        case SET_CAMERA:     camera_perm_toggle(); break;
        case SET_AUTOBOOT:   autoboot_toggle(); break;
        case SET_3D_TRACK:
        case SET_3D_CENTRE:
        case SET_3D_DIR:     screen3d_change(id, 1); break;
        case SET_STARTUP_SOUND:
        case SET_HOME_MUSIC:
        case SET_SHOP_MUSIC:
        case SET_SYSTEM_MUSIC:
        case SET_MENU_SOUNDS: sound_toggle(id); break;
        case SET_TOUCHCAL: sub = touch_cal_screen; break;
        case SET_WIFITEST: sub = wifi_test_screen; break;
        case SET_GPUTEST:  sub = gpu_test_screen; break;
        case SET_MODELTEST:
          ui_sound_select();
          ui_sound_song_stop();
          open_screen(model_screen);
          ui_sound_home_lost();
          ui_sound_song_start(UI_SONG_SETTINGS, 0);
          settings_group_header(g);
          settings_draw(sel);
          break;
        case SET_CLEAR_CACHE:
          ui_sound_select();
          if (fv_confirm("Clear Cache?", "Remove all cached banners from SD.",
                         "Clear", L(STR_CANCEL))) {
            u32 n = banner_cache_clear();
            char msg[48];
            if (n == 0) {
              hm_str_copy(msg, "Cache was already empty.");
            } else {
              char *p = hm_str_copy(msg, "Removed ");
              char num[12];
              int len = 0;
              u32 v = n;
              do { num[len++] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
              while (len--) *p++ = num[len];
              hm_str_copy(p, n == 1 ? " cached file." : " cached files.");
            }
            fv_confirm("Cache Cleared", msg, "OK", "Close");
          }
          settings_draw(sel);
          break;
        case SET_UPDATE:   sub = update_open; break;
        case SET_ABOUT:    sub = about_screen; break;
        case SET_CRASH:    crash_force(); break;
        case SET_RESET:    sub = reset_screen; break;
        default:           break;
      }
      if (sub) {
        ui_sound_select();
        open_screen(sub);
        settings_group_header(g);
        settings_draw(sel);
      }
    }
    if (k & BUTTON_B) {
      ui_sound_back();
      return;
    }
    int ms = anim_frame(&frame_at);
    if (ms && anim_list_step(&set_list, ms))
      settings_paint();
    ui_idle();
  }
}

/* The group menu: 0 the Account row, 1..4 the tiles (two by two), 5 Close. */
#define SG_TILE_GAP 8
#define SG_TILE_W   ((ROW_W - SG_TILE_GAP) / 2)
#define SG_TILE_H   64
#define SG_GRID_Y   (ROW_Y0 + ROW_H + SG_TILE_GAP)
#define SG_CLOSE_Y  (SG_GRID_Y + 2 * SG_TILE_H + 2 * SG_TILE_GAP)
#define SG_ITEMS    (SET_GROUPS + 2)
#define SG_CLOSE    (SET_GROUPS + 1)

static void sg_rect(int i, int *x, int *y, int *w, int *h) {
  if (i == 0 || i == SG_CLOSE) {
    *x = ROW_X;
    *y = i == 0 ? ROW_Y0 : SG_CLOSE_Y;
    *w = ROW_W;
    *h = ROW_H;
    return;
  }
  *x = ROW_X + ((i - 1) & 1) * (SG_TILE_W + SG_TILE_GAP);
  *y = SG_GRID_Y + ((i - 1) >> 1) * (SG_TILE_H + SG_TILE_GAP);
  *w = SG_TILE_W;
  *h = SG_TILE_H;
}

/* The selection ring: a spring per edge, so it glides between the rows and
 * tiles and stretches to the size of each, with the small overshoot the
 * other screens' rings have. */
static AnimVal sg_rx, sg_ry, sg_rw, sg_rh;

static void sg_ring_to(int sel, int jump) {
  int x, y, w, h;
  sg_rect(sel, &x, &y, &w, &h);
  sg_rx.bounce = sg_ry.bounce = sg_rw.bounce = sg_rh.bounce = 1;
  if (jump) {
    anim_jump(&sg_rx, x);
    anim_jump(&sg_ry, y);
    anim_jump(&sg_rw, w);
    anim_jump(&sg_rh, h);
  } else {
    anim_to(&sg_rx, x);
    anim_to(&sg_ry, y);
    anim_to(&sg_rw, w);
    anim_to(&sg_rh, h);
  }
}

static int sg_ring_step(int ms) {
  int m = anim_step(&sg_rx, ms);
  m |= anim_step(&sg_ry, ms);
  m |= anim_step(&sg_rw, ms);
  m |= anim_step(&sg_rh, ms);
  return m;
}

/* Up to two lines of `names`, joined with commas, centred at `y`; what does
 * not fit ends the second line with "...". */
static void sg_names(volatile u8 *fb, int y, const u8 *ids, int n) {
  char line[2][96];
  int ln = 0, len[2] = {0, 0}, maxw = TOP_SCREEN_WIDTH - 48;
  line[0][0] = line[1][0] = 0;
  for (int i = 0; i < n && ln < 2; i++) {
    const unsigned char *icon;
    const char *name, *value;
    u32 asset;
    char try_[96];
    int tl = 0;
    settings_content(ids[i], &asset, &icon, &name, &value);
    for (int k = 0; k < len[ln]; k++)
      try_[tl++] = line[ln][k];
    if (tl) {
      try_[tl++] = ',';
      try_[tl++] = ' ';
    }
    for (const char *q = name; *q && tl < 90; q++)
      try_[tl++] = *q;
    try_[tl] = 0;
    if (ui_tw(&ui_font, try_) <= maxw || !len[ln]) {
      for (int k = 0; k <= tl; k++)
        line[ln][k] = try_[k];
      len[ln] = tl;
      continue;
    }
    if (ln == 1) { /* full: say there is more */
      char cut[104];
      int cl = len[1];
      for (int k = 0; k < cl; k++)
        cut[k] = line[1][k];
      cut[cl++] = ',';
      cut[cl++] = ' ';
      cut[cl++] = '.';
      cut[cl++] = '.';
      cut[cl++] = '.';
      cut[cl] = 0;
      ui_fit(line[1], sizeof(line[1]), &ui_font, cut, maxw);
      ln = 2;
      break;
    }
    ln = 1;
    i--; /* this name starts the next line */
  }
  for (int k = 0; k < 2; k++)
    if (line[k][0])
      ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, y + k * (ui_th(&ui_font) + 4),
                  TOP_SCREEN_HEIGHT, line[k], COLOR_HM_TEXT2, COLOR_HM_BG_BOT,
                  &ui_font);
}

/* The top screen describes what is chosen, as the 3DS's does: its icon and
 * name, then what is in it. Does not present. */
static void sg_top_draw(int sel) {
  volatile u8 *fb = VRAM_TOP_LA;
  u32 asset = ASSET_ICON_SETTINGS_64;
  const unsigned char *icon = icon_settings_bits;
  const char *title = L(STR_SYSTEM_SETTINGS);
  hm_top_static();
  if (sel == 0) {
    asset = ASSET_ICON_USER_64;
    icon = 0;
    title = L(STR_AC_TITLE);
  } else if (sel >= 1 && sel <= SET_GROUPS) {
    asset = set_groups[sel - 1].asset64;
    icon = set_groups[sel - 1].icon;
    title = L(set_groups[sel - 1].title);
  }
  ui_icon(fb, (TOP_SCREEN_WIDTH - 80) / 2, 38, 80, TOP_SCREEN_HEIGHT, asset,
          icon, COLOR_WHITE);
  ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, 128, TOP_SCREEN_HEIGHT, title,
              COLOR_WHITE, COLOR_HM_BG_BOT, &ui_title);
  if (sel == 0) {
    const unsigned char *ic;
    const char *name, *value;
    u32 as;
    settings_content(SET_ACCOUNT, &as, &ic, &name, &value);
    ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, 170, TOP_SCREEN_HEIGHT, value,
                COLOR_HM_TEXT2, COLOR_HM_BG_BOT, &ui_font);
  } else if (sel >= 1 && sel <= SET_GROUPS) {
    sg_names(fb, 166, set_groups[sel - 1].ids, set_groups[sel - 1].n);
  }
  ui_text_mid(fb, TOP_SCREEN_WIDTH / 2, TOP_SCREEN_HEIGHT - 22,
              TOP_SCREEN_HEIGHT, AURORA_VERSION, COLOR_HM_TEXT2,
              COLOR_HM_BG_BOT, &ui_small);
}

/* Cross-fades the description below the status bar, the new one sliding in
 * from the side the selection moved to. */
static void sg_top_change(int sel, int dir) {
  anim_xfade_begin(ANIM_TOP);
  sg_top_draw(sel);
  anim_xfade_area(ANIM_TOP, 0, STATUS_BAR_HEIGHT, TOP_SCREEN_WIDTH,
                  TOP_SCREEN_HEIGHT - STATUS_BAR_HEIGHT);
  anim_xfade_start(ANIM_TOP, dir);
}

static void sg_paint(int sel) {
  volatile u8 *fb = VRAM_BOT_A;
  int x, y, w, h, rw, rh;
  ui_wallpaper(fb, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT, BOT_SCREEN_HEIGHT);
  settings_row(ROW_Y0, SET_ACCOUNT);
  for (int g = 0; g < SET_GROUPS; g++) {
    const SetGroup *grp = &set_groups[g];
    sg_rect(g + 1, &x, &y, &w, &h);
    draw_gradient_round_rect(fb, x, y, w, h, 10, BOT_SCREEN_HEIGHT,
                             COLOR_HM_SLOT_TOP, COLOR_HM_SLOT_BOT);
    ui_icon(fb, x + (w - 32) / 2, y + 7, 32, BOT_SCREEN_HEIGHT, grp->asset32,
            grp->icon, COLOR_WHITE);
    ui_text_mid_fit(fb, x + w / 2, y + h - 8 - ui_th(&ui_font),
                    BOT_SCREEN_HEIGHT, L(grp->title), w - 10, COLOR_WHITE,
                    COLOR_HM_SLOT, &ui_font);
  }
  sg_rect(SG_CLOSE, &x, &y, &w, &h);
  draw_gradient_round_rect(fb, x, y, w, h, 8, BOT_SCREEN_HEIGHT,
                           COLOR_HM_SLOT_TOP, COLOR_HM_SLOT_BOT);
  ui_text_mid(fb, x + w / 2, y + (h - ui_th(&ui_font)) / 2, BOT_SCREEN_HEIGHT,
              L(STR_CLOSE), COLOR_WHITE, COLOR_HM_SLOT, &ui_font);
  (void)sel;
  rw = anim_px(&sg_rw);
  rh = anim_px(&sg_rh);
  draw_round_ring(fb, anim_px(&sg_rx) - 3, anim_px(&sg_ry) - 3, rw + 6, rh + 6,
                  rh > ROW_H + 8 ? 13 : 11, 4, BOT_SCREEN_HEIGHT, g_accent);
}

static int sg_move(int sel, u32 k, int *col) {
  if (sel >= 1 && sel <= SET_GROUPS)
    *col = (sel - 1) & 1;
  if (k & BUTTON_DUP)
    return sel == SG_CLOSE ? 3 + *col : sel >= 3 && sel <= 4 ? sel - 2 : 0;
  if (k & BUTTON_DDOWN)
    return sel == 0 ? 1 + *col : sel <= 2 ? sel + 2 : SG_CLOSE;
  if ((k & BUTTON_DLEFT) && (sel == 2 || sel == 4))
    return sel - 1;
  if ((k & BUTTON_DRIGHT) && (sel == 1 || sel == 3))
    return sel + 1;
  return sel;
}

static const SetGroup *sg_opened;
static void sg_group_screen(void) { settings_group(sg_opened); }

static void settings_open(void) {
  int sel = 1, col = 0;
  u32 frame_at = 0;
  wifi_saved_load();
  account_load();
  sg_ring_to(sel, 1);
  sg_top_draw(sel);
  sg_paint(sel);
  anim_present(ANIM_BOTH);
  ui_sound_song_start(UI_SONG_SETTINGS, 0);
  while (1) {
    u32 k = get_keys_down();
    int next = sg_move(sel, k, &col), tx, ty, activate = 0, show = 0, ms;
    if (touch_tap(&tx, &ty))
      for (int i = 0; i < SG_ITEMS; i++) {
        int x, y, w, h;
        sg_rect(i, &x, &y, &w, &h);
        if (touch_in(tx, ty, x - 3, y - 3, w + 6, h + 6)) {
          next = i;
          activate = 1;
          break;
        }
      }
    if (next != sel) {
      if (!activate)
        ui_sound_move();
      sg_top_change(next, next > sel ? 1 : -1);
      sel = next;
      sg_ring_to(sel, 0);
      sg_paint(sel);
      show = ANIM_BOTH;
    }
    if ((k & BUTTON_B) || ((activate || (k & BUTTON_A)) && sel == SG_CLOSE)) {
      if (show)
        anim_present(show);
      ui_sound_back();
      ui_sound_song_stop();
      return;
    }
    if (activate || (k & BUTTON_A)) {
      if (show)
        anim_present(show); /* the ring on the tapped tile, then the slide */
      ui_sound_select();
      if (sel == 0) {
        open_screen(account_open);
        account_load();
      } else {
        sg_opened = &set_groups[sel - 1];
        open_screen(sg_group_screen);
      }
      sg_ring_to(sel, 1);
      sg_top_draw(sel);
      sg_paint(sel);
      anim_present(ANIM_BOTH);
      ui_idle();
      continue;
    }
    ms = anim_frame(&frame_at);
    if (ms) {
      if (sg_ring_step(ms)) {
        sg_paint(sel);
        show |= ANIM_BOT;
      }
      if (anim_xfade_frame(ANIM_TOP))
        show |= ANIM_TOP;
    }
    if (show)
      anim_present(show);
    ui_idle();
  }
}

static char *hm_str_copy(char *dst, const char *src) {
  while ((*dst = *src)) {
    dst++;
    src++;
  }
  return dst;
}

/* `ext` in capitals. Long names keep the case they were copied with, so the
 * match ignores it. */
static int hm_has_ext(const char *name, const char *ext) {
  int n = (int)str_len(name), e = (int)str_len(ext);
  if (n <= e)
    return 0;
  for (int i = 0; i < e; i++) {
    char c = name[n - e + i];
    if (c >= 'a' && c <= 'z')
      c = (char)(c - 32);
    if (c != ext[i])
      return 0;
  }
  return 1;
}

/* The first `n` bytes of `src`, backed off to a whole UTF-8 character. */
static void hm_copy_cut(char *dst, const char *src, int n) {
  while (n > 0 && ((u8)src[n] & 0xC0u) == 0x80u)
    n--;
  for (int i = 0; i < n; i++)
    dst[i] = src[i];
  dst[n] = '\0';
}

static int hm_name_cmp(const char *a, const char *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* Also sets *kind to the container's aurora_magic_kind(). */
static int read_app_icon(const char *path, unsigned char *dest, char *kind) {
  static FIL f;
  UINT br;
  *kind = 0;
  if (f_open(&f, path, FA_READ) != FR_OK)
    return 0;

  aos_header_t hdr;
  if (aurora_parse_header(&f, &hdr) != AURORA_OK) {
    if (hdr.magic[0] == 'A' && hdr.magic[1] == 'M' &&
        hdr.magic[2] == 'N' && hdr.magic[3] == 'U')
      *kind = 'M';
    f_close(&f);
    return 0;
  }
  *kind = (char)aurora_magic_kind(hdr.magic);

  char magic[8];
  int ok = 1;
  if (f_lseek(&f, hdr.arm9_offset + AURORA_ICON_MAGIC_OFFSET) != FR_OK ||
      f_read(&f, magic, sizeof(magic), &br) != FR_OK || br != sizeof(magic)) {
    f_close(&f);
    return 0;
  }
  const char *m = AURORA_ICON_MAGIC;
  for (int i = 0; i < 8; i++)
    if (magic[i] != m[i])
      ok = 0;
  if (ok) {
    if (f_read(&f, dest, AURORA_ICON_BYTES, &br) != FR_OK ||
        br != AURORA_ICON_BYTES)
      ok = 0;
  }
  f_close(&f);
  return ok;
}

static int read_icon_pixels(FIL *f,int index) {
  UINT got; u8 h[8];
  if (f_read(f,h,8,&got)!=FR_OK || got!=8 || !appicon_header(h) ||
      f_read(f,app_color_icon[index],2048,&got)!=FR_OK || got!=2048) return 0;
  app_color_valid[index]=1;
  app_color_anim[index]=h[4];
  return 1;
}
static void read_color_icon(const char *path, int index) {
  app_color_valid[index]=app_color_anim[index]=0;
  FIL f; UINT got; u8 h[36]; u32 off;
  if (f_open(&f,path,FA_READ)==FR_OK) {
    int ok=f_read(&f,h,sizeof h,&got)==FR_OK && got==sizeof h &&
      appicon_offset(h,f_size(&f),&off) && f_lseek(&f,off)==FR_OK && read_icon_pixels(&f,index);
    f_close(&f);
    if (ok) return;
  }
  char side[300]; unsigned len=str_len(path);
  if (len+5>=sizeof side) return;
  for(unsigned i=0;i<len;i++) side[i]=path[i];
  const char *suffix=".rgb";
  for(unsigned i=0;i<5;i++) side[len+i]=suffix[i];
  if(f_open(&f,side,FA_READ)!=FR_OK) return;
  if(f_size(&f)==APPICON_BYTES) read_icon_pixels(&f,index);
  f_close(&f);
}

static void scan_folder(const char *folder) {
  static DIR dir;
  static FILINFO fno;

  if (f_opendir(&dir, folder) != FR_OK)
    return;
  while (app_count < MAX_APPS && f_readdir(&dir, &fno) == FR_OK &&
         fno.fname[0]) {
    if (fno.fattrib & AM_DIR)
      continue;
    if (!hm_has_ext(fno.fname, ".BIN"))
      continue;
    int n = (int)str_len(fno.fname) - 4; /* strip ".bin" for the display name */
    hm_copy_cut(app_name[app_count], fno.fname,
                n < APP_NAME_MAX - 1 ? n : APP_NAME_MAX - 1);
    char *p = hm_str_copy(app_path[app_count], folder);
    p = hm_str_copy(p, "/");
    hm_str_copy(p, fno.fname);
    app_count++;
  }
  f_closedir(&dir);
}

static const char *path_basename(const char *path) {
  const char *last = path;
  for (const char *p = path; *p; p++)
    if (*p == '/' || *p == '\\')
      last = p + 1;
  return last;
}

static int scan_apps(void) {
  static FATFS scan_fs;
  app_count = 0;

  if (f_mount(&scan_fs, "", 1) != FR_OK)
    return 0;
  scan_folder(APPS_DIR);
  scan_folder(C_APPS_DIR);

  for (int i = 1; i < app_count; i++) {
    static char tn[APP_NAME_MAX], tp[APP_PATH_MAX];
    hm_str_copy(tn, app_name[i]);
    hm_str_copy(tp, app_path[i]);
    int j = i - 1;
    while (j >= 0 && hm_name_cmp(app_name[j], tn) > 0) {
      hm_str_copy(app_name[j + 1], app_name[j]);
      hm_str_copy(app_path[j + 1], app_path[j]);
      j--;
    }
    hm_str_copy(app_name[j + 1], tn);
    hm_str_copy(app_path[j + 1], tp);
  }

  int kept = 0;
  for (int i = 0; i < app_count; i++) {
    char kind = 0;
    int has_ic = read_app_icon(app_path[i], app_icon[kept], &kind);
    if (kind == 'M') {
      /* AMNU sidebar mod found in /Aurora/Apps*: move to /Aurora/amenu/ and
       * do not show it as a Home Menu app. */
      amenu_migrate_file_mounted(app_path[i], path_basename(app_path[i]));
      continue;
    }
    if (kept != i) {
      hm_str_copy(app_name[kept], app_name[i]);
      hm_str_copy(app_path[kept], app_path[i]);
    }
    app_has_icon[kept] = has_ic;
    app_kind[kept] = kind;
    read_color_icon(app_path[kept], kept);
    {
      int has = 0;
      u8 anim = 0;
      static u16 icon[1024];
      app_banner[kept] = banner_find(app_path[kept], icon, &anim, &has);
      if (has) {
        for (int k = 0; k < 1024; k++)
          app_color_icon[kept][k] = icon[k];
        app_color_valid[kept] = 1;
        app_color_anim[kept] = anim;
      }
    }
    kept++;
  }
  app_count = kept;

  /* Load /Aurora/amenu plugins using the same mount (zero extra SD mounts). */
  amenu_load_mounted();

  f_mount(NULL, "", 0);
  return app_count;
}

static void build_home(void) {
  static const Color app_tint = {0x2C, 0x50, 0x74};
  HomeApp *h = home_apps;

  for (int i = 0; i < app_count; i++, h++) {
    *h = (HomeApp){0};
    h->name = app_name[i];
    h->dev = app_kind[i] == 'C' ? "C SDK" : "SD App";
    h->key = app_path[i] + sizeof(APPS_DIR); /* "Name.bin" or "C/Name.bin" */
    h->icon = app_has_icon[i] ? app_icon[i] : icon_boot_bits;
    h->color_icon = app_color_valid[i] ? app_color_icon[i] : 0;
    h->icon_animation = app_color_anim[i];
    h->asset_lg = h->asset_sm = h->asset_xs = h->asset_art = UI_NO_ASSET;
    if (!app_has_icon[i]) {
      h->asset_lg = ASSET_ICON_GAMECARD_64;
      h->asset_sm = ASSET_ICON_GAMECARD_32;
      h->asset_xs = ASSET_ICON_GAMECARD_16;
    }
    h->tint = app_tint;
    h->action = ACT_LAUNCH;
    h->path = app_path[i];
    h->banner = app_banner[i];
  }
  home_count = (int)(h - home_apps);
}

static void launch_msg(const char *msg, Color color) {
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  ui_dialog(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT, BOT_SCREEN_HEIGHT,
            "Launch app", msg, color, 0);
  screen_present_bottom();
}

/* After a failed launch; the caller's redraw fades the message away. */
static void launch_wait_back(void) {
  ui_sound_loading_stop();
  while (!(get_keys_down() & BUTTON_B))
    ui_idle();
  anim_transition(ANIM_FADE, ANIM_BOT);
}

/* Lets HOME restart the Home Menu after an app: OS snapshot, descriptor and
 * return stub. */
static void os_install_return(void) {
  u32 os_size = (u32)((const unsigned char *)_os_image_end -
                      (const unsigned char *)AOS_ARM9_LOAD_ADDR);

  volatile u8 *src = (volatile u8 *)AOS_ARM9_LOAD_ADDR;
  volatile u8 *snap = (volatile u8 *)AURORA_OS_SNAPSHOT_ADDR;
  for (u32 i = 0; i < os_size; i++)
    snap[i] = src[i];

  volatile u32 *desc = (volatile u32 *)AURORA_RETURN_DESC_ADDR;
  desc[0] = AURORA_RETURN_READY_MAGIC;
  desc[1] = os_size;

  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  menu->action = AURORA_SYSTEM_MENU_NONE;
  menu->menu_open = 0;
  menu->app_caps = 0;
  menu->mod_keys = 0;
  menu->accent_rgb = ((u32)g_accent.r << 16) | ((u32)g_accent.g << 8) | g_accent.b;
  menu->brightness = g_brightness;
  menu->app_active = 1;

  volatile u8 *rs = (volatile u8 *)AURORA_RETURN_STUB_ADDR;
  const unsigned char *rc = os_return_stub;
  u32 rn = (u32)(os_return_stub_end - os_return_stub);
  for (u32 i = 0; i < rn; i++)
    rs[i] = rc[i];

  os_cache_sync();
}

/* Tells the app where it was started from; a path too long is left out. */
static void os_launch_info(const char *path) {
  volatile u32 *info = (volatile u32 *)AURORA_LAUNCH_INFO_ADDR;
  volatile char *dst = (volatile char *)(info + 1);
  u32 n = 0;

  info[0] = 0;
  while (path[n] && n < AURORA_LAUNCH_PATH_MAX)
    n++;
  if (n >= AURORA_LAUNCH_PATH_MAX)
    return;
  for (u32 i = 0; i <= n; i++)
    dst[i] = path[i];
  info[0] = AURORA_LAUNCH_MAGIC;

  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  u32 m = n < AURORA_SYSTEM_MENU_PATH_MAX - 1u ? n : AURORA_SYSTEM_MENU_PATH_MAX - 1u;
  for (u32 i = 0; i < m; i++)
    menu->app_path[i] = path[i];
  menu->app_path[m] = '\0';
}

/* Runs the hand-off stub from scratch memory, clear of both the staged
 * payload and the load region. Never returns. */
static void os_run_stub(u32 src, u32 dst, u32 size, u32 entry) {
  volatile u8 *s = (volatile u8 *)os_launch_stub;
  volatile u8 *d = (volatile u8 *)AURORA_APP_TRAMPOLINE_ADDR;
  u32 n = (u32)(os_launch_stub_end - os_launch_stub);
  for (u32 i = 0; i < n; i++)
    d[i] = s[i];
  os_cache_sync(); /* make the relocated code fetchable, not stale in I-cache */
  ((void (*)(u32, u32, u32, u32))AURORA_APP_TRAMPOLINE_ADDR)(src, dst, size,
                                                             entry);
}

/* Never returns on success: the app replaces the Home Menu, or with `system`
 * the AURORAOS.BIN at `path` replaces this one (Settings > System Update >
 * Restore), started the way the firm would start it. On an error it shows a
 * message and returns. */
static void os_start_file(const char *path, int system) {
  static FATFS app_fs;
  static FIL app_file;

  launch_msg(L(STR_LOADING), COLOR_WHITE);
  ui_sound_song_lost(); /* the app is staged over it */

  if (f_mount(&app_fs, "", 1) != FR_OK) {
    launch_msg("SD mount failed.  B: back", COLOR_RED);
    launch_wait_back();
    return;
  }
  ui_sound_loading_start(1);
  if (f_open(&app_file, path, FA_READ) != FR_OK) {
    launch_msg("Open failed.  B: back", COLOR_RED);
    f_mount(NULL, "", 0);
    launch_wait_back();
    return;
  }

  aos_header_t hdr;
  aurora_status_t st = aurora_parse_header(&app_file, &hdr);
  if (st != AURORA_OK) {
    launch_msg(st == AURORA_ERR_MAGIC ? "Not an Aurora app.  B: back"
                                      : "Header read failed.  B: back",
               COLOR_RED);
    f_close(&app_file);
    f_mount(NULL, "", 0);
    launch_wait_back();
    return;
  }
  /* A damaged header must not overwrite the core or this very code. An OS
   * runs from its first byte at the OS's place, with the core in its image. */
  if (hdr.arm9_load_addr < AURORA_APP_LOAD_ADDR || !hdr.arm9_size ||
      hdr.arm9_size > AURORA_APP_MAX_SIZE ||
      hdr.arm9_load_addr - AURORA_APP_LOAD_ADDR >
          AURORA_APP_MAX_SIZE - hdr.arm9_size ||
      hdr.arm9_entry < hdr.arm9_load_addr ||
      hdr.arm9_entry - hdr.arm9_load_addr >= hdr.arm9_size ||
      (system && (aurora_magic_kind(hdr.magic) != 'A' ||
                  hdr.arm9_load_addr != AURORA_APP_LOAD_ADDR ||
                  hdr.arm9_entry != hdr.arm9_load_addr || hdr.arm11_size))) {
    launch_msg(system ? "Not an AuroraOS system file.  B: back"
                      : "Not an Aurora app.  B: back",
               COLOR_RED);
    f_close(&app_file);
    f_mount(NULL, "", 0);
    launch_wait_back();
    return;
  }
  if (aurora_load_arm9(&app_file, &hdr, (void *)AURORA_APP_STAGE_ADDR) !=
      AURORA_OK) {
    launch_msg("Payload read failed.  B: back", COLOR_RED);
    f_close(&app_file);
    f_mount(NULL, "", 0);
    launch_wait_back();
    return;
  }
  f_close(&app_file);
  if (!system && aurora_magic_kind(hdr.magic) == 'C')
    aurora_c_data_make(path); /* where the app's app_dir() points */
  f_mount(NULL, "", 0);

  ui_sound_loading_stop(); /* its memory is the app's now */
  ui3d_off();   /* apps start in 2D and run their own 3D */
  gpu_show_a(); /* the app draws to framebuffer A */
  if (system) {
    audio_voices_stop();
  } else {
    os_launch_info(path);
    os_install_return();
  }

  os_run_stub(AURORA_APP_STAGE_ADDR, hdr.arm9_load_addr, hdr.arm9_size,
              hdr.arm9_entry);
}

static void os_launch_app(const char *path) { os_start_file(path, 0); }

static void os_boot_system(const char *path) { os_start_file(path, 1); }

#define MUSIC_DIR    "Aurora/Music"
#define MAX_TRACKS   32
#define MUS_NAME_MAX 64
#define MUS_PATH_MAX (sizeof(MUSIC_DIR) + FF_LFN_BUF + 1)
static char mus_name[MAX_TRACKS][MUS_NAME_MAX]; /* file name, cut for display */
static char mus_path[MAX_TRACKS][MUS_PATH_MAX]; /* "Aurora/Music/Name.aaf" */
static int  mus_count;

static int scan_music(void) {
  static FATFS mfs;
  static DIR dir;
  static FILINFO fno;
  mus_count = 0;

  if (f_mount(&mfs, "", 1) != FR_OK)
    return 0;
  f_mkdir(MUSIC_DIR); /* create if missing; FR_EXIST is fine */
  if (f_opendir(&dir, MUSIC_DIR) != FR_OK) {
    f_mount(NULL, "", 0);
    return 0;
  }
  while (mus_count < MAX_TRACKS && f_readdir(&dir, &fno) == FR_OK &&
         fno.fname[0]) {
    if (fno.fattrib & AM_DIR)
      continue;
    if (!hm_has_ext(fno.fname, ".AAF"))
      continue;
    int n = (int)str_len(fno.fname);
    hm_copy_cut(mus_name[mus_count], fno.fname,
                n < MUS_NAME_MAX - 1 ? n : MUS_NAME_MAX - 1);
    char *p = hm_str_copy(mus_path[mus_count], MUSIC_DIR "/");
    hm_str_copy(p, fno.fname);
    mus_count++;
  }
  f_closedir(&dir);

  for (int i = 1; i < mus_count; i++) {
    static char tn[MUS_NAME_MAX], tp[MUS_PATH_MAX];
    hm_str_copy(tn, mus_name[i]);
    hm_str_copy(tp, mus_path[i]);
    int j = i - 1;
    while (j >= 0 && hm_name_cmp(mus_name[j], tn) > 0) {
      hm_str_copy(mus_name[j + 1], mus_name[j]);
      hm_str_copy(mus_path[j + 1], mus_path[j]);
      j--;
    }
    hm_str_copy(mus_name[j + 1], tn);
    hm_str_copy(mus_path[j + 1], tp);
  }

  f_mount(NULL, "", 0);
  return mus_count;
}

/* Load track `idx` into AUDIO_PCM_ADDR. Returns samples loaded (>0), 0 on I/O
 * error, or -1 if the file is not an "AAF1" file. Fills rate + depth. */
static u8 aaf_hdr[16];
static int load_track(int idx, u32 *rate_out, u32 *depth_out) {
  static FATFS mfs;
  static FIL mf;
  UINT br = 0;

  if (f_mount(&mfs, "", 1) != FR_OK)
    return 0;
  if (f_open(&mf, mus_path[idx], FA_READ) != FR_OK) {
    f_mount(NULL, "", 0);
    return 0;
  }
  if (f_read(&mf, aaf_hdr, 16, &br) != FR_OK || br != 16) {
    f_close(&mf);
    f_mount(NULL, "", 0);
    return 0;
  }
  if (aaf_hdr[0] != 'A' || aaf_hdr[1] != 'A' || aaf_hdr[2] != 'F' ||
      aaf_hdr[3] != '1') {
    f_close(&mf);
    f_mount(NULL, "", 0);
    return -1;
  }
  u32 depth = aaf_hdr[6];
  u32 rate = (u32)aaf_hdr[8] | ((u32)aaf_hdr[9] << 8) |
             ((u32)aaf_hdr[10] << 16) | ((u32)aaf_hdr[11] << 24);
  u32 nsamp = (u32)aaf_hdr[12] | ((u32)aaf_hdr[13] << 8) |
              ((u32)aaf_hdr[14] << 16) | ((u32)aaf_hdr[15] << 24);
  u32 bpp = (depth == 8) ? 1u : 2u;
  u32 total = nsamp * bpp;
  if (total > AUDIO_PCM_MAX)
    total = AUDIO_PCM_MAX;

  UINT rd = 0;
  f_read(&mf, (void *)AUDIO_PCM_ADDR, total, &rd);
  f_close(&mf);
  f_mount(NULL, "", 0);

  *rate_out = rate;
  *depth_out = depth;
  return (int)(rd / bpp);
}

#define MUS_NAME_Y 148

/* Does not present. */
static void music_now(int sel, int playing, Color accent) {
  const char *np = (mus_count > 0) ? mus_name[sel] : "---";
  const char *st = playing ? L(STR_PLAYING) : L(STR_STOPPED);
  ui_wallpaper_rect(VRAM_TOP_LA, 0, MUS_NAME_Y - 4, TOP_SCREEN_WIDTH, 56,
                    TOP_SCREEN_HEIGHT);
  ui_text_mid_fit(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, MUS_NAME_Y,
                  TOP_SCREEN_HEIGHT, np, TOP_SCREEN_WIDTH - 40, COLOR_WHITE,
                  COLOR_HM_BG, &ui_title);
  ui_text_mid(VRAM_TOP_LA, TOP_SCREEN_WIDTH / 2, MUS_NAME_Y + 28,
              TOP_SCREEN_HEIGHT, st, playing ? accent : COLOR_HM_TEXT2,
              COLOR_HM_BG, &ui_font);
}

static void music_draw_top(int sel, int playing, Color accent) {
  ui_wallpaper(VRAM_TOP_LA, TOP_SCREEN_WIDTH, TOP_SCREEN_HEIGHT,
               TOP_SCREEN_HEIGHT);
  draw_filled_rect(VRAM_TOP_LA, 0, 0, TOP_SCREEN_WIDTH, 22, TOP_SCREEN_HEIGHT,
                   COLOR_HM_BAR);
  ui_text(VRAM_TOP_LA, 10, 4, TOP_SCREEN_HEIGHT, L(STR_MUSIC), COLOR_WHITE,
          COLOR_HM_BAR, &ui_bold);
  ui_icon(VRAM_TOP_LA, (TOP_SCREEN_WIDTH - 96) / 2, 40, 96, TOP_SCREEN_HEIGHT,
          ASSET_ICON_MUSIC_64, icon_music_bits, accent);
  music_now(sel, playing, accent);
  screen_present_top();
}

static void music_fade_top(int sel, int playing, Color accent) {
  anim_xfade_begin(ANIM_TOP);
  music_now(sel, playing, accent);
  anim_xfade_area(ANIM_TOP, 0, MUS_NAME_Y - 4, TOP_SCREEN_WIDTH, 56);
  anim_xfade_start(ANIM_TOP, 0);
  screen_present_top();
}

#define MUS_VISIBLE  6
#define MUS_ROW_Y0   32
#define MUS_ROW_H    26
#define MUS_ROW_STEP 30
#define MUS_LIST_END (MUS_ROW_Y0 + MUS_VISIBLE * MUS_ROW_STEP)

static AnimList mus_list = {.visible = MUS_VISIBLE, .step = MUS_ROW_STEP};

/* The list where its animation has it; rows scrolling past either end go under
 * the title and the key hints. */
static void music_paint(const char *note, int present) {
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  if (mus_count == 0) {
    ui_text(VRAM_BOT_A, 12, 60, BOT_SCREEN_HEIGHT, L(STR_NO_TRACKS),
            COLOR_HM_TEXT2, COLOR_HM_BG, &ui_font);
    ui_text(VRAM_BOT_A, 12, 80, BOT_SCREEN_HEIGHT, "SD:/Aurora/Music",
            COLOR_HM_TEXT2, COLOR_HM_BG, &ui_font);
  } else {
    int scroll = anim_px(&mus_list.scroll);
    for (int i = 0; i < mus_count; i++) {
      int y = MUS_ROW_Y0 + i * MUS_ROW_STEP - scroll;
      if (y + MUS_ROW_H <= 0 || y >= BOT_SCREEN_HEIGHT)
        continue;
      draw_gradient_round_rect(VRAM_BOT_A, 12, y, BOT_SCREEN_WIDTH - 24,
                               MUS_ROW_H, 6, BOT_SCREEN_HEIGHT,
                               COLOR_HM_SLOT_TOP, COLOR_HM_SLOT_BOT);
      ui_text_fit(VRAM_BOT_A, 22, y + (MUS_ROW_H - ui_th(&ui_font)) / 2,
                  BOT_SCREEN_HEIGHT, mus_name[i], BOT_SCREEN_WIDTH - 44,
                  COLOR_WHITE, COLOR_HM_SLOT, &ui_font);
    }
    draw_round_ring(VRAM_BOT_A, 10,
                    MUS_ROW_Y0 + anim_px(&mus_list.ring) - scroll - 2,
                    BOT_SCREEN_WIDTH - 20, MUS_ROW_H + 4, 8, 3,
                    BOT_SCREEN_HEIGHT, g_accent);
    ui_wallpaper_rect(VRAM_BOT_A, 0, 0, BOT_SCREEN_WIDTH, MUS_ROW_Y0 - 4,
                      BOT_SCREEN_HEIGHT);
    ui_wallpaper_rect(VRAM_BOT_A, 0, MUS_LIST_END, BOT_SCREEN_WIDTH,
                      BOT_SCREEN_HEIGHT - MUS_LIST_END, BOT_SCREEN_HEIGHT);
  }
  ui_text(VRAM_BOT_A, 12, 8, BOT_SCREEN_HEIGHT, L(STR_MUSIC), COLOR_HM_TEXT2,
          COLOR_HM_BG, &ui_small);
  ui_text(VRAM_BOT_A, 12, BOT_SCREEN_HEIGHT - 22, BOT_SCREEN_HEIGHT,
          note ? note : "A: Play   START: Stop   B: Back",
          note ? g_accent : COLOR_HM_TEXT2, COLOR_HM_BG, &ui_small);
  if (present)
    screen_present_bottom();
}

static void music_draw_bottom(int sel) {
  mus_list.count = mus_count;
  anim_list_jump(&mus_list, sel);
  music_paint(0, 1);
}

static void music_player_screen(void) {
  Color accent = g_accent;
  scan_music();
  int sel = 0, playing = 0;
  u32 frame_at = 0;
  music_draw_top(sel, playing, accent);
  music_draw_bottom(sel);

  while (1) {
    u32 k = get_keys_down();
    int prev = sel;
    if ((k & BUTTON_DUP) && sel > 0)
      sel--;
    if ((k & BUTTON_DDOWN) && sel < mus_count - 1)
      sel++;

    int play_now = 0;
    int tx, ty;
    if (touch_tap(&tx, &ty) && mus_count > 0) {
      int top = anim_list_top(&mus_list, sel);
      for (int r = 0; r < MUS_VISIBLE && top + r < mus_count; r++) {
        int y = MUS_ROW_Y0 + r * MUS_ROW_STEP;
        if (touch_in(tx, ty, 10, y - 2, BOT_SCREEN_WIDTH - 20, MUS_ROW_H + 4)) {
          sel = top + r;
          play_now = 1;
          break;
        }
      }
    }

    if (sel != prev) {
      anim_list_to(&mus_list, sel);
      if (!anim_list_moving(&mus_list))
        music_paint(0, 1);
      music_fade_top(sel, playing, accent);
    }

    if (((k & BUTTON_A) || play_now) && mus_count > 0) {
      audio_stop(); /* free the buffer before overwriting it */
      anim_list_jump(&mus_list, sel);
      music_paint(L(STR_LOADING), 1);
      ui_sound_loading_start(0);
      u32 rate = 8000, depth = 16;
      int n = load_track(sel, &rate, &depth);
      ui_sound_loading_stop();
      if (n > 0) {
        audio_play_pcm((u32)n, rate, depth);
        playing = 1;
      } else {
        playing = 0;
      }
      music_paint(0, 1);
      music_fade_top(sel, playing, accent);
    }
    if (k & BUTTON_START) {
      audio_stop();
      playing = 0;
      music_fade_top(sel, playing, accent);
    }
    if (k & BUTTON_B) {
      audio_stop();
      return;
    }
    int ms = anim_frame(&frame_at);
    if (ms) {
      int show = 0;
      if (anim_list_step(&mus_list, ms)) {
        music_paint(0, 0);
        show |= ANIM_BOT;
      }
      if (anim_xfade_frame(ANIM_TOP))
        show |= ANIM_TOP;
      anim_present(show);
    }
    ui_idle();
  }
}

static void power_off_now(void) {
  anim_transition(ANIM_FADE, ANIM_BOTH);
  clear_screen(VRAM_TOP_LA, TOP_FB_SIZE, COLOR_BLACK);
  screen_present_top();
  clear_screen(VRAM_BOT_A, BOT_FB_SIZE, COLOR_BLACK);
  screen_present_bottom();
  power_shutdown();
}

static void assets_warning(void) {
  ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
               BOT_SCREEN_HEIGHT);
  notice(L(STR_ASSETS_FAILED), L(STR_ASSETS_FALLBACK));
}

static void home_open(const HomeApp *app) {
  ui_sound_home_leave();
  if (app->action == ACT_LAUNCH) {
    os_launch_app(app->path); /* returns only if the launch failed */
  } else if (app->action == ACT_MUSIC) {
    open_screen(music_player_screen);
  } else if (app->action == ACT_FILES) {
    files_screen(os_launch_app);
  } else if (app->action == ACT_CUBE) {
    open_screen(model_screen);
    ui_sound_home_lost();
  } else if (app->action == ACT_STORE && store_screen(g_cfg.name) > 0) {
    scan_apps();
    build_home();
    home_reload(home_apps, home_count);
  } else if (app->action == ACT_CAMERA) {
    open_screen(camera_app_run);
  }
  ui_sound_home_enter();
}

/* ASCII letters in either case; FAT treats names that way. */
static int hm_same_ci(const char *a, const char *b) {
  for (;; a++, b++) {
    char x = *a, y = *b;
    if (x >= 'a' && x <= 'z')
      x = (char)(x - 32);
    if (y >= 'a' && y <= 'z')
      y = (char)(y - 32);
    if (x != y)
      return 0;
    if (!x)
      return 1;
  }
}

/* The folder app `i` keeps its files in: a C app's from aurora_c_data_dir(),
 * any other app's beside it and named after it (docs/apps.md). 0 if that
 * would be the C apps' own folder ("Aurora/Apps/C.bin"). */
static int app_data_dir(int i, char *out, unsigned max) {
  const char *path = app_path[i];
  int slash = -1, dot = -1, n;
  if (app_kind[i] == 'C')
    return aurora_c_data_dir(path, out, max);
  for (n = 0; path[n]; n++) {
    if (path[n] == '/')
      slash = n, dot = -1;
    else if (path[n] == '.' && n > slash + 1)
      dot = n;
  }
  if (dot < 0 || (unsigned)dot >= max)
    return 0;
  for (n = 0; n < dot; n++)
    out[n] = path[n];
  out[dot] = '\0';
  return !hm_same_ci(out, C_APPS_DIR);
}

/* Two copies of one C app, in both app folders, share a data folder. */
static int app_data_shared(int i, const char *dir) {
  static char other[APP_PATH_MAX];
  for (int j = 0; j < app_count; j++)
    if (j != i && app_data_dir(j, other, sizeof(other)) &&
        hm_same_ci(other, dir))
      return 1;
  return 0;
}

/* Deletes the container, then offers to delete the app's data folder too, with
 * the tile already gone from the grid behind the question. */
static void home_remove_app(const HomeApp *app) {
  static FATFS delete_fs;
  static FILINFO fno;
  static char name[APP_NAME_MAX], dir[APP_PATH_MAX], shown[APP_PATH_MAX + 4];
  int i = app ? (int)(app - home_apps) : -1, data, ok;
  FRESULT fr;

  if (i < 0 || i >= app_count || !app->path ||
      !fv_confirm(L(STR_DELETE_APP_ASK), app->name, L(STR_DELETE_APP),
                  L(STR_CANCEL)))
    return;
  hm_str_copy(name, app->name);
  data = app_data_dir(i, dir, sizeof(dir)) && !app_data_shared(i, dir);

  fr = f_mount(&delete_fs, "", 1);
  if (fr == FR_OK)
    fr = f_unlink(app->path);
  if (fr == FR_OK && data)
    data = f_stat(dir, &fno) == FR_OK && (fno.fattrib & AM_DIR);
  f_mount(NULL, "", 0);
  if (fr != FR_OK) {
    home_draw();
    notice(L(STR_DELETE_APP_FAILED), name);
    return;
  }

  scan_apps();
  build_home();
  home_reload(home_apps, home_count);
  if (!data)
    return;
  home_draw();
  hm_str_copy(hm_str_copy(shown, "SD:/"), dir);
  if (!fv_confirm(L(STR_DELETE_DATA_ASK), shown, L(STR_DELETE), L(STR_KEEP)))
    return;
  ok = f_mount(&delete_fs, "", 1) == FR_OK && fo_delete(dir, NULL) == FO_OK;
  f_mount(NULL, "", 0);
  if (!ok) {
    home_draw();
    notice(L(STR_DELETE_DATA_FAILED), shown);
  }
}

static void home_settings(void) {
  ui_sound_home_leave();
  open_screen(settings_open);
  ui_sound_home_enter();
}

static void home_terminal(void) {
  ui_sound_home_leave();
  terminal_screen(g_cfg.name, os_launch_app);
  ui_sound_home_enter();
}

static void home_files(void) {
  ui_sound_home_leave();
  files_screen(os_launch_app);
  ui_sound_home_enter();
}

static void home_camera(void) {
  ui_sound_home_leave();
  open_screen(camera_app_run);
  ui_sound_home_enter();
}

static void home_music(void) {
  ui_sound_home_leave();
  open_screen(music_player_screen);
  ui_sound_home_enter();
}

static void home_shop(void) {
  ui_sound_home_leave();
  if (store_screen(g_cfg.name) > 0) {
    scan_apps();
    build_home();
    home_reload(home_apps, home_count);
  }
  ui_sound_home_enter();
}

static void os_gpu_late(void);

static void home_tick(void) {
  os_gpu_late();
  ui_sound_home_tick();
  /* The Power button's double press opens the Aurora Menu from here. */
  brightness_pull();
  if (g_brightness_unsaved) {
    g_brightness_unsaved = 0;
    user_config_save(&g_cfg);
  }
}

static const HomeHooks home_hooks = {home_open, home_settings, home_terminal,
                                     power_off_now, home_tick,
                                     home_remove_app, home_files, home_camera,
                                     home_music, home_shop};

/* How long the boot waits for a freshly loaded core to take requests. A slower
 * core gets the GPU later, from the Home Menu loop. */
#define CORE_WAIT_MS 3000u

/* With the GPU up, draw into cached FCRAM backbuffers and present each screen
 * with one copy; until then everything draws straight to VRAM, where every
 * redraw shows as it happens. */
static int os_gpu_start(void) {
  if (!gpu_init())
    return 0;
  /* Async, so the copy overlaps the next input poll; ui_idle() collects it
   * before anything draws. */
  g_screen_blit = gpu_present_async;
  g_screen_wait = gpu_wait_idle;
  screen_use_backbuffer(1);
  gpu_up = 1;
  ui3d_init(); /* the 3D slider on the OS's screens */
  return 1;
}

/* Called between Home Menu frames until the GPU is up: as soon as a slow core
 * answers, the OS moves to the backbuffers, seeded with what is on screen. */
static void os_gpu_late(void) {
  if (gpu_up || gpu_tries >= 3 || !audio_ready())
    return;
  gpu_tries++;
  if (os_gpu_start()) {
    gpu_late_ms = timer_us_since(boot_t[BT_START]) / 1000u;
    anim_gpu_start();
  }
}

void os_main(void) {
  /* The ARM11 menu service is resident across app launches. Start with its
   * app-only hotkey disabled; os_install_return enables it for each app. */
  volatile AuroraSystemMenuShared *menu = aurora_system_menu_shared();
  menu->app_active = 0;
  menu->app_caps = 0;
  menu->menu_open = 0;
  menu->action = AURORA_SYSTEM_MENU_NONE;
  menu->mod_keys = 0;
  menu->os_ready = 0;
  os_cache_sync();

  /* Protection unit and caches first; the firm leaves them off. Holding SELECT
   * at boot skips this, so a build that misbehaves with caches still starts. */
  if (!(get_keys() & BUTTON_SELECT)) {
    os_mpu_enable();
    mpu_on = 1;
  }

  /* Running from here, so the core's start-up and each step of the boot can
   * be timed. Key repeat and frame pacing read it every pass. */
  timer_ready();
  boot_mark(BT_START);

  /* First, so any later fault reaches the crash screen. */
  crash_init();

  I2C_init();

  /* FCRAM holds garbage on a cold boot, and a stray "pressed" would fire a
   * phantom tap on the first screen. */
  {
    volatile TouchShared *ts = (volatile TouchShared *)TOUCH_SHARED_ADDR;
    ts->seq = 0;
    ts->pressed = 0;
    ts->raw_x = 0;
    ts->raw_y = 0;
    os_cache_sync();
  }

  /* Before anything draws, since the ARM11 core owns the touchscreen. */
  AudioBoot core = audio_boot();
  boot_mark(BT_CORE);

  /* The asset pack needs neither the core nor the GPU, so it loads while a
   * freshly woken core sets up the codec and touchscreen. */
  ui_init();
  int assets_failed = !ui_assets;
  menu->font_small_addr = (uint32_t)ui_small.head;
  menu->font_reg_addr   = (uint32_t)ui_font.head;
  menu->font_bold_addr  = (uint32_t)ui_bold.head;
  menu->font_title_addr = (uint32_t)ui_title.head;
  os_cache_sync();
  boot_mark(BT_UI);

  if (audio_wait_ready(CORE_WAIT_MS))
    audio_voices_stop(); /* an app's music must not outlive the app */
  boot_mark(BT_WAIT);
  os_gpu_start();
  boot_mark(BT_GPU);

  anim_init();
  anim_vsync_setup(0);
  boot_mark(BT_VSYNC);

  int loaded = user_config_load(&g_cfg);
  if (!loaded || !g_cfg.setup_done) {
    anim_transition(ANIM_FADE, ANIM_BOTH); /* from whatever the boot left */
    ui_sound_song_start(UI_SONG_SETUP, 0);
    setup_run(&g_cfg, &setup_wifi);
    ui_sound_song_stop();
    user_config_save(&g_cfg);
  }

  g_accent_idx = g_cfg.accent;
  g_accent = aurora_accent_presets[g_cfg.accent];
  g_lang = g_cfg.language;
  ui3d_config(g_cfg.screen3d);
  g_rtc_offset = g_cfg.clock_offset;
  {
    /* A level the in-app Aurora Menu set is kept. On a cold boot the shared
     * block holds whatever FCRAM held, so it counts only after an app. */
    u8 level = g_cfg.brightness <= 4 ? g_cfg.brightness : 3;
    if (core == AUDIO_BOOT_RUNNING) {
      os_cache_sync();
      u32 in_app = menu->brightness;
      if (in_app <= 4u && in_app != level) {
        level = (u8)in_app;
        g_cfg.brightness = level;
        user_config_save(&g_cfg);
      }
    }
    brightness_to(level);
  }
  ui_sound_config(g_cfg.sound_off);
  /* An app that crashed or left without stopping its video may have left cores
   * running in memory that is the OS's again. */
  audio_smp_end();
  cam_shared()->app_allowed = g_cfg.camera_on ? 1u : 0u;
  os_cache_sync();
  camera_boot_reset(core == AUDIO_BOOT_RUNNING);
  /* Not with SELECT held: the same fallback as the caches above. */
  if (mpu_on && !g_cfg.power_off && aurora_is_new3ds())
    aurora_n3ds_hardware();
  if (g_cfg.touch_set && !touch_cal_set(&g_cfg.touch))
    g_cfg.touch_set = 0; /* unusable values: keep the default */
  theme_boot_load(aurora_accent_presets[g_cfg.accent]);
  theme_sync_menu_accent();
  boot_mark(BT_CONFIG);

  /* Now that the accent is known. */
  ui_bg_build();
  boot_mark(BT_BG);

  if (assets_failed)
    assets_warning();
  {
    const char *title, *line;
    if (update_at_boot(&title, &line)) {
      ui_wallpaper(VRAM_BOT_A, BOT_SCREEN_WIDTH, BOT_SCREEN_HEIGHT,
                   BOT_SCREEN_HEIGHT);
      notice(title, line);
    }
  }
  terminal_set_boot(os_boot_system);

  scan_apps();
  build_home();
  boot_mark(BT_APPS);

  home_init(home_apps, home_count, &home_hooks);
  /* An app picked from the in-app Aurora Menu's Dock starts at once. Only
   * after an app: on a cold boot the index is whatever FCRAM held. */
  os_cache_sync();
  if (core == AUDIO_BOOT_RUNNING &&
      menu->dock_launch_idx < menu->dock_count &&
      menu->dock_launch_idx < AURORA_DOCK_MAX &&
      menu->dock[menu->dock_launch_idx].path[0]) {
    u32 idx = menu->dock_launch_idx;
    menu->dock_launch_idx = AURORA_DOCK_LAUNCH_NONE;
    /* The app takes the OS's fonts and runs plugin HUDs only once set. */
    menu->os_ready = 1;
    os_cache_sync();
    os_launch_app((const char *)menu->dock[idx].path);
    menu->os_ready = 0; /* the launch failed: finish booting first */
  }
  menu->dock_launch_idx = AURORA_DOCK_LAUNCH_NONE;
  anim_transition(ANIM_FADE, ANIM_BOTH); /* from the boot or the setup wizard */
  home_draw();
  boot_mark(BT_MENU);

  /* A core still running means a return from an app, not a start. */
  ui_sound_boot(core == AUDIO_BOOT_LOADED || core == AUDIO_BOOT_REPLACED);

  /* A core from before AUDIO_PARK_VERSION cannot be swapped while it runs, so
   * this build's core needs a power-off to load. */
  if (core == AUDIO_BOOT_STALE) {
    if (fv_confirm(L(STR_CORE_OLD), L(STR_CORE_OLD_HINT), L(STR_POWER_OFF),
                   L(STR_LATER)))
      power_off_now();
    home_draw();
  }

  menu->os_ready = 1;
  os_cache_sync();
  home_run();
}
