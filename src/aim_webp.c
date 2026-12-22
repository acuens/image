/*
 * aim_webp.c - WebP (RFC 9649): the RIFF container with alpha, metadata and the first picture of an
 * animation, and VP8L, the lossless format, both ways. VP8, the lossy one, is in aim_vp8.c.
 *
 * VP8L decoder: four transforms, color cache, meta prefix codes, 2D distances. Tables are as large as
 * their codes need; all of them together have a limit.
 *
 * VP8L encoder: a palette for up to 256 colors, else green subtracted from red and blue and a
 * predictor for each tile, whatever makes the smaller file. Matches come from hash chains, the way
 * through them from dynamic programming with the costs of the codes of the round before.
 */
#include "aim_internal.h"

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
enum { LENGTHS = 24, DISTANCES = 40, GREENS = 256 + LENGTHS, MAX_CACHE = 11, PREDICT = 0, CROSS = 1, SUBTRACT = 2, INDEX = 3 };

/* distance codes 1 to 120: 16 times the rows up + 8 - the pixels to the left */
static const uint8_t NEAR[120] = {
    24, 7, 23, 25, 40, 6, 39, 41, 22, 26, 38, 42, 56, 5, 55, 57, 21, 27, 54, 58, 37, 43, 72, 4, 71, 73, 20, 28, 53, 59, 70, 74, 36, 44, 88,
    69, 75, 52, 60, 3, 87, 89, 19, 29, 86, 90, 35, 45, 68, 76, 85, 91, 51, 61, 104, 2, 103, 105, 18, 30, 102, 106, 34, 46, 84, 92, 67, 77,
    101, 107, 50, 62, 120, 1, 119, 121, 83, 93, 17, 31, 100, 108, 66, 78, 118, 122, 33, 47, 117, 123, 49, 63, 99, 109, 82, 94, 0, 116, 124,
    65, 79, 16, 32, 98, 110, 48, 115, 125, 81, 95, 64, 114, 126, 97, 111, 80, 113, 127, 96, 112
};
/* the order code lengths of code lengths are stored in */
static const uint8_t ORDER[19] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

/* ------------------------------------------------------------------ the container */

static int vp8l_head(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h, int *alpha) {
    uint32_t v;
    if (n < 5 || p[0] != 0x2f) return AIMG_ERR_CORRUPT;
    v = aim_le32(p + 1);
    *w = (v & 0x3fff) + 1;
    *h = (v >> 14 & 0x3fff) + 1;
    *alpha = v >> 28 & 1;
    return v >> 29 ? AIMG_ERR_UNSUPPORTED : AIMG_OK;
}

/* the first picture among the chunks of p; a file's metadata, too */
static int walk(const uint8_t *p, size_t n, aim_webp *w, int inside) {
    size_t at = 0;
    while (n - at >= 8) {
        const uint32_t tag = aim_be32(p + at), len = aim_le32(p + at + 4);
        const uint8_t *const s = p + at + 8;
        if (len > n - at - 8) return w->img && !inside ? AIMG_OK : AIMG_ERR_CORRUPT;
        at += 8 + (size_t)len;
        if (at < n) at += len & 1;
        if (tag == TAG('V', 'P', '8', 'L') || tag == TAG('V', 'P', '8', ' ')) {
            if (!w->img) w->img = s, w->img_n = len, w->lossless = tag == TAG('V', 'P', '8', 'L');
        } else if (tag == TAG('A', 'L', 'P', 'H')) {
            if (!w->alph && !w->img) w->alph = s, w->alph_n = len;
        } else if (inside) {
            continue;
        } else if (tag == TAG('A', 'N', 'M', 'F')) {
            if (len < 16) return AIMG_ERR_CORRUPT;
            if (!w->frames++) {
                int rc;
                w->fx = 2 * aim_le24(s), w->fy = 2 * aim_le24(s + 3);
                w->fw = aim_le24(s + 6) + 1, w->fh = aim_le24(s + 9) + 1;
                if ((rc = walk(s + 16, len - 16, w, 1)) != 0) return rc;
                if (!w->img) return AIMG_ERR_CORRUPT;
            }
        } else if (tag == TAG('I', 'C', 'C', 'P')) {
            if (!w->icc) w->icc = s, w->icc_n = len;
        } else if (tag == TAG('E', 'X', 'I', 'F')) {
            if (!w->exif) w->exif = s, w->exif_n = len;
        } else if (tag == TAG('X', 'M', 'P', ' ')) {
            if (!w->xmp) w->xmp = s, w->xmp_n = len;
        }
    }
    return AIMG_OK;
}

