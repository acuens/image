/*
 * aim_proc.c - pixels: resizing, crop, rotation and orientation, padding, pixel formats, flattening,
 * perceptual hashes. All of it in integers.
 *
 * Resizing works on 16-bit samples: stored values become linear light by a table of the sRGB curve
 * (IEC 61966-2-1), colors are multiplied by alpha, then come a horizontal and a vertical pass with
 * weights of 24 bits, the division by alpha and a table back. Weights are exact polynomials or areas
 * in integers, LANCZOS3 a polynomial in fixed point: every CPU gets the same ones.
 */
#include "aim_internal.h"

static const uint16_t SRGB_LINEAR[256] = {
    0, 20, 40, 60, 80, 99, 119, 139, 159, 179, 199, 219, 241, 264, 288, 313, 340, 367, 396, 427, 458, 491, 526, 562, 599, 637, 677, 718, 761, 805,
    851, 898, 947, 997, 1048, 1101, 1156, 1212, 1270, 1330, 1391, 1453, 1517, 1583, 1651, 1720, 1790, 1863, 1937, 2013, 2090, 2170, 2250, 2333,
    2418, 2504, 2592, 2681, 2773, 2866, 2961, 3058, 3157, 3258, 3360, 3464, 3570, 3678, 3788, 3900, 4014, 4129, 4247, 4366, 4488, 4611, 4736, 4864,
    4993, 5124, 5257, 5392, 5530, 5669, 5810, 5953, 6099, 6246, 6395, 6547, 6700, 6856, 7014, 7174, 7335, 7500, 7666, 7834, 8004, 8177, 8352, 8528,
    8708, 8889, 9072, 9258, 9445, 9635, 9828, 10022, 10219, 10417, 10619, 10822, 11028, 11235, 11446, 11658, 11873, 12090, 12309, 12530, 12754,
    12980, 13209, 13440, 13673, 13909, 14146, 14387, 14629, 14874, 15122, 15371, 15623, 15878, 16135, 16394, 16656, 16920, 17187, 17456, 17727,
    18001, 18277, 18556, 18837, 19121, 19407, 19696, 19987, 20281, 20577, 20876, 21177, 21481, 21787, 22096, 22407, 22721, 23038, 23357, 23678,
    24002, 24329, 24658, 24990, 25325, 25662, 26001, 26344, 26688, 27036, 27386, 27739, 28094, 28452, 28813, 29176, 29542, 29911, 30282, 30656,
    31033, 31412, 31794, 32179, 32567, 32957, 33350, 33745, 34143, 34544, 34948, 35355, 35764, 36176, 36591, 37008, 37429, 37852, 38278, 38706,
    39138, 39572, 40009, 40449, 40891, 41337, 41785, 42236, 42690, 43147, 43606, 44069, 44534, 45002, 45473, 45947, 46423, 46903, 47385, 47871,
    48359, 48850, 49344, 49841, 50341, 50844, 51349, 51858, 52369, 52884, 53401, 53921, 54445, 54971, 55500, 56032, 56567, 57105, 57646, 58190,
    58737, 59287, 59840, 60396, 60955, 61517, 62082, 62650, 63221, 63795, 64372, 64952, 65535};
/* cos(pi k / 64) in 1/16384 */
static const int16_t COS64[33] = {
    16384, 16364, 16305, 16207, 16069, 15893, 15679, 15426, 15137, 14811, 14449, 14053, 13623, 13160, 12665, 12140, 11585, 11003, 10394, 9760,
    9102, 8423, 7723, 7005, 6270, 5520, 4756, 3981, 3196, 2404, 1606, 804, 0};
/* sin(pi t) / (pi t) as a polynomial in t^2, in 1/2^30; 4/3 pi^2 in 1/2^26 */
static const int64_t SINC[9] = {1073741824, -1766234505, 871601792, -204818212, 28076038, -2519085, 159374, -7490, 272};
static const int64_t PI43 = 883117253;

/* ------------------------------------------------------------------ filters */

enum { WBITS = 24, HALF = 1 << (WBITS - 1) };

typedef struct span {
    uint32_t from, n; /* source samples */
    size_t at;        /* their weights */
} span;

typedef struct axis {
    span *s;
    int32_t *w;
    uint32_t most; /* samples of the longest span */
} axis;

