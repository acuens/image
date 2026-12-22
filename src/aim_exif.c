/*
 * aim_exif.c - everything around the picture: headers and metadata of a file without decoding it,
 * EXIF, the ICC profile, and files without metadata.
 *
 * EXIF is a TIFF directory tree inside other people's files: every offset is checked, a directory is
 * read once and no more than eight are, so that loops end.
 */
#include "aim_internal.h"

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* ------------------------------------------------------------------ EXIF */

enum { MAX_IFD = 8, IFD_MAIN = 0, IFD_EXIF, IFD_GPS, IFD_NEXT };

typedef struct tiff {
    const uint8_t *p;
    size_t n;
    int big;
} tiff;

static uint32_t get16(const tiff *t, const uint8_t *p) { return t->big ? aim_be16(p) : aim_le16(p); }
static uint32_t get32(const tiff *t, const uint8_t *p) { return t->big ? aim_be32(p) : aim_le32(p); }

/* an ASCII entry: printable characters, without spaces at the end */
static void get_text(const tiff *t, const uint8_t *e, char *to, size_t cap) {
    uint32_t n = get32(t, e + 4), i;
    const uint8_t *s = e + 8;
    size_t k = 0;
    if (get16(t, e + 2) != 2 || !n) return;
    if (n > 4) {
        const uint32_t off = get32(t, s);
        if (off >= t->n) return;
        s = t->p + off;
        if (n > t->n - off) n = (uint32_t)(t->n - off);
    }
    for (i = 0; i < n && s[i] && k + 1 < cap; i++) to[k++] = (char)(s[i] >= 32 && s[i] < 127 ? s[i] : '?');
    while (k && to[k - 1] == ' ') k--;
    to[k] = 0;
}

static uint32_t get_ratio(const tiff *t, const uint8_t *e) {
    const uint32_t off = get32(t, e + 8);
    uint32_t a, b;
    if (get16(t, e + 2) != 5 || off > t->n || t->n - off < 8) return 0;
    a = get32(t, t->p + off), b = get32(t, t->p + off + 4);
    return b ? (uint32_t)(((uint64_t)a * 2 + b) / (2 * (uint64_t)b)) : 0;
}

void aim_exif_parse(const uint8_t *p, size_t n, aimg_info *f) {
    uint32_t ifd[MAX_IFD], unit = 2, x = 0, y = 0;
    int kind[MAX_IFD], count = 1, i, j;
    tiff t;
    t.p = p, t.n = n;
    if (n < 8 || p[0] != p[1] || (p[0] != 'I' && p[0] != 'M')) return;
    t.big = p[0] == 'M';
    if (get16(&t, p + 2) != 42) return;
    ifd[0] = get32(&t, p + 4);
    kind[0] = IFD_MAIN;
    for (i = 0; i < count; i++) {
        const uint8_t *e;
        uint32_t left, more = 0;
        int into;
        if (ifd[i] > n || n - ifd[i] < 2) {
            if (kind[i] == IFD_GPS) f->has_gps = 1; /* it cannot be read: do not say there is nothing */
            continue;
        }
        e = p + ifd[i] + 2;
        for (left = get16(&t, e - 2); left && (size_t)(p + n - e) >= 12; left--, e += 12) {
            const uint32_t tag = get16(&t, e), v = get32(&t, e + 8);
            into = -1;
            if (kind[i] == IFD_GPS) {
                if (tag) f->has_gps = 1; /* 0 is only the version of the block */
            } else if (kind[i] == IFD_EXIF) {
                if (tag == 0x9003) get_text(&t, e, f->datetime, sizeof f->datetime);
            } else if (kind[i] == IFD_MAIN) {
                if (tag == 0x10f) get_text(&t, e, f->camera_make, sizeof f->camera_make);
                else if (tag == 0x110) get_text(&t, e, f->camera_model, sizeof f->camera_model);
                else if (tag == 0x132) get_text(&t, e, f->datetime, sizeof f->datetime);
                else if (tag == 0x112 && get16(&t, e + 2) == 3 && get16(&t, e + 8) >= 1 && get16(&t, e + 8) <= 8) f->orientation = (int)get16(&t, e + 8);
                else if (tag == 0x11a) x = get_ratio(&t, e);
                else if (tag == 0x11b) y = get_ratio(&t, e);
                else if (tag == 0x128) unit = get16(&t, e + 8);
            }
            if (tag == 0x8769) into = IFD_EXIF;
            if (tag == 0x8825) into = IFD_GPS;
            for (j = 0; into >= 0 && j < count; j++)
                if (ifd[j] == v) into = -1;
            if (into >= 0 && count < MAX_IFD) ifd[count] = v, kind[count++] = into;
        }
        if (!left && p + n - e >= 4) more = get32(&t, e);
        for (j = 0; j < count; j++)
            if (ifd[j] == more) more = 0;
        if (more && count < MAX_IFD) ifd[count] = more, kind[count++] = IFD_NEXT;
    }
    if (!f->dpi_x && x && y && unit != 1) {
        f->dpi_x = unit == 3 ? (uint32_t)(((uint64_t)x * 254 + 50) / 100) : x;
        f->dpi_y = unit == 3 ? (uint32_t)(((uint64_t)y * 254 + 50) / 100) : y;
    }
}

