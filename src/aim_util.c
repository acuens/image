/* aim_util.c - errors, memory, growing buffers, pictures, limits, Huffman code lengths, logarithms. */
#include "aim_internal.h"

const char *aimg_version(void) { return AIMG_VERSION; }

const char *aimg_strerror(int code) {
    static const char *const T[] = {"ok",
                                    "error",
                                    "bad argument",
                                    "out of memory",
                                    "damaged or truncated data",
                                    "over a size limit",
                                    "not supported",
                                    "input or output error",
                                    "checksum mismatch"};
    if (code > 0 || code < AIMG_ERR_CRC) return "unknown error";
    return T[-code];
}

int aim_rc(int code) {
    switch (code) {
    case APACK_OK: return AIMG_OK;
    case APACK_ERR_ARG: return AIMG_ERR_ARG;
    case APACK_ERR_NOMEM: return AIMG_ERR_NOMEM;
    case APACK_ERR_LIMIT: return AIMG_ERR_LIMIT;
    case APACK_ERR_CHECKSUM: return AIMG_ERR_CRC;
    default: return AIMG_ERR_CORRUPT;
    }
}

/* ------------------------------------------------------------------ memory */

#ifdef AIM_TRACK_ALLOC
/* every block carries its size in front (16 bytes keep the alignment) */
static int64_t g_live, g_peak, g_blocks, g_calls, g_fail = -1, g_wfail = -1;

void aim_alloc_stats(int64_t *live, int64_t *peak, int64_t *blocks, int64_t *calls) {
    if (live) *live = g_live;
    if (peak) *peak = g_peak;
    if (blocks) *blocks = g_blocks;
    if (calls) *calls = g_calls;
}
void aim_alloc_reset_peak(void) { g_peak = g_live; }
void aim_alloc_fail_at(int64_t n) { g_fail = n; }
void aim_write_fail_at(int64_t n) { g_wfail = n; }
int aim_write_fails(void) { return g_wfail >= 0 && g_wfail-- == 0; }

static int fails(void) {
    g_calls++;
    return g_fail >= 0 && g_fail-- == 0;
}
static void *stamp(uint8_t *p, size_t n) {
    memcpy(p, &n, sizeof n);
    g_live += (int64_t)n;
    if (g_live > g_peak) g_peak = g_live;
    return p + 16;
}
void *aim_malloc(size_t n) {
    uint8_t *p;
    if (n > AIM_ALLOC_MAX || fails() || !(p = (uint8_t *)aim_sys_malloc(n + 16))) return NULL;
    g_blocks++;
    memset(p, 0xa5, n + 16); /* reads of memory never written show up */
    return stamp(p, n);
}
void *aim_realloc(void *q, size_t n) {
    uint8_t *p;
    size_t old;
    if (!q) return aim_malloc(n);
    memcpy(&old, (uint8_t *)q - 16, sizeof old);
    if (n > AIM_ALLOC_MAX || fails() || !(p = (uint8_t *)aim_sys_realloc((uint8_t *)q - 16, n + 16))) return NULL;
    g_live -= (int64_t)old;
    return stamp(p, n);
}
void aim_free(void *q) {
    size_t old;
    if (!q) return;
    memcpy(&old, (uint8_t *)q - 16, sizeof old);
    g_live -= (int64_t)old;
    g_blocks--;
    memset((uint8_t *)q - 16, 0xdd, old + 16);
    aim_sys_free((uint8_t *)q - 16);
}
#else
void *aim_malloc(size_t n) { return n > AIM_ALLOC_MAX ? NULL : aim_sys_malloc(n ? n : 1); }
void *aim_realloc(void *p, size_t n) { return n > AIM_ALLOC_MAX ? NULL : aim_sys_realloc(p, n ? n : 1); }
void aim_free(void *p) { aim_sys_free(p); }
#endif

void *aim_calloc(size_t n) {
    void *p = aim_malloc(n);
    if (p) memset(p, 0, n);
    return p;
}
void *aim_array(uint64_t n, size_t size, int zero) {
    if (n > AIM_ALLOC_MAX / size) return NULL;
    return zero ? aim_calloc((size_t)n * size) : aim_malloc((size_t)n * size);
}

