/*
 * aim_jpeg.c - JPEG (ITU-T T.81), both ways.
 *
 * Decoder: 8-bit baseline, extended sequential and progressive files; 1, 3 or 4 components with
 * sampling factors 1 to 4 in any mix; restart intervals; JFIF, Adobe APP14 and component ids to
 * tell YCbCr, RGB, CMYK and YCCK apart. The inverse DCT is the accurate integer one (Loeffler,
 * Ligtenberg and Moschytz, 13-bit constants), halved chroma is brought back with a triangle
 * filter: the arithmetic libjpeg made the standard, so pixels agree with it to the last bit.
 *
 * Encoder: baseline and progressive, tables scaled by the IJG's quality rule, chroma 4:2:0, 4:2:2
 * or 4:4:4, Huffman tables made for the picture in a first pass (or the standard's, in one).
 */
#include "aim_internal.h"

enum { MAX_SCANS = 128, FAST = 10, ZRL = 0xf0 };

static const uint8_t ZIGZAG[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                   41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                   30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

/* T.81 Annex K: quantization in zigzag order; Huffman tables as in a DHT segment, counts and symbols */
static const uint8_t QUANT[2][64] = {{16, 11, 12, 14, 12, 10, 16, 14, 13, 14, 18, 17, 16,  19,  24, 40, 26, 24,  22,  22,  24,  49,
                                      35, 37, 29, 40, 58, 51, 61, 60, 57, 51, 56, 55, 64,  72,  92, 78, 64, 68,  87,  69,  55,  56,
                                      80, 109, 81, 87, 95, 98, 103, 104, 103, 62, 77, 113, 121, 112, 100, 120, 92, 101, 103, 99},
                                     {17, 18, 18, 24, 21, 24, 47, 26, 26, 47, 99, 66, 56, 66, 99, 99, 99, 99, 99, 99, 99, 99,
                                      99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                      99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}};
static const uint8_t DC_TAB[2][28] = {{0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
                                      {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}};
static const uint8_t AC_TAB[2][178] = {
    {0,   2,   1,   3,   3,   2,   4,   3,   5,   5,   4,   4,   0,   0,   1,   125, 1,   2,   3,   0,   4,   17,  5,   18,  33,  49,
     65,  6,   19,  81,  97,  7,   34,  113, 20,  50,  129, 145, 161, 8,   35,  66,  177, 193, 21,  82,  209, 240, 36,  51,  98,  114,
     130, 9,   10,  22,  23,  24,  25,  26,  37,  38,  39,  40,  41,  42,  52,  53,  54,  55,  56,  57,  58,  67,  68,  69,  70,  71,
     72,  73,  74,  83,  84,  85,  86,  87,  88,  89,  90,  99,  100, 101, 102, 103, 104, 105, 106, 115, 116, 117, 118, 119, 120, 121,
     122, 131, 132, 133, 134, 135, 136, 137, 138, 146, 147, 148, 149, 150, 151, 152, 153, 154, 162, 163, 164, 165, 166, 167, 168, 169,
     170, 178, 179, 180, 181, 182, 183, 184, 185, 186, 194, 195, 196, 197, 198, 199, 200, 201, 202, 210, 211, 212, 213, 214, 215, 216,
     217, 218, 225, 226, 227, 228, 229, 230, 231, 232, 233, 234, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250},
    {0,   2,   1,   2,   4,   4,   3,   4,   7,   5,   4,   4,   0,   1,   2,   119, 0,   1,   2,   3,   17,  4,   5,   33,  49,  6,
     18,  65,  81,  7,   97,  113, 19,  34,  50,  129, 8,   20,  66,  145, 161, 177, 193, 9,   35,  51,  82,  240, 21,  98,  114, 209,
     10,  22,  36,  52,  225, 37,  241, 23,  24,  25,  26,  38,  39,  40,  41,  42,  53,  54,  55,  56,  57,  58,  67,  68,  69,  70,
     71,  72,  73,  74,  83,  84,  85,  86,  87,  88,  89,  90,  99,  100, 101, 102, 103, 104, 105, 106, 115, 116, 117, 118, 119, 120,
     121, 122, 130, 131, 132, 133, 134, 135, 136, 137, 138, 146, 147, 148, 149, 150, 151, 152, 153, 154, 162, 163, 164, 165, 166, 167,
     168, 169, 170, 178, 179, 180, 181, 182, 183, 184, 185, 186, 194, 195, 196, 197, 198, 199, 200, 201, 202, 210, 211, 212, 213, 214,
     215, 216, 217, 218, 226, 227, 228, 229, 230, 231, 232, 233, 234, 242, 243, 244, 245, 246, 247, 248, 249, 250}};

/* ------------------------------------------------------------------ the DCT's constants, 13 bits */

enum {
    C0298 = 2446, C0390 = 3196, C0541 = 4433, C0765 = 6270, C0899 = 7373, C1175 = 9633,
    C1501 = 12299, C1847 = 15137, C1961 = 16069, C2053 = 16819, C2562 = 20995, C3072 = 25172
};
/* damaged files reach any value: the sums wrap, in unsigned numbers */
#define U(v) ((uint32_t)(int32_t)(v))
#define SHIFT(v, n) ((int32_t)((v) + (1u << ((n)-1))) >> (n))

/* eight values in, the even part's four and the odd part's four sums out, scaled by 2^13 */
#define IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7)                                                                                                       \
    z1 = (s2 + s6) * C0541, e2 = z1 - s6 * C1847, e3 = z1 + s2 * C0765;                                                                                \
    e0 = (s0 + s4) << 13, e1 = (s0 - s4) << 13;                                                                                                        \
    a0 = e0 + e3, a3 = e0 - e3, a1 = e1 + e2, a2 = e1 - e2;                                                                                            \
    z1 = (s7 + s1) * C0899, z2 = (s5 + s3) * C2562, z3 = s7 + s3, z4 = s5 + s1;                                                                        \
    z5 = (z3 + z4) * C1175, z3 = z5 - z3 * C1961, z4 = z5 - z4 * C0390;                                                                                \
    b0 = s7 * C0298 - z1 + z3, b1 = s5 * C2053 - z2 + z4, b2 = s3 * C3072 - z2 + z3, b3 = s1 * C1501 - z1 + z4

static void idct(const int16_t *c, const uint16_t *q, uint8_t *d, size_t stride) {
    uint32_t w[64], a0, a1, a2, a3, b0, b1, b2, b3, e0, e1, e2, e3, z1, z2, z3, z4, z5;
    int i;
    for (i = 0; i < 8; i++, c++, q++) {
        uint32_t *const o = w + i;
        if (!(c[8] | c[16] | c[24] | c[32] | c[40] | c[48] | c[56])) {
            o[0] = o[8] = o[16] = o[24] = o[32] = o[40] = o[48] = o[56] = U(c[0]) * q[0] << 2;
            continue;
        }
        {
            const uint32_t s0 = U(c[0]) * q[0], s1 = U(c[8]) * q[8], s2 = U(c[16]) * q[16], s3 = U(c[24]) * q[24];
            const uint32_t s4 = U(c[32]) * q[32], s5 = U(c[40]) * q[40], s6 = U(c[48]) * q[48], s7 = U(c[56]) * q[56];
            IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7);
        }
        o[0] = U(SHIFT(a0 + b3, 11)), o[56] = U(SHIFT(a0 - b3, 11));
        o[8] = U(SHIFT(a1 + b2, 11)), o[48] = U(SHIFT(a1 - b2, 11));
        o[16] = U(SHIFT(a2 + b1, 11)), o[40] = U(SHIFT(a2 - b1, 11));
        o[24] = U(SHIFT(a3 + b0, 11)), o[32] = U(SHIFT(a3 - b0, 11));
    }
    for (i = 0; i < 64; i += 8, d += stride) {
        const uint32_t *const o = w + i;
        IDCT_1D(o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7]);
        d[0] = aim_clamp8(SHIFT(a0 + b3, 18) + 128), d[7] = aim_clamp8(SHIFT(a0 - b3, 18) + 128);
        d[1] = aim_clamp8(SHIFT(a1 + b2, 18) + 128), d[6] = aim_clamp8(SHIFT(a1 - b2, 18) + 128);
        d[2] = aim_clamp8(SHIFT(a2 + b1, 18) + 128), d[5] = aim_clamp8(SHIFT(a2 - b1, 18) + 128);
        d[3] = aim_clamp8(SHIFT(a3 + b0, 18) + 128), d[4] = aim_clamp8(SHIFT(a3 - b0, 18) + 128);
    }
}

