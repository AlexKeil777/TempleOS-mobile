// s9.c - the Samsung Galaxy S9+ (SM-G965F, "star2lte", Exynos 9810).
//
// Sources for every address here: Samsung's Exynos 9810 kernel (LineageOS
// android_kernel_samsung_exynos9810, star2lte device trees and drivers), the
// mainline Linux exynos9810 device tree, and uniLoader's starlte board file.
// On a real phone the screen, the power key, the touchscreen and the fuel
// gauge's percentage are known to work; charging, sound and the power menu's
// three ways out have only met the simulated phone in selftest.c.  See the
// README.
#include <stdio.h>
#include <string.h>

#include "kernel.h"

// The GPIO and mailbox registers go through these two, so that the kernel
// self-test can put a simulated phone behind them and run this driver in QEMU.
uint32_t (*s9_sim)(uint64_t addr, uint32_t val, int write);
static uint32_t rd(uint64_t a) { return s9_sim ? s9_sim(a, 0, 0) : mmio_r32(a); }
static void wr(uint64_t a, uint32_t v) {
  if (s9_sim) s9_sim(a, v, 1);
  else mmio_w32(a, v);
}

// ---- display: the bootloader's framebuffer, scanned out by DECON_F -------
#define DECON_F 0x16030000ul
#define HW_SW_TRIG_CONTROL 0x70  // decon_reg.h: HW_TRIG_EN | SW_TRIG... (0x1281 per uniLoader)
#define HW_TRIG_MASK_DECON (1u << 4)
#define FRAMEBUFFER 0xCC000000ul

// ---- GPIO --------------------------------------------------------------
// pinctrl-exynos-arm64.c (exynos9810_pin_banks0/6): a bank is CON +0 (4 bits a
// pin), DAT +4, PUD +8 (4 bits a pin)
#define ALIVE 0x14050000ul
#define GPA0 (ALIVE + 0x20)  // volume up gpa0-3, volume down gpa0-4, Bixby gpa0-6
#define GPA1 (ALIVE + 0x40)  // touch interrupt gpa1-0 (active low)
#define GPA2 (ALIVE + 0x60)  // power gpa2-4
#define GPP1 (0x10430000ul + 0x20)  // PERIC0: touch I2C SCL gpp1-4, SDA gpp1-5
#define GPM14 (0x14220000ul + 0x180)  // CMGP, a bank per pin: fuel gauge I2C SCL gpm14-0
#define GPM15 (0x14220000ul + 0x1A0)  // and SDA gpm15-0

// ---- PMU: reboot and power off (exynos-reboot.c, sec_reboot.c, sec_ext.h)
#define PMU 0x14060000ul
#define SWRESET 0x0400
#define INFORM2 0x0808
#define INFORM3 0x080C
#define SYSIP_DAT0 0x0810
#define PS_HOLD_CONTROL 0x330C

// Touch calibration knobs: the controller reports 0..max on each axis, which
// the vendor driver maps onto the 1440x2960 panel as is.  Flip these if taps
// land mirrored.
#define TOUCH_FLIP_X 0
#define TOUCH_FLIP_Y 0

static void pin_config(uint64_t bank, int pin, uint32_t func, uint32_t pud) {
  uint32_t c = rd(bank);
  wr(bank, (c & ~(0xFu << (pin * 4))) | (func << (pin * 4)));
  uint32_t p = rd(bank + 8);
  wr(bank + 8, (p & ~(0xFu << (pin * 4))) | (pud << (pin * 4)));
}
static int pin_get(uint64_t bank, int pin) { return (int)(rd(bank + 4) >> pin) & 1; }

// What the lock screen shows about the touchscreen and the fuel gauge
// (s9_debug): on the first real phone the touchscreen did not answer at
// first, and a photo of these lines is what says why.
static struct {
  uint32_t gauge_con[2], gauge_pud[2];  // the gauge's two pins as the bootloader left them: SCL, SDA
  int gauge_scl, gauge_sda;             // and their levels once released
  uint32_t con, dat, pud;      // gpp1 as the bootloader left it
  int scl[2], sda[2], irq[2];  // idle levels: as found, and after switching the supplies on
  int ack[2], ghost[2];        // 0x48 answered; an address nobody has answered (dead lines)
  int power, acpm;             // 1 done, 0 not needed, below 0 where it failed
  uint8_t pmic_id, l35[2], l43[2];
  uint8_t id[5], boot, status[4], info[11];
  int booted, sense;
  uint32_t reads, fails, events;
  uint8_t last[8];
  int x, y;
} dbg;

// ---------------------------------------------------------------- PMIC, through the APM core
// The touch controller's supplies are two regulators of the S2MPS18 power
// chip: LDO35 (1.8 V) and LDO43 (3.0 V).  When the controller does not answer
// we take it that the bootloader left them off, as Linux switches them on
// itself, and do the same.  Only the APM core (a Cortex-M that manages power)
// talks to that chip; the main processor asks it through a mailbox and queues
// in the APM's RAM.  Layouts: drivers/soc/samsung/acpm/acpm_ipc.c,
// fw_header/framework.h, acpm_mfd.c; registers: s2mps18-private.h,
// regulator/s2mps18.c.  The touchscreen works on the one phone tried, but
// nobody has yet read off its lock screen whether this is what woke it
// ("power 1") or the bootloader had left it on ("power 0").
#define ACPM_MBOX 0x14100000ul
#define MBOX_INTGR0 0x08  // raise an interrupt at the APM: channel bit << 16
#define MBOX_INTCR1 0x20  // clear the APM's interrupt to us
#define ACPM_SRAM 0x02039000ul
#define ACPM_SRAM_SIZE 0x30000u
#define ACPM_INITDATA 0x7F00u  // struct acpm_framework
#define ACPM_CH_PMIC 2         // "acpm-ipc-channel" of s2mps18mfd
#define PMIC_L35CTRL 0x6C
#define PMIC_L43CTRL 0x74
#define LDO_ON 0xC0            // bits 7:6: on in normal mode; bits 5:0 select the voltage
#define L35_1V8 0x2C           // 0.7 V + 44 * 25 mV
#define L43_3V0 0x30           // 1.8 V + 48 * 25 mV

static struct {
  uint64_t tx_base, tx_front, tx_rear, rx_base, rx_front, rx_rear;
  uint32_t len, seq;
} acpm;

