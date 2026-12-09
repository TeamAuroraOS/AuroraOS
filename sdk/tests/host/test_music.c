/* Music (sdk/runtime/app_music.c) through the real app_fs.c, app_romfs.c and
 * FatFs on a RAM disk, against a model of core 0's side (Video11.c and
 * Audio11.c's stream): it publishes the clock in VideoMail, starts the two
 * channels when audio_seq moves, takes audio_live_vol from core 157, and
 * plays the rings as CSND would, keeping every sample it plays; from core
 * 158 it publishes where CSND is reading (audio_pos). CSND can be made to run
 * faster or slower than the clock says (k.speed; on a console the two agree
 * to 0.05%, but the runtime must not depend on it), and its address
 * register can be made to stick (k.stuck). So the checks are
 * on what the speakers would have played, sample for sample,
 * against the songs as sdk/qoaconv.py decodes them (run.py's
 * music_fixtures()). */
#include "app_internal.h"
#include "check.h"
#include "hostrt.h"
#include "model.h"
#include "video.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define RATE 32728u
#define MARGIN 2048u
#define RAMP 256u

/* ---- The rings in memory a 32-bit address can name ----------------------- */

void *memalign(size_t align, size_t n) {
  static unsigned char *pool;
  static size_t used;
  if (!pool) {
    pool = mmap((void *)(uintptr_t)0x30000000u, 8u << 20, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (pool != (void *)(uintptr_t)0x30000000u) {
      printf("  cannot map the rings' memory\n");
      exit(2);
    }
  }
  used = (used + align - 1) & ~(align - 1);
  used += n;
  return pool + used - n;
}

/* ---- Core 0 and CSND -------------------------------------------------------- */

#define CAP_MAX (40u * RATE)

static struct {
  int on;
  uint32_t left, right, samples, rate, csnd_rate;
  uint32_t vol, live_seen, starts;
  uint64_t start_us, played;
  double speed; /* CSND's real rate against what the clock says */
  int stuck;    /* the address register does not move (2: after a lap) */
} k;
static int16_t *cap_l, *cap_r; /* what played, unscaled */
static uint16_t *cap_v;        /* at what volume (0x8000 full) */
static uint32_t g_version;

static VideoMail *mail(void) { return (VideoMail *)(uintptr_t)VIDEO_MAIL_ADDR; }

static float fabsf_(float x) { return x < 0 ? -x : x; }
#define fabsf fabsf_

static void core0(void) {
  VideoMail *m = mail();
  uint64_t now = host_now_us();
  if (m->magic != VIDEO_MAIL_MAGIC) {
    k.on = 0; /* audio11_stream(0, ...) */
    return;
  }
  /* CSND up to now, then the clock: the ARM9 never sees a time whose
   * samples have not been played yet. */
  if (k.on) {
    uint64_t want = (uint64_t)((double)(now - k.start_us) * k.csnd_rate * k.speed / 1e6);
    const int16_t *l = (const int16_t *)(uintptr_t)k.left;
    const int16_t *r = (const int16_t *)(uintptr_t)k.right;
    for (; k.played < want; k.played++) {
      uint32_t at = (uint32_t)(k.played % k.samples);
      if (k.played < CAP_MAX) {
        cap_l[k.played] = l[at];
        cap_r[k.played] = r[at];
        cap_v[k.played] = (uint16_t)k.vol;
      }
    }
  }
  if (g_version >= AUDIO_POS_VERSION)
    m->audio_pos = !k.on                                 ? 0u
                   : k.stuck == 1                          ? k.left
                   : k.stuck == 2 && k.played >= k.samples ? k.left + k.samples * 2u - 2u
                                                           : k.left + (uint32_t)(k.played % k.samples) * 2u;
  m->now_us = (uint32_t)now;
  if (m->audio_seen != m->audio_seq) {
    k.on = m->audio_bytes != 0;
    k.left = m->audio_left;
    k.right = m->audio_right;
    k.samples = m->audio_bytes / 2u;
    k.rate = m->audio_rate;
    k.csnd_rate = 0x3FEC3FCu / (0x3FEC3FCu / k.rate);
    k.vol = m->audio_vol && m->audio_vol <= 0x8000u ? m->audio_vol : 0x8000u;
    k.start_us = now;
    k.played = 0;
    k.starts++;
    m->audio_start_us = (uint32_t)now;
    if (g_version >= AUDIO_POS_VERSION)
      m->audio_pos = k.left;
    m->audio_seen = m->audio_seq;
    k.live_seen = 0;
  }
  if (g_version >= AUDIO_MUSIC_VERSION && m->audio_live_vol != k.live_seen) {
    k.live_seen = m->audio_live_vol;
    if (k.live_seen & VIDEO_LIVE_VOL) {
      uint32_t v = k.live_seen & 0xFFFFu;
      k.vol = v && v <= 0x8000u ? v : 0x8000u;
    }
  }
}

/* ---- The songs ---------------------------------------------------------------- */

typedef struct {
  int16_t *s; /* interleaved */
  uint32_t n, ch;
} Ref;

static void *slurp(const char *name, long *len) {
  char path[512];
  const char *dir = getenv("MUSIC_FIXTURES");
  FILE *f;
  void *d;
  snprintf(path, sizeof(path), "%s/%s", dir ? dir : ".", name);
  f = fopen(path, "rb");
  if (!f) {
    printf("  no fixture %s\n", path);
    exit(2);
  }
  fseek(f, 0, SEEK_END);
  *len = ftell(f);
  fseek(f, 0, SEEK_SET);
  d = malloc((size_t)*len);
  if (fread(d, 1, (size_t)*len, f) != (size_t)*len)
    exit(2);
  fclose(f);
  return d;
}

static Ref ref(const char *name, uint32_t ch) {
  char raw[64];
  long len;
  Ref r;
  snprintf(raw, sizeof(raw), "%s.raw", name);
  r.s = slurp(raw, &len);
  r.ch = ch;
  r.n = (uint32_t)(len / 2 / (long)ch);
  return r;
}

static int16_t ref_l(const Ref *r, uint32_t i) { return r->s[i * r->ch]; }
static int16_t ref_r(const Ref *r, uint32_t i) { return r->s[i * r->ch + r->ch - 1u]; }

/* A file from the fixtures onto the card. */
static void put(const char *name, const char *dest) {
  long len;
  void *d = slurp(name, &len);
  int fd = app_fs_open(dest, O_WRONLY | O_CREAT | O_TRUNC);
  CHECK(fd >= APP_FD_FIRST);
  CHECK_EQ(app_fs_write(fd, d, (size_t)len), len);
  CHECK_EQ(app_fs_close(fd), 0);
  free(d);
}

static void setup(uint32_t version) {
  model_reset(version);
  g_version = version;
  memset(&k, 0, sizeof(k));
  k.speed = 1.0;
  if (!cap_l) {
    cap_l = calloc(CAP_MAX, 2);
    cap_r = calloc(CAP_MAX, 2);
    cap_v = calloc(CAP_MAX, 2);
  }
  model_hook = core0;
  host_ramdisk(64);
  CHECK(fs_mkdir("/Aurora/Apps/C"));
  CHECK(fs_mkdir("/music"));
  put("song.qoa", "/music/song.qoa");
  put("loop.qoa", "/music/loop.qoa");
  put("mono.qoa", "/music/mono.qoa");
  put("app.bin", g_host_app_path);
}

/* What app_loop() does for the music, `n` frames of 1/60 s. */
static void frames(uint32_t n) {
  while (n--) {
    host_advance(16667u);
    model_step();
    if (app_music_tick)
      app_music_tick();
  }
}

/* Time passing with no app_loop(): a stall. */
static void stall_ms(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i++) {
    host_advance(1000u);
    model_step();
  }
}

