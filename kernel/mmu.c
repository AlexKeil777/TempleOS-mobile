// mmu.c - identity-mapped page tables.  Runs with the MMU off (start.S), so it
// is built with -mstrict-align and touches memory only with aligned 64-bit
// stores; the tables are in .bss, already zeroed.
#include "kernel.h"

#define BLOCK 1ul               // block descriptor
#define TABLE 3ul               // table descriptor
#define AF (1ul << 10)
#define ISH (3ul << 8)
#define XN (3ul << 53)          // PXN | UXN
#define NORMAL (BLOCK | AF | ISH | (0ul << 2))
#define DEVICE (BLOCK | AF | XN | (1ul << 2))
#define NOCACHE (BLOCK | AF | ISH | XN | (2ul << 2))  // the framebuffer: the display reads RAM directly

uint64_t l1_table[512] __attribute__((aligned(4096)));
static uint64_t l2_tables[3][512] __attribute__((aligned(4096)));

// 2 MB blocks for [start, end) in the 1 GB region the L2 table covers
static void map2m(uint64_t *l2, uint64_t base, uint64_t start, uint64_t end, uint64_t attr) {
  for (uint64_t a = start; a < end; a += 0x200000)
    l2[(a - base) >> 21] = a | attr;
}

void mmu_init(int plat) {
  // The lowest addresses stay unmapped, so a NULL pointer faults as on Linux
  // (Aiwnios relies on that), and devices are mapped from there to 1 GB.
  uint64_t *l2dev = l2_tables[2];
  l1_table[0] = (uint64_t)l2dev | TABLE;
  if (plat == PLAT_QEMU) {
    // QEMU virt: flash below 0x08000000 (unused), devices to 1 GB, RAM from
    // 1 GB (we run it with -m 4G)
    map2m(l2dev, 0, 0x08000000ul, 0x40000000ul, DEVICE);
    for (uint64_t g = 1; g < 5; g++)
      l1_table[g] = (g << 30) | NORMAL;
    return;
  }
  // Galaxy S9+ (Exynos 9810): SoC registers below 1 GB.  RAM as the mainline
  // Linux device tree describes it, leaving out the holes the secure world
  // keeps (0xBC800000-0xC0000000, 0xE0000000-0xE1900000) and everything above
  // 0xE0000000, which we do not need.
  map2m(l2dev, 0, 0x10000000ul, 0x40000000ul, DEVICE);  // SoC registers
  map2m(l2dev, 0, 0x02000000ul, 0x02200000ul, DEVICE);  // the APM core's RAM: s9.c asks it for the PMIC
  uint64_t *l2a = l2_tables[0], *l2b = l2_tables[1];
  map2m(l2a, 0x80000000ul, 0x80000000ul, 0xBC800000ul, NORMAL);
  map2m(l2b, 0xC0000000ul, 0xC0000000ul, 0xCC000000ul, NORMAL);
  map2m(l2b, 0xC0000000ul, 0xCC000000ul, 0xCD200000ul, NOCACHE);  // bootloader framebuffer
  map2m(l2b, 0xC0000000ul, 0xCD200000ul, 0xE0000000ul, NORMAL);
  l1_table[2] = (uint64_t)l2a | TABLE;
  l1_table[3] = (uint64_t)l2b | TABLE;
}
