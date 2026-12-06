/* romfs:/ - the files an app carries inside its own .bin (sdk/romfs.py has
 * the format). The directory is read from the app's file the first time a
 * romfs:/ path is used and kept (16 bytes a file plus the names); the
 * files' bytes are read from the card as they are asked for, through a
 * FatFs handle on the app's file, so nothing is loaded up front.
 *
 * Names are looked up ignoring the case of A-Z, as the SD card's are, and
 * "." and ".." work in paths, so a glTF file's relative paths find their
 * neighbours. romfs:/ is read-only. */
#include "app_internal.h"
#include "ff.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define ROMFS_PREFIX "romfs:"
#define FOOTER_MAGIC "ROMFSEND"

typedef struct {
  u32 name, data, size, flags;
} RomEntry;

static struct {
  int state;  /* 0 not looked at yet, 1 ready, -1 no romfs */
  char file[FS_NAME_MAX + 8]; /* the app's file, as a FatFs path */
  u32 base;   /* where the pack starts in it */
  u32 count;
  RomEntry *e;
  char *names;
  u32 names_bytes;
} g_rom;

static u32 rd32(const u8 *p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

bool app_romfs_path(const char *path) {
  return path && !strncmp(path, ROMFS_PREFIX, sizeof(ROMFS_PREFIX) - 1);
}

/* Reads the footer and the directory; false (and nothing kept) if the app
 * has no pack or it does not look right. */
static bool load(void) {
  static FIL f;
  u8 foot[16], head[16];
  UINT got;
  u32 fsize, size, count, names, dir;
  bool ok = false;

  if (g_rom.state)
    return g_rom.state > 0;
  g_rom.state = -1;
  if (!app_fs_mount() || !app_fs_path(app_path(), g_rom.file, sizeof(g_rom.file)) ||
      f_open(&f, g_rom.file, FA_READ) != FR_OK)
    return false;
  fsize = (u32)f_size(&f);
  if (fsize < 36u + 16u + 16u || f_lseek(&f, fsize - 16u) != FR_OK ||
      f_read(&f, foot, 16, &got) != FR_OK || got != 16 ||
      memcmp(foot + 8, FOOTER_MAGIC, 8))
    goto done;
  size = rd32(foot);
  if (size < 16u || size > fsize - 16u - 36u)
    goto done;
  g_rom.base = fsize - 16u - size;
  if (f_lseek(&f, g_rom.base) != FR_OK || f_read(&f, head, 16, &got) != FR_OK ||
      got != 16 || memcmp(head, "AROM", 4) || rd32(head + 4) != 1u)
    goto done;
  count = rd32(head + 8);
  names = rd32(head + 12);
  if (count > 65535u || names > size || 16u + 16u * count > size - names)
    goto done;
  dir = 16u * count + names;
  g_rom.e = malloc(dir + 1u);
  if (!g_rom.e || f_read(&f, g_rom.e, dir, &got) != FR_OK || got != dir)
    goto done;
  g_rom.names = (char *)g_rom.e + 16u * count;
  g_rom.names[names] = '\0'; /* the last name ends, whatever the file says */
  for (u32 i = 0; i < count; i++) {
    const RomEntry *e = &g_rom.e[i];
    if (e->name >= names || e->data > size || e->size > size - e->data)
      goto done;
  }
  g_rom.count = count;
  g_rom.names_bytes = names;
  g_rom.state = 1;
  ok = true;
done:
  f_close(&f);
  if (!ok) {
    free(g_rom.e);
    g_rom.e = NULL;
  }
  return ok;
}

/* `path` without "romfs:", tidied: no leading "/", "." and ".." worked out,
 * "\" read as "/". The length, or -ENAMETOOLONG, or -ENOENT for a path that
 * climbs above the top. */
static int tidy(const char *path, char *out, size_t max) {
  const char *p = path + sizeof(ROMFS_PREFIX) - 1;
  size_t n = 0;
  while (*p) {
    const char *e;
    size_t len;
    while (*p == '/' || *p == '\\')
      p++;
    if (!*p)
      break;
    for (e = p; *e && *e != '/' && *e != '\\'; e++)
      ;
    len = (size_t)(e - p);
    if (len == 2 && p[0] == '.' && p[1] == '.') {
      if (!n)
        return -ENOENT;
      while (n > 0 && out[n - 1] != '/')
        n--;
      if (n > 0)
        n--;
    } else if (!(len == 1 && p[0] == '.')) {
      if (n + (n ? 1 : 0) + len >= max)
        return -ENAMETOOLONG;
      if (n)
        out[n++] = '/';
      memcpy(out + n, p, len);
      n += len;
    }
    p = e;
  }
  out[n] = '\0';
  return (int)n;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Compares a name with `key` as the pack sorts them: bytes, with A-Z as
 * a-z. With `prefix`, a name that starts with the key counts as equal. */
static int cmp(const char *name, const char *key, bool prefix) {
  for (;; name++, key++) {
    int a = lower((u8)*name), b = lower((u8)*key);
    if (!b)
      return prefix || !a ? 0 : 1;
    if (a != b)
      return a - b;
  }
}

/* The first entry not below `key` (all of them below: count). */
static u32 lower_bound(const char *key) {
  u32 lo = 0, hi = g_rom.count;
  while (lo < hi) {
    u32 mid = (lo + hi) / 2;
    if (cmp(g_rom.names + g_rom.e[mid].name, key, false) < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

static const RomEntry *find_file(const char *rel) {
  u32 i = lower_bound(rel);
  return i < g_rom.count && !cmp(g_rom.names + g_rom.e[i].name, rel, false)
             ? &g_rom.e[i]
             : NULL;
}

/* Whether `rel` is a folder: the top, or the start of some name followed
 * by "/". */
static bool is_dir(const char *rel) {
  char key[FS_NAME_MAX + 2];
  size_t n = strlen(rel);
  u32 i;
  if (!n)
    return true;
  if (n + 2 > sizeof(key))
    return false;
  memcpy(key, rel, n);
  key[n] = '/';
  key[n + 1] = '\0';
  i = lower_bound(key);
  return i < g_rom.count && !cmp(g_rom.names + g_rom.e[i].name, key, true);
}

int app_romfs_stat(const char *path, bool *dir, u32 *size) {
  char rel[FS_NAME_MAX];
  const RomEntry *e;
  int n;
  if (!load())
    return -ENOENT;
  if ((n = tidy(path, rel, sizeof(rel))) < 0)
    return n;
  if ((e = find_file(rel)) != NULL) {
    *dir = false;
    *size = e->size;
    return 0;
  }
  if (is_dir(rel)) {
    *dir = true;
    *size = 0;
    return 0;
  }
  return -ENOENT;
}

int app_romfs_locate(const char *path, const char **file, u32 *base, u32 *size) {
  char rel[FS_NAME_MAX];
  const RomEntry *e;
  int n;
  if (!load())
    return -ENOENT;
  if ((n = tidy(path, rel, sizeof(rel))) < 0)
    return n;
  e = find_file(rel);
  if (!e)
    return is_dir(rel) ? -EISDIR : -ENOENT;
  *file = g_rom.file;
  *base = g_rom.base + e->data;
  *size = e->size;
  return 0;
}

int app_romfs_dir(const char *path, char *prefix, size_t max) {
  int n;
  if (!load())
    return -ENOENT;
  n = tidy(path, prefix, max - 1);
  if (n < 0)
    return n;
  if (find_file(prefix))
    return -ENOTDIR;
  if (!is_dir(prefix))
    return -ENOENT;
  if (n) {
    prefix[n] = '/';
    prefix[n + 1] = '\0';
  }
  return 0;
}

/* The next thing in the folder `prefix` ("" or "name/") from entry *at on:
 * a file, or a folder (once, however many files are in it). `last` holds
 * the name given before, to skip a folder's other files. */
bool app_romfs_dir_next(const char *prefix, u32 *at, char *last, FsEntry *out) {
  size_t plen = strlen(prefix);
  if (g_rom.state <= 0)
    return false;
  if (!*at && plen)
    *at = lower_bound(prefix);
  for (; *at < g_rom.count; (*at)++) {
    const RomEntry *e = &g_rom.e[*at];
    const char *name = g_rom.names + e->name, *rest, *slash;
    size_t len;
    if (plen && cmp(name, prefix, true))
      return false; /* past the folder: names in it are together */
    rest = name + plen;
    slash = strchr(rest, '/');
    len = slash ? (size_t)(slash - rest) : strlen(rest);
    if (!len || len >= FS_NAME_MAX)
      continue;
    if (slash && !strncmp(last, rest, len) && !last[len])
      continue; /* a folder already given */
    memcpy(out->name, rest, len);
    out->name[len] = '\0';
    out->is_dir = slash != NULL;
    out->size = slash ? 0 : e->size;
    memcpy(last, rest, len);
    last[len] = '\0';
    (*at)++;
    return true;
  }
  return false;
}
