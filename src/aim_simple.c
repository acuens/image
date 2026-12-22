/*
 * aim_simple.c - the formats without much compression: QOI, BMP, ICO / CUR, PPM / PGM / PAM.
 */
#include "aim_internal.h"

/* ------------------------------------------------------------------ QOI 1.0 */

#define QOI_HASH(v) (((v) * 3 + ((v) >> 8) * 5 + ((v) >> 16) * 7 + ((v) >> 24) * 11) & 63)
#define RGBA(r, g, b, a) ((uint32_t)(uint8_t)(r) | (uint32_t)(uint8_t)(g) << 8 | (uint32_t)(uint8_t)(b) << 16 | (uint32_t)(uint8_t)(a) << 24)

static int qoi_head(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h) {
    if (n < 14 || memcmp(p, "qoif", 4) || p[12] < 3 || p[12] > 4 || p[13] > 1) return AIMG_ERR_CORRUPT;
    *w = aim_be32(p + 4);
    *h = aim_be32(p + 8);
    return *w && *h ? AIMG_OK : AIMG_ERR_CORRUPT;
}

static int qoi_decode(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    uint32_t seen[64], v = 0xff000000u, w, h;
    const uint8_t *s = p + 14, *const end = p + n;
    uint8_t *d, *stop;
    unsigned per;
    int rc = qoi_head(p, n, &w, &h);
    if (rc) return rc;
    per = p[12];
    if ((rc = aim_check_size(&o->lim, w, h, per)) != 0) return rc;
    if ((uint64_t)w * h / 62 > n) return AIMG_ERR_CORRUPT; /* the longest run a byte can say */
    if ((rc = aim_image_make(img, w, h, per == 3 ? AIMG_PIX_RGB8 : AIMG_PIX_RGBA8)) != 0) return rc;
    memset(seen, 0, sizeof seen);
    d = img->pixels;
    stop = d + (size_t)w * h * per;
    while (d < stop) {
        unsigned c, run = 1;
        if (AIM_UNLIKELY(end - s < 5)) { /* the last few: look before each */
            const unsigned need = s == end ? 1 : *s == 0xff ? 5 : *s == 0xfe ? 4 : *s >> 6 == 2 ? 2 : 1;
            if ((size_t)(end - s) < need) return AIMG_ERR_CORRUPT;
        }
        c = *s++;
        if (c < 0x40) {
            v = seen[c];
        } else {
            if (c < 0x80) {
                v = RGBA(v + (c >> 4 & 3) - 2, (v >> 8) + (c >> 2 & 3) - 2, (v >> 16) + (c & 3) - 2, v >> 24);
            } else if (c < 0xc0) {
                const unsigned g = (c & 63) - 32, m = *s++;
                v = RGBA(v + g + (m >> 4) - 8, (v >> 8) + g, (v >> 16) + g + (m & 15) - 8, v >> 24);
            } else if (c == 0xfe) {
                v = RGBA(s[0], s[1], s[2], v >> 24);
                s += 3;
            } else if (c == 0xff) {
                v = aim_le32(s);
                s += 4;
            } else {
                run = (c & 63) + 1;
            }
            seen[QOI_HASH(v)] = v;
        }
        if (run > (size_t)(stop - d) / per) run = (unsigned)((size_t)(stop - d) / per);
        do {
            d[0] = (uint8_t)v, d[1] = (uint8_t)(v >> 8), d[2] = (uint8_t)(v >> 16);
            if (per == 4) d[3] = (uint8_t)(v >> 24);
            d += per;
        } while (--run);
    }
    return AIMG_OK;
}