static int acpm_init(void) {
  uint64_t fw = ACPM_SRAM + ACPM_INITDATA;
  uint32_t chans = rd(fw + 8), n = rd(fw + 24);  // ipc_channels, ipc_ap_max
  if (!n || n > 32 || chans >= ACPM_SRAM_SIZE - 32 * 72) return -1;
  for (uint32_t i = 0; i < n; i++) {
    uint64_t c = ACPM_SRAM + chans + i * 72;  // struct ipc_channel: 18 words
    if (rd(c) != ACPM_CH_PMIC) continue;
    // channel_info: rx_rear, rx_front, rx_base (the APM receives: we send),
    // 3 words of indirection, tx_rear, tx_front, tx_base, q_len, q_elem_size
    uint32_t o[11];
    for (int k = 0; k < 11; k++) o[k] = rd(c + 16 + 4 * (uint64_t)k);
    uint32_t len = o[9], size = o[10];
    if (rd(c + 12) != 1 || size != 16 || len < 2 || len > 64) return -2;  // a queue of four-word commands
    if (o[0] >= ACPM_SRAM_SIZE || o[1] >= ACPM_SRAM_SIZE || o[6] >= ACPM_SRAM_SIZE || o[7] >= ACPM_SRAM_SIZE ||
        o[2] > ACPM_SRAM_SIZE - len * 16 || o[8] > ACPM_SRAM_SIZE - len * 16)
      return -3;
    acpm.tx_rear = ACPM_SRAM + o[0], acpm.tx_front = ACPM_SRAM + o[1], acpm.tx_base = ACPM_SRAM + o[2];
    acpm.rx_rear = ACPM_SRAM + o[6], acpm.rx_front = ACPM_SRAM + o[7], acpm.rx_base = ACPM_SRAM + o[8];
    acpm.len = len;
    wr(acpm.rx_rear, rd(acpm.rx_front));  // forget answers nobody collected
    wr(ACPM_MBOX + MBOX_INTCR1, 1u << ACPM_CH_PMIC);
    return 1;
  }
  return -4;
}

// Send one command, wait for its answer (same sequence number) in cmd.
static int acpm_xfer(uint32_t cmd[4]) {
  uint32_t front = rd(acpm.tx_front), rear = rd(acpm.tx_rear);
  if (front >= acpm.len || rear >= acpm.len) return 0;
  uint32_t next = (front + 1) % acpm.len;
  if (next == rear) return 0;  // full: the APM is not taking commands
  acpm.seq = acpm.seq % 63 + 1;
  cmd[0] |= acpm.seq << 16;
  for (int i = 0; i < 4; i++) wr(acpm.tx_base + front * 16 + 4 * (uint64_t)i, cmd[i]);
  wr(acpm.tx_front, next);
  wr(ACPM_MBOX + MBOX_INTGR0, (1u << ACPM_CH_PMIC) << 16);
  uint64_t end = read_cntvct() + tick_hz() / 20;  // 50 ms
  while ((int64_t)(read_cntvct() - end) < 0) {
    uint32_t rf = rd(acpm.rx_front), rr = rd(acpm.rx_rear);
    if (rf >= acpm.len || rr >= acpm.len) return 0;
    if (rr == rf) continue;
    uint32_t got[4];
    for (int i = 0; i < 4; i++) got[i] = rd(acpm.rx_base + rr * 16 + 4 * (uint64_t)i);
    rr = (rr + 1) % acpm.len;
    wr(acpm.rx_rear, rr);
    if (rr == rd(acpm.rx_front)) wr(ACPM_MBOX + MBOX_INTCR1, 1u << ACPM_CH_PMIC);
    if (((got[0] >> 16) & 0x3F) != acpm.seq) continue;  // an older answer
    memcpy(cmd, got, sizeof got);
    return 1;
  }
  return 0;
}

// acpm_mfd.c: word 0 is register | chip page << 8; word 1 is the function
// (0 read, 1 write) | value << 8, and comes back as value << 8 | error << 24.
static int pmic_read(uint32_t page, uint8_t reg, uint8_t *val) {
  uint32_t cmd[4] = {page << 8 | reg, 0, 0, 0};
  if (!acpm_xfer(cmd) || cmd[1] >> 24) return 0;
  *val = (uint8_t)(cmd[1] >> 8);
  return 1;
}
static int pmic_write(uint32_t page, uint8_t reg, uint8_t val) {
  uint32_t cmd[4] = {page << 8 | reg, 1 | (uint32_t)val << 8, 0, 0};
  return acpm_xfer(cmd) && !(cmd[1] >> 24);
}

static void ts_power_on(void) {
  dbg.acpm = acpm_init();
  if (dbg.acpm < 0) return;
  // Reading comes first: if the APM does not answer as Samsung's kernel
  // expects, nothing is written.
  if (!pmic_read(0, 0x00, &dbg.pmic_id) || !pmic_read(1, PMIC_L35CTRL, &dbg.l35[0]) ||
      !pmic_read(1, PMIC_L43CTRL, &dbg.l43[0])) {
    dbg.acpm = -5;
    return;
  }
  // As sec_ts_power(): the 1.8 V first, the 3.0 V a millisecond later.
  int ok = pmic_write(1, PMIC_L35CTRL, LDO_ON | L35_1V8);
  delay_us(1000);
  ok = ok && pmic_write(1, PMIC_L43CTRL, LDO_ON | L43_3V0);
  pmic_read(1, PMIC_L35CTRL, &dbg.l35[1]);
  pmic_read(1, PMIC_L43CTRL, &dbg.l43[1]);
  dbg.power = ok && dbg.l35[1] == (LDO_ON | L35_1V8) && dbg.l43[1] == (LDO_ON | L43_3V0) ? 1 : -1;
}

// ---------------------------------------------------------------- I2C (bit-banged)
// Two buses are driven by hand, on the pins of the I2C controllers Linux
// uses, which needs no clocks or USI set-up: HSI2C_10 with the S6SY761 touch
// controller ("sec_ts", 0x48), and HSI2C_40 with the MAX77705: the battery's
// fuel gauge (0x36), its charger (0x69) and the vibration motor's driver
// (0x66).  Open drain: a line is pulled low
// by making it an output (DAT latch 0), released by making it an input, and
// the board's pull-ups raise it.
//
// Nothing here may wait long: the buses are read in the timer interrupt.
// A transfer has a time budget, and once that is gone every step returns at
// once.  (The first version waited a millisecond per clock on a bus that
// stayed low and took its silence for an answer; that used up all the time
// the phone had, and TempleOS never got to run.)
struct i2c_bus {
  uint64_t scl_bank, sda_bank;  // the GPIO bank of each line
  int scl, sda;                 // and its pin there
  int wait_us;                  // a third of a clock period: the bus's speed
};
// The touch bus runs as fast as it has been seen to work on a real phone.
// The MAX77705's gets I2C's standard timing (some 60 kHz), which every chip
// and any pull-up can follow: it carries a few dozen bytes every 10 s.
static const struct i2c_bus touch_bus = {GPP1, GPP1, 4, 5, 1};
static const struct i2c_bus gauge_bus = {GPM14, GPM15, 0, 0, 5};
static const struct i2c_bus *bus;  // the one being talked on
#define TS_ADDR 0x48
uint32_t s9_i2c_budget_us = 50000;  // while starting up; 5 ms once TempleOS runs
static uint64_t i2c_deadline;
static int i2c_failed;