static void set32(const tiff *t, uint8_t *p, uint32_t v) {
    int i;
    for (i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (t->big ? 24 - 8 * i : 8 * i));
}

void aim_exif_adapt(uint8_t *p, size_t n, int upright) {
    uint32_t at, left, thumb = 0, off = 0, len = 0;
    uint8_t *e;
    tiff t;
    t.p = p, t.n = n;
    if (n < 8 || p[0] != p[1] || (p[0] != 'I' && p[0] != 'M')) return;
    t.big = p[0] == 'M';
    if ((at = get32(&t, p + 4)) > n || n - at < 2) return;
    e = p + at + 2;
    for (left = get16(&t, e - 2); left && (size_t)(p + n - e) >= 12; left--, e += 12)
        if (upright && get16(&t, e) == 0x112 && get16(&t, e + 2) == 3) set32(&t, e + 8, t.big ? 0x10000 : 1);
    if (left || p + n - e < 4) return;
    thumb = get32(&t, e);
    set32(&t, e, 0);
    if (!thumb || thumb > n || n - thumb < 2) return;
    e = p + thumb + 2;
    for (left = get16(&t, e - 2); left && (size_t)(p + n - e) >= 12; left--, e += 12) {
        if (get16(&t, e) == 0x201 || get16(&t, e) == 0x111) off = get32(&t, e + 8);
        if (get16(&t, e) == 0x202 || get16(&t, e) == 0x117) len = get32(&t, e + 8);
    }
    if (off >= 8 && off < n) memset(p + off, 0, len < n - off ? len : n - off);
}

/* XMP: it may carry a place, too */
static void see_xmp(const uint8_t *p, size_t n, aimg_info *f) {
    size_t i;
    f->has_xmp = 1;
    for (i = 0; i + 11 <= n && !f->has_gps; i++)
        if (p[i] == 'G' && !memcmp(p + i, "GPSLatitude", 11)) f->has_gps = 1;
}

static void see_exif(const uint8_t *p, size_t n, aimg_info *f) {
    if (n >= 6 && !memcmp(p, "Exif\0", 6)) p += 6, n -= 6; /* some WebP and PNG writers leave it there */
    f->has_exif = 1;
    aim_exif_parse(p, n, f);
}

/* ------------------------------------------------------------------ JPEG */

int aim_jpeg_segment(const uint8_t *p, size_t n, size_t *at, unsigned *m, const uint8_t **seg, size_t *len) {
    size_t i = *at;
    for (;;) {
        while (i < n && p[i] != 0xff) i++;
        while (i < n && p[i] == 0xff) i++;
        if (i >= n) {
            *m = 0;
            *at = n;
            return 0;
        }
        *m = p[i++];
        if (*m > 1 && (*m < 0xd0 || *m > 0xd8)) break;
    }
    *at = i;
    if (*m == 0xd9) return 0;
    if (n - i < 2 || (*len = aim_be16(p + i)) < 2 || *len > n - i) return AIMG_ERR_CORRUPT;
    *seg = p + i + 2;
    *at = i + *len;
    *len -= 2;
    return *m != 0xda;
}