int aim_webp_parse(const uint8_t *p, size_t n, aim_webp *w) {
    uint32_t size, iw, ih;
    int rc, a = 0;
    memset(w, 0, sizeof *w);
    if (n < 20 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WEBP", 4)) return AIMG_ERR_CORRUPT;
    size = aim_le32(p + 4);
    if (size < 12 || size > n - 8) return AIMG_ERR_CORRUPT;
    w->end = (size_t)size + 8;
    if (aim_be32(p + 12) == TAG('V', 'P', '8', 'X')) {
        if (w->end < 30 || aim_le32(p + 16) < 10) return AIMG_ERR_CORRUPT;
        w->extended = 1;
        w->flags = p[20];
        w->w = aim_le24(p + 24) + 1;
        w->h = aim_le24(p + 27) + 1;
    }
    if ((rc = walk(p + 12, w->end - 12, w, 0)) != 0) return rc;
    if (!w->img) return AIMG_ERR_CORRUPT;
    rc = w->lossless ? vp8l_head(w->img, w->img_n, &iw, &ih, &a) : aim_vp8_size(w->img, w->img_n, &iw, &ih);
    if (rc) return rc;
    if (w->lossless) w->alph = NULL;
    w->alpha = a || w->alph || (w->flags & 0x10);
    if (!w->extended) w->w = iw, w->h = ih;
    if (!w->frames) w->fw = w->w, w->fh = w->h;
    if (iw != w->fw || ih != w->fh || w->fx + (uint64_t)w->fw > w->w || w->fy + (uint64_t)w->fh > w->h) return AIMG_ERR_CORRUPT;
    return AIMG_OK;
}

/* ------------------------------------------------------------------ VP8L decoder */

typedef struct group { /* green with lengths and cache, red, blue, alpha, distance */
    uint32_t at[5];
    uint8_t root[5];
} group;

typedef struct ldec {
    const uint8_t *p, *end;
    uint64_t acc;
    unsigned n, pad; /* bits in acc; how many of all bits were never there */
    uint64_t budget; /* bytes of tables still allowed */
} ldec;

typedef struct tables { /* entries: symbol << 8 | length, or offset << 8 | 0x80 | bits of a second table */
    uint32_t *t;
    size_t n, cap;
} tables;

AIM_INLINE void need(ldec *d) { /* 56 bits at least */
    if (AIM_LIKELY(d->end - d->p >= 8)) {
        const uint64_t v = aim_le32(d->p) | (uint64_t)aim_le32(d->p + 4) << 32;
        d->acc |= v << d->n;
        d->p += (63 - d->n) >> 3;
        d->n |= 56;
        return;
    }
    for (; d->n <= 56; d->n += 8) {
        if (d->p < d->end) d->acc |= (uint64_t)*d->p++ << d->n;
        else d->pad += 8;
    }
}
AIM_INLINE uint32_t take(ldec *d, unsigned k) { /* k <= 31 */
    const uint32_t v = (uint32_t)d->acc & ((1u << k) - 1);
    d->acc >>= k;
    d->n -= k;
    return v;
}
static uint32_t bits(ldec *d, unsigned k) {
    need(d);
    return take(d, k);
}
static int over(const ldec *d) { return d->pad > d->n; }

AIM_INLINE uint32_t symbol(ldec *d, const uint32_t *t, unsigned root) {
    uint32_t v = t[(uint32_t)d->acc & ((1u << root) - 1)];
    if (AIM_UNLIKELY(v & 0x80)) v = t[(v >> 8) + ((uint32_t)(d->acc >> root) & ((1u << (v & 15)) - 1))];
    take(d, v & 15);
    return v >> 8;
}

static uint32_t reverse(uint32_t v, unsigned k) {
    uint32_t r = 0;
    for (; k; k--, v >>= 1) r = r << 1 | (v & 1);
    return r;
}

/* room for n more entries, or an error */
static int grow(ldec *d, tables *ts, size_t n) {
    size_t cap = ts->cap * 2 + n;
    uint32_t *q;
    if (ts->cap - ts->n >= n) return AIMG_OK;
    if (cap < 2048) cap = 2048;
    if ((uint64_t)(cap - ts->cap) * 4 > d->budget) return AIMG_ERR_LIMIT;
    if (cap > AIM_ALLOC_MAX / 4 || !(q = (uint32_t *)aim_realloc(ts->t, cap * 4))) return AIMG_ERR_NOMEM;
    d->budget -= (uint64_t)(cap - ts->cap) * 4;
    ts->t = q, ts->cap = cap;
    return AIMG_OK;
}

/* a table for n code lengths (0 to 15) at the end of ts */
static int make_table(ldec *d, tables *ts, const uint8_t *lens, unsigned n, uint32_t *at, uint8_t *root_bits) {
    uint16_t sorted[GREENS + (1 << MAX_CACHE)];
    uint32_t count[16], place[16], left = 0, i, k, used = 0, top = 0, root, code = 0, prefix = 0xffffffffu;
    uint32_t *sub = NULL;
    unsigned sub_bits = 0;
    int rc;
    memset(count, 0, sizeof count);
    for (i = 0; i < n; i++) count[lens[i]]++;
    for (k = 1; k < 16; k++) {
        place[k] = used;
        used += count[k];
        left += count[k] << (15 - k);
        if (count[k]) top = k;
    }
    if (!used || (used > 1 && left != 1u << 15)) return AIMG_ERR_CORRUPT; /* nothing, codes left over, or too many */
    for (i = 0; i < n; i++)
        if (lens[i]) sorted[place[lens[i]]++] = (uint16_t)i;
    root = used == 1 ? 0 : top < 8 ? top : 8;
    *at = (uint32_t)ts->n;
    *root_bits = (uint8_t)root;
    if ((rc = grow(d, ts, (size_t)1 << root)) != 0) return rc;
    ts->n += (size_t)1 << root;
    if (used == 1) { /* no bits at all */
        ts->t[*at] = (uint32_t)sorted[0] << 8;
        return AIMG_OK;
    }
    for (i = 0, k = 1; k <= top; k++, code <<= 1)
        for (; count[k]; count[k]--, code++, i++) {
            const uint32_t r = reverse(code, k), e = (uint32_t)sorted[i] << 8 | k;
            uint32_t j;
            if (k <= root) {
                for (j = r; j < 1u << root; j += 1u << k) ts->t[*at + j] = e;
                continue;
            }
            if (code >> (k - 8) != prefix) { /* a second table, for the longest code that begins like this */
                int32_t room = 1 << (k - 8);
                unsigned len = k;
                for (;; len++, room <<= 1) {
                    room -= (int32_t)count[len];
                    if (room <= 0 || len == 15) break;
                }
                prefix = code >> (k - 8);
                sub_bits = len - 8;
                if ((rc = grow(d, ts, (size_t)1 << sub_bits)) != 0) return rc;
                ts->t[*at + (r & 255)] = (uint32_t)(ts->n - *at) << 8 | 0x80 | sub_bits;
                sub = ts->t + ts->n;
                ts->n += (size_t)1 << sub_bits;
            }
            for (j = r >> 8; j < 1u << sub_bits; j += 1u << (k - 8)) sub[j] = e;
        }
    return AIMG_OK;
}

static int read_code(ldec *d, tables *ts, unsigned n, uint32_t *at, uint8_t *root) {
    uint8_t lens[GREENS + (1 << MAX_CACHE)];
    memset(lens, 0, n);
    if (bits(d, 1)) { /* one or two symbols */
        const unsigned two = take(d, 1), a = take(d, take(d, 1) ? 8 : 1), b = two ? take(d, 8) : a;
        if (a >= n || b >= n) return AIMG_ERR_CORRUPT;
        lens[a] = lens[b] = 1;
    } else {
        uint8_t small[19];
        tables one;
        uint32_t i, k = take(d, 4) + 4, most = n, at1, prev = 8;
        uint8_t root1;
        int rc;
        memset(small, 0, sizeof small);
        for (i = 0; i < k; i++) small[ORDER[i]] = (uint8_t)bits(d, 3);
        if (bits(d, 1)) {
            most = 2 + 2 * take(d, 3);
            most = 2 + take(d, most);
            if (most > n) return AIMG_ERR_CORRUPT;
        }
        memset(&one, 0, sizeof one);
        if ((rc = make_table(d, &one, small, 19, &at1, &root1)) != 0) {
            aim_free(one.t);
            return rc;
        }
        for (i = 0; i < n && most && !over(d); most--) {
            uint32_t s, times = 1, v = 0;
            need(d);
            s = symbol(d, one.t, root1);
            if (s < 16) {
                v = s;
                if (s) prev = s;
            } else {
                times = s == 16 ? 3 + take(d, 2) : s == 17 ? 3 + take(d, 3) : 11 + take(d, 7);
                if (s == 16) v = prev;
            }
            if (times > n - i) {
                rc = AIMG_ERR_CORRUPT;
                break;
            }
            while (times--) lens[i++] = (uint8_t)v;
        }
        d->budget += one.cap * 4;
        aim_free(one.t);
        if (rc) return rc;
    }
    if (over(d)) return AIMG_ERR_CORRUPT;
    return make_table(d, ts, lens, n, at, root);
}

/* a length or distance by its prefix code */
AIM_INLINE uint32_t extend(ldec *d, uint32_t s) {
    const unsigned k = (s - 2) >> 1;
    return s < 4 ? s + 1 : ((2 + (s & 1)) << k) + take(d, k) + 1;
}

static uint32_t tiles(uint32_t n, unsigned k) { return (uint32_t)(((uint64_t)n + (1u << k) - 1) >> k); }

/* A picture of w x h values in an array of `room` (>= w * h). main: it may have groups of codes for
 * its regions. */
static int read_pixels(ldec *d, uint32_t w, uint32_t h, uint64_t room, int main, uint32_t **out) {
    const uint64_t total = (uint64_t)w * h;
    uint32_t *px = NULL, *map = NULL, cache[1 << MAX_CACHE], groups = 1, x = 0, y = 0, mask = 0xffffffffu;
    uint64_t at = 0;
    unsigned cache_bits = 0, map_bits = 0, i;
    group *g = NULL;
    const group *now = NULL;
    tables ts;
    int rc = AIMG_OK;
    memset(&ts, 0, sizeof ts);
    memset(cache, 0, sizeof cache);
    *out = NULL;
    if (bits(d, 1)) {
        cache_bits = take(d, 4);
        if (cache_bits < 1 || cache_bits > MAX_CACHE) return AIMG_ERR_CORRUPT;
    }
    if (main && bits(d, 1)) {
        const unsigned k = take(d, 3) + 2;
        const uint32_t mw = tiles(w, k), mh = tiles(h, k);
        uint64_t j;
        if ((rc = read_pixels(d, mw, mh, (uint64_t)mw * mh, 0, &map)) != 0) return rc;
        for (j = 0; j < (uint64_t)mw * mh; j++) {
            map[j] = map[j] >> 8 & 0xffff;
            if (map[j] >= groups) groups = map[j] + 1;
        }
        map_bits = k;
        mask = (1u << k) - 1;
    }
    rc = AIMG_ERR_NOMEM;
    if (!(g = (group *)aim_array(groups, sizeof *g, 0))) goto done;
    for (i = 0; i < groups; i++) {
        unsigned j;
        for (j = 0; j < 5; j++) {
            rc = read_code(d, &ts, j == 0 ? GREENS + (cache_bits ? 1u << cache_bits : 0) : j == 4 ? DISTANCES : 256, &g[i].at[j], &g[i].root[j]);
            if (rc) goto done;
        }
    }
    rc = AIMG_ERR_NOMEM;
    if (!(px = (uint32_t *)aim_array(room, 4, 0))) goto done;
    rc = AIMG_ERR_CORRUPT;
    now = g;
    while (at < total) {
        uint32_t s;
        if (!(x & mask) && map) now = &g[map[(size_t)(y >> map_bits) * tiles(w, map_bits) + (x >> map_bits)]];
        need(d);
        s = symbol(d, ts.t + now->at[0], now->root[0]);
        if (s < 256) {
            const uint32_t r = symbol(d, ts.t + now->at[1], now->root[1]);
            uint32_t b, a;
            need(d);
            b = symbol(d, ts.t + now->at[2], now->root[2]);
            a = symbol(d, ts.t + now->at[3], now->root[3]);
            px[at] = a << 24 | r << 16 | s << 8 | b;
        } else if (s < GREENS) {
            const uint32_t len = extend(d, s - 256);
            uint32_t dist, j;
            need(d);
            dist = extend(d, symbol(d, ts.t + now->at[4], now->root[4]));
            if (dist > 120) {
                dist -= 120;
            } else {
                const int64_t v = (int64_t)(NEAR[dist - 1] >> 4) * w + 8 - (NEAR[dist - 1] & 15);
                dist = v < 1 ? 1 : (uint32_t)v;
            }
            if (dist > at || len > total - at || over(d)) goto done;
            for (j = 0; j < len; j++) {
                px[at + j] = px[at + j - dist];
                if (cache_bits) cache[(px[at + j] * 0x1e35a7bdu) >> (32 - cache_bits)] = px[at + j];
            }
            at += len;
            x += len;
            while (x >= w) x -= w, y++;
            if ((x & mask) && map) now = &g[map[(size_t)(y >> map_bits) * tiles(w, map_bits) + (x >> map_bits)]];
            continue;
        } else {
            px[at] = cache[s - GREENS];
        }
        if (cache_bits) cache[(px[at] * 0x1e35a7bdu) >> (32 - cache_bits)] = px[at];
        at++;
        if (++x == w) {
            x = 0, y++;
            if (over(d)) goto done;
        }
    }
    if (!over(d)) rc = AIMG_OK;
done:
    aim_free(map);
    aim_free(g);
    d->budget += ts.cap * 4;
    aim_free(ts.t);
    if (rc) aim_free(px);
    else *out = px;
    return rc;
}

/* four channels at once */
AIM_INLINE uint32_t add(uint32_t a, uint32_t b) {
    return (((a & 0xff00ff00u) + (b & 0xff00ff00u)) & 0xff00ff00u) | (((a & 0xff00ffu) + (b & 0xff00ffu)) & 0xff00ffu);
}
AIM_INLINE uint32_t subtract(uint32_t a, uint32_t b) {
    return ((0x00ff00ffu + (a & 0xff00ff00u) - (b & 0xff00ff00u)) & 0xff00ff00u) | ((0xff00ff00u + (a & 0xff00ffu) - (b & 0xff00ffu)) & 0xff00ffu);
}
AIM_INLINE uint32_t average(uint32_t a, uint32_t b) { return (((a ^ b) & 0xfefefefeu) >> 1) + (a & b); }

AIM_INLINE uint32_t predict(unsigned mode, uint32_t l, uint32_t t, uint32_t tl, uint32_t tr) {
    uint32_t r = 0;
    int k, d = 0;
    switch (mode) {
    case 1: return l;
    case 2: return t;
    case 3: return tr;
    case 4: return tl;
    case 5: return average(average(l, tr), t);
    case 6: return average(l, tl);
    case 7: return average(l, t);
    case 8: return average(tl, t);
    case 9: return average(t, tr);
    case 10: return average(average(l, tl), average(t, tr));
    case 11: /* the one nearer to l + t - tl */
        for (k = 0; k < 32; k += 8) d += aim_abs((int)(t >> k & 255) - (int)(tl >> k & 255)) - aim_abs((int)(l >> k & 255) - (int)(tl >> k & 255));
        return d < 0 ? l : t; /* |p - l| is |t - tl| */
    case 12:
        for (k = 0; k < 32; k += 8) r |= (uint32_t)aim_clamp8((int)(l >> k & 255) + (int)(t >> k & 255) - (int)(tl >> k & 255)) << k;
        return r;
    case 13:
        l = average(l, t);
        for (k = 0; k < 32; k += 8) {
            const int a = (int)(l >> k & 255);
            r |= (uint32_t)aim_clamp8(a + (a - (int)(tl >> k & 255)) / 2) << k;
        }
        return r;
    default: return 0xff000000u;
    }
}

static void undo_predictor(uint32_t *p, uint32_t w, uint32_t h, const uint32_t *modes, unsigned k) {
    const uint32_t mw = tiles(w, k);
    uint32_t x, y;
    p[0] = add(p[0], 0xff000000u);
    for (x = 1; x < w; x++) p[x] = add(p[x], p[x - 1]);
    for (y = 1; y < h; y++) {
        const uint32_t *const m = modes + (size_t)(y >> k) * mw;
        const uint32_t *const up = p;
        p += w;
        p[0] = add(p[0], up[0]);
        for (x = 1; x < w;) {
            const unsigned mode = m[x >> k] >> 8 & 15;
            const uint32_t stop = aim_min(((x >> k) + 1) << k, w);
#define EACH(M) \
    case M: \
        for (; x < stop; x++) p[x] = add(p[x], predict(M, p[x - 1], up[x], up[x - 1], up[x + 1])); \
        break;
            switch (mode) { /* up[x + 1] of the last column is this row's first pixel, as the format wants */
                EACH(1) EACH(2) EACH(3) EACH(4) EACH(5) EACH(6) EACH(7) EACH(8) EACH(9) EACH(10) EACH(11) EACH(12) EACH(13)
            default:
                for (; x < stop; x++) p[x] = add(p[x], 0xff000000u);
            }
#undef EACH
        }
    }
}

AIM_INLINE int cross(uint32_t t, uint32_t c) { return ((int)(int8_t)t * (int8_t)c) >> 5; }

static void undo_cross(uint32_t *p, uint32_t w, uint32_t h, const uint32_t *mul, unsigned k) {
    uint32_t x, y;
    for (y = 0; y < h; y++, p += w)
        for (x = 0; x < w; x++) {
            const uint32_t m = mul[(size_t)(y >> k) * tiles(w, k) + (x >> k)], v = p[x];
            const uint32_t r = ((v >> 16) + (uint32_t)cross(m, v >> 8)) & 255;
            const uint32_t b = (v + (uint32_t)cross(m >> 8, v >> 8) + (uint32_t)cross(m >> 16, r)) & 255;
            p[x] = (v & 0xff00ff00u) | r << 16 | b;
        }
}

/* the pixels of a stream behind its header */
static int vp8l_pixels(const uint8_t *p, size_t n, uint32_t w, uint32_t h, uint64_t budget, uint32_t **out) {
    struct {
        unsigned type, k;
        uint32_t w, *data;
    } t[4];
    ldec d;
    uint32_t *px = NULL, cw = w, x, y;
    unsigned count = 0, seen = 0, i;
    int rc = AIMG_OK;
    memset(&d, 0, sizeof d);
    memset(t, 0, sizeof t);
    d.p = p, d.end = p + n;
    d.budget = budget;
    *out = NULL;
    while (!rc && bits(&d, 1)) {
        const unsigned type = take(&d, 2);
        if (seen >> type & 1) { /* each once: no more than four */
            rc = AIMG_ERR_CORRUPT;
            break;
        }
        seen |= 1u << type;
        t[count].type = type;
        t[count].w = cw;
        if (type == INDEX) {
            const uint32_t colors = take(&d, 8) + 1;
            uint32_t *pal;
            t[count].k = colors <= 2 ? 3 : colors <= 4 ? 2 : colors <= 16 ? 1 : 0;
            if (!(rc = read_pixels(&d, colors, 1, 256, 0, &pal))) {
                for (x = 1; x < colors; x++) pal[x] = add(pal[x], pal[x - 1]);
                memset(pal + colors, 0, (256 - colors) * sizeof *pal); /* an index behind the end: transparent black */
                t[count].data = pal;
            }
            cw = tiles(cw, t[count].k);
        } else if (type != SUBTRACT) {
            const unsigned k = take(&d, 3) + 2;
            t[count].k = k;
            rc = read_pixels(&d, tiles(cw, k), tiles(h, k), (uint64_t)tiles(cw, k) * tiles(h, k), 0, &t[count].data);
        }
        count++;
    }
    if (!rc) rc = read_pixels(&d, cw, h, (uint64_t)w * h, 1, &px);
    for (i = count; !rc && i-- > 0;) {
        const uint32_t *const data = t[i].data;
        const uint64_t all = (uint64_t)t[i].w * h;
        uint64_t j;
        if (t[i].type == PREDICT) {
            undo_predictor(px, t[i].w, h, data, t[i].k);
        } else if (t[i].type == CROSS) {
            undo_cross(px, t[i].w, h, data, t[i].k);
        } else if (t[i].type == SUBTRACT) {
            for (j = 0; j < all; j++) px[j] = (px[j] & 0xff00ff00u) | (((px[j] & 0xff00ffu) + (px[j] >> 8 & 255) * 0x10001u) & 0xff00ffu);
        } else { /* from the end: a row gets longer, never past what is still to be read */
            const unsigned k = t[i].k, width = 8 >> k, mask = (1u << width) - 1;
            const uint32_t pw = tiles(t[i].w, k);
            for (y = h; y-- > 0;)
                for (x = t[i].w; x-- > 0;) {
                    const uint32_t v = px[(size_t)y * pw + (x >> k)] >> 8 & 255;
                    px[(size_t)y * t[i].w + x] = data[v >> ((x & ((1u << k) - 1)) * width) & mask];
                }
        }
    }
    for (i = 0; i < count; i++) aim_free(t[i].data);
    if (rc) aim_free(px);
    else *out = px;
    return rc;
}

/* ------------------------------------------------------------------ decoding a file */

/* the alpha plane into every fourth byte of rgba */
static int read_alpha(const uint8_t *p, size_t n, uint32_t w, uint32_t h, uint64_t budget, uint8_t *rgba, size_t stride) {
    const unsigned method = n ? p[0] & 3 : 3, filter = n ? p[0] >> 2 & 3 : 0;
    uint32_t *px = NULL, x, y;
    int rc;
    if (method > 1) return AIMG_ERR_CORRUPT;
    if (!method && n - 1 < (uint64_t)w * h) return AIMG_ERR_CORRUPT;
    if (method && (rc = vp8l_pixels(p + 1, n - 1, w, h, budget, &px)) != 0) return rc;
    for (y = 0; y < h; y++) {
        uint8_t *const a = rgba + y * stride + 3;
        const uint8_t *const up = a - stride;
        for (x = 0; x < w; x++) {
            const size_t at = (size_t)y * w + x;
            const unsigned v = method ? px[at] >> 8 & 255 : p[1 + at];
            unsigned guess = 0;
            if (filter && (x || y)) {
                if (!y || (x && filter == 1)) guess = a[4 * (size_t)x - 4];
                else if (!x || filter == 2) guess = up[4 * (size_t)x];
                else guess = aim_clamp8(a[4 * (size_t)x - 4] + up[4 * (size_t)x] - up[4 * (size_t)x - 4]);
            }
            a[4 * (size_t)x] = (uint8_t)(v + guess);
        }
    }
    aim_free(px);
    return AIMG_OK;
}

int aim_webp_decode(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    aim_webp w;
    aimg_image f;
    uint32_t x, y;
    int rc = aim_webp_parse(p, n, &w), whole;
    if (rc) return rc;
    if ((rc = aim_check_size(&o->lim, w.w, w.h, 4)) != 0) return rc;
    memset(&f, 0, sizeof f);
    whole = w.fw == w.w && w.fh == w.h;
    if (w.lossless) {
        uint32_t *px;
        const int per = w.alpha || !whole ? 4 : 3;
        if ((rc = vp8l_pixels(w.img + 5, w.img_n - 5, w.fw, w.fh, o->lim.max_bytes, &px)) != 0) return rc;
        f.w = w.fw, f.h = w.fh, f.stride = (size_t)w.fw * (unsigned)per, f.pixfmt = per == 4 ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8;
        f.pixels = (uint8_t *)px;
        {
            const uint32_t solid = w.img[4] & 0x10 ? 0 : 0xff000000u; /* the header says whether alpha counts */
            uint8_t *d = f.pixels;
            uint64_t i;
            for (i = 0; i < (uint64_t)w.fw * w.fh; i++, d += per) {
                const uint32_t v = px[i] | solid;
                d[0] = (uint8_t)(v >> 16), d[1] = (uint8_t)(v >> 8), d[2] = (uint8_t)v;
                if (per == 4) d[3] = (uint8_t)(v >> 24);
            }
        }
    } else {
        const int per = w.alpha || !whole ? 4 : 3;
        if ((rc = aim_image_make(&f, w.fw, w.fh, per == 4 ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8)) != 0) return rc;
        rc = aim_vp8_decode(w.img, w.img_n, f.pixels, f.stride, f.w, f.h, (unsigned)per);
        if (!rc && per == 4) {
            if (w.alph) rc = read_alpha(w.alph, w.alph_n, f.w, f.h, o->lim.max_bytes, f.pixels, f.stride);
            else
                for (y = 0; y < f.h; y++)
                    for (x = 0; x < f.w; x++) f.pixels[y * f.stride + 4 * (size_t)x + 3] = 255;
        }
    }
    if (!rc && !whole && !(rc = aimg_image_new(img, w.w, w.h, AIMG_PIX_RGBA8))) {
        for (y = 0; y < f.h; y++) memcpy(img->pixels + ((size_t)w.fy + y) * img->stride + 4 * (size_t)w.fx, f.pixels + y * f.stride, f.stride);
        aimg_image_free(&f);
    } else {
        *img = f;
    }
    return rc;
}

/* ------------------------------------------------------------------ VP8L encoder */

#define WINDOW ((1u << 20) - 120) /* the farthest match */
enum { MAX_LEN = 4096, BLOCK = 65536, CHAIN = 48, LONG = 128 };

typedef struct bitw {
    aim_buf *b;
    uint64_t acc;
    unsigned n;
} bitw;

static void give(bitw *w, uint32_t v, unsigned k) { /* k <= 32 */
    w->acc |= (uint64_t)v << w->n;
    w->n += k;
    if (w->n >= 32) {
        aim_putle(w->b, (uint32_t)w->acc, 4);
        w->acc >>= 32;
        w->n -= 32;
    }
}
static void give_end(bitw *w) {
    aim_putle(w->b, (uint32_t)w->acc, (int)((w->n + 7) >> 3));
    w->acc = 0;
    w->n = 0;
}

/* one number for each symbol of the five codes: how often it is there, what it costs, its code */
typedef struct five {
    uint32_t g[GREENS + (1 << MAX_CACHE)], r[256], b[256], a[256], d[DISTANCES];
} five;

typedef struct lenc {
    bitw w;
    const uint32_t *px;
    uint32_t wide;
    size_t n, tokens;
    uint32_t *match, *token; /* for each pixel the best match, and the way chosen: 0 a pixel, else distance << 12 | length - 1 */
    uint32_t *head, *prev;
    unsigned cache_bits;
    five f, c;
    uint8_t code[128]; /* distance codes by rows up and pixels to the left */
    uint32_t len_cost[MAX_LEN];
    uint32_t cost[BLOCK + 1], from[BLOCK + 1];
    uint32_t cache[1 << MAX_CACHE];
} lenc;

/* a length or distance code v >= 1 as a symbol and extra bits */
AIM_INLINE uint32_t prefix(uint32_t v, unsigned *bits_, uint32_t *extra) {
    unsigned h;
    if (v-- < 5) {
        *bits_ = 0, *extra = 0;
        return v < 4 ? v : 4;
    }
    h = aim_high(v);
    *bits_ = h - 1;
    *extra = v & ((1u << (h - 1)) - 1);
    return 2 * h + (v >> (h - 1) & 1);
}
AIM_INLINE uint32_t plane_code(const lenc *e, uint32_t dist) {
    const uint32_t y = dist / e->wide, x = dist - y * e->wide;
    if (x <= 8 && y < 8) return e->code[16 * y + 8 - x];
    if (x + 8 > e->wide && y < 7) return e->code[16 * (y + 1) + 8 + (e->wide - x)];
    return dist + 120;
}

static void find_matches(lenc *e) {
    const uint32_t *const px = e->px;
    const size_t n = e->n;
    size_t i;
    memset(e->head, 255, sizeof *e->head << 16);
    for (i = 0; i < n; i++) {
        const uint32_t max = n - i < MAX_LEN ? (uint32_t)(n - i) : MAX_LEN, *const p = px + i, last = i ? e->match[i - 1] : 0;
        uint32_t best = 0, dist = 0, k, at = 0xffffffffu, tries;
        if (i + 1 < n) {
            const uint32_t h = ((p[0] * 0x9e3779b1u) ^ (p[1] * 0x85ebca6bu + (p[1] >> 15))) * 0xc2b2ae35u >> 16;
            at = e->head[h];
            e->prev[i & 0xfffff] = at;
            e->head[h] = (uint32_t)i;
        }
        if ((last & 0xfff) >= 64) { /* the rest of a long one */
            e->match[i] = last - 1;
            continue;
        }
        for (k = 0; k < 2; k++) {
            const uint32_t d = k ? 1 : e->wide;
            uint32_t len = 0;
            if (d > i) continue;
            while (len < max && p[len] == p[(ptrdiff_t)len - (ptrdiff_t)d]) len++;
            if (len > best) best = len, dist = d;
        }
        for (tries = CHAIN; tries && at != 0xffffffffu && i - at <= WINDOW && best < LONG && best < max; tries--, at = e->prev[at & 0xfffff]) {
            const uint32_t *const q = px + at;
            uint32_t len = 0;
            if (q[best] != p[best]) continue;
            while (len < max && p[len] == q[len]) len++;
            if (len > best) best = len, dist = (uint32_t)(i - at);
        }
        e->match[i] = best ? dist << 12 | (best - 1) : 0;
    }
}

AIM_INLINE uint32_t slot(const lenc *e, uint32_t v) { return (v * 0x1e35a7bdu) >> (32 - e->cache_bits); }
AIM_INLINE int cached(lenc *e, uint32_t v) { /* is it there; now it is */
    uint32_t *const c = &e->cache[slot(e, v)];
    if (*c == v) return 1;
    *c = v;
    return 0;
}

/* how often each symbol comes with the tokens and a cache of so many bits; the size in bits */
static uint64_t count(lenc *e, unsigned cache_bits) {
    size_t i, at;
    uint64_t sum = 0;
    unsigned k;
    five *const f = &e->f;
    memset(f, 0, sizeof *f);
    memset(e->cache, 0, sizeof e->cache);
    e->cache_bits = cache_bits;
    for (i = at = 0; i < e->tokens; i++) {
        const uint32_t t = e->token[i];
        if (!t) {
            const uint32_t v = e->px[at++];
            if (cache_bits && cached(e, v)) f->g[GREENS + slot(e, v)]++;
            else f->g[v >> 8 & 255]++, f->r[v >> 16 & 255]++, f->b[v & 255]++, f->a[v >> 24]++;
        } else {
            uint32_t len = (t & 0xfff) + 1, extra;
            f->g[256 + prefix(len, &k, &extra)]++;
            sum += k;
            f->d[prefix(plane_code(e, t >> 12), &k, &extra)]++;
            sum += k;
            for (; cache_bits && len; len--) cached(e, e->px[at++]);
            at += len;
        }
    }
    {
        static const uint16_t SIZE[5] = {GREENS + (1 << MAX_CACHE), 256, 256, 256, DISTANCES};
        const uint32_t *p = (const uint32_t *)f;
        for (k = 0; k < 5; p += SIZE[k++]) {
            uint64_t total = 0, part = 0;
            for (i = 0; i < SIZE[k]; i++)
                if (p[i]) total += p[i], part += (uint64_t)p[i] * aim_log2(p[i]), sum += 5;
            if (total) sum += (total * aim_log2((uint32_t)total) - part) >> 16;
        }
    }
    return sum;
}

static void costs_of(const uint32_t *f, unsigned n, uint32_t *c) { /* in 1/256 bits */
    uint32_t i, total = 0, all;
    for (i = 0; i < n; i++) total += f[i];
    all = aim_log2(total + 1);
    for (i = 0; i < n; i++) c[i] = f[i] ? (all - aim_log2(f[i])) >> 8 : (all >> 8) + 512;
}

/* the cheapest way through the pixels with the costs of the last count */
static void find_way(lenc *e) {
    const five *const c = &e->c;
    const unsigned greens = GREENS + (e->cache_bits ? 1u << e->cache_bits : 0);
    size_t at, out = 0;
    uint32_t i, k, extra;
    unsigned b;
    costs_of(e->f.g, greens, e->c.g);
    costs_of(e->f.r, 256, e->c.r);
    costs_of(e->f.b, 256, e->c.b);
    costs_of(e->f.a, 256, e->c.a);
    costs_of(e->f.d, DISTANCES, e->c.d);
    for (i = 0; i < MAX_LEN; i++) {
        e->len_cost[i] = c->g[256 + prefix(i + 1, &b, &extra)];
        e->len_cost[i] += b << 8;
    }
    memset(e->cache, 0, sizeof e->cache);
    for (at = 0; at < e->n;) {
        const uint32_t m = e->n - at < BLOCK ? (uint32_t)(e->n - at) : BLOCK;
        const uint32_t *const p = e->px + at, *const match = e->match + at;
        memset(e->cost, 255, ((size_t)m + 1) * sizeof *e->cost);
        e->cost[0] = 0;
        for (i = 0; i < m; i++) {
            const uint32_t v = p[i], t = match[i], base = e->cost[i];
            uint32_t cost;
            if (e->cache_bits && cached(e, v)) cost = base + c->g[GREENS + slot(e, v)];
            else cost = base + c->g[v >> 8 & 255] + c->r[v >> 16 & 255] + c->b[v & 255] + c->a[v >> 24];
            if (cost < e->cost[i + 1]) e->cost[i + 1] = cost, e->from[i + 1] = 0;
            if (t) {
                const uint32_t len = aim_min((t & 0xfff) + 1, m - i);
                cost = base + c->d[prefix(plane_code(e, t >> 12), &b, &extra)];
                cost += b << 8;
                for (k = len >= LONG ? len : 1; k <= len; k++)
                    if (cost + e->len_cost[k - 1] < e->cost[i + k]) e->cost[i + k] = cost + e->len_cost[k - 1], e->from[i + k] = (t & ~0xfffu) | (k - 1);
                if (len >= LONG) { /* good enough: on behind it */
                    for (k = 1; e->cache_bits && k < len; k++) cached(e, p[i + k]);
                    i += len - 1;
                }
            }
        }
        /* back from the end, then in order */
        for (i = m, k = 0; i;) {
            const uint32_t t = e->from[i];
            e->cost[k++] = t;
            i -= t ? (t & 0xfff) + 1 : 1;
        }
        while (k) e->token[out++] = e->cost[--k];
        at += m;
    }
    e->tokens = out;
}

/* writes a code for n symbols; f becomes code << 4 | length, bits in the order they are written */
static int write_code(bitw *w, uint32_t *f, unsigned n) {
    uint8_t lens[GREENS + (1 << MAX_CACHE)], small[19], sym[GREENS + (1 << MAX_CACHE)], extra[GREENS + (1 << MAX_CACHE)];
    uint32_t next[17], code = 0, i, k, used = 0, first = 0, last = 0, tokens, trim, saved, cf[19];
    int rc;
    for (i = 0; i < n; i++)
        if (f[i]) {
            if (!used++) first = i;
            last = i;
        }
    if (used < 2 && first < 256) { /* it takes no bits then */
        give(w, 1, 2);
        give(w, first > 1, 1);
        give(w, first, first > 1 ? 8 : 1);
        f[first] = 0;
        return AIMG_OK;
    }
    if ((rc = aim_huff_lengths(f, n, 15, lens)) != 0) return rc;
    memset(next, 0, sizeof next);
    for (i = 0; i < n; i++) next[lens[i] + 1u]++;
    for (next[1] = 0, i = 1; i < 16; i++) {
        const uint32_t c = next[i + 1];
        next[i] = code;
        code = (code + c) << 1;
    }
    for (i = 0; i < n; i++) f[i] = lens[i] && used > 1 ? reverse(next[lens[i]]++, lens[i]) << 4 | lens[i] : 0;
    if (used == 2 && last < 256) {
        give(w, 3, 2);
        give(w, first > 1, 1);
        give(w, first, first > 1 ? 8 : 1);
        give(w, last, 8);
        return AIMG_OK;
    }
    /* lengths and runs of them, coded once more */
    memset(cf, 0, sizeof cf);
    for (i = tokens = 0, k = 8; i < n; tokens++) {
        const uint32_t v = lens[i];
        uint32_t run = 1;
        while (i + run < n && lens[i + run] == v) run++;
        extra[tokens] = 0;
        if (!v && run >= 3) {
            run = aim_min(run, 138);
            sym[tokens] = run < 11 ? 17 : 18;
            extra[tokens] = (uint8_t)(run - (run < 11 ? 3 : 11));
        } else if (v && v == k && run >= 3) {
            run = aim_min(run, 6);
            sym[tokens] = 16;
            extra[tokens] = (uint8_t)(run - 3);
        } else {
            run = 1;
            sym[tokens] = (uint8_t)v;
            if (v) k = v;
        }
        i += run;
    }
    for (trim = tokens, saved = 0; trim > 2 && (sym[trim - 1] == 0 || sym[trim - 1] > 16); trim--) saved += sym[trim - 1] == 18 ? 10 : 5;
    if (saved < 14) trim = tokens;
    for (i = 0; i < trim; i++) cf[sym[i]]++;
    for (i = k = 0; i < 19; i++) k += cf[i] != 0;
    if ((rc = aim_huff_lengths(cf, 19, 7, small)) != 0) return rc;
    memset(next, 0, sizeof next);
    for (i = 0; i < 19; i++) next[small[i] + 1u]++;
    for (next[1] = 0, code = 0, i = 1; i < 8; i++) {
        const uint32_t c = next[i + 1];
        next[i] = code;
        code = (code + c) << 1;
    }
    for (i = 0; i < 19; i++) cf[i] = small[i] && k > 1 ? reverse(next[small[i]]++, small[i]) << 4 | small[i] : 0;
    for (k = 19; k > 4 && !small[ORDER[k - 1]]; k--) {
    }
    give(w, (k - 4) << 1, 5);
    for (i = 0; i < k; i++) give(w, small[ORDER[i]], 3);
    give(w, trim < tokens, 1);
    if (trim < tokens) {
        const unsigned b = trim > 2 ? aim_high(trim - 2) / 2 : 0;
        give(w, b, 3);
        give(w, trim - 2, 2 + 2 * b);
    }
    for (i = 0; i < trim; i++) {
        give(w, cf[sym[i]] >> 4, cf[sym[i]] & 15);
        if (sym[i] > 15) give(w, extra[i], sym[i] == 16 ? 2 : sym[i] == 17 ? 3 : 7);
    }
    return AIMG_OK;
}

#define CODE(w, c) give(w, (c) >> 4, (c) & 15)

/* w x h values: the codes, then the way through them. main: the picture itself */
static int write_pixels(lenc *e, const uint32_t *px, uint32_t w, uint32_t h, int main) {
    static const uint8_t TRY[6] = {0, 2, 4, 6, 8, 10};
    size_t i, at;
    uint64_t least = UINT64_MAX;
    unsigned best = 0, k, b;
    uint32_t extra;
    bitw *const o = &e->w;
    five *const f = &e->f;
    int rc = 0;
    e->px = px, e->wide = w, e->n = (size_t)w * h;
    find_matches(e);
    /* a first guess: pixels as if there were no matches, and those for nothing much */
    e->tokens = e->n;
    memset(e->token, 0, e->n * sizeof *e->token);
    count(e, 0);
    for (i = 0; i < LENGTHS; i++) f->g[256 + i] = (uint32_t)(e->n / 64 + 1);
    for (i = 0; i < DISTANCES; i++) f->d[i] = 1;
    find_way(e);
    for (k = 0; k < 6; k++) {
        const uint64_t size = count(e, TRY[k]);
        if (size < least) least = size, best = TRY[k];
    }
    for (k = 0; k < 2; k++) {
        count(e, best);
        find_way(e);
    }
    count(e, best);
    give(o, best ? best << 1 | 1 : 0, best ? 5 : 1);
    if (main) give(o, 0, 1);
    rc |= write_code(o, f->g, GREENS + (best ? 1u << best : 0));
    rc |= write_code(o, f->r, 256);
    rc |= write_code(o, f->b, 256);
    rc |= write_code(o, f->a, 256);
    rc |= write_code(o, f->d, DISTANCES);
    if (rc) return AIMG_ERR_NOMEM;
    memset(e->cache, 0, sizeof e->cache);
    for (i = at = 0; i < e->tokens; i++) {
        const uint32_t t = e->token[i];
        if (!t) {
            const uint32_t v = px[at++];
            if (best && cached(e, v)) {
                CODE(o, f->g[GREENS + slot(e, v)]);
            } else {
                CODE(o, f->g[v >> 8 & 255]);
                CODE(o, f->r[v >> 16 & 255]);
                CODE(o, f->b[v & 255]);
                CODE(o, f->a[v >> 24]);
            }
        } else {
            uint32_t len = (t & 0xfff) + 1, s = prefix(len, &b, &extra);
            CODE(o, f->g[256 + s]);
            give(o, extra, b);
            s = prefix(plane_code(e, t >> 12), &b, &extra);
            CODE(o, f->d[s]);
            give(o, extra, b);
            for (; best && len; len--) cached(e, px[at++]);
            at += len;
        }
    }
    return o->b->rc;
}

/* the predictor of each tile: the one whose residuals cost least by those of the tiles before */
static void choose_modes(const uint32_t *p, uint32_t w, uint32_t h, unsigned k, uint32_t *modes, uint32_t *to) {
    uint32_t f[4][256], c[4][256], x, y, tx, ty, i;
    const uint32_t mw = tiles(w, k);
    memset(f, 0, sizeof f);
    for (i = 0; i < 1024; i++) {
        const int v = aim_abs((int8_t)(i & 255));
        f[i >> 8][i & 255] = 4096u / (uint32_t)(4 + v * v) + 1;
    }
    for (ty = 0; ty << k < h; ty++) {
        const uint32_t y0 = ty << k, y1 = aim_min(y0 + (1u << k), h);
        for (i = 0; i < 4; i++) costs_of(f[i], 256, c[i]);
        for (tx = 0; tx < mw; tx++) {
            const uint32_t x0 = tx << k, x1 = aim_min(x0 + (1u << k), w);
            const uint32_t like = tx ? modes[(size_t)ty * mw + tx - 1] >> 8 & 15 : 14;
            uint32_t least = 0xffffffffu, best = 0, m;
            for (m = 0; m < 14; m++) {
                uint32_t sum = m == like ? 0 : 1024;
#define EACH(M) \
    case M: \
        for (y = aim_min(y0 + !y0, y1); y < y1 && sum < least; y++) { \
            const uint32_t *const q = p + (size_t)y * w, *const up = q - w; \
            for (x = x0 + !x0; x < x1; x++) { \
                const uint32_t r = subtract(q[x], predict(M, q[x - 1], up[x], up[x - 1], up[x + 1])); \
                sum += c[0][r & 255] + c[1][r >> 8 & 255] + c[2][r >> 16 & 255] + c[3][r >> 24]; \
            } \
        } \
        break;
                switch (m) { EACH(0) EACH(1) EACH(2) EACH(3) EACH(4) EACH(5) EACH(6) EACH(7) EACH(8) EACH(9) EACH(10) EACH(11) EACH(12) EACH(13) }
#undef EACH
                if (sum < least) least = sum, best = m;
            }
            modes[(size_t)ty * mw + tx] = 0xff000000u | best << 8;
            for (y = y0; y < y1; y++) {
                const uint32_t *const q = p + (size_t)y * w, *const up = q - w;
                for (x = x0; x < x1; x++) {
                    const uint32_t g = !y ? (x ? q[x - 1] : 0xff000000u) : !x ? up[x] : predict(best, q[x - 1], up[x], up[x - 1], up[x + 1]);
                    const uint32_t r = to[(size_t)y * w + x] = subtract(q[x], g);
                    f[0][r & 255]++, f[1][r >> 8 & 255]++, f[2][r >> 16 & 255]++, f[3][r >> 24]++;
                }
            }
        }
    }
}

/* the colors in order when there are at most 256, else 0 */
static unsigned find_colors(const uint32_t *px, size_t n, uint32_t *pal) {
    uint32_t last = ~px[0];
    unsigned count = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned lo = 0, hi = count;
        if (px[i] == last) continue;
        last = px[i];
        while (lo < hi) {
            const unsigned mid = (lo + hi) / 2;
            if (pal[mid] < last) lo = mid + 1;
            else hi = mid;
        }
        if (lo < count && pal[lo] == last) continue;
        if (count == 256) return 0;
        memmove(pal + lo + 1, pal + lo, (count - lo) * sizeof *pal);
        pal[lo] = last;
        count++;
    }
    return count;
}