/* a filter at x (1/65536), in a unit of its own: weights are divided by their sum later */
static int64_t kernel(int filter, int64_t x) {
    const int64_t one = 65536;
    int64_t t, u;
    int k;
    if (x < 0) x = -x;
    switch (filter) {
    case AIMG_FILTER_BILINEAR: return x < one ? one - x : 0;
    case AIMG_FILTER_MITCHELL: /* times 18 */
        if (x < one) return ((21 * x - 36 * one) * x * x + 16 * one * one * one) >> 24;
        return x < 2 * one ? (((36 * one - 7 * x) * x - 60 * one * one) * x + 32 * one * one * one) >> 24 : 0;
    case AIMG_FILTER_CATMULL_ROM: /* times 2 */
        if (x < one) return ((3 * x - 5 * one) * x * x + 2 * one * one * one) >> 24;
        return x < 2 * one ? (((5 * one - x) * x - 8 * one * one) * x + 4 * one * one * one) >> 24 : 0;
    default: /* sinc(x) sinc(x / 3): with u = sinc(x / 3) and s = sin(pi x / 3) that is u^2 (1 - 4/3 s^2) */
        if (x >= 3 * one) return 0;
        t = x * x / 36; /* (x / 3)^2 */
        for (u = SINC[8], k = 7; k >= 0; k--) u = ((u * t) >> 30) + SINC[k];
        u = (u * u) >> 30;
        return (u * ((1 << 30) - ((((t * PI43) >> 26) * u) >> 30))) >> 30;
    }
}

/* spans and weights that make `out` samples of `in`; both under 2^30 */
static int make_axis(axis *a, uint32_t in, uint32_t out, int filter) {
    static const uint8_t REACH[5] = {3, 2, 2, 1, 1};
    const uint32_t big = in > out ? in : out;
    uint64_t cap = (2 * (uint64_t)REACH[filter] * big + out - 1) / out + 3; /* the longest span possible */
    size_t at = 0;
    uint32_t i, j;
    int64_t *raw;
    memset(a, 0, sizeof *a);
    if (cap > in) cap = in;
    a->s = (span *)aim_array(out, sizeof *a->s, 0);
    a->w = (int32_t *)aim_array(cap * out, sizeof *a->w, 0);
    raw = (int64_t *)aim_array(cap, sizeof *raw, 0);
    if (!a->s || !a->w || !raw) {
        aim_free(raw);
        return AIMG_ERR_NOMEM;
    }
    for (i = 0; i < out; i++) {
        span *const s = &a->s[i];
        int64_t sum = 0, run = 0;
        int32_t had = 0;
        int sh = 0;
        if (filter == AIMG_FILTER_BOX) { /* how much of each sample [j, j + 1) is in [i, i + 1) in / out */
            const uint64_t lo = (uint64_t)i * in, hi = lo + in;
            s->from = (uint32_t)(lo / out);
            s->n = (uint32_t)((hi + out - 1) / out) - s->from;
            for (j = 0; j < s->n; j++) {
                const uint64_t l = ((uint64_t)s->from + j) * out, h = l + out;
                raw[j] = (int64_t)((h < hi ? h : hi) - (l > lo ? l : lo));
            }
        } else { /* centers are at 2 j + 1 and (2 i + 1) in / out, in halves of a sample */
            const int64_t c = (2 * (int64_t)i + 1) * in, reach = 2 * (int64_t)REACH[filter] * big, step = 2 * (int64_t)out;
            int64_t l = (c - reach) / step - 1, h = (c + reach) / step + 1;
            if (l < 0) l = 0;
            if (h > (int64_t)in) h = in;
            while (l + 1 < h && c - (l * step + out) >= reach) l++;
            while (l + 1 < h && (h * step - out) - c >= reach) h--;
            s->from = (uint32_t)l;
            s->n = (uint32_t)(h - l);
            for (j = 0; j < s->n; j++) raw[j] = kernel(filter, ((l + j) * step + out - c) * 32768 / big);
        }
        for (j = 0; j < s->n; j++) sum += raw[j];
        while (sum >> sh > (int64_t)1 << 38) sh++;
        s->at = at;
        for (j = 0; j < s->n; j++) { /* rounded running sums: the weights add up to exactly one */
            int32_t now;
            run += raw[j];
            now = (int32_t)((run >> sh) * (1 << WBITS) / (sum >> sh));
            a->w[at++] = now - had;
            had = now;
        }
        if (s->n > a->most) a->most = s->n;
    }
    aim_free(raw);
    return AIMG_OK;
}
static void free_axis(axis *a) {
    aim_free(a->s);
    aim_free(a->w);
}

