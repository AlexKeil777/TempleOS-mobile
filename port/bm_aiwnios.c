// bm_aiwnios.c - Aiwnios's platform layer for the phone.  It stands in for
// the upstream files that need an operating system (windows.c and sound.c on
// SDL2, multic.c on pthreads, dbg.c on ptrace, socket.c, tui.c) and keeps
// their interfaces, so the rest of Aiwnios compiles unchanged.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

#include "SDL.h"
#include "c/aiwn_asm.h"
#include "c/aiwn_except.h"
#include "c/aiwn_fs.h"
#include "c/aiwn_hash.h"
#include "c/aiwn_mem.h"
#include "c/aiwn_multic.h"
#include "kernel.h"

// ---------------------------------------------------------------- input
static void (*kb_cb)(int64_t, int64_t);
static void (*ms_cb)(int64_t, int64_t, int64_t, int64_t);

// Hand the queued touch, keyboard and button events to HolyC's KBCb and
// HMSSet4 (Keyboard.HC, Mouse.HC), the callbacks SDL called on a PC.
static void deliver_input(void) {
  struct ui_event e;
  while (ui_next_event(&e)) {
    SetWriteNP(1);
    if (e.kind == 1 && kb_cb) FFI_CALL_TOS_2(kb_cb, 0, e.a);
    if (e.kind == 2 && ms_cb) FFI_CALL_TOS_4(ms_cb, e.a, e.b, e.c, e.d);
  }
}

void SetKBCallback(void *f) { kb_cb = f; }
void SetMSCallback(void *f) { ms_cb = f; }
void SetCaptureMouse(int64_t on) { (void)on; }

// ---------------------------------------------------------------- screen
int64_t user_ev_num;
void DrawWindowNew(void) {}
void DeinitVideo(void) {}
void WaitForSDLQuit(void) {}
void LaunchSDL(void (*boot)(void *), void *data) { boot(data); }
void InputLoop(void *quit) {
  (void)quit;
  for (;;) idle_until(~0ul, 0);
}

// TempleOS hands over its 640x480 picture (one byte per pixel, a color
// index) every frame, from the window manager task.
void UpdateScreen(char *px, int64_t w, int64_t h, int64_t stride) {
  (void)w, (void)h;
  kstats.frames++;
  deliver_input();
  screen_present((const uint8_t *)px, (int)stride);
}

int64_t ScreenUpdateInProgress(int64_t *unused) {
  (void)unused;
  return 0;
}

void GrPaletteColorSet(int64_t i, uint64_t bgr48) {
  uint32_t b = (uint32_t)(bgr48 & 0xFFFF) * 255 / 0xFFFF, g = (uint32_t)(bgr48 >> 16 & 0xFFFF) * 255 / 0xFFFF,
           r = (uint32_t)(bgr48 >> 32 & 0xFFFF) * 255 / 0xFFFF;
  screen_set_palette((int)i, r << 16 | g << 8 | b);
}

// ---------------------------------------------------------------- sound
static double volume = 20;
void InitSound(void) {}
void DeinitSound(void) {}
void AiwniosSetVolume(double v) { volume = v > 100 ? 100 : v < 0 ? 0 : v; }
double AiwniosGetVolume(void) { return volume; }
void SndFreq(int64_t hz) {  // TempleOS's one square-wave voice
  ui_sound(volume > 0 ? (double)hz : 0);
}

// ---------------------------------------------------------------- the CPU
// One core.  HolyC finds its current task (Fs) and CPU (Gs) through x28,
// which no C code here may touch: build.py builds everything with the
// reserve_x28 CPU feature.
static void *fsgs[2];
CHashTable *glbl_table;
void __bootstrap_tls(void) { __asm__ volatile("mov x28, %0" ::"r"(fsgs)); }
void *GetHolyFsPtr(void) { return (void *)0; }
void *GetHolyGsPtr(void) { return (void *)8; }
void SetHolyFs(void *p) { fsgs[0] = p; }
void SetHolyGs(void *p) { fsgs[1] = p; }
void *GetHolyFs(void) { return fsgs[0]; }
void *GetHolyGs(void) { return fsgs[1]; }
int64_t mp_cnt(void) { return 1; }