static int qoi_encode(const aimg_image *img, aim_buf *b) {
    uint32_t seen[64], last = 0xff000000u, y, x;
    unsigned run = 0, per;
    int rc, opaque = 1;
    uint8_t *line = (uint8_t *)aim_array(img->w, 4, 0);
    if (!line) return AIMG_ERR_NOMEM;
    if (aim_has_alpha(img->pixfmt))
        for (y = 0; y < img->h && opaque; y++) {
            aim_row_rgba(img->pixels + y * img->stride, img->pixfmt, img->w, line);
            for (x = 0; x < img->w; x++) opaque &= line[4 * (size_t)x + 3] == 255;
        }
    per = opaque ? 3 : 4;
    memset(seen, 0, sizeof seen);
    aim_put(b, "qoif", 4);
    aim_putbe(b, img->w, 4);
    aim_putbe(b, img->h, 4);
    aim_put8(b, per);
    aim_put8(b, 0);
    for (y = 0; y < img->h; y++) {
        const uint8_t *s = line;
        uint8_t *d = aim_room(b, (size_t)img->w * 5 + 1);
        if (!d) break;
        aim_row_rgba(img->pixels + y * img->stride, img->pixfmt, img->w, line);
        for (x = 0; x < img->w; x++, s += 4) {
            const uint32_t v = aim_le32(s);
            unsigned at;
            if (v == last) {
                if (++run == 62) *d++ = 0xc0 | 61, run = 0;
                continue;
            }
            if (run) *d++ = (uint8_t)(0xc0 | (run - 1)), run = 0;
            at = QOI_HASH(v);
            if (seen[at] == v) {
                *d++ = (uint8_t)at;
            } else {
                seen[at] = v;
                if ((v ^ last) >> 24) {
                    *d++ = 0xff;
                    memcpy(d, s, 4);
                    d += 4;
                } else {
                    const int r = (int8_t)(v - last), g = (int8_t)((v >> 8) - (last >> 8)), bl = (int8_t)((v >> 16) - (last >> 16));
                    const int rg = r - g, bg = bl - g;
                    if (r >= -2 && r <= 1 && g >= -2 && g <= 1 && bl >= -2 && bl <= 1) {
                        *d++ = (uint8_t)(0x40 | (r + 2) << 4 | (g + 2) << 2 | (bl + 2));
                    } else if (g >= -32 && g <= 31 && rg >= -8 && rg <= 7 && bg >= -8 && bg <= 7) {
                        *d++ = (uint8_t)(0x80 | (g + 32));
                        *d++ = (uint8_t)((rg + 8) << 4 | (bg + 8));
                    } else {
                        *d++ = 0xfe;
                        memcpy(d, s, 3);
                        d += 3;
                    }
                }
            }
            last = v;
        }
        b->n = (size_t)(d - b->p);
    }
    if (run) aim_put8(b, 0xc0 | (run - 1));
    aim_put(b, "\0\0\0\0\0\0\0\1", 8);
    rc = b->rc;
    aim_free(line);
    return rc;
}

/* ------------------------------------------------------------------ BMP, and the bitmaps in icons */

typedef struct bmp {
    uint32_t w, h, bits, rle; /* rle: 0, 4 or 8 */
    int down;                 /* the top row is first */
    uint32_t mask[4];
    const uint8_t *pal;
    unsigned colors, step; /* of the palette */
    size_t data;           /* where rows would begin right behind the headers */
    uint32_t dpi_x, dpi_y;
} bmp;

