/* romfs:/ (sdk/runtime/app_romfs.c) through the real app_fs.c, app_dirent.c
 * and FatFs, on a RAM disk: the app's own .bin, made by sdk/romfs.py
 * (run.py's romfs_fixture()), holds the files. */
#include "app_internal.h"
#include "check.h"
#include "hostrt.h"
#include "model.h"
#include "wav.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static unsigned char *g_app;
static long g_app_len;

/* The fixture from the PC's disk (the C library's own stdio). */
static void fixture(void) {
  const char *path = getenv("ROMFS_FIXTURE");
  FILE *f = path ? fopen(path, "rb") : NULL;
  if (!f) {
    printf("  no fixture (ROMFS_FIXTURE)\n");
    exit(2);
  }
  fseek(f, 0, SEEK_END);
  g_app_len = ftell(f);
  fseek(f, 0, SEEK_SET);
  g_app = malloc((size_t)g_app_len);
  if (fread(g_app, 1, (size_t)g_app_len, f) != (size_t)g_app_len)
    exit(2);
  fclose(f);
}

/* The card, with the app (or `len` bytes of it) at app_path(). */
static void disk_with(long len) {
  int fd;
  model_reset(125);
  host_ramdisk(64);
  fixture();
  CHECK(fs_mkdir("/Aurora/Apps/C"));
  fd = app_fs_open(g_host_app_path, O_WRONLY | O_CREAT | O_TRUNC);
  CHECK(fd >= APP_FD_FIRST);
  CHECK_EQ(app_fs_write(fd, g_app, (size_t)len), len);
  CHECK_EQ(app_fs_close(fd), 0);
}

static void disk(void) { disk_with(g_app_len ? g_app_len : (fixture(), g_app_len)); }

static unsigned char big_at(long i) { return (unsigned char)((i * 7 + (i >> 8)) & 0xFF); }

static void t_read(void) {
  char buf[64];
  struct stat st;
  int fd;
  disk();
  fd = app_fs_open("romfs:/hello.txt", O_RDONLY);
  CHECK(fd >= APP_FD_FIRST);
  CHECK_EQ(app_fs_read(fd, buf, sizeof(buf)), 17);
  CHECK(!memcmp(buf, "Hello from romfs\n", 17));
  /* At the end: nothing more, not the next file's bytes. */
  CHECK_EQ(app_fs_read(fd, buf, sizeof(buf)), 0);
  CHECK_EQ(app_fs_lseek(fd, 0, SEEK_END), 17);
  CHECK_EQ(app_fs_lseek(fd, 6, SEEK_SET), 6);
  CHECK_EQ(app_fs_read(fd, buf, 4), 4);
  CHECK(!memcmp(buf, "from", 4));
  CHECK_EQ(app_fs_lseek(fd, -2, SEEK_CUR), 8);
  CHECK_EQ(app_fs_lseek(fd, 18, SEEK_SET), -EINVAL);
  CHECK_EQ(app_fs_lseek(fd, -1, SEEK_SET), -EINVAL);
  CHECK_EQ(app_fs_fstat(fd, &st), 0);
  CHECK_EQ(st.st_size, 17);
  CHECK(S_ISREG(st.st_mode));
  CHECK_EQ(app_fs_close(fd), 0);

  fd = app_fs_open("romfs:/empty.txt", O_RDONLY);
  CHECK(fd >= APP_FD_FIRST);
  CHECK_EQ(app_fs_read(fd, buf, sizeof(buf)), 0);
  CHECK_EQ(app_fs_close(fd), 0);
}

/* A file bigger than FatFs's buffers, read in uneven pieces and from the
 * middle; two files open at once. */
static void t_big(void) {
  static unsigned char buf[70000];
  char h[8];
  long got = 0;
  int bad = 0, fd, fd2;
  disk();
  fd = app_fs_open("romfs:/big.bin", O_RDONLY);
  fd2 = app_fs_open("romfs:/hello.txt", O_RDONLY);
  CHECK(fd >= APP_FD_FIRST && fd2 >= APP_FD_FIRST && fd != fd2);
  for (int step = 1; got < 70000; step = step * 3 % 9001 + 1) {
    int n = app_fs_read(fd, buf + got, (size_t)step);
    if (n <= 0)
      break;
    got += n;
    if (got % 5 == 0) { /* the other file between reads */
      CHECK_EQ(app_fs_lseek(fd2, 0, SEEK_SET), 0);
      CHECK_EQ(app_fs_read(fd2, h, 5), 5);
      CHECK(!memcmp(h, "Hello", 5));
    }
  }
  CHECK_EQ(got, 70000);
  for (long i = 0; i < 70000; i++)
    bad += buf[i] != big_at(i);
  CHECK_EQ(bad, 0);
  CHECK_EQ(app_fs_read(fd, buf, 100), 0);
  CHECK_EQ(app_fs_lseek(fd, 65537, SEEK_SET), 65537);
  CHECK_EQ(app_fs_read(fd, buf, 10), 10);
  for (int i = 0; i < 10; i++)
    bad += buf[i] != big_at(65537 + i);
  CHECK_EQ(bad, 0);
  app_fs_close(fd);
  app_fs_close(fd2);
}