static void idct_dc(int c, unsigned q, uint8_t *d, size_t stride) {
    const uint8_t v = aim_clamp8(SHIFT(U(c) * q, 3) + 128);
    int i;
    for (i = 0; i < 8; i++, d += stride) memset(d, v, 8);
}

/* ------------------------------------------------------------------ decoder */

typedef struct huff {
    uint16_t fast[1 << FAST]; /* length << 8 | symbol; 0: a longer code, or none */
    uint32_t top[17];         /* codes of up to this length are below it, left-aligned to 16 bits */
    int32_t first[17];        /* symbol index of a code of this length, less the code */
    uint8_t sym[256];
} huff;

typedef struct comp {
    unsigned id, h, v, tq, td, ta;
    uint32_t dw, dh; /* its samples */
    uint32_t bw, bh; /* its blocks, those that fill up MCUs included */
    uint32_t rw, rh; /* blocks with samples: a scan of this component alone has these */
    uint32_t pred;
    int seen;
    uint16_t q[64]; /* the table when its first scan began, natural order */
    uint8_t *plane;
    int16_t *coef; /* progressive: bw * bh blocks */
} comp;

typedef struct jdec {
    const uint8_t *p, *end;
    uint64_t acc;
    int n, pad, stop; /* bits in acc; zero bits put behind the data; at a marker or the end */
    uint32_t w, h, mx, my, restart;
    unsigned ncomp, hmax, vmax;
    int progressive, scans, cut;
    int jfif, adobe; /* adobe: -1 or the transform */
    uint32_t eobrun;
    comp c[4];
    uint16_t qt[4][64];
    uint8_t qt_ok[4];
    huff dc[4], ac[4];
} jdec;

static void fill(jdec *d) {
    while (d->n <= 56) {
        unsigned v = 0;
        if (d->stop) {
            d->pad += 8;
        } else if (d->p < d->end && (v = *d->p) != 0xff) {
            d->p++;
        } else if (d->end - d->p >= 2 && d->p[1] == 0) {
            d->p += 2;
        } else {
            v = 0;
            d->stop = 1;
            d->pad += 8;
        }
        d->acc |= (uint64_t)v << (56 - d->n);
        d->n += 8;
    }
}
AIM_INLINE void need(jdec *d) {
    if (d->n < 32) fill(d);
}
AIM_INLINE unsigned take(jdec *d, unsigned k) { /* k in 1 to 16, there */
    const unsigned v = (unsigned)(d->acc >> (64 - k));
    d->acc <<= k;
    d->n -= (int)k;
    return v;
}
/* the k bits of a coefficient */
AIM_INLINE int extend(jdec *d, unsigned k) {
    const int v = (int)take(d, k);
    return v < 1 << (k - 1) ? v - (1 << k) + 1 : v;
}
AIM_INLINE int symbol(jdec *d, const huff *h) { /* negative: no such code */
    const uint32_t v = (uint32_t)(d->acc >> 48);
    const unsigned e = h->fast[v >> (16 - FAST)];
    unsigned k;
    if (AIM_LIKELY(e)) {
        d->acc <<= e >> 8;
        d->n -= (int)(e >> 8);
        return (int)(e & 255);
    }
    for (k = FAST + 1; k <= 16 && v >= h->top[k]; k++) {
    }
    if (k > 16) return -1;
    d->acc <<= k;
    d->n -= (int)k;
    return h->sym[((int32_t)(v >> (16 - k)) + h->first[k]) & 255];
}

/* counts of codes with 1 to 16 bits, then n symbols */
static int make_huff(huff *h, const uint8_t *counts, const uint8_t *syms, unsigned n) {
    unsigned code = 0, k, i = 0, j;
    memset(h, 0, sizeof *h);
    memcpy(h->sym, syms, n);
    for (k = 1; k <= 16; k++, code <<= 1) {
        h->first[k] = (int32_t)i - (int32_t)code;
        for (j = 0; j < counts[k - 1]; j++, i++, code++) {
            if (code >= 1u << k) return AIMG_ERR_CORRUPT;
            if (k <= FAST) {
                unsigned at = code << (FAST - k);
                const unsigned past = at + (1u << (FAST - k));
                for (; at < past; at++) h->fast[at] = (uint16_t)(k << 8 | syms[i]);
            }
        }
        h->top[k] = code << (16 - k);
    }
    return AIMG_OK;
}

static int read_dht(jdec *d, const uint8_t *s, size_t n) {
    while (n) {
        unsigned total = 0, i;
        int rc;
        if (n < 17 || s[0] >> 4 > 1 || (s[0] & 15) > 3) return AIMG_ERR_CORRUPT;
        for (i = 1; i <= 16; i++) total += s[i];
        if (total > 256 || n < 17 + total) return AIMG_ERR_CORRUPT;
        if ((rc = make_huff((s[0] >> 4 ? d->ac : d->dc) + (s[0] & 3), s + 1, s + 17, total)) != 0) return rc;
        s += 17 + total;
        n -= 17 + total;
    }
    return AIMG_OK;
}

static int read_dqt(jdec *d, const uint8_t *s, size_t n) {
    while (n) {
        const unsigned wide = s[0] >> 4, t = s[0] & 15, len = 1 + 64 * (wide + 1);
        unsigned i;
        if (wide > 1 || t > 3 || n < len) return AIMG_ERR_CORRUPT;
        for (i = 0; i < 64; i++) d->qt[t][ZIGZAG[i]] = (uint16_t)(wide ? aim_be16(s + 1 + 2 * i) : s[1 + i]);
        d->qt_ok[t] = 1;
        s += len;
        n -= len;
    }
    return AIMG_OK;
}

static uint32_t up_div(uint64_t a, uint32_t b) { return (uint32_t)((a + b - 1) / b); }