void *aimg_alloc(size_t n) { return aim_malloc(n); }
void aimg_free(void *p) { aim_free(p); }

/* ------------------------------------------------------------------ growing buffers */

uint8_t *aim_room(aim_buf *b, size_t n) {
    size_t want, cap;
    uint8_t *p;
    if (b->rc) return NULL;
    if (b->p && n <= b->cap - b->n) return b->p + b->n;
    if (n > AIM_ALLOC_MAX || b->n > AIM_ALLOC_MAX - n) {
        b->rc = AIMG_ERR_LIMIT;
        return NULL;
    }
    want = b->n + n;
    cap = b->cap > AIM_ALLOC_MAX / 2 ? AIM_ALLOC_MAX : b->cap * 2;
    if (cap < 1024) cap = 1024;
    if (cap < want) cap = want;
    if (!(p = (uint8_t *)aim_realloc(b->p, cap))) {
        b->rc = AIMG_ERR_NOMEM;
        return NULL;
    }
    b->p = p, b->cap = cap;
    return p + b->n;
}

void aim_put(aim_buf *b, const void *p, size_t n) {
    uint8_t *const d = n ? aim_room(b, n) : NULL;
    if (!d) return;
    memcpy(d, p, n);
    b->n += n;
}
void aim_put8(aim_buf *b, unsigned v) {
    const uint8_t c = (uint8_t)v;
    aim_put(b, &c, 1);
}
void aim_putbe(aim_buf *b, uint32_t v, int bytes) {
    while (bytes-- > 0) aim_put8(b, v >> (8 * bytes));
}
void aim_putle(aim_buf *b, uint32_t v, int bytes) {
    for (; bytes > 0; bytes--, v >>= 8) aim_put8(b, v);
}

int aim_finish(aim_buf *b, uint8_t **out, size_t *out_n) {
    uint8_t *fit;
    if (b->rc) {
        aim_free(b->p);
        *out = NULL;
        *out_n = 0;
        return b->rc;
    }
    fit = (uint8_t *)aim_realloc(b->p, b->n ? b->n : 1); /* give the spare room back */
    if (!fit && !b->p) return AIMG_ERR_NOMEM;
    *out = fit ? fit : b->p;
    *out_n = b->n;
    return AIMG_OK;
}

/* ------------------------------------------------------------------ pictures and limits */

unsigned aimg_pixel_size(int f) {
    static const uint8_t N[9] = {0, 1, 2, 3, 4, 3, 4, 4, 3};
    return f < 0 || f > AIMG_PIX_YCBCR8 ? 0 : N[f];
}

int aim_has_alpha(int f) { return f == AIMG_PIX_GRAYA8 || f == AIMG_PIX_RGBA8 || f == AIMG_PIX_BGRA8; }

void aim_limits(aimg_limits *to, const aimg_limits *from) {
    aimg_limits l;
    memset(&l, 0, sizeof l);
    if (from) l = *from;
    if (!l.max_width) l.max_width = 32768;
    if (!l.max_height) l.max_height = 32768;
    if (!l.max_pixels) l.max_pixels = 67108864;
    if (!l.max_bytes) l.max_bytes = 268435456;
    *to = l;
}

int aim_check_size(const aimg_limits *l, uint64_t w, uint64_t h, unsigned per) {
    uint64_t px;
    if (!w || !h) return AIMG_ERR_CORRUPT;
    if (w > l->max_width || h > l->max_height) return AIMG_ERR_LIMIT; /* both under 2^32: the product fits */
    px = w * h;
    if (px > l->max_pixels || px > l->max_bytes / per || px > AIM_PICTURE_MAX / per) return AIMG_ERR_LIMIT;
    return AIMG_OK;
}