/* a DIB header and what belongs to it */
static int bmp_head(const uint8_t *p, size_t n, bmp *b) {
    uint32_t size, kind = 0, used = 0;
    memset(b, 0, sizeof *b);
    if (n < 12) return AIMG_ERR_CORRUPT;
    size = aim_le32(p);
    if (size > n) return AIMG_ERR_CORRUPT;
    if (size == 12) {
        b->w = aim_le16(p + 4);
        b->h = aim_le16(p + 6);
        b->bits = aim_le16(p + 10);
        b->step = 3;
    } else if (size >= 40 && size <= 256) {
        const uint32_t h = aim_le32(p + 8);
        b->w = aim_le32(p + 4);
        b->down = h >> 31 != 0;
        b->h = b->down ? 0 - h : h;
        b->bits = aim_le16(p + 14);
        b->step = 4;
        kind = aim_le32(p + 16);
        b->dpi_x = (uint32_t)(((uint64_t)aim_le32(p + 24) * 254 + 5000) / 10000);
        b->dpi_y = (uint32_t)(((uint64_t)aim_le32(p + 28) * 254 + 5000) / 10000);
        used = aim_le32(p + 32);
    } else {
        return AIMG_ERR_UNSUPPORTED;
    }
    if (b->w >> 31 || b->h >> 31 || !b->w || !b->h) return AIMG_ERR_CORRUPT;
    if (kind == 4 || kind == 5) return AIMG_ERR_UNSUPPORTED; /* a JPEG or PNG for a printer */
    b->data = size;
    if (kind == 3 || kind == 6) {
        const unsigned k = kind == 6 || size >= 56 ? 4 : 3, at = 40;
        unsigned i;
        if (b->bits != 16 && b->bits != 32) return AIMG_ERR_CORRUPT;
        if (size == 40) b->data += 4 * (size_t)k;
        if (n < at + 4 * k) return AIMG_ERR_CORRUPT;
        for (i = 0; i < k; i++) b->mask[i] = aim_le32(p + at + 4 * i);
        for (i = 0; i < 4; i++) { /* one run of bits each */
            const uint32_t m = b->mask[i];
            if (m && ((m + (m & (0 - m))) & m)) return AIMG_ERR_CORRUPT;
            if (b->bits == 16 && m >> 16) return AIMG_ERR_CORRUPT;
        }
    } else if (kind == 1 || kind == 2) {
        b->rle = kind == 1 ? 8 : 4;
        if (b->bits != b->rle || b->down) return AIMG_ERR_CORRUPT;
    } else if (kind) {
        return AIMG_ERR_UNSUPPORTED;
    } else if (b->bits == 16) {
        b->mask[0] = 0x7c00, b->mask[1] = 0x3e0, b->mask[2] = 0x1f;
    } else if (b->bits == 32) {
        b->mask[0] = 0xff0000, b->mask[1] = 0xff00, b->mask[2] = 0xff;
        if (size >= 56 && aim_le32(p + 52) == 0xff000000u) b->mask[3] = 0xff000000u;
    }
    if (b->bits == 1 || b->bits == 4 || b->bits == 8) {
        b->colors = used && used < 1u << b->bits ? used : 1u << b->bits;
        if (b->colors * b->step > n - b->data) return AIMG_ERR_CORRUPT;
        b->pal = p + b->data;
        b->data += (size_t)b->colors * b->step;
        if (used > b->colors && used <= 256) b->data += (size_t)(used - b->colors) * b->step;
    } else if (b->bits != 16 && b->bits != 24 && b->bits != 32) {
        return AIMG_ERR_CORRUPT;
    }
    return AIMG_OK;
}

static uint8_t channel(uint32_t v, uint32_t mask) {
    uint32_t top;
    if (!mask) return 0;
    while (!(mask & 1)) mask >>= 1, v >>= 1;
    v &= mask;
    top = mask;
    while (top > 0xffff) top >>= 1, v >>= 1;
    return (uint8_t)(v * 255 / top);
}

