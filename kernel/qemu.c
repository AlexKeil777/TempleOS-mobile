// qemu.c - the QEMU "virt" machine, set up to stand in for the phone: a
// 1440x2960 framebuffer (ramfb) at the phone's address, a virtio tablet as the
// touchscreen, and virtio keyboard keys as the phone's buttons.
//
//   qemu-system-aarch64 -M virt -cpu cortex-a55 -m 4G -kernel image
//     -global virtio-mmio.force-legacy=false -device ramfb
//     -device virtio-tablet-device -device virtio-keyboard-device
#include <string.h>

#include "kernel.h"

#define UART 0x09000000ul
#define RTC 0x09010000ul
#define FWCFG 0x09020000ul
#define VIRTIO 0x0a000000ul
#define IMG_SEMIHOST 2

static void q_putc(int c) {
  while (mmio_r32(UART + 0x18) & (1 << 5)) {
  }
  mmio_w32(UART, (uint32_t)c);
}

static uint64_t semihost(uint64_t op, void *arg) {
  register uint64_t x0 __asm__("x0") = op;
  register void *x1 __asm__("x1") = arg;
  __asm__ volatile("hlt #0xf000" : "+r"(x0) : "r"(x1) : "memory");
  return x0;
}

void semihost_write_file(const char *name, const void *data, uint64_t len) {
  if (!(img_header.flags & IMG_SEMIHOST)) return;
  uint64_t open_args[3] = {(uint64_t)name, 5 /* "wb" */, strlen(name)};
  uint64_t fd = semihost(0x01, open_args);
  if ((int64_t)fd < 0) return;
  uint64_t write_args[3] = {fd, (uint64_t)data, len};
  semihost(0x05, write_args);
  semihost(0x02, &fd);
}

_Noreturn static void q_power_off(int code) {
  if (img_header.flags & IMG_SEMIHOST) {
    uint64_t args[2] = {0x20026 /* ADP_Stopped_ApplicationExit */, (uint64_t)code};
    semihost(0x20, args);  // SYS_EXIT_EXTENDED
  }
  register uint64_t x0 __asm__("x0") = 0x84000008;  // PSCI SYSTEM_OFF
  __asm__ volatile("hvc #0" ::"r"(x0));
  for (;;) __asm__ volatile("wfi");
}

_Noreturn static void q_reboot(int mode) {
  (void)mode;
  register uint64_t x0 __asm__("x0") = 0x84000009;  // PSCI SYSTEM_RESET
  __asm__ volatile("hvc #0" ::"r"(x0));
  for (;;) __asm__ volatile("wfi");
}

static uint64_t q_rtc(void) { return mmio_r32(RTC); }

// ---------------------------------------------------------------- fw_cfg / ramfb
static uint16_t be16(uint16_t v) { return (uint16_t)(v >> 8 | v << 8); }
static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }
static uint64_t be64(uint64_t v) { return __builtin_bswap64(v); }

