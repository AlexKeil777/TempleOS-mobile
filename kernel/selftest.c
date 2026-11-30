// selftest.c - runs as the process instead of Aiwnios ("build.py --selftest")
// and exercises every kernel service Aiwnios relies on.  Prints PASS or FAIL.
#include <dirent.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "kernel.h"

static int failures;
#define CHECK(c)                                                    \
  do {                                                              \
    if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++; \
  } while (0)

static __thread int tls_var = 7;
static sigjmp_buf jb;
static volatile int got_sig;
static volatile unsigned long fault_pc, fault_addr;

static void handler(int sig, siginfo_t *si, void *uc_) {
  ucontext_t *uc = uc_;
  got_sig = sig;
  fault_pc = uc->uc_mcontext.pc;
  fault_addr = (unsigned long)si->si_addr;
  siglongjmp(jb, 1);
}

static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

// ---------------------------------------------------------------- a simulated Galaxy S9+
// s9.c's drivers cannot be tried without the phone, so this is the part of
// the phone they talk to, put behind their register accesses (s9_sim): two
// I2C buses on GPIO pins, with an S6SY761 touch controller on one, answering
// the way Samsung's and mainline Linux's drivers expect, and the battery's
// fuel gauge on the other; the touch controller's interrupt pin; and the APM
// core's mailbox and queues with the power chip's regulator registers behind
// them.  The touch supplies can be off (as the first real phone had them),
// the APM can be silent, the controller can stretch the clock or hang, and
// the gauge can be missing.  The gauge's chip, a MAX77705, also answers as
// the battery's charger and as the USB-C port's detection; the charger starts
// as Android leaves it when it shuts down: switched off, on a computer's port.
// And it drives the vibration motor that plays TempleOS's sound, from the
// SoC's PWM timer 1: that timer's registers, its clock's two and the rest of
// GPP1's group of pin banks are here as plain memory.
#define SIM_PIO 0x10430000ul
#define SIM_PWM 0x10510000ul
#define SIM_PWM_GATE 0x10402044ul
#define SIM_PWM_QCH 0x10403010ul
#define SIM_GPP1 0x10430020ul
#define SIM_GPM14 0x14220180ul
#define SIM_GPM15 0x142201A0ul
#define SIM_GPA0 0x14050020ul
#define SIM_GPA1 0x14050040ul
#define SIM_GPA2 0x14050060ul
#define SIM_MBOX 0x14100000ul
#define SIM_SRAM 0x02039000ul
#define SIM_WIN 0x7F00u  // the part of the APM's RAM the driver reads: 0x7F00..0x8600
enum { PH_IDLE, PH_ADDR, PH_RX, PH_TX };
enum { B_TOUCH, B_GAUGE, B_COUNT };

struct sim_bank {  // a GPIO bank's registers
  uint64_t base;
  uint32_t con, dat, pud;
};
struct sim_bus {  // two wires and the chip on them
  struct sim_bank *scl_bank, *sda_bank;
  int scl_pin, sda_pin, addr;  // addr: the address last spoken to
  int scl, sda;  // line levels after the last access
  int phase, bit, rw, sda_low, master_ack;
  uint8_t shift, rx[16], tx[16], reg;
  int rxn, txi;
  uint64_t stretch_until;
};

static struct {
  // the scenario
  int apm_dead, stretch_us, hang, no_gauge, no_charger, locked, no_motor;
  unsigned repsoc, vcell, current;  // what the gauge reports: the charge in 1/256 %, 78.125 uV, 0.3125 mA
  uint8_t chg[256], bc;             // the charger's registers; the USB-C part's BC_STATUS
  int chg_writes, kicks;            // settings written to the charger; times its watchdog was fed
  uint8_t motor[256];               // the motor driver's registers (the chip's device 0x66)
  uint32_t pio[64], pwm[16], pwm_gate, pwm_qch;
  // wires
  struct sim_bank bank[3];
  struct sim_bus bus[B_COUNT];
  // power chip and APM
  uint8_t pmic[2][256];
  uint32_t sram[0x700 / 4];
  int apm_cmds;
  uint64_t on_since;  // counter value when both touch supplies were on; 0 = off
  int up;             // the touch controller has started
  // the touch controller
  uint8_t ev[32][8];
  int evn, sense, resets;
  uint8_t func[2];
} sim;

static uint64_t sim_us(uint64_t us) { return us * tick_hz() / 1000000; }
static void sim_push(const uint8_t *e) {
  if (sim.evn < 32) memcpy(sim.ev[sim.evn++], e, 8);
}
static void sim_boot_event(void) { sim_push((const uint8_t[8]){1 | 2 << 2, 0x00, 0x20}); }  // info: boot complete

static int sim_answers(const struct sim_bus *b) {  // is its chip there and awake?
  return b == &sim.bus[B_TOUCH] ? sim.up : !sim.no_gauge;
}
static int sim_addressed(const struct sim_bus *b, int addr) {  // is this the address of one of its devices?
  if (b == &sim.bus[B_TOUCH]) return addr == 0x48;
  return addr == 0x36 || (!sim.no_charger && (addr == 0x69 || addr == 0x25)) || (!sim.no_motor && addr == 0x66);
}

