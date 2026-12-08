// Music: a jukebox for the SDK's streamed music (music_, SDK 1.11).
//
// Two songs come inside the app (romfs/, made by make_music.py): "Comet"
// has a four-bar intro and then loops from bar five, a loop point stored in
// the file by sdk/qoaconv.py --loop-start; "Orbit" loops whole. Any .qoa
// files in the app's data folder (SD:\Aurora\Apps\C\Music\) are listed too.
// Songs are decoded on the ARM9 a little each frame, so even a long one takes
// 512 KB of memory. The blip on the bottom screen is a sound effect, playing
// over the music on a voice of its own.
//
// Up / Down: choose   A: play (looped)   Y: play once   X: pause / resume
// B: stop   SELECT: fade out   L / R: back / on 5 s   Left / Right: volume
// Touch (bottom screen): the bar to seek, Blip to play the effect
// START: quit
#include <aurora_app.h>

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#define SONGS 24

typedef struct {
  char path[FS_NAME_MAX];
  char name[48];
  const char *about;
} Song;

static Song g_songs[SONGS];
static int g_count, g_sel, g_playing = -1;
static char g_status[96];

static void add(const char *path, const char *name, const char *about) {
  if (g_count >= SONGS)
    return;
  snprintf(g_songs[g_count].path, sizeof(g_songs[0].path), "%s", path);
  snprintf(g_songs[g_count].name, sizeof(g_songs[0].name), "%s", name);
  g_songs[g_count].about = about;
  g_count++;
}

/* The app's own songs, then any .qoa in its data folder. */
static void find_songs(void) {
  DIR *d;
  struct dirent *e;
  add("romfs:/comet.qoa", "Comet", "intro, then loops from bar five");
  add("romfs:/orbit.qoa", "Orbit", "loops whole");
  d = opendir(app_dir());
  if (!d)
    return;
  while ((e = readdir(d)) != NULL) {
    size_t n = strlen(e->d_name);
    char path[FS_NAME_MAX];
    if (n < 5 || strcasecmp(e->d_name + n - 4, ".qoa") != 0)
      continue;
    snprintf(path, sizeof(path), "%s/%s", app_dir(), e->d_name);
    {
      char name[48];
      snprintf(name, sizeof(name), "%.*s", (int)(n - 4 < 40 ? n - 4 : 40), e->d_name);
      add(path, name, "from the data folder");
    }
  }
  closedir(d);
}

static void play(int i, bool loop) {
  bool ok = loop ? music_play(g_songs[i].path) : music_play_once(g_songs[i].path);
  if (ok) {
    g_playing = i;
    snprintf(g_status, sizeof(g_status), "%s %s", loop ? "Looping" : "Once:", g_songs[i].name);
  } else {
    snprintf(g_status, sizeof(g_status), "Could not play: %s", music_error());
  }
}

static void time_text(char *out, size_t n, float s) {
  int t = (int)s;
  snprintf(out, n, "%d:%02d", t / 60, t % 60);
}

/* ---- The screens --------------------------------------------------------- */

#define BAR_X 20
#define BAR_Y 196
#define BAR_W 360

static void draw_top(void) {
  char a[16], b[16];
  const char *state;
  float pos = music_position(), len = music_length();
  gfx_gradient(SCREEN_TOP, 0, 0, 400, 240, RGB(24, 22, 48), RGB(10, 10, 20));
  gfx_print(SCREEN_TOP, 16, 10, FONT_TITLE, COLOR_WHITE, "Music");
  gfx_print(SCREEN_TOP, 120, 22, FONT_SMALL, COLOR_GRAY, "QOA, streamed and decoded as it plays");

  for (int i = 0; i < g_count && i < 5; i++) { /* five rows, scrolling */
    int top = g_sel > 4 ? g_sel - 4 : 0, k = top + i, y = 52 + i * 22;
    if (k >= g_count)
      break;
    if (k == g_sel)
      gfx_round_rect(SCREEN_TOP, 12, y - 2, 376, 21, 5, RGB(48, 44, 88));
    gfx_print(SCREEN_TOP, 22, y, FONT_BOLD, k == g_playing ? COLOR_AURORA : COLOR_WHITE,
              "%s", g_songs[k].name);
    gfx_print(SCREEN_TOP, 160, y + 2, FONT_SMALL, COLOR_GRAY, "%s", g_songs[k].about);
  }

  if (!music_playing())
    state = g_playing >= 0 ? "Stopped" : "Choose a song";
  else if (music_paused())
    state = "Paused";
  else
    state = "Playing";
  gfx_print(SCREEN_TOP, BAR_X, 176, FONT_BOLD, COLOR_WHITE, "%s", state);
  if (g_playing >= 0)
    gfx_print(SCREEN_TOP, BAR_X + 80, 178, FONT_SMALL, COLOR_GRAY, "%s",
              g_songs[g_playing].name);

  gfx_round_rect(SCREEN_TOP, BAR_X, BAR_Y, BAR_W, 10, 5, RGB(50, 50, 70));
  if (len > 0.0f && music_playing()) {
    int w = (int)(BAR_W * pos / len);
    if (w > 0)
      gfx_round_rect(SCREEN_TOP, BAR_X, BAR_Y, w < 10 ? 10 : w, 10, 5, COLOR_AURORA);
  }
  time_text(a, sizeof(a), music_playing() ? pos : 0.0f);
  time_text(b, sizeof(b), len);
  gfx_print(SCREEN_TOP, BAR_X, 212, FONT_SMALL, COLOR_GRAY, "%s", a);
  gfx_print(SCREEN_TOP, BAR_X + BAR_W - gfx_text_width(FONT_SMALL, b), 212, FONT_SMALL,
            COLOR_GRAY, "%s", b);

  gfx_print(SCREEN_TOP, 300, 178, FONT_SMALL, COLOR_GRAY, "Volume %d", music_get_volume());
}

