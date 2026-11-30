// inflate.c - zlib (RFC 1950) / deflate (RFC 1951) decoding, for the file tree
// build.py compresses into the image.  Compressed, the whole kernel blob stays
// under the 31.5 MB that fit between where Samsung's bootloader puts the
// kernel (0x80080000) and where it puts the ramdisk (0x82000000).
// A canonical-Huffman decoder in the style of zlib's puff.c, written anew.
#include "kernel.h"

#define MAXBITS 15
#define MAXLCODES 286
#define MAXDCODES 30
#define FIXLCODES 288

struct state {
  const uint8_t *in;
  uint64_t inlen, incnt;
  uint32_t bitbuf, bitcnt;
  uint8_t *out;
  uint64_t outlen, outcnt;
  int err;
};

static int bits(struct state *s, int need) {
  uint64_t val = s->bitbuf;
  while (s->bitcnt < (uint32_t)need) {
    if (s->incnt == s->inlen) {
      s->err = 1;
      return 0;
    }
    val |= (uint64_t)s->in[s->incnt++] << s->bitcnt;
    s->bitcnt += 8;
  }
  s->bitbuf = (uint32_t)(val >> need);
  s->bitcnt -= (uint32_t)need;
  return (int)(val & ((1ul << need) - 1));
}

struct huffman {
  short count[MAXBITS + 1];
  short symbol[FIXLCODES];
};

static int decode(struct state *s, const struct huffman *h) {
  int code = 0, first = 0, index = 0;
  for (int len = 1; len <= MAXBITS; len++) {
    code |= bits(s, 1);
    int count = h->count[len];
    if (code - count < first) return h->symbol[index + (code - first)];
    index += count;
    first += count;
    first <<= 1;
    code <<= 1;
  }
  s->err = 2;
  return -1;
}

static int construct(struct huffman *h, const short *length, int n) {
  short offs[MAXBITS + 1];
  for (int len = 0; len <= MAXBITS; len++) h->count[len] = 0;
  for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
  if (h->count[0] == n) return 0;
  int left = 1;
  for (int len = 1; len <= MAXBITS; len++) {
    left <<= 1;
    left -= h->count[len];
    if (left < 0) return left;
  }
  offs[1] = 0;
  for (int len = 1; len < MAXBITS; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
  for (int sym = 0; sym < n; sym++)
    if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
  return left;
}

static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(struct state *s, const struct huffman *lencode, const struct huffman *distcode) {
  for (;;) {
    int sym = decode(s, lencode);
    if (s->err) return -1;
    if (sym < 256) {
      if (s->outcnt == s->outlen) return -2;
      s->out[s->outcnt++] = (uint8_t)sym;
    } else if (sym == 256) {
      return 0;
    } else {
      sym -= 257;
      if (sym >= 29) return -3;
      uint64_t len = (uint64_t)(lbase[sym] + bits(s, lext[sym]));
      int dsym = decode(s, distcode);
      if (s->err || dsym < 0 || dsym >= 30) return -4;
      uint64_t dist = (uint64_t)(dbase[dsym] + bits(s, dext[dsym]));
      if (dist > s->outcnt || s->outcnt + len > s->outlen) return -5;
      for (uint64_t i = 0; i < len; i++, s->outcnt++) s->out[s->outcnt] = s->out[s->outcnt - dist];
    }
  }
}

static int stored(struct state *s) {
  s->bitbuf = 0, s->bitcnt = 0;  // to a byte boundary
  if (s->incnt + 4 > s->inlen) return -1;
  uint32_t len = s->in[s->incnt] | (uint32_t)s->in[s->incnt + 1] << 8;
  uint32_t nlen = s->in[s->incnt + 2] | (uint32_t)s->in[s->incnt + 3] << 8;
  s->incnt += 4;
  if (len != (~nlen & 0xffff) || s->incnt + len > s->inlen || s->outcnt + len > s->outlen) return -2;
  for (uint32_t i = 0; i < len; i++) s->out[s->outcnt++] = s->in[s->incnt++];
  return 0;
}

static int fixed(struct state *s) {
  static struct huffman lencode, distcode;
  static int built;
  if (!built) {
    short lengths[FIXLCODES];
    int sym = 0;
    for (; sym < 144; sym++) lengths[sym] = 8;
    for (; sym < 256; sym++) lengths[sym] = 9;
    for (; sym < 280; sym++) lengths[sym] = 7;
    for (; sym < FIXLCODES; sym++) lengths[sym] = 8;
    construct(&lencode, lengths, FIXLCODES);
    for (sym = 0; sym < MAXDCODES; sym++) lengths[sym] = 5;
    construct(&distcode, lengths, MAXDCODES);
    built = 1;
  }
  return codes(s, &lencode, &distcode);
}

static int dynamic(struct state *s) {
  static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  short lengths[MAXLCODES + MAXDCODES];
  struct huffman lencode, distcode;
  int nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4;
  if (s->err || nlen > MAXLCODES || ndist > MAXDCODES) return -3;
  int index = 0;
  for (; index < ncode; index++) lengths[order[index]] = (short)bits(s, 3);
  for (; index < 19; index++) lengths[order[index]] = 0;
  if (construct(&lencode, lengths, 19) != 0) return -4;
  index = 0;
  while (index < nlen + ndist) {
    int symbol = decode(s, &lencode), len = 0;
    if (s->err) return -5;
    if (symbol < 16) {
      lengths[index++] = (short)symbol;
      continue;
    }
    if (symbol == 16) {
      if (!index) return -6;
      len = lengths[index - 1];
      symbol = 3 + bits(s, 2);
    } else if (symbol == 17) {
      symbol = 3 + bits(s, 3);
    } else {
      symbol = 11 + bits(s, 7);
    }
    if (index + symbol > nlen + ndist) return -7;
    while (symbol--) lengths[index++] = (short)len;
  }
  if (!lengths[256]) return -8;
  int err = construct(&lencode, lengths, nlen);
  if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) return -9;
  err = construct(&distcode, lengths + nlen, ndist);
  if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) return -10;
  return codes(s, &lencode, &distcode);
}

// zlib stream -> out; returns bytes written, or -1 if the data is damaged
int64_t zlib_inflate(const uint8_t *in, uint64_t inlen, uint8_t *out, uint64_t outlen) {
  if (inlen < 6 || (in[0] & 0x0f) != 8 || ((in[0] << 8) | in[1]) % 31) return -1;
  struct state s = {in + 2, inlen - 6, 0, 0, 0, out, outlen, 0, 0};
  int last, err;
  do {
    last = bits(&s, 1);
    int type = bits(&s, 2);
    if (s.err) return -1;
    err = type == 0 ? stored(&s) : type == 1 ? fixed(&s) : type == 2 ? dynamic(&s) : -1;
    if (err || s.err) return -1;
  } while (!last);
  uint32_t a = 1, b = 0;  // Adler-32: proof the tree arrived intact
  for (uint64_t i = 0; i < s.outcnt;) {  // 5552 bytes at most between the % (zlib's NMAX)
    for (uint64_t end = s.outcnt - i > 5552 ? i + 5552 : s.outcnt; i < end; i++) a += out[i], b += a;
    a %= 65521, b %= 65521;
  }
  const uint8_t *t = in + inlen - 4;
  if ((b << 16 | a) != ((uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3])) return -1;
  return (int64_t)s.outcnt;
}