// A byte written to the charger.  Its current and voltage settings are
// locked until CNFG_06 says otherwise (sim.locked: it never does).  It
// charges when its mode says so, the cable's voltage is good and CNFG_09's
// top bit is set.
static void sim_charger_write(uint8_t reg, uint8_t v) {
  if (reg == 0xBD) {
    sim.kicks += (v & 3) == 1;
    sim.chg[reg] = v & (sim.locked ? 0xF0 : 0xFC);  // the watchdog bits read back as 0
    return;
  }
  sim.chg_writes++;
  if ((reg == 0xB9 || reg == 0xBB) && (sim.chg[0xBD] & 0x0C) != 0x0C) return;
  sim.chg[reg] = v;
  if (reg == 0xB7) {
    int charging = (v & 1) && (sim.chg[0xB3] >> 5 & 3) == 3 && (sim.chg[0xC0] & 0x80);
    sim.chg[0xB4] = (uint8_t)((sim.chg[0xB4] & 0xF0) | (charging ? 1 : 8));
  }
}

static void sim_command(struct sim_bus *b) {  // a write just ended: rx[0] is the register, the rest its data
  if (b->phase != PH_RX || !b->rxn) return;
  b->reg = b->rx[0];
  if (b != &sim.bus[B_TOUCH]) {
    if (b->addr == 0x69 && b->rxn == 2) sim_charger_write(b->reg, b->rx[1]);
    if (b->addr == 0x66 && b->rxn == 2) sim.motor[b->reg] = b->rx[1];
    return;
  }
  if (b->reg == 0x10) sim.sense = 1;
  if (b->reg == 0x12) sim.resets++, sim.sense = 0, sim.evn = 0, sim_boot_event();
  if (b->reg == 0x30 && b->rxn == 3) memcpy(sim.func, b->rx + 1, 2);
  if (b->reg == 0x62) sim.evn = 0;
}

static void sim_answer(struct sim_bus *b) {  // a read begins: what the register holds
  memset(b->tx, 0, sizeof b->tx);
  b->txi = 0;
  if (b == &sim.bus[B_GAUGE]) {
    unsigned w = b->reg == 0x06 ? sim.repsoc : b->reg == 0x09 ? sim.vcell : b->reg == 0x0A ? sim.current : 0;
    if (b->addr == 0x36) b->tx[0] = (uint8_t)w, b->tx[1] = (uint8_t)(w >> 8);  // the gauge: 16 bits, low byte first
    else if (b->addr == 0x66) b->tx[0] = sim.motor[b->reg];
    else b->tx[0] = b->addr == 0x69 ? sim.chg[b->reg] : b->reg == 0x08 ? sim.bc : 0;
    return;
  }
  switch (b->reg) {
    case 0x60:
      if (sim.evn) {
        memcpy(b->tx, sim.ev[0], 8);
        memmove(sim.ev[0], sim.ev[1], (size_t)(--sim.evn) * 8);
        b->tx[7] = (uint8_t)((b->tx[7] & 0xC0) | sim.evn);  // events left behind this one
      }
      break;
    case 0x55: b->tx[0] = 0x20; break;  // the application runs
    case 0x22: memcpy(b->tx, (const uint8_t[5]){0xAC, 0x37, 0x61, 0x00, 0x00}, 5); break;
    case 0xAF: b->tx[0] = 0x20; break;
    case 0x23: memcpy(b->tx, (const uint8_t[11]){0x05, 0xA0, 0x0B, 0x90, 0, 0, 0, 0, 16, 32, 0}, 11); break;  // 1440 x 2960
  }
}

static uint64_t sim_now;  // one reading of the clock for a whole sim_update, or an edge could slip by
static int sim_driven_low(const struct sim_bank *k, int pin) {  // by the processor: an output with a 0 in its latch
  return ((k->con >> (pin * 4)) & 0xF) == 1 && !(k->dat >> pin & 1);
}
static void sim_lines(const struct sim_bus *b, int *scl, int *sda) {
  int touch = b == &sim.bus[B_TOUCH];
  int pullups = !touch || (sim.pmic[1][0x6C] & 0xC0) != 0;  // the touch lines are pulled up to its 1.8 V
  int stretch = touch && sim.up && (sim.hang || (int64_t)(sim_now - b->stretch_until) < 0);
  *scl = pullups && !sim_driven_low(b->scl_bank, b->scl_pin) && !stretch;
  *sda = pullups && !sim_driven_low(b->sda_bank, b->sda_pin) && !(sim_answers(b) && b->sda_low);
}

static void sim_bus_update(struct sim_bus *b) {  // what the device makes of the wires' last change
  int scl, sda;
  sim_lines(b, &scl, &sda);
  if (sim_answers(b)) {
    if (b->scl && scl && b->sda && !sda) {  // start
      sim_command(b);
      b->phase = PH_ADDR, b->bit = 0, b->shift = 0, b->sda_low = 0;
    } else if (b->scl && scl && !b->sda && sda) {  // stop
      sim_command(b);
      b->phase = PH_IDLE, b->sda_low = 0;
    } else if (!b->scl && scl) {  // clock rises: bits are sampled
      if (b->phase == PH_ADDR || b->phase == PH_RX) {
        if (b->bit < 8) b->shift = (uint8_t)(b->shift << 1 | sda);
        b->bit++;
      } else if (b->phase == PH_TX) {
        if (b->bit == 8) b->master_ack = !sda;
        b->bit++;
      }
    } else if (b->scl && !scl) {  // clock falls: the device changes its output
      if (b->phase == PH_ADDR || b->phase == PH_RX) {
        if (b->bit == 8) {  // a byte is in: acknowledge it
          if (b->phase == PH_ADDR) {
            if (sim_addressed(b, b->shift >> 1)) b->addr = b->shift >> 1;
            else b->phase = PH_IDLE;
            b->rw = b->shift & 1;
            if (b->phase == PH_ADDR && b->rw) sim_answer(b);
          } else if (b->rxn < 16) {
            b->rx[b->rxn++] = b->shift;
          }
          if (b->phase != PH_IDLE) b->sda_low = 1;
        } else if (b->bit == 9) {  // the acknowledge is over
          b->sda_low = 0, b->bit = 0, b->shift = 0;
          if (b->phase == PH_ADDR) {
            if (b->rw) {
              b->phase = PH_TX;
              b->sda_low = !(b->tx[0] >> 7);
              if (sim.stretch_us && b == &sim.bus[B_TOUCH]) b->stretch_until = sim_now + sim_us((uint64_t)sim.stretch_us);
            } else {
              b->phase = PH_RX, b->rxn = 0;
            }
          }
        }
      } else if (b->phase == PH_TX) {
        if (b->bit >= 1 && b->bit <= 7) b->sda_low = !(b->tx[b->txi] >> (7 - b->bit) & 1);
        else if (b->bit == 8) b->sda_low = 0;  // the processor's turn to acknowledge
        else if (b->bit == 9) {
          b->bit = 0;
          if (b->master_ack && b->txi < 15) b->sda_low = !(b->tx[++b->txi] >> 7);
          else b->phase = PH_IDLE, b->sda_low = 0;
        }
      }
    }
  }
  sim_lines(b, &b->scl, &b->sda);
}

