// kernel.h - the bare-metal layer under TempleOS on the Galaxy S9+.
//
// Everything runs at EL1 in one identity-mapped address space, like ring 0 in
// TempleOS.  The "process" (musl + Aiwnios + HolyC) runs on SP_EL0 (EL1t);
// exceptions switch to SP_EL1, where this kernel answers the Linux system
// calls musl makes, delivers signals and polls the input hardware.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define PAGE 4096ul
#define ALIGN_UP(x, a) (((x) + (a)-1) & ~((uint64_t)(a)-1))

// ---- exception frame (layout shared with start.S) ----
struct frame {
  uint64_t x[31];  // x0..x30
  uint64_t sp;     // SP_EL0: the process stack pointer
  uint64_t elr, spsr, esr, far;
  uint64_t fpsr, fpcr;
  __uint128_t q[32];
};
_Static_assert(sizeof(struct frame) == 816, "frame layout is shared with start.S");

enum { EXC_SYNC, EXC_IRQ, EXC_FIQ, EXC_SERROR };

// ---- platforms ----
enum { PLAT_S9 = 0, PLAT_QEMU = 1 };
extern int platform;
struct image_header {  // at offset 0x40 of the image; build.py fills it in
  char magic[8];       // "TOSPHONE"
  uint32_t platform;   // PLAT_S9 or PLAT_QEMU
  uint32_t flags;      // IMG_*
  uint64_t tar_offset, tar_size;  // the initial file tree, a ustar archive
  uint64_t build_time;            // Unix time of the build; the phone has no RTC driver
  uint64_t cmdline_offset;        // NUL-separated argv for main(), "" terminated
  uint64_t image_len;             // bytes start.S relocates: the whole blob
  uint64_t tar_raw_size;          // not 0: the archive is zlib-compressed, this big unpacked
};
#define IMG_EXPORT 1  // QEMU: write the files the process wrote to the host on exit
#define IMG_TRACE 4   // log failed file system calls
#define IMG_HALT 8    // QEMU: stay up after a panic, for a debugger
#define IMG_BATTERY 16  // QEMU: report a battery at 87 % and charging, for the test of the top line
#define IMG_NO_BOOT_SCREEN 32  // straight to the keyboard: the kernel's self-test touches it at once
extern struct image_header img_header;

// ---- console / panic ----
void kputs(const char *s);
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
_Noreturn void panic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int ktry(void (*fn)(void));  // run fn at start-up; 0 if it took a fault
int battery_percent(void);   // HolyC's BatPercent: 0..100, below 0 if unknown
int battery_charging(void);  // HolyC's BatCharging: 1 while current flows into the battery
_Noreturn void panic_frame(struct frame *f, const char *why);
_Noreturn void power_off(int code);
_Noreturn void reboot(int mode);  // 0 normal, 1 recovery, 2 download
enum { REBOOT_NORMAL, REBOOT_RECOVERY, REBOOT_DOWNLOAD };

// ---- memory ----
void mm_init(uint64_t heap_start, uint64_t heap_end);
void *page_alloc(uint64_t len, uint64_t hint);  // zeroed, page aligned, NULL if none
void page_free(void *p, uint64_t len);
uint64_t mm_free_bytes(void);
int mm_valid(uint64_t addr);  // is addr mapped RAM?
long sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, long off);
long sys_munmap(uint64_t addr, uint64_t len);
long sys_mremap(uint64_t old, uint64_t old_len, uint64_t new_len, int flags, uint64_t new_addr);
long sys_brk(uint64_t brk);
void mmu_init(int plat);  // start.S calls it with the MMU off

// ---- time ----
void timer_init(void);
uint64_t now_ns(void);
uint64_t ticks(void);    // raw generic timer count
uint64_t tick_hz(void);
extern volatile uint64_t jiffies;  // 1 kHz tick count
void irq_handler(struct frame *f);
void idle_until(uint64_t deadline_ns, int wake_on_input);
extern uint64_t boot_unix_time;  // wall clock at boot

// ---- GIC ----
void gic_init(uint64_t gicd, uint64_t gicc);
void gic_enable(int intid);
int gic_ack(void);
void gic_eoi(int intid);

// ---- system calls / signals ----
void syscall_handler(struct frame *f);
void fault_handler(struct frame *f);
int signal_deliver(struct frame *f, int sig, uint64_t addr, int code);
long sys_rt_sigreturn(struct frame *f);
extern volatile int pending_interrupt;  // Ctrl+Alt+C rescue: deliver SIGUSR1

// ---- file system ----
void ramfs_init(const uint8_t *tar, uint64_t size);
int64_t zlib_inflate(const uint8_t *in, uint64_t inlen, uint8_t *out, uint64_t outlen);  // -1 if damaged
long fs_syscall(struct frame *f, long nr, int *handled);
int ramfs_export(const char *path, const char *host_name);  // QEMU semihosting