static int read_sof(jdec *d, unsigned marker, const uint8_t *s, size_t n, const aim_dec *o) {
    unsigned i, k;
    int rc;
    if (d->ncomp) return AIMG_ERR_CORRUPT; /* a second frame */
    if (marker > 0xc2) return AIMG_ERR_UNSUPPORTED; /* lossless, hierarchical, arithmetic */
    if (n < 6) return AIMG_ERR_CORRUPT;
    if (s[0] != 8) return s[0] == 12 ? AIMG_ERR_UNSUPPORTED : AIMG_ERR_CORRUPT;
    d->progressive = marker == 0xc2;
    d->h = aim_be16(s + 1);
    d->w = aim_be16(s + 3);
    k = s[5];
    if (n != 6 + 3 * (size_t)k || !k) return AIMG_ERR_CORRUPT;
    if (!d->h && d->w) return AIMG_ERR_UNSUPPORTED; /* its height comes behind the scan (DNL) */
    if (k == 2 || k > 4) return AIMG_ERR_UNSUPPORTED;
    if ((rc = aim_check_size(&o->lim, d->w, d->h, 4)) != 0) return rc;
    d->hmax = d->vmax = 1;
    for (i = 0; i < k; i++) {
        comp *const c = &d->c[i];
        c->id = s[6 + 3 * i];
        c->h = s[7 + 3 * i] >> 4;
        c->v = s[7 + 3 * i] & 15;
        c->tq = s[8 + 3 * i];
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4 || c->tq > 3) return AIMG_ERR_CORRUPT;
        if (c->h > d->hmax) d->hmax = c->h;
        if (c->v > d->vmax) d->vmax = c->v;
    }
    d->mx = up_div(d->w, 8 * d->hmax);
    d->my = up_div(d->h, 8 * d->vmax);
    for (i = 0; i < k; i++) {
        comp *const c = &d->c[i];
        uint64_t blocks;
        c->dw = up_div((uint64_t)d->w * c->h, d->hmax);
        c->dh = up_div((uint64_t)d->h * c->v, d->vmax);
        c->rw = up_div(c->dw, 8);
        c->rh = up_div(c->dh, 8);
        c->bw = d->mx * c->h;
        c->bh = d->my * c->v;
        blocks = (uint64_t)c->bw * c->bh;
        if (blocks > o->lim.max_bytes / (d->progressive ? 128 : 64)) return AIMG_ERR_LIMIT;
        if (!(c->plane = (uint8_t *)aim_array(blocks, 64, 0))) return AIMG_ERR_NOMEM;
        memset(c->plane, 128, (size_t)blocks * 64);
        if (d->progressive && !(c->coef = (int16_t *)aim_array(blocks, 128, 1))) return AIMG_ERR_NOMEM;
    }
    d->ncomp = k;
    return AIMG_OK;
}

/* --- one block of each kind of scan; negative: damage */

static int block_sequential(jdec *d, comp *c, int16_t *b) { /* the index of its last coefficient */
    const huff *const h = &d->ac[c->ta];
    int s, k, last = 0;
    memset(b, 0, 128);
    need(d);
    s = symbol(d, &d->dc[c->td]);
    if ((unsigned)s > 15) return -1;
    if (s) c->pred += U(extend(d, (unsigned)s));
    b[0] = (int16_t)c->pred;
    for (k = 1; k < 64; k++) {
        need(d);
        s = symbol(d, h);
        if (s < 0) return -1;
        if (!(s & 15)) { /* 16 zeros, or the block's end */
            if (s != ZRL) break;
            k += 15;
            continue;
        }
        k += s >> 4;
        if (k > 63) return -1;
        b[ZIGZAG[k]] = (int16_t)extend(d, (unsigned)s & 15);
        last = k;
    }
    return last;
}

static int dc_first(jdec *d, comp *c, int16_t *b, unsigned al) {
    int s;
    need(d);
    s = symbol(d, &d->dc[c->td]);
    if ((unsigned)s > 15) return -1;
    if (s) c->pred += U(extend(d, (unsigned)s));
    b[0] = (int16_t)(c->pred << al);
    return 0;
}

static int ac_first(jdec *d, comp *c, int16_t *b, unsigned ss, unsigned se, unsigned al) {
    unsigned k;
    if (d->eobrun) {
        d->eobrun--;
        return 0;
    }
    for (k = ss; k <= se; k++) {
        int s;
        unsigned r;
        need(d);
        s = symbol(d, &d->ac[c->ta]);
        if (s < 0) return -1;
        r = (unsigned)s >> 4;
        s &= 15;
        if (!s) {
            if (r < 15) {
                d->eobrun = (1u << r) - 1;
                if (r) d->eobrun += take(d, r);
                return 0;
            }
            k += 15;
            continue;
        }
        k += r;
        if (k > 63) return -1;
        b[ZIGZAG[k]] = (int16_t)(U(extend(d, (unsigned)s)) << al);
    }
    return 0;
}

/* one more bit of a coefficient that is there already */
AIM_INLINE void refine(jdec *d, int16_t *c, int one) {
    need(d);
    if (take(d, 1) && !(*c & one)) *c = (int16_t)(*c + (*c < 0 ? -one : one));
}

static int ac_refine(jdec *d, comp *c, int16_t *b, unsigned ss, unsigned se, unsigned al) {
    const int one = 1 << al;
    unsigned k = ss;
    if (!d->eobrun) {
        for (; k <= se; k++) {
            int s, v = 0;
            unsigned r;
            need(d);
            s = symbol(d, &d->ac[c->ta]);
            if (s < 0) return -1;
            r = (unsigned)s >> 4;
            s &= 15;
            if (s > 1) return -1;
            if (s) {
                v = take(d, 1) ? one : -one;
            } else if (r < 15) {
                d->eobrun = 1u << r;
                if (r) d->eobrun += take(d, r);
                break; /* the rest of this block belongs to the run */
            }
            for (; k <= se; k++) { /* over r coefficients that stay zero, refining the others on the way */
                int16_t *const q = b + ZIGZAG[k];
                if (*q) refine(d, q, one);
                else if (r-- == 0) break;
            }
            if (v) {
                if (k > se) return -1;
                b[ZIGZAG[k]] = (int16_t)v;
            }
        }
    }
    if (d->eobrun) {
        for (; k <= se; k++) {
            int16_t *const q = b + ZIGZAG[k];
            if (*q) refine(d, q, one);
        }
        d->eobrun--;
    }
    return 0;
}

/* behind an interval: the RST marker. 1: the data ends here, negative: damage */
static int next_interval(jdec *d) {
    unsigned i;
    while (!d->stop) { /* bytes nobody asked for */
        d->n = 0;
        d->acc = 0;
        fill(d);
    }
    for (; d->end - d->p >= 2 && d->p[0] == 0xff && d->p[1] == 0xff; d->p++) {
    }
    if (d->end - d->p < 2 || (d->p[1] & 0xf8) != 0xd0) return 1;
    d->p += 2;
    d->acc = 0;
    d->n = d->pad = d->stop = 0;
    d->eobrun = 0;
    for (i = 0; i < d->ncomp; i++) d->c[i].pred = 0;
    return 0;
}

