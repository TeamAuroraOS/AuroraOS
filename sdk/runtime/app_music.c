/* Music: a .qoa file streamed from the card or romfs:/ and decoded on the
 * ARM9 as it plays (SDK 1.11).
 *
 * The core plays two looping rings of 16-bit samples, a side each, on voices
 * 6 and 7: the stream it has run for video since core 125, started through
 * VideoMail rather than a command (include/video.h). From core 158 the mail
 * says where CSND is reading (audio_pos). Worked out from the time alone, on
 * a console the music crackled and then died, though the two clocks agree
 * (to 0.05%): CSND reads a little behind where the time says. Older cores,
 * or a console where the address does not move, fall back to the time, and
 * each song starts the stream afresh so nothing wrong carries over. Each app_loop() this code decodes ahead of that
 * position, up to about two seconds, and silences what was played a little
 * before it, so a stall plays silence rather than old sound. Every position
 * below is in samples since the stream started; the rings wrap it.
 *
 * QOA keeps the predictor's state at the top of every frame of 5,120
 * samples, and every frame but the last is the same size, so a seek is one
 * read and a short decode. A loop is a seek done when the decoder reaches the
 * loop's end, written straight after what came before, so it is seamless.
 *
 * From core 157 the core sets the stream's volume while it plays, so fades
 * and pauses are immediate. An older core only takes a volume as the stream
 * starts; there the volume is applied to the samples as they are decoded,
 * and is heard as far ahead as the rings are written. */
#include "app_internal.h"
#include "audio.h"
#include "ff.h"
#include "video.h"

#include <malloc.h>
#include <string.h>

extern void os_dcache_clean_range(const void *p, u32 n);

#define RING        131072u /* samples a side: 4 s at the console's rate */
#define RING_MASK   (RING - 1u)
#define MARGIN      2048u   /* how far ahead of CSND a change can be made */
#define RAMP        256u    /* a fade over a cut, against clicks */
#define GUARD       4096u   /* what is silenced stays this far behind CSND */
#define START_FILL  8192u   /* written at once on a start, about 0.25 s */
#define STEP        3072u   /* the most decoded in a pass once going */
#define SLICE       20u
#define FRAME_LEN   (256u * SLICE)
#define FRAME_MAX   (8u + 16u * 2u + 256u * 8u * 2u)
#define SEGS        16
#define VOL_FULL    0x8000u
#define MUSIC_VOLUME 62 /* as snd_music(): under the effects */

static const s16 g_deq[16][8] = {
    {1, -1, 3, -3, 5, -5, 7, -7},
    {5, -5, 18, -18, 32, -32, 49, -49},
    {16, -16, 53, -53, 95, -95, 147, -147},
    {34, -34, 113, -113, 203, -203, 315, -315},
    {63, -63, 210, -210, 378, -378, 588, -588},
    {104, -104, 345, -345, 621, -621, 966, -966},
    {158, -158, 528, -528, 950, -950, 1477, -1477},
    {228, -228, 760, -760, 1368, -1368, 2128, -2128},
    {316, -316, 1053, -1053, 1895, -1895, 2947, -2947},
    {422, -422, 1405, -1405, 2529, -2529, 3934, -3934},
    {548, -548, 1828, -1828, 3290, -3290, 5117, -5117},
    {696, -696, 2320, -2320, 4176, -4176, 6496, -6496},
    {868, -868, 2893, -2893, 5207, -5207, 8099, -8099},
    {1064, -1064, 3548, -3548, 6386, -6386, 9933, -9933},
    {1286, -1286, 4288, -4288, 7718, -7718, 12005, -12005},
    {1536, -1536, 5120, -5120, 9216, -9216, 14336, -14336},
};

/* ---- The song ------------------------------------------------------------- */

typedef struct {
  FIL f;
  bool open;
  u32 base, bytes;         /* the .qoa inside the file (romfs:/ is in the .bin) */
  u32 channels, rate, total;
  u32 frame_bytes, frames;
  u32 loop_a, loop_b;      /* the loop, in samples; loop_b is the end */
  bool looping;
  /* The decoder: the frame in buf, and where it is in it. */
  u32 frame;               /* in buf, or ~0 */
  u32 frame_len;           /* samples in it */
  u32 at;                  /* the next sample of the song */
  int h[2][4], w[2][4];
  u8 buf[FRAME_MAX];
} Song;