/* run-length coded indices, rows from the bottom up */
static int bmp_rle(const bmp *b, const uint8_t *s, size_t n, uint8_t *ix) {
    const uint8_t *const end = s + n;
    uint32_t x = 0, y = 0, i;
    while (end - s >= 2) {
        const unsigned k = s[0], v = s[1];
        s += 2;
        if (k) {
            if (y >= b->h || k > b->w - x) return AIMG_ERR_CORRUPT;
            for (i = 0; i < k; i++) ix[(size_t)(b->h - 1 - y) * b->w + x++] = (uint8_t)(b->rle == 8 ? v : i & 1 ? v & 15 : v >> 4);
        } else if (v == 0) {
            x = 0;
            if (y < b->h) y++;
        } else if (v == 1) {
            return AIMG_OK;
        } else if (v == 2) {
            if (end - s < 2 || s[0] > b->w - x || s[1] > b->h - y) return AIMG_ERR_CORRUPT;
            x += s[0], y += s[1];
            s += 2;
        } else {
            const size_t bytes = b->rle == 8 ? v : (v + 1) / 2;
            if (y >= b->h || v > b->w - x || (size_t)(end - s) < bytes) return AIMG_ERR_CORRUPT;
            for (i = 0; i < v; i++) ix[(size_t)(b->h - 1 - y) * b->w + x++] = (uint8_t)(b->rle == 8 ? s[i] : i & 1 ? s[i / 2] & 15 : s[i / 2] >> 4);
            s += bytes;
            if ((bytes & 1) && s < end) s++;
        }
    }
    return y + 1 >= b->h ? AIMG_OK : AIMG_ERR_CORRUPT; /* no end mark: fine behind the last row */
}

/* p: the DIB header; at: where its rows are, 0: right behind the headers */
static int bmp_decode(const uint8_t *p, size_t n, size_t at, int icon, const aim_dec *o, aimg_image *img) {
    bmp b;
    uint8_t *ix = NULL, pal[1024];
    uint64_t stride, need, and_stride = 0;
    uint32_t x, y;
    unsigned i, per, seen = 0;
    int alpha, rc = bmp_head(p, n, &b);
    if (rc) return rc;
    if (icon) { /* the picture and a mask of one bit a pixel on top of each other */
        if (b.down || b.rle || b.h < 2) return AIMG_ERR_CORRUPT;
        b.h /= 2;
        if (b.bits == 32) b.mask[3] = 0xff000000u;
        and_stride = ((uint64_t)b.w + 31) / 32 * 4;
    }
    if (!at) at = b.data;
    alpha = icon || b.mask[3];
    per = alpha ? 4 : 3;
    if ((rc = aim_check_size(&o->lim, b.w, b.h, 4)) != 0) return rc;
    if (at > n) return AIMG_ERR_CORRUPT;
    stride = ((uint64_t)b.w * b.bits + 31) / 32 * 4;
    need = stride * b.h;
    if (!b.rle && need > n - at) {
        /* the last row's padding may be missing */
        if (need - (n - at) > stride - ((uint64_t)b.w * b.bits + 7) / 8 || icon) return AIMG_ERR_CORRUPT;
    }
    memset(pal, 0, sizeof pal);
    for (i = 0; i < b.colors; i++) pal[4 * i] = b.pal[b.step * i + 2], pal[4 * i + 1] = b.pal[b.step * i + 1], pal[4 * i + 2] = b.pal[b.step * i];
    for (i = 0; i < 256; i++) pal[4 * i + 3] = 255;
    if (b.rle) {
        if (!(ix = (uint8_t *)aim_array((uint64_t)b.w * b.h, 1, 1))) return AIMG_ERR_NOMEM;
        if ((rc = bmp_rle(&b, p + at, n - at, ix)) != 0) {
            aim_free(ix);
            return rc;
        }
    }
    if ((rc = aim_image_make(img, b.w, b.h, alpha ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8)) != 0) {
        aim_free(ix);
        return rc;
    }
    for (y = 0; y < b.h; y++) {
        const uint8_t *s = b.rle ? ix + (size_t)y * b.w : p + at + (size_t)stride * (b.down ? y : b.h - 1 - y);
        uint8_t *d = img->pixels + y * img->stride;
        if (b.bits == 24) {
            for (x = 0; x < b.w; x++, s += 3, d += per) {
                d[0] = s[2], d[1] = s[1], d[2] = s[0];
                if (alpha) d[3] = 255;
            }
        } else if (b.bits <= 8) {
            for (x = 0; x < b.w; x++, d += per) {
                const unsigned v = b.rle || b.bits == 8 ? s[x] : s[(size_t)x * b.bits >> 3] >> (8 - b.bits - (x * b.bits & 7)) & ((1u << b.bits) - 1);
                memcpy(d, pal + 4 * v, per);
            }
        } else {
            const int plain = b.bits == 32 && b.mask[0] == 0xff0000 && b.mask[1] == 0xff00 && b.mask[2] == 0xff;
            for (x = 0; x < b.w; x++, s += b.bits / 8, d += per) {
                if (plain) {
                    d[0] = s[2], d[1] = s[1], d[2] = s[0];
                } else {
                    const uint32_t v = b.bits == 32 ? aim_le32(s) : aim_le16(s);
                    for (i = 0; i < 3; i++) d[i] = channel(v, b.mask[i]);
                }
                if (alpha) d[3] = plain && b.mask[3] == 0xff000000u ? s[3] : b.mask[3] ? channel(b.bits == 32 ? aim_le32(s) : aim_le16(s), b.mask[3]) : 255, seen |= d[3];
            }
        }
    }
    aim_free(ix);
    if (icon && (b.bits != 32 || !seen)) { /* no alpha of its own: the mask's zeros are opaque */
        const uint8_t *const mask = p + at + (size_t)need;
        const size_t left = n - at - (size_t)need;
        int there = and_stride * b.h <= left;
        /* some writers do not pad the mask's rows; without a mask all is opaque */
        if (!there && ((uint64_t)b.w + 7) / 8 * b.h == left) and_stride = ((uint64_t)b.w + 7) / 8, there = 1;
        for (y = 0; y < b.h; y++) {
            const uint8_t *const s = there ? mask + (size_t)and_stride * (b.h - 1 - y) : NULL;
            uint8_t *d = img->pixels + y * img->stride;
            for (x = 0; x < b.w; x++, d += 4) d[3] = s && (s[x >> 3] >> (7 - (x & 7)) & 1) ? 0 : 255;
        }
    }
    return AIMG_OK;
}