static void line(uint64_t bank, int pin, int high) {
  uint32_t c = rd(bank);
  wr(bank, (c & ~(0xFu << (pin * 4))) | ((high ? 0u : 1u) << (pin * 4)));
}
static void scl(int high) { line(bus->scl_bank, bus->scl, high); }
static void sda(int high) { line(bus->sda_bank, bus->sda, high); }
static int scl_get(void) { return pin_get(bus->scl_bank, bus->scl); }
static int sda_get(void) { return pin_get(bus->sda_bank, bus->sda); }
static void i2c_bus_init(const struct i2c_bus *b) {  // both lines released, their output latches low
  // DAT reads the pins, not the latches: two lines in one bank get one write,
  // or the second would put the first one's level back into its latch.
  uint32_t both = b->sda_bank == b->scl_bank ? 1u << b->sda : 0;
  wr(b->scl_bank + 4, rd(b->scl_bank + 4) & ~(1u << b->scl | both));
  if (!both) wr(b->sda_bank + 4, rd(b->sda_bank + 4) & ~(1u << b->sda));
  pin_config(b->scl_bank, b->scl, 0, 0);
  pin_config(b->sda_bank, b->sda, 0, 0);
}
static void i2c_wait(void) { delay_us((uint64_t)bus->wait_us); }
static void scl_up(void) {  // release the clock; the device may hold it low a little longer
  scl(1);
  while (!scl_get())
    if ((int64_t)(read_cntvct() - i2c_deadline) > 0) {
      i2c_failed = 1;
      return;
    }
}
static void i2c_start(void) {  // also a repeated start: the clock is low, or both lines are high
  sda(1);
  scl_up();
  i2c_wait();
  sda(0);
  i2c_wait();
  scl(0);
  i2c_wait();
}
static void i2c_stop(void) {
  sda(0);
  i2c_wait();
  scl_up();
  i2c_wait();
  sda(1);
  i2c_wait();
}
static int i2c_begin(const struct i2c_bus *b) {  // both lines must be high: otherwise there is nobody to talk to
  bus = b;
  i2c_failed = 0;
  i2c_deadline = read_cntvct() + (uint64_t)s9_i2c_budget_us * tick_hz() / 1000000;
  sda(1);
  scl_up();
  i2c_wait();
  if (!sda_get()) i2c_failed = 1;
  if (i2c_failed) return 0;
  i2c_start();
  return 1;
}
static int i2c_wbyte(uint8_t b) {
  if (i2c_failed) return 0;
  for (int i = 7; i >= 0; i--) {
    sda((b >> i) & 1);
    i2c_wait();
    scl_up();
    i2c_wait();
    scl(0);
    i2c_wait();
  }
  sda(1);
  i2c_wait();
  scl_up();
  i2c_wait();
  int ack = !sda_get();
  scl(0);
  i2c_wait();
  return ack && !i2c_failed;
}
static uint8_t i2c_rbyte(int ack) {
  uint8_t b = 0;
  if (i2c_failed) return 0;
  sda(1);
  for (int i = 0; i < 8; i++) {
    i2c_wait();
    scl_up();
    i2c_wait();
    b = (uint8_t)(b << 1 | sda_get());
    scl(0);
    i2c_wait();
  }
  sda(!ack);
  i2c_wait();
  scl_up();
  i2c_wait();
  scl(0);
  i2c_wait();
  sda(1);
  return b;
}
// A device interrupted in the middle of a byte keeps SDA low: clock it out.
static void i2c_recover(const struct i2c_bus *b) {
  bus = b;
  i2c_deadline = read_cntvct() + tick_hz() / 1000;
  sda(1);
  for (int i = 0; i < 9 && !sda_get(); i++) {
    scl(0);
    i2c_wait();
    scl_up();
    i2c_wait();
  }
  i2c_stop();
}
// One transfer with the device at addr: write the register number and n
// bytes, or (in) the register number and then read n bytes.  Before the read
// comes a repeated start, or with stop_first a stop and a start.
static int i2c_xfer(const struct i2c_bus *b, uint8_t addr, uint8_t reg, const uint8_t *out, uint8_t *in, int n,
                    int stop_first) {
  if (!i2c_begin(b)) return 0;
  int ok = i2c_wbyte((uint8_t)(addr << 1)) && i2c_wbyte(reg);
  for (int i = 0; ok && out && i < n; i++) ok = i2c_wbyte(out[i]);
  if (ok && in) {
    if (stop_first) i2c_stop();
    i2c_start();
    ok = i2c_wbyte((uint8_t)(addr << 1 | 1));
    for (int i = 0; ok && i < n; i++) in[i] = i2c_rbyte(i < n - 1);
  }
  i2c_stop();
  return ok && !i2c_failed;
}
static int i2c_probe(const struct i2c_bus *b, uint8_t addr) {  // does this address acknowledge?
  if (!i2c_begin(b)) return 0;
  int ok = i2c_wbyte((uint8_t)(addr << 1));
  i2c_stop();
  return ok && !i2c_failed;
}
// The touch controller wants a stop before each read: Samsung's device tree
// has its bus stop after every message.  When busy it does not acknowledge;
// like sec_ts.c we then try again, three times in all, a millisecond apart.
static int ts_xfer(uint8_t reg, const uint8_t *out, uint8_t *in, int n) {
  for (int attempt = 0; attempt < 3; attempt++) {
    if (attempt) delay_us(1000);
    if (i2c_xfer(&touch_bus, TS_ADDR, reg, out, in, n, 1)) return 1;
    if (i2c_failed) return 0;  // the lines are stuck: patience does not help
  }
  return 0;
}
static int ts_write(uint8_t reg, const uint8_t *d, int n) { return ts_xfer(reg, d, NULL, n); }
static int ts_read(uint8_t reg, uint8_t *d, int n) { return ts_xfer(reg, NULL, d, n); }