typedef struct {
  u64 ring; /* where a run of the song starts in the rings */
  u32 song; /* and in the song */
  u32 n;
} Seg;

enum { M_OFF, M_PLAY, M_PAUSE, M_DONE };

static Song g_s;
static int g_state;
static const char *g_err = "";

static s16 *g_ring[2];
static bool g_stream;      /* the core is playing the rings */
static u32 g_stream_rate;  /* asked for */
static u32 g_csnd_rate;    /* what CSND makes of it */
static u64 g_played, g_write, g_cleared;
static u32 g_rem, g_last_us;
static u32 g_ramp_in;      /* samples of fade-in still to write */
static u64 g_end;          /* where a song played once ends, in the rings */
static u32 g_paused_at;    /* the song's position while paused */
static Seg g_seg[SEGS];
static int g_nseg;
static bool g_live;        /* core 157: the volume is set as it plays */
static int g_pos_mode;     /* 1: CSND's address, -1: the time, 0: finding out */
static u32 g_last_idx;     /* the last address, in samples into the rings */
static u64 g_clock_played; /* where the time alone would say, for the stats */
static u32 g_win_clock, g_win_pos; /* a second of each, to check the address */

static int g_vol = MUSIC_VOLUME;            /* asked for, 0..100 */
static int g_fade_from, g_fade_to;
static u32 g_fade_t0, g_fade_ms;
static bool g_fading, g_fade_stop;
static u32 g_csnd_vol = ~0u;                /* last given to the core */
static u32 g_soft = VOL_FULL;               /* older cores: in the samples */
static u32 g_underruns;

void music_stop(void);

/* ---- VideoMail ----------------------------------------------------------- *
 * The ARM9 caches FCRAM, and core 0 writes into the same lines (its clock,
 * audio_seen, audio_start_us), so a line is invalidated before it is read or
 * changed and cleaned straight after: a clean must never write back an old
 * copy of what core 0 owns. It only writes audio_seen and audio_start_us just
 * after a start, which this code waits for before writing anything else. */

static VideoMail *const g_m = (VideoMail *)VIDEO_MAIL_ADDR;

static void line_inval(const volatile void *p) {
  __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" ::"r"((u32)p & ~31u) : "memory");
}

static u32 mail_get(const volatile u32 *f) {
  line_inval(f);
  return *f;
}

static void mail_set(volatile u32 *f, u32 v) {
  line_inval(f);
  *f = v;
  os_dcache_clean_range((const void *)f, 4u);
}

/* ---- Time ------------------------------------------------------------------ */

static u32 csnd_rate(u32 rate) { return 0x3FEC3FCu / (0x3FEC3FCu / rate); }

/* Where CSND has got to: by its address in the rings from core 158, else by
 * core 0's clock. The address only says where in the rings; the time says
 * how many times round, should the app have stalled for longer than they
 * hold. Until the address has been seen to move, it is not trusted. */
static void track(void) {
  u32 t = mail_get(&g_m->now_us), d = t - g_last_us;
  u64 n, by_clock;
  if (!g_stream || d < 500u)
    return;
  g_last_us = t;
  n = (u64)d * g_csnd_rate + g_rem;
  by_clock = n / 1000000u;
  g_rem = (u32)(n % 1000000u);
  g_clock_played += by_clock;
  if (g_pos_mode >= 0) {
    u32 a = mail_get(&g_m->audio_pos), base = (u32)g_ring[0];
    if (a >= base && a < base + RING * 2u) {
      u32 idx = (a - base) >> 1;
      u64 step = (idx - g_last_idx) & RING_MASK;
      if (by_clock > step + RING / 2u)
        step += (by_clock - step + RING / 2u) / RING * RING;
      if (g_pos_mode == 0 && step) {
        /* It moves: from here on it is the position. */
        g_pos_mode = 1;
        step = idx + (g_clock_played > idx + RING / 2u
                          ? (g_clock_played - idx + RING / 2u) / RING * RING
                          : 0u);
        g_played = step;
        g_last_idx = idx;
        return;
      }
      if (g_pos_mode == 1) {
        /* A second at a time, the address must move about as the time does
         * (CSND's clock is not the core's, but not that far out): one that
         * stops, say after the first time round, is given up for the time. */
        g_win_clock += (u32)by_clock;
        g_win_pos += (u32)step;
        if (g_win_clock >= g_csnd_rate) {
          bool sane = g_win_pos > g_win_clock * 7u / 10u && g_win_pos < g_win_clock * 14u / 10u;
          g_win_clock = g_win_pos = 0;
          if (!sane) {
            g_pos_mode = -1;
            g_played += by_clock;
            return;
          }
        }
        g_played += step;
        g_last_idx = idx;
        return;
      }
      if (g_clock_played > 8192u)
        g_pos_mode = -1; /* a quarter of a second and it never moved */
    } else if (g_pos_mode == 0 || g_clock_played > 8192u) {
      g_pos_mode = -1; /* not an address in the rings */
    }
  }
  g_played += by_clock;
}