/* ------------------------------------------------------------------ resizing */

typedef struct sizer {
    axis x, y;
    uint32_t w;        /* of the result */
    unsigned ch;       /* channels; the last one is alpha when there is one */
    int alpha, linear;
    uint16_t *in;      /* a source row, prepared */
    int32_t *rows;     /* rows after the horizontal pass */
    int64_t *acc;      /* rows being added up */
    uint8_t back[4096]; /* linear light to sRGB */
} sizer;

static void load_row(const sizer *z, const uint8_t *s, uint32_t w) {
    const unsigned colors = z->ch - (z->alpha != 0);
    uint16_t *d = z->in;
    unsigned c;
    for (; w; w--, s += z->ch, d += z->ch) {
        const unsigned a = z->alpha ? s[colors] : 255;
        for (c = 0; c < colors; c++) d[c] = z->linear ? SRGB_LINEAR[s[c]] : (uint16_t)(s[c] * 257);
        if (a != 255)
            for (c = 0; c < colors; c++) d[c] = (uint16_t)((d[c] * a + 127) / 255);
        if (z->alpha) d[colors] = (uint16_t)(a * 257);
    }
}

AIM_INLINE void across_n(const sizer *z, int32_t *d, const unsigned ch) {
    uint32_t x, j;
    unsigned c;
    for (x = 0; x < z->w; x++, d += ch) {
        const span *const s = &z->x.s[x];
        const uint16_t *p = z->in + (size_t)s->from * ch;
        const int32_t *const w = z->x.w + s->at;
        int64_t v[4] = {HALF, HALF, HALF, HALF};
        for (j = 0; j < s->n; j++, p += ch)
            for (c = 0; c < ch; c++) v[c] += (int64_t)w[j] * p[c];
        for (c = 0; c < ch; c++) d[c] = (int32_t)(v[c] >> WBITS);
    }
}
static void across(const sizer *z, int32_t *d) {
    if (z->ch == 4) across_n(z, d, 4);
    else if (z->ch == 3) across_n(z, d, 3);
    else if (z->ch == 2) across_n(z, d, 2);
    else across_n(z, d, 1);
}

static void add_row(int64_t *acc, const int32_t *row, size_t n, int32_t w) {
    size_t i;
    for (i = 0; i < n; i++) acc[i] += (int64_t)w * row[i];
}

AIM_INLINE uint32_t settle(int64_t v, uint32_t most) {
    v = (v + HALF) >> WBITS;
    return v < 0 ? 0 : v > (int64_t)most ? most : (uint32_t)v;
}

static void store_row(const sizer *z, const int64_t *v, uint8_t *d) {
    const unsigned colors = z->ch - (z->alpha != 0);
    uint32_t x;
    unsigned c;
    for (x = 0; x < z->w; x++, v += z->ch, d += z->ch) {
        uint32_t a = 65535;
        if (z->alpha) {
            a = settle(v[colors], 65535);
            d[colors] = (uint8_t)((a * 255 + 32768) >> 16);
            if (!d[colors]) { /* nothing to see: no color either */
                memset(d, 0, colors);
                continue;
            }
        }
        for (c = 0; c < colors; c++) {
            uint32_t k = settle(v[c], a);
            if (a != 65535) k = (k * 65535 + a / 2) / a;
            d[c] = z->linear ? z->back[k >> 4] : (uint8_t)((k * 255 + 32768) >> 16);
        }
    }
}