static void sim_update(void) {
  sim_now = read_cntvct();
  int on = (sim.pmic[1][0x6C] & 0xC0) && (sim.pmic[1][0x74] & 0xC0);
  if (on && !sim.on_since) sim.on_since = sim_now;
  if (!on) sim.on_since = 0, sim.up = 0;
  if (on && !sim.up && sim_now - sim.on_since > sim_us(100000)) {  // it takes 100 ms to start
    sim.up = 1, sim.bus[B_TOUCH].phase = PH_IDLE, sim.bus[B_TOUCH].sda_low = 0;
    sim_boot_event();
  }
  for (int i = 0; i < B_COUNT; i++) sim_bus_update(&sim.bus[i]);
}

static void sim_apm(void) {  // the mailbox rang: take one command, answer it
  if (sim.apm_dead) return;
  uint32_t *q = &sim.sram[(0x8200 - SIM_WIN) / 4];  // rx_rear, rx_front, tx_rear, tx_front (the APM's view)
  uint32_t *cmd = &sim.sram[(0x8300 - SIM_WIN) / 4 + q[0] * 4], *ans = &sim.sram[(0x8400 - SIM_WIN) / 4 + q[3] * 4];
  if (q[0] == q[1]) return;
  uint32_t page = cmd[0] >> 8 & 0xF, reg = cmd[0] & 0xFF, fn = cmd[1] & 0xFF;
  sim.apm_cmds++;
  ans[0] = cmd[0], ans[1] = ans[2] = ans[3] = 0;
  if (page > 1 || fn > 1) ans[1] = 1u << 24;  // not a chip page / function we know: an error
  else if (fn == 0) ans[1] = (uint32_t)sim.pmic[page][reg] << 8;
  else sim.pmic[page][reg] = (uint8_t)(cmd[1] >> 8);
  q[0] = (q[0] + 1) % 8;
  q[3] = (q[3] + 1) % 8;
  sim_update();  // a supply that came on starts the controller's clock
}

static uint32_t sim_reg(uint64_t a, uint32_t v, int write) {
  uint32_t r = 0;
  struct sim_bank *k = NULL;
  for (int i = 0; i < 3; i++)
    if (a >= sim.bank[i].base && a < sim.bank[i].base + 12) k = &sim.bank[i];
  if (k) {
    uint32_t *p = a == k->base ? &k->con : a == k->base + 4 ? &k->dat : &k->pud;
    if (write) *p = v;
    sim_update();
    r = *p;
    if (p == &k->dat)  // reading the pins: the wires' levels, not the latch
      for (int i = 0; i < B_COUNT; i++) {
        struct sim_bus *b = &sim.bus[i];
        if (b->scl_bank == k) r = (r & ~(1u << b->scl_pin)) | (uint32_t)b->scl << b->scl_pin;
        if (b->sda_bank == k) r = (r & ~(1u << b->sda_pin)) | (uint32_t)b->sda << b->sda_pin;
      }
  } else if (a == SIM_GPA1 + 4) {
    sim_update();
    r = 0xFE | !(sim.up && sim.evn);  // the interrupt line: low while events wait
  } else if (a == SIM_GPA0 + 4 || a == SIM_GPA2 + 4) {
    r = 0xFF;  // no key is down
  } else if (a >= SIM_SRAM + SIM_WIN && a < SIM_SRAM + SIM_WIN + sizeof sim.sram) {
    uint32_t *p = &sim.sram[(a - SIM_SRAM - SIM_WIN) / 4];
    if (write) *p = v;
    r = *p;
  } else if (a == SIM_MBOX + 0x08 && write) {
    if (v == (1u << 2) << 16) sim_apm();
  } else {  // plain memory
    uint32_t *p = a >= SIM_PIO && a < SIM_PIO + sizeof sim.pio ? &sim.pio[(a - SIM_PIO) / 4]
                : a >= SIM_PWM && a < SIM_PWM + sizeof sim.pwm ? &sim.pwm[(a - SIM_PWM) / 4]
                : a == SIM_PWM_GATE ? &sim.pwm_gate : a == SIM_PWM_QCH ? &sim.pwm_qch : NULL;
    if (p && write) *p = v;
    if (p) r = *p;
  }
  return r;
}