/* ---- Volume ------------------------------------------------------------------- */

static u32 to_csnd(int v) {
  if (v < 0)
    v = 0;
  if (v > 100)
    v = 100;
  return (u32)v * VOL_FULL / 100u;
}

static int volume_now(void) {
  if (g_fading) {
    u32 t = sys_millis() - g_fade_t0;
    if (t >= g_fade_ms) {
      g_fading = false;
      g_vol = g_fade_to;
      if (g_fade_stop)
        music_stop();
    } else {
      return g_fade_from + (g_fade_to - g_fade_from) * (int)t / (int)g_fade_ms;
    }
  }
  return g_vol;
}

static void apply_volume(void) {
  u32 v = to_csnd(volume_now());
  if (!g_live) {
    g_soft = v;
    return;
  }
  if (v != g_csnd_vol && g_stream) {
    g_csnd_vol = v;
    /* Zero means the field is unused, so silence is 1 of 32768. */
    mail_set(&g_m->audio_live_vol, VIDEO_LIVE_VOL | (v ? v : 1u));
  }
}

/* ---- The rings ------------------------------------------------------------- */

static void ring_clean(u64 from, u64 to) {
  while (from < to) {
    u32 at = (u32)(from & RING_MASK), k = RING - at;
    if (k > to - from)
      k = (u32)(to - from);
    os_dcache_clean_range(&g_ring[0][at], k * 2u);
    os_dcache_clean_range(&g_ring[1][at], k * 2u);
    from += k;
  }
}

static void ring_zero(u64 from, u64 to) {
  u64 a = from;
  while (a < to) {
    u32 at = (u32)(a & RING_MASK), k = RING - at;
    if (k > to - a)
      k = (u32)(to - a);
    memset(&g_ring[0][at], 0, k * 2u);
    memset(&g_ring[1][at], 0, k * 2u);
    a += k;
  }
  ring_clean(from, to);
}

/* What was played, until a little before CSND, goes silent. */
static void clear_played(void) {
  u64 to = g_played > GUARD ? g_played - GUARD : 0u;
  if (to > g_write)
    to = g_write;
  if (g_cleared + RING < to)
    g_cleared = to - RING;
  if (to > g_cleared) {
    ring_zero(g_cleared, to);
    g_cleared = to;
  }
}

