// phoneui.c - what makes TempleOS usable on a phone, done the way TempleOS
// would see hardware: the on-screen keyboard produces the same PS/2 scan codes
// a keyboard would, and the touchscreen produces mouse moves and clicks.  The
// power key locks the phone and wakes it to the lock screen, a swipe to the
// right unlocks it, the volume keys set the screen's brightness.  TempleOS
// itself is unchanged.
//
// Runs in the timer interrupt (100 Hz), so the keyboard still works when a
// HolyC program hangs: Ctrl+Alt+C breaks it, as on a PC.
//
// Layout, the phone upright:
//   Y 0..95       black
//   Y 96..1175    TempleOS, 640x480 at 2.25x
//   Y 1216..1919  the mouse: L-Click and R-Click, the wheel's up and down, a joystick
//   Y 1944..2959  the keyboard: F1..F12, then 10 columns x 7 rows of keys
// Locked, the lock screen covers all of it: TempleOS's logo in the middle, in
// front of God's words; while the phone starts, the boot screen does, with the
// logo at the top.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "font8x8.h"
#include "kernel.h"
#include "godwords.h"  // God/Vocab.DD, the words TempleOS's GodWord picks from, made into C by build.py
#include "logo.h"      // kernel/lockscreen.png, made into C by build.py

// ---- TempleOS scan codes (KernelA.HH SCf_*) ----
#define SCF_KEY_UP (1 << 8)
#define SCF_SHIFT (1 << 9)
#define SCF_CTRL (1 << 10)
#define SCF_ALT (1 << 11)
#define SCF_CAPS (1 << 12)
#define SCF_NO_SHIFT (1 << 30)
#define SC_SHIFT 0x2A
#define SC_CTRL 0x1D
#define SC_ALT 0x38

// ---- colors: TempleOS's palette indices ----
enum { BLACK, BLUE, GREEN, CYAN, RED, PURPLE, BROWN, LTGRAY, DKGRAY, LTBLUE, LTGREEN, LTCYAN, LTRED, LTPURPLE, YELLOW, WHITE };
#define C(i) palette_rgb(i)

// ---- the keys ----
enum { K_KEY, K_SHIFT, K_CTRL, K_ALT, K_FN, K_PAD };
struct key {
  int col, row, w;  // 8 rows: F1..F12 on the first, 12 columns; 10 columns on the others
  const char *label, *shifted;
  int sc, fn_sc, kind;  // fn_sc: with Fn, the arrows are Home, PgDn, PgUp, End
};
#define ROWS 8
#define KH (KB_H / ROWS)  // 127 px
static int row_cols(int row) { return row ? 10 : 12; }
#define COL_W (FB_W / 2)  // the lock screen and the power menu have two columns

static const struct key keys[] = {
    {0, 0, 1, "F1", 0, 0x3B, 0, K_KEY}, {1, 0, 1, "F2", 0, 0x3C, 0, K_KEY}, {2, 0, 1, "F3", 0, 0x3D, 0, K_KEY},
    {3, 0, 1, "F4", 0, 0x3E, 0, K_KEY}, {4, 0, 1, "F5", 0, 0x3F, 0, K_KEY}, {5, 0, 1, "F6", 0, 0x40, 0, K_KEY},
    {6, 0, 1, "F7", 0, 0x41, 0, K_KEY}, {7, 0, 1, "F8", 0, 0x42, 0, K_KEY}, {8, 0, 1, "F9", 0, 0x43, 0, K_KEY},
    {9, 0, 1, "F10", 0, 0x44, 0, K_KEY}, {10, 0, 1, "F11", 0, 0x57, 0, K_KEY}, {11, 0, 1, "F12", 0, 0x58, 0, K_KEY},
    {0, 1, 1, "Esc", 0, 0x01, 0, K_KEY}, {1, 1, 1, "Tab", 0, 0x0F, 0, K_KEY},
    {2, 1, 1, "`", "~", 0x29, 0, K_KEY}, {3, 1, 1, "[", "{", 0x1A, 0, K_KEY},
    {4, 1, 1, "]", "}", 0x1B, 0, K_KEY}, {5, 1, 1, "\\", "|", 0x2B, 0, K_KEY},
    {6, 1, 1, "'", "\"", 0x28, 0, K_KEY}, {7, 1, 1, "-", "_", 0x0C, 0, K_KEY},
    {8, 1, 1, "=", "+", 0x0D, 0, K_KEY}, {9, 1, 1, "Bksp", 0, 0x0E, 0, K_KEY},
    {0, 2, 1, "1", "!", 0x02, 0, K_KEY}, {1, 2, 1, "2", "@", 0x03, 0, K_KEY},
    {2, 2, 1, "3", "#", 0x04, 0, K_KEY}, {3, 2, 1, "4", "$", 0x05, 0, K_KEY},
    {4, 2, 1, "5", "%", 0x06, 0, K_KEY}, {5, 2, 1, "6", "^", 0x07, 0, K_KEY},
    {6, 2, 1, "7", "&", 0x08, 0, K_KEY}, {7, 2, 1, "8", "*", 0x09, 0, K_KEY},
    {8, 2, 1, "9", "(", 0x0A, 0, K_KEY}, {9, 2, 1, "0", ")", 0x0B, 0, K_KEY},
    {0, 3, 1, "q", "Q", 0x10, 0, K_KEY}, {1, 3, 1, "w", "W", 0x11, 0, K_KEY},
    {2, 3, 1, "e", "E", 0x12, 0, K_KEY}, {3, 3, 1, "r", "R", 0x13, 0, K_KEY},
    {4, 3, 1, "t", "T", 0x14, 0, K_KEY}, {5, 3, 1, "y", "Y", 0x15, 0, K_KEY},
    {6, 3, 1, "u", "U", 0x16, 0, K_KEY}, {7, 3, 1, "i", "I", 0x17, 0, K_KEY},
    {8, 3, 1, "o", "O", 0x18, 0, K_KEY}, {9, 3, 1, "p", "P", 0x19, 0, K_KEY},
    {0, 4, 1, "a", "A", 0x1E, 0, K_KEY}, {1, 4, 1, "s", "S", 0x1F, 0, K_KEY},
    {2, 4, 1, "d", "D", 0x20, 0, K_KEY}, {3, 4, 1, "f", "F", 0x21, 0, K_KEY},
    {4, 4, 1, "g", "G", 0x22, 0, K_KEY}, {5, 4, 1, "h", "H", 0x23, 0, K_KEY},
    {6, 4, 1, "j", "J", 0x24, 0, K_KEY}, {7, 4, 1, "k", "K", 0x25, 0, K_KEY},
    {8, 4, 1, "l", "L", 0x26, 0, K_KEY}, {9, 4, 1, ";", ":", 0x27, 0, K_KEY},
    {0, 5, 1, "z", "Z", 0x2C, 0, K_KEY}, {1, 5, 1, "x", "X", 0x2D, 0, K_KEY},
    {2, 5, 1, "c", "C", 0x2E, 0, K_KEY}, {3, 5, 1, "v", "V", 0x2F, 0, K_KEY},
    {4, 5, 1, "b", "B", 0x30, 0, K_KEY}, {5, 5, 1, "n", "N", 0x31, 0, K_KEY},
    {6, 5, 1, "m", "M", 0x32, 0, K_KEY}, {7, 5, 1, ",", "<", 0x33, 0, K_KEY},
    {8, 5, 1, ".", ">", 0x34, 0, K_KEY}, {9, 5, 1, "/", "?", 0x35, 0, K_KEY},
    {0, 6, 2, "Shift", 0, SC_SHIFT, 0, K_SHIFT}, {2, 6, 1, "Ctrl", 0, SC_CTRL, 0, K_CTRL},
    {3, 6, 1, "Alt", 0, SC_ALT, 0, K_ALT}, {4, 6, 4, "Space", 0, 0x39, 0, K_KEY},
    {8, 6, 2, "Enter", 0, 0x1C, 0, K_KEY},
    {0, 7, 1, "Fn", 0, 0, 0, K_FN}, {1, 7, 1, "PgUp", 0, 0x49, 0, K_KEY}, {2, 7, 1, "PgDn", 0, 0x51, 0, K_KEY},
    {3, 7, 1, "Pad", 0, 0, 0, K_PAD}, {4, 7, 1, "Ins", 0, 0x52, 0, K_KEY}, {5, 7, 1, "Del", 0, 0x53, 0, K_KEY},
    {6, 7, 1, "\x1b", 0, 0x4B, 0x47, K_KEY}, {7, 7, 1, "\x19", 0, 0x50, 0x51, K_KEY},
    {8, 7, 1, "\x18", 0, 0x48, 0x49, K_KEY}, {9, 7, 1, "\x1a", 0, 0x4D, 0x4F, K_KEY},
};
#define NKEYS (int)(sizeof keys / sizeof keys[0])

