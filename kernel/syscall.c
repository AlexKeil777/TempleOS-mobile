// syscall.c - the Linux system calls musl and Aiwnios make, and signals.
//
// There is one process with one thread.  Signals work as Linux delivers them,
// because Aiwnios turns SIGSEGV/SIGILL/SIGTRAP into TempleOS's debugger and
// SIGUSR1 into the Ctrl+Alt+C break: we build an rt_sigframe on the process
// stack and return into the handler; rt_sigreturn undoes it.
#include <errno.h>
#include <string.h>

#include "kernel.h"

// ---------------------------------------------------------------- signals
#define NSIG 65
#define SA_SIGINFO 4
#define SA_ONSTACK 0x08000000
#define SA_NODEFER 0x40000000
#define SA_RESETHAND 0x80000000
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGBUS 7
#define SIGFPE 8
#define SIGSEGV 11

struct ksigaction {
  uint64_t handler, flags, restorer, mask;
};
static struct ksigaction sigs[NSIG];
static uint64_t blocked;
static struct {
  uint64_t sp;
  int32_t flags, pad;
  uint64_t size;
} altstack = {0, 2 /* SS_DISABLE */, 0, 0};

struct ksiginfo {
  int32_t signo, err, code, pad;
  uint64_t addr;
  uint8_t rest[104];
};
struct ksigcontext {
  uint64_t fault_address;
  uint64_t regs[31];
  uint64_t sp, pc, pstate;
  uint8_t reserved[4096] __attribute__((aligned(16)));
};
struct kucontext {
  uint64_t flags, link;
  uint64_t ss_sp;
  int32_t ss_flags, pad;
  uint64_t ss_size;
  uint64_t sigmask;
  uint8_t unused[120];
  struct ksigcontext mc __attribute__((aligned(16)));
};
struct fpsimd_ctx {
  uint32_t magic, size, fpsr, fpcr;
  __uint128_t v[32];
};
struct rt_sigframe {
  struct ksiginfo info;
  struct kucontext uc;
  uint64_t fp, lr;  // frame record for backtraces
};
_Static_assert(__builtin_offsetof(struct kucontext, mc) == 176, "ucontext layout (Linux arm64)");
_Static_assert(__builtin_offsetof(struct ksigcontext, reserved) == 288, "sigcontext layout");
_Static_assert(sizeof(struct ksiginfo) == 128, "siginfo size");

static const char *signame(int s) {
  switch (s) {
    case SIGILL: return "illegal instruction";
    case SIGTRAP: return "breakpoint";
    case SIGABRT: return "abort";
    case SIGBUS: return "bus error";
    case SIGFPE: return "arithmetic exception";
    case SIGSEGV: return "segmentation fault";
  }
  return "signal";
}

