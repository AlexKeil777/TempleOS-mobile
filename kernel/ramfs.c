// ramfs.c - the file system: a tree in RAM, filled from the ustar archive
// build.py appends to the image, behind the Linux file system calls.  Files
// from the archive stay where they are in the image until first written.
//
// Aiwnios keeps TempleOS's drives as host directories (fs.c), so this is what
// TempleOS's T: drive and its home directory live in.  Nothing survives a
// power cycle: the phone's flash has no driver.
#include <errno.h>
#include <string.h>

#include "kernel.h"

#define S_IFDIR 0040000
#define S_IFREG 0100000
#define AT_FDCWD -100
#define AT_REMOVEDIR 0x200
#define AT_EMPTY_PATH 0x1000
#define O_ACCMODE 3
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_DIRECTORY 040000

struct node {
  struct node *parent, *child, *next;
  uint8_t *data;
  uint64_t size, cap;  // cap 0: data points into the image
  int64_t mtime;
  uint32_t mode, ino;
  int dirty;
  char name[100];
};

struct ofile {
  struct node *n;
  uint64_t pos;
  int flags, used;
};

#define NFD 256
static struct ofile fds[NFD];
static struct node *root, *cwd;
static struct node *pool;
static uint64_t pool_left;
static uint32_t next_ino = 1;

static int64_t now_s(void) { return (int64_t)(boot_unix_time + now_ns() / 1000000000ul); }

static struct node *node_new(struct node *parent, const char *name, uint32_t mode) {
  if (!pool_left) {
    pool = page_alloc(256 * sizeof(struct node), 0);
    if (!pool) return NULL;
    pool_left = 256;
  }
  struct node *n = pool++;
  pool_left--;
  memset(n, 0, sizeof *n);
  strncpy(n->name, name, sizeof n->name - 1);
  n->mode = mode;
  n->ino = next_ino++;
  n->mtime = now_s();
  n->parent = parent ? parent : n;
  if (parent) {
    n->next = parent->child;
    parent->child = n;
  }
  return n;
}

static int is_dir(struct node *n) { return (n->mode & 0170000) == S_IFDIR; }

static struct node *child(struct node *d, const char *name, uint64_t len) {
  if (len == 1 && name[0] == '.') return d;
  if (len == 2 && name[0] == '.' && name[1] == '.') return d->parent;
  for (struct node *c = d->child; c; c = c->next)
    if (strlen(c->name) == len && !memcmp(c->name, name, len)) return c;
  for (struct node *c = d->child; c; c = c->next) {  // forgive case, as TempleOS does
    if (strlen(c->name) != len) continue;
    uint64_t i = 0;
    for (; i < len; i++) {
      char a = c->name[i], b = name[i];
      if (a >= 'a' && a <= 'z') a -= 32;
      if (b >= 'a' && b <= 'z') b -= 32;
      if (a != b) break;
    }
    if (i == len) return c;
  }
  return NULL;
}

// Walk path from base.  Returns the node or NULL; *parent and *last name the
// final component (for creating it).  -ENOENT/-ENOTDIR come back in *err.
static struct node *walk(struct node *base, const char *path, struct node **parent, const char **last,
                         uint64_t *last_len, int *err) {
  struct node *d = path[0] == '/' ? root : base;
  const char *p = path;
  *err = 0;
  if (parent) *parent = NULL;
  for (;;) {
    while (*p == '/') p++;
    if (!*p) return d;
    const char *e = p;
    while (*e && *e != '/') e++;
    const char *rest = e;
    while (*rest == '/') rest++;
    if (!is_dir(d)) {
      *err = -ENOTDIR;
      return NULL;
    }
    struct node *c = child(d, p, (uint64_t)(e - p));
    if (!*rest) {
      if (parent) *parent = d;
      if (last) *last = p, *last_len = (uint64_t)(e - p);
      if (!c) *err = -ENOENT;
      return c;
    }
    if (!c) {
      *err = -ENOENT;
      return NULL;
    }
    d = c;
    p = rest;
  }
}