void SpawnCore(void *fp, void *gs, int64_t core) {
  if (core) {
    fprintf(stderr, "SpawnCore(%ld): this port runs one core\n", (long)core);
    return;
  }
  // main.c starts Boot as core 0 and would then run SDL's event loop; here
  // Boot runs on this thread and never returns.
  __bootstrap_tls();
  InstallDbgSignalsForThread();
  Fs = calloc(sizeof *Fs, 1);
  VFsThrdInit();
  TaskInit(Fs, NULL, 0);
  SetHolyGs(gs);
  FFI_CALL_TOS_0(fp);
  __builtin_trap();
}

static volatile int no_sleep;
// "us" really: multic.c treats this argument as microseconds
void MPSleepHP(int64_t us) {
  if (no_sleep) {
    no_sleep = 0;
    return;
  }
  deliver_input();
  idle_until(now_ns() + (uint64_t)us * 1000ul, 1);  // wakes early for input
  deliver_input();
}
void MPAwake(int64_t core) {
  (void)core;
  no_sleep = 1;
}
void InteruptCore(int64_t core) {
  if (!core) pending_interrupt = 1;  // delivered as SIGUSR1 at the next tick
}
void MPSetProfilerInt(void *fp, int c, int64_t f) { (void)fp, (void)c, (void)f; }
void __ShutdownCore(int core) { (void)core; }

// ---------------------------------------------------------------- faults
// As dbg.c does on Linux: SIGSEGV/SIGBUS/SIGTRAP/SIGILL go to HolyC's
// AiwniosDbgCB (TempleOS's debugger), with the saved registers it expects.
static void unblock(int sig) {
  sigset_t s;
  sigemptyset(&s);
  sigaddset(&s, sig);
  sigprocmask(SIG_UNBLOCK, &s, NULL);
}

static void SigHandler(int sig, siginfo_t *info, void *ctx_) {
  (void)info;
  ucontext_t *uc = ctx_;
  mcontext_t *ctx = &uc->uc_mcontext;
  unblock(sig);
  if (sig == SIGFPE) AIWNIOS_throw(*(uint64_t *)"DivZero\0");
  // See swapctxAARCH64.s: x18..x30 (without x30), then sp and pc
  int64_t actx[32];
  memset(actx, 0, sizeof actx);
  for (int i = 18; i <= 30; i++)
    if (i - 18 != 12) actx[i - 18] = (int64_t)ctx->regs[i];
  actx[21] = (int64_t)ctx->sp;
  actx[22] = (int64_t)ctx->pc;
  CHashExport *exp = Fs ? (CHashExport *)HashFind("AiwniosDbgCB", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1) : NULL;
  if (exp) {
    FFI_CALL_TOS_2(exp->val, sig, (int64_t)actx);
  } else if (Fs && (exp = (CHashExport *)HashFind("Exit", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1))) {
    FFI_CALL_TOS_0(exp->val);
  } else {
    fprintf(stderr, "fault %d at pc %lx, address %lx, before HolyC could handle it\n", sig,
            (unsigned long)ctx->pc, (unsigned long)ctx->fault_address);
    abort();
  }
}

// Ctrl+Alt+C while HolyC is stuck: the kernel breaks in with SIGUSR1; give
// HolyC the keys (so it sees Ctrl+Alt+C) and run its InteruptRt, as
// multic.c does on Linux.
static void InteruptRt(int sig, siginfo_t *info, void *ctx_) {
  (void)info;
  ucontext_t *uc = ctx_;
  unblock(sig);
  deliver_input();
  pending_interrupt = 0;
  CHashExport *y = glbl_table ? (CHashExport *)HashFind("InteruptRt", glbl_table, HTT_EXPORT_SYS_SYM, 1) : NULL;
  if (y) FFI_CALL_TOS_2(y->val, (int64_t)uc->uc_mcontext.pc, (int64_t)uc->uc_mcontext.regs[29]);
}

