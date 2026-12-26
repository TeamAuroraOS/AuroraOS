#ifndef AURORA_CORE11_H
#define AURORA_CORE11_H

#include <stdint.h>
#include "audio.h"

typedef volatile uint8_t  vu8;
typedef volatile uint16_t vu16;
typedef volatile uint32_t vu32;

#define MMIO8(a)  (*(vu8 *)(a))
#define MMIO16(a) (*(vu16 *)(a))
#define MMIO32(a) (*(vu32 *)(a))

static inline void dsb(void) {
  __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" ::"r"(0) : "memory");
}
/* What this core shares is never in its cache: Mmu11.c maps it strongly ordered,
 * and without that map the D-cache is off. So these only order its writes. */
static inline void dcache_clean(void) { dsb(); }
static inline void dcache_inval_line(const void *p) { (void)p; }
static inline void dcache_clean_line(const void *p) {
  (void)p;
  dsb();
}
static inline void dcache_clean_inval(void) { dsb(); }

/* How long a pass takes depends on the caches and the clock, so this is only
 * for what happens with Mmu11.c's map off, and for short pauses. */
static inline void spin(uint32_t n) {
  while (n--)
    __asm__ volatile("nop");
}
/* At least `ms`: 804 MHz's millisecond, so three times that at 268 MHz, the
 * length the codec and GPU start-up were proven with (Core11.c). */
void sleep_ms(uint32_t ms);
/* A free-running microsecond clock at any CPU clock, wrapping at 2^32. */
uint32_t core11_now_us(void);
/* The CPU clock over 268 MHz: 1, 2 (536 MHz) or 3 (804 MHz). */
uint32_t core11_clock_div(void);

/* Mmu11.c. mmu11_off leaves everything in memory with the caches and any L2
 * off, for what must run without them; mmu11_on puts them back. */
void mmu11_init(void);
void mmu11_on(void);
void mmu11_off(void);
void mmu11_flush_all(void);
/* Calls `entry(arg)` with `table` in place of the core's own map, behind the
 * L1 caches and the L2 the core runs with, and leaves what it wrote in memory.
 * `table` is flat and maps the core's image as the core's own map does, so the
 * two are swapped with the caches on; the L2 is only flushed afterwards, never
 * stopped. AudioCtrl.run11_flags says what the call had. */
void mmu11_run(const uint32_t *table, uint32_t entry, uint32_t arg);

/* IO_COMMON_BASE = 0x10100000 on the ARM11 (libn3ds mem_map). */
#define IO_BASE 0x10100000u

#define CFG11_SPI_CNT (IO_BASE + 0x401C0u) /* u16: bits0-2 enable new SPI IF */
#define PDN_I2S_CNT   (IO_BASE + 0x41220u) /* u8:  bit1 = I2S clock 2 enable */

/* SoC I2S controller (== GBATEK "SNDEXCNT"): two u16 halves at 0x10145000/2. */
#define I2S1_CNT (IO_BASE + 0x45000u) /* u16 */
#define I2S2_CNT (IO_BASE + 0x45002u) /* u16 */
#define I2S1_EN          (1u << 15)
#define I2S1_MCLK1_16MHZ (1u << 14)
#define I2S1_FREQ_32KHZ  (0u)
#define I2S1_LGY_VOL(n)  (((n) & 0x3Fu) << 6)
#define I2S1_DSP_VOL(n)  ((n) & 0x3Fu)
#define I2S2_EN          (1u << 15)
#define I2S2_MCLK2_16MHZ (1u << 14)
#define I2S2_FREQ_47KHZ  (1u << 13)

/* NSPI bus 2 (0x10142800), the CTR audio codec lives here (CS0, 16 MHz). */
#define NSPI2 (IO_BASE + 0x42800u)
#define NSPI_CNT       (NSPI2 + 0x00) /* u32 */
#define NSPI_CS        (NSPI2 + 0x04) /* u32 */
#define NSPI_BLKLEN    (NSPI2 + 0x08) /* u32: transfer length in bytes */
#define NSPI_FIFO      (NSPI2 + 0x0C) /* u32 */
#define NSPI_FIFO_STAT (NSPI2 + 0x10) /* u8: bit0 = FIFO busy */
#define NSPI_INT_MASK  (NSPI2 + 0x18) /* u32 */
#define NSPI_INT_STAT  (NSPI2 + 0x1C) /* u32 */

#define NSPI_EN     (1u << 15)
#define NSPI_DIR_S  (1u << 13)
#define NSPI_DIR_R  (0u)
#define NSPI_FIFO_BUSY 1u
#define CODEC_CSCLK 0x05u /* NSPI_CS_0 | NSPI_CLK_16MHZ */
#define DEV_CS_HIGH 0x80u /* keep CS as-is (HW auto-manages), don't force-raise */