// A phone as the bootloader hands it over; touch supplies on or off.
static void sim_start(int supplies_on) {
  memset(&sim, 0, sizeof sim);
  sim.bank[0] = (struct sim_bank){SIM_GPP1, 0x00220000, 0x30, 0};  // the pins still belong to the I2C controllers
  sim.bank[1] = (struct sim_bank){SIM_GPM14, 0x2, 0x1, 0};
  sim.bank[2] = (struct sim_bank){SIM_GPM15, 0x2, 0x1, 0};
  sim.bus[B_TOUCH] = (struct sim_bus){&sim.bank[0], &sim.bank[0], 4, 5, 0x48};
  sim.bus[B_GAUGE] = (struct sim_bus){&sim.bank[1], &sim.bank[2], 0, 0, 0x36};
  sim.repsoc = 87 * 256 + 0x40;  // 87.25 %
  sim.vcell = 4000 * 64 / 5, sim.current = 0;  // 4.000 V, and no current: the phone runs from the cable
  // max77705_charger_shutdown: mode "run from the cable", 400 mA from it.
  // The rest as Android had it: 2.1 A into the battery, up to 4.35 V, locked.
  sim.chg[0xB3] = 0x60, sim.chg[0xB4] = 0x38, sim.chg[0xB7] = 0x04, sim.chg[0xB9] = 0xC0 | 2100 / 50;
  sim.chg[0xBB] = 0x93, sim.chg[0xBD] = 0x60, sim.chg[0xC0] = 0x0F, sim.chg[0xC3] = 0x60;
  sim.bc = 0x81;  // voltage on the cable, from a computer's port
  // The motor: its driver off and set to divider 128, its bias off.  The
  // timer's clock is switched by hand, and off; timer 1 was left running.
  sim.motor[0x02] = 0x0B, sim.motor[0x10] = 0x02;
  sim.pwm_gate = 1u << 20, sim.pwm[0] = 0x0101, sim.pwm[1] = 0x30, sim.pwm[2] = 0x0D0D;
  sim.pmic[0][0] = 0x12;
  sim.pmic[1][0x6C] = supplies_on ? 0xEC : 0x20;  // off, and set to other voltages
  sim.pmic[1][0x74] = supplies_on ? 0xF0 : 0x28;
  uint32_t *fw = sim.sram, *ch = &sim.sram[(0x8000 - SIM_WIN) / 4];
  fw[2] = 0x8000, fw[6] = 3;  // struct acpm_framework: ipc_channels, ipc_ap_max
  for (uint32_t i = 0; i < 3; i++) {  // struct ipc_channel, 18 words each; ours is id 2
    uint32_t *c = ch + i * 18;
    c[0] = i, c[3] = 1;                         // id, type: a queue
    c[4] = 0x8200, c[5] = 0x8204, c[6] = 0x8300;  // rx_rear, rx_front, rx_base
    c[10] = 0x8208, c[11] = 0x820C, c[12] = 0x8400;  // tx_rear, tx_front, tx_base
    c[13] = 8, c[14] = 16;                      // q_len, q_elem_size
  }
  if (supplies_on) sim.on_since = read_cntvct() - sim_us(1000000);  // the controller started long ago
  sim_update();
  s9_sim = sim_reg;
}

static long sim_ms_since(const struct timespec *t0) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

static void sim_touch(int id, int action, int x, int y) {  // a coordinate event as the controller reports it
  sim_push((const uint8_t[8]){(uint8_t)((id + 1) << 2 | action << 6), (uint8_t)(x >> 4), (uint8_t)(y >> 4),
                             (uint8_t)((x & 15) << 4 | (y & 15)), 10, 10, 30, 0});
}

static int sim_mouse(int64_t *x, int64_t *y, int64_t *buttons) {  // the last mouse state the UI queued
  struct ui_event e;
  int got = 0;
  while (ui_next_event(&e))
    if (e.kind == 2) *x = e.a, *y = e.b, *buttons = e.d, got = 1;
  return got;
}

static int64_t sim_wheel(void) {  // the mouse's wheel, as the UI last queued it
  static int64_t z;
  struct ui_event e;
  while (ui_next_event(&e))
    if (e.kind == 2) z = e.c;
  return z;
}

// As the tick would: look until the controller has nothing left (one look
// takes a few events, and stops early when they took long).
static void sim_poll(void) {
  for (int i = 0; i < 20; i++) {
    s9_ops.poll_input();
    if (!sim.evn) break;
  }
}

// The drivers start on the phone as prepared; from then on the slow simulated
// wires get the time they need here (see scenario 1).
static void sim_boot(void) {
  s9_devices_init();
  s9_i2c_budget_us = 200000;
}
// The battery's second round, which the tick begins at once: 13 looks, one
// transfer each.  (The third is 10 s away.)
static void bat_next_round(void) {
  for (int i = 0; i < 20; i++) s9_ops.poll_input();
}
// A phone whose charger has our settings and is in this state, its battery at mv.
static void sim_boot_charger(int state, unsigned mv) {
  sim_start(1);
  sim.chg[0xB7] = 0x15, sim.chg[0xB9] = 0xD0, sim.chg[0xC0] = 0x92, sim.chg[0xB4] = (uint8_t)(0x30 | state);
  sim.vcell = mv * 64 / 5;
  sim_boot();
}

#define MID_Y (PIC_Y + PIC_H / 2)  // the middle of TempleOS's picture, in panel rows

static int line_count(const char *s) {  // phoneui.c has 45 rows, 7 of them the kernel's own
  int n = 0;
  while (*s) n += *s++ == '\n';
  return n;
}

static int longest_line(const char *s) {  // the lock screen's list has room for 21 characters of each
  int best = 0;
  while (*s) {
    int n = (int)strcspn(s, "\n");
    if (n > best) best = n;
    s += n + (s[n] == '\n');
  }
  return best;
}

