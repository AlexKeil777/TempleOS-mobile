// kmain.c - boot, console, panic, and starting the process (musl's _start).
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "kernel.h"

int platform;
const struct platform_ops *plat;
extern void _start(void);  // musl crt1
extern char __tdata_start[], __tdata_end[], __tbss_end[], __kstack_top[];
_Noreturn void enter_frame(struct frame *f);

// The process lives in RAM above the image: everything mmap hands out comes
// from here.  The same range is RAM on the phone and in QEMU (-m 4G).
#define HEAP_START 0x90000000ul
#define HEAP_END 0xBC000000ul

// ---------------------------------------------------------------- console
static char logbuf[1 << 16];
static uint64_t logpos;

void kputs(const char *s) {
  for (const char *p = s; *p; p++) {
    logbuf[logpos++ & (sizeof logbuf - 1)] = *p;
    if (plat && plat->putc) {
      if (*p == '\n') plat->putc('\r');
      plat->putc(*p);
    }
  }
  if (fb && !screen_blank && screen_covered != COVER_LOCK) console_draw(s);  // else in the log, for console_replay
}

// Put the end of the log on the screen: after the screen was off, and before
// a panic's own lines, so that what the process last printed is in the photo.
static void console_show(uint64_t tail) {
  console_enable();
  if (!fb) return;
  uint64_t i = logpos > tail ? logpos - tail : 0;
  while (i && i < logpos && logbuf[(i - 1) & (sizeof logbuf - 1)] != '\n') i++;  // from the start of a line
  for (; i < logpos; i++) {
    char c[2] = {logbuf[i & (sizeof logbuf - 1)], 0};
    console_draw(c);
  }
}
void console_replay(void) { console_show(4096); }

struct kstats kstats;

void kprintf(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  kputs(buf);
}

static int in_panic;
_Noreturn static void halt(void) {
  static int quiet;
  if (!quiet++ && plat->sound) plat->sound(-1);  // nothing will end a note that is playing
  if (platform == PLAT_QEMU && !(img_header.flags & IMG_HALT)) plat->power_off(99);  // tests: fail fast
  for (;;) __asm__ volatile("wfi");
}

_Noreturn void panic(const char *fmt, ...) {
  irq_off();
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (!in_panic++) {
    screen_blank = screen_covered = 0;
    console_show(1200);
    kputs("\n*** TempleOS kernel panic: ");
    kputs(buf);
    kputs("\nHold Volume Down + Power for 7 seconds to restart.\n");
  }
  halt();
}

_Noreturn void panic_frame(struct frame *f, const char *why) {
  irq_off();
  if (!in_panic++) {
    screen_blank = screen_covered = 0;
    console_show(1200);
    // 60 columns, as the screen has them
    kprintf("\n*** TempleOS kernel panic: %s\nESR %016lx FAR %016lx\nELR %016lx SPSR %lx\nSP  %016lx\n", why, f->esr,
            f->far, f->elr, f->spsr, f->sp);
    for (int i = 0; i < 31; i++) kprintf("x%-2d %016lx%s", i, f->x[i], i % 2 || i == 30 ? "\n" : "  ");
    kputs("Hold Volume Down + Power for 7 seconds to restart.\n");
  }
  halt();
}

_Noreturn void power_off(int code) {
  plat->power_off(code);
  __builtin_unreachable();
}
_Noreturn void reboot(int mode) {
  plat->reboot(mode);
  __builtin_unreachable();
}

int kstrcmp(const char *a, const char *b) { return strcmp(a, b); }
int battery_percent(void) { return plat->battery ? plat->battery() : -1; }
int battery_charging(void) { return plat->charging ? plat->charging() : 0; }

void delay_us(uint64_t us) {
  uint64_t end = read_cntvct() + us * tick_hz() / 1000000;
  while ((int64_t)(read_cntvct() - end) < 0) {
  }
}