/* How many of cap[from + i] equal song[at + i], for i < n (stereo). */
static uint32_t same(const Ref *r, uint64_t from, uint32_t at, uint32_t n) {
  uint32_t ok = 0;
  for (uint32_t i = 0; i < n; i++)
    ok += cap_l[from + i] == ref_l(r, at + i) && cap_r[from + i] == ref_r(r, at + i);
  return ok;
}

static void first_miss(const Ref *r, uint64_t from, uint32_t at, uint32_t n) {
  int shown = 0;
  for (uint32_t i = 0; i < n && shown < 6; i++)
    if (cap_l[from + i] != ref_l(r, at + i) || cap_r[from + i] != ref_r(r, at + i)) {
      printf("    miss at +%u (cap %llu, song %u): %d,%d want %d,%d\n", i,
             (unsigned long long)(from + i), at + i, cap_l[from + i], cap_r[from + i],
             ref_l(r, at + i), ref_r(r, at + i));
      shown++;
      if (shown == 3) i += 1000;
    }
}

static uint32_t silent(uint64_t from, uint64_t to) {
  uint32_t z = 0;
  for (uint64_t i = from; i < to; i++)
    z += !cap_l[i] && !cap_r[i];
  return (uint32_t)(to - from) - z; /* the samples that were not */
}

