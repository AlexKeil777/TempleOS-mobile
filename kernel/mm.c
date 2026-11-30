// mm.c - physical pages = virtual pages (identity map), handed out by a bitmap
// allocator.  mmap, munmap, mremap and brk for musl, Zig's malloc and Aiwnios.
#include <errno.h>
#include <string.h>

#include "kernel.h"

static uint64_t heap_lo, heap_hi, npages, nfree;
static uint64_t bitmap[(0x40000000ul / PAGE) / 64];  // up to 1 GB of heap

static int used(uint64_t i) { return (bitmap[i >> 6] >> (i & 63)) & 1; }
static void set_range(uint64_t i, uint64_t n, int v) {
  for (uint64_t k = i; k < i + n; k++) {
    if (v)
      bitmap[k >> 6] |= 1ul << (k & 63);
    else
      bitmap[k >> 6] &= ~(1ul << (k & 63));
  }
  if (v)
    nfree -= n;
  else
    nfree += n;
}

void mm_init(uint64_t lo, uint64_t hi) {
  heap_lo = lo;
  heap_hi = hi;
  npages = (hi - lo) / PAGE;
  nfree = npages;
}

uint64_t mm_free_bytes(void) { return nfree * PAGE; }

int mm_valid(uint64_t a) {
  extern char _head[], __bss_end[];
  if (a >= heap_lo && a < heap_hi) return used((a - heap_lo) / PAGE);
  return a >= (uint64_t)_head && a < (uint64_t)__bss_end;
}

static int range_free(uint64_t i, uint64_t n) {
  if (i + n > npages) return 0;
  for (uint64_t k = i; k < i + n; k++)
    if (used(k)) return 0;
  return 1;
}

// First fit from the bottom, a 64-page word at a time where it can.  This
// keeps the heap packed low and the big holes high.  (Following mmap's address
// hints, as Zig's malloc gives them, scattered small blocks across the whole
// heap until no 5 MB piece was left with 500 MB free.)
static int64_t find_run(uint64_t n) {
  uint64_t run = 0;
  for (uint64_t k = 0; k < npages;) {
    uint64_t w = bitmap[k >> 6];
    if ((k & 63) == 0 && k + 64 <= npages && (w == ~0ul || w == 0)) {
      if (w)
        run = 0;
      else if ((run += 64) >= n)
        return (int64_t)(k + 64 - run);
      k += 64;
      continue;
    }
    if ((w >> (k & 63)) & 1)
      run = 0;
    else if (++run == n)
      return (int64_t)(k + 1 - n);
    k++;
  }
  return -1;
}

void *page_alloc(uint64_t len, uint64_t hint) {
  (void)hint;  // see find_run
  uint64_t n = ALIGN_UP(len, PAGE) / PAGE;
  if (!n) return NULL;
  uint64_t flags = irq_save();
  int64_t i = find_run(n);
  if (i < 0) {
    irq_restore(flags);
    static int told;
    if (told++ < 3) kprintf("out of memory: no %lu KB free in one piece (%lu MB free)\n", len >> 10, nfree * PAGE >> 20);
    return NULL;
  }
  set_range((uint64_t)i, n, 1);
  irq_restore(flags);
  void *p = (void *)(heap_lo + (uint64_t)i * PAGE);
  memset(p, 0, n * PAGE);
  return p;
}

void page_free(void *p, uint64_t len) {
  uint64_t a = (uint64_t)p, n = ALIGN_UP(len, PAGE) / PAGE;
  if (a < heap_lo || a + n * PAGE > heap_hi || (a & (PAGE - 1))) return;
  uint64_t flags = irq_save();
  uint64_t i = (a - heap_lo) / PAGE;
  for (uint64_t k = i; k < i + n; k++)  // tolerate freeing holes, as munmap must
    if (used(k)) set_range(k, 1, 0);
  irq_restore(flags);
}

#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_FIXED_NOREPLACE 0x100000
#define MREMAP_MAYMOVE 1

long sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, long off) {
  (void)prot, (void)off;
  if (!(flags & MAP_ANONYMOUS) || fd != -1) return -ENODEV;  // no file mappings
  if (!len) return -EINVAL;
  uint64_t n = ALIGN_UP(len, PAGE);
  if (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) {
    if (addr < heap_lo || addr + n > heap_hi || (addr & (PAGE - 1))) return -ENOMEM;
    uint64_t i = (addr - heap_lo) / PAGE;
    uint64_t fl = irq_save();
    if (!range_free(i, n / PAGE)) {
      irq_restore(fl);
      if (flags & MAP_FIXED_NOREPLACE) return -EEXIST;
      memset((void *)addr, 0, n);  // MAP_FIXED over our own mapping: just zero it
      return (long)addr;
    }
    set_range(i, n / PAGE, 1);
    irq_restore(fl);
    memset((void *)addr, 0, n);
    return (long)addr;
  }
  void *p = page_alloc(n, addr);
  return p ? (long)p : -ENOMEM;
}

long sys_munmap(uint64_t addr, uint64_t len) {
  if (addr & (PAGE - 1)) return -EINVAL;
  page_free((void *)addr, len);
  return 0;
}

long sys_mremap(uint64_t old, uint64_t old_len, uint64_t new_len, int flags, uint64_t new_addr) {
  (void)new_addr;
  old_len = ALIGN_UP(old_len, PAGE);
  new_len = ALIGN_UP(new_len, PAGE);
  if (new_len <= old_len) {
    page_free((void *)(old + new_len), old_len - new_len);
    return (long)old;
  }
  uint64_t fl = irq_save();
  uint64_t tail = (old + old_len - heap_lo) / PAGE, extra = (new_len - old_len) / PAGE;
  if (old >= heap_lo && range_free(tail, extra)) {
    set_range(tail, extra, 1);
    irq_restore(fl);
    memset((void *)(old + old_len), 0, new_len - old_len);
    return (long)old;
  }
  irq_restore(fl);
  if (!(flags & MREMAP_MAYMOVE)) return -ENOMEM;
  void *p = page_alloc(new_len, 0);
  if (!p) return -ENOMEM;
  memcpy(p, (void *)old, old_len);
  page_free((void *)old, old_len);
  return (long)p;
}

// brk: a 256 MB window reserved on first use
static uint64_t brk_base, brk_cur, brk_max;
long sys_brk(uint64_t want) {
  if (!brk_base) {
    void *p = page_alloc(PAGE, 0);  // start of the window; grows page by page
    if (!p) return 0;
    brk_base = brk_cur = (uint64_t)p;
    brk_max = brk_base + (256ul << 20);
  }
  if (!want || want < brk_base) return (long)brk_cur;
  if (want > brk_max) return (long)brk_cur;
  uint64_t have = ALIGN_UP(brk_cur, PAGE), need = ALIGN_UP(want, PAGE);
  if (have == brk_base) have += PAGE;
  if (need > have) {
    uint64_t fl = irq_save();
    uint64_t i = (have - heap_lo) / PAGE, n = (need - have) / PAGE;
    if (!range_free(i, n)) {
      irq_restore(fl);
      return (long)brk_cur;
    }
    set_range(i, n, 1);
    irq_restore(fl);
    memset((void *)have, 0, need - have);
  }
  brk_cur = want;
  return (long)brk_cur;
}