int signal_deliver(struct frame *f, int sig, uint64_t addr, int code) {
  struct ksigaction *a = &sigs[sig];
  if (img_header.flags & IMG_TRACE)
    kprintf("[sig] %d at pc %lx lr %lx addr %lx sp %lx x28 %lx\n", sig, f->elr, f->x[30], addr, f->sp, f->x[28]);
  int fatal = sig == SIGILL || sig == SIGTRAP || sig == SIGBUS || sig == SIGFPE || sig == SIGSEGV;
  if (a->handler <= 1 || (fatal && (blocked >> (sig - 1) & 1))) {
    if (fatal || sig == SIGABRT) panic_frame(f, signame(sig));
    return 0;  // default action of the rest: ignore
  }
  kstats.signals++, kstats.last_signal = (uint32_t)sig, kstats.last_signal_pc = f->elr;
  uint64_t sp = f->sp;
  if ((a->flags & SA_ONSTACK) && !(altstack.flags & 2) && !(sp >= altstack.sp && sp < altstack.sp + altstack.size))
    sp = altstack.sp + altstack.size;
  sp = (sp - sizeof(struct rt_sigframe)) & ~15ul;
  if (!mm_valid(sp) || !mm_valid(sp + sizeof(struct rt_sigframe) - 1)) panic_frame(f, "no stack for a signal");
  struct rt_sigframe *fr = (struct rt_sigframe *)sp;
  memset(fr, 0, sizeof *fr);
  fr->info.signo = sig;
  fr->info.code = code;
  fr->info.addr = addr;
  fr->uc.ss_sp = altstack.sp;
  fr->uc.ss_flags = altstack.flags;
  fr->uc.ss_size = altstack.size;
  fr->uc.sigmask = blocked;
  fr->uc.mc.fault_address = addr;
  memcpy(fr->uc.mc.regs, f->x, sizeof f->x);
  fr->uc.mc.sp = f->sp;
  fr->uc.mc.pc = f->elr;
  fr->uc.mc.pstate = f->spsr;
  struct fpsimd_ctx *fp = (struct fpsimd_ctx *)fr->uc.mc.reserved;
  fp->magic = 0x46508001;
  fp->size = sizeof *fp;
  fp->fpsr = (uint32_t)f->fpsr;
  fp->fpcr = (uint32_t)f->fpcr;
  memcpy(fp->v, f->q, sizeof f->q);  // the terminating null record follows (zeroed)
  fr->fp = f->x[29];
  fr->lr = f->elr;
  blocked |= a->mask;
  if (!(a->flags & SA_NODEFER)) blocked |= 1ul << (sig - 1);
  f->x[0] = (uint64_t)sig;
  f->x[1] = (uint64_t)&fr->info;
  f->x[2] = (uint64_t)&fr->uc;
  f->x[29] = (uint64_t)&fr->fp;
  f->x[30] = a->restorer;
  f->sp = sp;
  f->elr = a->handler;
  f->spsr = (f->spsr & ~0x3c0ul & ~(1ul << 21)) | 0x4;  // EL1t, interrupts on, no single step
  if (a->flags & SA_RESETHAND) a->handler = 0;
  return 1;
}

long sys_rt_sigreturn(struct frame *f) {
  struct rt_sigframe *fr = (struct rt_sigframe *)f->sp;
  memcpy(f->x, fr->uc.mc.regs, sizeof f->x);
  f->sp = fr->uc.mc.sp;
  f->elr = fr->uc.mc.pc;
  f->spsr = (fr->uc.mc.pstate & 0xF0000000ul) | (fr->uc.mc.pstate & 0x3c0ul) | 0x4;  // flags, DAIF, EL1t
  struct fpsimd_ctx *fp = (struct fpsimd_ctx *)fr->uc.mc.reserved;
  if (fp->magic == 0x46508001) {
    f->fpsr = fp->fpsr;
    f->fpcr = fp->fpcr;
    memcpy(f->q, fp->v, sizeof f->q);
  }
  blocked = fr->uc.sigmask;
  return (long)f->x[0];
}

void fault_handler(struct frame *f) {
  uint32_t ec = (uint32_t)(f->esr >> 26), iss = (uint32_t)(f->esr & 0x1FFFFFF);
  int sig = SIGSEGV, code = 1;
  uint64_t addr = f->far;
  switch (ec) {
    case 0x00: sig = SIGILL, addr = f->elr; break;   // undefined instruction
    case 0x0E: sig = SIGILL, addr = f->elr; break;   // illegal execution state
    case 0x22: sig = SIGBUS, addr = f->elr; break;   // PC alignment
    case 0x26: sig = SIGBUS, addr = f->sp; break;    // SP alignment
    case 0x2C: sig = SIGFPE, addr = f->elr; break;   // trapped FP exception
    case 0x3C: sig = SIGTRAP, code = 1, addr = f->elr; break;  // BRK
    case 0x20: case 0x21: case 0x24: case 0x25:      // instruction / data abort
      if ((iss & 0x3F) == 0x21) sig = SIGBUS;        // alignment fault
      break;
    default: panic_frame(f, "unexpected exception");
  }
  signal_deliver(f, sig, addr, code);
}

// ---------------------------------------------------------------- misc
static uint64_t rng_state = 0x243F6A8885A308D3ul;
static uint64_t rng(void) {
  rng_state ^= read_cntvct();
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 7;
  rng_state ^= rng_state << 17;
  return rng_state;
}