/* ---- Scenarios ------------------------------------------------------------------ */

static void t_play(void) {
  Ref r = ref("song", 2);
  setup(158);
  CHECK(music_available());
  CHECK(music_play("/music/song.qoa"));
  CHECK(music_playing());
  CHECK_EQ(k.starts, 1);
  CHECK_EQ(k.rate, RATE);
  frames(60u * 8u); /* 8 s: the song (3.3 s) twice and a bit */
  CHECK(k.played > MARGIN + 2u * r.n + RATE);
  /* Silence before the margin, then the song, then the song again: the
   * loop's seam is seamless. */
  CHECK_EQ(silent(0, MARGIN), 0);
  CHECK_EQ(same(&r, MARGIN, 0, r.n), r.n);
  CHECK_EQ(same(&r, MARGIN + r.n, 0, r.n), r.n);
  CHECK_EQ(same(&r, MARGIN + 2u * r.n, 0, RATE), RATE);
  /* At 62%, set on the channels, not in the samples. */
  CHECK_EQ(cap_v[MARGIN + 1000u], 62u * 0x8000u / 100u);
  CHECK(fabsf(music_length() - (float)r.n / RATE) < 0.001f);
  {
    float want = (float)((k.played - MARGIN) % r.n) / RATE;
    printf("  position %.3f s, expected %.3f s\n", (double)music_position(), (double)want);
    CHECK(fabsf(music_position() - want) < 0.03f);
  }
  CHECK(app_music_stream);
  app_music_leave();
  CHECK_EQ(mail()->magic, 0);
  CHECK(!app_music_stream);
  CHECK(!music_playing());
}

static void t_romfs(void) {
  Ref r = ref("song", 2);
  setup(158);
  CHECK(music_play("romfs:/Music/Song.qoa")); /* names ignore case */
  frames(60u * 2u);
  CHECK_EQ(same(&r, MARGIN, 0, RATE), RATE);
}

static void t_loop_points(void) {
  Ref r = ref("loop", 2);
  const uint32_t a = RATE, b = 2u * RATE, len = b - a;
  setup(158);
  CHECK(music_play("/music/loop.qoa")); /* the file's loop: 1.0 to 2.0 s */
  frames(60u * 6u);
  CHECK_EQ(same(&r, MARGIN, 0, b), b);
  for (uint32_t i = 0; i < 3; i++)
    CHECK_EQ(same(&r, MARGIN + b + i * len, a, len), len);
  /* music_loop() over the file's: 0.5 to 1.5 s, heard once what was
   * already decoded (about 2 s) has played. */
  music_loop(0.5f, 1.5f);
  frames(60u * 5u);
  {
    /* Find a seam of the new loop: from there, 0.5..1.5 s twice over. */
    uint64_t at = 0;
    for (uint64_t i = MARGIN + b + 3u * len; i + RATE + 64u < k.played; i++)
      if (same(&r, i, RATE / 2u, 64) == 64 && same(&r, i - 64u, 3u * RATE / 2u - 64u, 64) == 64) {
        at = i;
        break;
      }
    CHECK(at != 0);
    if (at)
      CHECK_EQ(same(&r, at, RATE / 2u, RATE), RATE); /* one time round, whole */
  }
}