static struct node *base_of(int dirfd) {  // Linux takes fds as int: ignore the upper half
  if (dirfd == AT_FDCWD) return cwd;
  if (dirfd < 0 || dirfd >= NFD || !fds[dirfd].used || !fds[dirfd].n) return NULL;
  return fds[dirfd].n;
}

static struct node *mkpath(const char *path, uint32_t mode) {  // for the archive loader
  struct node *d = root;
  const char *p = path;
  while (*p) {
    while (*p == '/') p++;
    if (!*p) break;
    const char *e = p;
    while (*e && *e != '/') e++;
    struct node *c = child(d, p, (uint64_t)(e - p));
    if (!c) {
      char nm[100];
      uint64_t l = (uint64_t)(e - p) < 99 ? (uint64_t)(e - p) : 99;
      memcpy(nm, p, l);
      nm[l] = 0;
      c = node_new(d, nm, *e ? S_IFDIR | 0755 : mode);
    }
    d = c;
    p = e;
  }
  return d;
}

static uint64_t octal(const char *s, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n && s[i] >= '0' && s[i] <= '7'; i++) v = v * 8 + (uint64_t)(s[i] - '0');
  return v;
}

void ramfs_init(const uint8_t *tar, uint64_t size) {
  root = node_new(NULL, "", S_IFDIR | 0755);
  cwd = root;
  for (int i = 0; i < 3; i++) fds[i].used = 1;  // console
  uint64_t off = 0, files = 0;
  while (tar && off + 512 <= size && tar[off]) {
    const char *h = (const char *)tar + off;
    char path[256] = "";
    if (!memcmp(h + 257, "ustar", 5) && h[345]) {
      strncat(path, h + 345, 155);
      strcat(path, "/");
    }
    strncat(path, h, 100);
    uint64_t len = octal(h + 124, 12);
    char type = h[156];
    if (type == '5') {
      mkpath(path, S_IFDIR | 0755);
    } else if (type == '0' || type == 0) {
      struct node *n = mkpath(path, S_IFREG | 0644);
      n->data = (uint8_t *)tar + off + 512;
      n->size = len;
      n->mtime = (int64_t)octal(h + 136, 12);
      files++;
    }
    off += 512 + ALIGN_UP(len, 512);
  }
  struct node *t = child(root, "T", 1);
  if (t) cwd = t;
  kprintf("file system: %lu files from the image\n", files);
}

static int reserve(struct node *n, uint64_t want) {
  if (want <= n->cap) return 0;
  uint64_t cap = ALIGN_UP(want + want / 2 + 64, PAGE);
  uint8_t *d = page_alloc(cap, 0);
  if (!d) return -ENOSPC;
  if (n->size) memcpy(d, n->data, n->size);
  if (n->cap) page_free(n->data, n->cap);
  n->data = d;
  n->cap = cap;
  return 0;
}

static int truncate_node(struct node *n, uint64_t len) {
  if (len > n->size) {
    int e = reserve(n, len);
    if (e) return e;
    memset(n->data + n->size, 0, len - n->size);
  } else if (!n->cap && len) {  // keep a private copy before shrinking image data
    int e = reserve(n, len);
    if (e) return e;
  }
  n->size = len;
  n->mtime = now_s();
  n->dirty = 1;
  return 0;
}

static void delete_node(struct node *n) {
  struct node **pp = &n->parent->child;
  while (*pp && *pp != n) pp = &(*pp)->next;
  if (*pp) *pp = n->next;
  if (n->cap) page_free(n->data, n->cap);
  n->data = NULL;
  n->cap = n->size = 0;
}

struct kstat {
  uint64_t dev, ino;
  uint32_t mode, nlink, uid, gid;
  uint64_t rdev, pad1;
  int64_t size;
  int32_t blksize, pad2;
  int64_t blocks;
  int64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
  uint32_t unused[2];
};
_Static_assert(sizeof(struct kstat) == 128, "struct stat (aarch64)");

static void fill_stat(struct node *n, struct kstat *st) {
  memset(st, 0, sizeof *st);
  st->dev = 1;
  st->ino = n->ino;
  st->mode = n->mode;
  st->nlink = 1;
  st->size = (int64_t)n->size;
  st->blksize = 4096;
  st->blocks = (int64_t)(ALIGN_UP(n->size, 512) / 512);
  st->atime = st->mtime = st->ctime = n->mtime;
}