static int resample(const aimg_image *s, aimg_image *o, int filter, int linear) {
    sizer *const z = (sizer *)aim_calloc(sizeof *z);
    size_t n;
    uint32_t y, i, k, ring = 1;
    int rc = AIMG_ERR_NOMEM;
    if (!z) return rc;
    z->w = o->w;
    z->ch = aimg_pixel_size(s->pixfmt);
    z->alpha = aim_has_alpha(s->pixfmt);
    z->linear = linear && s->pixfmt != AIMG_PIX_CMYK8 && s->pixfmt != AIMG_PIX_YCBCR8;
    n = (size_t)o->w * z->ch;
    for (i = k = 0; i < 4096; i++) {
        while (k < 255 && 32 * i + 16 > (uint32_t)SRGB_LINEAR[k] + SRGB_LINEAR[k + 1]) k++;
        z->back[i] = (uint8_t)k;
    }
    if (make_axis(&z->x, s->w, o->w, filter) || make_axis(&z->y, s->h, o->h, filter)) goto done;
    if (!(z->in = (uint16_t *)aim_array((uint64_t)s->w * z->ch, sizeof *z->in, 0))) goto done;
    if (o->h > s->h) { /* few source rows make a row: keep those */
        ring = z->y.most;
        z->rows = (int32_t *)aim_array((uint64_t)n * ring, sizeof *z->rows, 0);
        z->acc = (int64_t *)aim_array(n, sizeof *z->acc, 0);
        if (!z->rows || !z->acc) goto done;
        for (y = k = 0; y < o->h; y++) {
            const span *const t = &z->y.s[y];
            memset(z->acc, 0, n * sizeof *z->acc);
            for (; k < t->from + t->n; k++) {
                load_row(z, s->pixels + k * s->stride, s->w);
                across(z, z->rows + n * (k % ring));
            }
            for (i = 0; i < t->n; i++) add_row(z->acc, z->rows + n * ((t->from + i) % ring), n, z->y.w[t->at + i]);
            store_row(z, z->acc, o->pixels + y * o->stride);
        }
    } else { /* a source row is a part of few rows: add it to those */
        uint32_t lo = 0;
        for (y = k = 0; y < o->h; y++) {
            while (k < o->h && z->y.s[k].from < z->y.s[y].from + z->y.s[y].n) k++;
            if (k - y > ring) ring = k - y;
        }
        z->rows = (int32_t *)aim_array(n, sizeof *z->rows, 0);
        z->acc = (int64_t *)aim_array((uint64_t)n * ring, sizeof *z->acc, 1);
        if (!z->rows || !z->acc) goto done;
        for (y = 0; y < s->h && lo < o->h; y++) {
            load_row(z, s->pixels + y * s->stride, s->w);
            across(z, z->rows);
            for (i = lo; i < o->h && z->y.s[i].from <= y; i++) add_row(z->acc + n * (i % ring), z->rows, n, z->y.w[z->y.s[i].at + (y - z->y.s[i].from)]);
            for (; lo < o->h && z->y.s[lo].from + z->y.s[lo].n == y + 1; lo++) {
                store_row(z, z->acc + n * (lo % ring), o->pixels + lo * o->stride);
                memset(z->acc + n * (lo % ring), 0, n * sizeof *z->acc);
            }
        }
    }
    rc = AIMG_OK;
done:
    aim_free(z->acc);
    aim_free(z->rows);
    aim_free(z->in);
    free_axis(&z->x);
    free_axis(&z->y);
    aim_free(z);
    return rc;
}

/* v * num / den, rounded, at least 1 */
static uint32_t in_ratio(uint32_t v, uint32_t num, uint32_t den) {
    const uint64_t r = ((uint64_t)v * num + den / 2) / den;
    return r < 1 ? 1 : r > 0x7fffffff ? 0x7fffffff : (uint32_t)r;
}

int aimg_resize(const aimg_image *src, uint32_t w, uint32_t h, int mode, int filter, int flags, aimg_image *out) {
    aimg_image v;
    uint32_t x, y;
    int rc;
    if (out && out != src) memset(out, 0, sizeof *out);
    if (!out || out == src || !aim_image_ok(src) || (!w && !h) || filter < 0 || filter > AIMG_FILTER_NEAREST || mode < 0 || mode > AIMG_FIT_COVER ||
        (flags & ~AIMG_RESIZE_SRGB) || (mode == AIMG_FIT_COVER && (!w || !h)))
        return AIMG_ERR_ARG;
    v = *src;
    if (!w || (h && mode == AIMG_FIT_INSIDE && (uint64_t)v.w * h <= (uint64_t)v.h * w)) {
        w = in_ratio(h, v.w, v.h);
    } else if (!h || mode == AIMG_FIT_INSIDE) {
        h = in_ratio(w, v.h, v.w);
    } else if (mode == AIMG_FIT_COVER) {
        if ((uint64_t)v.w * h > (uint64_t)v.h * w) {
            v.w = aim_min(in_ratio(w, v.h, h), v.w);
            v.pixels += (size_t)((src->w - v.w) / 2) * aimg_pixel_size(v.pixfmt);
        } else {
            v.h = aim_min(in_ratio(h, v.w, w), v.h);
            v.pixels += (src->h - v.h) / 2 * v.stride;
        }
    }
    if (w == v.w && h == v.h) return aimg_crop(&v, 0, 0, w, h, out);
    if (w > 1u << 30 || h > 1u << 30 || v.w > 1u << 30 || v.h > 1u << 30) return AIMG_ERR_LIMIT;
    if ((rc = aim_image_make(out, w, h, v.pixfmt)) != 0) return rc;
    out->flags = src->flags;
    if (filter != AIMG_FILTER_NEAREST) {
        if ((rc = resample(&v, out, filter, !(flags & AIMG_RESIZE_SRGB))) != 0) aimg_image_free(out);
        return rc;
    }
    for (y = 0; y < h; y++) {
        const uint8_t *const s = v.pixels + (size_t)((2 * (uint64_t)y + 1) * v.h / (2 * (uint64_t)h)) * v.stride;
        const unsigned per = aimg_pixel_size(v.pixfmt);
        uint8_t *d = out->pixels + y * out->stride;
        for (x = 0; x < w; x++, d += per) memcpy(d, s + (size_t)((2 * (uint64_t)x + 1) * v.w / (2 * (uint64_t)w)) * per, per);
    }
    return AIMG_OK;
}