// ---- screen (screen.c) ----
// The panel is 1440x2960 and the phone is held upright: X 0..1439 left to
// right, Y 0..2959 top to bottom.  TempleOS's 640x480 picture is at the top,
// as wide as the panel, each of its pixels 2.25 panel pixels; the on-screen
// keyboard is at the bottom, and between them is black.
#define FB_W 1440
#define FB_H 2960
#define PIC_Y 96  // black above the picture: the panel's rounded corners would cut into TempleOS's top line
#define PIC_W FB_W
#define PIC_H (PIC_W * 480 / 640)
#define PIC_TO_TOS(v) ((v) * 640 / PIC_W)  // panel pixels to TempleOS pixels
#define KB_H 1016  // 8 rows of keys, 127 px each (build.py reads this line)
#define KB_Y (FB_H - KB_H)
#define TEXT_SCALE 3  // the kernel's own text (boot log, lock screen): a photo of the phone can be read at it
extern uint32_t *fb;
void screen_init(uint32_t *framebuffer);
void screen_set_palette(int i, uint32_t rgb);
void screen_present(const uint8_t *px, int stride);  // the 640x480 TempleOS picture
void screen_redraw_all(void);
void screen_fill(int x, int y, int w, int h, uint32_t rgb);
void screen_text(int x, int y, int scale, uint32_t fg, uint32_t bg, const char *s);
uint32_t palette_rgb(int i);  // TempleOS's standard colors, which the kernel draws its own things in
void screen_brightness(int percent);  // from now on each color is drawn at this share of itself
extern volatile int screen_blank;    // power key turned the screen off
extern volatile int screen_covered;  // COVER_*: what is over TempleOS's picture
enum { COVER_NONE, COVER_LOCK, COVER_BOOT };  // the boot screen shows the kernel's lines; the lock screen hides them
void console_draw(const char *s);  // boot / panic text where TempleOS's picture goes
void console_enable(void);         // from the top, on black
void console_area(int y, int h);   // which panel rows the kernel's lines go to: TempleOS's picture's, or others
void console_replay(void);         // draw the log again (the screen was off)

// ---- what the lock screen can tell about a phone that misbehaves ----
struct kstats {
  uint64_t frames, syscalls, signals, last_signal_pc;
  uint64_t pc;  // where the last tick found the process
  uint32_t last_signal, poll_max_us;
};
extern struct kstats kstats;

// ---- input (phoneui.c) ----
// Platform drivers report raw events; phoneui.c turns them into TempleOS
// scan codes and mouse states, queued for the process.
enum { BTN_POWER = 1, BTN_VOLUP = 2, BTN_VOLDOWN = 4, BTN_BIXBY = 8 };
void ui_touch(int id, int down, int x, int y);  // panel coords, id 0..9
void ui_buttons(unsigned down_mask);
void ui_pc_key(int sc, int down);  // a real PC keyboard (QEMU): set-1 scan code
void ui_poll(void);                // called at 100 Hz from the timer
void ui_init(void);
struct ui_event {
  int kind;  // 1 key, 2 mouse
  int64_t a, b, c, d;
};
int ui_next_event(struct ui_event *e);  // process side; 0 when the queue is empty
extern volatile uint64_t ui_last_delivery;  // jiffies when the process last took events
extern volatile int ui_events_pending;
void ui_sound(double freq);  // Snd(): TempleOS's one voice, 0 = silence
int hymn_at(unsigned ms, int *note);  // the boot screen's hymn ms after it began: Hz, 0 between notes, -1 once over

// ---- platform hooks ----
struct platform_ops {
  void (*init)(void);
  void (*putc)(int c);
  void (*poll_input)(void);  // 100 Hz, in the timer interrupt
  void (*sound)(double freq);  // 0 = off; below 0 = off at once, the kernel is stopping
  void (*screen_power)(int on);
  void (*power_off)(int code);  // does not return
  void (*reboot)(int mode);     // does not return
  uint32_t *(*framebuffer)(void);
  uint64_t (*rtc)(void);  // Unix time, 0 if unknown
  void (*debug)(char *buf, size_t n);  // lines about the hardware, for the lock screen
  int (*battery)(void);  // charge in percent, below 0 if unknown
  int (*charging)(void);  // 1 while current flows into the battery
};
extern const struct platform_ops *plat;
extern const struct platform_ops qemu_ops, s9_ops;
void semihost_write_file(const char *name, const void *data, uint64_t len);
void s9_devices_init(void);
// The self-test puts a simulated phone behind s9.c's GPIO and mailbox
// registers and runs the real driver against it (selftest.c).
extern uint32_t (*s9_sim)(uint64_t addr, uint32_t val, int write);
extern uint32_t s9_i2c_budget_us;  // how long one I2C transfer may take (QEMU is slower)

// ---- small helpers ----
static inline uint64_t read_cntvct(void) {
  uint64_t v;
  __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
  return v;
}
static inline void mmio_w32(uint64_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline uint32_t mmio_r32(uint64_t a) { return *(volatile uint32_t *)a; }
static inline void irq_off(void) { __asm__ volatile("msr daifset, #3" ::: "memory"); }
static inline void irq_on(void) { __asm__ volatile("msr daifclr, #3" ::: "memory"); }
static inline uint64_t irq_save(void) {
  uint64_t d;
  __asm__ volatile("mrs %0, daif; msr daifset, #3" : "=r"(d)::"memory");
  return d;
}
static inline void irq_restore(uint64_t d) { __asm__ volatile("msr daif, %0" ::"r"(d) : "memory"); }
void delay_us(uint64_t us);
int kstrcmp(const char *a, const char *b);
