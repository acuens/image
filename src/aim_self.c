/*
 * aim_self.c - the self-test: files made by libjpeg and libwebp decode to the pixels those make, and
 * everything this library writes for a drawn picture has the CRC-32 it has on every other CPU and
 * with every other compiler. All in memory, one line per part.
 */
#include "aim_internal.h"

/* 24 x 16 pixels as Pillow saves them: progressive JPEG 4:2:0; lossless WebP; lossy WebP with alpha */
static const uint8_t JPEG_FILE[718] = {
    255, 216, 255, 224, 0, 16, 74, 70, 73, 70, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 255, 219, 0, 67, 0, 13, 9, 10, 11, 10, 8, 13, 11, 10, 11, 14, 14, 13, 15,
    19, 32, 21, 19, 18, 18, 19, 39, 28, 30, 23, 32, 46, 41, 49, 48, 46, 41, 45, 44, 51, 58, 74, 62, 51, 54, 70, 55, 44, 45, 64, 87, 65, 70, 76, 78,
    82, 83, 82, 50, 62, 90, 97, 90, 80, 96, 74, 81, 82, 79, 255, 219, 0, 67, 1, 14, 14, 14, 19, 17, 19, 38, 21, 21, 38, 79, 53, 45, 53, 79, 79, 79,
    79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79,
    79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 79, 255, 194, 0, 17, 8, 0, 16, 0, 24, 3, 1, 34, 0, 2, 17, 1, 3, 17, 1, 255, 196, 0, 24, 0, 0, 2, 3, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 1, 3, 4, 255, 196, 0, 21, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 4, 255, 221, 0, 4, 0, 1,
    255, 218, 0, 12, 3, 1, 0, 2, 16, 3, 16, 0, 0, 1, 86, 210, 53, 129, 255, 0, 255, 208, 160, 110, 37, 191, 255, 196, 0, 26, 16, 0, 3, 1, 0, 3, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 3, 2, 4, 18, 19, 255, 218, 0, 8, 1, 1, 0, 1, 5, 2, 132, 61, 41, 255, 208, 124, 30, 185, 255, 209, 83, 63, 255,
    210, 198, 26, 63, 255, 211, 75, 71, 255, 212, 83, 63, 255, 196, 0, 25, 17, 0, 2, 3, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 1, 2, 3, 33, 255,
    218, 0, 8, 1, 3, 1, 1, 63, 1, 197, 152, 63, 255, 208, 171, 60, 63, 255, 196, 0, 24, 17, 1, 1, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 2,
    19, 34, 255, 218, 0, 8, 1, 2, 1, 1, 63, 1, 118, 47, 45, 255, 208, 50, 191, 255, 196, 0, 28, 16, 0, 2, 1, 5, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 49, 2, 17, 18, 33, 50, 97, 255, 218, 0, 8, 1, 1, 0, 6, 63, 2, 84, 197, 207, 255, 208, 111, 56, 240, 255, 209, 63, 255, 210, 209, 255, 211, 233,
    159, 255, 212, 63, 255, 196, 0, 27, 16, 1, 0, 2, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 17, 33, 97, 81, 129, 241, 255, 218, 0, 8, 1, 1, 0,
    1, 63, 33, 202, 59, 42, 231, 255, 208, 12, 206, 151, 94, 231, 255, 209, 213, 63, 255, 210, 64, 82, 60, 147, 255, 211, 73, 74, 247, 63, 255, 212,
    213, 63, 255, 218, 0, 12, 3, 1, 0, 2, 0, 3, 0, 0, 0, 16, 115, 255, 208, 3, 255, 196, 0, 23, 17, 1, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    17, 81, 97, 255, 218, 0, 8, 1, 3, 1, 1, 63, 16, 129, 175, 255, 208, 184, 255, 196, 0, 24, 17, 1, 0, 3, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0, 17, 33, 81, 255, 218, 0, 8, 1, 2, 1, 1, 63, 16, 97, 107, 57, 83, 255, 208, 198, 127, 255, 196, 0, 25, 16, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 1, 17, 0, 49, 81, 129, 255, 218, 0, 8, 1, 1, 0, 1, 63, 16, 4, 167, 94, 72, 47, 62, 111, 255, 208, 43, 85, 120, 44, 44, 207, 255, 209,
    231, 159, 255, 210, 22, 207, 137, 19, 127, 255, 211, 124, 33, 34, 45, 187, 255, 212, 231, 159, 255, 217};
