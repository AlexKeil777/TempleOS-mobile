// timer.c - GICv2, the ARM generic timer (virtual timer, PPI 11 = INTID 27)
// as a 1 kHz tick, and idling with WFI.
#include "kernel.h"

#define VTIMER_IRQ 27
#define SIGUSR1 10

volatile uint64_t jiffies;
uint64_t boot_unix_time;
static uint64_t hz, period, next_cval, boot_count;
static uint64_t gicd, gicc;

void gic_init(uint64_t d, uint64_t c) {
  gicd = d, gicc = c;
  for (int i = 0; i < 32; i++) {  // nothing interrupts us but our own timer
    mmio_w32(gicd + 0x180 + 4ul * (uint64_t)i, 0xFFFFFFFFu);  // clear enables
    mmio_w32(gicd + 0x280 + 4ul * (uint64_t)i, 0xFFFFFFFFu);  // clear pending
  }
  mmio_w32(gicd + 0x000, 1);  // distributor on (non-secure view: group 1)
  mmio_w32(gicc + 0x004, 0xF0);  // priority mask
  mmio_w32(gicc + 0x008, 0);     // binary point
  mmio_w32(gicc + 0x000, 1);     // CPU interface on
}

void gic_enable(int id) {
  uint64_t pr = gicd + 0x400 + (uint64_t)id;
  *(volatile uint8_t *)pr = 0xA0;
  mmio_w32(gicd + 0x100 + (uint64_t)(id / 32) * 4, 1u << (id % 32));
}

int gic_ack(void) { return (int)(mmio_r32(gicc + 0x00C) & 0x3FF); }
void gic_eoi(int id) { mmio_w32(gicc + 0x010, (uint32_t)id); }

uint64_t tick_hz(void) { return hz; }
uint64_t ticks(void) { return read_cntvct(); }
uint64_t now_ns(void) {
  uint64_t t = read_cntvct() - boot_count;
  return (t / hz) * 1000000000ul + (t % hz) * 1000000000ul / hz;
}

static void arm_timer(void) {
  __asm__ volatile("msr cntv_cval_el0, %0; msr cntv_ctl_el0, %1; isb" ::"r"(next_cval), "r"(1ul));
}

void timer_init(void) {
  if (platform == PLAT_S9) {
    hz = 26000000;  // the stock bootloader never sets CNTFRQ_EL0 (mainline exynos9810.dtsi)
    gic_init(0x10101000, 0x10102000);
  } else {
    __asm__("mrs %0, cntfrq_el0" : "=r"(hz));
    gic_init(0x08000000, 0x08010000);
  }
  period = hz / 1000;
  boot_count = read_cntvct();
  next_cval = boot_count + period;
  arm_timer();
  gic_enable(VTIMER_IRQ);
}

volatile int pending_interrupt;

// Is pc in code the JIT compiled (the HolyC heap)?  Only there do we break in
// with a signal: never inside the kernel, musl or Aiwnios's C.
static int in_holyc_code(uint64_t pc) {
  extern char _head[], _file_end[];
  return !(pc >= (uint64_t)_head && pc < (uint64_t)_file_end);
}

// The inputs are looked at 100 times a second, in the tick.  A driver that
// takes long (a touch controller that does not answer) must not keep the
// process from running, as it did on the first real phone: there is one look
// per interrupt however many ticks went by, and after a look that took t the
// next one waits at least 4t.
static uint64_t poll_not_before;
static void poll_inputs(void) {
  uint64_t t0 = read_cntvct();
  if ((int64_t)(t0 - poll_not_before) < 0) return;
  if (plat->poll_input) plat->poll_input();
  ui_poll();
  uint64_t t = read_cntvct() - t0;
  poll_not_before = t0 + 5 * t;
  uint32_t us = (uint32_t)(t * 1000000 / hz);
  if (us > kstats.poll_max_us) kstats.poll_max_us = us;
  // TempleOS has not drawn yet and should have: say where the process is, into
  // the boot text that is still on the screen.
  static uint64_t report_at = 20000;
  if (!kstats.frames && jiffies >= report_at && report_at < 130000) {
    report_at += 10000;
    kprintf("%lu s, no picture yet: the process is at %lx after %lu system calls\n", (unsigned long)(jiffies / 1000),
            (unsigned long)kstats.pc, (unsigned long)kstats.syscalls);
  }
}

void irq_handler(struct frame *f) {
  if ((f->spsr & 0xF) == 0x4) kstats.pc = f->elr;
  for (;;) {
    int id = gic_ack();
    if (id >= 1020) break;
    if (id == VTIMER_IRQ) {
      uint64_t now = read_cntvct();
      int due = 0;
      while ((int64_t)(next_cval - now) <= 0) {
        next_cval += period;
        if (++jiffies % 10 == 0) due = 1;
      }
      if (due) poll_inputs();
      arm_timer();
    }
    gic_eoi(id);
  }
  if (pending_interrupt && (f->spsr & 0xF) == 0x4 && in_holyc_code(f->elr)) {
    pending_interrupt = 0;
    signal_deliver(f, SIGUSR1, 0, 0);
  }
}

void idle_until(uint64_t deadline, int wake_on_input) {
  while (now_ns() < deadline) {
    if (wake_on_input && ui_events_pending) return;
    __asm__ volatile("wfi");
  }
}