/* The stream behind a VP8L header. way 0: a palette of `colors`, 1: predictors, 2: neither; plane: only
 * green counts. px is not kept; t: room for as many more. */
static int write_stream(lenc *e, uint32_t *px, uint32_t *t, uint32_t w, uint32_t h, int way, int plane, const uint32_t *pal, unsigned colors) {
    const size_t n = (size_t)w * h;
    bitw *const o = &e->w;
    uint32_t x, y;
    size_t i;
    int rc;
    if (!way) {
        const unsigned k = colors <= 2 ? 3 : colors <= 4 ? 2 : colors <= 16 ? 1 : 0, width = 8 >> k;
        const uint32_t pw = tiles(w, k);
        uint32_t diff[256];
        give(o, 1 | INDEX << 1 | (colors - 1) << 3, 11);
        for (i = 0; i < colors; i++) diff[i] = i ? subtract(pal[i], pal[i - 1]) : pal[0];
        if ((rc = write_pixels(e, diff, colors, 1, 0)) != 0) return rc;
        for (y = 0; y < h; y++) {
            uint32_t *const d = px + (size_t)y * pw, last = 0, at = 0, v = 0;
            const uint32_t *const s = px + (size_t)y * w;
            for (x = 0; x < w; x++) {
                if (!x || s[x] != last) {
                    unsigned lo = 0, hi = colors - 1;
                    last = s[x];
                    while (lo < hi) {
                        const unsigned mid = (lo + hi) / 2;
                        if (pal[mid] < last) lo = mid + 1;
                        else hi = mid;
                    }
                    at = lo;
                }
                v |= at << ((x & ((1u << k) - 1)) * width);
                if (x + 1 == w || !((x + 1) & ((1u << k) - 1))) d[x >> k] = 0xff000000u | v << 8, v = 0;
            }
        }
        w = pw;
    } else {
        if (!plane) {
            give(o, 1 | SUBTRACT << 1, 3);
            for (i = 0; i < n; i++) px[i] = subtract(px[i], (px[i] >> 8 & 255) * 0x10001u);
        }
        if (way == 1) {
            const unsigned k = n < 65536 ? 3 : 4;
            uint32_t *const modes = (uint32_t *)aim_array((uint64_t)tiles(w, k) * tiles(h, k), 4, 0);
            if (!modes) return AIMG_ERR_NOMEM;
            choose_modes(px, w, h, k, modes, t);
            give(o, 1 | PREDICT << 1 | (k - 2) << 3, 6);
            rc = write_pixels(e, modes, tiles(w, k), tiles(h, k), 0);
            aim_free(modes);
            if (rc) return rc;
            px = t;
        }
    }
    give(o, 0, 1);
    if ((rc = write_pixels(e, px, w, h, 1)) != 0) return rc;
    give_end(o);
    return o->b->rc;
}

