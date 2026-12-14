/* AUDIO_CMD_RUN11: runs ARM11 code an app put in FCRAM, as a function of one
 * argument, the way Horizon runs an app's code: with the MMU on, the L1
 * caches and branch prediction on, the New 3DS's L2 cache behind them where
 * the core runs with it, and the VFP enabled. This core's own map makes way
 * meanwhile, and everything is put back before the ack (mmu11_run, Mmu11.c).
 *
 * The map is flat: every 1 MB section at its own address, strongly ordered,
 * except FCRAM's first 128 MB (every model has them), which is normal
 * write-back memory. Domain 0 is a manager domain, so nothing is checked. */
#include "core11.h"

#define TT_SECTION (2u << 0)
#define TT_B       (1u << 2)
#define TT_C       (1u << 3)
#define TT_AP_RW   (3u << 10)
#define TT_TEX(x)  ((x) << 12)
/* Write-back, write-allocate, inner and outer; not shared. */
#define TT_NORMAL  (TT_TEX(1u) | TT_C | TT_B)

#define FCRAM_FIRST_MB 0x200u
#define FCRAM_END_MB   0x280u

#define CPACR_VFP (0xFu << 20) /* cp10 and cp11, every mode */
#define FPEXC_EN  (1u << 30)

static uint32_t tt[4096] __attribute__((aligned(16384)));

/* Before the core's caches come on, so the table is in memory: the MMU reads
 * it from there, not through the caches. */
void run11_init(void) {
  for (uint32_t mb = 0; mb < 4096u; mb++)
    tt[mb] = (mb << 20) | TT_SECTION | TT_AP_RW |
             (mb >= FCRAM_FIRST_MB && mb < FCRAM_END_MB ? TT_NORMAL : 0u);
}

static inline void isb(void) {
  __asm__ volatile("mcr p15, 0, %0, c7, c5, 4" ::"r"(0) : "memory");
}

static void vfp_enable(void) {
  uint32_t cpacr;
  __asm__ volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(cpacr));
  __asm__ volatile("mcr p15, 0, %0, c1, c0, 2" ::"r"(cpacr | CPACR_VFP));
  isb();
  /* FMXR FPEXC: MCR p10, 7, Rt, c8, c0, 0. */
  __asm__ volatile("mcr p10, 7, %0, c8, c0, 0" ::"r"(FPEXC_EN));
  isb();
}

void run11(AudioCtrl *ct, uint32_t entry, uint32_t arg) {
  (void)ct;
  if (entry < (FCRAM_FIRST_MB << 20) || entry >= (FCRAM_END_MB << 20) ||
      (entry & 3u))
    return;
  vfp_enable();
  mmu11_run(tt, entry, arg);
}