static int is_icc(unsigned m, const uint8_t *s, size_t n) { return m == 0xe2 && n > 14 && !memcmp(s, "ICC_PROFILE", 12); }
static int is_exif(unsigned m, const uint8_t *s, size_t n) { return m == 0xe1 && n > 6 && !memcmp(s, "Exif\0", 6); }

static int jpeg_info(const uint8_t *p, size_t n, aimg_info *f) {
    size_t at = 2, len = 0;
    const uint8_t *s = NULL;
    unsigned m = 0;
    int rc, jfif = 0, adobe = -1, letters = 0;
    while ((rc = aim_jpeg_segment(p, n, &at, &m, &s, &len)) > 0) {
        if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
            if (len < 6 || f->width) return AIMG_ERR_CORRUPT;
            f->bit_depth = s[0];
            f->height = aim_be16(s + 1);
            f->width = aim_be16(s + 3);
            f->channels = s[5];
            f->progressive = (m & 3) == 2;
            if (!f->width || !f->channels || f->channels > 4 || len < 6 + 3 * (size_t)f->channels) return AIMG_ERR_CORRUPT;
            letters = f->channels == 3 && s[6] == 'R' && s[9] == 'G' && s[12] == 'B';
        } else if (m == 0xe0 && len >= 12 && !memcmp(s, "JFIF", 5)) {
            jfif = 1;
            if (s[7] == 1) f->dpi_x = aim_be16(s + 8), f->dpi_y = aim_be16(s + 10);
            if (s[7] == 2) f->dpi_x = (aim_be16(s + 8) * 254 + 50) / 100, f->dpi_y = (aim_be16(s + 10) * 254 + 50) / 100;
        } else if (is_exif(m, s, len)) {
            see_exif(s, len, f);
        } else if (m == 0xe1 && len > 29 && !memcmp(s, "http://ns.adobe.com/", 20)) { /* xap/1.0/, xmp/extension/ */
            see_xmp(s, len, f);
        } else if (is_icc(m, s, len)) {
            if (!f->has_icc) f->icc_offset = (size_t)(s - p) + 14;
            f->has_icc = 1;
            f->icc_parts++;
            f->icc_size += len - 14;
        } else if (m == 0xee && len >= 12 && !memcmp(s, "Adobe", 5)) {
            adobe = s[11];
        } else if (m == 0xfe || m == 0xed) {
            f->has_text = 1;
        }
    }
    if (!f->width) return rc ? rc : AIMG_ERR_CORRUPT;
    if (!f->height) return AIMG_ERR_UNSUPPORTED; /* DNL */
    if (f->channels == 1) f->colorspace = AIMG_CS_GRAY;
    else if (f->channels == 3) f->colorspace = !jfif && (adobe == 0 || (adobe < 0 && letters)) ? AIMG_CS_RGB : AIMG_CS_YCBCR;
    else if (f->channels == 4) f->colorspace = adobe == 2 ? AIMG_CS_YCCK : AIMG_CS_CMYK;
    return AIMG_OK;
}

static const uint8_t *find_ff(const uint8_t *p, size_t n) {
    for (; n; p++, n--)
        if (*p == 0xff) return p;
    return NULL;
}