static int bmp_file(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    size_t at;
    if (n < 26) return AIMG_ERR_CORRUPT;
    at = aim_le32(p + 10);
    if (at && at < 14) return AIMG_ERR_CORRUPT;
    return bmp_decode(p + 14, n - 14, at ? at - 14 : 0, 0, o, img);
}

static int bmp_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b) {
    const int alpha = aim_has_alpha(img->pixfmt);
    const unsigned per = alpha ? 4 : 3;
    const uint32_t head = alpha ? 108 : 40;
    const uint64_t stride = ((uint64_t)img->w * per + 3) & ~(uint64_t)3, size = stride * img->h;
    uint8_t *line;
    uint32_t x, y;
    if (size > 0xffffffffu - 14 - head) return AIMG_ERR_LIMIT;
    if (!(line = (uint8_t *)aim_array(img->w, 4, 0))) return AIMG_ERR_NOMEM;
    aim_put(b, "BM", 2);
    aim_putle(b, (uint32_t)size + 14 + head, 4);
    aim_putle(b, 0, 4);
    aim_putle(b, 14 + head, 4);
    aim_putle(b, head, 4);
    aim_putle(b, img->w, 4);
    aim_putle(b, img->h, 4);
    aim_putle(b, 1, 2);
    aim_putle(b, 8 * per, 2);
    aim_putle(b, alpha ? 3 : 0, 4);
    aim_putle(b, (uint32_t)size, 4);
    aim_putle(b, (uint32_t)(((uint64_t)o->dpi_x * 10000 + 127) / 254), 4);
    aim_putle(b, (uint32_t)(((uint64_t)o->dpi_y * 10000 + 127) / 254), 4);
    aim_putle(b, 0, 4);
    aim_putle(b, 0, 4);
    if (alpha) { /* version 4: masks with alpha, sRGB, no endpoints and gammas */
        for (x = 0; x < 4; x++) aim_putle(b, x == 3 ? 0xff000000u : 0xff0000u >> (8 * x), 4);
        aim_putle(b, 0x73524742, 4);
        for (x = 0; x < 12; x++) aim_putle(b, 0, 4);
    }
    for (y = img->h; y-- > 0;) {
        uint8_t *d = aim_room(b, (size_t)stride);
        const uint8_t *s = line;
        if (!d) break;
        aim_row_rgba(img->pixels + y * img->stride, img->pixfmt, img->w, line);
        memset(d + stride - 4, 0, 4);
        for (x = 0; x < img->w; x++, s += 4, d += per) {
            d[0] = s[2], d[1] = s[1], d[2] = s[0];
            if (alpha) d[3] = s[3];
        }
        b->n += (size_t)stride;
    }
    aim_free(line);
    return b->rc;
}