int aim_image_make(aimg_image *img, uint64_t w, uint64_t h, int pixfmt) {
    const unsigned per = aimg_pixel_size(pixfmt);
    memset(img, 0, sizeof *img);
    if (!per || !w || !h || w > 0x7fffffff || h > 0x7fffffff) return AIMG_ERR_ARG;
    if (w * h > AIM_PICTURE_MAX / per) return AIMG_ERR_LIMIT;
    if (!(img->pixels = (uint8_t *)aim_malloc((size_t)(w * h) * per))) return AIMG_ERR_NOMEM;
    img->w = (uint32_t)w, img->h = (uint32_t)h;
    img->stride = (size_t)w * per;
    img->pixfmt = pixfmt;
    return AIMG_OK;
}

int aimg_image_new(aimg_image *img, uint32_t w, uint32_t h, int pixfmt) {
    int rc;
    if (!img) return AIMG_ERR_ARG;
    if (!(rc = aim_image_make(img, w, h, pixfmt))) memset(img->pixels, 0, img->stride * h);
    return rc;
}

void aimg_image_free(aimg_image *img) {
    if (!img) return;
    aim_free(img->pixels);
    memset(img, 0, sizeof *img);
}

int aim_image_ok(const aimg_image *img) {
    const unsigned per = img ? aimg_pixel_size(img->pixfmt) : 0;
    return per && img->pixels && img->w && img->h && img->w <= 0x7fffffff && img->h <= 0x7fffffff && img->stride / per >= img->w &&
           img->stride <= SIZE_MAX / 2 / img->h;
}

/* ------------------------------------------------------------------ Huffman code lengths */

int aim_huff_lengths(const uint32_t *freq, unsigned n, unsigned max, uint8_t *lens) {
    uint64_t *key;
    uint32_t *w, floor;
    uint16_t *up;
    unsigned used = 0, i, k, gap;
    memset(lens, 0, n);
    for (i = 0; i < n; i++) used += freq[i] != 0;
    if (used < 2) {
        for (i = 0; i + 1 < n && !freq[i]; i++) {
        }
        lens[used ? i : 0] = 1;
        return AIMG_OK;
    }
    if (!(key = (uint64_t *)aim_array(used, 8 + 2 * (4 + 2), 0))) return AIMG_ERR_NOMEM;
    w = (uint32_t *)(void *)(key + used);
    up = (uint16_t *)(void *)(w + 2 * (size_t)used);
    for (i = k = 0; i < n; i++)
        if (freq[i]) key[k++] = (uint64_t)freq[i] << 16 | i;
    for (gap = used / 2; gap; gap /= 2) /* the rarest first */
        for (i = gap; i < used; i++) {
            const uint64_t t = key[i];
            for (k = i; k >= gap && key[k - gap] > t; k -= gap) key[k] = key[k - gap];
            key[k] = t;
        }
    /* A tree deeper than max is built again with the rare symbols taken for less rare ones. */
    for (floor = 1;; floor *= 2) {
        unsigned leaf = 0, node = used, deepest = 0;
        for (i = 0; i < used; i++) {
            const uint32_t f = (uint32_t)(key[i] >> 16);
            w[i] = f > floor ? f : floor;
        }
        for (; i < 2 * used - 1; i++) { /* leaves and inner nodes are both in order of weight: join the two lightest */
            w[i] = 0;
            for (k = 0; k < 2; k++) {
                const unsigned pick = leaf < used && (node == i || w[leaf] <= w[node]) ? leaf++ : node++;
                w[i] += w[pick];
                up[pick] = (uint16_t)i;
            }
        }
        w[2 * used - 2] = 0; /* from here on w is the depth */
        for (i = 2 * used - 2; i-- > 0;) {
            w[i] = w[up[i]] + 1;
            if (w[i] > deepest) deepest = w[i];
        }
        if (deepest <= max) break;
    }
    for (i = 0; i < used; i++) lens[key[i] & 0xffff] = (uint8_t)w[i];
    aim_free(key);
    return AIMG_OK;
}