// ---------------------------------------------------------------- touchscreen
// sec_ts.c (Samsung) and s6sy761.c (mainline): commands 0x10 sense on, 0x12
// reset, 0x30 touch functions, 0x60 read one event; events are 8 bytes.
static int ts_ok, ts_errors, ts_max_x = 4095, ts_max_y = 4095;
static uint64_t ts_retry_at, ts_looked_at;
static struct {
  int down, x, y;
} fingers[10];

static int ts_probe(int pass) {  // is a controller answering at 0x48, and only there?
  bus = &touch_bus;
  scl(1);
  sda(1);
  delay_us(100);
  dbg.scl[pass] = scl_get(), dbg.sda[pass] = sda_get(), dbg.irq[pass] = pin_get(GPA1, 0);
  if (dbg.scl[pass] && !dbg.sda[pass]) i2c_recover(&touch_bus);
  if (!scl_get() || !sda_get()) return 0;  // held low: no supply for the pull-ups
  for (int i = 0; i < 3 && !dbg.ack[pass]; i++) {
    if (i) delay_us(1000);
    dbg.ack[pass] = i2c_probe(&touch_bus, TS_ADDR);
  }
  dbg.ghost[pass] = i2c_probe(&touch_bus, 0x33);
  return dbg.ack[pass] && !dbg.ghost[pass];
}

static int ts_boot_event(const uint8_t *e) { return ((e[0] >> 2) & 0xF) == 2 && e[1] == 0; }  // info: boot complete

static void ts_sense_on(void) {
  static const uint8_t func[2] = {0x61, 0x00};  // touch | palm | wet (the driver's defaults)
  ts_write(0x30, func, 2);
  dbg.sense = ts_write(0x10, NULL, 0);
}

static void ts_init(void) {
  memset(&dbg, 0, sizeof dbg);
  ts_ok = ts_errors = 0, ts_max_x = ts_max_y = 4095;
  dbg.con = rd(GPP1), dbg.dat = rd(GPP1 + 4), dbg.pud = rd(GPP1 + 8);
  i2c_bus_init(&touch_bus);
  pin_config(GPA1, 0, 0, 0);  // interrupt line as an input
  int alive = ts_probe(0);
  if (!alive) {  // silence: its supplies may be off
    if (!ktry(ts_power_on)) dbg.acpm = -9;  // a fault: the APM's RAM is not where Samsung's kernel has it
    // s6sy761.c waits 140 ms after power-on; we ask until it answers
    for (int i = 0; dbg.power == 1 && !alive && i < 10; i++) {
      delay_us(100000);
      alive = ts_probe(1);
    }
  }
  if (!alive) {
    kprintf("touch: no answer (lines %d%d, power %d, APM %d)\n", dbg.scl[0], dbg.sda[0], dbg.power, dbg.acpm);
    return;
  }
  // Take its events until "boot complete" went by; if the bootloader had it
  // powered, that was long ago and the application already runs (0x20).
  uint8_t ev[8];
  ts_read(0x55, &dbg.boot, 1);
  for (int i = 0; i < 60; i++) {
    if (ts_read(0x60, ev, 8) && ev[0]) {
      if (ts_boot_event(ev)) dbg.booted = 1;
      continue;
    }
    if (dbg.booted || dbg.boot == 0x20) break;
    delay_us(20000);
    ts_read(0x55, &dbg.boot, 1);
  }
  ts_read(0x22, dbg.id, 5);
  ts_read(0xAF, dbg.status, 4);
  if (ts_read(0x23, dbg.info, 11)) {  // panel info: X and Y resolution
    int rx = dbg.info[0] << 8 | dbg.info[1], ry = dbg.info[2] << 8 | dbg.info[3];
    if (rx > 0) ts_max_x = rx - 1;
    if (ry > 0) ts_max_y = ry - 1;
  }
  ts_sense_on();
  ts_ok = dbg.sense;
  kprintf("touch: status %02x, %dx%d, %s\n", dbg.boot, ts_max_x + 1, ts_max_y + 1, ts_ok ? "on" : "failed");
}

static void ts_release_all(void) {
  for (int i = 0; i < 10; i++)
    if (fingers[i].down) fingers[i].down = 0, ui_touch(i, 0, 0, 0);
}

static void ts_event(const uint8_t *e) {
  if ((e[0] & 3) == 1 && ts_boot_event(e)) {  // it restarted by itself (its watchdog): set it up again
    ts_release_all();
    ts_sense_on();
    return;
  }
  if ((e[0] & 3) != 0) return;  // only coordinate events
  int tid = ((e[0] >> 2) & 0xF) - 1, action = e[0] >> 6;
  if (tid < 0 || tid >= 10) return;
  int x = e[1] << 4 | e[3] >> 4, y = e[2] << 4 | (e[3] & 0xF);
  dbg.x = x, dbg.y = y;
  if (TOUCH_FLIP_X) x = ts_max_x - x;
  if (TOUCH_FLIP_Y) y = ts_max_y - y;
  int px = x * FB_W / (ts_max_x + 1), py = y * FB_H / (ts_max_y + 1);
  if (px > FB_W - 1) px = FB_W - 1;
  if (py > FB_H - 1) py = FB_H - 1;
  fingers[tid].down = action == 1 || action == 2;
  ui_touch(tid, fingers[tid].down, px, py);
}

static void ts_poll(void) {
  if (!ts_ok) return;
  if (ts_errors >= 10) {  // it stopped answering: try once a second
    if (jiffies < ts_retry_at) return;
    ts_retry_at = jiffies + 1000;
    i2c_recover(&touch_bus);
  }
  // The controller pulls its interrupt line low while it has events.  We
  // also look every 50 ms regardless, in case that pin reads otherwise.
  if (pin_get(GPA1, 0) && jiffies - ts_looked_at < 50) return;
  ts_looked_at = jiffies;
  uint64_t t0 = read_cntvct();
  for (int n = 0; n < 4 && read_cntvct() - t0 < tick_hz() / 500; n++) {  // 2 ms at most: the rest next time
    uint8_t ev[8];
    dbg.reads++;
    if (!ts_read(0x60, ev, 8)) {
      dbg.fails++;
      if (++ts_errors == 10) ts_release_all();
      return;
    }
    ts_errors = 0;
    if (!ev[0]) return;  // no event
    dbg.events++;
    memcpy(dbg.last, ev, 8);
    ts_event(ev);
    if (!(ev[7] & 0x3F)) return;  // none left behind it
  }
}

