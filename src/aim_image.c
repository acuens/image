/* aim_image.c - one door for all formats: detect, decode, encode, icons. */
#include "aim_internal.h"

static const uint8_t WHITE[3] = {255, 255, 255};

int aimg_detect(const void *data, size_t n) {
    const uint8_t *const p = (const uint8_t *)data;
    size_t i;
    if (!p || n < 4) return AIMG_FMT_UNKNOWN;
    if (p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff) return AIMG_FMT_JPEG;
    if (n >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return AIMG_FMT_PNG;
    if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) return AIMG_FMT_WEBP;
    if (!memcmp(p, "qoif", 4)) return AIMG_FMT_QOI;
    if (p[0] == 'B' && p[1] == 'M' && n >= 18 && aim_le32(p + 14) >= 12 && aim_le32(p + 14) <= 256) return AIMG_FMT_BMP;
    if (p[0] == 'P' && p[1] >= '5' && p[1] <= '7' && (p[2] == ' ' || p[2] == '#' || (p[2] >= 9 && p[2] <= 13)))
        return p[1] == '5' ? AIMG_FMT_PGM : p[1] == '6' ? AIMG_FMT_PPM : AIMG_FMT_PAM;
    if (!memcmp(p, "GIF8", 4)) return AIMG_FMT_GIF;
    if (!memcmp(p, "II*\0", 4) || !memcmp(p, "MM\0*", 4) || !memcmp(p, "II+\0", 4) || !memcmp(p, "MM\0+", 4)) return AIMG_FMT_TIFF;
    if ((p[0] == 0xff && p[1] == 0x0a) || (n >= 12 && !memcmp(p, "\0\0\0\x0cJXL \r\n\x87\n", 12))) return AIMG_FMT_JXL;
    if (n >= 16 && !memcmp(p + 4, "ftyp", 4))
        for (i = 8; i + 4 <= n && i + 4 <= aim_be32(p); i += 4)
            if (i != 12 && (!memcmp(p + i, "avif", 4) || !memcmp(p + i, "avis", 4))) return AIMG_FMT_AVIF;
    if (n >= 22 && !p[0] && !p[1] && (p[2] == 1 || p[2] == 2) && !p[3] && aim_le16(p + 4) && aim_le32(p + 18) >= 22) return AIMG_FMT_ICO;
    return AIMG_FMT_UNKNOWN;
}

const char *aimg_format_name(int f) {
    static const char *const T[] = {"unknown", "jpeg", "png", "webp", "qoi", "bmp", "ico", "ppm", "pgm", "pam", "tiff", "jxl", "avif", "gif"};
    return T[f < 0 || f > AIMG_FMT_GIF ? 0 : f];
}

/* *img becomes what a step made of it, or nothing */
static int step(aimg_image *img, int rc, aimg_image *made) {
    if (rc) return rc;
    aimg_image_free(img);
    *img = *made;
    return AIMG_OK;
}

int aimg_decode(const void *data, size_t n, const aimg_dec_opts *o, aimg_image *img) {
    static const aimg_dec_opts NONE = {0, 0, 0, {0, 0, 0, 0}};
    const uint8_t *const p = (const uint8_t *)data;
    aimg_image t;
    aim_dec d;
    int rc, f;
    if (img) memset(img, 0, sizeof *img);
    if (!o) o = &NONE;
    if (!p || !img || (o->flags & ~(AIMG_DEC_AUTO_ORIENT | AIMG_DEC_STRICT)) || (o->pixfmt && !aimg_pixel_size(o->pixfmt)) || o->index < 0) return AIMG_ERR_ARG;
    aim_limits(&d.lim, &o->limits);
    d.flags = o->flags;
    d.index = o->index;
    d.keep_cmyk = o->pixfmt == AIMG_PIX_CMYK8;
    f = aimg_detect(p, n);
    if (f != AIMG_FMT_ICO && o->index > 1) return AIMG_ERR_ARG;
    switch (f) {
    case AIMG_FMT_JPEG: rc = aim_jpeg_decode(p, n, &d, img); break;
    case AIMG_FMT_PNG: rc = aim_png_decode(p, n, &d, img); break;
    case AIMG_FMT_WEBP: rc = aim_webp_decode(p, n, &d, img); break;
    case AIMG_FMT_QOI:
    case AIMG_FMT_BMP:
    case AIMG_FMT_ICO:
    case AIMG_FMT_PPM:
    case AIMG_FMT_PGM:
    case AIMG_FMT_PAM: rc = aim_simple_decode(f, p, n, &d, img); break;
    default: rc = AIMG_ERR_UNSUPPORTED; break;
    }
    if (!rc && (o->flags & AIMG_DEC_AUTO_ORIENT)) {
        const int turn = aim_orientation(p, n);
        if (turn > 1) rc = step(img, aimg_orient(img, turn, &t), &t);
    }
    if (!rc && o->pixfmt && o->pixfmt != img->pixfmt) rc = step(img, aimg_convert_pixfmt(img, o->pixfmt, 0, &t), &t);
    if (rc) aimg_image_free(img);
    return rc;
}

void aimg_enc_opts_init(aimg_enc_opts *o, int format) {
    if (!o) return;
    memset(o, 0, sizeof *o);
    o->format = format;
    o->quality = format == AIMG_FMT_WEBP ? 80 : 85;
    o->optimize = 1;
    o->level = 6;
    o->dither = 1;
}