static int read_scan(jdec *d, const uint8_t *s, size_t n) {
    comp *in[4];
    int16_t block[64];
    unsigned k, i, ss, se, ah, al, bx, by;
    uint32_t mw, mh, x, y, left;
    int rc = 0;
    if (!d->ncomp || n < 1) return AIMG_ERR_CORRUPT;
    k = s[0];
    if (k < 1 || k > d->ncomp || n != 4 + 2 * (size_t)k) return AIMG_ERR_CORRUPT;
    if (++d->scans > MAX_SCANS) return AIMG_ERR_LIMIT;
    ss = s[1 + 2 * k], se = s[2 + 2 * k], ah = s[3 + 2 * k] >> 4, al = s[3 + 2 * k] & 15;
    if (d->progressive) {
        if (se > 63 || ss > se || (!ss && se) || (ss && k > 1) || al > 13 || (ah && ah != al + 1)) return AIMG_ERR_CORRUPT;
    }
    for (i = bx = 0; i < k; i++) {
        unsigned j;
        comp *c;
        for (j = 0; j < d->ncomp && d->c[j].id != s[1 + 2 * i]; j++) {
        }
        if (j == d->ncomp) return AIMG_ERR_CORRUPT;
        in[i] = c = &d->c[j];
        for (j = 0; j < i; j++)
            if (in[j] == c) return AIMG_ERR_CORRUPT;
        c->td = s[2 + 2 * i] >> 4;
        c->ta = s[2 + 2 * i] & 15;
        if (c->td > 3 || c->ta > 3) return AIMG_ERR_CORRUPT;
        bx += c->h * c->v;
        if (!c->seen) {
            if (!d->qt_ok[c->tq]) return AIMG_ERR_CORRUPT;
            memcpy(c->q, d->qt[c->tq], sizeof c->q);
            c->seen = 1;
        }
        c->pred = 0;
    }
    if (k > 1 && bx > 10) return AIMG_ERR_CORRUPT; /* T.81 B.2.3 */
    mw = k > 1 ? d->mx : in[0]->rw;
    mh = k > 1 ? d->my : in[0]->rh;
    d->acc = 0;
    d->n = d->pad = d->stop = 0;
    d->eobrun = 0;
    left = d->restart;
    for (y = 0; y < mh; y++)
        for (x = 0; x < mw; x++) {
            if (d->restart) {
                if (!left) {
                    if (next_interval(d)) goto cut;
                    left = d->restart;
                }
                left--;
            }
            for (i = 0; i < k; i++) {
                comp *const c = in[i];
                const unsigned nh = k > 1 ? c->h : 1, nv = k > 1 ? c->v : 1;
                for (by = 0; by < nv; by++)
                    for (bx = 0; bx < nh; bx++) {
                        const size_t cx = (size_t)x * nh + bx, cy = (size_t)y * nv + by;
                        int16_t *const b = c->coef ? c->coef + 64 * (cy * c->bw + cx) : block;
                        if (!d->progressive) {
                            uint8_t *const to = c->plane + cy * 64 * c->bw + 8 * cx;
                            rc = block_sequential(d, c, b);
                            if (rc > 0) idct(b, c->q, to, 8 * (size_t)c->bw);
                            else if (!rc) idct_dc(b[0], c->q[0], to, 8 * (size_t)c->bw);
                        } else if (!ss) {
                            if (!ah) {
                                rc = dc_first(d, c, b, al);
                            } else {
                                need(d);
                                if (take(d, 1)) b[0] = (int16_t)(b[0] | 1 << al);
                            }
                        } else {
                            rc = ah ? ac_refine(d, c, b, ss, se, al) : ac_first(d, c, b, ss, se, al);
                        }
                        if (rc < 0) return d->pad > d->n ? (d->cut = 1, AIMG_OK) : AIMG_ERR_CORRUPT;
                    }
            }
            if (d->pad > d->n) goto cut; /* it took bits that are not in the file */
        }
    return AIMG_OK;
cut:
    d->cut = 1;
    if (d->end - d->p >= 2 && (d->p[1] & 0xf8) == 0xd0) return AIMG_ERR_CORRUPT; /* an interval is incomplete: not the file's end */
    return AIMG_OK;
}

/* --- samples to pixels */

/* row y of a component at full size; tmp has room for its w samples and a few more */
static const uint8_t *full_row(const jdec *d, const comp *c, uint32_t y, uint8_t *tmp) {
    const size_t stride = 8 * (size_t)c->bw;
    const unsigned hr = d->hmax % c->h ? 0 : d->hmax / c->h, vr = d->vmax % c->v ? 0 : d->vmax / c->v;
    const uint8_t *const s = c->plane + stride * (size_t)((uint64_t)y * c->v / d->vmax);
    const uint8_t *far = s;
    const uint32_t n = c->dw;
    uint32_t x;
    if (hr == 1 && vr == 1) return s;
    if (vr == 2 && (hr == 1 || (hr == 2 && n > 2))) { /* the nearer row 3/4, the one on the other side 1/4 */
        if (y & 1) far = y / 2 + 1 < c->dh ? s + stride : s;
        else far = y ? s - stride : s;
    }
    if (hr == 1 && vr == 2) {
        const unsigned half = y & 1 ? 2 : 1;
        for (x = 0; x < n; x++) tmp[x] = (uint8_t)((s[x] * 3u + far[x] + half) >> 2);
    } else if (hr == 2 && vr == 2 && n > 2) {
        unsigned last = s[0] * 3u + far[0], now = last, next;
        for (x = 0; x < n; x++, last = now, now = next) {
            next = x + 1 < n ? s[x + 1] * 3u + far[x + 1] : now;
            tmp[2 * x] = (uint8_t)((now * 3 + last + 8) >> 4);
            tmp[2 * x + 1] = (uint8_t)((now * 3 + next + 7) >> 4);
        }
    } else if (hr == 2 && vr == 1 && n > 2) {
        tmp[0] = s[0];
        tmp[1] = (uint8_t)((s[0] * 3u + s[1] + 2) >> 2);
        for (x = 1; x + 1 < n; x++) {
            tmp[2 * x] = (uint8_t)((s[x] * 3u + s[x - 1] + 1) >> 2);
            tmp[2 * x + 1] = (uint8_t)((s[x] * 3u + s[x + 1] + 2) >> 2);
        }
        tmp[2 * x] = (uint8_t)((s[x] * 3u + s[x - 1] + 1) >> 2);
        tmp[2 * x + 1] = s[x];
    } else {
        for (x = 0; x < d->w; x++) tmp[x] = s[(uint64_t)x * c->h / d->hmax];
    }
    return tmp;
}

/* YCbCr of BT.601 with 16-bit constants */
AIM_INLINE void ycc(unsigned y, int cb, int cr, uint8_t *d) {
    cb -= 128, cr -= 128;
    d[0] = aim_clamp8((int)y + ((91881 * cr + 32768) >> 16));
    d[1] = aim_clamp8((int)y + ((-22554 * cb - 46802 * cr + 32768) >> 16));
    d[2] = aim_clamp8((int)y + ((116130 * cb + 32768) >> 16));
}