uint32_t aim_log2(uint32_t v) {
    static const uint16_t FRAC[129] = {
        0, 736, 1466, 2190, 2909, 3623, 4331, 5034, 5732, 6425, 7112, 7795, 8473, 9146, 9814, 10477, 11136, 11791, 12440, 13086, 13727, 14363,
        14996, 15624, 16248, 16868, 17484, 18096, 18704, 19308, 19909, 20505, 21098, 21687, 22272, 22854, 23433, 24007, 24579, 25146, 25711,
        26272, 26830, 27384, 27936, 28484, 29029, 29571, 30109, 30645, 31178, 31707, 32234, 32758, 33279, 33797, 34312, 34825, 35334, 35841,
        36346, 36847, 37346, 37842, 38336, 38827, 39316, 39802, 40286, 40767, 41246, 41722, 42196, 42667, 43137, 43603, 44068, 44530, 44990,
        45448, 45904, 46357, 46809, 47258, 47705, 48150, 48593, 49034, 49472, 49909, 50344, 50776, 51207, 51636, 52063, 52488, 52911, 53332,
        53751, 54169, 54584, 54998, 55410, 55820, 56229, 56635, 57040, 57443, 57845, 58245, 58643, 59039, 59434, 59827, 60219, 60609, 60997,
        61384, 61769, 62152, 62534, 62915, 63294, 63671, 64047, 64421, 64794, 65166, 65535};
    const unsigned e = aim_high(v | 1);
    const uint32_t m = (uint32_t)(((uint64_t)v << 23) >> e) & 0x7fffff; /* the bits behind the first one */
    const uint32_t i = m >> 16, f = m & 0xffff;
    return ((uint32_t)e << 16) + FRAC[i] + (uint32_t)(((uint64_t)(FRAC[i + 1] - FRAC[i]) * f) >> 16);
}

/* ------------------------------------------------------------------ pixels as RGBA */

void aim_row_rgba(const uint8_t *s, int f, uint32_t w, uint8_t *d) {
    uint32_t x;
    switch (f) {
    case AIMG_PIX_GRAY8:
        for (x = 0; x < w; x++, s++, d += 4) d[0] = d[1] = d[2] = s[0], d[3] = 255;
        break;
    case AIMG_PIX_GRAYA8:
        for (x = 0; x < w; x++, s += 2, d += 4) d[0] = d[1] = d[2] = s[0], d[3] = s[1];
        break;
    case AIMG_PIX_RGB8:
        for (x = 0; x < w; x++, s += 3, d += 4) d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = 255;
        break;
    case AIMG_PIX_BGR8:
        for (x = 0; x < w; x++, s += 3, d += 4) d[0] = s[2], d[1] = s[1], d[2] = s[0], d[3] = 255;
        break;
    case AIMG_PIX_BGRA8:
        for (x = 0; x < w; x++, s += 4, d += 4) d[0] = s[2], d[1] = s[1], d[2] = s[0], d[3] = s[3];
        break;
    default: memcpy(d, s, (size_t)w * 4); break;
    }
}

int aim_to_rgba(const aimg_image *img, uint8_t **out, int *opaque, int *gray) {
    aimg_image t;
    uint32_t x, y;
    unsigned and3 = 255, diff = 0;
    int rc;
    *out = NULL;
    if (img->pixfmt == AIMG_PIX_CMYK8 || img->pixfmt == AIMG_PIX_YCBCR8) {
        rc = aimg_convert_pixfmt(img, AIMG_PIX_RGBA8, 0, &t);
    } else if (!(rc = aim_image_make(&t, img->w, img->h, AIMG_PIX_RGBA8))) {
        for (y = 0; y < img->h; y++) aim_row_rgba(img->pixels + y * img->stride, img->pixfmt, img->w, t.pixels + y * t.stride);
    }
    if (rc) return rc;
    for (y = 0; y < t.h && (opaque || gray); y++) {
        const uint8_t *p = t.pixels + y * t.stride;
        for (x = 0; x < t.w; x++, p += 4) and3 &= p[3], diff |= (unsigned)(p[0] ^ p[1]) | (unsigned)(p[1] ^ p[2]);
    }
    if (opaque) *opaque = and3 == 255;
    if (gray) *gray = diff == 0;
    *out = t.pixels;
    return AIMG_OK;
}