static void t_names(void) {
  struct stat st;
  size_t n;
  char *d;
  disk();
  /* A-Z ignored, "." and "..", "\", and no "/" after "romfs:". */
  CHECK_EQ(app_fs_stat("romfs:/models/LEVEL.g3d", &st), 0);
  CHECK_EQ(st.st_size, 5000);
  CHECK_EQ(app_fs_stat("romfs:/a/./b/../b.txt", &st), 0);
  CHECK_EQ(st.st_size, 1);
  CHECK_EQ(app_fs_stat("romfs:a\\b\\c.txt", &st), 0);
  CHECK_EQ(st.st_size, 2);
  CHECK_EQ(app_fs_stat("romfs://hello.txt", &st), 0);
  CHECK_EQ(app_fs_stat("romfs:/../hello.txt", &st), -ENOENT);
  CHECK_EQ(app_fs_stat("romfs:/nope.txt", &st), -ENOENT);
  CHECK_EQ(app_fs_stat("romfs:/hello.txt/x", &st), -ENOENT);
  CHECK_EQ(app_fs_stat("romfs:/hello", &st), -ENOENT);
  /* Folders: the top, and any start of a name before a "/". */
  CHECK_EQ(app_fs_stat("romfs:/", &st), 0);
  CHECK(S_ISDIR(st.st_mode));
  CHECK_EQ(app_fs_stat("romfs:", &st), 0);
  CHECK_EQ(app_fs_stat("romfs:/a/b", &st), 0);
  CHECK(S_ISDIR(st.st_mode));
  CHECK_EQ(app_fs_stat("romfs:/Models/", &st), 0);
  CHECK(S_ISDIR(st.st_mode));
  CHECK_EQ(app_fs_stat("romfs:/Mod", &st), -ENOENT);
  CHECK(fs_exists("romfs:/sounds/beep.wav"));
  CHECK(!fs_is_dir("romfs:/sounds/beep.wav"));
  CHECK(fs_is_dir("romfs:/sounds"));
  CHECK(!fs_exists("romfs:/sounds/boop.wav"));
  d = fs_read_file("romfs:/a/b/c.txt", &n);
  CHECK(d && n == 2 && !strcmp(d, "cc"));
  free(d);
  d = fs_read_file("romfs:/empty.txt", &n);
  CHECK(d && n == 0 && !d[0]);
  free(d);
  CHECK(fs_read_file("romfs:/a", &n) == NULL);
  /* The card's own files are as they were. */
  CHECK(fs_exists(g_host_app_path));
  CHECK(!fs_exists("/hello.txt"));
}

static int list(const char *path, int *dirs, char *names, size_t max) {
  DIR *d = opendir(path);
  struct dirent *e;
  int n = 0;
  *dirs = 0;
  names[0] = '\0';
  if (!d)
    return -1;
  while ((e = readdir(d)) != NULL) {
    n++;
    if (e->d_type == DT_DIR)
      (*dirs)++;
    if (strlen(names) + strlen(e->d_name) + 2 < max) {
      strcat(names, e->d_name);
      strcat(names, e->d_type == DT_DIR ? "/ " : " ");
    }
  }
  closedir(d);
  return n;
}

static void t_dirs(void) {
  char names[256];
  int dirs;
  DIR *d;
  disk();
  CHECK_EQ(list("romfs:/", &dirs, names, sizeof(names)), 6);
  CHECK_EQ(dirs, 3);
  CHECK(!strcmp(names, "a/ big.bin empty.txt hello.txt Models/ sounds/ "));
  CHECK_EQ(list("romfs:/a", &dirs, names, sizeof(names)), 2);
  CHECK_EQ(dirs, 1);
  CHECK(!strcmp(names, "b/ b.txt ") || !strcmp(names, "b.txt b/ "));
  CHECK_EQ(list("romfs:/A/B/", &dirs, names, sizeof(names)), 1);
  CHECK(!strcmp(names, "c.txt "));
  errno = 0;
  CHECK(opendir("romfs:/hello.txt") == NULL && errno == ENOTDIR);
  CHECK(opendir("romfs:/none") == NULL && errno == ENOENT);
  /* Again from the start. */
  d = opendir("romfs:/sounds");
  CHECK(d != NULL);
  CHECK(readdir(d) != NULL);
  CHECK(readdir(d) == NULL);
  rewinddir(d);
  CHECK(readdir(d) != NULL);
  closedir(d);
}