static bool stream_start(u32 rate) {
  u32 seq, t0;
  if (!g_ring[0]) {
    g_ring[0] = memalign(32, RING * 2u);
    g_ring[1] = memalign(32, RING * 2u);
    if (!g_ring[0] || !g_ring[1]) {
      free(g_ring[0]);
      free(g_ring[1]);
      g_ring[0] = g_ring[1] = NULL;
      g_err = "no memory for the music's buffers (512 KB)";
      return false;
    }
  }
  memset(g_ring[0], 0, RING * 2u);
  memset(g_ring[1], 0, RING * 2u);
  os_dcache_clean_range(g_ring[0], RING * 2u);
  os_dcache_clean_range(g_ring[1], RING * 2u);

  g_live = audio_version() >= AUDIO_MUSIC_VERSION;
  if (audio_version() < AUDIO_POS_VERSION)
    g_pos_mode = -1;
  else if (g_pos_mode != -1)
    g_pos_mode = 0; /* found out again from the stream's first moments */
  g_last_idx = 0;
  g_clock_played = 0;
  g_win_clock = g_win_pos = 0;
  if (mail_get(&g_m->magic) != VIDEO_MAIL_MAGIC) {
    /* A present the mail asks for only when present_seq moves. */
    mail_set(&g_m->present_seq, mail_get(&g_m->present_done));
    mail_set(&g_m->audio_live_vol, 0);
    mail_set(&g_m->magic, VIDEO_MAIL_MAGIC);
  }
  mail_set(&g_m->audio_left, (u32)g_ring[0]);
  mail_set(&g_m->audio_right, (u32)g_ring[1]);
  mail_set(&g_m->audio_bytes, RING * 2u);
  mail_set(&g_m->audio_rate, rate);
  {
    /* Zero means "not given" to the core, so silence is 1 of 32768. A
     * restarted stream also takes the live volume up again on core 157. */
    u32 v = to_csnd(volume_now());
    g_csnd_vol = v;
    mail_set(&g_m->audio_vol, g_live ? (v ? v : 1u) : VOL_FULL);
    if (g_live)
      mail_set(&g_m->audio_live_vol, VIDEO_LIVE_VOL | (v ? v : 1u));
  }
  seq = mail_get(&g_m->audio_seq) + 1u;
  mail_set(&g_m->audio_seq, seq);
  for (t0 = sys_millis(); mail_get(&g_m->audio_seen) != seq;) {
    if (sys_millis() - t0 > 1000u) {
      g_err = "the ARM11 core did not start the music";
      mail_set(&g_m->magic, 0);
      return false;
    }
  }
  g_last_us = mail_get(&g_m->audio_start_us);
  g_stream = true;
  app_music_stream = true;
  g_stream_rate = rate;
  g_csnd_rate = csnd_rate(rate);
  g_played = g_cleared = 0;
  g_rem = 0;
  g_write = MARGIN;
  g_nseg = 0;
  return true;
}

/* ---- Decoding ---------------------------------------------------------------- */