/* ------------------------------------------------------------------ geometry */

int aimg_crop(const aimg_image *src, uint32_t x, uint32_t y, uint32_t w, uint32_t h, aimg_image *out) {
    unsigned per;
    uint32_t i;
    int rc;
    if (out && out != src) memset(out, 0, sizeof *out);
    if (!out || out == src || !aim_image_ok(src) || !w || !h || x >= src->w || y >= src->h || w > src->w - x || h > src->h - y) return AIMG_ERR_ARG;
    if ((rc = aim_image_make(out, w, h, src->pixfmt)) != 0) return rc;
    out->flags = src->flags;
    per = aimg_pixel_size(src->pixfmt);
    for (i = 0; i < h; i++) memcpy(out->pixels + i * out->stride, src->pixels + ((size_t)y + i) * src->stride + (size_t)x * per, out->stride);
    return AIMG_OK;
}

int aimg_orient(const aimg_image *src, int o, aimg_image *out) {
    /* what to do for 1 to 8: 1 mirror x, 2 mirror y (of the source), 4 swap the axes */
    static const uint8_t HOW[9] = {0, 0, 1, 3, 2, 4, 6, 7, 5};
    enum { TILE = 64 };
    ptrdiff_t dx, dy;
    const uint8_t *from;
    uint32_t x, y, tx, ty;
    unsigned per, how;
    int rc;
    if (out && out != src) memset(out, 0, sizeof *out);
    if (!out || out == src || !aim_image_ok(src) || o < 1 || o > 8) return AIMG_ERR_ARG;
    how = HOW[o];
    if ((rc = aim_image_make(out, how & 4 ? src->h : src->w, how & 4 ? src->w : src->h, src->pixfmt)) != 0) return rc;
    out->flags = src->flags;
    per = aimg_pixel_size(src->pixfmt);
    from = src->pixels + (how & 1 ? (size_t)(src->w - 1) * per : 0) + (how & 2 ? (src->h - 1) * src->stride : 0);
    dx = how & 1 ? -(ptrdiff_t)per : (ptrdiff_t)per; /* one to the right in the source, one down */
    dy = how & 2 ? -(ptrdiff_t)src->stride : (ptrdiff_t)src->stride;
    if (how & 4) { /* one to the right in the result is one down in the source */
        const ptrdiff_t t = dx;
        dx = dy, dy = t;
    }
    for (ty = 0; ty < out->h; ty += TILE)
        for (tx = 0; tx < out->w; tx += TILE)
            for (y = ty; y < out->h && y < ty + TILE; y++) {
                uint8_t *d = out->pixels + y * out->stride + (size_t)tx * per;
                const uint8_t *const s = from + (ptrdiff_t)y * dy;
                for (x = tx; x < out->w && x < tx + TILE; x++, d += per) {
                    const uint8_t *const q = s + (ptrdiff_t)x * dx;
                    d[0] = q[0];
                    if (per > 1) d[1] = q[1];
                    if (per > 2) d[2] = q[2];
                    if (per > 3) d[3] = q[3];
                }
            }
    return AIMG_OK;
}