// The TempleOS font has no arrows in 0x18..0x1B; these are drawn in its style.
static const uint64_t arrows[4] = {  // byte r is row r, bit c is column c (TempleOS's font layout)
    0x00181818187E3C18ul,  // up    (0x18)
    0x00183C7E18181818ul,  // down  (0x19)
    0x0010307F7F301000ul,  // right (0x1A)
    0x00080CFEFE0C0800ul,  // left  (0x1B)
};

// ---- state ----
static int shift, ctrl, alt, fn;  // 0 off, 1 one shot, 2 locked
static uint64_t last_mod_tap[4];
static int touchpad;
static int locked, power_menu;
static int touch_seen, show_details;  // the lock screen's small print: see draw_details
static uint64_t details_at;
static int pressed[NKEYS];
static int repeat_key = -1;
static uint64_t repeat_at;
static unsigned last_buttons;
static uint64_t power_down_at, last_input;
static int ms_x = 320, ms_y = 240, ms_z, ms_btn;  // ms_btn: MS_L | MS_R
#define MS_L 2
#define MS_R 1
static int pc_shift, pc_ctrl, pc_alt;  // a real keyboard (QEMU)

#define AUTO_LOCK_SECONDS 120

struct finger {
  int active, zone, key;  // zone: 1 key, 2 picture, 3 lock swipe, 4 menu, 5 joystick,
                          // 6 click button (key: 0 left, 1 right), 7 scroll button (key: 0 up, 1 down)
  int x0, y0, x, y;
  uint64_t t0;
  int moved, fx, fy;  // touchpad: fractional motion
};
static struct finger fingers[10];
static uint64_t last_tap_end;
static int dragging;

// ---- event queue (interrupt -> process) ----
#define QN 256
static struct ui_event q[QN];
static volatile unsigned qhead, qtail;
volatile uint64_t ui_last_delivery;
volatile int ui_events_pending;
static volatile int rescue;

static void push(int kind, int64_t a, int64_t b, int64_t c, int64_t d) {
  uint64_t fl = irq_save();
  if (kind == 2 && qhead != qtail) {  // coalesce mouse moves with the same buttons
    struct ui_event *l = &q[(qhead - 1) % QN];
    if (l->kind == 2 && l->d == d && l->c == c) {
      l->a = a, l->b = b;
      irq_restore(fl);
      return;
    }
  }
  if (qhead - qtail < QN) {
    q[qhead % QN] = (struct ui_event){kind, a, b, c, d};
    qhead++;
  }
  ui_events_pending = 1;
  irq_restore(fl);
}

int ui_next_event(struct ui_event *e) {
  uint64_t fl = irq_save();
  ui_last_delivery = jiffies;
  int r = 0;
  if (qtail != qhead) {
    *e = q[qtail % QN];
    qtail++;
    r = 1;
  }
  ui_events_pending = qtail != qhead;
  irq_restore(fl);
  return r;
}

// ---- drawing ----
static void draw_glyph(int x, int y, int scale, uint32_t fg, unsigned char ch) {
  uint64_t g = ch >= 0x18 && ch <= 0x1B ? arrows[ch == 0x18 ? 0 : ch == 0x19 ? 1 : ch == 0x1A ? 2 : 3]
                                        : sys_font_std[ch];
  for (int r = 0; r < 8; r++)
    for (int c = 0; c < 8; c++)
      if ((g >> (r * 8 + c)) & 1) screen_fill(x + c * scale, y + r * scale, scale, scale, fg);
}

static void draw_label(int x, int y, int w, int h, const char *s, uint32_t fg) {
  int n = (int)strlen(s), scale = n == 1 ? 6 : 3;  // a character large, a word small
  int tx = x + (w - n * 8 * scale) / 2, ty = y + (h - 8 * scale) / 2;
  for (int i = 0; i < n; i++) draw_glyph(tx + i * 8 * scale, ty, scale, fg, (unsigned char)s[i]);
}

