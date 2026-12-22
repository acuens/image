/*
 * aim_quant.c - a picture in 2 to 256 colors.
 *
 * Colors are gathered in cells (5, 6, 5 and 4 bits of R, G, B, A) that keep their exact average.
 * The set of cells is cut in two again and again, always there and across the channel where that
 * takes most of the squared error away (Wu's criterion); a few rounds of k-means then move the
 * colors to the middle of what is nearest to them. Distances are taken with premultiplied alpha and
 * weighted by what the eye sees best. Pixels are mapped with Floyd-Steinberg error diffusion in
 * alternating directions.
 *
 * Alpha stays clean: fully transparent pixels get a color of their own, opaque ones only ever map
 * to opaque colors, and no error is carried over a transparent pixel.
 */
#include "aim_internal.h"

enum { CELLS = 1 << 20, FRAC = 4, ROUNDS = 5 };
static const int32_t WEIGHT[4] = {8, 16, 7, 10};

typedef struct cell {
    uint32_t n, s[4]; /* pixels, sums; later v is the average, in 1/16 */
} cell;

typedef struct box {
    uint32_t from, to;
    uint64_t gain; /* what the best cut takes away */
    int axis;
    int32_t cut; /* cells with v[axis] <= cut go left */
} box;

typedef struct color {
    int32_t v[4];
} color;

typedef struct quant {
    color pal[256]; /* sorted by green: semi-transparent ones first, then opaque ones */
    unsigned n, semi; /* the first `semi` colors are not opaque */
} quant;

AIM_INLINE uint64_t distance(const int32_t *a, const int32_t *b) {
    uint64_t d = 0;
    int k;
    for (k = 0; k < 4; k++) {
        const int32_t x = a[k] - b[k];
        d += (uint64_t)(uint32_t)(x * x) * (uint32_t)WEIGHT[k];
    }
    return d;
}

/* the best place to cut cells from..to */
static void plan(const cell *c, box *b) {
    int axis, k;
    uint32_t i, v;
    b->gain = 0;
    b->axis = -1;
    if (b->to - b->from < 2) return;
    for (axis = 0; axis < 4; axis++) {
        uint64_t n[256], s[256][4], total = 0, sum[4] = {0, 0, 0, 0}, ln = 0, ls[4] = {0, 0, 0, 0};
        memset(n, 0, sizeof n);
        memset(s, 0, sizeof s);
        for (i = b->from; i < b->to; i++) {
            const uint32_t at = c[i].s[axis] >> FRAC;
            n[at] += c[i].n;
            for (k = 0; k < 4; k++) s[at][k] += (uint64_t)c[i].n * c[i].s[k];
        }
        for (v = 0; v < 256; v++) {
            total += n[v];
            for (k = 0; k < 4; k++) sum[k] += s[v][k];
        }
        for (v = 0; v < 255; v++) {
            uint64_t d = 0;
            if (!n[v]) continue;
            ln += n[v];
            for (k = 0; k < 4; k++) ls[k] += s[v][k];
            if (ln == total) break;
            for (k = 0; k < 4; k++) {
                const int64_t m = (int64_t)(ls[k] / ln) - (int64_t)((sum[k] - ls[k]) / (total - ln));
                d += (uint64_t)(m * m) * (uint64_t)WEIGHT[k];
            }
            d *= ln * (total - ln) / total;
            if (d > b->gain) b->gain = d, b->axis = axis, b->cut = (int32_t)v;
        }
    }
}