int aimg_rotate(const aimg_image *src, int degrees, aimg_image *out) {
    const int o = degrees == 0 ? 1 : degrees == 90 ? 6 : degrees == 180 ? 3 : degrees == 270 ? 8 : 0;
    return aimg_orient(src, o, out);
}
int aimg_flip(const aimg_image *src, int horizontal, int vertical, aimg_image *out) {
    return aimg_orient(src, horizontal ? (vertical ? 3 : 2) : vertical ? 4 : 1, out);
}

int aimg_pad(const aimg_image *src, uint32_t w, uint32_t h, const uint8_t rgba[4], aimg_image *out) {
    aimg_image t, one, fill;
    uint32_t x, y;
    uint8_t color[4];
    size_t left, top;
    unsigned per;
    int rc, fmt;
    if (out && out != src) memset(out, 0, sizeof *out);
    if (!out || out == src || !aim_image_ok(src) || !rgba || w < src->w || h < src->h) return AIMG_ERR_ARG;
    fmt = src->pixfmt;
    if ((fmt == AIMG_PIX_GRAY8 || fmt == AIMG_PIX_GRAYA8) && (rgba[0] != rgba[1] || rgba[1] != rgba[2])) fmt += 2; /* RGB8, RGBA8 */
    if (rgba[3] != 255 && !aim_has_alpha(fmt)) fmt = fmt == AIMG_PIX_GRAY8 ? AIMG_PIX_GRAYA8 : AIMG_PIX_RGBA8;
    memset(&one, 0, sizeof one);
    memcpy(color, rgba, 4);
    one.w = one.h = 1, one.stride = 4, one.pixfmt = AIMG_PIX_RGBA8, one.pixels = color;
    memset(&t, 0, sizeof t);
    if ((rc = aimg_convert_pixfmt(&one, fmt, 0, &fill)) != 0) return rc;
    if (!(rc = aimg_convert_pixfmt(src, fmt, 0, &t)) && !(rc = aim_image_make(out, w, h, fmt))) {
        per = aimg_pixel_size(fmt);
        out->flags = src->flags;
        for (x = 0; x < w; x++) memcpy(out->pixels + (size_t)x * per, fill.pixels, per);
        for (y = 1; y < h; y++) memcpy(out->pixels + y * out->stride, out->pixels, out->stride);
        left = (size_t)((w - src->w) / 2) * per, top = (h - src->h) / 2;
        for (y = 0; y < t.h; y++) memcpy(out->pixels + (top + y) * out->stride + left, t.pixels + y * t.stride, t.stride);
    }
    aimg_image_free(&t);
    aimg_image_free(&fill);
    return rc;
}

/* ------------------------------------------------------------------ pixel formats */

AIM_INLINE uint8_t luma(const uint8_t *p) { return (uint8_t)((19595u * p[0] + 38470u * p[1] + 7471u * p[2] + 32768) >> 16); }

/* YCbCr, full range: BT.601, BT.709 */
static const int32_t TO_YCC[2][9] = {{19595, 38470, 7471, -11059, -21709, 32768, 32768, -27439, -5329}, {13933, 46871, 4732, -7509, -25259, 32768, 32768, -29763, -3005}};
static const int32_t OF_YCC[2][4] = {{91881, -22554, -46802, 116130}, {103206, -12276, -30679, 121609}};

static void to_rgba(const uint8_t *s, int f, int bt709, uint32_t w, uint8_t *d) {
    const int32_t *const m = OF_YCC[bt709];
    if (f == AIMG_PIX_CMYK8) {
        for (; w; w--, s += 4, d += 4) {
            const unsigned light = 255u - s[3];
            int c;
            for (c = 0; c < 3; c++) d[c] = (uint8_t)(light - aim_div255(s[c] * light));
            d[3] = 255;
        }
    } else if (f == AIMG_PIX_YCBCR8) {
        for (; w; w--, s += 3, d += 4) {
            const int32_t y = s[0], cb = s[1] - 128, cr = s[2] - 128;
            d[0] = aim_clamp8(y + ((m[0] * cr + 32768) >> 16));
            d[1] = aim_clamp8(y + ((m[1] * cb + m[2] * cr + 32768) >> 16));
            d[2] = aim_clamp8(y + ((m[3] * cb + 32768) >> 16));
            d[3] = 255;
        }
    } else {
        aim_row_rgba(s, f, w, d);
    }
}