// ---------------------------------------------------------------- battery
// The MAX77705 is three devices on its bus: the battery's fuel gauge (0x36),
// its charger (0x69) and the USB-C port's detection (0x25).  From Samsung's
// kernel: mfd/max77705.c, battery_v2/max77705_fuelgauge.c and
// max77705_charger.c, muic/max77705-muic.h.
//
// The gauge keeps the charge in RepSOC, in 1/256 %.  TempleOS's top line shows
// it (BatPercent in HolyC), with a green dot behind it while current flows
// into the battery (BatCharging).
#define GAUGE_ADDR 0x36
#define GAUGE_REPSOC 0x06
#define GAUGE_VCELL 0x09    // 78.125 uV a step
#define GAUGE_CURRENT 0x0A  // signed, into the battery: 1.5625 uV across this phone's 5 mOhm, 0.3125 mA a step
#define CHG_ADDR 0x69
#define USBC_ADDR 0x25

// Charging.  Android switches the charger off as it shuts down: from then on
// the phone runs from the cable and the battery neither fills nor empties,
// until an operating system switches it on again.  So we do, the way
// Samsung's driver does, with one difference.  That driver also watches the
// battery's temperature (through an ADC we have no driver for) and stops
// below 0 and above 50 degrees.  We cannot, so the battery gets a current
// Samsung allows it even when cold, not the 2.1 A of a full-speed charge.
// The chip itself still ends the charge at the battery's voltage, guards its
// own temperature, and stops charging when its watchdog is no longer fed,
// which is what happens if this kernel hangs.
#define CHG_USB_MA 475        // taken from a computer's port: Samsung's figure for one
#define CHG_WALL_MA 1500      // from a charger or a charging port: the most USB's charging standard lets a phone take
#define CHG_BATTERY_MA 800    // into the battery
#define CHG_FLOAT_MAX 0x13    // charge to 4.35 V at most; a lower setting (Android lowers it as a battery ages) is kept
#define CHG_AGAIN_MV 100      // a charger that has finished starts again with the battery this far below that voltage

// What is read of the chip in each round, after the gauge.  The charger's
// DETAILS_00 (bits 6:5 = 3: the cable's voltage is good), DETAILS_01 (bits
// 3:0: what the charger is doing), CNFG_00 (mode), CNFG_02 (current into the
// battery), CNFG_04 (the voltage it charges to), CNFG_06 (lock and watchdog),
// CNFG_09 (current from the cable), CNFG_12 (which input); and the USB-C
// part's BC_STATUS (bits 1:0: what the cable ends in).
enum { C_IN, C_STATE, C_MODE, C_CC, C_CV, C_LOCK, C_ILIM, C_SEL, C_BC, C_N };
static const uint8_t chg_reg[C_N] = {0xB3, 0xB4, 0xB7, 0xB9, 0xBB, 0xBD, 0xC0, 0xC3, 0x08};

static struct {
  int percent, ma, mv;  // percent below 0: not known
  int fails, fault;
  uint8_t raw[2];
  uint64_t next;
  int step;                    // which transfer of a round comes next
  uint8_t chg[C_N], was[C_N];  // the registers above as last read, and as the bootloader left them
  int chg_ok, was_set;
  unsigned writes, chg_fails;
} bat;

static int gauge_word(uint8_t reg, unsigned *v) {  // its registers are 16 bits, low byte first
  uint8_t d[2];
  if (!i2c_xfer(&gauge_bus, GAUGE_ADDR, reg, NULL, d, 2, 0)) return 0;
  *v = d[0] | (unsigned)d[1] << 8;
  return 1;
}

static void bat_read(void) {
  unsigned w;
  bus = &gauge_bus;
  if (scl_get() && !sda_get()) i2c_recover(&gauge_bus);  // cut off in mid-answer, by the bootloader or by us
  if (gauge_word(GAUGE_REPSOC, &w) && w >> 8 <= 110) {
    int p = (int)(w >> 8) + ((w & 0xFF) >= 128);
    bat.percent = p > 100 ? 100 : p;
    bat.raw[0] = (uint8_t)w, bat.raw[1] = (uint8_t)(w >> 8);
    bat.fails = 0;
  } else if (++bat.fails >= 3) {
    bat.percent = -1;  // no number rather than an old one
  }
}

static void chg_write(int i, uint8_t v) {
  if (i != C_LOCK) bat.writes++;  // the watchdog is fed every round: only the settings are counted
  i2c_xfer(&gauge_bus, CHG_ADDR, chg_reg[i], &v, NULL, 1, 0);
}

// With a round's registers read: make the charger charge.  Every value comes
// from max77705_charger.c.
static void chg_control(void) {
  const uint8_t *c = bat.chg;
  if (!bat.chg_ok) {  // nothing is decided on half a picture
    bat.chg_fails++;
    return;
  }
  if (!bat.was_set) memcpy(bat.was, c, C_N), bat.was_set = 1;
  // CNFG_06: bits 3:2 = 11 unlock the settings, bits 1:0 = 01 feed the watchdog.
  chg_write(C_LOCK, (uint8_t)((c[C_LOCK] & 0xF0) | 0x0D));
  // Mode bits 1 and 3: the phone is powering a USB device, which is not ours to end.
  if (c[C_MODE] & 0x0A) return;
  int cable = (c[C_IN] >> 5 & 3) == 3;     // a good voltage on it
  int wall = cable && (c[C_BC] & 3) >= 2;  // 1 a computer's port, 2 a charging port, 3 a charger (D+ and D- joined)
  uint8_t ilim = (uint8_t)(0x80 | ((wall ? CHG_WALL_MA : CHG_USB_MA) / 25 - 1));  // bit 7: Samsung's CHG_EN
  uint8_t cc = CHG_BATTERY_MA / 50;
  if (c[C_ILIM] != ilim) chg_write(C_ILIM, ilim);  // with no cable too: the next one may come from a computer
  if (!cable) return;
  if ((c[C_CC] & 0x3F) != cc) chg_write(C_CC, (uint8_t)((c[C_CC] & 0xC0) | cc));
  if ((c[C_CV] & 0x3F) > CHG_FLOAT_MAX) chg_write(C_CV, (uint8_t)((c[C_CV] & 0xC0) | CHG_FLOAT_MAX));
  // The charger is on only once the chip has been read to hold our current
  // and voltage: the round after they were written, at the earliest.
  int ready = (c[C_CC] & 0x3F) == cc && (c[C_CV] & 0x3F) <= CHG_FLOAT_MAX;
  // It has stopped though it is on: done (4) or its timer ran out (6) and
  // the battery has gone down since, or off (8), or the watchdog was not fed
  // (0xB).  Off now and on in the next round starts it again.  5, 7 and 0xA
  // are its own guards against heat: those it is left to.
  int state = c[C_STATE] & 0xF, cv = c[C_CV] & 0x3F;
  int float_mv = cv <= 4 ? 4000 + cv * 50 : 4200 + (cv - 4) * 10;
  int stopped = state == 8 || state == 0xB ||
                ((state == 4 || state == 6) && bat.mv && bat.mv < float_mv - CHG_AGAIN_MV);
  int on = ready && !((c[C_MODE] & 1) && stopped);
  uint8_t mode = (uint8_t)((c[C_MODE] & 0xE0) | 0x10 | 0x04 | on);  // watchdog on, run from the cable, charge
  if (c[C_MODE] != mode) chg_write(C_MODE, mode);
}