/* ------------------------------------------------------------------ ICO, CUR */

int aim_ico_entry(const uint8_t *p, size_t n, unsigned i, unsigned *count, aim_icon *e) {
    unsigned k;
    if (n < 22 || p[0] || p[1] || p[3] || p[2] < 1 || p[2] > 2) return AIMG_ERR_CORRUPT;
    k = aim_le16(p + 4);
    if (!k) return AIMG_ERR_CORRUPT;
    if (k > 256) return AIMG_ERR_LIMIT;
    if (n - 6 < 16 * (size_t)k) return AIMG_ERR_CORRUPT;
    if (count) *count = k;
    if (i >= k) return AIMG_ERR_ARG;
    p += 6 + 16 * (size_t)i;
    e->w = p[0] ? p[0] : 256;
    e->h = p[1] ? p[1] : 256;
    e->bits = p[-4 - 16 * (ptrdiff_t)i] == 1 ? aim_le16(p + 6) : 0; /* a cursor has its hot spot there */
    e->size = aim_le32(p + 8);
    e->off = aim_le32(p + 12);
    return e->off > n || e->size > n - e->off || e->size < 12 ? AIMG_ERR_CORRUPT : AIMG_OK;
}

int aim_ico_pick(const uint8_t *p, size_t n, int index, aim_icon *e) {
    unsigned count = 1, i;
    int rc, found = 0;
    if (index < 0) return AIMG_ERR_ARG;
    if (index) return aim_ico_entry(p, n, (unsigned)index - 1, &count, e);
    for (i = 0; i < count; i++) {
        aim_icon t;
        if ((rc = aim_ico_entry(p, n, i, &count, &t)) != 0) return rc;
        if (!found || t.w * t.h > e->w * e->h || (t.w * t.h == e->w * e->h && t.bits > e->bits)) *e = t, found = 1;
    }
    return AIMG_OK;
}

static int ico_decode(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    aim_icon e;
    const int rc = aim_ico_pick(p, n, o->index, &e);
    if (rc) return rc;
    if (aimg_detect(p + e.off, e.size) == AIMG_FMT_PNG) return aim_png_decode(p + e.off, e.size, o, img);
    return bmp_decode(p + e.off, e.size, 0, 1, o, img);
}

/* ------------------------------------------------------------------ PPM, PGM, PAM */

typedef struct pnm {
    uint32_t w, h, depth, max;
    size_t data;
} pnm;

static int is_space(unsigned c) { return c == ' ' || (c >= 9 && c <= 13); }

/* the next word of a header: its start and length, 0 when there is none */
static size_t word(const uint8_t *p, size_t n, size_t *at, const uint8_t **s) {
    size_t i = *at, a;
    while (i < n && (is_space(p[i]) || p[i] == '#'))
        if (p[i++] == '#')
            while (i < n && p[i] != '\n') i++;
    for (a = i; i < n && !is_space(p[i]) && p[i] != '#'; i++) {
    }
    *s = p + a;
    *at = i;
    return i - a;
}
static int number(const uint8_t *p, size_t n, size_t *at, uint32_t *v) {
    const uint8_t *s;
    size_t k = word(p, n, at, &s);
    if (!k || k > 9) return 0;
    for (*v = 0; k; k--, s++) {
        if (*s < '0' || *s > '9') return 0;
        *v = *v * 10 + (*s - '0');
    }
    return 1;
}