static void s9_test(void) {
  char text[1000];
  struct timespec t0;
  int64_t mx = -1, my = -1, mb = -1;

  // 1. The first real phone: supplies off, so the lines are low and nothing
  // answers.  The driver has to switch them on through the APM and go on.
  sim_start(0);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  s9_devices_init();
  long took = sim_ms_since(&t0);
  s9_ops.debug(text, sizeof text);
  printf("%s", text);
  CHECK(sim.pmic[1][0x6C] == 0xEC && sim.pmic[1][0x74] == 0xF0);  // 1.8 V and 3.0 V, on
  CHECK(sim.sense == 1 && sim.func[0] == 0x61 && sim.func[1] == 0x00 && sim.resets == 0);
  CHECK(!strncmp(text, "touch on\n", 9) && strstr(text, "max 1440 2960"));
  CHECK(took < 1500);
  CHECK(s9_ops.battery() == 87 && strstr(text, "bat 87 raw 5740"));  // the gauge was asked at the start
  CHECK(strstr(text, "\ngpm c22 p00 l11\n"));  // its pins as the bootloader left them; both lines high
  CHECK(longest_line(text) <= 21 && line_count(text) <= 41);
  // The charger, as Android left it: in the first round its settings are
  // unlocked, its watchdog is fed and the currents are set; it is still off.
  CHECK((sim.chg[0xBD] & 0x0C) == 0x0C && sim.kicks == 1 && sim.chg[0xB9] == (0xC0 | 800 / 50));
  CHECK(sim.chg[0xC0] == (0x80 | (475 / 25 - 1)) && sim.chg[0xBB] == 0x93 && sim.chg[0xB7] == 0x14);
  CHECK(strstr(text, "\nbat +0mA 4000mV\nwas 60 38 04 ea 93 60\n    0f 60 81\n") && !s9_ops.charging());
  while (ui_next_event(&(struct ui_event){0})) {
  }
  // The simulated wires are slow in QEMU (one transfer takes milliseconds
  // here, half of one on the phone): give them time where time is not the test.
  s9_i2c_budget_us = 200000;
  // A finger in the middle of TempleOS's picture, which is the panel's top.
  sim.repsoc = 42 * 256 + 200;  // and the battery is at 42.8 % by the time of the first look
  sim_touch(0, 1, 720, MID_Y);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mx == 320 && my == 240 && mb == 2);
  CHECK(s9_ops.battery() == 43);
  // The rest of that round finds the currents set, and switches the charger on.
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x15 && (sim.chg[0xB4] & 0xF) == 1 && sim.kicks == 2 && sim.chg_writes == 4);
  s9_ops.debug(text, sizeof text);
  CHECK(strstr(text, "\nchg 60 38 14 d0 93 6c\n    92 60 81 w4 f0\n"));
  // It slides to the picture's last row (2.25 panel pixels are one of TempleOS's),
  // and on down over the keyboard: still the mouse, held at the picture's edge.
  sim_touch(0, 2, 1350, PIC_Y + PIC_H - 1);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mx == 600 && my == 479 && mb == 2 && sim.evn == 0);
  sim_touch(0, 2, 9, KB_Y + 500);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mx == 4 && my == 479 && mb == 2);
  sim_touch(0, 3, 9, KB_Y + 500);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mb == 0);
  // A finger on the keyboard is a key: the "a" (first column, fifth row) is
  // scan code 0x1E down, then up; F12, the last of the twelve on top, 0x58.
  struct ui_event ev;
  sim_touch(0, 1, 70, KB_Y + 4 * (KB_H / 8) + 60);
  sim_touch(0, 3, 70, KB_Y + 4 * (KB_H / 8) + 60);
  sim_poll();
  CHECK(ui_next_event(&ev) && ev.kind == 1 && (ev.a & 0x1FF) == 0x1E);
  CHECK(ui_next_event(&ev) && ev.kind == 1 && (ev.a & 0x1FF) == 0x11E && !ui_next_event(&ev));
  sim_touch(0, 1, 1380, KB_Y + 60);
  sim_touch(0, 3, 1380, KB_Y + 60);
  sim_poll();
  CHECK(ui_next_event(&ev) && ev.kind == 1 && (ev.a & 0x1FF) == 0x58);
  CHECK(ui_next_event(&ev) && ev.kind == 1 && (ev.a & 0x1FF) == 0x158 && !ui_next_event(&ev));
  // Just above the keyboard, under the mouse's controls, a finger does nothing.
  sim_touch(0, 1, 700, KB_Y - 12);
  sim_touch(0, 3, 700, KB_Y - 12);
  sim_poll();
  CHECK(!ui_next_event(&ev));
  // The joystick (its middle at 1144, 1568): pushed all the way right, the
  // pointer (at 4, 479) goes right some 450 pixels a second; then up.
  sim_touch(1, 1, 1144, 1568);
  sim_touch(1, 2, 1144 + 200, 1568);
  sim_poll();
  nanosleep(&(struct timespec){0, 300 * 1000000}, 0);
  CHECK(sim_mouse(&mx, &my, &mb) && mx > 70 && mx < 250 && my == 479 && mb == 0);
  sim_touch(1, 2, 1144, 1568 - 200);
  sim_poll();
  nanosleep(&(struct timespec){0, 100 * 1000000}, 0);  // half a second's worth of ticks, from the time it took
  int64_t mx1 = mx;
  CHECK(sim_mouse(&mx, &my, &mb) && my < 479 && mx - mx1 < 10);
  sim_touch(1, 3, 1144, 1568 - 200);
  sim_poll();
  nanosleep(&(struct timespec){0, 50 * 1000000}, 0);
  sim_mouse(&mx, &my, &mb);
  nanosleep(&(struct timespec){0, 100 * 1000000}, 0);
  CHECK(!ui_next_event(&ev));  // let go: it stops
  // L-Click is the left button where the pointer is, R-Click the right one (TempleOS: 2 and 1).
  int64_t x0 = mx, y0 = my;
  sim_touch(2, 1, 400, 1300);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mx == x0 && my == y0 && mb == 2);
  sim_touch(2, 3, 400, 1300);
  sim_touch(3, 1, 400, 1800);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mb == 1);
  sim_touch(3, 3, 400, 1800);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mb == 0 && mx == x0 && my == y0);
  // Next to them the wheel: Scroll Up turns it a step towards the start (z
  // down), at once, and on and on while it is held; let go, it stops.
  sim_touch(2, 1, 728, 1300);
  sim_poll();
  CHECK(sim_wheel() == -1);
  nanosleep(&(struct timespec){0, 700 * 1000000}, 0);  // 400 ms, then a step every 50
  int64_t z = sim_wheel();
  CHECK(z <= -3 && z >= -10);
  sim_touch(2, 3, 728, 1300);
  sim_poll();
  z = sim_wheel();
  nanosleep(&(struct timespec){0, 200 * 1000000}, 0);
  CHECK(!ui_next_event(&ev));
  sim_touch(3, 1, 728, 1800);  // a tap on Scroll Down: one step back
  sim_touch(3, 3, 728, 1800);
  sim_poll();
  CHECK(sim_wheel() == z + 1);

  // 2. A controller that holds the clock low for a while before each answer.
  sim.stretch_us = 300;
  sim_touch(1, 1, 720, MID_Y);
  sim_touch(1, 3, 720, MID_Y);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mx == 320 && my == 240 && mb == 0 && sim.evn == 0);
  sim.stretch_us = 0;

  // 3. It hangs with the clock held low.  A look at it must stay short, and
  // after ten failures the driver only tries once a second.
  sim_touch(2, 1, 100, 600);  // a finger is down when it happens
  sim_poll();
  sim.hang = 1;
  s9_i2c_budget_us = 5000;  // as on the phone
  sim_touch(2, 2, 110, 610);  // and its interrupt line says there is more
  long worst = 0;
  for (int i = 0; i < 30; i++) {
    clock_gettime(CLOCK_MONOTONIC, &t0);
    s9_ops.poll_input();
    long ms = sim_ms_since(&t0);
    if (ms > worst) worst = ms;
    nanosleep(&(struct timespec){0, 12 * 1000000}, 0);
  }
  CHECK(worst <= 30);  // 5 ms is the driver's limit; QEMU on a busy PC adds its own
  s9_ops.debug(text, sizeof text);
  CHECK(!strncmp(text, "touch LOST\n", 11));
  CHECK(sim_mouse(&mx, &my, &mb) && mb == 0);  // the finger was lifted for TempleOS
  sim.hang = 0;  // and it comes back
  s9_i2c_budget_us = 200000;
  nanosleep(&(struct timespec){1, 100 * 1000000}, 0);
  sim.evn = 0;
  sim_touch(0, 1, 720, MID_Y);
  sim_poll();
  CHECK(sim_mouse(&mx, &my, &mb) && mx == 320 && my == 240 && mb == 2);
  sim_touch(0, 3, 720, MID_Y);
  sim_poll();

  // 4. The bootloader left the supplies on: the power chip is not touched.
  // And this phone's fuel gauge does not answer: no number then, not a wrong one.
  sim_start(1);
  sim.no_gauge = 1;
  s9_devices_init();
  s9_ops.debug(text, sizeof text);
  CHECK(sim.apm_cmds == 0 && sim.sense == 1 && !strncmp(text, "touch on\n", 9));
  CHECK(s9_ops.battery() < 0 && sim.chg_writes == 0 && sim.kicks == 0);

  // 5. Nothing there at all: no supplies and a silent APM.  It must give up
  // soon and never look again.
  sim_start(0);
  sim.apm_dead = 1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  s9_devices_init();
  took = sim_ms_since(&t0);
  s9_ops.debug(text, sizeof text);
  printf("%s", text);
  CHECK(took < 1500 && !strncmp(text, "touch NO ANSWER\n", 16) && sim.pmic[1][0x6C] == 0x20);
  CHECK(s9_ops.battery() == 87 && longest_line(text) <= 21);  // the gauge is on wires of its own
  s9_i2c_budget_us = 200000;
  bat_next_round();  // the battery's is not the look that is timed here
  s9_i2c_budget_us = 5000;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int i = 0; i < 100; i++) s9_ops.poll_input();
  CHECK(sim_ms_since(&t0) <= 20);

  // 6. The gauge was cut off in the middle of an answer and still holds its
  // data line low: it is clocked until it lets go, then asked.
  sim_start(1);
  sim.bus[B_GAUGE].phase = PH_TX, sim.bus[B_GAUGE].bit = 2, sim.bus[B_GAUGE].sda_low = 1, sim.bus[B_GAUGE].sda = 0;
  s9_devices_init();
  s9_ops.debug(text, sizeof text);
  CHECK(s9_ops.battery() == 87 && strstr(text, "\ngpm c22 p00 l10\n"));

  // 7. The charger.  (Scenario 1 had it as Android leaves it, on a computer's
  // port.)  From a charger it may take more, and a voltage setting above the
  // battery's is brought down.  The gauge sees current flow into the battery.
  sim_start(1);
  sim.bc = 0x83, sim.chg[0xBB] = 0x9D, sim.current = 700 * 16 / 5;  // D+ and D- joined; 4.45 V; 700 mA
  sim_boot();
  s9_ops.debug(text, sizeof text);
  CHECK(sim.chg[0xC0] == (0x80 | (1500 / 25 - 1)) && sim.chg[0xBB] == 0x93 && sim.chg[0xB7] == 0x14);
  CHECK(s9_ops.charging() && strstr(text, "\nbat +700mA 4000mV\n"));
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x15 && (sim.chg[0xB4] & 0xF) == 1 && sim.chg_writes == 5);
  // A charger that has finished (4) is left so while the battery is full...
  sim_boot_charger(4, 4300);
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x15 && sim.chg_writes == 0 && sim.kicks == 2);
  // ...and started again once it is not: off in one round, on in the next.
  sim_boot_charger(4, 4200);
  CHECK(sim.chg[0xB7] == 0x14);
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x15 && (sim.chg[0xB4] & 0xF) == 1 && sim.chg_writes == 2);
  // The chip's own guard against heat (5) is not argued with.
  sim_boot_charger(5, 4200);
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x15 && sim.chg_writes == 0);
  // No cable, after a charger: the charger is left as it is, its watchdog
  // fed, but what the next cable may give goes back to a computer's share.
  sim_start(1);
  sim.chg[0xB3] = 0x00, sim.chg[0xC0] = 0xBB, sim.bc = 0x03;
  sim_boot();
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x04 && sim.chg[0xC0] == 0x92 && sim.chg_writes == 1 && sim.kicks == 2);

  // 8. Where the charger must stay as it is.  The phone is powering a USB
  // device (mode: boost and OTG).
  sim_start(1);
  sim.chg[0xB7] = 0x0E;
  sim_boot();
  bat_next_round();
  CHECK(sim.chg[0xB7] == 0x0E && sim.chg_writes == 0 && sim.kicks == 2);
  // Its settings stay locked, so the battery's current is not ours: never on.
  sim_start(1);
  sim.locked = 1;
  sim_boot();
  bat_next_round();
  CHECK(sim.chg[0xB9] == 0xEA && sim.chg[0xB7] == 0x14 && (sim.chg[0xB4] & 0xF) == 8);
  // It does not answer, though the gauge does: nothing is written.
  sim_start(1);
  sim.no_charger = 1;
  sim_boot();
  bat_next_round();
  s9_ops.debug(text, sizeof text);
  CHECK(s9_ops.battery() == 87 && sim.chg_writes == 0 && sim.kicks == 0 && strstr(text, " w0 f2\n"));

  // 9. Sound: TempleOS's notes on the vibration motor.  Starting up switches
  // the timer's clock on, stops timer 1 and has it count every tick, gives it
  // its pin, switches the motor's supply on and the driver's bias; the driver
  // stays off.
  enum { GPP3_CON = 0x60 / 4, GPP3_PUD = 0x68 / 4, GPG1_CON = 0xA0 / 4, GPG1_DAT = 0xA4 / 4, TCON = 2, TCNTB1 = 6, TCMPB1 = 7 };
  sim_start(1);
  sim_boot();
  s9_ops.debug(text, sizeof text);
  CHECK(sim.pwm_gate == 3u << 20 && sim.pwm_qch == 2 && sim.pwm[0] == 0x0100 && sim.pwm[1] == 0 && sim.pwm[TCON] == 0x0D);
  CHECK((sim.pio[GPP3_CON] & 0xFF) == 0x20 && (sim.pio[GPP3_PUD] & 0xFF) == 0x10);
  CHECK(sim.pio[GPG1_CON] == 1u << 28 && sim.pio[GPG1_DAT] == 0x80);
  CHECK(sim.motor[0x02] == 0x8B && sim.motor[0x10] == 0x02);
  CHECK(strstr(text, "\nvib 1 clk 01 pin 000\nmot 0b 02>02 00000 f0\n") && longest_line(text) <= 21);
  // A at 440 Hz: the timer at 64 times that with a duty of 85 %, the driver on with divider 64.
  s9_ops.sound(440);
  s9_ops.poll_input();
  CHECK(sim.pwm[TCNTB1] == 26000000 / (64 * 440) - 1 && sim.pwm[TCMPB1] == 923 - 784 - 1);
  CHECK(sim.pwm[TCON] == 0xD0D && sim.motor[0x10] == 0xC1);
  // 100 Hz has divider 256; 110 Hz too, which the chip need not be told.
  s9_ops.sound(100);
  s9_ops.poll_input();
  CHECK(sim.pwm[TCNTB1] == 26000000 / (256 * 100) - 1 && sim.motor[0x10] == 0xC3);
  sim.no_motor = 1;
  s9_ops.sound(110);
  s9_ops.poll_input();
  CHECK(sim.pwm[TCNTB1] == 922 && sim.pwm[TCON] == 0xD0D);
  // Silence while the chip does not answer: the motor is brought to a
  // standstill by the clock's duty of one half, and the clock keeps running
  // until the driver could be switched off.
  s9_ops.sound(0);
  s9_ops.poll_input();
  CHECK(sim.pwm[TCMPB1] == 923 - 461 - 1 && sim.pwm[TCON] == 0xD0D && sim.motor[0x10] == 0xC3);
  sim.no_motor = 0;
  s9_ops.poll_input();
  CHECK(sim.motor[0x10] == 0x03 && sim.pwm[TCON] == 0x40D);
  // The same at once, without a tick, when the kernel stops.
  s9_ops.sound(440);
  s9_ops.poll_input();
  s9_ops.sound(-1);
  CHECK(sim.motor[0x10] == 0x01 && sim.pwm[TCON] == 0x40D);
  // A chip whose motor driver does not answer: the timer and the pins are left alone.
  sim_start(1);
  sim.no_motor = 1;
  sim_boot();
  s9_ops.sound(440);
  bat_next_round();
  s9_ops.debug(text, sizeof text);
  CHECK(sim.pwm[TCON] == 0x0D0D && sim.pwm[TCNTB1] == 0 && sim.pio[GPG1_DAT] == 0 && strstr(text, "\nvib 0 clk 01 pin 000\n"));
  CHECK(sim.chg[0xB7] == 0x15);  // and the battery's rounds go on
  s9_sim = NULL;
}