static int jpeg_strip(const uint8_t *p, size_t n, int keep_icc, aim_buf *b) {
    size_t at = 2, len = 0;
    const uint8_t *s = NULL;
    unsigned m = 0;
    int rc, scans = 0;
    aim_put(b, p, 2);
    for (;;) {
        rc = aim_jpeg_segment(p, n, &at, &m, &s, &len);
        if (rc < 0 && !scans) return rc;
        if (rc < 0) break; /* what is left is no picture data */
        if (!rc && m != 0xda) {
            if (m == 0xd9) aim_put(b, "\xff\xd9", 2);
            break;
        }
        if (m == 0xe0) { /* JFIF without its thumbnail */
            if (len < 14 || memcmp(s, "JFIF", 5)) continue;
            aim_put(b, "\xff\xe0\0\x10", 4);
            aim_put(b, s, 12);
            aim_put(b, "\0", 2);
            continue;
        }
        if (m == 0xee) {
            if (len < 12 || memcmp(s, "Adobe", 5)) continue;
            aim_put(b, "\xff\xee\0\x0e", 4);
            aim_put(b, s, 12);
            continue;
        }
        if (m == 0xda || (m >= 0xc0 && m <= 0xcf) || (m >= 0xdb && m <= 0xdf) || (keep_icc && is_icc(m, s, len))) {
            aim_put8(b, 0xff);
            aim_put8(b, m);
            aim_put(b, s - 2, len + 2);
        }
        if (m == 0xda) { /* coded data ends in front of the next marker that is no restart */
            const size_t from = at;
            for (scans = 1; at < n; at++) {
                const uint8_t *const q = find_ff(p + at, n - at);
                at = q ? (size_t)(q - p) : n;
                if (at + 1 >= n) {
                    at = n;
                    break;
                }
                if (p[at + 1] == 0xff) continue; /* the second one is looked at next */
                if (p[at + 1] && (p[at + 1] & 0xf8) != 0xd0) break;
            }
            aim_put(b, p + from, at - from);
        }
    }
    return scans ? AIMG_OK : AIMG_ERR_CORRUPT;
}

/* ------------------------------------------------------------------ PNG */

static int png_strip(const uint8_t *p, size_t n, int keep_icc, aim_buf *b) {
    static const uint8_t END[12] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
    size_t at = 8;
    int picture = 0, first = 1;
    aim_put(b, p, 8);
    while (n - at >= 12) {
        const uint32_t len = aim_be32(p + at), tag = aim_be32(p + at + 4);
        int keep = 0;
        if (len > n - at - 12) break;
        if (apack_crc32(0, p + at + 4, (size_t)len + 4) != aim_be32(p + at + 8 + len)) return AIMG_ERR_CRC;
        if (first && tag != TAG('I', 'H', 'D', 'R')) return AIMG_ERR_CORRUPT;
        first = 0;
        if (tag == TAG('I', 'E', 'N', 'D')) break;
        switch (tag) {
        case TAG('I', 'D', 'A', 'T'): picture = 1; /* fall through */
        case TAG('I', 'H', 'D', 'R'):
        case TAG('P', 'L', 'T', 'E'):
        case TAG('t', 'R', 'N', 'S'):
        case TAG('a', 'c', 'T', 'L'):
        case TAG('f', 'c', 'T', 'L'):
        case TAG('f', 'd', 'A', 'T'): keep = 1; break;
        case TAG('i', 'C', 'C', 'P'):
        case TAG('s', 'R', 'G', 'B'):
        case TAG('g', 'A', 'M', 'A'):
        case TAG('c', 'H', 'R', 'M'):
        case TAG('c', 'I', 'C', 'P'): keep = keep_icc; break;
        default:
            if (!(tag >> 24 & 0x20)) return AIMG_ERR_UNSUPPORTED; /* needed to read the picture, but unknown */
        }
        if (keep) aim_put(b, p + at, (size_t)len + 12);
        at += (size_t)len + 12;
    }
    if (!picture) return AIMG_ERR_CORRUPT;
    aim_put(b, END, 12);
    return AIMG_OK;
}

/* ------------------------------------------------------------------ WebP */

/* the chunks of p that belong to the picture */
static void webp_copy(const uint8_t *p, size_t n, int keep_icc, int simple, aim_buf *b) {
    size_t at = 0;
    while (n - at >= 8) {
        const uint32_t tag = aim_be32(p + at), len = aim_le32(p + at + 4);
        const size_t head = b->n;
        const uint8_t *const s = p + at + 8;
        if (len > n - at - 8) break;
        at += 8 + (size_t)len;
        if (at < n) at += len & 1;
        if (tag == TAG('A', 'N', 'M', 'F') && len >= 16) {
            aim_put(b, s - 8, 24);
            webp_copy(s + 16, len - 16, 0, 0, b);
            if (b->rc) return;
            b->p[head + 4] = (uint8_t)(b->n - head - 8), b->p[head + 5] = (uint8_t)((b->n - head - 8) >> 8);
            b->p[head + 6] = (uint8_t)((b->n - head - 8) >> 16), b->p[head + 7] = (uint8_t)((b->n - head - 8) >> 24);
        } else if (tag == TAG('V', 'P', '8', 'X') && len >= 10) {
            if (simple) continue;
            aim_put(b, s - 8, 8);
            aim_put8(b, s[0] & (keep_icc ? 0x32 : 0x12)); /* ICC, alpha, animation */
            aim_put(b, s + 1, len - 1);
        } else if (tag == TAG('V', 'P', '8', ' ') || tag == TAG('V', 'P', '8', 'L') || tag == TAG('A', 'L', 'P', 'H') || tag == TAG('A', 'N', 'I', 'M') ||
                   (keep_icc && tag == TAG('I', 'C', 'C', 'P'))) {
            aim_put(b, s - 8, 8 + (size_t)len);
        } else {
            continue;
        }
        if (len & 1) aim_put8(b, 0);
    }
}