static void t_read_only(void) {
  char fp[64];
  int fd;
  disk();
  CHECK_EQ(app_fs_open("romfs:/hello.txt", O_WRONLY), -EROFS);
  CHECK_EQ(app_fs_open("romfs:/hello.txt", O_RDWR), -EROFS);
  CHECK_EQ(app_fs_open("romfs:/new.txt", O_WRONLY | O_CREAT), -EROFS);
  CHECK_EQ(app_fs_open("romfs:/nope.txt", O_RDONLY), -ENOENT);
  CHECK_EQ(app_fs_open("romfs:/a", O_RDONLY), -EISDIR);
  CHECK_EQ(app_fs_unlink("romfs:/hello.txt"), -EROFS);
  CHECK_EQ(app_fs_mkdir("romfs:/x"), -EROFS);
  CHECK_EQ(app_fs_rename("romfs:/hello.txt", "/x.txt"), -EROFS);
  CHECK_EQ(app_fs_rename("/x.txt", "romfs:/x.txt"), -EROFS);
  CHECK_EQ(app_fs_chdir("romfs:/a"), -ENOTSUP);
  CHECK(!fs_write_file("romfs:/hello.txt", "x", 1));
  CHECK(!fs_mkdir("romfs:/x"));
  CHECK(!app_fs_path("romfs:/hello.txt", fp, sizeof(fp)));
  fd = app_fs_open("romfs:/hello.txt", O_RDONLY);
  CHECK_EQ(app_fs_write(fd, "x", 1), -EBADF);
  CHECK_EQ(app_fs_ftruncate(fd, 0), -EINVAL);
  CHECK_EQ(app_fs_fsync(fd), 0);
  app_fs_close(fd);
}

/* An app without a pack, and one whose footer points nowhere. */
static void t_no_pack(void) {
  struct stat st;
  fixture();
  disk_with(36 + 300 + 2056);
  CHECK_EQ(app_fs_stat("romfs:/hello.txt", &st), -ENOENT);
  CHECK_EQ(app_fs_open("romfs:/hello.txt", O_RDONLY), -ENOENT);
  CHECK(!fs_exists("romfs:/"));
  CHECK(opendir("romfs:/") == NULL);
}

static void t_bad_footer(void) {
  struct stat st;
  int fd;
  disk();
  /* The size in the footer one too big: no pack where it says. */
  g_app[g_app_len - 16] += 1;
  fd = app_fs_open(g_host_app_path, O_WRONLY | O_TRUNC);
  CHECK_EQ(app_fs_write(fd, g_app, (size_t)g_app_len), g_app_len);
  app_fs_close(fd);
  CHECK_EQ(app_fs_stat("romfs:/hello.txt", &st), -ENOENT);
}

/* snd_load()'s reader on a WAV inside the app. */
static void t_wav(void) {
  const char *file;
  u32 base, size;
  u8 out[512];
  WavInfo info;
  int bad = 0;
  disk();
  CHECK_EQ(app_romfs_locate("romfs:/sounds/beep.wav", &file, &base, &size), 0);
  CHECK_EQ(size, 44 + 400);
  CHECK_EQ(wav_load_range(file, base, size, out, sizeof(out), 1, &info), WAV_OK);
  CHECK_EQ(info.samples, 400);
  CHECK_EQ(info.rate, 8000);
  CHECK_EQ(info.depth, 8);
  for (int i = 0; i < 400; i++)
    bad += out[i] != (u8)(((i * 3) & 0xFF) - 128);
  CHECK_EQ(bad, 0);
  /* Cut short, it reads what is there. */
  CHECK_EQ(wav_load_range(file, base, 44 + 100, out, sizeof(out), 1, &info), WAV_OK);
  CHECK_EQ(info.samples, 100);
  /* A range starting at the file's own start: not a WAV. */
  CHECK_EQ(wav_load_range(file, 0, size, out, sizeof(out), 1, &info), WAV_ERR_FORMAT);
}

SCENARIOS("romfs", S(t_read), S(t_big), S(t_names), S(t_dirs), S(t_read_only),
          S(t_no_pack), S(t_bad_footer), S(t_wav))