static u32 be32(const u8 *p) {
  return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static bool song_read(u32 off, void *dst, u32 n) {
  UINT got;
  return f_lseek(&g_s.f, g_s.base + off) == FR_OK &&
         f_read(&g_s.f, dst, n, &got) == FR_OK && got == n;
}

/* Frame `i` into buf, its state into the decoder. */
static bool load_frame(u32 i) {
  u32 off = 8u + i * g_s.frame_bytes, n = g_s.frame_bytes;
  u32 len, head;
  if (off + n > g_s.bytes)
    n = g_s.bytes - off;
  if (!song_read(off, g_s.buf, n))
    goto bad;
  head = be32(g_s.buf);
  len = be32(g_s.buf + 4) >> 16;
  if ((head >> 24) != g_s.channels || (head & 0xFFFFFFu) != g_s.rate || !len ||
      len > FRAME_LEN || (be32(g_s.buf + 4) & 0xFFFFu) > n)
    goto bad;
  for (u32 c = 0; c < g_s.channels; c++) {
    const u8 *p = g_s.buf + 8u + c * 16u;
    for (int k = 0; k < 4; k++) {
      g_s.h[c][k] = (s16)(p[2 * k] << 8 | p[2 * k + 1]);
      g_s.w[c][k] = (s16)(p[8 + 2 * k] << 8 | p[9 + 2 * k]);
    }
  }
  g_s.frame = i;
  g_s.frame_len = len;
  return true;
bad:
  g_err = "the song could not be read (is it a .qoa file?)";
  g_s.frame = ~0u;
  return false;
}

/* Samples from g_s.at to g_s.at + n (within one frame, n <= CHUNK) into
 * g_tmp, a side each (a mono song's in g_tmp[0] alone). The loop does
 * nothing else, so it stays in registers: the rings, the volume and fades
 * are put()'s. */
#define CHUNK 1024u
static s16 g_tmp[2][CHUNK];

static void decode(u32 n) {
  const u32 ch = g_s.channels;
  const u32 first = g_s.at - g_s.frame * FRAME_LEN;
  const u8 *slices = g_s.buf + 8u + 16u * ch;
  for (u32 c = 0; c < ch; c++) {
    int h0 = g_s.h[c][0], h1 = g_s.h[c][1], h2 = g_s.h[c][2], h3 = g_s.h[c][3];
    int w0 = g_s.w[c][0], w1 = g_s.w[c][1], w2 = g_s.w[c][2], w3 = g_s.w[c][3];
    s16 *out = g_tmp[c];
    u32 i = first, end = first + n;
    while (i < end) {
      const u8 *p = slices + ((i / SLICE) * ch + c) * 8u;
      u64 code = (u64)be32(p) << 32 | be32(p + 4);
      const s16 *deq = g_deq[code >> 60];
      u32 j = i % SLICE, stop = SLICE - j;
      if (stop > end - i)
        stop = end - i;
      code <<= 4 + 3 * j;
      i += stop;
      for (; stop; stop--, code <<= 3) {
        /* In unsigned, so an overflow wraps as the encoder assumes. */
        int pred = (int)((u32)w0 * (u32)h0 + (u32)w1 * (u32)h1 + (u32)w2 * (u32)h2 +
                         (u32)w3 * (u32)h3) >> 13;
        int d = deq[code >> 61];
        int smp = pred + d;
        int delta = d >> 4;
        if ((u32)(smp + 32768) > 65535u)
          smp = smp < 0 ? -32768 : 32767;
        w0 += h0 < 0 ? -delta : delta;
        w1 += h1 < 0 ? -delta : delta;
        w2 += h2 < 0 ? -delta : delta;
        w3 += h3 < 0 ? -delta : delta;
        h0 = h1;
        h1 = h2;
        h2 = h3;
        h3 = smp;
        *out++ = (s16)smp;
      }
    }
    g_s.h[c][0] = h0, g_s.h[c][1] = h1, g_s.h[c][2] = h2, g_s.h[c][3] = h3;
    g_s.w[c][0] = w0, g_s.w[c][1] = w1, g_s.w[c][2] = w2, g_s.w[c][3] = w3;
  }
  g_s.at += n;
}

/* g_tmp's n samples into the rings at `to` (not across their end), with an
 * older core's volume and the fade-in after a cut. */
static void put(u32 n, u64 to) {
  u32 at = (u32)(to & RING_MASK);
  const s16 *src1 = g_tmp[g_s.channels - 1u];
  if (g_soft == VOL_FULL && !g_ramp_in) {
    memcpy(&g_ring[0][at], g_tmp[0], n * 2u);
    memcpy(&g_ring[1][at], src1, n * 2u);
    return;
  }
  for (u32 i = 0; i < n; i++) {
    int l = g_tmp[0][i], r = src1[i];
    if (g_soft != VOL_FULL) {
      l = (l * (int)g_soft) >> 15;
      r = (r * (int)g_soft) >> 15;
    }
    if (g_ramp_in) {
      int k = (int)(RAMP - g_ramp_in--);
      l = l * k / (int)RAMP;
      r = r * k / (int)RAMP;
    }
    g_ring[0][at + i] = (s16)l;
    g_ring[1][at + i] = (s16)r;
  }
}

/* The decoder to sample `pos` of the song. */
static bool seek_song(u32 pos) {
  u32 f = pos / FRAME_LEN;
  if (f >= g_s.frames)
    f = g_s.frames - 1u;
  /* Within the frame in buf and not past pos, the decoder just goes on;
   * otherwise it starts again from the frame's top. */
  if (g_s.frame != f || g_s.at > pos || g_s.at < f * FRAME_LEN) {
    if (!load_frame(f))
      return false;
    g_s.at = f * FRAME_LEN;
  }
  while (g_s.at < pos) {
    u32 n = pos - g_s.at, left = g_s.frame * FRAME_LEN + g_s.frame_len - g_s.at;
    if (n > left)
      n = left;
    decode(n < CHUNK ? n : CHUNK); /* and dropped */
  }
  return true;
}

static void seg_add(u64 ring, u32 song, u32 n) {
  Seg *l = g_nseg ? &g_seg[g_nseg - 1] : NULL;
  if (l && l->ring + l->n == ring && l->song + l->n == song) {
    l->n += n;
    return;
  }
  if (g_nseg == SEGS) {
    memmove(g_seg, g_seg + 1, sizeof(Seg) * (SEGS - 1));
    g_nseg--;
  }
  g_seg[g_nseg++] = (Seg){ring, song, n};
}

/* Up to `max` samples into the rings at g_write. False at the song's end. */
static bool fill(u32 max) {
  u64 from = g_write;
  while (max) {
    u32 end = g_s.looping ? g_s.loop_b : g_s.total;
    u32 n, left;
    if (g_s.at >= end) {
      if (!g_s.looping)
        break;
      if (!seek_song(g_s.loop_a))
        break;
      continue;
    }
    if (g_s.frame != g_s.at / FRAME_LEN && !seek_song(g_s.at))
      break;
    left = g_s.frame * FRAME_LEN + g_s.frame_len - g_s.at;
    n = end - g_s.at;
    if (n > left)
      n = left;
    if (n > max)
      n = max;
    if (n > CHUNK)
      n = CHUNK;
    {
      /* No further than the ring's end in one go. */
      u32 room = RING - (u32)(g_write & RING_MASK);
      if (n > room)
        n = room;
    }
    seg_add(g_write, g_s.at, n);
    decode(n);
    put(n, g_write);
    g_write += n;
    max -= n;
  }
  ring_clean(from, g_write);
  return g_s.looping || g_s.at < g_s.total;
}

/* Everything written after `at` (no closer than MARGIN to CSND) goes, with a
 * short fade-out before it. g_write becomes the cut, which it returns. */
static u64 cut(void) {
  u64 at = g_played + MARGIN, from;
  if (at >= g_write)
    return g_write;
  from = at - RAMP;
  for (u64 r = from; r < at; r++) {
    u32 i = (u32)(r & RING_MASK);
    int k = (int)(at - r);
    g_ring[0][i] = (s16)(g_ring[0][i] * k / (int)RAMP);
    g_ring[1][i] = (s16)(g_ring[1][i] * k / (int)RAMP);
  }
  ring_clean(from, at);
  ring_zero(at, g_write);
  g_write = at;
  while (g_nseg && g_seg[g_nseg - 1].ring >= at)
    g_nseg--;
  if (g_nseg && g_seg[g_nseg - 1].ring + g_seg[g_nseg - 1].n > at)
    g_seg[g_nseg - 1].n = (u32)(at - g_seg[g_nseg - 1].ring);
  return at;
}

/* The song's position at a place in the rings. */
static u32 position_at(u64 ring) {
  for (int i = g_nseg - 1; i >= 0; i--)
    if (g_seg[i].ring <= ring) {
      u64 k = ring - g_seg[i].ring;
      return g_seg[i].song + (u32)(k < g_seg[i].n ? k : g_seg[i].n);
    }
  return g_nseg ? g_seg[0].song : 0;
}

static u32 position_now(void) { return position_at(g_played); }

/* ---- Each frame ---------------------------------------------------------------- */

static void pump(void) {
  u64 lead, want;
  if (!g_stream)
    return;
  track();
  clear_played();
  if (g_state == M_OFF || g_state == M_PAUSE)
    goto out;
  if (g_state == M_DONE) {
    if (g_played >= g_end)
      g_state = M_OFF;
    goto out;
  }
  if (g_write < g_played + RAMP) {
    /* CSND overtook what was written: start again a little ahead. */
    g_write = g_played + MARGIN;
    g_ramp_in = RAMP;
    g_underruns++;
  }
  want = (u64)g_stream_rate * 2u;
  if (want > RING / 2u)
    want = RING / 2u;
  lead = g_write - g_played;
  if (lead < want) {
    u32 n = (u32)(want - lead);
    u32 step = lead < START_FILL ? START_FILL : STEP;
    if (!fill(n < step ? n : step)) {
      g_end = g_write; /* the file stays open for a seek */
      g_state = M_DONE;
    }
  }
out:
  apply_volume();
}

static void leave(void) {
  if (g_stream) {
    mail_set(&g_m->magic, 0); /* core 0 stops the two voices */
    g_stream = false;
  }
  app_music_stream = false;
  if (g_s.open)
    f_close(&g_s.f);
  g_s.open = false;
  g_state = M_OFF;
}

/* ---- The API ------------------------------------------------------------------ */

bool music_available(void) {
  return app_core() && audio_version() >= AUDIO_VIDEO_VERSION;
}

const char *music_error(void) { return g_err; }

void music_stats(MusicStats *out) {
  if (!out)
    return;
  track();
  out->csnd_position = g_pos_mode == 1;
  out->drift = (int)((s64)g_played - (s64)g_clock_played);
  out->played = (u32)g_played;
  out->underruns = (int)g_underruns;
}

bool music_instant(void) {
  return app_core() && audio_version() >= AUDIO_MUSIC_VERSION;
}

/* The app's video engine uses the same voices and mail. */
__attribute__((weak)) bool video_engine_running(void);

static bool open_song(const char *path) {
  char fpath[FS_NAME_MAX + 8];
  const char *file = fpath;
  u32 base = 0, len = 0;
  u8 head[16];
  u32 last, last_bytes;

  if (!app_fs_mount()) {
    g_err = "the SD card could not be read";
    return false;
  }
  if (app_romfs_path(path)) {
    if (app_romfs_locate(path, &file, &base, &len) < 0) {
      g_err = "the song is not inside the app";
      return false;
    }
  } else if (!app_fs_path(path, fpath, sizeof(fpath))) {
    g_err = "the path is too long";
    return false;
  }
  if (f_open(&g_s.f, file, FA_READ) != FR_OK) {
    g_err = "the song was not found";
    return false;
  }
  g_s.open = true;
  if (!len)
    len = (u32)f_size(&g_s.f);
  g_s.base = base;
  g_s.bytes = len;
  if (len < 16u || !song_read(0, head, 16) || be32(head) != 0x716F6166u /* qoaf */) {
    g_err = "the song is not a .qoa file (make one with sdk/qoaconv.py)";
    return false;
  }
  g_s.total = be32(head + 4);
  g_s.channels = head[8];
  g_s.rate = be32(head + 8) & 0xFFFFFFu;
  if (!g_s.total) {
    g_err = "the song is empty, or a QOA stream without a length";
    return false;
  }
  if (g_s.channels < 1u || g_s.channels > 2u) {
    g_err = "the song is not mono or stereo";
    return false;
  }
  if (g_s.rate < 1000u || g_s.rate > 48000u) {
    g_err = "the song's rate is outside 1000 to 48000 Hz";
    return false;
  }
  g_s.frame_bytes = 8u + 16u * g_s.channels + 256u * 8u * g_s.channels;
  g_s.frames = (g_s.total + FRAME_LEN - 1u) / FRAME_LEN;
  last = g_s.total - (g_s.frames - 1u) * FRAME_LEN;
  last_bytes = 8u + 16u * g_s.channels + (last + SLICE - 1u) / SLICE * 8u * g_s.channels;
  {
    u32 need = 8u + (g_s.frames - 1u) * g_s.frame_bytes + last_bytes;
    if (len < need) {
      g_err = "the song is cut short";
      return false;
    }
    g_s.loop_a = 0;
    g_s.loop_b = g_s.total;
    if (len == need + 12u && song_read(need, head, 12) &&
        !memcmp(head + 8, "AULP", 4)) {
      u32 a = be32(head), b = be32(head + 4);
      if (!b)
        b = g_s.total;
      if (a < b && b <= g_s.total) {
        g_s.loop_a = a;
        g_s.loop_b = b;
      }
    }
  }
  g_s.frame = ~0u;
  g_s.at = 0;
  return true;
}

static bool play(const char *path, bool loop) {
  bool from_rest;
  g_err = "";
  app_music_tick = pump;
  app_music_leave = leave;
  if (!music_available()) {
    g_err = app_core() ? "this OS's ARM11 core is too old for music (it needs 125)"
                       : "music needs the app started from the Home Menu";
    return false;
  }
  if (video_engine_running && video_engine_running()) {
    g_err = "a video is playing: music and video share the sound";
    return false;
  }
  from_rest = g_state == M_OFF || g_state == M_DONE || !g_stream;
  if (g_stream)
    pump();
  if (g_s.open) {
    f_close(&g_s.f);
    g_s.open = false;
  }
  g_state = M_OFF;
  if (!open_song(path)) {
    if (g_s.open)
      f_close(&g_s.f);
    g_s.open = false;
    return false;
  }
  g_s.looping = loop;
  /* Without CSND's address, going by the time, every song starts the
   * stream again, from nothing. */
  if (!g_stream || g_stream_rate != g_s.rate || g_pos_mode != 1) {
    if (!stream_start(g_s.rate)) {
      f_close(&g_s.f);
      g_s.open = false;
      return false;
    }
    from_rest = true; /* the channels start again from silence */
  } else {
    cut(); /* what was playing fades within a few milliseconds */
  }
  if (!seek_song(0)) {
    f_close(&g_s.f);
    g_s.open = false;
    return false;
  }
  g_ramp_in = from_rest ? 0 : RAMP;
  g_state = M_PLAY;
  apply_volume();
  pump();
  return true;
}

bool music_play(const char *path) { return play(path, true); }

void music_update(void) { pump(); }
bool music_play_once(const char *path) { return play(path, false); }

void music_stop(void) {
  if (!g_stream)
    return;
  track();
  cut();
  g_fading = false;
  g_state = M_OFF;
  if (g_s.open)
    f_close(&g_s.f);
  g_s.open = false;
}

void music_pause(void) {
  if (g_state != M_PLAY)
    return;
  track();
  /* Where the sound stops: it plays on to the cut. */
  g_paused_at = position_at(cut());
  g_state = M_PAUSE;
}

void music_resume(void) {
  if (g_state != M_PAUSE)
    return;
  track();
  if (!seek_song(g_paused_at)) {
    music_stop();
    return;
  }
  if (g_write < g_played + MARGIN)
    g_write = g_played + MARGIN;
  g_ramp_in = RAMP;
  g_state = M_PLAY;
  pump();
}

bool music_paused(void) { return g_state == M_PAUSE; }

bool music_playing(void) {
  if (g_stream)
    pump();
  return g_state == M_PLAY || g_state == M_PAUSE || g_state == M_DONE;
}

void music_volume(int volume) {
  g_fading = false;
  g_vol = volume < 0 ? 0 : volume > 100 ? 100 : volume;
  apply_volume();
}

int music_get_volume(void) { return volume_now(); }

static void fade(int volume, float seconds, bool stop) {
  g_fade_from = volume_now();
  g_fade_to = volume < 0 ? 0 : volume > 100 ? 100 : volume;
  g_fade_ms = seconds > 0.0f ? (u32)(seconds * 1000.0f) : 0u;
  g_fade_t0 = sys_millis();
  g_fade_stop = stop;
  g_fading = true;
  if (!g_fade_ms) {
    g_fading = false;
    g_vol = g_fade_to;
    if (stop) {
      music_stop();
      return;
    }
  }
  apply_volume();
}

void music_fade(int volume, float seconds) { fade(volume, seconds, false); }

void music_fade_out(float seconds) {
  if (g_state == M_PLAY || g_state == M_DONE)
    fade(0, seconds, true);
  else
    music_stop();
}

float music_position(void) {
  if (g_state == M_OFF || !g_s.rate)
    return 0.0f;
  if (g_state == M_PAUSE)
    return (float)g_paused_at / (float)g_s.rate;
  track();
  return (float)position_now() / (float)g_s.rate;
}

float music_length(void) {
  return g_s.rate ? (float)g_s.total / (float)g_s.rate : 0.0f;
}

void music_seek(float seconds) {
  u32 pos;
  if (g_state != M_PLAY && g_state != M_PAUSE && g_state != M_DONE)
    return;
  if (!g_s.open)
    return;
  pos = seconds <= 0.0f ? 0u : (u32)(seconds * (float)g_s.rate);
  if (pos >= g_s.total)
    pos = g_s.total - 1u;
  if (g_state == M_PAUSE) {
    g_paused_at = pos;
    return;
  }
  track();
  cut();
  if (!seek_song(pos)) {
    music_stop();
    return;
  }
  g_ramp_in = RAMP;
  g_state = M_PLAY;
  pump();
}

void music_loop(float start, float end) {
  u32 a, b;
  if (!g_s.rate)
    return;
  a = start <= 0.0f ? 0u : (u32)(start * (float)g_s.rate);
  b = end <= 0.0f ? g_s.total : (u32)(end * (float)g_s.rate);
  if (b > g_s.total)
    b = g_s.total;
  if (a >= b)
    return;
  g_s.loop_a = a;
  g_s.loop_b = b;
}