static int webp_strip(const uint8_t *p, size_t n, int keep_icc, aim_buf *b) {
    aim_webp w;
    int rc = aim_webp_parse(p, n, &w);
    uint32_t size;
    if (rc) return rc;
    aim_put(b, "RIFF\0\0\0\0WEBP", 12);
    /* the simplest file, when that says all there is: VP8X can promise alpha that the picture itself does not mention */
    webp_copy(p + 12, w.end - 12, keep_icc, !w.frames && !w.alph && !(keep_icc && w.icc) && (!(w.flags & 0x10) || (w.lossless && w.img[4] & 0x10)), b);
    if (b->rc) return b->rc;
    size = (uint32_t)(b->n - 8);
    b->p[4] = (uint8_t)size, b->p[5] = (uint8_t)(size >> 8), b->p[6] = (uint8_t)(size >> 16), b->p[7] = (uint8_t)(size >> 24);
    return AIMG_OK;
}

static int webp_info(const uint8_t *p, size_t n, aimg_info *f) {
    aim_webp w;
    const int rc = aim_webp_parse(p, n, &w);
    if (rc) return rc;
    f->width = w.w, f->height = w.h;
    f->bit_depth = 8;
    f->has_alpha = w.alpha;
    f->channels = 3 + (w.alpha != 0);
    f->colorspace = w.lossless ? AIMG_CS_RGB : AIMG_CS_YCBCR;
    f->animated = w.frames != 0;
    if (w.frames) f->frame_count = w.frames;
    if (w.icc) f->has_icc = 1, f->icc_parts = 1, f->icc_offset = (size_t)(w.icc - p), f->icc_size = w.icc_n;
    if (w.exif) see_exif(w.exif, w.exif_n, f);
    if (w.xmp) see_xmp(w.xmp, w.xmp_n, f);
    return AIMG_OK;
}

/* ------------------------------------------------------------------ public */

int aimg_inspect(const void *data, size_t n, aimg_info *f) {
    const uint8_t *const p = (const uint8_t *)data;
    int rc;
    if (f) memset(f, 0, sizeof *f);
    if (!p || !f) return AIMG_ERR_ARG;
    f->format = aimg_detect(p, n);
    f->orientation = 1;
    f->frame_count = 1;
    switch (f->format) {
    case AIMG_FMT_UNKNOWN: return AIMG_ERR_UNSUPPORTED;
    case AIMG_FMT_JPEG: rc = jpeg_info(p, n, f); break;
    case AIMG_FMT_PNG: rc = aim_png_info(p, n, f); break;
    case AIMG_FMT_WEBP: rc = webp_info(p, n, f); break;
    case AIMG_FMT_QOI:
    case AIMG_FMT_BMP:
    case AIMG_FMT_ICO:
    case AIMG_FMT_PPM:
    case AIMG_FMT_PGM:
    case AIMG_FMT_PAM: rc = aim_simple_info(f->format, p, n, f); break;
    default: rc = AIMG_ERR_UNSUPPORTED; break;
    }
    return rc;
}

int aim_orientation(const uint8_t *p, size_t n) {
    aimg_info f;
    return aimg_inspect(p, n, &f) ? 1 : f.orientation;
}