/* The bottom screen: a seek bar to tap, and the effect's button. */
#define SEEK_X 12
#define SEEK_Y 146
#define SEEK_W 296
#define BLIP_X 262
#define BLIP_Y 196
#define BLIP_R 28

static void draw_bottom(bool live) {
  float len = music_length();
  gfx_clear(SCREEN_BOTTOM, RGB(16, 16, 28));
  gfx_print(SCREEN_BOTTOM, 12, 8, FONT_BOLD, COLOR_WHITE, "Controls");
  gfx_print(SCREEN_BOTTOM, 12, 28, FONT_SMALL, COLOR_GRAY,
            "Up/Down choose   A play (loop)   Y once\n"
            "X pause   B stop   SELECT fade out\n"
            "L/R back/on 5 s   Left/Right volume\n"
            "START quit");
  gfx_print(SCREEN_BOTTOM, 12, 92, FONT_SMALL, live ? COLOR_AURORA : COLOR_GRAY, "%s",
            live ? "Fades and pauses are instant (core 157)"
                 : "Older core: fades and pauses lag ~2 s");
  {
    /* How the music keeps time: worth reading out if it sounds wrong. */
    MusicStats st;
    int tenths;
    music_stats(&st);
    tenths = st.played ? (int)((long long)st.drift * 1000 / st.played) : 0;
    gfx_print(SCREEN_BOTTOM, 12, 108, FONT_SMALL, COLOR_GRAY,
              "Timing: %s, drift %s%d.%d%%, dry %d", st.csnd_position ? "CSND" : "clock",
              tenths < 0 ? "-" : "+", (tenths < 0 ? -tenths : tenths) / 10,
              (tenths < 0 ? -tenths : tenths) % 10, st.underruns);
  }
  gfx_print(SCREEN_BOTTOM, 12, 128, FONT_SMALL, COLOR_GRAY, "Tap the bar to seek:");
  gfx_round_rect(SCREEN_BOTTOM, SEEK_X, SEEK_Y, SEEK_W, 14, 7, RGB(50, 50, 70));
  if (len > 0.0f && music_playing()) {
    int x = SEEK_X + (int)(SEEK_W * music_position() / len);
    gfx_circle(SCREEN_BOTTOM, x, SEEK_Y + 7, 8, COLOR_AURORA);
  }
  gfx_print(SCREEN_BOTTOM, 12, 168, FONT_SMALL, COLOR_WHITE, "%s", g_status);
  gfx_print(SCREEN_BOTTOM, 12, 196, FONT_SMALL, COLOR_GRAY, "A sound effect, over the music:");
  gfx_circle(SCREEN_BOTTOM, BLIP_X, BLIP_Y, BLIP_R, RGB(70, 56, 120));
  gfx_print(SCREEN_BOTTOM, BLIP_X - gfx_text_width(FONT_BOLD, "Blip") / 2, BLIP_Y - 8, FONT_BOLD,
            COLOR_WHITE, "Blip");
}

int main(void) {
  int blip;
  bool live = false;

  if (!music_available()) {
    gfx_clear(SCREEN_TOP, RGB(40, 16, 20));
    gfx_print(SCREEN_TOP, 12, 12, FONT_TITLE, COLOR_WHITE, "Music");
    gfx_print(SCREEN_TOP, 12, 50, FONT_REGULAR, COLOR_WHITE,
              "Music needs the app started from the Home\nMenu, on an OS with core 125 or later.");
    gfx_print(SCREEN_TOP, 12, 200, FONT_SMALL, COLOR_GRAY, "START: quit");
    hid_wait(KEY_START);
    return 0;
  }
  find_songs();
  blip = snd_load("romfs:/blip.wav");
  snprintf(g_status, sizeof(g_status), "%d songs. A plays one.", g_count);
  play(0, true);
  live = music_instant();

  while (app_loop()) {
    uint32_t down = hid_keys_down();
    if (down & KEY_START)
      break;
    if (down & KEY_DOWN)
      g_sel = (g_sel + 1) % g_count;
    if (down & KEY_UP)
      g_sel = (g_sel + g_count - 1) % g_count;
    if (down & KEY_A)
      play(g_sel, true);
    if (down & KEY_Y)
      play(g_sel, false);
    if (down & KEY_X) {
      if (music_paused())
        music_resume();
      else
        music_pause();
    }
    if (down & KEY_B)
      music_stop();
    if (down & KEY_SELECT)
      music_fade_out(2.0f);
    if (down & KEY_L)
      music_seek(music_position() - 5.0f);
    if (down & KEY_R)
      music_seek(music_position() + 5.0f);
    if (down & KEY_LEFT)
      music_volume(music_get_volume() - 10);
    if (down & KEY_RIGHT)
      music_volume(music_get_volume() + 10);

    if (hid_touch_down()) {
      int x = hid_touch_x(), y = hid_touch_y();
      int dx = x - BLIP_X, dy = y - BLIP_Y;
      if (dx * dx + dy * dy <= BLIP_R * BLIP_R && blip >= 0)
        snd_play(blip);
      else if (y >= SEEK_Y - 12 && y <= SEEK_Y + 26 && x >= SEEK_X && x <= SEEK_X + SEEK_W)
        music_seek(music_length() * (float)(x - SEEK_X) / SEEK_W);
    }
    draw_top();
    draw_bottom(live);
  }
  music_stop();
  return 0;
}