static const uint8_t VP8L_FILE[128] = {
    82, 73, 70, 70, 120, 0, 0, 0, 87, 69, 66, 80, 86, 80, 56, 76, 107, 0, 0, 0, 47, 23, 192, 3, 16, 1, 50, 105, 27, 114, 215, 191, 227, 49, 13, 17,
    253, 79, 155, 124, 187, 136, 232, 127, 24, 20, 67, 146, 36, 149, 193, 136, 13, 208, 34, 172, 215, 162, 221, 247, 187, 215, 72, 219, 72, 197, 243,
    15, 79, 203, 227, 151, 101, 152, 141, 164, 121, 21, 243, 48, 14, 241, 48, 142, 69, 65, 219, 54, 114, 42, 67, 176, 123, 60, 1, 104, 72, 146, 136,
    102, 178, 164, 162, 209, 89, 126, 186, 15, 169, 250, 70, 15, 74, 153, 36, 163, 205, 136, 240, 7, 169, 198, 173, 158, 230, 103, 1, 0};
static const uint8_t VP8_FILE[212] = {
    82, 73, 70, 70, 204, 0, 0, 0, 87, 69, 66, 80, 86, 80, 56, 88, 10, 0, 0, 0, 16, 0, 0, 0, 23, 0, 0, 15, 0, 0, 65, 76, 80, 72, 42, 0, 0, 0, 17, 111,
    160, 144, 109, 4, 232, 12, 126, 127, 220, 99, 136, 136, 196, 46, 97, 26, 146, 149, 135, 240, 88, 30, 75, 44, 177, 196, 18, 75, 167, 212, 119, 68,
    255, 67, 114, 170, 103, 15, 248, 25, 86, 80, 56, 32, 124, 0, 0, 0, 112, 4, 0, 157, 1, 42, 24, 0, 16, 0, 62, 237, 98, 169, 77, 169, 165, 163, 162,
    48, 8, 1, 48, 29, 137, 108, 0, 157, 50, 132, 112, 55, 160, 0, 87, 74, 242, 3, 131, 231, 190, 186, 245, 192, 0, 254, 22, 121, 6, 135, 83, 61, 172,
    221, 212, 103, 194, 201, 188, 179, 73, 13, 140, 29, 113, 179, 220, 52, 100, 110, 83, 50, 93, 87, 38, 214, 241, 17, 16, 241, 129, 63, 254, 4, 139,
    137, 225, 147, 49, 26, 74, 86, 89, 109, 192, 117, 9, 39, 81, 49, 5, 69, 152, 225, 213, 219, 31, 3, 231, 244, 175, 228, 167, 232, 77, 90, 196, 83,
    250, 244, 186, 0, 0, 0};
/* what is to come out, in the order known() is called */
static const uint32_t WANT[] = {
    0x8e80950d, 0x2f31ec0b, 0x6a95b734, 0xae022770, 0xe28a135e, 0xf32db71d, 0x7802e9cf, 0xbb5af59f, 0x9dafb2a2, 0xc2fb0b8e,
    0xee0a666e, 0x5711ba0d, 0xb7191014, 0xbaa5b005, 0x989c6dd6, 0x19861d78, 0x79525680, 0x50e2119a, 0xa0fb1735, 0xde46bdc5,
    0x509184f1, 0xea7b8962, 0x2165182d, 0x752347b7, 0xfc44f5f1};

enum { W = 64, H = 48 };
typedef struct self {
    unsigned at;
    int good;
    uint32_t got[sizeof WANT / sizeof *WANT + 1];
    aimg_image rgba, rgb;
} self;