static int to_pixels(jdec *d, const aim_dec *o, aimg_image *img) {
    int rgb = 0;
    uint8_t *tmp;
    uint32_t x, y;
    unsigned i;
    int rc;
    if (d->ncomp == 3 && !d->jfif) rgb = d->adobe >= 0 ? d->adobe == 0 : d->c[0].id == 'R' && d->c[1].id == 'G' && d->c[2].id == 'B';
    if (d->ncomp == 4) rgb = d->adobe != 2; /* CMYK as it is, else YCCK */
    rc = aim_image_make(img, d->w, d->h, d->ncomp == 1 ? AIMG_PIX_GRAY8 : d->ncomp == 3 ? AIMG_PIX_RGB8 : o->keep_cmyk ? AIMG_PIX_CMYK8 : AIMG_PIX_RGBA8);
    if (rc) return rc;
    if (!(tmp = (uint8_t *)aim_array((uint64_t)d->w + 16, 4, 0))) return AIMG_ERR_NOMEM;
    for (y = 0; y < d->h; y++) {
        const uint8_t *r[4];
        uint8_t *q = img->pixels + y * img->stride;
        for (i = 0; i < d->ncomp; i++) r[i] = full_row(d, &d->c[i], y, tmp + i * ((size_t)d->w + 16));
        if (d->ncomp == 1) {
            memcpy(q, r[0], d->w);
        } else if (d->ncomp == 3) {
            if (rgb)
                for (x = 0; x < d->w; x++, q += 3) q[0] = r[0][x], q[1] = r[1][x], q[2] = r[2][x];
            else
                for (x = 0; x < d->w; x++, q += 3) ycc(r[0][x], r[1][x], r[2][x], q);
        } else {
            /* Everybody follows Adobe: inks are stored upside down, 255 is none. YCCK made to "RGB" is ink already. */
            for (x = 0; x < d->w; x++, q += 4) {
                if (rgb) q[0] = (uint8_t)~r[0][x], q[1] = (uint8_t)~r[1][x], q[2] = (uint8_t)~r[2][x];
                else ycc(r[0][x], r[1][x], r[2][x], q);
                q[3] = (uint8_t)~r[3][x];
                if (!o->keep_cmyk) {
                    const unsigned light = r[3][x];
                    for (i = 0; i < 3; i++) q[i] = (uint8_t)(light - aim_div255(q[i] * light));
                    q[3] = 255;
                }
            }
        }
    }
    aim_free(tmp);
    return AIMG_OK;
}

int aim_jpeg_decode(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    jdec *d;
    int rc = AIMG_OK, i, any = 0;
    if (n < 4 || p[0] != 0xff || p[1] != 0xd8) return AIMG_ERR_CORRUPT;
    if (!(d = (jdec *)aim_calloc(sizeof *d))) return AIMG_ERR_NOMEM;
    d->p = p + 2;
    d->end = p + n;
    d->adobe = -1;
    for (i = 0; i < 4; i++) { /* a file without tables means these (Motion JPEG) */
        make_huff(&d->dc[i], DC_TAB[i & 1], DC_TAB[i & 1] + 16, 12);
        make_huff(&d->ac[i], AC_TAB[i & 1], AC_TAB[i & 1] + 16, 162);
    }
    while (!rc) {
        const uint8_t *s;
        unsigned m;
        size_t len;
        while (d->p < d->end && *d->p != 0xff) d->p++; /* noise between segments */
        while (d->p < d->end && *d->p == 0xff) d->p++;
        if (d->p >= d->end) {
            d->cut = 1; /* no EOI */
            break;
        }
        m = *d->p++;
        if (m == 0xd9) break;
        if (!m || m == 1 || (m >= 0xd0 && m <= 0xd8)) continue;
        if (d->end - d->p < 2 || (len = aim_be16(d->p)) < 2 || len > (size_t)(d->end - d->p)) {
            if (!any) rc = AIMG_ERR_CORRUPT;
            d->cut = 1;
            break;
        }
        s = d->p + 2;
        d->p += len;
        len -= 2;
        if (m == 0xc4) rc = read_dht(d, s, len);
        else if (m == 0xdb) rc = read_dqt(d, s, len);
        else if (m == 0xdd && len != 2) rc = AIMG_ERR_CORRUPT;
        else if (m == 0xdd) d->restart = aim_be16(s);
        else if (m == 0xda) rc = read_scan(d, s, len), any = 1;
        else if (m >= 0xc0 && m <= 0xcf && m != 0xc8 && m != 0xcc) rc = read_sof(d, m, s, len, o);
        else if (m == 0xe0 && len >= 5 && !memcmp(s, "JFIF", 5)) d->jfif = 1;
        else if (m == 0xee && len >= 12 && !memcmp(s, "Adobe", 5)) d->adobe = s[11];
        else if (m == 0xcc) rc = AIMG_ERR_UNSUPPORTED;
    }
    if (!rc && !any) rc = AIMG_ERR_CORRUPT;
    for (i = 0; !rc && i < (int)d->ncomp; i++)
        if (!d->c[i].seen) d->cut = 1;
    if (!rc && d->cut && (o->flags & AIMG_DEC_STRICT)) rc = AIMG_ERR_CORRUPT;
    for (i = 0; !rc && d->progressive && i < (int)d->ncomp; i++) {
        comp *const c = &d->c[i];
        const size_t stride = 8 * (size_t)c->bw;
        uint32_t x, y;
        for (y = 0; y < c->rh; y++)
            for (x = 0; x < c->rw; x++) idct(c->coef + 64 * ((size_t)y * c->bw + x), c->q, c->plane + y * 8 * stride + 8 * (size_t)x, stride);
        aim_free(c->coef);
        c->coef = NULL;
    }
    if (!rc) rc = to_pixels(d, o, img);
    if (!rc && d->cut) img->flags |= AIMG_IMG_TRUNCATED;
    for (i = 0; i < 4; i++) {
        aim_free(d->c[i].plane);
        aim_free(d->c[i].coef);
    }
    aim_free(d);
    return rc;
}

/* ------------------------------------------------------------------ encoder */

typedef struct ecomp {
    unsigned h, v, tab;
    uint32_t bw, bh, rw, rh; /* as in the decoder */
    int16_t *coef;           /* bw * bh blocks, zigzag order */
} ecomp;

typedef struct jenc {
    aim_buf *b;
    uint32_t w, h, mx, my;
    unsigned ncomp, hmax, vmax;
    ecomp c[3];
    uint16_t q[2][64]; /* zigzag order */
    int counting;      /* symbols are counted, not written */
    uint32_t freq[4][257];
    uint16_t code[4][256];
    uint8_t len[4][256];
    uint64_t acc;
    int n;
    uint8_t *d, *room; /* where bytes go, up to room */
    unsigned eobrun, be, eobtab;
    uint8_t bits[1000 + 64]; /* correction bits that wait for the end of a run */
} jenc;

#define PUT_ROOM 1024 /* more than a block and the bits waiting before it can take */

static void out_open(jenc *e) {
    if (e->counting) return;
    e->d = aim_room(e->b, 65536);
    e->room = e->d ? e->d + 65536 - PUT_ROOM : NULL;
}
static void out_close(jenc *e) {
    if (!e->counting && e->d) e->b->n = (size_t)(e->d - e->b->p);
}
/* between blocks */
static int out_next(jenc *e) {
    if (e->counting) return 1;
    if (AIM_UNLIKELY(e->d >= e->room)) {
        out_close(e);
        out_open(e);
    }
    return e->d != NULL;
}