static int pnm_head(const uint8_t *p, size_t n, pnm *a) {
    size_t at = 2;
    memset(a, 0, sizeof *a);
    if (n < 3) return AIMG_ERR_CORRUPT;
    if (p[1] == '7') {
        for (;;) {
            const uint8_t *s;
            const size_t k = word(p, n, &at, &s);
            int good = 1;
            if (!k) return AIMG_ERR_CORRUPT;
            if (k == 6 && !memcmp(s, "ENDHDR", 6)) break;
            if (k == 5 && !memcmp(s, "WIDTH", 5)) good = number(p, n, &at, &a->w);
            else if (k == 6 && !memcmp(s, "HEIGHT", 6)) good = number(p, n, &at, &a->h);
            else if (k == 5 && !memcmp(s, "DEPTH", 5)) good = number(p, n, &at, &a->depth);
            else if (k == 6 && !memcmp(s, "MAXVAL", 6)) good = number(p, n, &at, &a->max);
            else while (at < n && p[at] != '\n') at++; /* TUPLTYPE: the depth says the same */
            if (!good) return AIMG_ERR_CORRUPT;
        }
    } else {
        a->depth = p[1] == '6' ? 3 : 1;
        if (!number(p, n, &at, &a->w) || !number(p, n, &at, &a->h) || !number(p, n, &at, &a->max)) return AIMG_ERR_CORRUPT;
    }
    if (at >= n || !is_space(p[at]) || !a->w || !a->h || !a->max || a->max > 65535) return AIMG_ERR_CORRUPT;
    if (a->depth < 1 || a->depth > 4) return AIMG_ERR_UNSUPPORTED;
    a->data = at + 1;
    return AIMG_OK;
}

static int pnm_decode(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    pnm a;
    size_t k, count;
    const uint8_t *s;
    uint8_t *d;
    int rc = pnm_head(p, n, &a);
    if (rc) return rc;
    if ((rc = aim_check_size(&o->lim, a.w, a.h, a.depth)) != 0) return rc;
    count = (size_t)a.w * a.h * a.depth;
    if (count > (n - a.data) / (a.max > 255 ? 2 : 1)) return AIMG_ERR_CORRUPT;
    if ((rc = aim_image_make(img, a.w, a.h, (int)a.depth)) != 0) return rc; /* AIMG_PIX_GRAY8 to RGBA8 are 1 to 4 */
    s = p + a.data;
    d = img->pixels;
    if (a.max == 255) {
        memcpy(d, s, count);
    } else {
        for (k = 0; k < count; k++) {
            const uint32_t v = a.max > 255 ? aim_be16(s + 2 * k) : s[k];
            d[k] = (uint8_t)(((v > a.max ? a.max : v) * 255 + a.max / 2) / a.max);
        }
    }
    return AIMG_OK;
}

static void put_number(aim_buf *b, uint32_t v) {
    char s[10];
    int i = 10;
    do s[--i] = (char)('0' + v % 10);
    while (v /= 10);
    aim_put(b, s + i, (size_t)(10 - i));
}

static int pnm_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b) {
    static const char TYPE[4][16] = {"GRAYSCALE", "GRAYSCALE_ALPHA", "RGB", "RGB_ALPHA"};
    uint32_t y;
    const unsigned per = (unsigned)img->pixfmt; /* GRAY8 to RGBA8 */
    if (o->format == AIMG_FMT_PAM) {
        aim_put(b, "P7\nWIDTH ", 9);
        put_number(b, img->w);
        aim_put(b, "\nHEIGHT ", 8);
        put_number(b, img->h);
        aim_put(b, "\nDEPTH ", 7);
        put_number(b, per);
        aim_put(b, "\nMAXVAL 255\nTUPLTYPE ", 21);
        aim_put(b, TYPE[per - 1], strlen(TYPE[per - 1]));
        aim_put(b, "\nENDHDR\n", 8);
    } else {
        aim_put(b, o->format == AIMG_FMT_PGM ? "P5\n" : "P6\n", 3);
        put_number(b, img->w);
        aim_put(b, " ", 1);
        put_number(b, img->h);
        aim_put(b, "\n255\n", 5);
    }
    aim_room(b, (size_t)img->w * per * img->h);
    for (y = 0; y < img->h; y++) aim_put(b, img->pixels + y * img->stride, (size_t)img->w * per);
    return b->rc;
}