static void fill_statx(struct node *n, uint8_t *b) {
  memset(b, 0, 256);
  *(uint32_t *)(b + 0) = 0x7ff;   // mask
  *(uint32_t *)(b + 4) = 4096;    // blksize
  *(uint32_t *)(b + 16) = 1;      // nlink
  *(uint16_t *)(b + 28) = (uint16_t)n->mode;
  *(uint64_t *)(b + 32) = n->ino;
  *(uint64_t *)(b + 40) = n->size;
  *(uint64_t *)(b + 48) = ALIGN_UP(n->size, 512) / 512;
  for (int i = 0; i < 4; i++) *(int64_t *)(b + 64 + 16 * i) = n->mtime;  // atime btime ctime mtime
}

static int fd_new(struct node *n, int flags) {
  for (int i = 3; i < NFD; i++)
    if (!fds[i].used) {
      fds[i] = (struct ofile){n, 0, flags, 1};
      return i;
    }
  return -EMFILE;
}

static long do_write(struct ofile *o, const uint8_t *buf, uint64_t len, int64_t at) {
  struct node *n = o->n;
  if (!n) {  // console
    char tmp[257];
    for (uint64_t i = 0; i < len; i += 256) {
      uint64_t k = len - i < 256 ? len - i : 256;
      memcpy(tmp, buf + i, k);
      tmp[k] = 0;
      kputs(tmp);
    }
    return (long)len;
  }
  if (is_dir(n)) return -EISDIR;
  uint64_t pos = at >= 0 ? (uint64_t)at : (o->flags & O_APPEND) ? n->size : o->pos;
  int e = reserve(n, pos + len);
  if (e) return e;
  if (pos > n->size) memset(n->data + n->size, 0, pos - n->size);
  memcpy(n->data + pos, buf, len);
  if (pos + len > n->size) n->size = pos + len;
  n->mtime = now_s();
  n->dirty = 1;
  if (at < 0) o->pos = pos + len;
  return (long)len;
}

static long do_read(struct ofile *o, uint8_t *buf, uint64_t len, int64_t at) {
  struct node *n = o->n;
  if (!n) return 0;  // console input: nothing to read
  if (is_dir(n)) return -EISDIR;
  uint64_t pos = at >= 0 ? (uint64_t)at : o->pos;
  if (pos >= n->size) return 0;
  if (len > n->size - pos) len = n->size - pos;
  memcpy(buf, n->data + pos, len);
  if (at < 0) o->pos = pos + len;
  return (long)len;
}

static long getdents(struct ofile *o, uint8_t *buf, uint64_t len) {
  struct node *d = o->n;
  if (!d || !is_dir(d)) return -ENOTDIR;
  uint64_t idx = 0, out = 0;
  struct node *c = d->child;
  for (;; idx++) {
    const char *nm;
    struct node *n;
    if (idx == 0) nm = ".", n = d;
    else if (idx == 1) nm = "..", n = d->parent;
    else {
      if (!c) break;
      n = c, nm = c->name, c = c->next;
    }
    if (idx < o->pos) continue;
    uint64_t nl = strlen(nm), rl = ALIGN_UP(19 + nl + 1, 8);
    if (out + rl > len) {
      if (!out) return -EINVAL;
      break;
    }
    uint8_t *r = buf + out;
    *(uint64_t *)r = n->ino;
    *(int64_t *)(r + 8) = (int64_t)idx + 1;
    *(uint16_t *)(r + 16) = (uint16_t)rl;
    r[18] = is_dir(n) ? 4 : 8;
    memcpy(r + 19, nm, nl + 1);
    out += rl;
    o->pos = idx + 1;
  }
  return (long)out;
}

static long getcwd_str(char *buf, uint64_t size) {
  char tmp[1024];
  uint64_t pos = sizeof tmp - 1;
  tmp[pos] = 0;
  for (struct node *n = cwd; n != root; n = n->parent) {
    uint64_t l = strlen(n->name);
    if (pos < l + 1) return -ERANGE;
    pos -= l;
    memcpy(tmp + pos, n->name, l);
    tmp[--pos] = '/';
  }
  if (pos == sizeof tmp - 1) tmp[--pos] = '/';
  uint64_t l = sizeof tmp - 1 - pos + 1;
  if (l > size) return -ERANGE;
  memcpy(buf, tmp + pos, l);
  return (long)l;
}