AIM_INLINE void put_bits(jenc *e, uint32_t v, unsigned k) { /* k <= 27 */
    e->acc = e->acc << k | v;
    e->n += (int)k;
    while (e->n >= 8) {
        const uint8_t c = (uint8_t)(e->acc >> (e->n - 8));
        *e->d++ = c;
        if (c == 0xff) *e->d++ = 0;
        e->n -= 8;
    }
}
static void put_symbol(jenc *e, unsigned tab, unsigned s, uint32_t extra, unsigned k) {
    if (e->counting) e->freq[tab][s]++;
    else put_bits(e, (uint32_t)e->code[tab][s] << k | (extra & ((1u << k) - 1)), e->len[tab][s] + k);
}
static void flush_bits(jenc *e) {
    if (e->counting) return;
    if (e->n & 7) put_bits(e, 0x7f, 7); /* ones up to a whole byte */
    e->acc = 0;
    e->n = 0;
}
AIM_INLINE unsigned bits_of(unsigned v) { return v ? aim_high(v) + 1 : 0; }

static void fdct(int32_t *b) { /* the same factorization forwards; results are 8 times the coefficients */
    int pass, i;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < 8; i++) {
            int32_t *const p = pass ? b + i : b + 8 * i;
            const int k = pass ? 8 : 1, sh = pass ? 15 : 11, r = 1 << (sh - 1);
            const int32_t s0 = p[0] + p[7 * k], d0 = p[0] - p[7 * k], s1 = p[k] + p[6 * k], d1 = p[k] - p[6 * k];
            const int32_t s2 = p[2 * k] + p[5 * k], d2 = p[2 * k] - p[5 * k], s3 = p[3 * k] + p[4 * k], d3 = p[3 * k] - p[4 * k];
            const int32_t a0 = s0 + s3, a3 = s0 - s3, a1 = s1 + s2, a2 = s1 - s2;
            const int32_t e = (a2 + a3) * C0541, z5 = (d0 + d1 + d2 + d3) * C1175;
            const int32_t z1 = (d3 + d0) * -C0899, z2 = (d2 + d1) * -C2562, z3 = z5 - (d3 + d1) * C1961, z4 = z5 - (d2 + d0) * C0390;
            if (pass) {
                p[0] = (a0 + a1 + 2) >> 2, p[4 * k] = (a0 - a1 + 2) >> 2;
            } else {
                p[0] = (a0 + a1) * 4, p[4] = (a0 - a1) * 4;
            }
            p[2 * k] = (e + a3 * C0765 + r) >> sh, p[6 * k] = (e - a2 * C1847 + r) >> sh;
            p[7 * k] = (d3 * C0298 + z1 + z3 + r) >> sh, p[5 * k] = (d2 * C2053 + z2 + z4 + r) >> sh;
            p[3 * k] = (d1 * C3072 + z2 + z3 + r) >> sh, p[k] = (d0 * C1501 + z1 + z4 + r) >> sh;
        }
}

/* a block of samples to rounded multiples of the quantizer steps; rec: 2^32 / (8 step) */
static void transform(const uint8_t *s, size_t stride, const uint16_t *q, const uint32_t *rec, int16_t *to) {
    int32_t b[64];
    int i, j;
    for (i = 0; i < 64; i += 8, s += stride)
        for (j = 0; j < 8; j++) b[i + j] = s[j] - 128;
    fdct(b);
    for (i = 0; i < 64; i++) {
        const int32_t v = b[ZIGZAG[i]];
        const uint32_t a = (uint32_t)(v < 0 ? -v : v) + 4u * q[i];
        const int32_t r = (int32_t)(((uint64_t)a * rec[i]) >> 32);
        to[i] = (int16_t)(v < 0 ? -r : r);
    }
}

/* the picture as coefficients, one row of MCUs at a time */
static int analyse(jenc *e, const aimg_image *img) {
    const uint32_t pw = e->mx * 8 * e->hmax, rows = 8 * e->vmax;
    uint32_t rec[2][64], x, y, my, i;
    uint8_t *const full = (uint8_t *)aim_array((uint64_t)pw * rows, 6, 0), *line;
    if (!full) return AIMG_ERR_NOMEM;
    if (!(line = (uint8_t *)aim_array(e->w, 4, 0))) {
        aim_free(full);
        return AIMG_ERR_NOMEM;
    }
    for (i = 0; i < 128; i++) rec[i >> 6][i & 63] = (uint32_t)(((uint64_t)1 << 32) / (8u * e->q[i >> 6][i & 63])) + 1;
    for (my = 0; my < e->my; my++) {
        uint8_t *const half = full + (size_t)3 * pw * rows;
        for (y = 0; y < rows; y++) {
            uint8_t *const o = full + (size_t)y * pw;
            const size_t plane = (size_t)pw * rows;
            const uint32_t sy = my * rows + y;
            const uint8_t *s = line;
            if (sy >= e->h) { /* below the picture: its last row again */
                for (i = 0; i < e->ncomp; i++) memcpy(o + i * plane, o + i * plane - pw, pw);
                continue;
            }
            if (e->ncomp == 1) {
                memcpy(o, img->pixels + sy * img->stride, e->w);
            } else {
                aim_row_rgba(img->pixels + sy * img->stride, img->pixfmt, e->w, line);
                for (x = 0; x < e->w; x++, s += 4) {
                    const int32_t r = s[0], g = s[1], b = s[2];
                    o[x] = (uint8_t)((19595 * r + 38470 * g + 7471 * b + 32768) >> 16);
                    o[x + plane] = (uint8_t)((-11059 * r - 21709 * g + 32768 * b + (128 << 16) + 32767) >> 16);
                    o[x + 2 * plane] = (uint8_t)((32768 * r - 27439 * g - 5329 * b + (128 << 16) + 32767) >> 16);
                }
            }
            for (i = 0; i < e->ncomp; i++) memset(o + i * plane + e->w, o[i * plane + e->w - 1], pw - e->w);
        }
        for (i = 0; i < e->ncomp; i++) {
            const ecomp *const c = &e->c[i];
            const unsigned hr = e->hmax / c->h, vr = e->vmax / c->v;
            const uint8_t *s = full + (size_t)i * pw * rows;
            const size_t stride = pw / hr;
            uint32_t bx, by;
            if (hr > 1) { /* averages; a half goes up and down by turns */
                for (y = 0; y < rows / vr; y++) {
                    const uint8_t *const u = s + (size_t)y * vr * pw, *const l = vr > 1 ? u + pw : u;
                    uint8_t *const o = half + y * stride;
                    if (vr > 1)
                        for (x = 0; x < stride; x++) o[x] = (uint8_t)((u[2 * x] + u[2 * x + 1] + l[2 * x] + l[2 * x + 1] + 1 + (x & 1)) >> 2);
                    else
                        for (x = 0; x < stride; x++) o[x] = (uint8_t)((u[2 * x] + u[2 * x + 1] + (x & 1)) >> 1);
                }
                s = half;
            }
            for (by = 0; by < c->v; by++) {
                const uint32_t cy = my * c->v + by;
                int16_t *o = c->coef + (size_t)cy * c->bw * 64;
                for (bx = 0; bx < c->bw; bx++, o += 64) {
                    if (bx < c->rw && cy < c->rh) {
                        transform(s + (size_t)by * 8 * stride + 8 * (size_t)bx, stride, e->q[c->tab], rec[c->tab], o);
                    } else { /* only fills up the MCU: what costs least */
                        memset(o, 0, 128);
                        o[0] = bx < c->rw ? o[-(ptrdiff_t)64 * (ptrdiff_t)c->bw] : o[-64];
                    }
                }
            }
        }
    }
    aim_free(line);
    aim_free(full);
    return AIMG_OK;
}