static void of_rgba(const uint8_t *s, int f, int bt709, uint32_t w, uint8_t *d) {
    const int32_t *const m = TO_YCC[bt709];
    const unsigned per = aimg_pixel_size(f);
    for (; w; w--, s += 4, d += per) switch (f) {
        case AIMG_PIX_GRAYA8: d[1] = s[3]; /* fall through */
        case AIMG_PIX_GRAY8: d[0] = luma(s); break;
        case AIMG_PIX_RGBA8: d[3] = s[3]; /* fall through */
        case AIMG_PIX_RGB8: d[0] = s[0], d[1] = s[1], d[2] = s[2]; break;
        case AIMG_PIX_BGRA8: d[3] = s[3]; /* fall through */
        case AIMG_PIX_BGR8: d[0] = s[2], d[1] = s[1], d[2] = s[0]; break;
        case AIMG_PIX_CMYK8: {
            const unsigned top = s[0] > s[1] ? (s[0] > s[2] ? s[0] : s[2]) : s[1] > s[2] ? s[1] : s[2]; /* 255 - black */
            unsigned c;
            for (c = 0; c < 3; c++) d[c] = (uint8_t)(top ? ((top - s[c]) * 255 + top / 2) / top : 0);
            d[3] = (uint8_t)(255 - top);
            break;
        }
        default: {
            const int32_t r = s[0], g = s[1], b = s[2], mid = (128 << 16) + 32767;
            d[0] = (uint8_t)((m[0] * r + m[1] * g + m[2] * b + 32768) >> 16);
            d[1] = (uint8_t)((m[3] * r + m[4] * g + m[5] * b + mid) >> 16);
            d[2] = (uint8_t)((m[6] * r + m[7] * g + m[8] * b + mid) >> 16);
            break;
        }
        }
}

int aimg_convert_pixfmt(const aimg_image *src, int pixfmt, int flags, aimg_image *out) {
    const int bt709 = flags & AIMG_CONV_BT709;
    uint8_t *line = NULL;
    uint32_t y;
    int rc;
    if (out && out != src) memset(out, 0, sizeof *out);
    if (!out || out == src || !aim_image_ok(src) || !aimg_pixel_size(pixfmt) || (flags & ~AIMG_CONV_BT709)) return AIMG_ERR_ARG;
    if (pixfmt == src->pixfmt) return aimg_crop(src, 0, 0, src->w, src->h, out);
    if (!(line = (uint8_t *)aim_array(src->w, 4, 0))) return AIMG_ERR_NOMEM;
    if (!(rc = aim_image_make(out, src->w, src->h, pixfmt))) {
        out->flags = src->flags;
        for (y = 0; y < src->h; y++) {
            to_rgba(src->pixels + y * src->stride, src->pixfmt, bt709, src->w, line);
            of_rgba(line, pixfmt, bt709, src->w, out->pixels + y * out->stride);
        }
    }
    aim_free(line);
    return rc;
}

int aimg_flatten(const aimg_image *src, const uint8_t rgb[3], aimg_image *out) {
    uint8_t *line;
    uint32_t x, y;
    int rc, gray;
    if (out && out != src) memset(out, 0, sizeof *out);
    if (!out || out == src || !aim_image_ok(src) || !rgb) return AIMG_ERR_ARG;
    gray = (src->pixfmt == AIMG_PIX_GRAY8 || src->pixfmt == AIMG_PIX_GRAYA8) && rgb[0] == rgb[1] && rgb[1] == rgb[2];
    if (!(line = (uint8_t *)aim_array(src->w, 4, 0))) return AIMG_ERR_NOMEM;
    if (!(rc = aim_image_make(out, src->w, src->h, gray ? AIMG_PIX_GRAY8 : AIMG_PIX_RGB8))) {
        out->flags = src->flags;
        for (y = 0; y < src->h; y++) {
            uint8_t *d = out->pixels + y * out->stride;
            const uint8_t *s = line;
            to_rgba(src->pixels + y * src->stride, src->pixfmt, 0, src->w, line);
            for (x = 0; x < src->w; x++, s += 4) {
                const unsigned a = s[3];
                int c;
                for (c = 0; c < (gray ? 1 : 3); c++) *d++ = (uint8_t)aim_div255(s[c] * a + rgb[c] * (255 - a));
            }
        }
    }
    aim_free(line);
    return rc;
}