/* the smallest of the ways that may be good, for RGBA pixels or their alpha alone */
static int vp8l_encode(const uint8_t *rgba, uint32_t w, uint32_t h, int plane, aim_buf *b) {
    const size_t n = (size_t)w * h;
    lenc *const e = (lenc *)aim_malloc(sizeof *e);
    uint32_t *const px = (uint32_t *)aim_array(n, 16, 0), *const table = (uint32_t *)aim_array((1u << 16) + (1u << 20), 4, 0);
    uint32_t pal[256];
    unsigned colors = 0, i;
    size_t k, same = 0;
    aim_buf best;
    int way, rc = AIMG_ERR_NOMEM;
    memset(&best, 0, sizeof best);
    if (!e || !px || !table) goto done;
    memset(e, 0, sizeof *e);
    e->match = px + 2 * n, e->token = px + 3 * n;
    e->head = table, e->prev = table + (1u << 16);
    for (i = 0; i < 120; i++) e->code[NEAR[i]] = (uint8_t)(i + 1);
    rc = AIMG_OK;
    for (way = 0; way < 3 && !rc; way++) {
        aim_buf one;
        for (k = 0; k < n; k++) {
            const uint8_t *const s = rgba + 4 * k;
            px[k] = plane ? 0xff000000u | (uint32_t)s[3] << 8 : (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
            same += !way && k && px[k] == px[k - 1];
        }
        if (!way && !(colors = find_colors(px, n, pal))) continue;
        if (way == 2 && (colors || same < n / 8)) break;
        memset(&one, 0, sizeof one);
        memset(&e->w, 0, sizeof e->w);
        e->w.b = &one;
        rc = write_stream(e, px, px + n, w, h, way, plane, pal, colors);
        if (!rc && (!best.p || one.n < best.n)) {
            aim_free(best.p);
            best = one;
        } else {
            aim_free(one.p);
        }
        if (!way && colors <= 16) break;
    }
    if (!rc) aim_put(b, best.p, best.n);
done:
    aim_free(best.p);
    aim_free(table);
    aim_free(px);
    aim_free(e);
    return rc ? rc : b->rc;
}

/* ------------------------------------------------------------------ encoding a file */

size_t aim_chunk_open(aim_buf *b, const char *tag) {
    aim_put(b, tag, 4);
    aim_putle(b, 0, 4);
    return b->n;
}
void aim_chunk_close(aim_buf *b, size_t at) {
    const size_t n = b->n - at;
    int i;
    if (b->rc) return;
    if (n > 0xffffff00u) {
        b->rc = AIMG_ERR_LIMIT;
        return;
    }
    if (n & 1) aim_put8(b, 0);
    for (i = 0; i < 4 && !b->rc; i++) b->p[at - 4 + (size_t)i] = (uint8_t)(n >> 8 * i);
}
static void chunk(aim_buf *b, const char *tag, const uint8_t *p, size_t n) {
    const size_t at = aim_chunk_open(b, tag);
    aim_put(b, p, n);
    aim_chunk_close(b, at);
}

int aim_webp_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b) {
    const uint32_t w = img->w, h = img->h, most = o->lossless ? 16384 : 16383;
    uint8_t *px;
    size_t riff, at;
    int opaque, rc, alph;
    if (w > most || h > most) return AIMG_ERR_LIMIT;
    if ((rc = aim_to_rgba(img, &px, &opaque, NULL)) != 0) return rc;
    alph = !opaque && !o->lossless;
    riff = aim_chunk_open(b, "RIFF");
    aim_put(b, "WEBP", 4);
    if (alph || o->icc_size || o->exif_size) {
        at = aim_chunk_open(b, "VP8X");
        aim_putle(b, (o->icc_size ? 0x20u : 0) | (opaque ? 0 : 0x10u) | (o->exif_size ? 8u : 0), 4);
        aim_putle(b, w - 1, 3);
        aim_putle(b, h - 1, 3);
        aim_chunk_close(b, at);
    }
    if (o->icc_size) chunk(b, "ICCP", o->icc, o->icc_size);
    if (alph) {
        at = aim_chunk_open(b, "ALPH");
        aim_put8(b, 1); /* VP8L, no filter */
        rc = vp8l_encode(px, w, h, 1, b);
        aim_chunk_close(b, at);
    }
    at = aim_chunk_open(b, o->lossless ? "VP8L" : "VP8 ");
    if (rc) {
    } else if (o->lossless) {
        aim_put8(b, 0x2f);
        aim_putle(b, (w - 1) | (h - 1) << 14 | (opaque ? 0 : 1u << 28), 4);
        rc = vp8l_encode(px, w, h, 0, b);
    } else {
        rc = aim_vp8_encode(px, w, h, o->quality, b);
    }
    aim_chunk_close(b, at);
    if (o->exif_size) chunk(b, "EXIF", o->exif, o->exif_size);
    aim_chunk_close(b, riff);
    aim_free(px);
    return rc ? rc : b->rc;
}