static int mod_state(int kind) {
  return kind == K_SHIFT ? shift : kind == K_CTRL ? ctrl : kind == K_ALT ? alt : kind == K_FN ? fn
       : kind == K_PAD ? touchpad * 2 : 0;
}

static void draw_key(int i) {
  if (locked || power_menu) return;
  const struct key *k = &keys[i];
  int n = row_cols(k->row), x = k->col * FB_W / n, y = KB_Y + k->row * KH, w = k->w * FB_W / n, h = KH;
  int st = mod_state(k->kind);  // a modifier: 1 for the next key, 2 held on
  uint32_t face = pressed[i] ? C(BLUE) : st == 2 ? C(LTCYAN) : st == 1 ? C(CYAN) : C(BLACK);
  uint32_t ink = st == 2 && !pressed[i] ? C(BLACK) : C(WHITE);
  screen_fill(x, y, w, h, C(BLACK));
  screen_fill(x + 6, y + 6, w - 12, h - 12, C(BLUE));  // a 3 px border
  screen_fill(x + 9, y + 9, w - 18, h - 18, face);
  const char *label = k->label;
  if (fn && k->fn_sc)
    label = k->fn_sc == 0x47 ? "Home" : k->fn_sc == 0x4F ? "End" : k->fn_sc == 0x49 ? "PgUp" : "PgDn";
  else if (shift && k->shifted)
    label = k->shifted;
  draw_label(x + 9, y + 9, w - 18, h - 18, label, ink);
}

static void draw_text_center(int x0, int w, int y, int scale, uint32_t fg, const char *s) {
  int n = (int)strlen(s);
  for (int i = 0; i < n; i++) draw_glyph(x0 + (w - n * 8 * scale) / 2 + i * 8 * scale, y, scale, fg, (unsigned char)s[i]);
}

static int abs_diff(int a, int b) { return a > b ? a - b : b - a; }

// ---- the mouse's controls, between the picture and the keyboard ----
// On the left a left and a right mouse button, one above the other; next to
// them the mouse's wheel, a button for each way; on the right a joystick like
// the little rubber one in a laptop's keyboard: the further the finger is
// pushed from where it landed, the faster the pointer goes that way.
#define CTL_Y (PIC_Y + PIC_H + 40)    // 1216
#define CTL_H (KB_Y - 24 - CTL_Y)     // 704
#define BTN_X 24
#define BTN_W 560
#define SCR_X (BTN_X + BTN_W + 24)    // the wheel's buttons
#define SCR_W 240
#define JOY_X (SCR_X + SCR_W + (FB_W - SCR_X - SCR_W) / 2)  // its middle
#define JOY_Y (CTL_Y + CTL_H / 2)
#define JOY_BASE 260   // its ring's radius
#define JOY_KNOB 100   // the knob's
#define JOY_R 120      // how far the knob goes on each axis: the pointer's full speed
#define JOY_DEAD 12    // and how far a finger may wander before it moves at all
#define JOY_SPEED 450  // TempleOS pixels a second at full speed (calibration knob)
#define SCROLL_EVERY 50  // ms between the wheel's steps while a scroll button is held
static int btn_down[2], scroll_dir, joy_finger = -1, knob_x, knob_y, joy_fx, joy_fy;
static uint64_t joy_at, scroll_at;
static void mouse_send(void);

static void fill_circle(int cx, int cy, int r, uint32_t c) {
  for (int dy = 0, w = r; dy <= r; dy++) {
    while (w * w + dy * dy > r * r) w--;
    screen_fill(cx - w, cy - dy, 2 * w + 1, 1, c);
    if (dy) screen_fill(cx - w, cy + dy, 2 * w + 1, 1, c);
  }
}

static void draw_button(int x, int w, int i, int down, int scale, const char *label) {  // i: 0 the upper, 1 the lower
  if (locked || power_menu || !fb || screen_blank) return;
  int y = CTL_Y + i * (CTL_H / 2), h = CTL_H / 2 - 12;
  screen_fill(x, y, w, h, C(BLUE));  // as a key: a blue border, black, blue while pressed
  screen_fill(x + 9, y + 9, w - 18, h - 18, C(down ? BLUE : BLACK));
  draw_text_center(x, w, y + h / 2 - 4 * scale, scale, C(WHITE), label);
}
static void draw_click_button(int i) { draw_button(BTN_X, BTN_W, i, btn_down[i], 6, i ? "R-Click" : "L-Click"); }
static void draw_scroll_button(int i) { draw_button(SCR_X, SCR_W, i, scroll_dir == (i ? 1 : -1), 10, i ? "\x19" : "\x18"); }

static void draw_knob(int kx, int ky) {  // the knob moved: where it was goes black, then it is drawn where it is
  if (locked || power_menu || !fb || screen_blank) return;
  fill_circle(JOY_X + knob_x, JOY_Y + knob_y, JOY_KNOB, C(BLACK));
  knob_x = kx, knob_y = ky;
  fill_circle(JOY_X + kx, JOY_Y + ky, JOY_KNOB, C(WHITE));
}

static void draw_controls(void) {
  screen_fill(0, CTL_Y, FB_W, CTL_H, C(BLACK));
  for (int i = 0; i < 2; i++) draw_click_button(i), draw_scroll_button(i);
  fill_circle(JOY_X, JOY_Y, JOY_BASE, C(BLUE));
  fill_circle(JOY_X, JOY_Y, JOY_BASE - 9, C(BLACK));
  draw_knob(knob_x, knob_y);
}

static void click_button(int i, int down) {
  int bit = i ? MS_R : MS_L;
  btn_down[i] = down;
  ms_btn = down ? ms_btn | bit : ms_btn & ~bit;
  mouse_send();
  draw_click_button(i);
}

// The wheel: a step when a scroll button is pressed, then one every
// SCROLL_EVERY ms while it is held.  Up is towards the start: z goes down, as
// Aiwnios turns a PC's wheel into it (windows.c: z -= wheel.y).
static void scroll_step(void) {
  ms_z += scroll_dir;
  mouse_send();
  scroll_at = jiffies + SCROLL_EVERY;
}
static void scroll_button(int i, int down) {
  scroll_dir = down ? (i ? 1 : -1) : 0;
  if (down) scroll_step(), scroll_at = jiffies + 400;  // the first repeat waits, as a key's does
  draw_scroll_button(0), draw_scroll_button(1);
}