/* the nearest of colors lo..hi-1 (sorted by green); at: a guess */
static unsigned nearest(const quant *q, const int32_t *v, unsigned lo, unsigned hi, unsigned at) {
    unsigned best, up, down;
    uint64_t least;
    if (at < lo || at >= hi) at = lo;
    { /* where v's green is */
        unsigned a = lo, b = hi;
        while (a < b) {
            const unsigned m = (a + b) / 2;
            if (q->pal[m].v[1] < v[1]) a = m + 1;
            else b = m;
        }
        up = down = a;
    }
    best = at;
    least = distance(v, q->pal[at].v);
    for (;;) {
        int more = 0;
        if (up < hi) {
            const int32_t g = q->pal[up].v[1] - v[1];
            if ((uint64_t)(uint32_t)(g * g) * 16 < least) {
                const uint64_t d = distance(v, q->pal[up].v);
                if (d < least) least = d, best = up;
                up++;
                more = 1;
            }
        }
        if (down > lo) {
            const int32_t g = q->pal[down - 1].v[1] - v[1];
            if ((uint64_t)(uint32_t)(g * g) * 16 < least) {
                const uint64_t d = distance(v, q->pal[down - 1].v);
                if (d < least) least = d, best = down - 1;
                down--;
                more = 1;
            }
        }
        if (!more) return best;
    }
}

/* the nearest color for a pixel: an opaque one for an opaque pixel, else any; the two kinds are sorted apart */
static unsigned match(const quant *q, const int32_t *v, int opaque, unsigned at) {
    unsigned a, b;
    if (opaque || !q->semi) return nearest(q, v, q->semi, q->n, at);
    a = nearest(q, v, 0, q->semi, at);
    if (q->semi == q->n) return a;
    b = nearest(q, v, q->semi, q->n, at);
    return distance(v, q->pal[b].v) < distance(v, q->pal[a].v) ? b : a;
}

static void sort_colors(color *c, unsigned n) {
    unsigned i, k;
    for (i = 1; i < n; i++) {
        const color t = c[i];
        for (k = i; k && c[k - 1].v[1] > t.v[1]; k--) c[k] = c[k - 1];
        c[k] = t;
    }
}

/* cells from..to in at most `colors` colors at out; returns how many */
static unsigned cut_cells(cell *c, uint32_t from, uint32_t to, unsigned colors, color *out) {
    box b[256];
    unsigned n = 1, i, k;
    b[0].from = from, b[0].to = to;
    plan(c, &b[0]);
    while (n < colors) {
        unsigned best = 0;
        uint32_t lo, hi;
        for (i = 1; i < n; i++)
            if (b[i].gain > b[best].gain) best = i;
        if (!b[best].gain) break;
        for (lo = b[best].from, hi = b[best].to; lo < hi;) {
            if ((int32_t)(c[lo].s[b[best].axis] >> FRAC) <= b[best].cut) {
                lo++;
            } else {
                const cell t = c[lo];
                c[lo] = c[--hi];
                c[hi] = t;
            }
        }
        b[n].from = lo, b[n].to = b[best].to;
        b[best].to = lo;
        plan(c, &b[best]);
        plan(c, &b[n++]);
    }
    for (i = 0; i < n; i++) {
        uint64_t w = 0, s[4] = {0, 0, 0, 0};
        uint32_t j;
        for (j = b[i].from; j < b[i].to; j++) {
            w += c[j].n;
            for (k = 0; k < 4; k++) s[k] += (uint64_t)c[j].n * c[j].s[k];
        }
        for (k = 0; k < 4; k++) out[i].v[k] = (int32_t)((s[k] + w / 2) / w);
    }
    return n;
}

/* RGBA as weighed: premultiplied, in 1/16 */
AIM_INLINE void weigh(const uint8_t *p, int32_t *v) {
    const uint32_t a = p[3];
    int k;
    if (a == 255) {
        for (k = 0; k < 3; k++) v[k] = p[k] << FRAC;
    } else {
        for (k = 0; k < 3; k++) v[k] = (int32_t)(((p[k] * a << FRAC) + 127) / 255);
    }
    v[3] = (int32_t)a << FRAC;
}

