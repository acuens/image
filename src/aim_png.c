/*
 * aim_png.c - PNG (RFC 2083), both ways, on top of acuens/pack: Deflate, CRC-32 and the row
 * predictors are its public functions.
 *
 * Decoder: every color type and depth, Adam7, tRNS; of an animation (APNG) the default picture. The
 * size of the pixels is known before IDAT is decompressed and is the most it may produce. 16-bit
 * samples keep their high byte.
 *
 * Encoder: the smallest type the picture fits into without loss - gray of 1 to 8 bits, a palette of
 * 1 to 8 bits, gray with alpha, RGB, RGBA - or a palette made by aim_quant.c.
 */
#include "aim_internal.h"

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
static const uint8_t SIGNATURE[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
/* Adam7: where a pass starts and its steps, as shifts */
static const uint8_t PASS[7][4] = {{0, 0, 3, 3}, {4, 0, 3, 3}, {0, 4, 2, 3}, {2, 0, 2, 2}, {0, 2, 1, 2}, {1, 0, 1, 1}, {0, 1, 0, 1}};

typedef struct chunk {
    uint32_t tag, n;
    const uint8_t *p; /* data; the CRC is behind it */
} chunk;

/* the chunk at *at: 1, 0 at the end of the data, negative when it does not fit */
static int next_chunk(const uint8_t *p, size_t n, size_t *at, chunk *c) {
    if (*at == n) return 0;
    if (n - *at < 12) return AIMG_ERR_CORRUPT;
    c->n = aim_be32(p + *at);
    c->tag = aim_be32(p + *at + 4);
    c->p = p + *at + 8;
    if (c->n > 0x7fffffff || c->n > n - *at - 12) return AIMG_ERR_CORRUPT;
    *at += (size_t)c->n + 12;
    return 1;
}

typedef struct png {
    uint32_t w, h;
    unsigned depth, type, adam7, channels;
    const uint8_t *plte, *trns;
    uint32_t plte_n, trns_n;
} png;

static int read_ihdr(png *g, const chunk *c) {
    static const uint8_t CHANNELS[7] = {1, 0, 3, 1, 2, 0, 4}, DEPTHS[7] = {0x1f, 0, 0x18, 0xf, 0x18, 0, 0x18}; /* bit k: 2^k bits */
    if (c->tag != TAG('I', 'H', 'D', 'R') || c->n != 13) return AIMG_ERR_CORRUPT;
    g->w = aim_be32(c->p);
    g->h = aim_be32(c->p + 4);
    g->depth = c->p[8];
    g->type = c->p[9];
    g->adam7 = c->p[12];
    if (!g->w || !g->h || g->w > 0x7fffffff || g->h > 0x7fffffff || g->type > 6 || !CHANNELS[g->type] || c->p[10] || c->p[11] || g->adam7 > 1)
        return AIMG_ERR_CORRUPT;
    if (!g->depth || g->depth > 16 || (g->depth & (g->depth - 1)) || !(DEPTHS[g->type] >> aim_high(g->depth) & 1)) return AIMG_ERR_CORRUPT;
    g->channels = CHANNELS[g->type];
    return AIMG_OK;
}

static uint64_t row_bytes(const png *g, uint32_t w) { return ((uint64_t)w * g->channels * g->depth + 7) >> 3; }

static int pass_size(const png *g, int pass, uint32_t *w, uint32_t *h) {
    const uint8_t *const a = PASS[pass];
    *w = (uint32_t)(((uint64_t)g->w - a[0] + (1u << a[2]) - 1) >> a[2]);
    *h = (uint32_t)(((uint64_t)g->h - a[1] + (1u << a[3]) - 1) >> a[3]);
    if (g->w <= a[0]) *w = 0;
    if (g->h <= a[1]) *h = 0;
    return *w && *h;
}

/* one row of samples as pixels; pal: RGBA by index */
static void expand(const png *g, const uint8_t *s, uint32_t w, const uint8_t *pal, uint8_t *d) {
    const unsigned bits = g->depth, ch = g->channels, key = g->trns != NULL && g->type != 3;
    uint32_t x;
    unsigned c;
    if (bits < 8) { /* one sample a pixel */
        const unsigned mask = (1u << bits) - 1, up = 255 / mask, want = key ? aim_be16(g->trns) : 0x10000;
        for (x = 0; x < w; x++) {
            const unsigned v = s[(size_t)x * bits >> 3] >> (8 - bits - (x * bits & 7)) & mask;
            if (g->type == 3) {
                memcpy(d, pal + 4 * v, g->trns ? 4 : 3);
                d += g->trns ? 4 : 3;
            } else {
                *d++ = (uint8_t)(v * up);
                if (key) *d++ = v == want ? 0 : 255;
            }
        }
        return;
    }
    if (g->type == 3) {
        const unsigned per = g->trns ? 4 : 3;
        for (x = 0; x < w; x++, d += per) memcpy(d, pal + 4 * (size_t)s[x], per);
        return;
    }
    for (x = 0; x < w; x++) {
        unsigned same = key;
        for (c = 0; c < ch; c++) {
            const unsigned v = bits == 16 ? aim_be16(s) : s[0];
            if (same && v != aim_be16(g->trns + 2 * c)) same = 0;
            *d++ = s[0];
            s += bits >> 3;
        }
        if (key) *d++ = same ? 0 : 255;
    }
}

static int rows_back(const png *g, uint8_t *raw, uint32_t w, uint32_t h) {
    size_t made;
    const size_t n = (size_t)(row_bytes(g, w) + 1) * h;
    return aim_rc(apack_predict_decode(15, g->channels, g->depth, w, raw, n, raw, n, &made));
}

static int decode(const png *g, const uint8_t *idat, size_t idat_n, const aim_dec *o, aimg_image *img) {
    const int alpha = g->trns || g->type >= 4;
    const int fmt = g->type == 0 || g->type == 4 ? (alpha ? AIMG_PIX_GRAYA8 : AIMG_PIX_GRAY8) : alpha ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8;
    const unsigned per = aimg_pixel_size(fmt);
    uint64_t need = 0;
    uint32_t w, h, x, y;
    uint8_t pal[1024], *raw, *line;
    size_t got, used;
    int rc, pass;
    if ((rc = aim_check_size(&o->lim, g->w, g->h, per)) != 0) return rc;
    if (g->adam7) {
        for (pass = 0; pass < 7; pass++)
            if (pass_size(g, pass, &w, &h)) need += (row_bytes(g, w) + 1) * h;
    } else {
        need = (row_bytes(g, g->w) + 1) * g->h;
    }
    if (need > o->lim.max_bytes + g->h || need > AIM_ALLOC_MAX) return AIMG_ERR_LIMIT;
    if (need / 1040 > idat_n) return AIMG_ERR_CORRUPT; /* Deflate never makes so much of so little */
    if (!(raw = (uint8_t *)aim_malloc((size_t)need))) return AIMG_ERR_NOMEM;
    rc = aim_rc(apack_inflate_into(idat, idat_n, APACK_ZLIB, raw, (size_t)need, &got, &used));
    if (!rc && got != need) rc = AIMG_ERR_CORRUPT;
    if (!rc && !g->adam7 && !(rc = rows_back(g, raw, g->w, g->h)) && g->depth == 8 && g->type != 3 && !g->trns) {
        memset(img, 0, sizeof *img); /* these samples are pixels already */
        img->w = g->w, img->h = g->h, img->stride = (size_t)g->w * per, img->pixfmt = fmt, img->pixels = raw;
        return AIMG_OK;
    }
    if (!rc) rc = aim_image_make(img, g->w, g->h, fmt);
    if (rc) {
        aim_free(raw);
        return rc;
    }
    if (g->type == 3) {
        memset(pal, 0, sizeof pal); /* an index behind the palette is black */
        for (x = 0; x < 256; x++) {
            if (x < g->plte_n / 3) memcpy(pal + 4 * x, g->plte + 3 * x, 3);
            pal[4 * x + 3] = x < g->trns_n ? g->trns[x] : 255;
        }
    }
    if (!g->adam7) {
        for (y = 0; y < g->h; y++) expand(g, raw + (size_t)row_bytes(g, g->w) * y, g->w, pal, img->pixels + y * img->stride);
    } else if (!(line = (uint8_t *)aim_array(g->w, per, 0))) {
        rc = AIMG_ERR_NOMEM;
    } else {
        uint8_t *s = raw;
        for (pass = 0; !rc && pass < 7; pass++) {
            const uint8_t *const a = PASS[pass];
            if (!pass_size(g, pass, &w, &h)) continue;
            if ((rc = rows_back(g, s, w, h)) != 0) break;
            for (y = 0; y < h; y++) {
                uint8_t *d = img->pixels + (((size_t)y << a[3]) + a[1]) * img->stride + (size_t)a[0] * per;
                const uint8_t *q = line;
                expand(g, s + (size_t)row_bytes(g, w) * y, w, pal, line);
                for (x = 0; x < w; x++, q += per, d += (size_t)per << a[2]) memcpy(d, q, per);
            }
            s += (size_t)(row_bytes(g, w) + 1) * h;
        }
        aim_free(line);
    }
    aim_free(raw);
    return rc;
}

int aim_png_decode(const uint8_t *p, size_t n, const aim_dec *o, aimg_image *img) {
    size_t at = 8, start = 0, total = 0;
    int rc, parts = 0, done = 0;
    const uint8_t *idat = NULL;
    uint8_t *joined = NULL;
    chunk c;
    png g;
    memset(&g, 0, sizeof g);
    if (n < 8 || memcmp(p, SIGNATURE, 8)) return AIMG_ERR_CORRUPT;
    while ((rc = next_chunk(p, n, &at, &c)) > 0) {
        if (apack_crc32(0, c.p - 4, (size_t)c.n + 4) != aim_be32(c.p + c.n)) return AIMG_ERR_CRC;
        if (!g.w) {
            if ((rc = read_ihdr(&g, &c)) != 0) return rc;
            if ((rc = aim_check_size(&o->lim, g.w, g.h, 1)) != 0) return rc;
            continue;
        }
        if (c.tag == TAG('I', 'D', 'A', 'T')) {
            if (done) return AIMG_ERR_CORRUPT; /* they come one after another */
            if (!parts++) idat = c.p, start = (size_t)(c.p - p) - 8;
            total += c.n; /* a part of n */
            continue;
        }
        done = parts != 0;
        if (c.tag == TAG('I', 'E', 'N', 'D')) break;
        if (c.tag == TAG('P', 'L', 'T', 'E')) {
            if (g.plte || done || c.n % 3 || !c.n || c.n > 768) return AIMG_ERR_CORRUPT;
            g.plte = c.p, g.plte_n = c.n;
        } else if (c.tag == TAG('t', 'R', 'N', 'S')) {
            if (done || g.trns || g.type >= 4 || (g.type == 3 ? !g.plte || c.n > 256 || !c.n : c.n != 2 * g.channels)) return AIMG_ERR_CORRUPT;
            g.trns = c.p, g.trns_n = c.n;
        } else if (!(c.tag >> 24 & 0x20)) {
            return AIMG_ERR_UNSUPPORTED; /* a critical chunk nobody knows */
        }
    }
    if (rc < 0 && !parts) return rc; /* what is cut off behind the picture does not matter */
    if (!parts || (g.type == 3 && !g.plte)) return AIMG_ERR_CORRUPT;
    if (parts > 1) {
        uint8_t *q;
        if (!(q = joined = (uint8_t *)aim_malloc(total))) return AIMG_ERR_NOMEM;
        for (at = start; parts--; q += c.n) {
            next_chunk(p, n, &at, &c);
            memcpy(q, c.p, c.n);
        }
        idat = joined;
    }
    rc = decode(&g, idat, total, o, img);
    aim_free(joined);
    return rc;
}

static uint32_t to_dpi(uint32_t per_meter) { return (uint32_t)(((uint64_t)per_meter * 254 + 5000) / 10000); }

int aim_png_info(const uint8_t *p, size_t n, aimg_info *f) {
    size_t at = 8;
    int rc, first = 1, picture = 0;
    chunk c;
    png g;
    memset(&g, 0, sizeof g);
    while ((rc = next_chunk(p, n, &at, &c)) > 0) {
        if (first) {
            if ((rc = read_ihdr(&g, &c)) != 0) return rc;
            first = 0;
            f->width = g.w, f->height = g.h;
            f->bit_depth = (int)g.depth;
            f->channels = g.type == 3 ? 3 : (int)g.channels;
            f->colorspace = g.type == 3 ? AIMG_CS_INDEXED : g.type == 0 || g.type == 4 ? AIMG_CS_GRAY : AIMG_CS_RGB;
            f->has_alpha = g.type >= 4;
            f->progressive = (int)g.adam7;
            continue;
        }
        switch (c.tag) {
        case TAG('t', 'R', 'N', 'S'):
            if (!f->has_alpha) f->channels++;
            f->has_alpha = 1;
            break;
        case TAG('p', 'H', 'Y', 's'):
            if (c.n == 9 && c.p[8] == 1) f->dpi_x = to_dpi(aim_be32(c.p)), f->dpi_y = to_dpi(aim_be32(c.p + 4));
            break;
        case TAG('a', 'c', 'T', 'L'):
            if (c.n == 8 && aim_be32(c.p)) f->animated = 1, f->frame_count = aim_be32(c.p);
            break;
        case TAG('i', 'C', 'C', 'P'): {
            uint32_t k = 0;
            while (k < c.n && k < 80 && c.p[k]) k++;
            if (k + 2 < c.n && !c.p[k]) {
                f->has_icc = 1;
                f->icc_parts = 1;
                f->icc_offset = (size_t)(c.p - p) + k + 2;
                f->icc_size = c.n - k - 2;
            }
            break;
        }
        case TAG('e', 'X', 'I', 'f'):
            f->has_exif = 1;
            aim_exif_parse(c.p, c.n, f);
            break;
        case TAG('i', 'T', 'X', 't'):
            if (c.n > 17 && !memcmp(c.p, "XML:com.adobe.xmp", 18)) f->has_xmp = 1;
            else f->has_text = 1;
            break;
        case TAG('t', 'E', 'X', 't'):
        case TAG('z', 'T', 'X', 't'): f->has_text = 1; break;
        case TAG('I', 'D', 'A', 'T'): picture = 1; break;
        case TAG('I', 'E', 'N', 'D'): return picture ? AIMG_OK : AIMG_ERR_CORRUPT;
        default: break;
        }
    }
    return first ? AIMG_ERR_CORRUPT : rc && !picture ? rc : AIMG_OK;
}

/* ------------------------------------------------------------------ encoder */

static void put_chunk(aim_buf *b, uint32_t tag, const void *p, size_t n) {
    uint8_t t[4];
    uint32_t crc;
    if (n > 0x7fffffff) b->rc = AIMG_ERR_LIMIT;
    t[0] = (uint8_t)(tag >> 24), t[1] = (uint8_t)(tag >> 16), t[2] = (uint8_t)(tag >> 8), t[3] = (uint8_t)tag;
    crc = apack_crc32(apack_crc32(0, t, 4), p, n);
    aim_putbe(b, (uint32_t)n, 4);
    aim_put(b, t, 4);
    aim_put(b, p, n);
    aim_putbe(b, crc, 4);
}

/* an exact palette, colors with alpha first, and indices; 0 colors when there are more than 256 */
static int exact_palette(const uint8_t *rgba, size_t px, uint8_t pal[1024], unsigned *count, uint8_t **indices) {
    enum { SLOTS = 1024 };
    uint32_t key[256], last = 0;
    uint16_t slot[SLOTS]; /* index + 1 */
    uint8_t place[256], *ix;
    unsigned n = 0, pass, i, at = 0;
    size_t k;
    memset(slot, 0, sizeof slot);
    *count = 0;
    *indices = NULL;
    for (pass = 0; pass < 2; pass++) {
        if (pass && !(*indices = (uint8_t *)aim_malloc(px))) return AIMG_ERR_NOMEM;
        ix = *indices;
        for (k = 0; k < px; k++) {
            const uint32_t v = aim_le32(rgba + 4 * k);
            if (!k || v != last) {
                last = v;
                for (at = (v * 0x9E3779B1u) >> 22; slot[at] && key[slot[at] - 1] != v; at = (at + 1) % SLOTS) {
                }
                if (!slot[at]) {
                    if (n == 256) return AIMG_OK;
                    key[n] = v;
                    slot[at] = (uint16_t)++n;
                }
            }
            if (pass) ix[k] = place[slot[at] - 1];
        }
        if (!pass) {
            unsigned to = 0;
            int opaque;
            for (opaque = 0; opaque < 2; opaque++)
                for (i = 0; i < n; i++)
                    if ((key[i] >> 24 == 255) == opaque) {
                        pal[4 * to] = (uint8_t)key[i], pal[4 * to + 1] = (uint8_t)(key[i] >> 8), pal[4 * to + 2] = (uint8_t)(key[i] >> 16);
                        pal[4 * to + 3] = (uint8_t)(key[i] >> 24);
                        place[i] = (uint8_t)to++;
                    }
        }
    }
    *count = n;
    return AIMG_OK;
}

/* filtered rows, compressed. filter: 10 none, 15 the best guess for each row */
static int pack_rows(const uint8_t *rows, unsigned channels, unsigned depth, uint32_t w, size_t n, int filter, int level, uint8_t **z, size_t *zn) {
    size_t size, got;
    uint8_t *f;
    int rc = aim_rc(apack_predict_size(filter, channels, depth, w, n, 1, &size));
    *z = NULL;
    if (rc) return rc;
    if (!(f = (uint8_t *)aim_malloc(size))) return AIMG_ERR_NOMEM;
    rc = aim_rc(apack_predict_encode(filter, channels, depth, w, rows, n, f, size, &got));
    if (!rc) rc = aim_rc(apack_deflate(f, got, APACK_ZLIB, level, z, zn));
    aim_free(f);
    return rc;
}

int aim_png_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b) {
    uint8_t *px = NULL, *ix = NULL, *z = NULL, *z2 = NULL, *rows, pal[1024], head[13];
    const size_t count = (size_t)img->w * img->h;
    unsigned colors = 0, channels, depth = 8, type, i, trns = 0;
    size_t zn = 0, zn2 = 0, n;
    int rc, opaque, gray, exact = 1;
    if ((rc = aim_to_rgba(img, &px, &opaque, &gray)) != 0) return rc;
    if (o->icc_size >= 20) { /* a profile for gray or for colors: the type of picture it fits */
        if (memcmp(o->icc + 16, "GRAY", 4)) gray = 0;
        else if (gray) exact = 0;
    }
    if (o->colors > 0) {
        rc = aimg_quantize(img, (unsigned)o->colors, o->dither, pal, &colors, &ix);
    } else if (!o->colors && exact) {
        rc = exact_palette(px, count, pal, &colors, &ix);
    }
    if (rc) goto done;
    if (o->colors < 0) gray = opaque = 0; /* icons: RGBA as it is */
    if (gray && opaque && !o->colors && colors) { /* do its shades fit into fewer bits? */
        unsigned fits = 7;
        for (i = 0; i < colors; i++) fits &= (pal[4 * i] % 255 ? 0u : 1u) | (pal[4 * i] % 85 ? 0u : 2u) | (pal[4 * i] % 17 ? 0u : 4u);
        depth = fits & 1 ? 1 : fits & 2 ? 2 : fits & 4 ? 4 : 8;
        if (depth < 8 || colors > 16) colors = 0;
    } else if (colors && !o->colors && count * (gray ? 2 : opaque ? 3 : 4) <= (count >> (colors <= 2 ? 3 : colors <= 4 ? 2 : colors <= 16)) + 4 * colors) {
        colors = 0; /* so few pixels that the palette costs more than it saves */
    }
    if (colors) {
        type = 3, channels = 1;
        depth = colors <= 2 ? 1 : colors <= 4 ? 2 : colors <= 16 ? 4 : 8;
        while (trns < colors && pal[4 * trns + 3] < 255) trns++;
    } else {
        type = gray ? (opaque ? 0 : 4) : opaque ? 2 : 6;
        channels = type == 0 ? 1 : type == 4 ? 2 : type == 2 ? 3 : 4;
    }
    /* rows of samples, in place of the RGBA they are made from */
    rows = px;
    if (depth == 8) {
        uint8_t *d = px;
        const uint8_t *s = px;
        size_t k;
        n = count * channels;
        if (type == 3) memcpy(px, ix, count);
        else if (type == 0) for (k = 0; k < count; k++, s += 4) *d++ = s[0];
        else if (type == 4) for (k = 0; k < count; k++, s += 4, d += 2) d[0] = s[0], d[1] = s[3];
        else if (type == 2) for (k = 0; k < count; k++, s += 4, d += 3) d[0] = s[0], d[1] = s[1], d[2] = s[2];
    } else {
        const size_t stride = ((size_t)img->w * depth + 7) >> 3;
        const unsigned mask = (1u << depth) - 1;
        uint32_t x, y;
        n = stride * img->h;
        for (y = 0; y < img->h; y++) {
            uint8_t *const d = rows + y * stride;
            unsigned acc = 0, have = 0;
            size_t k = 0;
            for (x = 0; x < img->w; x++) { /* writing never passes reading */
                const size_t at = (size_t)y * img->w + x;
                acc = acc << depth | (type == 3 ? ix[at] : px[4 * at] * mask / 255);
                if ((have += depth) == 8) d[k++] = (uint8_t)acc, acc = have = 0;
            }
            if (have) d[k] = (uint8_t)(acc << (8 - have));
        }
    }
    rc = pack_rows(rows, channels, depth, img->w, n, type == 3 || depth < 8 ? 10 : 15, o->level, &z, &zn);
    if (!rc && o->level >= 8) { /* the other way of filtering is right often enough to be worth the time */
        rc = pack_rows(rows, channels, depth, img->w, n, type == 3 || depth < 8 ? 15 : 10, o->level, &z2, &zn2);
        if (!rc && zn2 < zn) {
            uint8_t *const t = z;
            z = z2, z2 = t, zn = zn2;
        }
    }
    if (rc) goto done;
    aim_put(b, SIGNATURE, 8);
    memset(head, 0, sizeof head);
    for (i = 0; i < 4; i++) head[i] = (uint8_t)(img->w >> (24 - 8 * i)), head[4 + i] = (uint8_t)(img->h >> (24 - 8 * i));
    head[8] = (uint8_t)depth, head[9] = (uint8_t)type;
    put_chunk(b, TAG('I', 'H', 'D', 'R'), head, 13);
    if (o->icc_size) {
        uint8_t *q;
        size_t qn;
        aim_buf t;
        memset(&t, 0, sizeof t);
        rc = aim_rc(apack_deflate(o->icc, o->icc_size, APACK_ZLIB, 9, &q, &qn));
        if (rc) goto done;
        aim_put(&t, "ICC profile\0", 13);
        aim_put(&t, q, qn);
        apack_free(q);
        if (t.rc) b->rc = t.rc;
        else put_chunk(b, TAG('i', 'C', 'C', 'P'), t.p, t.n);
        aim_free(t.p);
    }
    if (o->dpi_x && o->dpi_y) {
        for (i = 0; i < 4; i++) {
            head[i] = (uint8_t)(((uint64_t)o->dpi_x * 10000 + 127) / 254 >> (24 - 8 * i));
            head[4 + i] = (uint8_t)(((uint64_t)o->dpi_y * 10000 + 127) / 254 >> (24 - 8 * i));
        }
        head[8] = 1;
        put_chunk(b, TAG('p', 'H', 'Y', 's'), head, 9);
    }
    if (o->exif_size) put_chunk(b, TAG('e', 'X', 'I', 'f'), o->exif, o->exif_size);
    if (type == 3) {
        uint8_t rgb[768], a[256];
        for (i = 0; i < colors; i++) memcpy(rgb + 3 * i, pal + 4 * i, 3), a[i] = pal[4 * i + 3];
        put_chunk(b, TAG('P', 'L', 'T', 'E'), rgb, 3 * (size_t)colors);
        if (trns) put_chunk(b, TAG('t', 'R', 'N', 'S'), a, trns);
    }
    put_chunk(b, TAG('I', 'D', 'A', 'T'), z, zn);
    put_chunk(b, TAG('I', 'E', 'N', 'D'), head, 0);
    rc = b->rc;
done:
    apack_free(z);
    apack_free(z2);
    aim_free(ix);
    aim_free(px);
    return rc;
}