// One axis: the pointer's step for a finger d pixels from where it landed,
// after dt ms.  Slow near the middle, for small targets; frac keeps what is
// less than a pixel for the next time.
static int joy_axis(int d, int dt, int *frac) {
  int a = d < 0 ? -d : d, range = JOY_R - JOY_DEAD;
  a = a <= JOY_DEAD ? 0 : (a > JOY_R ? JOY_R : a) - JOY_DEAD;
  int v = (int)((int64_t)a * a * JOY_SPEED * 1024 / (range * range) * dt / 1000);  // in 1/1024 pixels
  *frac += d < 0 ? -v : v;
  int step = *frac / 1024;
  *frac -= step * 1024;
  return step;
}

static void joy_poll(void) {
  int dt = (int)(jiffies - joy_at);
  joy_at = jiffies;
  if (joy_finger < 0) {
    joy_fx = joy_fy = 0;
    return;
  }
  const struct finger *f = &fingers[joy_finger];
  int dx = f->x - f->x0, dy = f->y - f->y0;
  last_input = jiffies;
  dt = dt > 100 ? 100 : dt;
  int sx = joy_axis(dx, dt, &joy_fx), sy = joy_axis(dy, dt, &joy_fy);
  if (sx || sy) {
    ms_x = ms_x + sx < 0 ? 0 : ms_x + sx > 639 ? 639 : ms_x + sx;
    ms_y = ms_y + sy < 0 ? 0 : ms_y + sy > 479 ? 479 : ms_y + sy;
    mouse_send();
  }
  int kx = dx < -JOY_R ? -JOY_R : dx > JOY_R ? JOY_R : dx, ky = dy < -JOY_R ? -JOY_R : dy > JOY_R ? JOY_R : dy;
  if (abs_diff(kx, knob_x) > 3 || abs_diff(ky, knob_y) > 3) draw_knob(kx, ky);
}

static void draw_keyboard(void) {
  if (!fb || screen_blank) return;
  screen_fill(0, KB_Y, FB_W, KB_H, C(BLACK));
  for (int i = 0; i < NKEYS; i++) draw_key(i);
  draw_controls();
}

// ---- the boot screen's band ----
// At its top TempleOS's logo, kernel/lockscreen.png, in a band of sky that
// fades to black, animated: the sword sways, the gulls beat their wings
// (tools/lockanim.py makes the frames).  logo.h holds the first frame, a row a
// string, a pixel the hex digit of its TempleOS color, and the pixels that
// change for each next one.
#define BAND_H (4 * LOGO_H)  // where the band ends
#define LOGO_FPS 10
#define HEX(c) ((c) <= '9' ? (c) - '0' : (c) - 'a' + 10)
_Static_assert(4 * LOGO_W == FB_W && BAND_H < FB_H / 2, "the band is the panel's width, and its top");
static int logo_frame;
static uint64_t logo_shown_at;

// A picture in logo.h's rows of w hex digits ('.' where it is not), each of
// its pixels s x s panel pixels from (x0, y0): a run of one color at a time.
static void draw_picture(const char *rows, int w, int h, int x0, int y0, int s) {
  for (int y = 0; y < h; y++) {
    const char *r = rows + y * (w + 1);
    for (int x = 0, n; x < w; x += n) {
      for (n = 1; x + n < w && r[x + n] == r[x]; n++) {
      }
      if (r[x] != '.') screen_fill(x0 + s * x, y0 + s * y, s * n, s, C(HEX(r[x])));
    }
  }
}

static void draw_logo(void) {  // the first frame
  logo_frame = 0;
  draw_picture(&logo[0][0], LOGO_W, LOGO_H, 0, 0, 4);
}

static void logo_step(void) {  // on to the next frame
  if (!fb) return;
  for (uint32_t i = logo_at[logo_frame]; i < logo_at[logo_frame + 1]; i++) {
    uint32_t pos = logo_diff[i] >> 4;
    screen_fill(4 * (int)(pos % LOGO_W), 4 * (int)(pos / LOGO_W), 4, 4, C(logo_diff[i] & 15));
  }
  logo_frame = (logo_frame + 1) % LOGO_FRAMES;
}

// ---- the lock screen ----
// God's words fill it from top to bottom: picked at random from GodWord's
// vocabulary, two every tick (the screen is full in some three seconds), in
// TempleOS's bright colors.  Full, they start again at the top, each line
// cleared as the words reach it.  In front of them TempleOS's logo in its own
// colors (logo.h's lock_logo: kernel/lockscreen.png without its sky, each of
// its pixels LOCK_SCALE panel pixels across and down), its lettering in the
// middle of the panel.  Under the words the clock and the battery; a swipe to
// the right unlocks.
#define SWIPE 400                     // how far right a finger goes to unlock
#define LK_X (FB_W / 2 - LOCK_MID_X)  // the logo's top left: its lettering in the panel's middle
#define LK_Y (FB_H / 2 - LOCK_MID_Y)
#define INFO_Y (FB_H - 340)           // the clock, the battery, how to unlock
#define GW_TOP PIC_Y                  // the words: under the panel's rounded corners,
#define GW_LH (8 * TEXT_SCALE + 2)    // a line's height
#define GW_ROWS ((INFO_Y - 30 - GW_TOP) / GW_LH)  // down to the clock
#define GW_COLS (FB_W / (8 * TEXT_SCALE))
#define GW_PER_TICK 2
_Static_assert(LK_X >= 0 && LK_X + LOCK_W * LOCK_SCALE <= FB_W && LK_Y >= GW_TOP &&
               LK_Y + LOCK_H * LOCK_SCALE <= INFO_Y, "the logo is on the panel, over the words");
static int gw_col, gw_row;
static uint64_t gw_seed;

static int logo_in_front(int x, int y) {  // does the logo cover panel pixel (x, y)?
  if (x < LK_X || y < LK_Y) return 0;
  int lx = (x - LK_X) / LOCK_SCALE, ly = (y - LK_Y) / LOCK_SCALE;
  return lx < LOCK_W && ly < LOCK_H && lock_logo[ly][lx] != '.';
}