static void t_once(void) {
  Ref r = ref("loop", 2);
  setup(158);
  CHECK(music_play_once("/music/loop.qoa"));
  frames(60u * 4u);
  CHECK_EQ(same(&r, MARGIN, 0, r.n), r.n);
  CHECK_EQ(silent(MARGIN + r.n, k.played), 0);
  CHECK(!music_playing());
  /* A seek after the end plays again. */
  music_seek(0.0f);
  CHECK(!music_playing()); /* a song that has ended does not seek */
  CHECK(music_play_once("/music/loop.qoa"));
  frames(30);
  CHECK(music_playing());
}

static void t_pause(void) {
  Ref r = ref("song", 2);
  uint64_t p0, r0;
  uint32_t pos;
  setup(158);
  CHECK(music_play("/music/song.qoa"));
  frames(60);
  music_pause();
  CHECK(music_paused());
  p0 = k.played;
  pos = (uint32_t)(music_position() * RATE + 0.5f);
  CHECK(pos > 0 && pos < r.n);
  frames(60);
  /* Within the margin it goes on, then fades out and is silent. */
  CHECK_EQ(silent(p0 + MARGIN + RAMP, k.played), 0);
  CHECK(fabsf(music_position() * RATE - pos) < 1.0f); /* held while paused */
  r0 = k.played;
  music_resume();
  CHECK(!music_paused());
  frames(60);
  {
    /* The song goes on from where it paused, after a short fade in. */
    uint64_t at = 0;
    for (uint64_t i = r0; i < r0 + 2u * MARGIN; i++)
      if (cap_l[i] || cap_r[i]) {
        at = i;
        break;
      }
    CHECK(at != 0);
    printf("  resumed %llu samples after resume()\n", (unsigned long long)(at - r0));
    CHECK(at >= r0 && at <= r0 + MARGIN + 600u);
    /* It goes on from where the sound stopped (the fade in starts at 0, so
     * the first sound is one sample in). */
    CHECK_EQ(same(&r, at - 1u + RAMP, pos + RAMP, 4096), 4096);
  }
}

static void t_seek(void) {
  Ref r = ref("song", 2);
  uint64_t s0;
  setup(158);
  CHECK(music_play("/music/song.qoa"));
  frames(30);
  s0 = k.played;
  music_seek(2.0f);
  frames(90);
  {
    uint64_t cut = s0 + MARGIN;
    /* Up to the cut, the song from the top; after it, from 2.0 s. */
    CHECK_EQ(same(&r, MARGIN, 0, (uint32_t)(cut - RAMP - MARGIN)), (uint32_t)(cut - RAMP - MARGIN));
    {
      uint64_t at = cut;
      while (at < cut + MARGIN && !cap_l[at] && !cap_r[at])
        at++;
      printf("  after the seek the song comes back %llu samples after the cut\n",
             (unsigned long long)(at - cut));
      CHECK(at - cut < 64u);
      CHECK_EQ(same(&r, cut + RAMP, 2u * RATE + RAMP, RATE), RATE);
    }
  }
  {
    /* From 2.0 s, round the loop at the song's end (3.3 s). */
    uint32_t want = (2u * RATE + (uint32_t)(k.played - s0 - MARGIN)) % r.n;
    CHECK(fabsf(music_position() - (float)want / RATE) < 0.03f);
  }
}

static void t_stall(void) {
  uint64_t s0, s1;
  setup(158);
  CHECK(music_play("/music/song.qoa"));
  frames(60u * 5u); /* past the rings' 4 s, so they hold old sound */
  s0 = k.played;
  stall_ms(3000); /* a load with no app_loop() */
  s1 = k.played;
  /* About two seconds ahead were written, then silence, never old sound. */
  {
    uint64_t end = s0;
    while (end < s1 && (cap_l[end] || cap_r[end]))
      end++;
    printf("  a 3 s stall played %.2f s more, then silence\n", (double)(end - s0) / RATE);
    CHECK(end - s0 > RATE * 19u / 10u);
    CHECK(end - s0 < RATE * 21u / 10u);
    if (end < s1)
      CHECK_EQ(silent(end + 1u, s1), 0);
  }
  frames(60);
  CHECK(silent(s1, k.played) > RATE / 2u); /* going again */
  CHECK(music_playing());
}