_Noreturn static void process_exit(int code) {
  kprintf("process exited with status %d, %lu MB free\n", code, mm_free_bytes() >> 20);
  if (platform == PLAT_QEMU && (img_header.flags & IMG_EXPORT)) ramfs_export(NULL, "export.tar");
  power_off(code);
}

struct timespec_k {
  int64_t sec, nsec;
};

static long do_clock_gettime(int clk, struct timespec_k *ts) {
  uint64_t ns = now_ns();
  if (clk == 0 || clk == 5 || clk == 8) ns += boot_unix_time * 1000000000ul;  // REALTIME(_COARSE), REALTIME_ALARM
  ts->sec = (int64_t)(ns / 1000000000ul);
  ts->nsec = (int64_t)(ns % 1000000000ul);
  return 0;
}

static void sleep_ns(uint64_t ns) {
  uint64_t end = now_ns() + ns;
  irq_on();  // let the tick (and input polling) run while we wait
  idle_until(end, 0);
  irq_off();
}

static unsigned long syscalls_unknown[16];
void syscall_handler(struct frame *f) {
  long nr = (long)f->x[8], r = -ENOSYS;
  uint64_t a0 = f->x[0], a1 = f->x[1], a2 = f->x[2], a3 = f->x[3], a4 = f->x[4], a5 = f->x[5];
  int handled = 0;
  kstats.syscalls++;
  r = fs_syscall(f, nr, &handled);
  if (handled) goto done;
  r = 0;
  switch (nr) {
    case 93:   // exit
    case 94:   // exit_group
      process_exit((int)a0);
    case 96:   // set_tid_address
      r = 1;
      break;
    case 99:   // set_robust_list
    case 293:  // rseq
      r = -ENOSYS;
      break;
    case 98: {  // futex: there is only one thread, so nobody to wait for
      int op = (int)a1 & 0x7F;
      if (op == 0 || op == 9) {  // WAIT, WAIT_BITSET
        if (*(volatile int *)a0 != (int)a2) r = -EAGAIN;
        else if (a3) {
          struct timespec_k *ts = (void *)a3;
          sleep_ns((uint64_t)ts->sec * 1000000000ul + (uint64_t)ts->nsec);
          r = -ETIMEDOUT;
        } else
          r = 0;
      }
      break;
    }
    case 101: {  // nanosleep
      struct timespec_k *ts = (void *)a0;
      sleep_ns((uint64_t)ts->sec * 1000000000ul + (uint64_t)ts->nsec);
      break;
    }
    case 115: {  // clock_nanosleep(clk, flags, req, rem)
      struct timespec_k *ts = (void *)a2, now;
      uint64_t ns = (uint64_t)ts->sec * 1000000000ul + (uint64_t)ts->nsec;
      if (a1 & 1) {  // TIMER_ABSTIME
        do_clock_gettime((int)a0, &now);
        uint64_t n = (uint64_t)now.sec * 1000000000ul + (uint64_t)now.nsec;
        ns = ns > n ? ns - n : 0;
      }
      sleep_ns(ns);
      break;
    }
    case 113:  // clock_gettime
      r = do_clock_gettime((int)a0, (struct timespec_k *)a1);
      break;
    case 114:  // clock_getres
      if (a1) ((struct timespec_k *)a1)->sec = 0, ((struct timespec_k *)a1)->nsec = 1;
      break;
    case 169: {  // gettimeofday
      struct timespec_k ts;
      do_clock_gettime(0, &ts);
      if (a0) ((int64_t *)a0)[0] = ts.sec, ((int64_t *)a0)[1] = ts.nsec / 1000;
      break;
    }
    case 123:  // sched_getaffinity: one CPU
      memset((void *)a2, 0, a1);
      *(uint8_t *)a2 = 1;
      r = 8;
      break;
    case 124:  // sched_yield
      break;
    case 129: case 130: case 131: {  // kill, tkill, tgkill: only ever ourselves
      int sig = (int)(nr == 131 ? a2 : a1);
      f->x[0] = 0;  // the return value goes into the signal frame
      if (sig && !signal_deliver(f, sig, 0, -6 /* SI_TKILL */) && (sig == 9 || sig == 15))
        process_exit(128 + sig);
      return;
    }
    case 132:  // sigaltstack(ss, old)
      if (a1) memcpy((void *)a1, &altstack, sizeof altstack);
      if (a0) memcpy(&altstack, (void *)a0, sizeof altstack);
      break;
    case 134: {  // rt_sigaction(sig, act, old, size)
      if (a0 < 1 || a0 >= NSIG) { r = -EINVAL; break; }
      if (a2) memcpy((void *)a2, &sigs[a0], sizeof sigs[a0]);
      if (a1) memcpy(&sigs[a0], (void *)a1, sizeof sigs[a0]);
      break;
    }
    case 135: {  // rt_sigprocmask(how, set, old)
      uint64_t old = blocked;
      if (a1) {
        uint64_t s = *(uint64_t *)a1;
        if (a0 == 0) blocked |= s;
        else if (a0 == 1) blocked &= ~s;
        else blocked = s;
      }
      if (a2) *(uint64_t *)a2 = old;
      break;
    }
    case 139:  // rt_sigreturn
      sys_rt_sigreturn(f);
      return;  // registers are restored; x0 too
    case 160: {  // uname
      char *u = (char *)a0;
      memset(u, 0, 65 * 6);
      strcpy(u, "TempleOS");
      strcpy(u + 65, "galaxy-s9plus");
      strcpy(u + 130, "5.03");
      strcpy(u + 195, "#1");
      strcpy(u + 260, "aarch64");
      break;
    }
    case 163: case 261: {  // getrlimit, prlimit64(pid, res, new, old)
      int res = (int)(nr == 163 ? a0 : a1);
      uint64_t *old = (uint64_t *)(nr == 163 ? a1 : a3);
      if (old) {
        old[0] = old[1] = ~0ul;
        if (res == 7) old[0] = old[1] = 1024;               // NOFILE
        if (res == 3) old[0] = old[1] = 8ul << 20;          // STACK
      }
      break;
    }
    case 164: case 165: case 153:  // setrlimit, getrusage, times
      if (nr != 164 && a1) memset((void *)a1, 0, 144);
      break;
    case 166:  // umask
      r = 022;
      break;
    case 172: r = 1; break;  // getpid
    case 173: r = 0; break;  // getppid
    case 178: r = 1; break;  // gettid
    case 174: case 175: case 176: case 177: r = 0; break;  // uid/gid
    case 179: {  // sysinfo
      memset((void *)a0, 0, 112);
      ((uint64_t *)a0)[0] = (uint64_t)(now_ns() / 1000000000ul);
      ((uint64_t *)a0)[4] = 0x2C000000;  // totalram
      ((uint64_t *)a0)[5] = mm_free_bytes();
      ((uint32_t *)a0)[26] = 1;  // mem_unit
      break;
    }
    case 214: r = sys_brk(a0); break;
    case 215: r = sys_munmap(a0, a1); break;
    case 216: r = sys_mremap(a0, a1, a2, (int)a3, a4); break;
    case 222: r = sys_mmap(a0, a1, (int)a2, (int)a3, (int)a4, (long)a5); break;
    case 226: case 233: r = 0; break;  // mprotect, madvise: everything is RWX at EL1
    case 227: r = mm_valid(a0) ? 0 : -ENOMEM; break;  // msync: Aiwnios's IsValidPtr
    case 278: {  // getrandom
      for (uint64_t i = 0; i < a1; i += 8) {
        uint64_t v = rng();
        memcpy((uint8_t *)a0 + i, &v, a1 - i < 8 ? a1 - i : 8);
      }
      r = (long)a1;
      break;
    }
    default:
      if (syscalls_unknown[nr & 15] != (unsigned long)nr) {
        syscalls_unknown[nr & 15] = (unsigned long)nr;
        kprintf("unimplemented system call %ld\n", nr);
      }
      r = -ENOSYS;
  }
done:
  f->x[0] = (uint64_t)r;
}