static void fill_behind_logo(int x, int y, int w, int h, uint32_t rgb) {  // screen_fill, but not over the logo
  if (x >= LK_X + LOCK_W * LOCK_SCALE || x + w <= LK_X || y >= LK_Y + LOCK_H * LOCK_SCALE || y + h <= LK_Y) {
    screen_fill(x, y, w, h, rgb);  // nowhere near it
    return;
  }
  for (int py = y; py < y + h; py++)
    for (int px = x, n; px < x + w; px += n + 1) {  // a run the logo leaves free, then a pixel it covers
      for (n = 0; px + n < x + w && !logo_in_front(px + n, py); n++) {
      }
      if (n) screen_fill(px, py, n, 1, rgb);
    }
}

static void godwords_step(void) {
  static const int colors[] = {LTGREEN, LTCYAN, LTRED, LTPURPLE, YELLOW, WHITE, LTBLUE};
  for (int k = 0; k < GW_PER_TICK; k++) {
    gw_seed ^= gw_seed << 13, gw_seed ^= gw_seed >> 7, gw_seed ^= gw_seed << 17;  // xorshift64
    const char *w = godwords + godword_at[gw_seed % GODWORDS];
    int n = (int)strlen(w);
    if (gw_col && gw_col + n > GW_COLS) gw_col = 0, gw_row = (gw_row + 1) % GW_ROWS;
    int y = GW_TOP + gw_row * GW_LH;
    if (!gw_col) fill_behind_logo(0, y, FB_W, GW_LH, C(BLACK));
    uint32_t fg = C(colors[(gw_seed >> 40) % 7]);
    for (int i = 0; i < n; i++) {  // as screen_text writes it, but behind the logo
      uint64_t g = sys_font_std[(unsigned char)w[i]];
      for (int b = 0; b < 64; b++)  // bit r * 8 + c of the glyph: its row r, column c
        fill_behind_logo((gw_col + i) * 8 * TEXT_SCALE + b % 8 * TEXT_SCALE, y + b / 8 * TEXT_SCALE, TEXT_SCALE,
                         TEXT_SCALE, g >> b & 1 ? fg : C(BLACK));
    }
    gw_col += n + 1;
  }
}

// What the kernel knows about the phone, in small print at the lock screen's
// top left, over the words, which stop while it is there: there until the
// touchscreen has been heard from, and whenever Volume Down asks for it.  A
// photo of it is the bug report for a phone where something does not work.
static int details_shown(void) { return show_details || !touch_seen; }
static void draw_details(void) {
  // 21 characters a line, at a size a photo still shows
  char t[1200];
  int n = snprintf(t, sizeof t, "up %lu s\nframes %lu\nsyscalls %lu\npc %lx\nsignals %lu last %u\nat %lx\nlook max %u us\n",
                   (unsigned long)(now_ns() / 1000000000ul), (unsigned long)kstats.frames,
                   (unsigned long)kstats.syscalls, (unsigned long)kstats.pc, (unsigned long)kstats.signals,
                   (unsigned)kstats.last_signal, (unsigned long)kstats.last_signal_pc, (unsigned)kstats.poll_max_us);
  if (plat->debug) plat->debug(t + n, sizeof t - (size_t)n);
  int y = 150;  // clear of the panel's rounded corner; 37 lines end above the logo's left side
  for (char *l = t; *l && y + 8 * TEXT_SCALE <= INFO_Y - 30;) {
    char *e = strchr(l, '\n'), row[22];
    if (e) *e = 0;
    snprintf(row, sizeof row, "%-21.21s", l);  // to the full width: covers what the line said before
    screen_text(8, y, TEXT_SCALE, C(WHITE), C(BLACK), row);
    y += 8 * TEXT_SCALE + 2;  // 7 lines, and what the platform lists
    if (!e) break;
    l = e + 1;
  }
}

static void draw_lock_screen(void) {
  const int y = INFO_Y, right = COL_W;
  screen_fill(0, 0, FB_W, FB_H, C(BLACK));
  draw_picture(&lock_logo[0][0], LOCK_W, LOCK_H, LK_X, LK_Y, LOCK_SCALE);
  int ly = y;
  if (plat->rtc) {  // a clock only where there is one: the phone's needs a PMIC driver
    uint64_t t = boot_unix_time + now_ns() / 1000000000ul;
    char hm[6];
    int hh = (int)(t / 3600 % 24), mm = (int)(t / 60 % 60);
    hm[0] = (char)('0' + hh / 10), hm[1] = (char)('0' + hh % 10), hm[2] = ':', hm[3] = (char)('0' + mm / 10),
    hm[4] = (char)('0' + mm % 10), hm[5] = 0;
    draw_text_center(0, COL_W, ly, 10, C(WHITE), hm);
    draw_text_center(0, COL_W, ly + 110, 3, C(LTCYAN), "UTC");
    ly += 170;
  }
  int bat = battery_percent();
  if (bat >= 0) {
    char s[24];
    snprintf(s, sizeof s, "Battery %d%%", bat);
    draw_text_center(0, COL_W, ly, 3, C(WHITE), s);
    if (battery_charging()) draw_text_center(0, COL_W, ly + 40, 3, C(LTGREEN), "charging");
  }
  draw_text_center(right, COL_W, y, 6, C(YELLOW), "\x1a\x1a\x1a");
  draw_text_center(right, COL_W, y + 100, 3, C(WHITE), "Swipe right");
  draw_text_center(right, COL_W, y + 150, 3, C(WHITE), "to unlock");
  gw_col = gw_row = 0, gw_seed = now_ns() | 1;  // the words start again at the top (Volume Down: the details instead)
  if (details_shown()) draw_details();
  details_at = jiffies;
}

// ---- the boot screen ----
// While the phone starts: the band with the logo at the top, its sword
// swaying and its gulls beating their wings, the kernel's own lines under it
// (a phone that gets no further shows how far it got), and Terry's hymn Risen
// on whatever the platform has for a speaker.  It stays until TempleOS has
// drawn its desktop and the hymn is over; a touch ends the hymn.
static int booting, hymn_hz, hymn_note = -1, hymn_over;
static uint64_t hymn_t0;  // when it began, in jiffies