static long fs_syscall2(struct frame *f, long nr, int *handled);
long fs_syscall(struct frame *f, long nr, int *handled) {
  long r = fs_syscall2(f, nr, handled);
  if (r < 0 && (img_header.flags & IMG_TRACE) && (nr == 56 || nr == 79 || nr == 48 || nr == 34 || nr == 35))
    kprintf("[fs] syscall %ld \"%s\" -> %ld\n", nr, (const char *)f->x[1], r);
  return r;
}

static long fs_syscall2(struct frame *f, long nr, int *handled) {
  uint64_t a0 = f->x[0], a1 = f->x[1], a2 = f->x[2], a3 = f->x[3];
  int fd = (int)a0;
  struct ofile *o = fd >= 0 && fd < NFD && fds[fd].used ? &fds[fd] : NULL;
  *handled = 1;
  int err;
  switch (nr) {
    case 56: {  // openat(dirfd, path, flags, mode)
      struct node *base = base_of((int)a0), *parent;
      const char *last;
      uint64_t ll;
      if (!base) return -EBADF;
      struct node *n = walk(base, (const char *)a1, &parent, &last, &ll, &err);
      int fl = (int)a2;
      if (n && (fl & O_CREAT) && (fl & O_EXCL)) return -EEXIST;
      if (!n) {
        if (err != -ENOENT || !(fl & O_CREAT) || !parent) return err;
        char nm[100];
        if (ll > 99) return -ENAMETOOLONG;
        memcpy(nm, last, ll);
        nm[ll] = 0;
        n = node_new(parent, nm, S_IFREG | 0644);
        if (!n) return -ENOSPC;
        n->dirty = 1;
      }
      if ((fl & O_DIRECTORY) && !is_dir(n)) return -ENOTDIR;
      if (is_dir(n) && (fl & O_ACCMODE)) return -EISDIR;
      if ((fl & O_TRUNC) && !is_dir(n) && (fl & O_ACCMODE)) {
        int e = truncate_node(n, 0);
        if (e) return e;
      }
      return fd_new(n, fl);
    }
    case 57:  // close
      if (!o) return -EBADF;
      if (fd > 2) o->used = 0;
      return 0;
    case 63:  // read
      return o ? do_read(o, (uint8_t *)a1, a2, -1) : -EBADF;
    case 64:  // write
      return o ? do_write(o, (const uint8_t *)a1, a2, -1) : -EBADF;
    case 67:  // pread64
      return o ? do_read(o, (uint8_t *)a1, a2, (int64_t)a3) : -EBADF;
    case 68:  // pwrite64
      return o ? do_write(o, (const uint8_t *)a1, a2, (int64_t)a3) : -EBADF;
    case 65: case 66: {  // readv, writev
      if (!o) return -EBADF;
      uint64_t *iov = (uint64_t *)a1;
      long total = 0;
      for (uint64_t i = 0; i < a2; i++) {
        long r = nr == 65 ? do_read(o, (uint8_t *)iov[2 * i], iov[2 * i + 1], -1)
                          : do_write(o, (const uint8_t *)iov[2 * i], iov[2 * i + 1], -1);
        if (r < 0) return total ? total : r;
        total += r;
        if ((uint64_t)r < iov[2 * i + 1]) break;
      }
      return total;
    }
    case 62: {  // lseek
      if (!o || !o->n) return o ? -ESPIPE : -EBADF;
      int64_t base = a2 == 0 ? 0 : a2 == 1 ? (int64_t)o->pos : (int64_t)o->n->size, np = base + (int64_t)a1;
      if (np < 0) return -EINVAL;
      o->pos = (uint64_t)np;
      return np;
    }
    case 80:  // fstat
      if (!o) return -EBADF;
      if (!o->n) {
        memset((void *)a1, 0, sizeof(struct kstat));
        ((struct kstat *)a1)->mode = 0020620;  // a character device, like a tty
        return 0;
      }
      fill_stat(o->n, (struct kstat *)a1);
      return 0;
    case 79: case 291: {  // newfstatat(dirfd, path, st, flags), statx(dirfd, path, flags, mask, buf)
      struct node *base = base_of((int)a0), *n;
      int flags = (int)(nr == 79 ? a3 : a2);
      if ((flags & AT_EMPTY_PATH) && !*(const char *)a1) {
        if (!o || !o->n) return -EBADF;
        n = o->n;
      } else {
        if (!base) return -EBADF;
        n = walk(base, (const char *)a1, NULL, NULL, NULL, &err);
        if (!n) return err;
      }
      if (nr == 79) fill_stat(n, (struct kstat *)a2);
      else fill_statx(n, (uint8_t *)f->x[4]);
      return 0;
    }
    case 48: case 439: {  // faccessat(dirfd, path, mode), faccessat2
      struct node *base = base_of((int)a0);
      if (!base) return -EBADF;
      return walk(base, (const char *)a1, NULL, NULL, NULL, &err) ? 0 : err;
    }
    case 61:  // getdents64
      return o ? getdents(o, (uint8_t *)a1, a2) : -EBADF;
    case 34: {  // mkdirat(dirfd, path, mode)
      struct node *base = base_of((int)a0), *parent;
      const char *last;
      uint64_t ll;
      if (!base) return -EBADF;
      if (walk(base, (const char *)a1, &parent, &last, &ll, &err)) return -EEXIST;
      if (err != -ENOENT || !parent) return err;
      char nm[100];
      if (ll > 99) return -ENAMETOOLONG;
      memcpy(nm, last, ll);
      nm[ll] = 0;
      return node_new(parent, nm, S_IFDIR | 0755) ? 0 : -ENOSPC;
    }
    case 35: {  // unlinkat(dirfd, path, flags)
      struct node *base = base_of((int)a0);
      if (!base) return -EBADF;
      struct node *n = walk(base, (const char *)a1, NULL, NULL, NULL, &err);
      if (!n) return err;
      if (n == root || n == cwd) return -EBUSY;
      if (is_dir(n) != !!(a2 & AT_REMOVEDIR)) return is_dir(n) ? -EISDIR : -ENOTDIR;
      if (is_dir(n) && n->child) return -ENOTEMPTY;
      for (int i = 3; i < NFD; i++)
        if (fds[i].used && fds[i].n == n) fds[i].used = 0;
      delete_node(n);
      return 0;
    }
    case 38: case 276: {  // renameat(olddir, old, newdir, new), renameat2(..., flags)
      struct node *ob = base_of((int)a0), *nb = base_of((int)a2), *parent;
      const char *last;
      uint64_t ll;
      if (!ob || !nb) return -EBADF;
      struct node *n = walk(ob, (const char *)a1, NULL, NULL, NULL, &err);
      if (!n) return err;
      struct node *t = walk(nb, (const char *)a3, &parent, &last, &ll, &err);
      if (!t && (err != -ENOENT || !parent)) return err;
      if (t == n) return 0;
      if (t) {
        if (is_dir(t) && t->child) return -ENOTEMPTY;
        delete_node(t);
      }
      if (ll > 99) return -ENAMETOOLONG;
      struct node **pp = &n->parent->child;  // unlink from the old directory
      while (*pp && *pp != n) pp = &(*pp)->next;
      if (*pp) *pp = n->next;
      memcpy(n->name, last, ll);
      n->name[ll] = 0;
      n->parent = parent;
      n->next = parent->child;
      parent->child = n;
      n->dirty = 1;
      return 0;
    }
    case 46:  // ftruncate
      if (!o || !o->n || is_dir(o->n)) return -EINVAL;
      return truncate_node(o->n, a1);
    case 17:  // getcwd
      return getcwd_str((char *)a0, a1);
    case 49: case 50: {  // chdir, fchdir
      struct node *n = nr == 50 ? (o ? o->n : NULL) : walk(cwd, (const char *)a0, NULL, NULL, NULL, &err);
      if (!n) return nr == 50 ? -EBADF : err;
      if (!is_dir(n)) return -ENOTDIR;
      cwd = n;
      return 0;
    }
    case 78:  // readlinkat: no symbolic links
      return -EINVAL;
    case 82: case 83: case 88:  // fsync, fdatasync, utimensat
      return 0;
    case 25:  // fcntl
      if (!o) return -EBADF;
      if (a1 == 3) return o->flags;  // F_GETFL
      if (a1 == 0 || a1 == 1030) {   // F_DUPFD(_CLOEXEC)
        for (int i = (int)a2; i < NFD; i++)
          if (!fds[i].used) {
            fds[i] = *o;
            return i;
          }
        return -EMFILE;
      }
      return 0;
    case 23: case 24: {  // dup, dup3(old, new, flags)
      if (!o) return -EBADF;
      if (nr == 24) {
        if (a1 >= NFD) return -EBADF;
        fds[a1] = *o;
        return (long)a1;
      }
      for (int i = 3; i < NFD; i++)
        if (!fds[i].used) {
          fds[i] = *o;
          return i;
        }
      return -EMFILE;
    }
    case 29:  // ioctl
      if (o && !o->n && a1 == 0x5413) {  // TIOCGWINSZ: the console is a terminal
        uint16_t *ws = (uint16_t *)a2;
        ws[0] = 60, ws[1] = 80, ws[2] = ws[3] = 0;
        return 0;
      }
      return -ENOTTY;
  }
  *handled = 0;
  return 0;
}