static void check(self *s, int ok) { s->good &= ok; }
static void known(self *s, const void *p, size_t n) {
    const uint32_t c = p ? apack_crc32(0, p, n) : 0;
    if (s->at < sizeof WANT / sizeof *WANT) {
        s->got[s->at] = c;
        check(s, c == WANT[s->at]);
    }
    s->at++;
}
static void known_image(self *s, int rc, aimg_image *a) { /* and frees it */
    known(s, rc ? NULL : a->pixels, rc ? 0 : a->stride * a->h);
    aimg_image_free(a);
}

/* slopes, an edge, a little noise; transparent on the left, solid on the right */
static void draw(self *s) {
    uint32_t x, y;
    uint8_t *p = s->rgba.pixels, *q = s->rgb.pixels;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++, p += 4, q += 3) {
            const int box = x > 20 && x < 45 && y > 10 && y < 30;
            p[0] = (uint8_t)(box ? 240 : x * 4 + (x * y % 5));
            p[1] = (uint8_t)(box ? 200 - y : y * 5);
            p[2] = (uint8_t)(box ? 20 : 255 - x - y * 2);
            p[3] = (uint8_t)(x < 8 ? 0 : x < 24 ? (x - 8) * 16 : 255);
            memcpy(q, p, 3);
        }
}

/* encodes a, knows the file, decodes it; exact: to the same pixels, else to known ones */
static void there_and_back(self *s, const aimg_image *a, const aimg_enc_opts *o, int exact) {
    uint8_t *p = NULL;
    size_t n = 0;
    aimg_image b;
    aimg_dec_opts d;
    const int rc = aimg_encode(a, o, &p, &n);
    known(s, rc ? NULL : p, n);
    memset(&d, 0, sizeof d);
    memset(&b, 0, sizeof b);
    d.pixfmt = a->pixfmt;
    if (!rc && !aimg_decode(p, n, &d, &b)) {
        if (exact) check(s, b.w == a->w && b.h == a->h && b.stride == a->stride && !memcmp(a->pixels, b.pixels, a->stride * a->h));
        else known(s, b.pixels, b.stride * b.h);
    } else {
        check(s, 0);
    }
    aimg_image_free(&b);
    aim_free(p);
}

static void t_reference(self *s) {
    aimg_image a;
    known_image(s, aimg_decode(JPEG_FILE, sizeof JPEG_FILE, NULL, &a), &a);
    known_image(s, aimg_decode(VP8L_FILE, sizeof VP8L_FILE, NULL, &a), &a);
    known_image(s, aimg_decode(VP8_FILE, sizeof VP8_FILE, NULL, &a), &a);
    check(s, aimg_decode(VP8L_FILE, sizeof VP8L_FILE - 20, NULL, &a) == AIMG_ERR_CORRUPT);
}

static void t_jpeg(self *s) {
    aimg_enc_opts o;
    aimg_enc_opts_init(&o, AIMG_FMT_JPEG);
    there_and_back(s, &s->rgb, &o, 0);
    o.progressive = 1, o.subsample = AIMG_SUBSAMPLE_444, o.quality = 60;
    there_and_back(s, &s->rgb, &o, 0);
    o.progressive = 0, o.optimize = 0, o.subsample = AIMG_SUBSAMPLE_422;
    there_and_back(s, &s->rgb, &o, 0);
}

static void t_png(self *s) {
    aimg_enc_opts o;
    aimg_enc_opts_init(&o, AIMG_FMT_PNG);
    there_and_back(s, &s->rgba, &o, 1);
    there_and_back(s, &s->rgb, &o, 1);
    o.colors = 16;
    there_and_back(s, &s->rgba, &o, 0);
}

static void t_webp(self *s) {
    aimg_enc_opts o;
    aimg_enc_opts_init(&o, AIMG_FMT_WEBP);
    there_and_back(s, &s->rgba, &o, 0);
    o.lossless = 1;
    there_and_back(s, &s->rgba, &o, 1);
}