// Risen, written as TempleOS's Play() writes music (ASnd.HC): a digit sets the
// octave, q e the length (a quarter or an eighth note), t makes it two thirds
// as long, A to G are notes.  Transcribed from the recording "RISEN: TempleOS
// Hymn": 8 bars of 4/4, the melody only, as TempleOS has one voice.
static const char hymn[] = "5eDEqFFetEEFqDeCqDeEetCGFeDEqFFqtEetFqDeCqDeEetCGF"
                           "eDCqDEe4AAet5EEFEDG4B5DCqFeDCqDEe4AAet5EEFEDG4B5DCqF";
#define HYMN_TEMPO 170   // quarter notes a minute: Play's music.tempo, 170/60 a second
#define HYMN_OCTAVES -2  // the phone's speaker is its vibration motor, loudest near 160 Hz: two octaves down

// What the hymn plays ms after it began: Hz, 0 between notes, -1 once it is
// over; and which note that is.  As Play() does it: each note sounds for 9/10
// of its length.
int hymn_at(unsigned ms, int *index) {
  static const int note_map[7] = {0, 2, 3, 5, 7, 8, 10};  // A..G from A, as music.note_map
  int octave = 4, len = 12;  // len: twelfths of a quarter note
  unsigned beat12 = 0;       // where the note begins, in the same twelfths
  *index = 0;
  for (const char *s = hymn; *s; s++) {
    if (*s >= '0' && *s <= '9') octave = *s - '0';
    else if (*s == 'q') len = 12;
    else if (*s == 'e') len = 6;
    else if (*s == 't') len = len * 2 / 3;
    else {
      int note = note_map[*s - 'A'], ona = note < 3 ? (octave + 1) * 12 + note : octave * 12 + note;  // Note2Ona
      unsigned t0 = beat12 * 5000u / HYMN_TEMPO, t1 = (beat12 + (unsigned)len) * 5000u / HYMN_TEMPO;  // ms
      if (ms < t1) return ms < t0 + (t1 - t0) * 9 / 10 ? (int)(440 * exp2((ona + 12 * HYMN_OCTAVES - 60) / 12.0) + 0.5) : 0;
      beat12 += (unsigned)len;
      ++*index;
    }
  }
  return -1;
}

static void sound_out(void);
static void hymn_end(const char *why) {
  hymn_over = 1, hymn_hz = 0;
  sound_out();
  kprintf("hymn: %d notes, %s\n", hymn_note + 1, why);
}

static void hymn_poll(void) {
  if (!booting || hymn_over) return;
  if (!hymn_t0) hymn_t0 = jiffies;
  int note, hz = hymn_at((unsigned)(jiffies - hymn_t0), &note);
  if (hz < 0) {
    hymn_end("to its end");
    return;
  }
  if (hz) hymn_note = note;  // the last one heard: counted by place, as a gap of 12 ms can fall between two looks
  if (hz == hymn_hz) return;
  hymn_hz = hz;
  sound_out();
}

static void draw_boot_screen(void) {
  draw_logo();
  screen_fill(0, BAND_H, FB_W, FB_H - BAND_H, C(BLACK));
  screen_redraw_all();  // the kernel's lines, while TempleOS has not drawn
}

// The power menu, where the keyboard is: tap an item, or step through them
// with Volume Down and choose with Volume Up.  (No Download: the user's choice;
// download mode is Volume Down + Bixby + Power from switched off.)
#define MENU_N 3
static const char *menu_items[MENU_N] = {"Power off", "Restart", "Cancel"};
static int menu_sel = MENU_N - 1;
static void draw_power_menu(void) {
  screen_fill(0, KB_Y, FB_W, KB_H, C(BLACK));
  for (int i = 0; i < MENU_N; i++) {  // two on the left, Cancel the whole right
    int x = i < 2 ? 0 : COL_W, y = KB_Y + (i < 2 ? i * (KB_H / 2) : 0) + 30;
    int h = (i < 2 ? KB_H / 2 : KB_H) - 60, sel = i == menu_sel;
    screen_fill(x + 30, y, COL_W - 60, h, C(i == MENU_N - 1 ? BLUE : RED));
    screen_fill(x + 39, y + 9, COL_W - 78, h - 18, C(sel ? YELLOW : BLACK));
    draw_text_center(x, COL_W, y + h / 2 - 12, 3, C(sel ? BLACK : WHITE), menu_items[i]);
  }
}

// What the phone shows besides TempleOS's picture: the keyboard, the lock screen or the power menu.
static void redraw_ui(void) {
  if (!fb || screen_blank) return;
  if (power_menu) draw_power_menu();
  else if (locked) draw_lock_screen();
  else if (booting) draw_boot_screen();
  else draw_keyboard();
}

// ---- keys -> scan codes ----
static int64_t flags(void) {
  int64_t f = 0;
  f |= (shift || pc_shift) ? SCF_SHIFT : SCF_NO_SHIFT;
  if (ctrl || pc_ctrl) f |= SCF_CTRL;
  if (alt || pc_alt) f |= SCF_ALT;
  return f;
}
static void send_sc(int sc, int up) {
  int64_t s = (int64_t)sc | flags() | (up ? SCF_KEY_UP : 0);
  push(1, s, 0, 0, 0);
  int ch = sc == 0x2E ? 'c' : sc == 0x2D ? 'x' : 0;
  if (!up && ch && (ctrl || pc_ctrl) && (alt || pc_alt)) rescue = 1;  // Ctrl+Alt+C / X
}

static void release_one_shots(void) {
  int changed = 0;
  if (shift == 1) shift = 0, send_sc(SC_SHIFT, 1), changed = 1;
  if (ctrl == 1) ctrl = 0, send_sc(SC_CTRL, 1), changed = 1;
  if (alt == 1) alt = 0, send_sc(SC_ALT, 1), changed = 1;
  if (fn == 1) fn = 0, changed = 1;
  if (changed) redraw_ui();
}

static void key_down(int i) {
  const struct key *k = &keys[i];
  last_input = jiffies;
  pressed[i] = 1;
  if (k->kind == K_KEY) {
    int sc = fn && k->fn_sc ? k->fn_sc : k->sc;
    send_sc(sc, 0);
    repeat_key = i;
    repeat_at = jiffies + 500;
    draw_key(i);
    return;
  }
  int *m = k->kind == K_SHIFT ? &shift : k->kind == K_CTRL ? &ctrl : k->kind == K_ALT ? &alt
         : k->kind == K_FN ? &fn : NULL;
  if (m) {
    int slot = k->kind - K_SHIFT;
    int was = *m;
    if (was == 0) *m = 1;  // one shot
    else if (was == 1 && jiffies - last_mod_tap[slot] < 400) *m = 2;  // double tap: locked
    else *m = 0;
    last_mod_tap[slot] = jiffies;
    if (k->sc) {
      if (*m && !was) send_sc(k->sc, 0);
      if (!*m && was) send_sc(k->sc, 1);
    }
  } else if (k->kind == K_PAD) {
    touchpad = !touchpad;
  }
  pressed[i] = 0;
  redraw_ui();
}