// ---------------------------------------------------------------- export
// QEMU only: everything the process wrote, as one tar on the host
// (semihosting), so the build can collect the HCRT2.BIN it bootstrapped.
static uint8_t *ex_buf;
static uint64_t ex_len, ex_cap;
static void ex_put(const void *p, uint64_t n) {
  if (ex_len + n > ex_cap) {
    uint64_t cap = ALIGN_UP((ex_len + n) * 2, PAGE);
    uint8_t *b = page_alloc(cap, 0);
    if (!b) panic("export: out of memory");
    if (ex_len) memcpy(b, ex_buf, ex_len);
    if (ex_cap) page_free(ex_buf, ex_cap);
    ex_buf = b, ex_cap = cap;
  }
  memcpy(ex_buf + ex_len, p, n);
  ex_len += n;
}

static void ex_walk(struct node *d, char *path, uint64_t plen) {
  for (struct node *c = d->child; c; c = c->next) {
    uint64_t l = strlen(c->name);
    if (plen + l + 2 > 250) continue;
    memcpy(path + plen, c->name, l);
    path[plen + l] = 0;
    if (is_dir(c)) {
      path[plen + l] = '/';
      ex_walk(c, path, plen + l + 1);
      continue;
    }
    if (!c->dirty) continue;
    char h[512];
    memset(h, 0, sizeof h);
    const char *p = path;
    if (plen + l > 99) {  // ustar prefix/name split
      const char *cut = path + plen - 1;
      memcpy(h + 345, path, (uint64_t)(cut - path));
      p = cut + 1;
    }
    strncpy(h, p, 99);
    memcpy(h + 100, "0000644", 7);
    memcpy(h + 108, "0000000", 7);
    memcpy(h + 116, "0000000", 7);
    for (int i = 0; i < 11; i++) h[124 + 10 - i] = (char)('0' + ((c->size >> (3 * i)) & 7));
    for (int i = 0; i < 11; i++) h[136 + 10 - i] = (char)('0' + (((uint64_t)c->mtime >> (3 * i)) & 7));
    h[156] = '0';
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += (uint8_t)h[i];
    for (int i = 0; i < 6; i++) h[148 + 5 - i] = (char)('0' + ((sum >> (3 * i)) & 7));
    h[154] = 0;
    ex_put(h, 512);
    ex_put(c->data, c->size);
    static const char zero[512];
    ex_put(zero, ALIGN_UP(c->size, 512) - c->size);
  }
}

int ramfs_export(const char *unused, const char *host_name) {
  (void)unused;
  char path[256];
  ex_walk(root, path, 0);
  static const char zero[1024];
  ex_put(zero, sizeof zero);
  semihost_write_file(host_name, ex_buf, ex_len);
  kprintf("exported %lu bytes to %s\n", ex_len, host_name);
  return 0;
}