void InstallDbgSignalsForThread(void) {
  struct sigaction sa = {0};
  sa.sa_flags = SA_SIGINFO;
  sa.sa_sigaction = SigHandler;
  int sigs[] = {SIGSEGV, SIGBUS, SIGTRAP, SIGILL, SIGFPE};
  for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);
  sa.sa_sigaction = InteruptRt;
  sigaction(SIGUSR1, &sa, 0);
}
void DebuggerBegin(void) {}
void DebuggerClientWatchThisTID(void) {}
// Upstream's ptrace debugger client is not implemented for AArch64 Linux either.
void DebuggerClientSetGreg(void *task, int64_t which, int64_t v) { (void)task, (void)which, (void)v; }
void DebuggerClientStart(void *task, void **regs) { (void)task, (void)regs; }
void DebuggerClientEnd(void *task, int64_t single_step) { (void)task, (void)single_step; }

// ---------------------------------------------------------------- no network, no terminal
int64_t NetPollForHangup(int64_t c, int64_t *v) { (void)c, (void)v; return -1; }
int64_t NetPollForWrite(int64_t c, int64_t *v) { (void)c, (void)v; return -1; }
int64_t NetPollForRead(int64_t c, int64_t *v) { (void)c, (void)v; return -1; }
int64_t NetWrite(int64_t s, char *d, int64_t l) { (void)s, (void)d, (void)l; return -1; }
int64_t NetRead(int64_t s, char *d, int64_t l) { (void)s, (void)d, (void)l; return -1; }
void NetClose(int64_t s) { (void)s; }
int64_t NetAccept(int64_t s, void **a) { (void)s, (void)a; return -1; }
void NetListen(int64_t s, int64_t m) { (void)s, (void)m; }
void NetBindIn(int64_t s, void *a) { (void)s, (void)a; }
void NetConnect(int64_t s, void *a) { (void)s, (void)a; }
int64_t NetSocketNew(int64_t v) { (void)v; return -1; }
void *NetAddrNew(char *h, int64_t p, int64_t v) { (void)h, (void)p, (void)v; return NULL; }
void NetAddrDel(void *a) { (void)a; }
int64_t NetUDPSendTo(int64_t s, char *b, int64_t l, void *t) { (void)s, (void)b, (void)l, (void)t; return -1; }
int64_t NetUDPRecvFrom(int64_t s, char *b, int64_t l, void **f) { (void)s, (void)b, (void)l, (void)f; return -1; }
int64_t NetUDPSocketNew(int64_t v) { (void)v; return -1; }
void *NetUDPAddrNew(char *h, int64_t p, int64_t v) { (void)h, (void)p, (void)v; return NULL; }
void NetUDPAddrDel(void *a) { (void)a; }
int64_t NetIP4ByHost(char *h) { (void)h; return 0; }
void AiwniosTUIEnable(void) {}
void TermSize(int64_t *w, int64_t *h) { *w = 80, *h = 60; }
char *ic_readline(const char *prompt) {
  (void)prompt;
  return NULL;
}

// ---------------------------------------------------------------- SDL leftovers
static char *clipboard;
int SDL_Init(uint32_t f) {
  (void)f;
  return 0;
}
void SDL_Quit(void) {}
void SDL_SetMainReady(void) {}
const char *SDL_GetError(void) { return ""; }
uint32_t SDL_GetTicks(void) { return (uint32_t)(now_ns() / 1000000); }
uint32_t SDL_RegisterEvents(int n) {
  (void)n;
  return 0x8000;
}
int SDL_PushEvent(void *e) {  // main.c's ExitAiwnios: the only event it sends
  if (((SDL_QuitEvent *)e)->type == SDL_QUIT) exit(0);
  return 0;
}
int SDL_HasClipboardText(void) { return clipboard && *clipboard; }
char *SDL_GetClipboardText(void) { return strdup(clipboard ? clipboard : ""); }
int SDL_SetClipboardText(const char *t) {
  free(clipboard);
  clipboard = strdup(t ? t : "");
  return 0;
}
void SDL_free(void *p) { free(p); }
int SDL_ShowSimpleMessageBox(uint32_t f, const char *title, const char *msg, void *w) {
  (void)f, (void)w;
  fprintf(stderr, "%s: %s\n", title, msg);
  return 0;
}