// A round: the gauge's three numbers, the charger's registers, then
// chg_control.  One transfer at a time, so that no look at the inputs takes long.
static void bat_round(void) {
  unsigned w;
  int s = bat.step++, i = s - 3;
  if (s == 0) {
    bat_read();
    if (bat.fails) bat.step = 0;  // no gauge: the rest of the chip is not asked either
  } else if (s == 1) {
    bat.ma = gauge_word(GAUGE_CURRENT, &w) ? (int16_t)w * 5 / 16 : 0;
  } else if (s == 2) {
    bat.mv = gauge_word(GAUGE_VCELL, &w) ? (int)(w * 5 / 64) : 0;
  } else if (i < C_N) {
    if (!i) bat.chg_ok = 1;
    if (!i2c_xfer(&gauge_bus, i == C_BC ? USBC_ADDR : CHG_ADDR, chg_reg[i], NULL, &bat.chg[i], 1, 0)) bat.chg_ok = 0;
  } else {
    chg_control();
    bat.step = 0;
  }
}
static void bat_init(void) {  // under ktry: a fault here must not stop the phone from starting
  dbg.gauge_con[0] = rd(GPM14), dbg.gauge_con[1] = rd(GPM15);
  dbg.gauge_pud[0] = rd(GPM14 + 8), dbg.gauge_pud[1] = rd(GPM15 + 8);
  i2c_bus_init(&gauge_bus);
  delay_us(100);
  bus = &gauge_bus;
  dbg.gauge_scl = scl_get(), dbg.gauge_sda = sda_get();
  do bat_round();
  while (bat.step);
}
static void bat_poll(void) {  // a round every 10 s; a gauge that does not answer is asked once a minute
  if (bat.fault) return;
  if (!bat.step) {
    if (jiffies < bat.next) return;
    bat.next = jiffies + (bat.fails >= 3 ? 60000 : 10000);
  }
  bat_round();
}
static int s9_battery(void) { return bat.percent; }
static int s9_charging(void) { return bat.percent >= 0 && bat.ma > 10; }  // more than the gauge's noise around zero

// ---------------------------------------------------------------- sound: the vibration motor
// TempleOS has one voice, a square wave, which a PC plays on its speaker.
// The phone's speakers need drivers we do not have (see the README); its
// vibration motor needs little.  The MAX77705's motor driver, a fourth device
// on the fuel gauge's bus (0x66), swings the motor once for every 32, 64, 128
// or 256 periods of a clock it is given, and as hard as that clock's duty
// cycle is away from one half.  The clock is the SoC's PWM timer 1, on pin
// gpp3-1.  So a note of f Hz is that timer at 128 f, or at f times another of
// the dividers.  From Samsung's kernel: motor/max77705_haptic.c and
// sec_haptic.c (which drive the motor at 120 to 350 Hz, always with divider
// 128), pwm/pwm-samsung.c, and cal-if/ for the timer's bus clock; the other
// dividers are mainline's max77693-haptic.c.  The motor is built to swing at
// one frequency, near 160 Hz: notes around it shake the phone, the others
// are a quiet buzz.  Only the simulated phone has played a note so far.
#define PWM 0x10510000ul
#define TCFG0 0x00   // bits 7:0: timers 0 and 1 count every (n + 1)th tick
#define TCFG1 0x04   // bits 7:4: and timer 1 every 2^n th of those
#define TCON 0x08    // timer 1: bit 8 run, 9 load the two counts, 10 inverter (on, as Linux has it), 11 again and again
#define TCNTB1 0x18  // a period's ticks, less one
#define TCMPB1 0x1C  // a period's ticks, less those the output is high for, less one
#define PWM_HZ 26000000u                  // the ticks: the 26 MHz oscillator
#define PWM_GATE (0x10400000ul + 0x2044)  // CMU_PERIC0, the timers' bus clock: with bit 20 (by hand), bit 21 is "on"
#define PWM_QCH (0x10400000ul + 0x3010)   // ...and without bit 0 (by itself), bit 1 asks for it
#define GPP3 (0x10430000ul + 0x60)        // gpp3-1: timer 1's output
#define GPG1 (0x10430000ul + 0xA0)        // gpg1-7, high: the motor's supply
#define MOTOR_ADDR 0x66
#define MOTOR_MAINCTRL1 0x02  // bit 7: the driver's bias
#define MOTOR_MCONFIG 0x10    // bit 7: a motor that swings (not one that spins); bit 6: on; bits 1:0: divider 32 << n
// How hard the motor is driven, in percent of the clock's period.  50 is
// standstill; Samsung's vibrations are 75, its strongest 95.  Songs a little
// louder than a vibration: 85 (the user's choice).
#define VIB_DUTY 85

static struct {
  volatile int want;  // the note TempleOS asked for in Hz, 0: silence
  int now, div;       // what the motor is doing: Hz, and which divider
  uint32_t n;         // the clock's period in ticks
  int ok;             // 1 ready, 0 the chip does not answer, below 0 a fault
  unsigned fails;     // transfers in a row that did not go through
  uint32_t gate, qch, tout, supply[2];  // as the bootloader left them: the clock; the pins' functions, the supply's level
  uint8_t main1, mconfig[2];            // the chip's two registers as found; MCONFIG as last written
} vib;

static int motor_write(uint8_t reg, uint8_t v) {
  if (i2c_xfer(&gauge_bus, MOTOR_ADDR, reg, &v, NULL, 1, 0)) {
    vib.fails = 0;
    if (reg == MOTOR_MCONFIG) vib.mconfig[1] = v;
    return 1;
  }
  if (++vib.fails >= 20) vib.ok = 0;  // given up; the battery's rounds have the wires again
  return 0;
}