/* ------------------------------------------------------------------ all of them */

int aim_simple_decode(int format, const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    switch (format) {
    case AIMG_FMT_QOI: return qoi_decode(p, n, o, img);
    case AIMG_FMT_BMP: return bmp_file(p, n, o, img);
    case AIMG_FMT_ICO: return ico_decode(p, n, o, img);
    default: return pnm_decode(p, n, o, img);
    }
}

/* the picture is in a pixel format that the file format has */
int aim_simple_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b) {
    switch (o->format) {
    case AIMG_FMT_QOI: return qoi_encode(img, b);
    case AIMG_FMT_BMP: return bmp_encode(img, o, b);
    default: return pnm_encode(img, o, b);
    }
}

int aim_simple_info(int format, const uint8_t *p, size_t n, aimg_info *f) {
    int rc;
    f->bit_depth = 8;
    f->channels = 3;
    f->colorspace = AIMG_CS_RGB;
    if (format == AIMG_FMT_QOI) {
        rc = qoi_head(p, n, &f->width, &f->height);
        if (!rc) f->channels = p[12], f->has_alpha = p[12] == 4;
    } else if (format == AIMG_FMT_BMP) {
        bmp b;
        rc = n < 26 ? AIMG_ERR_CORRUPT : bmp_head(p + 14, n - 14, &b);
        if (rc) return rc;
        f->width = b.w, f->height = b.h;
        f->dpi_x = b.dpi_x, f->dpi_y = b.dpi_y;
        f->has_alpha = b.mask[3] != 0;
        f->channels = 3 + f->has_alpha;
        f->bit_depth = b.bits <= 8 ? (int)b.bits : b.bits == 16 ? 5 : 8;
        if (b.bits <= 8) f->colorspace = AIMG_CS_INDEXED;
    } else if (format == AIMG_FMT_ICO) {
        aim_icon e;
        unsigned count = 0;
        if ((rc = aim_ico_entry(p, n, 0, &count, &e)) != 0 || (rc = aim_ico_pick(p, n, 0, &e)) != 0) return rc;
        /* the picture's own header counts, not what the directory says of it */
        if (aimg_detect(p + e.off, e.size) == AIMG_FMT_PNG) {
            aimg_info t;
            memset(&t, 0, sizeof t);
            if ((rc = aim_png_info(p + e.off, e.size, &t)) != 0) return rc;
            f->width = t.width, f->height = t.height;
            f->channels = t.channels, f->has_alpha = t.has_alpha;
            f->bit_depth = t.bit_depth, f->colorspace = t.colorspace;
        } else {
            bmp b;
            if ((rc = bmp_head(p + e.off, e.size, &b)) != 0) return rc;
            if (b.h < 2) return AIMG_ERR_CORRUPT;
            f->width = b.w, f->height = b.h / 2;
            f->channels = 4, f->has_alpha = 1;
            if (b.bits <= 8) f->bit_depth = (int)b.bits, f->colorspace = AIMG_CS_INDEXED;
        }
        f->frame_count = count;
    } else {
        pnm a;
        if ((rc = pnm_head(p, n, &a)) != 0) return rc;
        f->width = a.w, f->height = a.h;
        f->channels = (int)a.depth;
        f->has_alpha = !(a.depth & 1);
        f->bit_depth = a.max > 255 ? 16 : 8;
        if (a.depth < 3) f->colorspace = AIMG_CS_GRAY;
    }
    return rc;
}