int main(int argc, char **argv) {
  printf("selftest: argc=%d argv[0]=%s argv[1]=%s\n", argc, argv[0], argc > 1 ? argv[1] : "-");
  if (argc == 2 && !strcmp(argv[1], "abort")) abort();  // to look at the kernel's panic screen
  CHECK(argc == 2 && !strcmp(argv[1], "hello"));
  s9_test();

  // The boot screen's hymn, as Play() would time it at 170 quarter notes a
  // minute, two octaves down: D (146.8 Hz) for an eighth note (176 ms), 9/10
  // of it sounding, then E (164.8 Hz); 59 notes in 32 beats (11294 ms).
  int note, last = -1, sounded = 0;
  CHECK(hymn_at(0, &note) == 147 && note == 0 && hymn_at(150, &note) == 147 && hymn_at(170, &note) == 0);
  CHECK(hymn_at(200, &note) == 165 && note == 1);
  for (unsigned ms = 0; hymn_at(ms, &note) >= 0; ms++)  // every note sounds, one after the other
    if (hymn_at(ms, &note) && note != last) sounded += note == last + 1, last = note;
  CHECK(sounded == 59 && hymn_at(11293, &note) == 0 && hymn_at(11294, &note) < 0 && note == 59);

  char buf[128];
  snprintf(buf, sizeof buf, "%.3f %g %e", 3.14159, 1e-5, 12345.678);
  CHECK(!strcmp(buf, "3.142 1e-05 1.234568e+04"));
  CHECK(fabs(sin(1.0) - 0.8414709848) < 1e-9 && pow(2, 10) == 1024 && fabs(strtod("2.5e3", 0) - 2500) < 1e-9);
  CHECK(tls_var == 7);
  tls_var = 9;
  CHECK(tls_var == 9);

  char *p = malloc(100);
  strcpy(p, "hello");
  p = realloc(p, 1 << 20);
  CHECK(!strcmp(p, "hello"));
  free(p);
  char *big = malloc(64 << 20);
  CHECK(big != NULL);
  if (big) memset(big, 1, 64 << 20), free(big);
  void *m = mmap(0, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  CHECK(m != MAP_FAILED && ((char *)m)[12345] == 0);
  munmap(m, 1 << 20);

  int a[] = {5, 3, 9, 1, 7};
  qsort(a, 5, sizeof a[0], cmp);
  CHECK(a[0] == 1 && a[4] == 9);

  FILE *f = fopen("/T/test.txt", "w");
  CHECK(f != NULL);
  if (f) fprintf(f, "line %d\n", 42), fclose(f);
  f = fopen("/T/test.txt", "r");
  CHECK(f && fgets(buf, sizeof buf, f) && !strcmp(buf, "line 42\n"));
  if (f) fclose(f);
  struct stat st;
  CHECK(stat("/T/test.txt", &st) == 0 && st.st_size == 8 && S_ISREG(st.st_mode));
  CHECK(mkdir("/T/dir", 0755) == 0 && stat("/T/dir", &st) == 0 && S_ISDIR(st.st_mode));
  int rr = rename("/T/test.txt", "/T/dir/moved.txt");
  if (rr) perror("rename");
  CHECK(rr == 0);
  rr = access("/T/dir/moved.txt", F_OK);
  if (rr) perror("access");
  CHECK(rr == 0);
  CHECK(chdir("/T/dir") == 0 && getcwd(buf, sizeof buf) && !strcmp(buf, "/T/dir"));
  DIR *d = opendir(".");
  int seen = 0;
  struct dirent *e;
  while (d && (e = readdir(d)))
    if (!strcmp(e->d_name, "moved.txt")) seen = 1;
  if (d) closedir(d);
  CHECK(seen);
  rr = unlink("moved.txt");
  if (rr) perror("unlink");
  CHECK(rr == 0);
  CHECK(access("moved.txt", F_OK) != 0);
  f = fopen("/T/archive.txt", "r");  // put in the image by build.py
  CHECK(f && fgets(buf, sizeof buf, f) && !strcmp(buf, "from the image\n"));
  if (f) fclose(f);

  struct timespec t0, t1, req = {0, 20 * 1000000};
  clock_gettime(CLOCK_MONOTONIC, &t0);
  nanosleep(&req, 0);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
  CHECK(ms >= 19 && ms < 200);
  CHECK(time(0) > 1500000000);

  struct sigaction sa = {0};
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, 0);
  sigaction(SIGILL, &sa, 0);
  sigaction(SIGTRAP, &sa, 0);
  if (!sigsetjmp(jb, 1)) *(volatile int *)0x200000008ul = 1;  // unmapped
  CHECK(got_sig == SIGSEGV && fault_addr == 0x200000008ul);
  got_sig = 0;
  if (!sigsetjmp(jb, 1)) __asm__ volatile("udf #0");
  CHECK(got_sig == SIGILL);
  got_sig = 0;
  if (!sigsetjmp(jb, 1)) __asm__ volatile("brk #1");
  CHECK(got_sig == SIGTRAP);
  got_sig = 0;
  if (!sigsetjmp(jb, 1)) *(volatile int *)0x200000008ul = 1;  // and again: the mask was restored
  CHECK(got_sig == SIGSEGV);

  printf("selftest: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