// ---------------------------------------------------------------- exceptions
// ktry(fn) runs fn, which looks at hardware we are not sure about (s9.c asking
// the APM core): a fault in it brings us back here instead of stopping the
// phone with a panic.  Only for the start-up code, which runs on the kernel
// stack with interrupts off.
static jmp_buf ktry_buf;
static int ktry_active;
static void take_serror(void) {  // let a pending asynchronous abort in, here and now
  uint64_t d;
  __asm__ volatile("mrs %0, daif; msr daifclr, #4; isb; msr daif, %0" : "=&r"(d));
}
static void ktry_bad(void) { (void)*(volatile uint32_t *)0x7000000000ul; }  // nothing is mapped there
static void ktry_good(void) {}
int ktry(void (*fn)(void)) {
  volatile int stage = 0;
  setjmp(ktry_buf);  // a fault continues from here
  ktry_active = 1;
  if (stage == 0) stage = 1, take_serror();  // an abort left over from the bootloader is not fn's
  if (stage == 1) {
    stage = 2;
    fn();
    take_serror();  // one reported late is
    stage = 3;
  }
  ktry_active = 0;
  return stage == 3;
}

void exception(struct frame *f, int kind, int from) {
  if (from == 0 && kind == EXC_IRQ) {  // a sleeping system call lets the tick in
    irq_handler(f);
    return;
  }
  if (from == 0 && ktry_active) longjmp(ktry_buf, 1);
  if (from != 1) panic_frame(f, from == 0 ? "exception in the kernel" : "exception from a lower EL");
  switch (kind) {
    case EXC_SYNC:
      if ((f->esr >> 26) == 0x15)
        syscall_handler(f);
      else
        fault_handler(f);
      break;
    case EXC_IRQ:
      irq_handler(f);
      break;
    case EXC_FIQ:
      break;
    default:
      panic_frame(f, "SError (asynchronous abort)");
  }
}

// ---------------------------------------------------------------- the process
static uint64_t push_str(uint64_t *top, const char *s) {
  uint64_t n = strlen(s) + 1;
  *top -= n;
  memcpy((void *)*top, s, n);
  return *top;
}

_Noreturn static void start_process(void) {
  const char *argv[32];
  int argc = 0;
  const char *cmd = (const char *)&img_header - 0x40 + img_header.cmdline_offset;
  if (!img_header.cmdline_offset) cmd = "aiwnios\0";
  for (const char *p = cmd; *p && argc < 31; p += strlen(p) + 1) argv[argc++] = p;
  const char *envp[] = {"HOME=/", "TERM=dumb", "LANG=C", NULL};

  const uint64_t stack_size = 64ul << 20;
  uint8_t *stk = page_alloc(stack_size, 0);
  if (!stk) panic("no memory for the stack");
  uint64_t top = (uint64_t)stk + stack_size;
  uint64_t a_argv[32], a_envp[8];
  for (int i = 0; i < argc; i++) a_argv[i] = push_str(&top, argv[i]);
  int envc = 0;
  for (; envp[envc]; envc++) a_envp[envc] = push_str(&top, envp[envc]);
  top &= ~15ul;
  top -= 16;  // AT_RANDOM bytes
  uint64_t rnd = top;
  ((uint64_t *)rnd)[0] = read_cntvct() * 0x9E3779B97F4A7C15ul;
  ((uint64_t *)rnd)[1] = ((uint64_t *)rnd)[0] ^ 0xD1B54A32D192ED03ul;
  // One program header: PT_TLS.  The image is not an ELF in memory, so we
  // describe the TLS segment from the linker symbols.
  top -= 64;
  uint64_t phdr = top;
  struct {
    uint32_t type, flags;
    uint64_t off, vaddr, paddr, filesz, memsz, align;
  } *ph = (void *)phdr;
  memset(ph, 0, sizeof *ph);
  ph->type = 7;
  ph->flags = 4;
  ph->vaddr = ph->paddr = (uint64_t)__tdata_start;
  ph->filesz = (uint64_t)(__tdata_end - __tdata_start);
  ph->memsz = (uint64_t)(__tbss_end - __tdata_start);
  ph->align = 64;

  uint64_t isar0;
  __asm__("mrs %0, id_aa64isar0_el1" : "=r"(isar0));
  uint64_t hwcap = 3;  // FP | ASIMD
  if (((isar0 >> 20) & 15) >= 2) hwcap |= 1 << 8;  // ATOMICS (LSE)
  if (((isar0 >> 16) & 15) >= 1) hwcap |= 1 << 7;  // CRC32
  uint64_t aux[] = {3, phdr, 4, 56, 5, 1, 6, PAGE, 9, (uint64_t)_start, 11, 0, 12, 0, 13, 0,
                    14, 0, 16, hwcap, 25, rnd, 31, a_argv[0], 0, 0};
  int nwords = 1 + argc + 1 + envc + 1 + (int)(sizeof aux / 8);
  top -= (uint64_t)nwords * 8;
  top &= ~15ul;
  uint64_t *sp = (uint64_t *)top;
  int k = 0;
  sp[k++] = (uint64_t)argc;
  for (int i = 0; i < argc; i++) sp[k++] = a_argv[i];
  sp[k++] = 0;
  for (int i = 0; i < envc; i++) sp[k++] = a_envp[i];
  sp[k++] = 0;
  memcpy(&sp[k], aux, sizeof aux);

  static struct frame f0;  // not on this stack: enter_frame copies it to the top
  struct frame *f = &f0;
  f->elr = (uint64_t)_start;
  f->spsr = 0x4;  // EL1t: SP_EL0, interrupts enabled
  f->sp = top;
  kprintf("starting %s (%d args), %lu MB free\n", argv[0], argc, mm_free_bytes() >> 20);
  enter_frame(f);
}