static void t_volume(void) {
  setup(158);
  CHECK(music_play("/music/song.qoa"));
  frames(10);
  music_volume(30);
  frames(2);
  CHECK_EQ(k.vol, 30u * 0x8000u / 100u);
  CHECK_EQ(music_get_volume(), 30);
  music_fade(100, 1.0f);
  frames(30);
  printf("  half way through a fade from 30 to 100: %d\n", music_get_volume());
  CHECK(music_get_volume() > 55 && music_get_volume() < 75);
  frames(40);
  CHECK_EQ(music_get_volume(), 100);
  CHECK_EQ(k.vol, 0x8000u);
  music_volume(0);
  frames(2);
  CHECK_EQ(k.vol, 1u); /* silence, as a volume the core takes */
  music_volume(80);
  music_fade_out(0.5f);
  frames(20);
  CHECK(music_playing());
  frames(20);
  CHECK(!music_playing());
}

/* An older core takes no live volume: the volume goes into the samples. */
static void t_old_core(void) {
  Ref r = ref("song", 2);
  uint32_t ok = 0;
  setup(156);
  CHECK(music_play("/music/song.qoa"));
  frames(60u * 2u);
  CHECK_EQ(k.vol, 0x8000u);
  for (uint32_t i = 0; i < RATE; i++) {
    int want_l = (ref_l(&r, i) * (int)(62u * 0x8000u / 100u)) >> 15;
    int want_r = (ref_r(&r, i) * (int)(62u * 0x8000u / 100u)) >> 15;
    ok += cap_l[MARGIN + i] == want_l && cap_r[MARGIN + i] == want_r;
  }
  CHECK_EQ(ok, RATE);
}

static void t_too_old(void) {
  setup(124);
  CHECK(!music_available());
  CHECK(!music_play("/music/song.qoa"));
  printf("  core 124: %s\n", music_error());
}

static void t_mono_and_rates(void) {
  Ref m = ref("mono", 1), s = ref("song", 2);
  uint32_t ok = 0;
  setup(158);
  CHECK(music_play("/music/mono.qoa"));
  CHECK_EQ(k.rate, 22050u);
  frames(60);
  for (uint32_t i = 0; i < 22050u / 2u; i++)
    ok += cap_l[MARGIN + i] == ref_l(&m, i) && cap_r[MARGIN + i] == ref_l(&m, i);
  CHECK_EQ(ok, 22050u / 2u);
  /* Another rate starts the channels again. */
  CHECK(music_play("/music/song.qoa"));
  CHECK_EQ(k.starts, 2);
  CHECK_EQ(k.rate, RATE);
  frames(60);
  CHECK_EQ(same(&s, MARGIN, 0, RATE / 2u), RATE / 2u);
  /* The same rate does not: the old song fades and the new one follows. */
  CHECK(music_play("/music/loop.qoa"));
  CHECK_EQ(k.starts, 2);
}

static void t_errors(void) {
  static const char junk[] = "this is not a song at all, not even close";
  int fd;
  setup(158);
  CHECK(!music_play("/music/none.qoa"));
  printf("  missing: %s\n", music_error());
  CHECK(strlen(music_error()) > 0);
  fd = app_fs_open("/music/junk.qoa", O_WRONLY | O_CREAT | O_TRUNC);
  app_fs_write(fd, junk, sizeof(junk));
  app_fs_close(fd);
  CHECK(!music_play("/music/junk.qoa"));
  printf("  junk: %s\n", music_error());
  CHECK(!music_play("romfs:/nothing.qoa"));
  CHECK(!music_playing());
  /* A good song after the failures still plays. */
  CHECK(music_play("/music/song.qoa"));
  CHECK_EQ(music_error()[0], 0);
}

/* CSND 6% faster than the clock says, then 6% slower: with its address
 * (core 158) the music follows it and never runs dry. */