static void map_pixels(const quant *q, const uint8_t *px, uint32_t w, uint32_t h, int dither, unsigned clear, int32_t *err, uint8_t *ix) {
    uint32_t x, y;
    unsigned at = 0;
    const size_t n = 4 * ((size_t)w + 2);
    for (y = 0; y < h; y++) {
        const int back = (int)(y & 1);
        int32_t *const now = err + (back ? n : 0) + 4, *const next = err + (back ? 0 : n) + 4;
        int32_t carry[4] = {0, 0, 0, 0};
        uint32_t last = 0;
        int known = 0;
        memset(next - 4, 0, n * sizeof *next);
        for (x = 0; x < w; x++) {
            const uint32_t i = back ? w - 1 - x : x;
            const uint8_t *const p = px + 4 * ((size_t)y * w + i);
            int32_t v[4], e;
            int k;
            if (!p[3]) {
                ix[(size_t)y * w + i] = (uint8_t)clear;
                memset(carry, 0, sizeof carry);
                continue;
            }
            if (!dither) {
                const uint32_t raw = aim_le32(p);
                if (!known || raw != last) {
                    weigh(p, v);
                    at = match(q, v, p[3] == 255, at);
                    last = raw, known = 1;
                }
                ix[(size_t)y * w + i] = (uint8_t)at;
                continue;
            }
            weigh(p, v);
            for (k = 0; k < (p[3] == 255 ? 3 : 4); k++) {
                e = (carry[k] + now[4 * (size_t)i + (size_t)k] + 8) >> 4;
                v[k] += e;
                v[k] = v[k] < 0 ? 0 : v[k] > 255 << FRAC ? 255 << FRAC : v[k];
            }
            at = match(q, v, p[3] == 255, at);
            ix[(size_t)y * w + i] = (uint8_t)at;
            for (k = 0; k < 4; k++) {
                const ptrdiff_t ahead = back ? -4 : 4;
                int32_t *const to = next + 4 * (ptrdiff_t)i + k;
                e = v[k] - q->pal[at].v[k];
                e -= e / 8; /* a little less than all of it: noise dies out in flat areas */
                carry[k] = e * 7;
                to[-ahead] += e * 3;
                to[0] += e * 5;
                to[ahead] += e;
            }
        }
    }
}