#define SPI_GUARD 200000u /* bound the busy-waits so a mis-config can't hang */

#define CDC_SOFT_RST ((100u << 8) | 1u)
void codec11_bus_init(void);
uint8_t cdc_read(uint16_t reg);
void cdc_write(uint16_t reg, uint8_t val);
void cdc_mask(uint16_t reg, uint8_t set, uint8_t mask);
uint32_t cdc_read_word(uint16_t reg);
void cdc_read_buf(uint16_t reg, uint8_t *buf, uint32_t size);
uint32_t codec11_spi_timeouts(void);

void audio11_init(AudioCtrl *ct);
/* Handle one audio command; returns 1 if it was one of ours. */
int audio11_command(AudioCtrl *ct, uint32_t cmd, uint32_t arg0);

void audio11_error_play(void);

/* Stops channel 0 and every voice. */
void audio11_stop_all(void);

void touch11_init(void);
void touch11_poll(void);

void wifi11_init(void);
void wifi11_probe(void);

/* `opts` is a WIFI_OPT_* mask (include/wifi.h). */
void wifi11_boot(uint32_t opts);
/* `op` is a WIFI_NETOP_*, on the session a WIFI_OPT_STAY boot left up. */
void wifi11_net(uint32_t op);
/* Keeps a WIFI_NETOP_TCP_BG connection going; every pass of the main loop. */
void wifi11_tick(void);
/* A TCP_BG connection or the UDP port is up. */
int wifi11_background(void);
int wifi11_idle_due(void);
void wifi11_idle(void);

void gpu11_run(void);
/* Leaves framebuffer A on screen, for whatever runs on the panels next. */
void gpu11_show_a(void);
/* The resident system menu draws in a hidden bottom framebuffer, then swaps
 * it in while it runs and restores the application's last frame on exit. */
int gpu11_menu_frame(void);
int gpu11_menu_prev_frame(void);
int gpu11_front_frame(int panel);
void gpu11_menu_show(int frame);
void gpu11_menu_restore(void);

/* Resident ARM11 system-menu service. Polling is independent of app input and
 * runs even when an app does not call its C/Auric runtime. */
void system_menu11_poll(void);
/* Composite active plugin HUDs onto an off-screen framebuffer right before
 * Gpu11 flips it to the LCD (eliminates HUD flicker). */
void system_menu11_draw_hud(int panel, uint32_t fb_addr);

/* Update the lid state and blank/restore the backlights without blocking. */
void core11_sleep_poll(void);

/* Keeps the New 3DS barrier's polarity alternating while it is in use; call
 * it often (Stereo11.c times it). */
void stereo11_tick(void);
/* 2D, barrier off and mask clear, for a core about to be parked. */
void stereo11_off(void);

/* AUDIO_CMD_BRIGHTNESS: level 0..4 on both backlights; the readbacks go in
 * ct->diag4..7. backlight11_refresh reapplies the level after a 2D/3D
 * switch, since the top panel needs more drive behind the barrier. */
void backlight11_set(AudioCtrl *ct, uint32_t level);
void backlight11_refresh(void);

/* AUDIO_CMD_N3DS: ask for New 3DS clock mode `mode` and report the outcome in
 * ct->n3ds_before, n3ds_after and n3ds_status. */
void clock11_set(AudioCtrl *ct, uint32_t mode);
/* The running mode's clock over 268 MHz; see core11_clock_div. */
uint32_t clock11_div(const AudioCtrl *ct);

/* Does what VideoMail asks; every pass of the main loop. video11_reset ends it,
 * sound and all. */
void video11_tick(void);
void video11_reset(void);
void video11_init(void);

/* AUDIO_CMD_SMP: arg is the op's operand (smp.h). */
void smp11_command(AudioCtrl *ct, uint32_t op, uint32_t arg);
/* Another core is running a job. */
int smp11_busy(void);
/* After Clock11.c has had the timer or changed the clock. */
void core11_clock_restart(AudioCtrl *ct);

/* AUDIO_CMD_RUN11: calls `entry` (FCRAM, ARM code) with `arg`, with the MMU,
 * the L1 caches, any L2, branch prediction and the VFP on until it returns. */
void run11(AudioCtrl *ct, uint32_t entry, uint32_t arg);
void run11_init(void);

/* AUDIO_CMD_CAM: 3DS camera driver (Cam11.c). */
void cam11_command(uint32_t op, uint32_t arg1);
void cam11_tick(void);

#endif