static void key_up(int i) {
  const struct key *k = &keys[i];
  if (!pressed[i]) return;
  pressed[i] = 0;
  if (repeat_key == i) repeat_key = -1;
  int sc = fn && k->fn_sc ? k->fn_sc : k->sc;
  send_sc(sc, 1);
  draw_key(i);
  release_one_shots();
}

static int key_at(int x, int y) {
  int row = (y - KB_Y) / KH, col = x * row_cols(row) / FB_W;
  for (int i = 0; i < NKEYS; i++)
    if (y >= KB_Y && keys[i].row == row && col >= keys[i].col && col < keys[i].col + keys[i].w) return i;
  return -1;
}

// ---- touch on the picture -> mouse ----
static void mouse_send(void) { push(2, ms_x, ms_y, ms_z, ms_btn); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void picture_touch(struct finger *f, int phase) {  // phase 0 down, 1 move, 2 up
  if (!touchpad) {  // direct: the finger is the mouse; above the picture it is on TempleOS's top line
    ms_x = clampi(PIC_TO_TOS(f->x), 0, 639);
    ms_y = clampi(PIC_TO_TOS(f->y - PIC_Y), 0, 479);
    if (phase == 0) ms_btn |= MS_L;
    if (phase == 2) ms_btn &= ~MS_L;
    mouse_send();
    return;
  }
  // touchpad: drag moves the pointer, tap clicks, tap-and-drag drags
  if (phase == 0) {
    f->fx = f->fy = 0;
    if (jiffies - last_tap_end < 300) {
      dragging = 1;
      ms_btn |= MS_L;
      mouse_send();
    }
    return;
  }
  if (phase == 1) {
    f->fx += f->x - f->x0;
    f->fy += f->y - f->y0;
    f->x0 = f->x, f->y0 = f->y;
    int dx = f->fx / 3, dy = f->fy / 3;  // the pointer goes three quarters of the finger's way
    f->fx -= dx * 3, f->fy -= dy * 3;
    if (dx || dy) {
      ms_x = clampi(ms_x + dx, 0, 639);
      ms_y = clampi(ms_y + dy, 0, 479);
      mouse_send();
    }
    return;
  }
  if (dragging) {
    dragging = 0;
    ms_btn &= ~MS_L;
    mouse_send();
  } else if (!f->moved && jiffies - f->t0 < 300) {
    ms_btn |= MS_L;
    mouse_send();
    ms_btn &= ~MS_L;
    mouse_send();
    last_tap_end = jiffies;
  }
}

// ---- sound, lock ----
// Snd(): the note TempleOS is playing (0 = silence) goes to what the platform
// has for a speaker.  A locked phone is silent.
static volatile double snd_hz;
static void sound_out(void) {  // the hymn while the phone starts, then TempleOS's
  if (plat->sound) plat->sound(locked ? 0 : booting && !hymn_over ? hymn_hz : snd_hz);
}

static void lock_now(void) {
  if (booting && !hymn_over) hymn_end("then the power key");
  booting = 0;
  console_area(PIC_Y, PIC_H);
  locked = 1, screen_covered = COVER_LOCK;
  power_menu = 0;
  for (int i = 0; i < NKEYS; i++)
    if (pressed[i]) key_up(i);
  for (int i = 0; i < 10; i++) fingers[i].active = 0;
  joy_finger = -1, btn_down[0] = btn_down[1] = scroll_dir = 0;
  if (ms_btn) ms_btn = 0, mouse_send();
  screen_blank = 1;
  if (fb) screen_fill(0, 0, FB_W, FB_H, 0x000000);
  if (plat->screen_power) plat->screen_power(0);
  sound_out();
}

static void wake(void) {  // to the lock screen, which covers TempleOS's picture
  if (plat->screen_power) plat->screen_power(1);
  screen_blank = 0;
  last_input = jiffies;
  redraw_ui();
}

static void unlock(void) {
  locked = 0, screen_covered = COVER_NONE;
  sound_out();
  last_input = jiffies;
  if (fb) screen_fill(0, 0, FB_W, FB_H, C(BLACK));  // the lock screen goes
  redraw_ui();
  screen_redraw_all();  // the picture again, even if HolyC is stuck
}

// The volume keys: the screen's brightness, in steps of a tenth of what the
// bootloader set the panel to (screen.c).
static int brightness = 100;
static void set_brightness(int b) {
  b = b < 10 ? 10 : b > 100 ? 100 : b;
  if (b == brightness) return;
  brightness = b;
  screen_brightness(b);
  redraw_ui();
  screen_redraw_all();
}


static void menu_choose(int item) {
  if (item == 0) power_off(0);
  if (item == 1) reboot(REBOOT_NORMAL);
  if (item == 2) power_menu = 0, redraw_ui();
}

// ---- inputs from the platform drivers ----
void ui_touch(int id, int down, int x, int y) {
  if (id < 0 || id >= 10) return;
  struct finger *f = &fingers[id];
  last_input = jiffies;
  if (down && !touch_seen) {
    touch_seen = 1;
    if (locked && !screen_blank) redraw_ui();  // the small print goes
  }
  if (screen_blank) return;  // touches with the screen off do nothing
  if (booting && !locked && !power_menu) {  // the boot screen: a touch ends the hymn
    if (down && !hymn_over) hymn_end("then a touch");
    return;
  }
  // On the lock screen a finger leaves a mark where the phone felt it: taps
  // that land elsewhere (a mirrored axis) show at once.
  if (down && locked && !power_menu) screen_fill(x - 9, y - 9, 18, 18, C(YELLOW));
  if (down && !f->active) {
    *f = (struct finger){1, 0, -1, x, y, x, y, jiffies, 0, 0, 0};
    if (power_menu) {
      f->zone = 4;
    } else if (locked) {
      f->zone = 3;
    } else if (y < PIC_Y + PIC_H + 30) {  // the picture, with a little room below its last row
      f->zone = 2;
      picture_touch(f, 0);
    } else if ((f->key = key_at(x, y)) >= 0) {
      f->zone = 1;
      key_down(f->key);
    } else if (y >= CTL_Y && y < CTL_Y + CTL_H && x < BTN_X + BTN_W) {
      f->zone = 6, f->key = y >= CTL_Y + CTL_H / 2;
      click_button(f->key, 1);
    } else if (y >= CTL_Y && y < CTL_Y + CTL_H && x < SCR_X + SCR_W) {
      f->zone = 7, f->key = y >= CTL_Y + CTL_H / 2;
      scroll_button(f->key, 1);
    } else if (y >= CTL_Y && y < CTL_Y + CTL_H && joy_finger < 0) {
      f->zone = 5, joy_finger = id, joy_at = jiffies;
    }  // around them: nothing
    return;
  }
  if (!f->active) return;
  if (down) {
    if (abs_diff(x, f->x0) > 30 || abs_diff(y, f->y0) > 30) f->moved = 1;
    f->x = x, f->y = y;
    if (f->zone == 2) picture_touch(f, 1);
    // Far enough to the right, and more across than down: unlocked.  Only a
    // swipe unlocks.
    if (f->zone == 3 && x - f->x0 > SWIPE && x - f->x0 > abs_diff(y, f->y0)) {
      f->zone = 0;  // the rest of this swipe is ignored, not typed on the keyboard
      unlock();
    }
    return;
  }
  f->active = 0;  // finger lifted
  if (f->zone == 1) key_up(f->key);
  if (f->zone == 2) picture_touch(f, 2);
  if (f->zone == 6) click_button(f->key, 0);
  if (f->zone == 7) scroll_button(f->key, 0);
  if (f->zone == 5) joy_finger = -1, draw_knob(0, 0);
  if (f->zone == 4 && !f->moved && f->y >= KB_Y)
    menu_choose(f->x >= COL_W ? 2 : f->y >= KB_Y + KB_H / 2);
}

void ui_buttons(unsigned down) {
  unsigned pressed_now = down & ~last_buttons, released = last_buttons & ~down;
  last_buttons = down;
  if (pressed_now) last_input = jiffies;
  if (pressed_now & BTN_POWER) power_down_at = jiffies;
  if (released & BTN_POWER) {
    if (power_down_at) {  // a short press: lock, or wake to the lock screen; it also closes the menu
      if (power_menu) power_menu = 0, redraw_ui();
      else if (screen_blank) wake();
      else lock_now();
    }
    power_down_at = 0;
  }
  // The power menu works without the touchscreen too; the lock screen opens
  // only to a swipe.
  if (power_menu && !screen_blank) {
    if (pressed_now & BTN_VOLDOWN) menu_sel = (menu_sel + 1) % MENU_N, redraw_ui();
    else if (pressed_now & BTN_VOLUP) menu_choose(menu_sel);
    return;
  }
  if (locked && !screen_blank) {
    if (pressed_now & BTN_VOLDOWN) show_details = !show_details, redraw_ui();
    return;
  }
  if (screen_blank || locked) return;
  if (pressed_now & BTN_VOLUP) set_brightness(brightness + 10);
  if (pressed_now & BTN_VOLDOWN) set_brightness(brightness - 10);
  if (pressed_now & BTN_BIXBY) touchpad = !touchpad, redraw_ui();
}

void ui_pc_key(int sc, int down) {  // QEMU: a real keyboard, for development
  last_input = jiffies;
  if (sc == SC_SHIFT || sc == 0x36) pc_shift = down;
  if (sc == SC_CTRL) pc_ctrl = down;
  if (sc == SC_ALT) pc_alt = down;
  send_sc(sc == 0x36 ? SC_SHIFT : sc, !down);
}

void ui_poll(void) {
  if (power_down_at && !screen_blank && jiffies - power_down_at > 1500) {  // long press: power menu
    power_down_at = 0;
    power_menu = 1, menu_sel = MENU_N - 1;
    redraw_ui();
  }
  if (repeat_key >= 0 && pressed[repeat_key] && jiffies >= repeat_at) {
    const struct key *k = &keys[repeat_key];
    send_sc(fn && k->fn_sc ? k->fn_sc : k->sc, 0);
    repeat_at = jiffies + 50;
  }
  joy_poll();
  if (scroll_dir && jiffies >= scroll_at) last_input = jiffies, scroll_step();
  if (!screen_blank && !locked && jiffies - last_input > AUTO_LOCK_SECONDS * 1000ul) lock_now();
  if (locked && !screen_blank && !power_menu) {
    int details = details_shown();  // kept up to date, and long enough for a photo
    if (jiffies - last_input > (details ? 120000u : 15000u)) lock_now();  // the lock screen times out
    else if (details && jiffies - details_at >= 500) details_at = jiffies, draw_details();
    else if (!details) godwords_step();
  }
  hymn_poll();
  if (booting && !screen_blank && !power_menu) {
    if (hymn_over && kstats.frames) {  // TempleOS has drawn and the hymn is over: on to TempleOS
      booting = 0;
      console_area(PIC_Y, PIC_H);
      unlock();
    } else if (jiffies - logo_shown_at >= 1000 / LOGO_FPS) {
      logo_shown_at = jiffies, logo_step();
    }
  }
  // Ctrl+Alt+C with HolyC stuck in a loop: nobody is taking events, so break in.
  if (rescue && ui_events_pending && jiffies - ui_last_delivery > 500) {
    rescue = 0;
    pending_interrupt = 1;
  }
  if (rescue && !ui_events_pending) rescue = 0;
}

void ui_init(void) {
  last_input = jiffies;
  if (fb && !(img_header.flags & IMG_NO_BOOT_SCREEN)) {
    booting = 1, screen_covered = COVER_BOOT;
    console_area(BAND_H + 24, FB_H - 100 - BAND_H - 24);  // under the band, clear of the panel's rounded corners
  }
  redraw_ui();  // the boot screen, or the keyboard under the kernel's lines
  mouse_send();  // the pointer starts in the middle, as on a PC
}

void ui_sound(double hz) {
  snd_hz = hz;
  if (hz > 0) last_input = jiffies;  // a tune keeps the phone from locking itself, as a touch does
  sound_out();
}