int aimg_quantize(const aimg_image *src, unsigned colors, int dither, uint8_t palette[1024], unsigned *count, uint8_t **indices) {
    uint8_t *px = NULL, *ix = NULL;
    uint32_t *slot = NULL, nc = 0, cap = 0, lo, hi, i;
    int32_t *err = NULL;
    cell *c = NULL;
    quant *q = NULL;
    uint64_t *sums = NULL;
    size_t k, n;
    unsigned clear = 0, want, semi, round, j;
    int rc, m;
    if (!aim_image_ok(src) || !palette || !count || !indices || colors < 2 || colors > 256) return AIMG_ERR_ARG;
    *indices = NULL;
    *count = 0;
    if ((rc = aim_to_rgba(src, &px, NULL, NULL)) != 0) return rc;
    n = (size_t)src->w * src->h;
    rc = AIMG_ERR_NOMEM;
    if (!(ix = (uint8_t *)aim_malloc(n)) || !(slot = (uint32_t *)aim_calloc(CELLS * sizeof *slot)) || !(q = (quant *)aim_calloc(sizeof *q)) ||
        !(err = (int32_t *)aim_array(8 * ((uint64_t)src->w + 2), sizeof *err, 1)) || !(sums = (uint64_t *)aim_malloc(256 * 5 * sizeof *sums)))
        goto done;
    for (k = 0; k < n; k++) {
        const uint8_t *const p = px + 4 * k;
        int32_t v[4];
        uint32_t key;
        if (!p[3]) {
            clear = 1;
            continue;
        }
        weigh(p, v);
        /* the opaque ones have cells of their own: 15 of 16 alpha steps are for the others */
        key = (uint32_t)(v[0] >> 7) << 15 | (uint32_t)(v[1] >> 6) << 9 | (uint32_t)(v[2] >> 7) << 4 | (p[3] == 255 ? 15u : p[3] * 15u >> 8);
        if (!slot[key]) {
            if (nc == cap) {
                cell *const t = (cell *)aim_realloc(c, (cap ? 2 * (size_t)cap : 4096) * sizeof *c);
                if (!t) goto done;
                c = t;
                cap = cap ? 2 * cap : 4096;
            }
            memset(&c[nc], 0, sizeof *c);
            slot[key] = ++nc;
        }
        {
            cell *const t = &c[slot[key] - 1];
            if (t->n < 1 << 24) { /* 255 * 2^24 is the most a sum holds; more of the same changes nothing */
                t->n++;
                for (m = 0; m < 4; m++) t->s[m] += p[3] == 255 || m == 3 ? p[m] : (uint32_t)(v[m] + 8) >> FRAC;
            }
        }
    }
    aim_free(slot);
    slot = NULL;
    for (i = 0; i < nc; i++)
        for (m = 0; m < 4; m++) c[i].s[m] = (uint32_t)((((uint64_t)c[i].s[m] << FRAC) + c[i].n / 2) / c[i].n);
    for (lo = 0, hi = nc; lo < hi;) { /* those with alpha to the front */
        if (c[lo].s[3] < 255 << FRAC) {
            lo++;
        } else {
            const cell t = c[lo];
            c[lo] = c[--hi];
            c[hi] = t;
        }
    }
    want = colors - clear;
    if (lo && lo < nc && want < 2) lo = 0; /* one color for everything */
    semi = 0;
    if (lo) { /* a share between that of their cells and that of their pixels, at least one and at most all but one */
        uint64_t some = 0, all = 0;
        for (i = 0; i < nc; i++) all += c[i].n, some += i < lo ? c[i].n : 0;
        semi = lo == nc ? want : (unsigned)((want * (uint64_t)lo / nc + want * some / all) / 2);
        if (!semi) semi = 1;
        if (lo < nc && semi >= want) semi = want - 1;
        semi = cut_cells(c, 0, lo, semi, q->pal);
        sort_colors(q->pal, semi);
    }
    q->semi = q->n = semi;
    if (lo < nc) {
        q->n += cut_cells(c, lo, nc, want - semi, q->pal + semi);
        sort_colors(q->pal + semi, q->n - semi);
    }
    for (round = 0; round < ROUNDS && nc > q->n; round++) {
        unsigned at = 0;
        memset(sums, 0, 256 * 5 * sizeof *sums);
        for (i = 0; i < nc; i++) {
            int32_t v[4];
            for (m = 0; m < 4; m++) v[m] = (int32_t)c[i].s[m];
            at = i < lo ? nearest(q, v, 0, semi ? semi : q->n, at) : nearest(q, v, semi, q->n, at);
            sums[5 * at] += c[i].n;
            for (m = 0; m < 4; m++) sums[5 * at + 1 + (unsigned)m] += (uint64_t)c[i].n * c[i].s[m];
        }
        for (j = 0; j < q->n; j++)
            if (sums[5 * j])
                for (m = 0; m < 4; m++) q->pal[j].v[m] = (int32_t)((sums[5 * j + 1 + (unsigned)m] + sums[5 * j] / 2) / sums[5 * j]);
        sort_colors(q->pal, semi);
        sort_colors(q->pal + semi, q->n - semi);
    }
    /* whole numbers, as they will be stored; the clear color goes in front of all */
    memset(palette, 0, 1024);
    for (j = 0; j < q->n; j++) {
        uint8_t *const p = palette + 4 * (j + clear);
        const int32_t a = (q->pal[j].v[3] + 8) >> FRAC;
        for (m = 0; m < 3; m++) {
            const int32_t v = a && a < 255 ? (q->pal[j].v[m] * 255 / a + 8) >> FRAC : (q->pal[j].v[m] + 8) >> FRAC;
            p[m] = (uint8_t)(v > 255 ? 255 : v);
        }
        p[3] = (uint8_t)a;
        weigh(p, q->pal[j].v);
    }
    if (q->n) map_pixels(q, px, src->w, src->h, dither, 255, err, ix);
    if (clear)
        for (k = 0; k < n; k++) ix[k] = px[4 * k + 3] ? (uint8_t)(ix[k] + 1) : 0;
    *count = q->n + clear;
    *indices = ix;
    ix = NULL;
    rc = AIMG_OK;
done:
    aim_free(sums);
    aim_free(err);
    aim_free(q);
    aim_free(c);
    aim_free(slot);
    aim_free(ix);
    aim_free(px);
    return rc;
}
