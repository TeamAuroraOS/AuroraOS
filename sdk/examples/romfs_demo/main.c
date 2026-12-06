// romfs demo: files carried inside the app's own .bin, read as romfs:/.
//
// aurcc.py puts this folder's romfs/ folder into the app when it builds it,
// so the one .bin holds the picture, the sound and the text below; nothing
// needs copying to the card beside it. Every way of reading a file works
// with romfs:/ paths: fopen(), fs_read_file(), opendir(), stat(),
// gfx_image_load(), snd_load(), g3d_model_load() and the rest. romfs:/ is
// read-only; an app's own saves still go in app_dir().
//
// The bottom screen lists each check and whether it worked.
// A: play the chime   START: quit
#include <aurora_app.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CHECKS 7

static const char *g_name[CHECKS];
static bool g_ok[CHECKS];
static int g_checks;

static void check(const char *name, bool ok) {
  if (g_checks < CHECKS) {
    g_name[g_checks] = name;
    g_ok[g_checks++] = ok;
  }
}

/* Every file under `path`, into `out` as lines; the number found. */
static int list(const char *path, int depth, char *out, size_t max) {
  DIR *d = opendir(path);
  struct dirent *e;
  int n = 0;
  if (!d)
    return 0;
  while ((e = readdir(d)) != NULL) {
    char sub[300];
    size_t used = strlen(out);
    if (snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name) >= (int)sizeof(sub))
      continue; /* too long a path to show */
    if (e->d_type == DT_DIR) {
      snprintf(out + used, max - used, "%*s%s/\n", depth * 2, "", e->d_name);
      n += list(sub, depth + 1, out, max);
    } else {
      struct stat st;
      long size = stat(sub, &st) == 0 ? (long)st.st_size : -1;
      snprintf(out + used, max - used, "%*s%s  (%ld bytes)\n", depth * 2, "",
               e->d_name, size);
      n++;
    }
  }
  closedir(d);
  return n;
}

int main(void) {
  static char files[1024];
  char line[128] = "";
  struct stat st;
  GfxImage *pic;
  FILE *f;
  size_t size = 0;
  char *text;
  int chime, played = 0, found;

  /* The listing, through opendir() and stat(). */
  found = list("romfs:", 0, files, sizeof(files));
  check("opendir(\"romfs:\") lists the files", found == 3);
  check("stat() sees romfs:/images as a folder",
        stat("romfs:/images", &st) == 0 && S_ISDIR(st.st_mode));

  /* The C library's stdio. */
  f = fopen("romfs:/hello.txt", "r");
  if (f) {
    if (!fgets(line, sizeof(line), f))
      line[0] = '\0';
    line[strcspn(line, "\n")] = '\0';
    fclose(f);
  }
  check("fopen() and fgets() read hello.txt", line[0] != '\0');
  check("fopen() for writing is refused", fopen("romfs:/new.txt", "w") == NULL);

  /* The SDK's own loaders. */
  text = fs_read_file("romfs:/hello.txt", &size);
  check("fs_read_file() reads it whole", text && size > 20);
  free(text);
  pic = gfx_image_load("romfs:/images/comet.png");
  check("gfx_image_load() loads the PNG", pic != NULL);
  chime = snd_load("romfs:/sounds/chime.wav");
  check("snd_load() loads the WAV", chime >= 0 || !snd_available());

  while (app_loop()) {
    uint32_t down = hid_keys_down();
    if (down & KEY_START)
      break;
    if ((down & KEY_A) && chime >= 0) {
      snd_play(chime);
      played++;
    }

    gfx_clear(SCREEN_TOP, RGB(16, 20, 34));
    gfx_print(SCREEN_TOP, 12, 10, FONT_TITLE, COLOR_WHITE, "romfs:/");
    gfx_print(SCREEN_TOP, 12, 40, FONT_SMALL, COLOR_GRAY,
              "Files inside %s", app_path());
    if (pic)
      gfx_image(SCREEN_TOP, pic, 400 - 12 - 96, 12);
    gfx_print(SCREEN_TOP, 12, 66, FONT_SMALL, COLOR_AURORA, "%s", line);
    gfx_print(SCREEN_TOP, 12, 92, FONT_SMALL, COLOR_WHITE, "%s", files);

    gfx_gradient(SCREEN_BOTTOM, 0, 0, 320, 240, RGB(30, 34, 46), RGB(14, 15, 20));
    for (int i = 0; i < g_checks; i++)
      gfx_print(SCREEN_BOTTOM, 12, 10 + i * 20, FONT_SMALL,
                g_ok[i] ? RGB(120, 230, 140) : RGB(255, 110, 110), "%s  %s",
                g_ok[i] ? "OK    " : "FAILED", g_name[i]);
    gfx_print(SCREEN_BOTTOM, 12, 176, FONT_SMALL, COLOR_WHITE,
              chime >= 0 ? "A: play the chime (played %d)" : "No sound here",
              played);
    gfx_print(SCREEN_BOTTOM, 12, 214, FONT_SMALL, COLOR_GRAY,
              "START or HOME: back to the Home Menu");
  }
  gfx_image_free(pic);
  return 0;
}