static void t_simple(self *s) {
    aimg_enc_opts o;
    int f;
    for (f = AIMG_FMT_QOI; f <= AIMG_FMT_PAM; f++) {
        aimg_enc_opts_init(&o, f);
        if (f == AIMG_FMT_ICO || f == AIMG_FMT_PGM) continue;
        there_and_back(s, f == AIMG_FMT_PPM ? &s->rgb : &s->rgba, &o, 1);
    }
}

static void t_icon(self *s) {
    static const uint16_t SIZES[2] = {16, 32};
    uint8_t *p = NULL;
    size_t n = 0;
    aimg_image a;
    aimg_info f;
    aimg_dec_opts d;
    memset(&d, 0, sizeof d);
    d.index = 1;
    memset(&a, 0, sizeof a);
    check(s, !aimg_encode_ico(&s->rgba, SIZES, 2, &p, &n));
    check(s, p && !aimg_inspect(p, n, &f) && f.frame_count == 2 && f.width == 32);
    if (p) known_image(s, aimg_decode(p, n, &d, &a), &a);
    aim_free(p);
}

static void t_pixels(self *s) {
    aimg_image a, b;
    size_t i;
    int rc;
    known_image(s, aimg_resize(&s->rgba, 40, 30, AIMG_FIT_EXACT, AIMG_FILTER_LANCZOS3, 0, &a), &a);
    known_image(s, aimg_resize(&s->rgb, 100, 100, AIMG_FIT_COVER, AIMG_FILTER_MITCHELL, AIMG_RESIZE_SRGB, &a), &a);
    known_image(s, aimg_orient(&s->rgb, 7, &a), &a);
    /* CMYK and back is exact; white in light and shade stays white at a transparent edge */
    memset(&b, 0, sizeof b);
    rc = aimg_convert_pixfmt(&s->rgb, AIMG_PIX_CMYK8, 0, &a);
    if (!rc) rc = aimg_convert_pixfmt(&a, AIMG_PIX_RGB8, 0, &b);
    check(s, !rc && !memcmp(b.pixels, s->rgb.pixels, W * H * 3));
    aimg_image_free(&a);
    aimg_image_free(&b);
    if (aimg_image_new(&a, 32, 32, AIMG_PIX_RGBA8)) {
        check(s, 0);
        return;
    }
    for (i = 0; i < 1024; i++)
        if (i % 32 > 12 && i > 300) memset(a.pixels + 4 * i, 255, 4);
    rc = aimg_resize(&a, 9, 9, AIMG_FIT_EXACT, AIMG_FILTER_LANCZOS3, 0, &b);
    for (i = 0; !rc && i < 81; i++) rc |= b.pixels[4 * i + 3] && (b.pixels[4 * i] & b.pixels[4 * i + 1] & b.pixels[4 * i + 2]) != 255;
    check(s, !rc);
    aimg_image_free(&a);
    aimg_image_free(&b);
}

static void t_metadata(self *s) {
    /* EXIF: orientation 6, a camera, a place */
    static const uint8_t EXIF[] = {'M', 'M', 0, 42, 0, 0, 0, 8, 0, 3, 1, 15, 0, 2, 0, 0, 0, 4, 'C', 'a', 'm', 0, 1, 18, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0,
                                   0x88, 0x25, 0, 4, 0, 0, 0, 1, 0, 0, 0, 50, 0, 0, 0, 0, 0, 1, 0, 1, 0, 2, 0, 0, 0, 2, 'N', 0, 0, 0, 0, 0, 0, 0};
    static const int F[3] = {AIMG_FMT_JPEG, AIMG_FMT_PNG, AIMG_FMT_WEBP};
    int i;
    for (i = 0; i < 3; i++) {
        uint8_t *p = NULL, *q = NULL;
        size_t n = 0, m = 0;
        aimg_info f, g;
        aimg_image a, b;
        aimg_enc_opts o;
        aimg_enc_opts_init(&o, F[i]);
        o.exif = EXIF, o.exif_size = sizeof EXIF;
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        check(s, !aimg_encode(&s->rgb, &o, &p, &n) && !aimg_inspect(p, n, &f) && f.orientation == 6 && f.has_gps && !memcmp(f.camera_make, "Cam", 4));
        check(s, !aimg_strip_metadata(p, n, 0, &q, &m) && m < n && !aimg_inspect(q, m, &g) && !g.has_exif && !g.has_gps && !g.camera_make[0]);
        check(s, !aimg_decode(p, n, NULL, &a) && !aimg_decode(q, m, NULL, &b) && a.w == W && b.w == W && !memcmp(a.pixels, b.pixels, a.stride * a.h));
        aimg_image_free(&a);
        aimg_image_free(&b);
        aim_free(p);
        aim_free(q);
    }
}