/* ------------------------------------------------------------------ perceptual hashes */

/* averages of exact areas: cols x rows cells (at most 32 x 32) of the gray picture on white, in 1/256 */
static int reduce(const aimg_image *img, uint32_t cols, uint32_t rows, uint32_t *cell) {
    static const uint8_t WHITE[3] = {255, 255, 255};
    const uint64_t area = (uint64_t)img->w * img->h;
    uint64_t sum[32 * 32], line[32];
    aimg_image flat;
    uint32_t x, y, cx, cy, i;
    int rc = aimg_flatten(img, WHITE, &flat);
    if (rc) return rc;
    memset(sum, 0, sizeof sum);
    for (y = 0; y < flat.h; y++) {
        uint8_t *const g = flat.pixels + y * flat.stride;
        if (flat.pixfmt != AIMG_PIX_GRAY8)
            for (x = 0; x < flat.w; x++) g[x] = luma(g + 3 * (size_t)x);
        for (cx = 0; cx < cols; cx++) { /* a cell is w wide, a pixel is cols wide */
            const uint64_t lo = (uint64_t)cx * flat.w, hi = lo + flat.w;
            uint64_t s = 0;
            for (x = (uint32_t)(lo / cols); (uint64_t)x * cols < hi; x++) {
                const uint64_t l = (uint64_t)x * cols, h = l + cols;
                s += g[x] * ((h < hi ? h : hi) - (l > lo ? l : lo));
            }
            line[cx] = s;
        }
        for (cy = (uint32_t)((uint64_t)y * rows / flat.h); cy < rows && (uint64_t)cy * flat.h < ((uint64_t)y + 1) * rows; cy++) {
            const uint64_t lo = (uint64_t)cy * flat.h, hi = lo + flat.h, l = (uint64_t)y * rows, h = l + rows;
            const uint64_t part = (h < hi ? h : hi) - (l > lo ? l : lo);
            for (cx = 0; cx < cols; cx++) sum[cy * cols + cx] += line[cx] * part;
        }
    }
    for (i = 0; i < cols * rows; i++) cell[i] = (uint32_t)((sum[i] * 256 + area / 2) / area);
    aimg_image_free(&flat);
    return AIMG_OK;
}

int aimg_dhash(const aimg_image *img, uint64_t *hash) {
    uint32_t c[9 * 8];
    unsigned i;
    int rc;
    if (!hash || !aim_image_ok(img)) return AIMG_ERR_ARG;
    if ((rc = reduce(img, 9, 8, c)) != 0) return rc;
    for (*hash = 0, i = 0; i < 64; i++) *hash = *hash << 1 | (c[i / 8 * 9 + i % 8 + 1] > c[i / 8 * 9 + i % 8]);
    return AIMG_OK;
}

static int32_t cosine(unsigned k) { /* cos(pi k / 64) */
    k &= 127;
    if (k > 64) k = 128 - k;
    return k > 32 ? -COS64[64 - k] : COS64[k];
}

int aimg_phash(const aimg_image *img, uint64_t *hash) {
    uint32_t c[32 * 32];
    int64_t t[8][32], f[64], s[64];
    unsigned u, v, x, i, k;
    int rc;
    if (!hash || !aim_image_ok(img)) return AIMG_ERR_ARG;
    if ((rc = reduce(img, 32, 32, c)) != 0) return rc;
    for (u = 0; u < 8; u++)
        for (v = 0; v < 32; v++)
            for (t[u][v] = 0, x = 0; x < 32; x++) t[u][v] += (int64_t)c[32 * v + x] * cosine((2 * x + 1) * u);
    for (v = 0; v < 8; v++)
        for (u = 0; u < 8; u++) {
            int64_t d = 0;
            for (x = 0; x < 32; x++) d += t[u][x] * cosine((2 * x + 1) * v);
            f[8 * v + u] = d;
        }
    for (i = 0; i < 64; i++) { /* sorted, for the median */
        for (k = i; k && s[k - 1] > f[i]; k--) s[k] = s[k - 1];
        s[k] = f[i];
    }
    for (*hash = 0, i = 0; i < 64; i++) *hash = *hash << 1 | (2 * f[i] > s[31] + s[32]);
    return AIMG_OK;
}

int aimg_hamming64(uint64_t a, uint64_t b) {
    int n = 0;
    for (a ^= b; a; a &= a - 1) n++;
    return n;
}