static void vib_init(void) {  // under ktry
  vib.gate = rd(PWM_GATE), vib.qch = rd(PWM_QCH);
  vib.tout = rd(GPP3) >> 4 & 0xF, vib.supply[0] = rd(GPG1) >> 28, vib.supply[1] = rd(GPG1 + 4) >> 7 & 1;
  // On the screen before the timer is touched: a phone that stops here shows where.
  kprintf("sound: motor clock %x %x", (unsigned)vib.gate, (unsigned)vib.qch);
  if (!i2c_xfer(&gauge_bus, MOTOR_ADDR, MOTOR_MAINCTRL1, NULL, &vib.main1, 1, 0) ||
      !i2c_xfer(&gauge_bus, MOTOR_ADDR, MOTOR_MCONFIG, NULL, &vib.mconfig[0], 1, 0))
    return;
  // The timers' registers need their bus clock: switched on as cal-if/ra.c does it.
  if ((vib.gate >> 20 & 3) == 1) wr(PWM_GATE, vib.gate | 1u << 21);
  if (!(vib.qch & 1)) wr(PWM_QCH, vib.qch | 2);
  delay_us(100);
  wr(PWM + TCON, rd(PWM + TCON) & ~0xF00u);   // timer 1 stopped,
  wr(PWM + TCFG0, rd(PWM + TCFG0) & ~0xFFu);  // counting every tick,
  wr(PWM + TCFG1, rd(PWM + TCFG1) & ~0xF0u);
  pin_config(GPP3, 1, 2, 1);                  // its output on the pin, which is pulled down
  wr(GPG1 + 4, rd(GPG1 + 4) | 0x80);          // the motor's supply
  pin_config(GPG1, 7, 1, 0);
  vib.div = 2;  // as max77705_haptic_init_reg: the bias on, the driver off
  vib.ok = motor_write(MOTOR_MAINCTRL1, vib.main1 | 0x80) && motor_write(MOTOR_MCONFIG, (uint8_t)vib.div);
}

// Make the motor do what TempleOS asked for.  In the tick, as everything on
// the gauge's wires; one transfer there at most.
static void vib_poll(void) {
  int hz = vib.want;
  if (vib.ok != 1 || hz == vib.now) return;
  uint32_t t = rd(PWM + TCON) & ~0xF00u;
  if (!hz) {
    // Standstill at once (a duty of one half), then the driver off, and only
    // with that done its clock: a driver left on without one is not something
    // Samsung's kernel ever does to it.
    wr(PWM + TCMPB1, vib.n - vib.n / 2 - 1);
    if (!motor_write(MOTOR_MCONFIG, (uint8_t)vib.div)) return;  // again at the next look
    wr(PWM + TCON, t | 0x400);
    vib.now = 0;
    return;
  }
  // The divider that keeps the clock where Samsung has it, 15 to 45 kHz, for
  // as many notes as possible; the highest ones take it beyond.
  int d = hz < 120 ? 3 : hz < 350 ? 2 : hz < 700 ? 1 : 0;
  uint32_t n = PWM_HZ / ((32u << d) * (uint32_t)hz);
  n = n < 4 ? 4 : n > 65536 ? 65536 : n;  // the timer has 16 bits
  wr(PWM + TCNTB1, n - 1);
  wr(PWM + TCMPB1, n - n * VIB_DUTY / 100 - 1);
  vib.n = n;
  if (!(vib.mconfig[1] & 0x40)) wr(PWM + TCON, t | 0x600);  // not running: load the counts.  Running, it takes them
  wr(PWM + TCON, t | 0xD00);                                // at the end of a period.
  if ((vib.mconfig[1] & 0x40) && d == vib.div) {
    vib.now = hz;
  } else if (motor_write(MOTOR_MCONFIG, (uint8_t)(0xC0 | d))) {
    vib.now = hz, vib.div = d;
  }
}

static void s9_sound(double f) {
  if (f < 0) {  // the kernel is stopping: silence now, no tick will see to it
    vib.want = 0;
    vib_poll();
  } else {
    vib.want = f < 1 ? 0 : f > 20000 ? 20000 : (int)f;
  }
}

static void s9_debug(char *b, size_t n) {
  // lines of 21 characters at most: the lock screen's list
  snprintf(b, n,
           "touch %s\n"
           "gpp1 %08x %02x\n"
           "pud %08x\n"
           "idle scl%d sda%d int%d\n"
           "ack %d ghost %d\n"
           "power %d apm %d id %02x\n"
           "ldo35 %02x>%02x\n"
           "ldo43 %02x>%02x\n"
           "then scl%d sda%d int%d\n"
           "ack %d ghost %d\n"
           "id %02x %02x %02x %02x %02x\n"
           "boot %02x seen %d\n"
           "st %02x %02x %02x %02x\n"
           "sense %d tx %d rx %d\n"
           "max %d %d\n"
           "reads %u\n"
           "fails %u\n"
           "events %u\n"
           "ev %02x %02x %02x %02x\n"
           "   %02x %02x %02x %02x\n"
           "xy %d %d int%d\n"
           "bat %d raw %02x%02x f%d\n"
           "gpm c%x%x p%x%x l%d%d%s\n",
           ts_ok ? ts_errors >= 10 ? "LOST" : "on" : "NO ANSWER", (unsigned)dbg.con, (unsigned)dbg.dat & 0xFF,
           (unsigned)dbg.pud, dbg.scl[0], dbg.sda[0], dbg.irq[0], dbg.ack[0], dbg.ghost[0], dbg.power, dbg.acpm,
           dbg.pmic_id, dbg.l35[0], dbg.l35[1], dbg.l43[0], dbg.l43[1], dbg.scl[1], dbg.sda[1], dbg.irq[1],
           dbg.ack[1], dbg.ghost[1], dbg.id[0], dbg.id[1], dbg.id[2], dbg.id[3], dbg.id[4], dbg.boot, dbg.booted,
           dbg.status[0], dbg.status[1], dbg.status[2], dbg.status[3], dbg.sense, dbg.info[8], dbg.info[9],
           ts_max_x + 1, ts_max_y + 1, (unsigned)dbg.reads, (unsigned)dbg.fails, (unsigned)dbg.events, dbg.last[0],
           dbg.last[1], dbg.last[2], dbg.last[3], dbg.last[4], dbg.last[5], dbg.last[6], dbg.last[7], dbg.x, dbg.y,
           pin_get(GPA1, 0), bat.percent, bat.raw[1], bat.raw[0], bat.fails, (unsigned)dbg.gauge_con[0] & 0xF,
           (unsigned)dbg.gauge_con[1] & 0xF, (unsigned)dbg.gauge_pud[0] & 0xF, (unsigned)dbg.gauge_pud[1] & 0xF,
           dbg.gauge_scl, dbg.gauge_sda, bat.fault ? " FAULT" : "");
  // The battery's current and voltage; then the charger's registers in
  // chg_reg's order, as the bootloader left them and as they are now, with how
  // often a setting was written and how often a round could not read them.
  size_t k = strlen(b);
  const uint8_t *w = bat.was, *c = bat.chg;
  snprintf(b + k, n - k,
           "bat %+dmA %dmV\n"
           "was %02x %02x %02x %02x %02x %02x\n"
           "    %02x %02x %02x\n"
           "chg %02x %02x %02x %02x %02x %02x\n"
           "    %02x %02x %02x w%u f%u\n",
           bat.ma, bat.mv, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], c[0], c[1], c[2], c[3], c[4], c[5],
           c[6], c[7], c[8], bat.writes, bat.chg_fails);
  // The motor: ready (1) or not; as the bootloader left them, its clock (the
  // "by itself" register's low bits, then the gate's bits 28, 21 and 20) and
  // its pins (the timer output's function; the supply's function and level).
  // Then the chip's MAINCTRL1 and MCONFIG as found, MCONFIG as last written,
  // timer 1's four bits and its period as they read now, and how many
  // transfers in a row have failed.
  k = strlen(b);
  int up = vib.ok == 1;
  snprintf(b + k, n - k,
           "vib %d clk %x%x pin %x%x%x\n"
           "mot %02x %02x>%02x %x%04x f%u\n",
           vib.ok, (unsigned)vib.qch & 7, (unsigned)((vib.gate >> 28 & 1) << 2 | (vib.gate >> 20 & 3)),
           (unsigned)vib.tout, (unsigned)vib.supply[0], (unsigned)vib.supply[1], vib.main1, vib.mconfig[0],
           vib.mconfig[1], up ? (unsigned)rd(PWM + TCON) >> 8 & 0xF : 0, up ? (unsigned)rd(PWM + TCNTB1) & 0xFFFF : 0,
           vib.fails > 9 ? 9 : vib.fails);
}