static void t_hashes(self *s) {
    uint64_t h[4];
    aimg_image a;
    memset(h, 0, sizeof h);
    memset(&a, 0, sizeof a);
    check(s, !aimg_phash(&s->rgb, &h[0]) && !aimg_dhash(&s->rgb, &h[1]) && !aimg_resize(&s->rgb, 200, 150, 0, 0, 0, &a) && !aimg_phash(&a, &h[2]) &&
                 !aimg_dhash(&a, &h[3]) && aimg_hamming64(h[0], h[2]) <= 6 && aimg_hamming64(h[1], h[3]) <= 6);
    aimg_image_free(&a);
    s->got[s->at] = (uint32_t)(h[0] ^ h[0] >> 32 ^ h[1] ^ h[1] >> 32);
    check(s, s->at + 1 == sizeof WANT / sizeof *WANT && s->got[s->at] == WANT[s->at]);
    s->at++;
}

static void t_limits(self *s) {
    /* a PNG of 65535 x 65535 pixels: nothing is allocated for it */
    static const uint8_t BIG[] = {137, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 255, 255, 0, 0, 255, 255, 8, 6, 0, 0, 0, 0x23, 0x2b, 0x8c, 0x19};
    uint8_t p[33];
    const uint32_t c = apack_crc32(0, BIG + 12, 17);
    aimg_image a;
    int i;
    memcpy(p, BIG, 33);
    for (i = 0; i < 4; i++) p[29 + i] = (uint8_t)(c >> (24 - 8 * i));
    check(s, aimg_decode(p, 33, NULL, &a) == AIMG_ERR_LIMIT && !a.pixels);
    check(s, aimg_decode("GIF89a", 6, NULL, &a) == AIMG_ERR_UNSUPPORTED);
}

int aimg_selftest(char *report, size_t cap) {
    static const struct {
        char name[12];
        void (*run)(self *s);
    } T[] = {{"references", t_reference}, {"jpeg", t_jpeg}, {"png", t_png}, {"webp", t_webp}, {"simple", t_simple}, {"icon", t_icon},
             {"pixels", t_pixels}, {"metadata", t_metadata}, {"hashes", t_hashes}, {"limits", t_limits}};
    self s;
    size_t i, at = 0;
    int bad = 0, rc;
    memset(&s, 0, sizeof s);
    if (report && cap) *report = 0;
    rc = aimg_image_new(&s.rgba, W, H, AIMG_PIX_RGBA8);
    if (!rc) rc = aimg_image_new(&s.rgb, W, H, AIMG_PIX_RGB8);
    if (!rc) draw(&s);
    for (i = 0; !rc && i < sizeof T / sizeof *T; i++) {
        const size_t n = strlen(T[i].name);
        s.good = 1;
        T[i].run(&s);
        bad |= !s.good;
        if (report && cap - at > n + 8) {
            memcpy(report + at, T[i].name, n);
            memcpy(report + at + n, s.good ? ": ok\n" : ": BAD\n", s.good ? 6 : 7);
            at += n + (s.good ? 5 : 6);
        }
    }
    aimg_image_free(&s.rgba);
    aimg_image_free(&s.rgb);
    return rc ? rc : bad ? AIMG_ERR : AIMG_OK;
}