// What is printed here stays on the screen until TempleOS draws: on a phone
// that gets no further, a photo of it tells how far it got and how fast.
void kmain(uint64_t dtb, uint64_t el) {
  platform = img_header.platform == PLAT_QEMU ? PLAT_QEMU : PLAT_S9;
  plat = platform == PLAT_QEMU ? &qemu_ops : &s9_ops;
  mm_init(HEAP_START, HEAP_END);  // drivers allocate their queues
  plat->init();
  screen_init(plat->framebuffer());
  ui_init();  // the keyboard, under the text
  uint64_t frq;
  __asm__("mrs %0, cntfrq_el0" : "=r"(frq));
  kprintf("TempleOS for the Galaxy S9+ (%s)\nEL%lu, DTB %lx, CNTFRQ %lu\n",
          platform == PLAT_QEMU ? "QEMU" : "SM-G965F", el, dtb, frq);
  boot_unix_time = plat->rtc ? plat->rtc() : 0;
  if (!boot_unix_time) boot_unix_time = img_header.build_time;
  if (platform == PLAT_QEMU && (ktry(ktry_bad) || !ktry(ktry_good))) panic("ktry does not catch faults");
  timer_init();
  if (platform == PLAT_S9) s9_devices_init();  // touchscreen, fuel gauge: they need the timer
  const uint8_t *tar = (const uint8_t *)&img_header - 0x40 + img_header.tar_offset;
  uint64_t tar_size = img_header.tar_size, t0 = now_ns();
  if (img_header.tar_raw_size) {  // compressed by build.py (see inflate.c for why)
    uint8_t *raw = page_alloc(ALIGN_UP(img_header.tar_raw_size, PAGE), 0);
    if (!raw || zlib_inflate(tar, tar_size, raw, img_header.tar_raw_size) != (int64_t)img_header.tar_raw_size)
      panic("the file tree in the image is damaged");
    tar = raw, tar_size = img_header.tar_raw_size;
  }
  ramfs_init(tar_size ? tar : NULL, tar_size);
  kprintf("unpacked %lu MB in %lu ms\n", tar_size >> 20, (now_ns() - t0) / 1000000);
  start_process();
}