// ---------------------------------------------------------------- buttons
static void s9_poll_input(void) {
  unsigned b = 0;
  if (!pin_get(GPA2, 4)) b |= BTN_POWER;
  if (!pin_get(GPA0, 3)) b |= BTN_VOLUP;
  if (!pin_get(GPA0, 4)) b |= BTN_VOLDOWN;
  if (!pin_get(GPA0, 6)) b |= BTN_BIXBY;
  ui_buttons(b);
  ts_poll();
  // The MAX77705's wires carry one transfer a look: a note first, then the battery.
  if (vib.ok == 1 && vib.want != vib.now) vib_poll();
  else bat_poll();
}

static void s9_init(void) {
  // keys: inputs with pull-ups (mainline exynos9810-starlte.dts)
  pin_config(GPA2, 4, 0, 3);
  pin_config(GPA0, 3, 0, 3);
  pin_config(GPA0, 4, 0, 3);
  pin_config(GPA0, 6, 0, 3);
}

static uint32_t *s9_framebuffer(void) {
  mmio_w32(DECON_F + HW_SW_TRIG_CONTROL, 0x1281);  // keep scanning RAM out (uniLoader)
  return (uint32_t *)FRAMEBUFFER;
}

static void s9_screen_power(int on) {
  // AMOLED: black pixels are off.  The panel keeps the last frame it got, so
  // we send it black (the caller has filled the framebuffer) and then stop
  // the transfers; waking up restarts them.
  if (on) {
    mmio_w32(DECON_F + HW_SW_TRIG_CONTROL, 0x1281);
  } else {
    delay_us(50000);
    mmio_w32(DECON_F + HW_SW_TRIG_CONTROL, 0x1281 | HW_TRIG_MASK_DECON);
  }
}

_Noreturn static void s9_reboot(int mode) {
  irq_off();
  s9_sound(-1);  // the motor's chip is not restarted with us
  uint32_t reason = mode == REBOOT_RECOVERY ? 0x12345674 : mode == REBOOT_DOWNLOAD ? 0x12345671 : 0x12345670;
  mmio_w32(PMU + INFORM2, 0x12345678);  // SEC_POWER_RESET
  mmio_w32(PMU + INFORM3, reason);
  if (mode == REBOOT_RECOVERY) mmio_w32(PMU + SYSIP_DAT0, 0xFF);
  mmio_w32(PMU + SWRESET, 1);
  for (;;) __asm__ volatile("wfi");
}

_Noreturn static void s9_power_off(int code) {
  (void)code;
  irq_off();
  s9_sound(-1);
  mmio_w32(PMU + INFORM2, 0);  // SEC_POWER_OFF
  mmio_w32(PMU + PS_HOLD_CONTROL, mmio_r32(PMU + PS_HOLD_CONTROL) & ~(1u << 8));
  // With a charger plugged in the PMIC keeps us powered; restart instead.
  delay_us(2000000);
  s9_reboot(REBOOT_NORMAL);
}

const struct platform_ops s9_ops = {
    .init = s9_init,
    .putc = NULL,
    .poll_input = s9_poll_input,
    .sound = s9_sound,
    .screen_power = s9_screen_power,
    .power_off = s9_power_off,
    .reboot = s9_reboot,
    .framebuffer = s9_framebuffer,
    .rtc = NULL,
    .debug = s9_debug,
    .battery = s9_battery,
    .charging = s9_charging,
};

// The touch controller and the fuel gauge need the timer (delays), so they
// start after timer_init.
void s9_devices_init(void) {
  s9_i2c_budget_us = 50000;
  ts_init();
  memset(&bat, 0, sizeof bat);
  bat.percent = -1;
  bat.fault = !ktry(bat_init);  // a fault there: no battery number, and the pins are left alone from then on
  if (bat.percent >= 0) kprintf("battery: %d %%, %+d mA, charger mode %02x\n", bat.percent, bat.ma, bat.chg[C_MODE]);
  else kprintf("battery: no answer (lines %d%d%s)\n", dbg.gauge_scl, dbg.gauge_sda, bat.fault ? ", FAULT" : "");
  memset(&vib, 0, sizeof vib);
  if (!bat.fault) {  // the motor's chip is on the gauge's wires
    if (!ktry(vib_init)) vib.ok = -1;
    kprintf(": %s\n", vib.ok == 1 ? "ready" : vib.ok ? "FAULT" : "no answer");
  }
  s9_i2c_budget_us = 5000;  // from here on the buses are read in the timer interrupt
}