static void drift_by(double speed) {
  Ref r = ref("song", 2);
  MusicStats st;
  uint64_t n;
  setup(158);
  k.speed = speed;
  CHECK(music_play("/music/song.qoa"));
  frames(60u * 20u);
  music_stats(&st);
  printf("  CSND at %.2fx: csnd_position %d, drift %d samples over %u, underruns %d\n", speed,
         st.csnd_position, st.drift, st.played, st.underruns);
  CHECK(st.csnd_position);
  CHECK_EQ(st.underruns, 0);
  CHECK(st.drift * (speed > 1.0 ? 1 : -1) > (int)(st.played / 25u));
  /* The song, round and round, every sample in place. */
  n = k.played - MARGIN;
  {
    uint32_t ok = 0;
    for (uint64_t i = 0; i < n; i++) {
      uint32_t at = (uint32_t)(i % r.n);
      ok += cap_l[MARGIN + i] == ref_l(&r, at) && cap_r[MARGIN + i] == ref_r(&r, at);
    }
    CHECK_EQ(ok, (uint32_t)n);
  }
}

static void t_csnd_fast(void) { drift_by(1.06); }
static void t_csnd_slow(void) { drift_by(0.94); }

/* Core 157 has only the time: the drift wins in the end, but the next song
 * starts the stream again and plays. */
static void t_drift_old_core(void) {
  Ref r = ref("song", 2);
  MusicStats st;
  setup(157);
  k.speed = 1.06;
  CHECK(music_play("/music/song.qoa"));
  frames(60u * 45u);
  music_stats(&st);
  CHECK(!st.csnd_position);
  {
    /* CSND has overtaken what was decoded without the runtime knowing (as
     * on the console): what plays is no longer the song in order. */
    uint64_t from = k.played - 5u * RATE;
    uint32_t ok = 0;
    for (uint64_t i = from; i < k.played; i++) {
      uint32_t at = (uint32_t)((i - MARGIN) % r.n);
      ok += cap_l[i] == ref_l(&r, at) && cap_r[i] == ref_r(&r, at);
    }
    printf("  core 157, CSND at 1.06x: %.0f%% of the last 5 s in place\n",
           100.0 * ok / (5.0 * RATE));
    CHECK(ok < 5u * RATE / 2u);
  }
  CHECK(music_play("/music/song.qoa"));
  CHECK_EQ(k.starts, 2);
  frames(60);
  CHECK_EQ(same(&r, MARGIN, 0, RATE / 2u), RATE / 2u);
}

/* An address register that does not move is found out, and the time used. */
static void t_stuck_register(void) {
  Ref r = ref("song", 2);
  MusicStats st;
  setup(158);
  k.stuck = 1;
  CHECK(music_play("/music/song.qoa"));
  frames(60u * 8u);
  music_stats(&st);
  CHECK(!st.csnd_position);
  CHECK_EQ(st.underruns, 0);
  CHECK_EQ(same(&r, MARGIN, 0, r.n), r.n);
  CHECK_EQ(same(&r, MARGIN + r.n, 0, RATE), RATE);
  /* The next song starts the stream again, as on an older core. */
  CHECK(music_play("/music/song.qoa"));
  CHECK_EQ(k.starts, 2);
}

/* An address that moves for a lap of the rings and then stops is given up
 * within a second, and the song plays on by the time. */
static void t_register_stops(void) {
  Ref r = ref("song", 2);
  MusicStats st;
  uint32_t ok = 0;
  setup(158);
  k.stuck = 2;
  CHECK(music_play("/music/song.qoa"));
  frames(60u * 12u);
  music_stats(&st);
  CHECK(!st.csnd_position);
  for (uint64_t i = MARGIN; i < k.played; i++) {
    uint32_t at = (uint32_t)((i - MARGIN) % r.n);
    ok += cap_l[i] == ref_l(&r, at) && cap_r[i] == ref_r(&r, at);
  }
  printf("  the address stopped after a lap: %.2f%% of 12 s in place, underruns %d\n",
         100.0 * ok / (double)(k.played - MARGIN), st.underruns);
  CHECK(ok > (uint32_t)((k.played - MARGIN) * 97u / 100u));
}

SCENARIOS("music", S(t_play), S(t_romfs), S(t_loop_points), S(t_once), S(t_pause),
          S(t_seek), S(t_stall), S(t_volume), S(t_old_core), S(t_too_old), S(t_mono_and_rates),
          S(t_errors), S(t_csnd_fast), S(t_csnd_slow), S(t_drift_old_core),
          S(t_stuck_register), S(t_register_stops))