static void fwcfg_select(uint16_t key) { *(volatile uint16_t *)(FWCFG + 8) = be16(key); }
static void fwcfg_read(void *buf, uint64_t n) {
  for (uint64_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = *(volatile uint8_t *)FWCFG;
}

static int fwcfg_find(const char *name) {
  uint32_t count;
  fwcfg_select(0x19);
  fwcfg_read(&count, 4);
  count = be32(count);
  for (uint32_t i = 0; i < count; i++) {
    struct {
      uint32_t size;
      uint16_t select, reserved;
      char name[56];
    } e;
    fwcfg_read(&e, sizeof e);
    if (!strcmp(e.name, name)) return be16(e.select);
  }
  return -1;
}

static int fwcfg_write(uint16_t key, void *data, uint32_t len) {
  static volatile struct {
    uint32_t control, length;
    uint64_t address;
  } __attribute__((aligned(16))) dma;
  dma.control = be32((uint32_t)key << 16 | 0x08 | 0x10);  // select + write
  dma.length = be32(len);
  dma.address = be64((uint64_t)data);
  uint64_t a = (uint64_t)&dma;
  __asm__ volatile("dsb sy" ::: "memory");
  *(volatile uint32_t *)(FWCFG + 0x10) = be32((uint32_t)(a >> 32));
  *(volatile uint32_t *)(FWCFG + 0x14) = be32((uint32_t)a);
  while (be32(dma.control) & ~1u) {
  }
  return be32(dma.control) & 1 ? -1 : 0;
}

static uint32_t *q_framebuffer(void) {
  uint32_t *f = (uint32_t *)0xCC000000ul;  // the same address as on the phone
  int key = fwcfg_find("etc/ramfb");
  if (key < 0) {
    kputs("ramfb: not found (run QEMU with -device ramfb)\n");
    return NULL;
  }
  static struct {
    uint64_t addr;
    uint32_t fourcc, flags, width, height, stride;
  } __attribute__((packed)) cfg;  // static: fw_cfg DMA reads it from RAM
  cfg.addr = be64((uint64_t)f);
  cfg.fourcc = be32(0x34325258);  // XR24: the phone's a8r8g8b8 byte order
  cfg.flags = 0;
  cfg.width = be32(FB_W);
  cfg.height = be32(FB_H);
  cfg.stride = be32(FB_W * 4);
  int r = fwcfg_write((uint16_t)key, &cfg, sizeof cfg);
  if (r) kputs("ramfb: fw_cfg DMA write failed\n");
  return r ? NULL : f;
}

// ---------------------------------------------------------------- virtio-input
#define VQN 64
struct vq {
  struct {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
  } desc[VQN];
  struct {
    uint16_t flags, idx, ring[VQN], event;
  } avail;
  uint8_t pad[4096 - (16 * VQN + 6 + 2 * VQN) % 4096];
  struct {
    uint16_t flags, idx;
    struct {
      uint32_t id, len;
    } ring[VQN];
    uint16_t avail_event;
  } used;
};
struct vinput {
  uint64_t base;
  int tablet;
  uint16_t last_used;
  struct vq *q;
  struct {
    uint16_t type, code;
    uint32_t value;
  } ev[VQN];
  int x, y, down;
};
static struct vinput vin[4];
static int nvin;

static void vinput_init(uint64_t base) {
  if (nvin == 4) return;
  struct vinput *v = &vin[nvin];
  mmio_w32(base + 0x70, 0);
  mmio_w32(base + 0x70, 1 | 2);  // ACKNOWLEDGE | DRIVER
  mmio_w32(base + 0x24, 1);
  mmio_w32(base + 0x20, 1);  // VIRTIO_F_VERSION_1
  mmio_w32(base + 0x24, 0);
  mmio_w32(base + 0x20, 0);
  mmio_w32(base + 0x70, 1 | 2 | 8);  // FEATURES_OK
  if (!(mmio_r32(base + 0x70) & 8)) return;
  // name: "QEMU Virtio Tablet" or "... Keyboard"
  *(volatile uint8_t *)(base + 0x100) = 1;
  *(volatile uint8_t *)(base + 0x101) = 0;
  char name[32] = {0};
  for (int i = 0; i < 31; i++) name[i] = *(volatile char *)(base + 0x108 + (uint64_t)i);
  v->tablet = strstr(name, "Tablet") != NULL;
  v->q = page_alloc(sizeof(struct vq), 0);
  mmio_w32(base + 0x30, 0);
  if (mmio_r32(base + 0x34) < VQN) return;
  mmio_w32(base + 0x38, VQN);
  uint64_t d = (uint64_t)v->q->desc, a = (uint64_t)&v->q->avail, u = (uint64_t)&v->q->used;
  mmio_w32(base + 0x80, (uint32_t)d), mmio_w32(base + 0x84, (uint32_t)(d >> 32));
  mmio_w32(base + 0x90, (uint32_t)a), mmio_w32(base + 0x94, (uint32_t)(a >> 32));
  mmio_w32(base + 0xa0, (uint32_t)u), mmio_w32(base + 0xa4, (uint32_t)(u >> 32));
  for (int i = 0; i < VQN; i++) {
    v->q->desc[i].addr = (uint64_t)&v->ev[i];
    v->q->desc[i].len = 8;
    v->q->desc[i].flags = 2;  // device writes
    v->q->avail.ring[i] = (uint16_t)i;
  }
  __asm__ volatile("dsb sy" ::: "memory");
  v->q->avail.idx = VQN;
  mmio_w32(base + 0x44, 1);
  mmio_w32(base + 0x70, 1 | 2 | 8 | 4);  // DRIVER_OK
  mmio_w32(base + 0x50, 0);
  v->base = base;
  nvin++;
}

// Linux key codes: 1..88 are PC set-1 scan codes already; a few others map.
static int key_to_set1(int k) {
  if (k >= 1 && k <= 88) return k;
  switch (k) {
    case 96: return 0x1C;   // keypad enter
    case 97: return 0x1D;   // right ctrl
    case 98: return 0x35;   // keypad /
    case 100: return 0x38;  // right alt
    case 102: return 0x47;  // home
    case 103: return 0x48;  // up
    case 104: return 0x49;  // page up
    case 105: return 0x4B;  // left
    case 106: return 0x4D;  // right
    case 107: return 0x4F;  // end
    case 108: return 0x50;  // down
    case 109: return 0x51;  // page down
    case 110: return 0x52;  // insert
    case 111: return 0x53;  // delete
    case 125: case 126: return 0xDB;  // Windows key: TempleOS's SC_GUI
  }
  return 0;
}

static unsigned buttons;
static void q_poll_input(void) {
  for (int k = 0; k < nvin; k++) {
    struct vinput *v = &vin[k];
    int n = 0;
    while (v->last_used != *(volatile uint16_t *)&v->q->used.idx) {
      uint32_t id = v->q->used.ring[v->last_used % VQN].id;
      uint16_t type = v->ev[id].type, code = v->ev[id].code;
      int32_t val = (int32_t)v->ev[id].value;
      if (v->tablet) {
        // QEMU's window shows the panel; the tablet spans it 0..32767
        if (type == 3 && code == 0) v->x = val * FB_W / 32768;
        if (type == 3 && code == 1) v->y = val * FB_H / 32768;
        if (type == 1 && (code == 0x110 || code == 0x14a)) v->down = val != 0;
        if (type == 0) ui_touch(0, v->down, v->x, v->y);
      } else if (type == 1 && val != 2) {
        unsigned bit = code == 116 ? BTN_POWER : code == 115 ? BTN_VOLUP : code == 114 ? BTN_VOLDOWN
                     : code == 172 ? BTN_BIXBY : 0;
        if (bit) {
          buttons = val ? buttons | bit : buttons & ~bit;
          ui_buttons(buttons);
        } else if (key_to_set1(code)) {
          ui_pc_key(key_to_set1(code), val != 0);
        }
      }
      v->q->avail.ring[v->q->avail.idx % VQN] = (uint16_t)id;
      __asm__ volatile("dmb sy" ::: "memory");
      v->q->avail.idx++;
      v->last_used++;
      n++;
    }
    if (n) mmio_w32(v->base + 0x50, 0);
  }
}

static void q_init(void) {
  mmio_w32(UART + 0x30, 0x301);  // PL011 on: UARTEN | TXE | RXE
  for (int i = 0; i < 32; i++) {
    uint64_t b = VIRTIO + 0x200ul * (uint64_t)i;
    if (mmio_r32(b) == 0x74726976 && mmio_r32(b + 4) == 2 && mmio_r32(b + 8) == 18) vinput_init(b);
  }
}

static void q_sound(double freq) { (void)freq; }
static void q_screen_power(int on) { (void)on; }
// QEMU's machine has no battery; the test of TempleOS's top line asks for one.
static int q_battery(void) { return img_header.flags & IMG_BATTERY ? 87 : -1; }
static int q_charging(void) { return (img_header.flags & IMG_BATTERY) != 0; }

const struct platform_ops qemu_ops = {
    .init = q_init,
    .putc = q_putc,
    .poll_input = q_poll_input,
    .sound = q_sound,
    .screen_power = q_screen_power,
    .power_off = q_power_off,
    .reboot = q_reboot,
    .framebuffer = q_framebuffer,
    .rtc = q_rtc,
    .battery = q_battery,
    .charging = q_charging,
};