int aimg_strip_metadata(const void *data, size_t n, int flags, uint8_t **out, size_t *out_n) {
    const uint8_t *const p = (const uint8_t *)data;
    const int keep = flags & AIMG_STRIP_KEEP_ICC;
    aim_buf b;
    int rc;
    if (out) *out = NULL;
    if (out_n) *out_n = 0;
    if (!p || !out || !out_n || (flags & ~AIMG_STRIP_KEEP_ICC)) return AIMG_ERR_ARG;
    memset(&b, 0, sizeof b);
    switch (aimg_detect(p, n)) {
    case AIMG_FMT_JPEG: rc = jpeg_strip(p, n, keep, &b); break;
    case AIMG_FMT_PNG: rc = png_strip(p, n, keep, &b); break;
    case AIMG_FMT_WEBP: rc = webp_strip(p, n, keep, &b); break;
    default: return AIMG_ERR_UNSUPPORTED;
    }
    if (rc && !b.rc) b.rc = rc;
    return aim_finish(&b, out, out_n);
}

/* the parts of a JPEG's profile in the order of their numbers */
static int join_icc(const uint8_t *p, size_t n, aim_buf *b) {
    unsigned want, m = 0, parts = 0;
    for (want = 1; want <= 255; want++) {
        size_t at = 2, len = 0;
        const uint8_t *s = NULL;
        int found = 0;
        while (!found && aim_jpeg_segment(p, n, &at, &m, &s, &len) > 0)
            if (is_icc(m, s, len) && s[12] == want) {
                aim_put(b, s + 14, len - 14);
                parts = s[13];
                found = 1;
            }
        if (!found) break;
        if (want == parts) return AIMG_OK;
    }
    return want == 1 ? AIMG_OK : AIMG_ERR_CORRUPT;
}

int aimg_metadata(const void *data, size_t n, int kind, uint8_t **out, size_t *out_n) {
    const uint8_t *const p = (const uint8_t *)data, *s = NULL;
    aim_buf b;
    size_t at, len = 0;
    unsigned m = 0;
    int f, rc = AIMG_OK;
    if (out) *out = NULL;
    if (out_n) *out_n = 0;
    if (!p || !out || !out_n || (kind != AIMG_META_ICC && kind != AIMG_META_EXIF)) return AIMG_ERR_ARG;
    memset(&b, 0, sizeof b);
    f = aimg_detect(p, n);
    if (f == AIMG_FMT_JPEG) {
        if (kind == AIMG_META_ICC) {
            rc = join_icc(p, n, &b);
        } else {
            for (at = 2; aim_jpeg_segment(p, n, &at, &m, &s, &len) > 0;)
                if (is_exif(m, s, len)) {
                    aim_put(&b, s + 6, len - 6);
                    break;
                }
        }
    } else if (f == AIMG_FMT_PNG) {
        for (at = 8; n - at >= 12;) {
            const uint32_t k = aim_be32(p + at), tag = aim_be32(p + at + 4);
            s = p + at + 8;
            if (k > n - at - 12 || tag == TAG('I', 'E', 'N', 'D')) break;
            at += (size_t)k + 12;
            if (kind == AIMG_META_EXIF && tag == TAG('e', 'X', 'I', 'f')) {
                aim_put(&b, s, k);
                break;
            }
            if (kind == AIMG_META_ICC && tag == TAG('i', 'C', 'C', 'P')) {
                uint8_t *q = NULL;
                size_t qn = 0, i = 0;
                while (i < k && s[i]) i++;
                if (k - i < 3) return AIMG_ERR_CORRUPT;
                rc = aim_rc(apack_inflate(s + i + 2, k - i - 2, APACK_ZLIB, 1u << 24, &q, &qn, NULL));
                if (!rc) aim_put(&b, q, qn);
                apack_free(q);
                break;
            }
        }
    } else if (f == AIMG_FMT_WEBP) {
        aim_webp w;
        if ((rc = aim_webp_parse(p, n, &w)) != 0) return rc;
        if (kind == AIMG_META_ICC) s = w.icc, len = w.icc_n;
        else s = w.exif, len = w.exif_n;
        if (s && kind == AIMG_META_EXIF && len >= 6 && !memcmp(s, "Exif\0", 6)) s += 6, len -= 6;
        if (s) aim_put(&b, s, len);
    }
    if (rc && !b.rc) b.rc = rc;
    if (!b.rc && !b.n) return AIMG_OK;
    return aim_finish(&b, out, out_n);
}