/* codes from the lengths of 1 to 16 bits, counts and symbols as in a DHT segment */
static void set_codes(jenc *e, unsigned tab, const uint8_t *counts, const uint8_t *syms) {
    unsigned code = 0, k, j, i = 0;
    memset(e->len[tab], 0, sizeof e->len[tab]);
    for (k = 1; k <= 16; k++, code <<= 1)
        for (j = 0; j < counts[k - 1]; j++, i++, code++) e->code[tab][syms[i]] = (uint16_t)code, e->len[tab][syms[i]] = (uint8_t)k;
}

static void put_table(jenc *e, unsigned tab, const uint8_t *t, unsigned n) { /* tab: 0, 1 DC; 2, 3 AC */
    aim_putbe(e->b, 0xffc4, 2);
    aim_putbe(e->b, 3 + n, 2);
    aim_put8(e->b, (tab >> 1) << 4 | (tab & 1));
    aim_put(e->b, t, n);
}

/* the best table for what was counted */
static int make_table(jenc *e, unsigned tab) {
    uint8_t lens[257], t[16 + 256];
    uint32_t *const f = e->freq[tab];
    unsigned i, k, n = 16;
    int rc;
    for (i = 0; i < 256; i++) f[i] *= 2;
    f[256] = 1; /* the lightest of all takes the code of ones only, which is not allowed */
    if ((rc = aim_huff_lengths(f, 257, 16, lens)) != 0) return rc;
    memset(t, 0, 16);
    for (k = 1; k <= 16; k++)
        for (i = 0; i < 256; i++)
            if (lens[i] == k) t[k - 1]++, t[n++] = (uint8_t)i;
    if (n == 16) return AIMG_OK; /* nothing to code */
    set_codes(e, tab, t, t + 16);
    put_table(e, tab, t, n);
    return AIMG_OK;
}

/* --- one block of each kind of scan */

static void code_sequential(jenc *e, const ecomp *c, const int16_t *b, int *pred) {
    const int diff = b[0] - *pred;
    unsigned s = bits_of((unsigned)aim_abs(diff)), k, r = 0;
    *pred = b[0];
    put_symbol(e, c->tab, s, (uint32_t)(diff < 0 ? diff - 1 : diff), s);
    for (k = 1; k < 64; k++) {
        const int v = b[k];
        if (!v) {
            r++;
            continue;
        }
        for (; r > 15; r -= 16) put_symbol(e, 2 + c->tab, ZRL, 0, 0);
        s = bits_of((unsigned)aim_abs(v));
        put_symbol(e, 2 + c->tab, r << 4 | s, (uint32_t)(v < 0 ? v - 1 : v), s);
        r = 0;
    }
    if (r) put_symbol(e, 2 + c->tab, 0, 0, 0);
}

static void put_corrections(jenc *e, const uint8_t *bits, unsigned n) {
    if (e->counting) return;
    for (; n; n--) put_bits(e, *bits++, 1);
}
static void end_run(jenc *e) {
    if (e->eobrun) {
        const unsigned k = aim_high(e->eobrun);
        put_symbol(e, e->eobtab, k << 4, e->eobrun, k);
        e->eobrun = 0;
        put_corrections(e, e->bits, e->be);
        e->be = 0;
    }
}
static void code_ac_first(jenc *e, const int16_t *b, unsigned ss, unsigned se, unsigned al) {
    unsigned k, r = 0;
    for (k = ss; k <= se; k++) {
        const int c = b[k];
        const unsigned a = (unsigned)aim_abs(c) >> al, s = bits_of(a);
        if (!a) {
            r++;
            continue;
        }
        end_run(e);
        for (; r > 15; r -= 16) put_symbol(e, e->eobtab, ZRL, 0, 0);
        put_symbol(e, e->eobtab, r << 4 | s, c < 0 ? ~a : a, s);
        r = 0;
    }
    if (r && ++e->eobrun == 0x7fff) end_run(e);
}
static void code_ac_refine(jenc *e, const int16_t *b, unsigned ss, unsigned se, unsigned al) {
    unsigned k, r = 0, n = 0, last = 0, start = e->be; /* bits of this block wait behind the run's */
    for (k = ss; k <= se; k++)
        if ((unsigned)aim_abs(b[k]) >> al == 1) last = k; /* the last one that is new */
    for (k = ss; k <= se; k++) {
        const unsigned a = (unsigned)aim_abs(b[k]) >> al;
        if (!a) {
            r++;
            continue;
        }
        while (r > 15 && k <= last) {
            end_run(e);
            put_symbol(e, e->eobtab, ZRL, 0, 0);
            r -= 16;
            put_corrections(e, e->bits + start, n);
            start = n = 0;
        }
        if (a > 1) {
            e->bits[start + n++] = (uint8_t)(a & 1);
            continue;
        }
        end_run(e);
        put_symbol(e, e->eobtab, r << 4 | 1, b[k] >= 0, 1);
        put_corrections(e, e->bits + start, n);
        start = n = r = 0;
    }
    if (r || n) {
        e->be = start + n;
        if (++e->eobrun == 0x7fff || e->be > 1000 - 63) end_run(e);
    }
}

typedef struct script {
    int8_t comp; /* -1: all */
    uint8_t ss, se, ah, al;
} script;

static void code_scan(jenc *e, const script *s, int progressive) {
    int pred[3] = {0, 0, 0};
    const int one = e->ncomp == 1 ? 0 : s->comp;
    uint32_t x, y;
    const uint32_t mw = one >= 0 ? e->c[one].rw : e->mx, mh = one >= 0 ? e->c[one].rh : e->my;
    unsigned i, bx, by;
    e->eobrun = e->be = 0;
    e->eobtab = one > 0 ? 3 : 2;
    out_open(e);
    for (y = 0; y < mh; y++)
        for (x = 0; x < mw; x++)
            for (i = 0; i < e->ncomp; i++) {
                const ecomp *const c = &e->c[i];
                const unsigned nh = one >= 0 ? 1 : c->h, nv = one >= 0 ? 1 : c->v;
                if (one >= 0 && i != (unsigned)one) continue;
                for (by = 0; by < nv; by++)
                    for (bx = 0; bx < nh; bx++) {
                        const int16_t *const b = c->coef + 64 * (((size_t)y * nv + by) * c->bw + (size_t)x * nh + bx);
                        if (!out_next(e)) return;
                        if (!progressive) {
                            code_sequential(e, c, b, &pred[i]);
                        } else if (s->ss) {
                            if (s->ah) code_ac_refine(e, b, s->ss, s->se, s->al);
                            else code_ac_first(e, b, s->ss, s->se, s->al);
                        } else if (s->ah) {
                            if (!e->counting) put_bits(e, (uint32_t)b[0] >> s->al & 1, 1);
                        } else {
                            const int v = b[0] >> s->al, diff = v - pred[i];
                            const unsigned k = bits_of((unsigned)aim_abs(diff));
                            pred[i] = v;
                            put_symbol(e, c->tab, k, (uint32_t)(diff < 0 ? diff - 1 : diff), k);
                        }
                    }
            }
    if (!out_next(e)) return; /* a run may have a thousand bits waiting */
    end_run(e);
    flush_bits(e);
    out_close(e);
}