int aimg_encode(const aimg_image *img, const aimg_enc_opts *o, uint8_t **out, size_t *out_n) {
    static const uint16_t SIZES[6] = {16, 32, 48, 64, 128, 256};
    aimg_image t, u;
    const aimg_image *cur = img;
    aim_buf b;
    int rc = AIMG_OK, f, pf;
    if (out) *out = NULL;
    if (out_n) *out_n = 0;
    if (!aim_image_ok(img) || !o || !out || !out_n || o->quality < 0 || o->quality > 100 || o->level < 0 || o->level > 9 || o->colors < 0 || o->colors == 1 ||
        o->colors > 256 || o->subsample < 0 || o->subsample > 2 || (!o->icc && o->icc_size) || (!o->exif && o->exif_size))
        return AIMG_ERR_ARG;
    f = o->format;
    pf = img->pixfmt;
    if (f == AIMG_FMT_ICO) return aimg_encode_ico(img, SIZES, 6, out, out_n);
    memset(&t, 0, sizeof t);
    memset(&b, 0, sizeof b);
    /* pixels as the format can hold them */
    if ((f == AIMG_FMT_JPEG && pf != AIMG_PIX_GRAY8 && pf != AIMG_PIX_RGB8 && pf != AIMG_PIX_BGR8) || (f == AIMG_FMT_PPM && pf != AIMG_PIX_RGB8) ||
        (f == AIMG_FMT_PGM && pf != AIMG_PIX_GRAY8)) {
        rc = aimg_flatten(img, WHITE, &t);
        pf = f == AIMG_FMT_PPM ? AIMG_PIX_RGB8 : f == AIMG_FMT_PGM ? AIMG_PIX_GRAY8 : t.pixfmt;
        if (!rc && pf != t.pixfmt) rc = step(&t, aimg_convert_pixfmt(&t, pf, 0, &u), &u);
        cur = &t;
    } else if ((f == AIMG_FMT_PAM && pf > AIMG_PIX_RGBA8) || ((f == AIMG_FMT_QOI || f == AIMG_FMT_BMP) && pf >= AIMG_PIX_CMYK8)) {
        rc = aimg_convert_pixfmt(img, pf == AIMG_PIX_BGRA8 ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8, 0, &t);
        cur = &t;
    }
    if (!rc) switch (f) {
        case AIMG_FMT_JPEG: rc = aim_jpeg_encode(cur, o, &b); break;
        case AIMG_FMT_PNG: rc = aim_png_encode(cur, o, &b); break;
        case AIMG_FMT_WEBP: rc = aim_webp_encode(cur, o, &b); break;
        case AIMG_FMT_QOI:
        case AIMG_FMT_BMP:
        case AIMG_FMT_PPM:
        case AIMG_FMT_PGM:
        case AIMG_FMT_PAM: rc = aim_simple_encode(cur, o, &b); break;
        default: rc = AIMG_ERR_UNSUPPORTED; break;
        }
    aimg_image_free(&t);
    if (rc && !b.rc) b.rc = rc;
    return aim_finish(&b, out, out_n);
}

int aimg_encode_ico(const aimg_image *img, const uint16_t *sizes, size_t count, uint8_t **out, size_t *out_n) {
    static const uint8_t CLEAR[4] = {0, 0, 0, 0};
    aimg_enc_opts o;
    aim_buf b;
    size_t i, k;
    int rc = AIMG_OK;
    if (out) *out = NULL;
    if (out_n) *out_n = 0;
    if (!aim_image_ok(img) || !sizes || !count || count > 256 || !out || !out_n) return AIMG_ERR_ARG;
    for (i = 0; i < count; i++) {
        if (!sizes[i] || sizes[i] > 256) return AIMG_ERR_ARG;
        for (k = 0; k < i; k++)
            if (sizes[k] == sizes[i]) return AIMG_ERR_ARG;
    }
    memset(&b, 0, sizeof b);
    aimg_enc_opts_init(&o, AIMG_FMT_PNG);
    o.level = 9;
    o.colors = -1; /* RGBA whatever is in it: Windows takes nothing else in an icon */
    aim_put(&b, "\0\0\1", 4);
    aim_putle(&b, (uint32_t)count, 2);
    for (i = 0; i < count; i++) { /* sizes and places follow */
        aim_put8(&b, sizes[i]); /* 256 is 0 */
        aim_put8(&b, sizes[i]);
        aim_put(&b, "\0\0\1\0\x20\0\0\0\0\0\0\0\0", 14);
    }
    for (i = 0; i < count && !rc; i++) {
        aimg_image a, c;
        const size_t at = b.n;
        memset(&a, 0, sizeof a);
        memset(&c, 0, sizeof c);
        rc = aimg_resize(img, sizes[i], sizes[i], AIMG_FIT_INSIDE, AIMG_FILTER_LANCZOS3, 0, &a);
        if (!rc && (a.w != sizes[i] || a.h != sizes[i])) rc = step(&a, aimg_pad(&a, sizes[i], sizes[i], CLEAR, &c), &c);
        if (!rc) rc = aim_png_encode(&a, &o, &b);
        aimg_image_free(&a);
        for (k = 0; k < 4 && !rc && !b.rc; k++) {
            b.p[6 + 16 * i + 8 + k] = (uint8_t)((b.n - at) >> (8 * k));
            b.p[6 + 16 * i + 12 + k] = (uint8_t)(at >> (8 * k));
        }
    }
    if (rc && !b.rc) b.rc = rc;
    return aim_finish(&b, out, out_n);
}