static int write_scan(jenc *e, const script *s, int progressive, int optimize) {
    unsigned i;
    int rc;
    if (optimize) {
        memset(e->freq, 0, sizeof e->freq);
        e->counting = 1;
        code_scan(e, s, progressive);
        e->counting = 0;
        for (i = 0; i < 4; i++)
            if ((rc = make_table(e, i)) != 0) return rc;
    }
    aim_putbe(e->b, 0xffda, 2);
    if (s->comp < 0) {
        aim_putbe(e->b, 6 + 2 * e->ncomp, 2);
        aim_put8(e->b, e->ncomp);
        for (i = 0; i < e->ncomp; i++) aim_put8(e->b, i + 1), aim_put8(e->b, i ? 0x11 : 0);
    } else {
        aim_putbe(e->b, 8, 2);
        aim_put8(e->b, 1);
        aim_put8(e->b, (unsigned)s->comp + 1);
        aim_put8(e->b, s->comp ? 0x11 : 0);
    }
    aim_put8(e->b, s->ss);
    aim_put8(e->b, s->se);
    aim_put8(e->b, (unsigned)s->ah << 4 | s->al);
    code_scan(e, s, progressive);
    return e->b->rc;
}

/* APP0, and the metadata the caller gave */
static int write_apps(jenc *e, const aimg_enc_opts *o) {
    aim_buf *const b = e->b;
    size_t at, parts = (o->icc_size + 65518) / 65519, i;
    if (o->icc_size && parts > 255) return AIMG_ERR_LIMIT;
    if (o->exif_size > 65527) return AIMG_ERR_LIMIT;
    aim_put(b, "\xff\xd8\xff\xe0\0\x10JFIF\0\1\1", 13);
    aim_put8(b, o->dpi_x && o->dpi_y);
    aim_putbe(b, o->dpi_x && o->dpi_y ? aim_min(o->dpi_x, 65535) : 1, 2);
    aim_putbe(b, o->dpi_x && o->dpi_y ? aim_min(o->dpi_y, 65535) : 1, 2);
    aim_putbe(b, 0, 2);
    if (o->exif_size) {
        aim_putbe(b, 0xffe1, 2);
        aim_putbe(b, (uint32_t)o->exif_size + 8, 2);
        aim_put(b, "Exif\0", 6);
        aim_put(b, o->exif, o->exif_size);
    }
    for (at = i = 0; at < o->icc_size; i++) {
        const size_t n = o->icc_size - at < 65519 ? o->icc_size - at : 65519;
        aim_putbe(b, 0xffe2, 2);
        aim_putbe(b, (uint32_t)n + 16, 2);
        aim_put(b, "ICC_PROFILE", 12);
        aim_put8(b, (unsigned)i + 1);
        aim_put8(b, (unsigned)parts);
        aim_put(b, o->icc + at, n);
        at += n;
    }
    return b->rc;
}

int aim_jpeg_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b) {
    static const script WHOLE = {-1, 0, 63, 0, 0};
    static const script COLOR[10] = {{-1, 0, 0, 0, 1}, {0, 1, 5, 0, 2},  {2, 1, 63, 0, 1}, {1, 1, 63, 0, 1}, {0, 6, 63, 0, 2},
                                     {0, 1, 63, 2, 1}, {-1, 0, 0, 1, 0}, {2, 1, 63, 1, 0}, {1, 1, 63, 1, 0}, {0, 1, 63, 1, 0}};
    static const script GRAY[6] = {{-1, 0, 0, 0, 1}, {0, 1, 5, 0, 2}, {0, 6, 63, 0, 2}, {0, 1, 63, 2, 1}, {-1, 0, 0, 1, 0}, {0, 1, 63, 1, 0}};
    const int quality = o->quality ? o->quality : 85, scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    jenc *e;
    unsigned i, k;
    int rc;
    if (img->w > 65535 || img->h > 65535) return AIMG_ERR_LIMIT;
    if (!(e = (jenc *)aim_calloc(sizeof *e))) return AIMG_ERR_NOMEM;
    e->b = b;
    e->w = img->w, e->h = img->h;
    e->ncomp = img->pixfmt == AIMG_PIX_GRAY8 ? 1 : 3;
    e->hmax = e->ncomp == 1 || o->subsample == AIMG_SUBSAMPLE_444 ? 1 : 2;
    e->vmax = e->ncomp == 1 || o->subsample != AIMG_SUBSAMPLE_420 ? 1 : 2;
    e->mx = up_div(e->w, 8 * e->hmax);
    e->my = up_div(e->h, 8 * e->vmax);
    for (k = 0; k < 2; k++)
        for (i = 0; i < 64; i++) {
            const int q = (QUANT[k][i] * scale + 50) / 100;
            e->q[k][i] = (uint16_t)(q < 1 ? 1 : q > 255 ? 255 : q);
        }
    rc = write_apps(e, o);
    for (i = 0; !rc && i < e->ncomp; i++) {
        ecomp *const c = &e->c[i];
        c->h = i ? 1 : e->hmax, c->v = i ? 1 : e->vmax;
        c->tab = i != 0;
        c->bw = e->mx * c->h, c->bh = e->my * c->v;
        c->rw = up_div(up_div((uint64_t)e->w * c->h, e->hmax), 8);
        c->rh = up_div(up_div((uint64_t)e->h * c->v, e->vmax), 8);
        if (!(c->coef = (int16_t *)aim_array((uint64_t)c->bw * c->bh, 128, 0))) rc = AIMG_ERR_NOMEM;
    }
    if (!rc) rc = analyse(e, img);
    if (!rc) {
        for (k = 0; k < (e->ncomp > 1 ? 2u : 1u); k++) {
            aim_putbe(b, 0xffdb, 2);
            aim_putbe(b, 67, 2);
            aim_put8(b, k);
            for (i = 0; i < 64; i++) aim_put8(b, e->q[k][i]);
        }
        aim_putbe(b, o->progressive ? 0xffc2 : 0xffc0, 2);
        aim_putbe(b, 8 + 3 * e->ncomp, 2);
        aim_put8(b, 8);
        aim_putbe(b, e->h, 2);
        aim_putbe(b, e->w, 2);
        aim_put8(b, e->ncomp);
        for (i = 0; i < e->ncomp; i++) aim_put8(b, i + 1), aim_put8(b, e->c[i].h << 4 | e->c[i].v), aim_put8(b, e->c[i].tab);
        if (o->progressive) {
            const script *const s = e->ncomp > 1 ? COLOR : GRAY;
            for (i = 0; !rc && i < (e->ncomp > 1 ? 10u : 6u); i++) rc = write_scan(e, &s[i], 1, 1);
        } else {
            for (i = 0; !o->optimize && i < (e->ncomp > 1 ? 4u : 3u); i++) {
                const uint8_t *const t = i & 2 ? AC_TAB[i & 1] : DC_TAB[i & 1];
                if (e->ncomp == 1 && (i & 1)) continue;
                set_codes(e, i, t, t + 16);
                put_table(e, i, t, i & 2 ? 178 : 28);
            }
            rc = write_scan(e, &WHOLE, 0, o->optimize);
        }
        aim_putbe(b, 0xffd9, 2);
        if (!rc) rc = b->rc;
    }
    for (i = 0; i < 3; i++) aim_free(e->c[i].coef);
    aim_free(e);
    return rc;
}
