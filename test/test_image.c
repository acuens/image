/*
 * test_image.c - the library's tests, with every allocation counted (AIM_TRACK_ALLOC): files of the
 * reference encoders against the reference decoders' pixels (test/vectors), round trips through
 * every format and option, metadata, pixels, hashes, decompression bombs and sizes at the edge of
 * 32 bits, every allocation failing once, and mutated input. Nothing may be left allocated.
 *
 *   test_image --vectors test/vectors --work build/unit [--fuzz 2000] [--seed N] [--only TEXT]
 */
#include "aim_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0777)
#endif

/* the same counters in acuens/pack (APK_TRACK_ALLOC) */
void apk_alloc_stats(int64_t *live, int64_t *peak, int64_t *blocks, int64_t *calls);
void apk_alloc_reset_peak(void);
void apk_alloc_fail_at(int64_t n);

static int g_checks, g_fails, g_oom_runs;
static const char *g_vectors = "test/vectors", *g_work = "build/unit";

static int g_line, g_repeats; /* a failure in a loop is shown three times */
#define CHECK(ok, ...)                                                             \
    do {                                                                           \
        g_checks++;                                                                \
        if (!(ok)) {                                                               \
            g_fails++;                                                             \
            g_repeats = g_line == __LINE__ ? g_repeats + 1 : 0, g_line = __LINE__; \
            if (g_repeats < 3) {                                                   \
                printf("FAIL line %d: ", __LINE__);                                \
                printf(__VA_ARGS__);                                               \
                printf("\n");                                                      \
            }                                                                      \
        }                                                                          \
    } while (0)

static int64_t live(void) {
    int64_t a, b;
    aim_alloc_stats(&a, NULL, NULL, NULL);
    apk_alloc_stats(&b, NULL, NULL, NULL);
    return a + b;
}

static int64_t peak(void) {
    int64_t a, b;
    aim_alloc_stats(NULL, &a, NULL, NULL);
    apk_alloc_stats(NULL, &b, NULL, NULL);
    return a + b;
}

/* ------------------------------------------------------------------ data */

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}
static size_t below(size_t n) { return n ? rnd() % n : 0; }

static uint32_t crc(const void *p, size_t n) { return apack_crc32(0, p, n); }

enum { K_PHOTO, K_SCREEN, K_ICON, K_NOISE, K_FEW, K_FLAT, NKINDS };
static const char *const KIND[NKINDS] = {"photo", "screen", "icon", "noise", "few", "flat"};

static uint32_t mix(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = x * 374761393u + y * 668265263u + seed * 2246822519u;
    h = (h ^ h >> 13) * 1274126177u;
    return h ^ h >> 16;
}

/* smooth noise: 0 to 255 */
static int smooth(uint32_t x, uint32_t y, unsigned cell, uint32_t seed) {
    const uint32_t cx = x / cell, cy = y / cell, fx = x % cell * 256 / cell, fy = y % cell * 256 / cell;
    const uint32_t a = mix(cx, cy, seed) & 255, b = mix(cx + 1, cy, seed) & 255, c = mix(cx, cy + 1, seed) & 255, d = mix(cx + 1, cy + 1, seed) & 255;
    return (int)(((a * (256 - fx) + b * fx) * (256 - fy) + (c * (256 - fx) + d * fx) * fy) >> 16);
}

static aimg_image picture(int kind, uint32_t w, uint32_t h, int fmt, uint32_t seed) {
    aimg_image m;
    uint32_t x, y;
    unsigned c;
    const unsigned px = aimg_pixel_size(fmt), color = px >= 3 ? 3 : 1;
    if (aimg_image_new(&m, w, h, fmt)) printf("no picture\n"), exit(1);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint8_t *const p = m.pixels + y * m.stride + (size_t)x * px;
            unsigned alpha = 255;
            for (c = 0; c < color; c++) {
                int v = 0;
                switch (kind) {
                case K_PHOTO: v = (smooth(x, y, 61, seed + c / 2) * 5 + smooth(x, y, 23, seed + 9) * 2 + smooth(x + y, y, 7, seed + 5) + (int)(mix(x, y, c) & 7)) / 8; break;
                case K_SCREEN: v = (y / 9 % 3 && x > w / 6 && (mix(x / 2, y / 3, seed) & 3) == 0) ? 20 + (int)c * 9 : (x < w / 6 ? 225 : 250); break;
                case K_ICON: v = (int)(c == 0 ? x * 255 / w : c == 1 ? y * 255 / h : 90); break;
                case K_NOISE: v = (int)(mix(x, y, seed + c) & 255); break;
                case K_FEW: v = (int)(mix((mix(x / 3, y / 2, seed) & 7), c, 1) & 255); break;
                default: v = 77 + (int)c; break;
                }
                p[c] = (uint8_t)v;
            }
            if (kind == K_ICON) {
                const int64_t dx = 2 * (int64_t)x - w + 1, dy = 2 * (int64_t)y - h + 1, r = (dx * dx + dy * dy) * 255 / ((int64_t)w * h);
                alpha = r > 255 ? 0 : r > 200 ? (unsigned)(255 - r) * 4 : 255;
            } else if (kind == K_NOISE) {
                alpha = mix(x, y, seed + 7) & 255;
            }
            if (px == 2 || px == 4) p[px - 1] = (uint8_t)alpha;
        }
    return m;
}

static int same_pixels(const aimg_image *a, const aimg_image *b) {
    const size_t n = (size_t)a->w * aimg_pixel_size(a->pixfmt);
    uint32_t y;
    if (a->w != b->w || a->h != b->h || a->pixfmt != b->pixfmt) return 0;
    for (y = 0; y < a->h; y++)
        if (memcmp(a->pixels + y * a->stride, b->pixels + y * b->stride, n)) return 0;
    return 1;
}

/* the mean of the squared differences, times 100; 65.025 / 10^(PSNR / 10): 34 dB: 2589, 30 dB: 6503, 42 dB: 410 */
static uint64_t mse100(const aimg_image *a, const aimg_image *b) {
    const size_t n = (size_t)a->w * aimg_pixel_size(a->pixfmt);
    uint64_t s = 0;
    uint32_t y;
    size_t x;
    if (a->w != b->w || a->h != b->h || a->pixfmt != b->pixfmt) return UINT64_MAX;
    for (y = 0; y < a->h; y++)
        for (x = 0; x < n; x++) {
            const int d = a->pixels[y * a->stride + x] - b->pixels[y * b->stride + x];
            s += (uint64_t)(d * d);
        }
    return s * 100 / (n * a->h);
}

static int decode(const uint8_t *p, size_t n, int flags, int pixfmt, aimg_image *m) {
    aimg_dec_opts o;
    memset(&o, 0, sizeof o);
    o.flags = flags, o.pixfmt = pixfmt;
    return aimg_decode(p, n, &o, m);
}

typedef struct file {
    uint8_t *p;
    size_t n;
} file;

static file encode(const aimg_image *m, int format, int quality, int lossless) {
    aimg_enc_opts o;
    file f = {NULL, 0};
    int rc;
    aimg_enc_opts_init(&o, format);
    o.quality = quality, o.lossless = lossless;
    rc = aimg_encode(m, &o, &f.p, &f.n);
    CHECK(!rc, "encode %s: %s", aimg_format_name(format), aimg_strerror(rc));
    return f;
}

static file load(const char *dir, const char *name) {
    char path[600];
    file f = {NULL, 0};
    int rc;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    rc = aimg_read_file(path, 0, &f.p, &f.n);
    CHECK(!rc, "%s: %s", path, aimg_strerror(rc));
    return f;
}

static void put16(uint8_t *p, unsigned v, int big) { p[big ? 0 : 1] = (uint8_t)(v >> 8), p[big ? 1 : 0] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v, int big) { put16(p + (big ? 0 : 2), v >> 16, big), put16(p + (big ? 2 : 0), v & 0xffff, big); }

static uint8_t *entry(uint8_t *e, unsigned tag, unsigned type, uint32_t count, uint32_t value, int big) {
    put16(e, tag, big), put16(e + 2, type, big), put32(e + 4, count, big);
    if (type == 3 && count == 1) put16(e + 8, value, big), put16(e + 10, 0, big);
    else put32(e + 8, value, big);
    return e + 12;
}

/* an EXIF block as a camera writes it, 400 bytes: make, model, orientation, dates, position, thumbnail */
static void make_exif(uint8_t x[400], int orientation, int big) {
    uint8_t *e;
    memset(x, 0, 400);
    memcpy(x, big ? "MM" : "II", 2), put16(x + 2, 42, big), put32(x + 4, 8, big);
    put16(x + 8, 6, big);
    e = entry(x + 10, 0x10f, 2, 5, 160, big);
    e = entry(e, 0x110, 2, 9, 170, big);
    e = entry(e, 0x112, 3, 1, (uint32_t)orientation, big);
    e = entry(e, 0x132, 2, 20, 180, big);
    e = entry(e, 0x8769, 4, 1, 210, big);
    e = entry(e, 0x8825, 4, 1, 240, big);
    put32(e, 300, big);
    memcpy(x + 160, "Acme", 5), memcpy(x + 170, "Camera \x01!", 9), memcpy(x + 180, "2026:01:02 03:04:05", 20);
    put16(x + 210, 1, big), entry(x + 212, 0x9003, 2, 20, 180, big);
    put16(x + 240, 2, big), entry(entry(x + 242, 1, 2, 2, 0x4e000000, big), 2, 5, 3, 270, big);
    put16(x + 300, 2, big), entry(entry(x + 302, 0x201, 4, 1, 340, big), 0x202, 4, 1, 50, big);
    memset(x + 340, 0x5a, 50);
}

static uint8_t *chunk(uint8_t *d, const char *type, const uint8_t *p, size_t n) {
    put32(d, (uint32_t)n, 1), memcpy(d + 4, type, 4);
    if (n) memcpy(d + 8, p, n);
    put32(d + 8 + n, crc(d + 4, n + 4), 1);
    return d + 12 + n;
}

/* ------------------------------------------------------------------ parts */

static void test_basics(void) {
    static const struct {
        const char *p;
        size_t n;
        int format;
    } M[] = {{"\xff\xd8\xff\xe0", 4, AIMG_FMT_JPEG}, {"\x89PNG\r\n\x1a\n", 8, AIMG_FMT_PNG}, {"RIFF\4\0\0\0WEBPVP8L", 16, AIMG_FMT_WEBP}, {"qoif", 4, AIMG_FMT_QOI},
             {"BM\0\0\0\0\0\0\0\0\0\0\0\0\50\0\0\0", 18, AIMG_FMT_BMP}, {"\0\0\1\0\1\0\1\1\0\0\1\0\1\0\1\0\0\0\x16\0\0\0", 22, AIMG_FMT_ICO}, {"\0\0\2\0\1\0\1\1\0\0\1\0\1\0\1\0\0\0\x16\0\0\0", 22, AIMG_FMT_ICO}, {"P6 1", 4, AIMG_FMT_PPM},
             {"P5\n1", 4, AIMG_FMT_PGM}, {"P7\nW", 4, AIMG_FMT_PAM}, {"GIF89a", 6, AIMG_FMT_GIF}, {"II*\0", 4, AIMG_FMT_TIFF}, {"MM\0*", 4, AIMG_FMT_TIFF},
             {"\xff\x0a\0\0", 4, AIMG_FMT_JXL}, {"\0\0\0\x0cJXL \r\n\x87\n", 12, AIMG_FMT_JXL}, {"\0\0\0\x1c" "ftypavif\0\0\0\0", 16, AIMG_FMT_AVIF}, {"hello world, hello", 18, AIMG_FMT_UNKNOWN}, {"", 0, AIMG_FMT_UNKNOWN}};
    size_t i, k;
    char report[2000];
    aimg_image m;
    aimg_info info;
    int rc;
    CHECK(!strcmp(aimg_version(), AIMG_VERSION) && !strcmp(AIMG_VERSION, "1.0.0") && !strcmp(AIMG_SCHEMA, "acuens-image/1"), "version");
    for (rc = 0; rc >= -8; rc--) CHECK(aimg_strerror(rc) && *aimg_strerror(rc), "strerror %d", rc);
    CHECK(aimg_strerror(-99) && aimg_strerror(5), "strerror of an unknown code");
    rc = aimg_selftest(report, sizeof report);
    CHECK(!rc, "selftest: %s", report);
    CHECK(!aimg_selftest(NULL, 0), "selftest without a report");
    for (i = 0; i < sizeof M / sizeof *M; i++) {
        CHECK(aimg_detect(M[i].p, M[i].n) == M[i].format, "detect %d: %d", (int)i, aimg_detect(M[i].p, M[i].n));
        for (k = 0; k < M[i].n; k++) (void)aimg_detect(M[i].p, k);
        rc = decode((const uint8_t *)M[i].p, M[i].n, 0, 0, &m);
        CHECK(M[i].format >= AIMG_FMT_TIFF || M[i].format == AIMG_FMT_UNKNOWN ? rc == AIMG_ERR_UNSUPPORTED : rc == AIMG_ERR_CORRUPT, "decode of a bare %s: %d", aimg_format_name(M[i].format), rc);
        rc = aimg_inspect(M[i].p, M[i].n, &info);
        CHECK(M[i].format >= AIMG_FMT_TIFF ? rc == AIMG_ERR_UNSUPPORTED && info.format == M[i].format : rc < 0, "inspect of a bare %s: %d", aimg_format_name(M[i].format), rc);
    }
    for (i = 0; i <= 14; i++) CHECK(aimg_format_name((int)i) && *aimg_format_name((int)i), "format name %d", (int)i);
    CHECK(aimg_pixel_size(0) == 0 && aimg_pixel_size(9) == 0 && aimg_pixel_size(-1) == 0 && aimg_pixel_size(AIMG_PIX_YCBCR8) == 3 && aimg_pixel_size(AIMG_PIX_CMYK8) == 4, "pixel sizes");
    CHECK(aimg_decode(NULL, 5, NULL, &m) == AIMG_ERR_ARG && aimg_decode("x", 1, NULL, NULL) == AIMG_ERR_ARG && aimg_inspect(NULL, 1, &info) == AIMG_ERR_ARG, "null arguments");
    aimg_free(NULL);
    {
        void *const p = aimg_alloc(100);
        CHECK(p && !aimg_alloc(SIZE_MAX) && !aimg_alloc(SIZE_MAX - 15), "aimg_alloc");
        aimg_free(p);
    }
    memset(&m, 0, sizeof m);
    aimg_image_free(&m);
    aimg_image_free(NULL);
}

static void test_vectors(void) {
    file index = load(g_vectors, "index.txt");
    char *line = (char *)index.p, *end, *text;
    int count = 0;
    if (!index.p) return;
    text = (char *)malloc(index.n + 1);
    memcpy(text, index.p, index.n), text[index.n] = 0;
    aimg_free(index.p);
    for (line = text; line && *line; line = end) {
        char name[200];
        unsigned w, h, ch, want;
        file f, s;
        aimg_image m, t, u;
        aimg_info i;
        int rc, fmt;
        end = strchr(line, '\n');
        if (end) *end++ = 0;
        if (*line == '#' || sscanf(line, "%199s %u %u %u %x", name, &w, &h, &ch, &want) != 5) continue;
        f = load(g_vectors, name);
        rc = decode(f.p, f.n, AIMG_DEC_STRICT, 0, &m);
        count++;
        CHECK(!rc, "%s: %s", name, aimg_strerror(rc));
        if (rc) {
            aimg_free(f.p);
            continue;
        }
        CHECK(m.w == w && m.h == h && aimg_pixel_size(m.pixfmt) == ch && m.stride == (size_t)w * ch && !m.flags, "%s: %u x %u x %u", name, m.w, m.h, aimg_pixel_size(m.pixfmt));
        CHECK(crc(m.pixels, m.stride * m.h) == want, "%s: other pixels than the reference", name);
        rc = aimg_inspect(f.p, f.n, &i);
        CHECK(!rc && i.width == w && i.height == h && i.orientation == 1 && i.format == aimg_detect(f.p, f.n), "%s: inspect: %d, %u x %u", name, rc, i.width, i.height);
        CHECK(i.channels == (int)ch || i.colorspace == AIMG_CS_CMYK || i.colorspace == AIMG_CS_YCCK, "%s: inspect: %d channels, not %u", name, i.channels, ch);
        CHECK(i.has_alpha == (ch == 2 || ch == 4) || i.channels == 4, "%s: inspect: alpha %d", name, i.has_alpha);
        for (fmt = 1; fmt <= 8; fmt++) { /* asked for a pixel format: as if converted afterwards */
            rc = decode(f.p, f.n, 0, fmt, &t);
            CHECK(!rc && t.pixfmt == fmt && t.w == w && t.h == h, "%s as %d: %d", name, fmt, rc);
            if (!rc && (i.format != AIMG_FMT_JPEG || i.channels == 1 || (fmt != AIMG_PIX_CMYK8 && fmt != AIMG_PIX_YCBCR8))) {
                rc = aimg_convert_pixfmt(&m, fmt, 0, &u);
                CHECK(!rc && same_pixels(&t, &u), "%s as %d: not as converted", name, fmt);
                aimg_image_free(&u);
            }
            aimg_image_free(&t);
        }
        rc = aimg_strip_metadata(f.p, f.n, 0, &s.p, &s.n);
        if (i.format > AIMG_FMT_WEBP) {
            CHECK(rc == AIMG_ERR_UNSUPPORTED && !s.p, "%s: strip: %d", name, rc);
        } else {
            CHECK(!rc && s.n <= f.n + 8, "%s: strip: %s", name, aimg_strerror(rc));
            rc = decode(s.p, s.n, AIMG_DEC_STRICT, 0, &t);
            CHECK(!rc && same_pixels(&m, &t), "%s: other pixels after strip", name);
            aimg_image_free(&t);
        }
        aimg_free(s.p);
        aimg_image_free(&m);
        aimg_free(f.p);
    }
    free(text);
    CHECK(count >= 140, "%d vectors", count);
    printf("  %d files of Pillow, libwebp, cjpeg and by hand: the reference's pixels\n", count);
}

/* every picture through every format that keeps it, and through the lossy ones with every option */
static void test_round_trips(void) {
    static const uint32_t SIZE[][2] = {{1, 1}, {2, 1}, {1, 9}, {8, 8}, {16, 16}, {17, 15}, {33, 50}, {129, 64}, {300, 3}, {200, 140}};
    static const int EXACT[][3] = {/* format, lossless, bit per pixel format it keeps */
                                   {AIMG_FMT_PNG, 0, 30}, {AIMG_FMT_WEBP, 1, 24}, {AIMG_FMT_QOI, 0, 24}, {AIMG_FMT_BMP, 0, 24}, {AIMG_FMT_PAM, 0, 30}, {AIMG_FMT_PPM, 0, 8}, {AIMG_FMT_PGM, 0, 2}};
    size_t s, e;
    int kind, fmt;
    for (kind = 0; kind < NKINDS; kind++)
        for (s = 0; s < sizeof SIZE / sizeof *SIZE; s++)
            for (fmt = 1; fmt <= 4; fmt++) {
                aimg_image m = picture(kind, SIZE[s][0], SIZE[s][1], fmt, 3), t, u;
                for (e = 0; e < sizeof EXACT / sizeof *EXACT; e++) {
                    file f;
                    int rc, level;
                    if (!(EXACT[e][2] >> fmt & 1)) continue;
                    for (level = EXACT[e][0] == AIMG_FMT_PNG ? 0 : 6; level <= (EXACT[e][0] == AIMG_FMT_PNG ? 9 : 6); level += 3) {
                        aimg_enc_opts o;
                        aimg_enc_opts_init(&o, EXACT[e][0]);
                        o.lossless = EXACT[e][1], o.level = level;
                        rc = aimg_encode(&m, &o, &f.p, &f.n);
                        CHECK(!rc, "%s %s: %s", KIND[kind], aimg_format_name(o.format), aimg_strerror(rc));
                        rc = decode(f.p, f.n, 0, m.pixfmt, &t);
                        CHECK(!rc && same_pixels(&m, &t), "%s %u x %u x %d through %s, level %d: %d", KIND[kind], m.w, m.h, fmt, aimg_format_name(o.format), level, rc);
                        aimg_image_free(&t);
                        aimg_free(f.p);
                    }
                }
                { /* lossy: the same pixels in every way of coding the same coefficients */
                    int q, sub;
                    for (q = 5; q <= 100; q += s < 7 ? 45 : 19)
                        for (sub = 0; sub < 3; sub++) {
                            aimg_enc_opts o;
                            uint8_t *p;
                            size_t n, first = 0;
                            int rc, way;
                            aimg_enc_opts_init(&o, AIMG_FMT_JPEG);
                            o.quality = q, o.subsample = sub;
                            memset(&u, 0, sizeof u);
                            for (way = 0; way < 3; way++) {
                                o.optimize = way == 0, o.progressive = way == 2;
                                rc = aimg_encode(&m, &o, &p, &n);
                                CHECK(!rc, "JPEG: %s", aimg_strerror(rc));
                                rc = decode(p, n, AIMG_DEC_STRICT, 0, &t);
                                CHECK(!rc && t.w == m.w && t.h == m.h && t.pixfmt == (fmt < 3 ? AIMG_PIX_GRAY8 : AIMG_PIX_RGB8), "JPEG back: %d", rc);
                                if (!way) u = t, first = n;
                                else {
                                    CHECK(same_pixels(&t, &u), "JPEG q%d: optimized, plain and progressive differ", q);
                                    if (way == 1) CHECK(first <= n, "JPEG: %d bytes optimized, %d not", (int)first, (int)n);
                                    aimg_image_free(&t);
                                }
                                aimg_free(p);
                            }
                            if ((fmt == 1 || fmt == 3) && kind == K_PHOTO && s >= 8 && q >= 81) CHECK(mse100(&m, &u) < 2589, "JPEG q%d of a photograph: %d", q, (int)mse100(&m, &u));
                            if (kind == K_FLAT && q >= 50 && (fmt == 1 || fmt == 3)) CHECK(mse100(&m, &u) <= 900, "JPEG q%d of one color: %d", q, (int)mse100(&m, &u));
                            aimg_image_free(&u);
                        }
                    for (q = 1; q <= 100; q += 33) {
                        file f = encode(&m, AIMG_FMT_WEBP, q, 0);
                        aimg_info i;
                        const int alpha = (fmt == 2 || fmt == 4) && (kind == K_ICON || kind == K_NOISE);
                        const int rc = decode(f.p, f.n, 0, 0, &t);
                        CHECK(!rc && t.w == m.w && t.h == m.h, "WebP back: %d", rc);
                        CHECK(!aimg_inspect(f.p, f.n, &i) && i.width == m.w && i.height == m.h, "WebP inspect");
                        if (alpha && t.pixfmt == AIMG_PIX_RGBA8) { /* alpha is kept exactly */
                            uint32_t x, y, bad = 0;
                            for (y = 0; y < m.h; y++)
                                for (x = 0; x < m.w; x++) bad += t.pixels[y * t.stride + 4 * x + 3] != m.pixels[y * m.stride + (size_t)fmt * x + (size_t)fmt - 1];
                            CHECK(!bad, "WebP q%d: %u other alpha values", q, bad);
                        }
                        if (kind == K_PHOTO && fmt == 3 && q == 100 && s >= 8) CHECK(mse100(&m, &t) < 410, "WebP q100 of a photograph: %d", (int)mse100(&m, &t));
                        aimg_image_free(&t);
                        aimg_free(f.p);
                    }
                }
                aimg_image_free(&m);
            }
}

/* rows further apart than they are long, and every pixel format as a source */
static void test_strides(void) {
    static const int F[] = {AIMG_FMT_JPEG, AIMG_FMT_PNG, AIMG_FMT_WEBP, AIMG_FMT_QOI, AIMG_FMT_BMP, AIMG_FMT_PPM, AIMG_FMT_PGM, AIMG_FMT_PAM, AIMG_FMT_ICO};
    aimg_image rgba = picture(K_ICON, 37, 29, AIMG_PIX_RGBA8, 1);
    int fmt;
    size_t i;
    for (fmt = 1; fmt <= 8; fmt++) {
        aimg_image m, wide;
        uint32_t y;
        CHECK(!aimg_convert_pixfmt(&rgba, fmt, 0, &m), "convert to %d", fmt);
        wide = m;
        wide.stride = m.stride + 13;
        wide.pixels = (uint8_t *)malloc(wide.stride * m.h);
        memset(wide.pixels, 0xee, wide.stride * m.h);
        for (y = 0; y < m.h; y++) memcpy(wide.pixels + y * wide.stride, m.pixels + y * m.stride, m.stride);
        for (i = 0; i < sizeof F / sizeof *F; i++) {
            file a = encode(&m, F[i], 0, 0), b = encode(&wide, F[i], 0, 0);
            CHECK(a.n == b.n && !memcmp(a.p, b.p, a.n), "%s of pixel format %d: the row distance matters", aimg_format_name(F[i]), fmt);
            aimg_free(a.p), aimg_free(b.p);
        }
        {
            aimg_image a, b;
            uint64_t g, h;
            CHECK(!aimg_resize(&m, 20, 0, 0, 0, 0, &a) && !aimg_resize(&wide, 20, 0, 0, 0, 0, &b) && same_pixels(&a, &b), "resize of %d with wide rows", fmt);
            CHECK(!aimg_phash(&m, &g) && !aimg_phash(&wide, &h) && g == h, "phash of %d with wide rows", fmt);
            aimg_image_free(&a), aimg_image_free(&b);
        }
        wide.stride = m.stride - 1; /* rows that overlap */
        {
            uint8_t *p;
            size_t n;
            CHECK(aimg_encode(&wide, NULL, &p, &n) == AIMG_ERR_ARG && !p, "options NULL");
            aimg_enc_opts o;
            aimg_enc_opts_init(&o, AIMG_FMT_PNG);
            CHECK(aimg_encode(&wide, &o, &p, &n) == AIMG_ERR_ARG && !p, "rows that overlap are taken");
        }
        free(wide.pixels);
        aimg_image_free(&m);
    }
    aimg_image_free(&rgba);
}

static const uint8_t *find(const uint8_t *p, size_t n, const char *s, size_t k) {
    size_t i;
    for (i = 0; i + k <= n; i++)
        if (!memcmp(p + i, s, k)) return p + i;
    return NULL;
}

static void test_metadata(void) {
    static const int F[4][2] = {{AIMG_FMT_JPEG, 0}, {AIMG_FMT_PNG, 0}, {AIMG_FMT_WEBP, 1}, {AIMG_FMT_WEBP, 0}};
    const size_t icc_n = 150000;
    uint8_t *const icc = (uint8_t *)malloc(icc_n), exif[400];
    size_t i;
    int o, big, k, flags;
    for (i = 0; i < icc_n; i++) icc[i] = (uint8_t)(mix((uint32_t)i, 0, 1) & 31);
    memset(icc, 0, 128);
    put32(icc, (uint32_t)icc_n, 1), memcpy(icc + 12, "mntrRGB XYZ ", 12), memcpy(icc + 36, "acsp", 4);
    for (o = 1; o <= 8; o++)
        for (big = 0; big < 2; big++)
            for (k = 0; k < 4; k++) {
                aimg_image m = picture(k == 3 ? K_ICON : K_PHOTO, 23, 14, k == 3 ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8, 5), a, b, c;
                aimg_enc_opts opt;
                file f, s;
                aimg_info info;
                uint8_t *q;
                size_t qn;
                int rc;
                make_exif(exif, o, big);
                aimg_enc_opts_init(&opt, F[k][0]);
                opt.lossless = F[k][1];
                opt.exif = exif, opt.exif_size = sizeof exif, opt.icc = icc, opt.icc_size = icc_n, opt.dpi_x = 300, opt.dpi_y = 150;
                rc = aimg_encode(&m, &opt, &f.p, &f.n);
                CHECK(!rc, "metadata into %s: %s", aimg_format_name(F[k][0]), aimg_strerror(rc));
                rc = aimg_inspect(f.p, f.n, &info);
                CHECK(!rc && info.has_exif && info.has_gps && info.has_icc && !info.has_xmp && !info.has_text && info.orientation == o, "inspect %s: exif %d gps %d icc %d orientation %d", aimg_format_name(F[k][0]),
                      info.has_exif, info.has_gps, info.has_icc, info.orientation);
                CHECK(!strcmp(info.camera_make, "Acme") && !strncmp(info.camera_model, "Camera ", 7) && !strchr(info.camera_model, 1) && !strcmp(info.datetime, "2026:01:02 03:04:05"), "camera '%s' '%s' '%s'",
                      info.camera_make, info.camera_model, info.datetime);
                CHECK(k > 1 || (info.dpi_x == 300 && info.dpi_y == 150), "dpi %u x %u", info.dpi_x, info.dpi_y);
                CHECK(info.icc_size && info.icc_offset < f.n && info.icc_parts == (k ? 1u : 3u), "the profile: %u parts", info.icc_parts);
                CHECK(!aimg_metadata(f.p, f.n, AIMG_META_EXIF, &q, &qn) && qn == sizeof exif && !memcmp(q, exif, qn), "EXIF comes back changed");
                aimg_free(q);
                CHECK(!aimg_metadata(f.p, f.n, AIMG_META_ICC, &q, &qn) && qn == icc_n && !memcmp(q, icc, qn), "the profile comes back changed");
                aimg_free(q);
                /* upright, as aimg_orient turns it */
                CHECK(!decode(f.p, f.n, 0, 0, &a) && !decode(f.p, f.n, AIMG_DEC_AUTO_ORIENT, 0, &b) && !aimg_orient(&a, o, &c) && same_pixels(&b, &c), "auto-orient %d", o);
                CHECK(b.w == (o > 4 ? 14u : 23u), "orientation %d: width %u", o, b.w);
                aimg_image_free(&b), aimg_image_free(&c);
                for (flags = 0; flags < 2; flags++) {
                    rc = aimg_strip_metadata(f.p, f.n, flags, &s.p, &s.n);
                    CHECK(!rc && s.n < f.n, "strip: %s", aimg_strerror(rc));
                    CHECK(!aimg_inspect(s.p, s.n, &info) && !info.has_exif && !info.has_gps && info.has_icc == flags && info.orientation == 1 && !*info.camera_make && !*info.datetime, "after strip: exif %d gps %d icc %d", info.has_exif,
                          info.has_gps, info.has_icc);
                    CHECK(!find(s.p, s.n, "Acme", 4) && !find(s.p, s.n, "2026:01", 7), "metadata is left in the bytes");
                    CHECK(!decode(s.p, s.n, AIMG_DEC_STRICT, 0, &b) && same_pixels(&a, &b), "other pixels after strip");
                    CHECK(!aimg_metadata(s.p, s.n, AIMG_META_EXIF, &q, &qn) && !q && !qn, "EXIF after strip");
                    CHECK(!aimg_metadata(s.p, s.n, AIMG_META_ICC, &q, &qn) && (flags ? qn == icc_n && !memcmp(q, icc, qn) : !q), "the profile after strip");
                    aimg_free(q);
                    if (k == 2 && !flags) CHECK(!memcmp(s.p + 12, "VP8L", 4), "WebP: the simplest file");
                    aimg_image_free(&b);
                    { /* once more: nothing to do */
                        file t;
                        CHECK(!aimg_strip_metadata(s.p, s.n, flags, &t.p, &t.n) && t.n == s.n && !memcmp(s.p, t.p, t.n), "strip twice");
                        aimg_free(t.p);
                    }
                    aimg_free(s.p);
                }
                aimg_image_free(&a);
                aimg_free(f.p);
                aimg_image_free(&m);
            }
    { /* EXIF that leads in circles or out of the block: read as far as it makes sense */
        static const struct {
            size_t at;
            uint32_t v;
        } BAD[] = {{4, 0}, {4, 8}, {4, 0xffffffffu}, {4, 399}, {8, 0xffffffffu}, {54, 8}, {54, 210}, {66, 8}, {66, 0xfffffff0u}, {78, 8}, {78, 78}, {78, 240}, {82, 8}, {82, 300}, {82, 0xfffffffeu}, {14, 0xffffffffu}, {18, 0xfffffffcu}, {14, 0x40000000u}, {300, 0xffffffffu}, {322, 0xffffffffu}};
        aimg_image m = picture(K_FLAT, 5, 4, AIMG_PIX_RGB8, 0);
        for (i = 0; i < sizeof BAD / sizeof *BAD; i++)
            for (big = 0; big < 2; big++)
                for (k = 0; k < 3; k++) {
                    aimg_enc_opts opt;
                    file f, s;
                    aimg_info info;
                    aimg_image a;
                    int rc;
                    make_exif(exif, 6, big);
                    put32(exif + BAD[i].at, BAD[i].v, big);
                    aimg_enc_opts_init(&opt, F[k][0]);
                    opt.exif = exif, opt.exif_size = sizeof exif;
                    rc = aimg_encode(&m, &opt, &f.p, &f.n);
                    CHECK(!rc || rc == AIMG_ERR_ARG, "odd EXIF %d: %d", (int)i, rc);
                    if (rc) continue;
                    CHECK(!aimg_inspect(f.p, f.n, &info) && info.has_exif && info.orientation >= 1 && info.orientation <= 8, "inspect of odd EXIF %d", (int)i);
                    CHECK(!decode(f.p, f.n, AIMG_DEC_AUTO_ORIENT, 0, &a), "decode with odd EXIF %d", (int)i);
                    aimg_image_free(&a);
                    CHECK(!aimg_strip_metadata(f.p, f.n, 0, &s.p, &s.n) && !find(s.p, s.n, "Acme", 4), "strip of odd EXIF %d", (int)i);
                    aimg_free(s.p), aimg_free(f.p);
                    aim_exif_adapt(exif, sizeof exif, 1);
                }
        for (big = 0; big < 2; big++) /* a resolution only EXIF knows, in dots per inch and per centimeter */
            for (k = 1; k <= 3; k++) {
                aimg_enc_opts opt;
                aimg_info info;
                file f;
                uint8_t *e;
                memset(exif, 0, sizeof exif);
                memcpy(exif, big ? "MM" : "II", 2), put16(exif + 2, 42, big), put32(exif + 4, 8, big), put16(exif + 8, 3, big);
                e = entry(entry(entry(exif + 10, 0x11a, 5, 1, 60, big), 0x11b, 5, 1, 68, big), 0x128, 3, 1, (uint32_t)k, big);
                put32(e, 0, big), put32(exif + 60, 1441, big), put32(exif + 64, 10, big), put32(exif + 68, 72, big), put32(exif + 72, k == 1 ? 0 : 1, big);
                aimg_enc_opts_init(&opt, AIMG_FMT_JPEG);
                opt.exif = exif, opt.exif_size = 76;
                CHECK(!aimg_encode(&m, &opt, &f.p, &f.n) && !aimg_inspect(f.p, f.n, &info) && info.dpi_x == (k == 1 ? 0u : k == 2 ? 144u : 366u) && info.dpi_y == (k == 1 ? 0u : k == 2 ? 72u : 183u), "EXIF resolution, unit %d: %u x %u", k,
                      info.dpi_x, info.dpi_y);
                aimg_free(f.p);
            }
        make_exif(exif, 6, 1);
        aim_exif_adapt(exif, sizeof exif, 1);
        CHECK(!find(exif, sizeof exif, "ZZZZ", 4) && exif[10 + 24 + 9] == 1, "the thumbnail or the orientation is still there");
        aimg_image_free(&m);
    }
    { /* comments, text, IPTC, XMP, a second picture behind the first */
        static const uint8_t JUNK[] = "\xff\xfe\0\x0ahello 12\xff\xed\0\x10Photoshop 3.\0x\xff\xe1\0\x25http://ns.adobe.com/xap/1.0/\0<x/>12\xff\xe5\0\x04zz";
        aimg_image m = picture(K_PHOTO, 40, 30, AIMG_PIX_RGB8, 5), a, b;
        file f = encode(&m, AIMG_FMT_JPEG, 0, 0), s;
        aimg_info info;
        uint8_t *const p = (uint8_t *)malloc(20000), *d; /* the files have less than 5000 bytes */
        memcpy(p, f.p, 2), memcpy(p + 2, JUNK, sizeof JUNK - 1), memcpy(p + 2 + sizeof JUNK - 1, f.p + 2, f.n - 2), memcpy(p + f.n + sizeof JUNK - 1, f.p, f.n);
        CHECK(!aimg_inspect(p, 2 * f.n + sizeof JUNK - 1, &info) && info.has_text && info.has_xmp && info.width == 40, "JPEG: text %d, XMP %d", info.has_text, info.has_xmp);
        CHECK(!aimg_strip_metadata(p, 2 * f.n + sizeof JUNK - 1, 0, &s.p, &s.n) && s.n <= f.n, "JPEG: %d bytes of %d after strip", (int)s.n, (int)f.n);
        CHECK(!decode(p, 2 * f.n + sizeof JUNK - 1, 0, 0, &a) && !decode(s.p, s.n, AIMG_DEC_STRICT, 0, &b) && same_pixels(&a, &b), "JPEG with junk");
        aimg_image_free(&a), aimg_image_free(&b);
        aimg_free(s.p), aimg_free(f.p);
        f = encode(&m, AIMG_FMT_PNG, 0, 0);
        memcpy(p, f.p, 33);
        d = chunk(p + 33, "tEXt", (const uint8_t *)"Author\0me", 9);
        d = chunk(d, "tIME", (const uint8_t *)"\7\xea\1\1\1\1\1", 7);
        d = chunk(d, "iTXt", (const uint8_t *)"XML:com.adobe.xmp\0\0\0\0\0<x/>", 26);
        d = chunk(d, "prVt", (const uint8_t *)"secret", 6);
        d = chunk(d, "gAMA", (const uint8_t *)"\0\0\xb1\x8f", 4);
        memcpy(d, f.p + 33, f.n - 33), d += f.n - 33;
        memcpy(d, "behind", 6), d += 6;
        CHECK(!aimg_inspect(p, (size_t)(d - p), &info) && info.has_text && info.has_xmp, "PNG: text %d, XMP %d", info.has_text, info.has_xmp);
        CHECK(!aimg_strip_metadata(p, (size_t)(d - p), 0, &s.p, &s.n) && s.n == f.n && !memcmp(s.p, f.p, s.n), "PNG: %d bytes of %d after strip", (int)s.n, (int)f.n);
        aimg_free(s.p);
        CHECK(!aimg_strip_metadata(p, (size_t)(d - p), AIMG_STRIP_KEEP_ICC, &s.p, &s.n) && s.n == f.n + 16 && find(s.p, s.n, "gAMA", 4), "PNG: gAMA belongs to the colors");
        aimg_free(s.p), aimg_free(f.p), free(p);
        aimg_image_free(&m);
    }
    free(icc);
}

/* a chunk of a RIFF file at d, whose data may be there already; pad: made even, as it should be. Its end */
static uint8_t *riff_chunk(uint8_t *d, const char *tag, const void *p, size_t n, int pad) {
    memmove(d + 8, p, n), memcpy(d, tag, 4), put32(d + 4, (uint32_t)n, 0);
    d += 8 + n;
    if (pad && (n & 1)) *d++ = 0;
    return d;
}
/* the beginning of an animation of w x h, with a profile or without; riff_end sets the size */
static uint8_t *riff_head(uint8_t *p, uint32_t w, uint32_t h, int flags, int icc) {
    uint8_t x[11];
    put32(x, (uint32_t)flags, 0), put32(x + 4, w - 1, 0), put32(x + 7, h - 1, 0); /* 24 bits each */
    memcpy(p, "RIFF\0\0\0\0WEBP", 12);
    p = riff_chunk(p + 12, "VP8X", x, 10, 1);
    if (icc) p = riff_chunk(p, "ICCP", "icc", 3, 1);
    return riff_chunk(p, "ANIM", "\1\2\3\4\0\0", 6, 1);
}
static size_t riff_end(uint8_t *p, const uint8_t *end) {
    put32(p + 4, (uint32_t)(end - p - 8), 0);
    return (size_t)(end - p);
}
/* the 16 bytes a frame of w x h begins with */
static void frame_head(uint8_t *d, uint32_t w, uint32_t h) { put32(d, 0, 0), put32(d + 3, 0, 0), put32(d + 6, w - 1, 0), put32(d + 9, h - 1, 0), put32(d + 12, 70, 0); }

/* Animations whose frames are odd in ways other programs write them, or hold what no frame may: strip gives
 * exactly the file with nothing but the pictures, each of them even, and no frame is lost. */
static void test_frames(void) {
    enum { LEVELS = 30000 };
    const size_t cap = 2 * LEVELS * 24 + 4096;
    uint8_t *const p = (uint8_t *)malloc(cap), *const want = (uint8_t *)malloc(cap), *const body = (uint8_t *)malloc(cap);
    aimg_image m[2], a;
    file f[2], s;
    aimg_info info;
    int i, k, how, flags, rc;
    size_t n, bytes;
    memset(m, 0, sizeof m), memset(f, 0, sizeof f);
    for (k = 0; k < 2; k++) { /* k: the size of the VP8L data is odd */
        for (i = 0; i < 40 && !f[k].p; i++) {
            m[k] = picture(K_PHOTO, 6, 5, AIMG_PIX_RGB8, (uint32_t)(40 * k + i));
            f[k] = encode(&m[k], AIMG_FMT_WEBP, 0, 1);
            if ((f[k].p[16] & 1) != k) aimg_free(f[k].p), aimg_image_free(&m[k]), f[k].p = NULL;
        }
        CHECK(f[k].p && !memcmp(f[k].p + 12, "VP8L", 4), "no VP8L of the right size");
        if (!f[k].p) goto done;
    }
    for (how = 0; how < 7; how++)
        for (i = 0; i < 4; i++) /* which picture is in which frame */
            for (flags = 0; flags < 2; flags++) {
                const int64_t base = live();
                uint8_t *d = riff_head(p, 6, 5, 0x3e, 1), *w = riff_head(want, 6, 5, flags ? 0x32 : 0x12, flags);
                for (k = 0; k < 2; k++) {
                    const file *const g = &f[i >> k & 1];
                    const size_t len = g->p[16];
                    uint8_t *e = body + 16;
                    frame_head(body, 6, 5);
                    if (how == 3) e = riff_chunk(e, "junk", "abc", 3, 1);
                    if (how == 4) e = riff_chunk(riff_chunk(riff_chunk(e, "VP8X", "0123456789", 10, 1), "ANIM", "012345", 6, 1), "ICCP", "secret!", 7, 1);
                    if (how == 5) e = riff_chunk(e, "ANMF", body, 16, 1), e = riff_chunk(e, "EXIF", "secret!", 7, 1);
                    e = riff_chunk(e, "VP8L", g->p + 20, len, how != 0); /* 0: the frame is odd, not its picture */
                    if (how == 2) e = riff_chunk(e, "junk", "abc", 3, 0);
                    if (how == 6 && k) memcpy(e, "VP8L\xff\0\0\0abc", 11), e += 11; /* cut off; in the first frame that makes a bad file */
                    d = riff_chunk(d, "ANMF", body, (size_t)(e - body), 1);
                    if (!k) d = riff_chunk(d, "XMP ", "<x/>1", 5, 1);
                    e = riff_chunk(body + 16, "VP8L", g->p + 20, len, 1);
                    w = riff_chunk(w, "ANMF", body, (size_t)(e - body), 1);
                }
                n = riff_end(p, d), bytes = riff_end(want, w);
                CHECK(!aimg_inspect(p, n, &info) && info.frame_count == 2 && info.has_icc && info.has_xmp, "frames, way %d: %u", how, info.frame_count);
                rc = aimg_strip_metadata(p, n, flags, &s.p, &s.n);
                CHECK(!rc && s.n == bytes && !memcmp(s.p, want, bytes), "strip of frames, way %d, pictures %d, flags %d: %s, %d bytes, not %d", how, i, flags, aimg_strerror(rc), (int)s.n, (int)bytes);
                CHECK(!aimg_inspect(s.p, s.n, &info) && info.frame_count == 2 && info.animated && info.has_icc == flags && !info.has_xmp, "strip, way %d: %u frames", how, info.frame_count);
                for (k = 0; k < 2 && s.n == bytes; k++) { /* each frame's picture, as a file of its own */
                    const uint8_t *q = s.p + 12;
                    int skip = k + 1;
                    while (memcmp(q, "ANMF", 4) || --skip) q += 8 + (((size_t)q[4] + q[5] * 256u + 1) & ~(size_t)1);
                    n = (size_t)q[4] + q[5] * 256u - 16;
                    memcpy(p, "RIFF\0\0\0\0WEBP", 12), memcpy(p + 12, q + 24, n);
                    CHECK(!decode(p, riff_end(p, p + 12 + n), AIMG_DEC_STRICT, 0, &a) && same_pixels(&a, &m[i >> k & 1]), "strip, way %d: other pixels in frame %d", how, k + 1);
                    aimg_image_free(&a);
                }
                aimg_free(s.p);
                CHECK(live() == base, "strip, way %d: %d bytes left", how, (int)(live() - base));
            }
    for (how = 0; how < 3; how++) { /* frames in frames, so many that no stack has room for them: in the second or the first frame, in both */
        const int64_t base = live();
        uint8_t *d = riff_head(p, 6, 5, 2, 0), *w = riff_head(want, 6, 5, 2, 0);
        for (k = 0; k < 2; k++) {
            uint8_t *e;
            const size_t len = (size_t)(riff_chunk(body + 16, "VP8L", f[1].p + 20, f[1].p[16], 1) - body);
            frame_head(body, 6, 5);
            w = riff_chunk(w, "ANMF", body, len, 1);
            e = body + len;
            if (how == 2 || k != how)
                for (i = 0; i < LEVELS; i++, e += 24) memcpy(e, "ANMF", 4), put32(e + 4, (uint32_t)(LEVELS - 1 - i) * 24 + 16, 0), frame_head(e + 8, 6, 5);
            d = riff_chunk(d, "ANMF", body, (size_t)(e - body), 1);
        }
        n = riff_end(p, d), bytes = riff_end(want, w);
        CHECK(!aimg_inspect(p, n, &info) && info.frame_count == 2, "%d levels of frames: %u", LEVELS, info.frame_count);
        CHECK(!decode(p, n, 0, 0, &a) && same_pixels(&a, &m[1]), "%d levels of frames: the picture", LEVELS);
        aimg_image_free(&a);
        rc = aimg_strip_metadata(p, n, 0, &s.p, &s.n);
        CHECK(!rc && s.n == bytes && !memcmp(s.p, want, bytes), "%d levels of frames: strip: %s, %d bytes, not %d", LEVELS, aimg_strerror(rc), (int)s.n, (int)bytes);
        aimg_free(s.p);
        CHECK(live() == base, "%d levels of frames: %d bytes left", LEVELS, (int)(live() - base));
    }
done:
    for (k = 0; k < 2; k++) aimg_free(f[k].p), aimg_image_free(&m[k]);
    free(p), free(want), free(body);
}

/* where orientation o has pixel (x, y) of the upright w x h picture */
static void test_geometry(void) {
    static const uint32_t SIZE[][2] = {{1, 1}, {5, 3}, {4, 9}, {64, 1}, {33, 40}};
    size_t s;
    int fmt, o, i;
    for (s = 0; s < sizeof SIZE / sizeof *SIZE; s++)
        for (fmt = 1; fmt <= 8; fmt++) {
            const unsigned px = aimg_pixel_size(fmt);
            const uint32_t w = SIZE[s][0], h = SIZE[s][1];
            aimg_image m = picture(K_NOISE, w, h, fmt, 9), t, u;
            uint32_t x, y;
#define AT(im, x, y) ((im).pixels + (size_t)(y) * (im).stride + (size_t)(x) * px)
            for (o = 1; o <= 8; o++) {
                int bad = 0;
                CHECK(!aimg_orient(&m, o, &t) && t.w == (o > 4 ? h : w) && t.h == (o > 4 ? w : h) && t.pixfmt == fmt, "orient %d", o);
                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++) {
                        const uint32_t X = w - 1 - x, Y = h - 1 - y;
                        const uint32_t to[8][2] = {{x, y}, {X, y}, {X, Y}, {x, Y}, {y, x}, {Y, x}, {Y, X}, {y, X}};
                        bad += memcmp(AT(m, x, y), AT(t, to[o - 1][0], to[o - 1][1]), px) != 0;
                    }
                CHECK(!bad, "orient %d of %u x %u: %d other pixels", o, w, h, bad);
                aimg_image_free(&t);
            }
            for (i = 0; i < 4; i++) { /* clockwise */
                static const int O[4] = {1, 6, 3, 8};
                CHECK(!aimg_rotate(&m, 90 * i, &t) && !aimg_orient(&m, O[i], &u) && same_pixels(&t, &u), "rotate %d", 90 * i);
                aimg_image_free(&t), aimg_image_free(&u);
                CHECK(!aimg_flip(&m, i & 1, i >> 1, &t) && !aimg_orient(&m, i == 0 ? 1 : i == 1 ? 2 : i == 2 ? 4 : 3, &u) && same_pixels(&t, &u), "flip %d", i);
                aimg_image_free(&t), aimg_image_free(&u);
            }
            CHECK(!aimg_crop(&m, w / 3, h / 2, w - w / 3, h - h / 2, &t) && !memcmp(t.pixels, AT(m, w / 3, h / 2), px) && !memcmp(AT(t, t.w - 1, t.h - 1), AT(m, w - 1, h - 1), px), "crop");
            aimg_image_free(&t);
            CHECK(aimg_crop(&m, w, 0, 1, 1, &t) == AIMG_ERR_ARG && aimg_crop(&m, 0, 0, w + 1, 1, &t) == AIMG_ERR_ARG && aimg_crop(&m, 0, 0, 0, 1, &t) == AIMG_ERR_ARG && aimg_crop(&m, 1, 0, 0xffffffffu, 1, &t) == AIMG_ERR_ARG, "crop outside");
            {
                static const uint8_t RGBA[4] = {10, 20, 30, 255};
                CHECK(!aimg_pad(&m, w + 5, h + 2, RGBA, &t) && t.w == w + 5 && t.h == h + 2, "pad");
                if (fmt == AIMG_PIX_RGB8) CHECK(t.pixels[0] == 10 && t.pixels[2] == 30 && !memcmp(AT(t, 2, 1), AT(m, 0, 0), px), "pad: not centered");
                aimg_image_free(&t);
                CHECK(aimg_pad(&m, w ? w - 1 : 0, h, RGBA, &t) == AIMG_ERR_ARG, "pad to less");
            }
            CHECK(aimg_orient(&m, 0, &t) == AIMG_ERR_ARG && aimg_orient(&m, 9, &t) == AIMG_ERR_ARG && aimg_rotate(&m, 45, &t) == AIMG_ERR_ARG, "odd angles");
            aimg_image_free(&m);
        }
}

static void test_formats_of_pixels(void) {
    aimg_image m, t, u, v;
    int fmt, r, g, b, bad;
    /* all colors in steps of 5: CMYK and back is exact, YCbCr and back within 2 */
    CHECK(!aimg_image_new(&m, 52 * 52, 52, AIMG_PIX_RGB8), "new");
    for (r = 0; r < 52; r++)
        for (g = 0; g < 52; g++)
            for (b = 0; b < 52; b++) {
                uint8_t *const p = m.pixels + (size_t)r * m.stride + (size_t)(3 * (g * 52 + b));
                p[0] = (uint8_t)(r * 5), p[1] = (uint8_t)(g * 5), p[2] = (uint8_t)(b * 5);
            }
    for (fmt = AIMG_PIX_RGB8; fmt <= AIMG_PIX_YCBCR8; fmt++)
        for (r = 0; r < 2; r++) {
            size_t i;
            CHECK(!aimg_convert_pixfmt(&m, fmt, r, &t) && !aimg_convert_pixfmt(&t, AIMG_PIX_RGB8, r, &u), "convert to %d and back", fmt);
            if (fmt != AIMG_PIX_YCBCR8) CHECK(same_pixels(&m, &u), "to %d and back: changed", fmt);
            for (i = 0, bad = 0; i < m.stride * m.h; i++) bad += abs(m.pixels[i] - u.pixels[i]) > 2;
            CHECK(!bad, "to %d and back: %d are more than 2 off", fmt, bad);
            aimg_image_free(&t), aimg_image_free(&u);
        }
    aimg_image_free(&m);
    m = picture(K_NOISE, 31, 9, AIMG_PIX_RGBA8, 2);
    CHECK(!aimg_convert_pixfmt(&m, AIMG_PIX_BGRA8, 0, &t) && t.pixels[0] == m.pixels[2] && t.pixels[3] == m.pixels[3] && !aimg_convert_pixfmt(&t, AIMG_PIX_RGBA8, 0, &u) && same_pixels(&m, &u), "RGBA and BGRA");
    aimg_image_free(&t), aimg_image_free(&u);
    CHECK(!aimg_convert_pixfmt(&m, AIMG_PIX_RGB8, 0, &t) && !memcmp(t.pixels, m.pixels, 3), "dropping alpha keeps the colors");
    CHECK(!aimg_convert_pixfmt(&t, AIMG_PIX_RGBA8, 0, &u) && u.pixels[3] == 255, "new alpha is opaque");
    aimg_image_free(&t), aimg_image_free(&u);
    CHECK(aimg_convert_pixfmt(&m, 0, 0, &t) == AIMG_ERR_ARG && aimg_convert_pixfmt(&m, 9, 0, &t) == AIMG_ERR_ARG, "convert to nothing");
    {
        static const uint8_t WHITE[3] = {255, 255, 255};
        size_t i;
        CHECK(!aimg_flatten(&m, WHITE, &t) && t.pixfmt == AIMG_PIX_RGB8, "flatten");
        for (i = 0, bad = 0; i < 31 * 9; i++) {
            const uint8_t *const p = m.pixels + 4 * i;
            const int want = (p[0] * p[3] + 255 * (255 - p[3]) + 127) / 255;
            bad += abs(t.pixels[3 * i] - want) > 1;
        }
        CHECK(!bad, "flatten: %d colors", bad);
        /* a format without alpha: laid on white */
        {
            file f = encode(&m, AIMG_FMT_PPM, 0, 0);
            CHECK(!decode(f.p, f.n, 0, 0, &v) && same_pixels(&t, &v), "PPM of a transparent picture");
            aimg_free(f.p);
            aimg_image_free(&v);
        }
        aimg_image_free(&t);
    }
    aimg_image_free(&m);
}

static void test_resize(void) {
    int filter, flags, mode, fmt;
    /* one color stays that color; the size asked for */
    for (filter = 0; filter <= 5; filter++)
        for (flags = 0; flags < 2; flags++)
            for (fmt = 1; fmt <= 8; fmt++) {
                static const uint32_t TO[][2] = {{1, 1}, {7, 90}, {61, 47}, {200, 3}, {130, 101}};
                aimg_image m = picture(K_FLAT, 61, 47, fmt, 0), t;
                size_t i, k;
                for (i = 0; i < 5; i++) {
                    size_t bad = 0;
                    CHECK(!aimg_resize(&m, TO[i][0], TO[i][1], AIMG_FIT_EXACT, filter, flags, &t) && t.w == TO[i][0] && t.h == TO[i][1] && t.pixfmt == fmt, "resize filter %d", filter);
                    for (k = 0; k < t.stride * t.h; k++) bad += abs(t.pixels[k] - m.pixels[k % aimg_pixel_size(fmt)]) > (fmt >= AIMG_PIX_CMYK8);
                    CHECK(!bad, "one color, filter %d, pixel format %d: %d bytes changed", filter, fmt, (int)bad);
                    aimg_image_free(&t);
                }
                aimg_image_free(&m);
            }
    { /* white on nothing, and half-transparent red lettering: no dark seam at any edge, with any filter */
        aimg_image m, t;
        uint32_t x, y;
        CHECK(!aimg_image_new(&m, 96, 80, AIMG_PIX_RGBA8), "new");
        for (mode = 0; mode < 2; mode++) {
            for (y = 0; y < 80; y++)
                for (x = 0; x < 96; x++) {
                    uint8_t *const p = m.pixels + y * m.stride + 4 * x;
                    const int in = x > 20 && x < 70 && y > 15 && y < 60 && (!mode || (x / 5 + y / 7) % 2);
                    p[0] = in ? 255 : 0, p[1] = p[2] = in && !mode ? 255 : 0, p[3] = in ? (mode ? 128 : 255) : 0; /* what is clear is black */
                }
            for (filter = 0; filter <= 5; filter++)
                for (flags = 0; flags < 2; flags++) {
                    int dark = 0, soft = 0;
                    CHECK(!aimg_resize(&m, 41, 0, 0, filter, flags, &t) && t.h == 34, "resize to 41: %u", t.h);
                    for (y = 0; y < t.h; y++)
                        for (x = 0; x < t.w; x++) {
                            const uint8_t *const p = t.pixels + y * t.stride + 4 * x;
                            soft += p[3] > 0 && p[3] < (mode ? 128 : 255);
                            if (p[3] > 1) dark += p[0] < 254 || (mode ? p[1] || p[2] : p[1] < 254 || p[2] < 254);
                        }
                    CHECK(!dark && (soft || filter == AIMG_FILTER_NEAREST), "a dark seam: %d pixels, filter %d, %s", dark, filter, mode ? "red" : "white");
                    aimg_image_free(&t);
                }
        }
        aimg_image_free(&m);
    }
    { /* light is averaged, not numbers: black and white lines become (0.5)^(1/2.4): 188 */
        aimg_image m, t;
        uint32_t x, y;
        CHECK(!aimg_image_new(&m, 64, 64, AIMG_PIX_GRAY8), "new");
        for (y = 0; y < 64; y++)
            for (x = 0; x < 64; x++) m.pixels[y * 64 + x] = x & 1 ? 255 : 0;
        CHECK(!aimg_resize(&m, 32, 32, 0, AIMG_FILTER_BOX, 0, &t) && t.pixels[500] == 188, "linear light: %d", t.pixels[500]);
        aimg_image_free(&t);
        CHECK(!aimg_resize(&m, 32, 32, 0, AIMG_FILTER_BOX, AIMG_RESIZE_SRGB, &t) && t.pixels[500] == 128, "stored values: %d", t.pixels[500]);
        aimg_image_free(&t);
        aimg_image_free(&m);
    }
    { /* sizes by the aspect ratio */
        static const struct {
            uint32_t w, h;
            int mode;
            uint32_t ww, hh;
        } T[] = {{50, 0, 0, 50, 33}, {0, 50, 0, 75, 50}, {90, 90, 1, 90, 60}, {600, 90, 1, 135, 90}, {90, 90, 2, 90, 90}, {10, 200, 2, 10, 200}, {600, 600, 1, 600, 400}, {1, 0, 0, 1, 1}, {90, 0, 1, 90, 60}};
        aimg_image m = picture(K_PHOTO, 300, 200, AIMG_PIX_RGB8, 4), t, c, u;
        size_t i;
        for (i = 0; i < sizeof T / sizeof *T; i++) {
            const int rc = aimg_resize(&m, T[i].w, T[i].h, T[i].mode, 0, 0, &t);
            CHECK(!rc && t.w == T[i].ww && t.h == T[i].hh, "resize case %d: %d, %u x %u", (int)i, rc, t.w, t.h);
            aimg_image_free(&t);
        }
        CHECK(!aimg_resize(&m, 100, 100, AIMG_FIT_COVER, 0, 0, &t) && !aimg_crop(&m, 50, 0, 200, 200, &c) && !aimg_resize(&c, 100, 100, 0, 0, 0, &u) && mse100(&t, &u) < 300, "cover is the middle: %d", (int)mse100(&t, &u));
        aimg_image_free(&t), aimg_image_free(&c), aimg_image_free(&u);
        CHECK(!aimg_resize(&m, 300, 200, 0, 0, 0, &t) && same_pixels(&m, &t), "to the same size");
        aimg_image_free(&t);
        CHECK(aimg_resize(&m, 0, 0, 0, 0, 0, &t) == AIMG_ERR_ARG && aimg_resize(&m, 5, 5, 3, 0, 0, &t) == AIMG_ERR_ARG && aimg_resize(&m, 5, 5, 0, 6, 0, &t) == AIMG_ERR_ARG, "resize arguments");
        aimg_image_free(&m);
    }
}

static void test_quantize(void) {
    aimg_image m, t;
    uint8_t pal[1024], *ix;
    unsigned count, colors;
    int kind, dither, rc;
    for (kind = 0; kind < NKINDS; kind++)
        for (colors = 2; colors <= 256; colors = colors * 3 > 256 && colors < 256 ? 256 : colors * 3)
            for (dither = 0; dither < 2; dither++) {
                size_t i, n, over = 0, lost = 0;
                file f;
                aimg_enc_opts o;
                m = picture(kind, 90, 71, AIMG_PIX_RGBA8, 6);
                n = (size_t)m.w * m.h;
                rc = aimg_quantize(&m, colors, dither, pal, &count, &ix);
                CHECK(!rc && count >= 1 && count <= colors, "quantize %s to %u: %d, %u", KIND[kind], colors, rc, count);
                for (i = 0; i < n; i++) {
                    over += ix[i] >= count;
                    /* clear stays clear, and with enough colors opaque stays opaque */
                    if (ix[i] < count && colors >= 54 && kind == K_ICON) lost += (m.pixels[4 * i + 3] == 0) != (pal[4 * ix[i] + 3] == 0) || (m.pixels[4 * i + 3] == 255 && pal[4 * ix[i] + 3] != 255);
                }
                CHECK(!over && !lost, "quantize %s to %u: %d indices over the palette, %d edges changed", KIND[kind], colors, (int)over, (int)lost);
                if (kind == K_FLAT || (kind == K_FEW && colors >= 18)) {
                    for (i = 0, over = 0; i < n; i++) over += memcmp(pal + 4 * ix[i], m.pixels + 4 * i, 4) != 0;
                    CHECK(!over, "few colors are not kept exactly: %d", (int)over);
                }
                aimg_free(ix);
                aimg_enc_opts_init(&o, AIMG_FMT_PNG);
                o.colors = (int)colors, o.dither = dither;
                CHECK(!aimg_encode(&m, &o, &f.p, &f.n) && !decode(f.p, f.n, 0, AIMG_PIX_RGBA8, &t), "PNG with %u colors", colors);
                for (i = 0; i < 4 * n; i++) /* a color counts as much as it covers */
                    if ((i & 3) < 3) m.pixels[i] = (uint8_t)(m.pixels[i] * m.pixels[i | 3] / 255), t.pixels[i] = (uint8_t)(t.pixels[i] * t.pixels[i | 3] / 255);
                if (colors == 256 && kind != K_NOISE) CHECK(mse100(&m, &t) < 6503, "%s with 256 colors: %d", KIND[kind], (int)mse100(&m, &t));
                aimg_image_free(&t);
                aimg_free(f.p);
                aimg_image_free(&m);
            }
    m = picture(K_PHOTO, 256, 192, AIMG_PIX_RGB8, 6);
    {
        aimg_enc_opts o;
        file a, b;
        aimg_enc_opts_init(&o, AIMG_FMT_PNG);
        CHECK(!aimg_encode(&m, &o, &a.p, &a.n), "PNG");
        o.colors = 256;
        CHECK(!aimg_encode(&m, &o, &b.p, &b.n) && b.n * 10 <= a.n * 6, "256 colors: %d of %d bytes", (int)b.n, (int)a.n);
        aimg_free(a.p), aimg_free(b.p);
        ix = NULL;
        CHECK(aimg_quantize(&m, 1, 0, pal, &count, &ix) == AIMG_ERR_ARG && aimg_quantize(&m, 257, 0, pal, &count, &ix) == AIMG_ERR_ARG && !ix, "quantize arguments");
    }
    aimg_image_free(&m);
}

static void test_hashes(void) {
    enum { N = 10 };
    uint64_t p[N], d[N], q = 0, e = 0;
    int i, k, least_p = 64, least_d = 64, most_p = 0, most_d = 0;
    aimg_image m[N];
    for (i = 0; i < N; i++) {
        /* pictures that differ in what is large in them */
        uint32_t x, y;
        CHECK(!aimg_image_new(&m[i], 240, 180, AIMG_PIX_RGB8), "new");
        for (y = 0; y < 180; y++)
            for (x = 0; x < 240; x++) {
                const int v = smooth(x, y, 47, 100 + (uint32_t)i * 7) * 3 / 4 + (int)(mix(x, y, 1) & 15);
                uint8_t *const c = m[i].pixels + y * m[i].stride + 3 * x;
                c[0] = (uint8_t)v, c[1] = (uint8_t)(v * 7 / 8 + 9), c[2] = (uint8_t)(255 - v);
            }
        CHECK(!aimg_phash(&m[i], &p[i]) && !aimg_dhash(&m[i], &d[i]), "hash");
    }
    for (i = 0; i < N; i++) {
        aimg_image t, u;
        file f = encode(&m[i], i & 1 ? AIMG_FMT_WEBP : AIMG_FMT_JPEG, 40, 0);
        CHECK(!decode(f.p, f.n, 0, 0, &t) && !aimg_phash(&t, &q) && !aimg_dhash(&t, &e), "hash after coding");
        k = aimg_hamming64(p[i], q), most_p = k > most_p ? k : most_p;
        k = aimg_hamming64(d[i], e), most_d = k > most_d ? k : most_d;
        CHECK(!aimg_resize(&t, 111, 0, 0, 0, 0, &u) && !aimg_phash(&u, &q) && !aimg_dhash(&u, &e), "hash after resizing");
        k = aimg_hamming64(p[i], q), most_p = k > most_p ? k : most_p;
        k = aimg_hamming64(d[i], e), most_d = k > most_d ? k : most_d;
        for (k = 0; k < i; k++) {
            const int a = aimg_hamming64(p[i], p[k]), b = aimg_hamming64(d[i], d[k]);
            least_p = a < least_p ? a : least_p, least_d = b < least_d ? b : least_d;
        }
        aimg_image_free(&t), aimg_image_free(&u);
        aimg_free(f.p);
    }
    CHECK(most_p <= 6 && most_d <= 6, "the same picture: pHash %d, dHash %d apart", most_p, most_d);
    CHECK(least_p >= 20 && least_d >= 12, "different pictures: pHash %d, dHash %d apart", least_p, least_d);
    CHECK(aimg_hamming64(0, ~(uint64_t)0) == 64 && aimg_hamming64(5, 5) == 0 && aimg_hamming64(1, 2) == 2, "hamming");
    for (i = 0; i < N; i++) aimg_image_free(&m[i]);
    m[0] = picture(K_ICON, 1, 1, AIMG_PIX_RGBA8, 0);
    CHECK(!aimg_phash(&m[0], &q) && !aimg_dhash(&m[0], &e) && e == 0, "hashes of one pixel");
    aimg_image_free(&m[0]);
    printf("  the same picture recompressed and resized: pHash up to %d, dHash up to %d apart; different ones: at least %d, %d\n", most_p, most_d, least_p, least_d);
}

static void test_ico(void) {
    static const uint16_t S[] = {16, 32, 48, 64, 128, 256};
    aimg_image m = picture(K_ICON, 300, 200, AIMG_PIX_RGBA8, 1), t;
    file f;
    aimg_info info;
    aimg_dec_opts o;
    int i;
    static const uint16_t BAD[] = {16, 257};
    CHECK(!aimg_encode_ico(&m, S, 6, &f.p, &f.n), "encode_ico");
    CHECK(!aimg_inspect(f.p, f.n, &info) && info.frame_count == 6 && info.width == 256 && info.format == AIMG_FMT_ICO, "inspect: %u pictures, %u", info.frame_count, info.width);
    memset(&o, 0, sizeof o);
    for (i = 0; i <= 7; i++) {
        o.index = i;
        if (i == 7) {
            CHECK(aimg_decode(f.p, f.n, &o, &t) == AIMG_ERR_ARG, "picture 7 of 6");
            break;
        }
        CHECK(!aimg_decode(f.p, f.n, &o, &t) && t.w == (i ? S[i - 1] : 256u) && t.h == t.w && t.pixfmt == AIMG_PIX_RGBA8 && t.pixels[3] == 0, "picture %d", i);
        CHECK(t.pixels[(size_t)t.stride * (t.h / 2) + 4 * (t.w / 2) + 3] == 255, "picture %d: the middle", i);
        aimg_image_free(&t);
    }
    aimg_free(f.p);
    CHECK(aimg_encode_ico(&m, BAD, 2, &f.p, &f.n) == AIMG_ERR_ARG && aimg_encode_ico(&m, S, 0, &f.p, &f.n) == AIMG_ERR_ARG && !f.p, "sizes of an icon");
    aimg_image_free(&m);
}

static void test_files(void) {
    char path[600];
    aimg_image m = picture(K_PHOTO, 60, 44, AIMG_PIX_RGB8, 1), t;
    aimg_enc_opts o;
    uint8_t *p = NULL;
    size_t n = 0;
    aimg_enc_opts_init(&o, AIMG_FMT_PNG);
    snprintf(path, sizeof path, "%s/\xe5\x9b\xbe \xc3\xa9.png", g_work); /* a name outside of any code page */
    CHECK(!aimg_save_file(path, &m, &o) && !aimg_load_file(path, NULL, &t) && same_pixels(&m, &t), "save and load: %s", path);
    aimg_image_free(&t);
    CHECK(!aimg_write_file(path, "abc", 3) && !aimg_read_file(path, 0, &p, &n) && n == 3 && !memcmp(p, "abc", 3), "write over a file");
    aimg_free(p);
    CHECK(aimg_read_file(path, 2, &p, &n) == AIMG_ERR_LIMIT && !p, "over the limit");
    CHECK(!aimg_write_file(path, NULL, 0) && !aimg_read_file(path, 0, &p, &n) && n == 0, "an empty file");
    aimg_free(p);
    CHECK(aimg_read_file("no such file", 0, &p, &n) == AIMG_ERR_IO && !p && aimg_load_file("no such file", NULL, &t) == AIMG_ERR_IO && aimg_write_file("no such folder/x", "a", 1) == AIMG_ERR_IO, "no such file");
    CHECK(aimg_read_file(g_work, 0, &p, &n) == AIMG_ERR_IO && !p, "a folder as a file");
    CHECK(aimg_write_file(g_work, "a", 1) == AIMG_ERR_IO, "a file in place of a folder");
    remove(path);
    aimg_image_free(&m);
}

/* ------------------------------------------------------------------ damage on purpose */

typedef struct bits {
    uint8_t *p;
    size_t n;
} bits;
static void put(bits *b, uint32_t v, unsigned k) {
    for (; k--; v >>= 1, b->n++) b->p[b->n >> 3] = (uint8_t)(b->p[b->n >> 3] | (v & 1) << (b->n & 7));
}

/* decodes with the default limits: this error, and less than `most` bytes ever asked for */
static void refuse(const char *what, const uint8_t *p, size_t n, int want, int64_t most) {
    uint8_t *const exact = (uint8_t *)malloc(n ? n : 1); /* what is read behind the end shows with a sanitizer */
    const int64_t base = live();
    const clock_t t = clock();
    aimg_image m;
    aimg_info info;
    uint8_t *q;
    size_t k;
    int rc;
    memcpy(exact, p, n);
    aim_alloc_reset_peak(), apk_alloc_reset_peak();
    rc = decode(exact, n, 0, 0, &m);
    CHECK(rc == want || (want == 1 && rc < 0), "%s: %s, not %s", what, aimg_strerror(rc), want == 1 ? "an error" : aimg_strerror(want));
    CHECK(peak() - base <= most, "%s: %d KiB asked for", what, (int)((peak() - base) >> 10));
    if (rc) CHECK(!m.pixels, "%s: pixels with an error", what);
    aimg_image_free(&m);
    (void)aimg_inspect(exact, n, &info);
    if (!aimg_strip_metadata(exact, n, 0, &q, &k)) aimg_free(q);
    CHECK(live() == base, "%s: %d bytes left", what, (int)(live() - base));
    CHECK((double)(clock() - t) / CLOCKS_PER_SEC < 5, "%s: takes %d ms", what, (int)((clock() - t) * 1000 / CLOCKS_PER_SEC));
    free(exact);
}

static size_t png_head(uint8_t *p, uint32_t w, uint32_t h, int depth, int type) {
    uint8_t d[13];
    memcpy(p, "\x89PNG\r\n\x1a\n", 8);
    put32(d, w, 1), put32(d + 4, h, 1), d[8] = (uint8_t)depth, d[9] = (uint8_t)type, d[10] = d[11] = d[12] = 0;
    return (size_t)(chunk(p + 8, "IHDR", d, 13) - p);
}

static void test_bombs(void) {
    static uint8_t p[1 << 20];
    static const uint32_t DIM[][3] = {/* width, height, 1: impossible, 2: over the limits */
                                      {0, 100, 1}, {100, 0, 1}, {65535, 65535, 2}, {1073741825, 2, 2}, {2, 1073741825, 2}, {0x7fffffff, 0x7fffffff, 2}, {32769, 1, 2}, {32768, 32768, 2}, {0xffffffffu, 0xffffffffu, 1}, {0x80000000u, 1, 1}};
    const int64_t SMALL = 1 << 20;
    size_t n, i, k;
    char name[80];
    uint8_t *z;
    size_t zn;
    for (i = 0; i < sizeof DIM / sizeof *DIM; i++) {
        const uint32_t w = DIM[i][0], h = DIM[i][1];
        const int want = DIM[i][2] == 1 ? AIMG_ERR_CORRUPT : AIMG_ERR_LIMIT;
        int type;
        for (type = 0; type < 5; type++) {
            snprintf(name, sizeof name, "PNG %u x %u type %d", w, h, type);
            n = png_head(p, w, h, type == 3 ? 1 : 8, type == 1 ? 0 : type == 3 ? 3 : type == 4 ? 6 : type);
            if (type == 3) n = (size_t)(chunk(p + n, "PLTE", (const uint8_t *)"abcdef", 6) - p);
            n = (size_t)(chunk(p + n, "IDAT", (const uint8_t *)"\x78\x9c\x03\0\0\0\0\1", 8) - p);
            n = (size_t)(chunk(p + n, "IEND", NULL, 0) - p);
            refuse(name, p, n, want, SMALL);
        }
        snprintf(name, sizeof name, "QOI %u x %u", w, h);
        memset(p, 0, 40), memcpy(p, "qoif", 4), put32(p + 4, w, 1), put32(p + 8, h, 1), p[12] = 3 + (i & 1), p[29] = 1;
        refuse(name, p, 30, DIM[i][2] == 1 && w < 0x80000000u ? AIMG_ERR_CORRUPT : AIMG_ERR_LIMIT, SMALL);
        for (type = 0; type < 6; type++) {
            static const int BPP[6] = {1, 4, 8, 16, 24, 32};
            snprintf(name, sizeof name, "BMP %u x %u, %d bits", w, h, BPP[type]);
            memset(p, 0, 200), memcpy(p, "BM", 2), put32(p + 10, 54, 0), put32(p + 14, 40, 0), put32(p + 18, w, 0), put32(p + 22, h, 0), p[26] = 1, p[28] = (uint8_t)BPP[type];
            refuse(name, p, 120, w == 100 || h == 100 || w >= 0x80000000u ? AIMG_ERR_CORRUPT : type == 2 ? 1 : AIMG_ERR_LIMIT, SMALL);
            memcpy(p + 22, "\0\0\0\x80", 4); /* the most negative height */
            refuse(name, p, 120, 1, SMALL);
            memset(p, 0, 22), p[2] = p[4] = 1, p[18] = 22, put32(p + 14, 160, 0), memmove(p + 22, p + 14 + 0, 0); /* in an icon */
            put32(p + 22, 40, 0), put32(p + 26, w, 0), put32(p + 30, h, 0), p[34] = 1, p[36] = (uint8_t)BPP[type];
            refuse("the same in an ICO", p, 182, 1, SMALL);
        }
        if (w < 65536 && h < 65536) {
            static const uint8_t SOF[] = "\xff\xd8\xff\xc0\0\x11\x08\0\0\0\0\3\1\x22\0\2\x11\0\3\x11\0\xff\xda\0\x0c\3\1\0\2\0\3\0\0\x3f\0";
            for (type = 0; type < 2; type++) {
                snprintf(name, sizeof name, "JPEG %u x %u", w, h);
                memcpy(p, SOF, sizeof SOF), p[3] = type ? 0xc2 : 0xc0, put16(p + 7, h, 1), put16(p + 9, w, 1);
                refuse(name, p, sizeof SOF + 10, h ? want : 1, SMALL);
            }
        }
        snprintf(name, sizeof name, "PPM %u x %u", w, h);
        n = (size_t)snprintf((char *)p, 100, "P%d %u %u 255\nxxxxxxxxx", 5 + (int)(i & 1), w, h);
        refuse(name, p, n, DIM[i][2] == 1 ? AIMG_ERR_CORRUPT : w > 99999999 || h > 99999999 ? 1 : AIMG_ERR_LIMIT, SMALL);
        n = (size_t)snprintf((char *)p, 200, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 65535\nTUPLTYPE RGB_ALPHA\nENDHDR\nxxxxxxxxx", w, h);
        refuse("PAM", p, n, 1, SMALL);
    }
    { /* 100 MB of zeros in the IDAT of a picture of 10 x 10; all of it in a text; a profile that never ends */
        const size_t big = 100000000;
        uint8_t *const zeros = (uint8_t *)calloc(big, 1), *d;
        aimg_info info;
        CHECK(!apack_deflate(zeros, big, APACK_ZLIB, 9, &z, &zn) && zn < 200000, "zeros");
        free(zeros);
        n = png_head(p, 10, 10, 8, 2);
        n = (size_t)(chunk(p + n, "IDAT", z, zn) - p), n = (size_t)(chunk(p + n, "IEND", NULL, 0) - p);
        refuse("PNG with 100 MB in its IDAT", p, n, AIMG_ERR_LIMIT, SMALL);
        n = png_head(p, 10, 10, 8, 2);
        d = p + n;
        memmove(d + 13, z, zn), memcpy(d + 8, "icc\0\0", 5);
        memcpy(d + 4, "iCCP", 4), put32(d, (uint32_t)zn + 5, 1), put32(d + 13 + zn, crc(d + 4, zn + 9), 1);
        n += zn + 17;
        (void)aimg_inspect(p, n, &info);
        {
            uint8_t *q;
            size_t k2;
            aim_alloc_reset_peak(), apk_alloc_reset_peak();
            CHECK(aimg_metadata(p, n, AIMG_META_ICC, &q, &k2) < 0 && !q && peak() - live() <= 64 << 20, "a profile of 100 MB: %d MiB", (int)((peak() - live()) >> 20));
        }
        apack_free(z);
        n = png_head(p, 30000, 2000, 8, 6); /* fits into the limits, but there is no data for it: 240 MB */
        n = (size_t)(chunk(p + n, "IDAT", (const uint8_t *)"\x78\x9c\x03\0\0\0\0\1", 8) - p), n = (size_t)(chunk(p + n, "IEND", NULL, 0) - p);
        refuse("PNG of 60 MP in 8 bytes", p, n, 1, SMALL);
    }
    { /* scans without end: each of them goes over the whole picture */
        aimg_image m = picture(K_NOISE, 256, 256, AIMG_PIX_RGB8, 1);
        aimg_enc_opts o;
        file f;
        const uint8_t *last = NULL, *s;
        size_t len, at;
        uint8_t *many;
        aimg_enc_opts_init(&o, AIMG_FMT_JPEG);
        o.progressive = 1;
        CHECK(!aimg_encode(&m, &o, &f.p, &f.n), "progressive");
        for (s = f.p; (s = find(s, (size_t)(f.p + f.n - s), "\xff\xda", 2)) != NULL; s++) last = s;
        len = (size_t)(f.p + f.n - 2 - last);
        many = (uint8_t *)malloc(f.n + 3000 * 14);
        at = (size_t)(last - f.p);
        memcpy(many, f.p, at);
        for (i = 0; i < 3000; i++, at += 14) memcpy(many + at, last, 10), memset(many + at + 10, 0, 4); /* empty scans */
        memcpy(many + at, last, len + 2), at += len + 2;
        refuse("JPEG with 3000 scans", many, at, 1, 16 << 20);
        free(many);
        aimg_free(f.p);
        aimg_image_free(&m);
        n = 0; /* a big progressive picture with nothing in it */
        memcpy(p, "\xff\xd8\xff\xc2\0\x0b\x08\x1f\x40\x1f\x40\1\1\x11\0", 15), n = 15;
        memcpy(p + n, "\xff\xc4\0\x14\0\1\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 22), n += 22;
        for (i = 0; i < 90; i++) memcpy(p + n, "\xff\xda\0\x08\1\1\0\0\0\1", 10), n += 10;
        {
            const clock_t t = clock();
            aimg_image r;
            const int rc = decode(p, n, 0, 0, &r);
            CHECK((double)(clock() - t) / CLOCKS_PER_SEC < 10, "64 MP in %d bytes: rc %d, %d ms", (int)n, rc, (int)((clock() - t) * 1000 / CLOCKS_PER_SEC));
            aimg_image_free(&r);
        }
    }
    { /* BMP: runs over the edge, jumps out of the picture, literals behind the end */
        static const struct {
            const char *p;
            size_t n;
        } RUN[] = {{"\xff\1\xff\1\xff\1", 6}, {"\0\2\xff\xff\5\1", 6}, {"\0\2\0\xff\5\1", 6}, {"\0\xff\1\2", 4}, {"\0\0\0\0\0\0\0\0\0\0\0\0\5\1", 14}, {"\0", 1}, {"\0\2\1", 3}, {"\5", 1}};
        int four;
        for (four = 0; four < 2; four++)
            for (i = 0; i < sizeof RUN / sizeof *RUN; i++) {
                aimg_image m;
                memset(p, 0, 60 + 1024), memcpy(p, "BM", 2), put32(p + 10, 54 + 8, 0), put32(p + 14, 40, 0), put32(p + 18, 9, 0), put32(p + 22, 4, 0), p[26] = 1, p[28] = four ? 4 : 8, p[30] = four ? 2 : 1, p[46] = 2;
                memcpy(p + 62, RUN[i].p, RUN[i].n);
                {
                    uint8_t *const exact = (uint8_t *)malloc(62 + RUN[i].n);
                    memcpy(exact, p, 62 + RUN[i].n);
                    if (!decode(exact, 62 + RUN[i].n, 0, 0, &m)) CHECK(m.w == 9 && m.h == 4, "BMP runs");
                    aimg_image_free(&m);
                    free(exact);
                }
            }
    }
    { /* VP8L: a copy from in front of the first pixel; then the same file with a distance that is there */
        int good;
        for (good = 0; good < 2; good++) {
            bits b;
            aimg_image m;
            memset(p, 0, 200);
            memcpy(p, "RIFF", 4), memcpy(p + 8, "WEBPVP8L", 8), b.p = p + 20, b.n = 0;
            put(&b, 0x2f, 8), put(&b, 7, 14), put(&b, 1, 14), put(&b, 0, 4); /* 8 x 2 */
            put(&b, 0, 1), put(&b, 0, 1), put(&b, 0, 1);                       /* no transform, no cache, one group */
            put(&b, 0, 1), put(&b, 0, 4), put(&b, 0, 3), put(&b, 1, 3), put(&b, 0, 3), put(&b, 1, 3), put(&b, 0, 1); /* lengths: 0 for 1, 1 for a run of zeros */
            put(&b, 0, 1), put(&b, 1, 1), put(&b, 127, 7), put(&b, 1, 1), put(&b, 255 - 138 - 11, 7), put(&b, 0, 1), put(&b, 1, 1), put(&b, 23 - 11, 7);
            put(&b, 1, 4), put(&b, 1, 4), put(&b, 1, 4);                       /* red, blue, alpha: always 0 */
            put(&b, 1, 1), put(&b, 0, 1), put(&b, 0, 1), put(&b, (uint32_t)good, 1); /* distance: one row up, or one pixel back */
            put(&b, 0, 1);                                                     /* one pixel, then copies of one */
            for (i = 0; i < 15; i++) put(&b, 1, 1);
            n = 20 + (b.n + 7) / 8, n += n & 1;
            put32(p + 4, (uint32_t)n - 8, 0), put32(p + 16, (uint32_t)n - 20, 0);
            if (good) {
                CHECK(!decode(p, n, 0, 0, &m) && m.w == 8 && m.h == 2, "VP8L by hand");
                aimg_image_free(&m);
            } else {
                refuse("VP8L: a copy from in front of the picture", p, n, AIMG_ERR_CORRUPT, SMALL);
            }
        }
        memcpy(p, "RIFF\x16\0\0\0WEBPVP8X\x0a\0\0\0\2\0\0\0\xff\xff\xff\xff\xff\xff", 30); /* a canvas of 2^24 x 2^24 */
        refuse("WebP: the largest canvas", p, 30, 1, SMALL);
        memcpy(p + 20, "\x10\0\0\0\x0f\0\0\x0f\0\0", 10), memcpy(p + 30, "ANMF\x18\0\0\0\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\0\0\0\0VP8L\0\0\0\0", 32), put32(p + 4, 54, 0);
        refuse("WebP: a frame outside of the canvas", p, 62, 1, SMALL);
    }
    { /* ICO: pictures outside of the file, and too many of them */
        memset(p, 0, 100), p[2] = 1, p[4] = 1, put32(p + 14, 0xffffffffu, 0), put32(p + 18, 22, 0);
        refuse("ICO: too long", p, 60, AIMG_ERR_CORRUPT, SMALL);
        put32(p + 14, 40, 0), put32(p + 18, 0xfffffff0u, 0);
        refuse("ICO: outside", p, 60, AIMG_ERR_CORRUPT, SMALL);
        p[5] = 0xff;
        refuse("ICO: 65281 pictures", p, 60, 1, SMALL);
    }
    { /* a QOI of 60 MP that is one run; and one that ends in the middle: only as much as there is */
        memset(p, 0, 100), memcpy(p, "qoif", 4), put32(p + 4, 30000, 1), put32(p + 8, 2000, 1), p[12] = 4, p[14] = 0xfd, p[22] = 1;
        refuse("QOI of 60 MP in 1 byte", p, 23, 1, SMALL);
    }
    { /* limits of the caller, and arguments at the edge of 32 bits */
        aimg_image m = picture(K_PHOTO, 100, 80, AIMG_PIX_RGB8, 1), t;
        static const int F[] = {AIMG_FMT_JPEG, AIMG_FMT_PNG, AIMG_FMT_WEBP, AIMG_FMT_QOI, AIMG_FMT_BMP, AIMG_FMT_ICO, AIMG_FMT_PPM, AIMG_FMT_PGM, AIMG_FMT_PAM};
        for (i = 0; i < sizeof F / sizeof *F; i++) {
            file f = encode(&m, F[i], 0, 0);
            for (k = 0; k < 5; k++) {
                aimg_dec_opts o;
                int rc;
                memset(&o, 0, sizeof o);
                if (k == 0) o.limits.max_width = 31;
                if (k == 1) o.limits.max_height = 31;
                if (k == 2) o.limits.max_pixels = 1000;
                if (k == 3) o.limits.max_bytes = 3000;
                rc = aimg_decode(f.p, f.n, &o, &t);
                CHECK(rc == (k == 4 ? AIMG_OK : AIMG_ERR_LIMIT), "%s: limit %d: %s", aimg_format_name(F[i]), (int)k, aimg_strerror(rc));
                aimg_image_free(&t);
            }
            aimg_free(f.p);
        }
        for (i = 0; i < 6; i++) {
            static const uint32_t W[6][2] = {{0xffffffffu, 0xffffffffu}, {0x10001, 0x10001}, {0x40000001, 4}, {0x80000000u, 2}, {1, 0xffffffffu}, {0, 0xffffffffu}};
            static const uint8_t C[4] = {0, 0, 0, 0};
            CHECK(aimg_image_new(&t, W[i][0], W[i][1], AIMG_PIX_RGBA8) < 0 && !t.pixels, "a new picture of %u x %u", W[i][0], W[i][1]);
            CHECK(aimg_resize(&m, W[i][0], W[i][1], 0, 0, 0, &t) < 0 && !t.pixels, "resize to %u x %u", W[i][0], W[i][1]);
            CHECK(aimg_resize(&m, W[i][0], W[i][1], 2, 0, 0, &t) < 0 && !t.pixels, "cover %u x %u", W[i][0], W[i][1]);
            CHECK(aimg_pad(&m, W[i][0], W[i][1], C, &t) < 0 && !t.pixels, "pad to %u x %u", W[i][0], W[i][1]);
            CHECK(aimg_crop(&m, 1, 1, W[i][0], W[i][1], &t) == AIMG_ERR_ARG, "crop %u x %u", W[i][0], W[i][1]);
        }
        {
            aimg_enc_opts o;
            uint8_t *q;
            aimg_image wide = m;
            aimg_enc_opts_init(&o, AIMG_FMT_JPEG);
            wide.w = 65536, wide.h = 1, wide.stride = 65536 * 3;
            wide.pixels = (uint8_t *)calloc(65536, 3);
            CHECK(aimg_encode(&wide, &o, &q, &n) == AIMG_ERR_LIMIT && !q, "a JPEG of 65536");
            o.format = AIMG_FMT_WEBP, wide.w = 16384;
            CHECK(aimg_encode(&wide, &o, &q, &n) == AIMG_ERR_LIMIT && !q, "a WebP of 16384");
            wide.w = 16383;
            CHECK(!aimg_encode(&wide, &o, &q, &n), "a WebP of 16383");
            aimg_free(q);
            free(wide.pixels);
            for (i = 0; i < 8; i++) {
                aimg_enc_opts_init(&o, i < 3 ? AIMG_FMT_JPEG : AIMG_FMT_PNG);
                if (i == 0) o.quality = 101;
                if (i == 1) o.quality = -1;
                if (i == 2) o.subsample = 3;
                if (i == 3) o.level = 10;
                if (i == 4) o.colors = 1;
                if (i == 5) o.colors = 257;
                if (i == 6) o.format = AIMG_FMT_GIF;
                if (i == 7) o.format = 0;
                CHECK(aimg_encode(&m, &o, &q, &n) == (i >= 6 ? AIMG_ERR_UNSUPPORTED : AIMG_ERR_ARG) && !q, "encoding option %d", (int)i);
            }
        }
        aimg_image_free(&m);
    }
}

/* every file cut everywhere: an error, or a picture that says so */
static void test_truncation(void) {
    static const int F[][3] = {{AIMG_FMT_JPEG, 0, 0}, {AIMG_FMT_JPEG, 0, 1}, {AIMG_FMT_PNG, 0, 0}, {AIMG_FMT_WEBP, 1, 0}, {AIMG_FMT_WEBP, 0, 0}, {AIMG_FMT_QOI, 0, 0}, {AIMG_FMT_BMP, 0, 0}, {AIMG_FMT_ICO, 0, 0}, {AIMG_FMT_PPM, 0, 0}, {AIMG_FMT_PAM, 0, 0}};
    size_t i, k;
    for (i = 0; i < sizeof F / sizeof *F; i++) {
        aimg_image m = picture(K_PHOTO, 48, 40, AIMG_PIX_RGB8, 3), t, u, whole;
        aimg_enc_opts o;
        file f;
        size_t scan = 0; /* where the coded data starts */
        int part = 0, rc;
        aimg_enc_opts_init(&o, F[i][0]);
        o.lossless = F[i][1], o.progressive = F[i][2];
        CHECK(!aimg_encode(&m, &o, &f.p, &f.n) && !decode(f.p, f.n, 0, 0, &whole), "encode");
        while (F[i][0] == AIMG_FMT_JPEG && memcmp(f.p + scan, "\xff\xda", 2)) scan++;
        for (k = 0; k < f.n; k += 1 + k / 97) {
            uint8_t *const cut = (uint8_t *)malloc(k ? k : 1);
            memcpy(cut, f.p, k);
            rc = decode(cut, k, 0, 0, &t);
            if (rc) CHECK(!t.pixels, "pixels with an error");
            else if (F[i][0] == AIMG_FMT_JPEG && t.flags) {
                part++;
                CHECK(t.w == 48 && t.h == 40, "a part of a JPEG");
                CHECK(decode(cut, k, AIMG_DEC_STRICT, 0, &u) == AIMG_ERR_CORRUPT, "strict: %d of %d bytes are taken", (int)k, (int)f.n);
                if (!F[i][2] && k > scan + (f.n - scan) * 3 / 4) CHECK(!memcmp(t.pixels, whole.pixels, t.stride * 8), "the first rows of a cut JPEG");
            } else {
                CHECK(same_pixels(&t, &whole), "%s of %d of %d bytes: other pixels and no error", aimg_format_name(F[i][0]), (int)k, (int)f.n);
            }
            aimg_image_free(&t);
            free(cut);
        }
        CHECK(F[i][0] != AIMG_FMT_JPEG || part > 20, "a cut JPEG shows what it has: %d", part);
        { /* noise behind the end does not matter */
            uint8_t *const more = (uint8_t *)malloc(f.n + 77);
            memcpy(more, f.p, f.n), memset(more + f.n, 0xa5, 77);
            if (F[i][0] != AIMG_FMT_QOI) CHECK(!decode(more, f.n + 77, 0, 0, &t) && same_pixels(&t, &whole), "%s with noise behind it", aimg_format_name(F[i][0]));
            else (void)decode(more, f.n + 77, 0, 0, &t);
            aimg_image_free(&t);
            free(more);
        }
        aimg_image_free(&whole);
        aimg_free(f.p);
        aimg_image_free(&m);
    }
    { /* one wrong bit in a PNG */
        aimg_image m = picture(K_PHOTO, 20, 20, AIMG_PIX_RGB8, 3), t;
        file f = encode(&m, AIMG_FMT_PNG, 0, 0);
        for (k = 8; k < f.n - 12; k++) { /* the IEND behind all data is not missed */
            f.p[k] ^= 16;
            CHECK(decode(f.p, f.n, 0, 0, &t) < 0, "PNG: a wrong bit in byte %d", (int)k);
            aimg_image_free(&t);
            f.p[k] ^= 16;
        }
        f.p[f.n - 20] ^= 1;
        CHECK(decode(f.p, f.n, 0, 0, &t) == AIMG_ERR_CRC, "PNG: the checksum");
        aimg_free(f.p);
        aimg_image_free(&m);
    }
}

/* ------------------------------------------------------------------ no memory */

typedef struct job {
    const file *f;
    const aimg_image *m;
    int op, format, arg;
} job;

static int do_job(const job *j, void **out, uint32_t *sum) {
    aimg_image t;
    uint8_t *p = NULL, pal[1024];
    size_t n = 0;
    unsigned count;
    uint64_t hash = 0;
    aimg_enc_opts o;
    static const uint16_t S[] = {16, 40};
    static const uint8_t C[4] = {1, 2, 3, 4};
    int rc = 0;
    memset(&t, 0, sizeof t);
    switch (j->op) {
    case 0: rc = decode(j->f->p, j->f->n, j->arg, 0, &t); break;
    case 1:
        aimg_enc_opts_init(&o, j->format);
        o.lossless = j->arg & 1, o.progressive = j->arg >> 1 & 1, o.colors = j->arg >> 2 & 1 ? 32 : 0;
        o.icc = o.exif = (const uint8_t *)"II*\0\10\0\0\0\0\0\0\0\0\0", o.icc_size = o.exif_size = j->arg >> 3 & 1 ? 14 : 0;
        rc = aimg_encode(j->m, &o, &p, &n);
        break;
    case 2: rc = aimg_strip_metadata(j->f->p, j->f->n, j->arg, &p, &n); break;
    case 3: rc = aimg_resize(j->m, 31, 23, j->arg & 3, j->arg >> 2, 0, &t); break;
    case 4: rc = aimg_quantize(j->m, 16, j->arg, pal, &count, &p), n = p ? j->m->w * j->m->h : 0; break;
    case 5: rc = aimg_encode_ico(j->m, S, 2, &p, &n); break;
    case 6: rc = j->arg ? aimg_phash(j->m, &hash) : aimg_dhash(j->m, &hash); break;
    case 7: rc = aimg_metadata(j->f->p, j->f->n, j->arg, &p, &n); break;
    case 8:
        rc = j->arg == 0 ? aimg_crop(j->m, 1, 1, 9, 9, &t) : j->arg == 1 ? aimg_rotate(j->m, 90, &t) : j->arg == 2 ? aimg_flip(j->m, 1, 0, &t) : j->arg == 3 ? aimg_orient(j->m, 7, &t) : j->arg == 4 ? aimg_pad(j->m, 200, 200, C, &t)
             : j->arg == 5 ? aimg_flatten(j->m, C, &t) : aimg_convert_pixfmt(j->m, j->arg - 5, 0, &t);
        break;
    default: rc = aimg_selftest(NULL, 0); break;
    }
    if (rc) *out = p ? (void *)p : (void *)t.pixels; /* nothing may be given back with an error */
    else *out = NULL, *sum = t.pixels ? crc(t.pixels, t.stride * t.h) : p ? crc(p, n) : (uint32_t)(hash ^ hash >> 32);
    aimg_image_free(&t);
    aimg_free(p);
    return rc;
}

static void oom(const char *name, const job *j) {
    const int64_t base = live();
    uint32_t want = 0, got;
    void *left;
    int which, rc;
    int64_t k;
    rc = do_job(j, &left, &want);
    CHECK(!rc, "%s: %s", name, aimg_strerror(rc));
    for (which = 0; which < 2; which++) /* an allocation here, then one in acuens/pack */
        for (k = 0;; k += 1 + k / 60) {
            (which ? apk_alloc_fail_at : aim_alloc_fail_at)(k);
            got = 0;
            rc = do_job(j, &left, &got);
            (which ? apk_alloc_fail_at : aim_alloc_fail_at)(-1);
            CHECK(live() == base, "%s: allocation %d fails: %d bytes left", name, (int)k, (int)(live() - base));
            CHECK(!left, "%s: allocation %d fails: something is returned", name, (int)k);
            g_oom_runs++;
            if (!rc) {
                CHECK(got == want, "%s: allocation %d fails: another answer and no error", name, (int)k);
                break;
            }
            CHECK(rc == AIMG_ERR_NOMEM || j->op == 9, "%s: allocation %d fails: %s", name, (int)k, aimg_strerror(rc));
            if (k > 100000) break;
        }
}

static void test_no_memory(void) {
    static const char *const V[] = {"jpeg-sample-2x2-2x1-1x1.jpg", "jpeg-progressive.jpg", "jpeg-cmyk.jpg", "png-type3-4-adam7-trns.png", "png-type2-16.png", "webp-ll-halves.webp", "webp-lossy-alpha-q50.webp", "webp-ll-animated.webp", "bmp-rle8.bmp", "ico-png.ico", "ico-bmp.ico", "ppm-ppm.ppm"};
    static const int F[] = {AIMG_FMT_JPEG, AIMG_FMT_PNG, AIMG_FMT_WEBP, AIMG_FMT_QOI, AIMG_FMT_BMP, AIMG_FMT_ICO, AIMG_FMT_PPM, AIMG_FMT_PGM, AIMG_FMT_PAM};
    aimg_image m = picture(K_ICON, 70, 50, AIMG_PIX_RGBA8, 1), g = picture(K_PHOTO, 70, 50, AIMG_PIX_RGB8, 1);
    char name[100];
    size_t i;
    int a;
    job j;
    memset(&j, 0, sizeof j);
    for (i = 0; i < sizeof V / sizeof *V; i++) {
        file f = load(g_vectors, V[i]);
        j.f = &f;
        for (a = 0; a < 2; a++) j.op = 0, j.arg = a, oom(V[i], &j);
        if (i < 8) j.op = 2, oom(V[i], &j);
        aimg_free(f.p);
    }
    for (i = 0; i < sizeof F / sizeof *F; i++)
        for (a = 0; a < 16; a++) {
            file f;
            if (a && F[i] > AIMG_FMT_WEBP) break;
            if (F[i] == AIMG_FMT_JPEG && (a & 5)) continue;
            if (F[i] == AIMG_FMT_PNG && (a & 3)) continue;
            if (F[i] == AIMG_FMT_WEBP && (a & 6)) continue;
            snprintf(name, sizeof name, "encode %s %d", aimg_format_name(F[i]), a);
            j.op = 1, j.format = F[i], j.arg = a, j.m = &m, oom(name, &j);
            j.m = &g, oom(name, &j);
            if (a == 8 || a == 9) {
                aimg_enc_opts o;
                uint8_t x[400];
                make_exif(x, 5, 1);
                aimg_enc_opts_init(&o, F[i]);
                o.exif = o.icc = x, o.exif_size = o.icc_size = sizeof x;
                CHECK(!aimg_encode(&m, &o, &f.p, &f.n), "encode");
                j.f = &f;
                j.op = 7, j.arg = AIMG_META_ICC, oom("metadata, ICC", &j), j.arg = AIMG_META_EXIF, oom("metadata, EXIF", &j);
                j.op = 0, j.arg = AIMG_DEC_AUTO_ORIENT, oom("decode upright", &j);
                j.op = 2, j.arg = 0, oom("strip", &j), j.arg = 1, oom("strip", &j);
                aimg_free(f.p);
            }
        }
    j.m = &m;
    for (a = 0; a < 24; a++)
        if ((a & 3) < 3) j.op = 3, j.arg = a, oom("resize", &j);
    for (a = 0; a < 2; a++) j.op = 4, j.arg = a, oom("quantize", &j), j.op = 6, oom("hash", &j);
    j.op = 5, oom("encode_ico", &j);
    for (a = 0; a <= 13; a++) j.op = 8, j.arg = a, oom("geometry", &j);
    { /* the self-test says so and leaves nothing */
        int64_t k, base = live();
        for (k = 0; k < 400; k += 1 + k / 4) {
            aim_alloc_fail_at(k);
            (void)aimg_selftest(NULL, 0);
            aim_alloc_fail_at(-1);
            CHECK(live() == base, "selftest: %d bytes left", (int)(live() - base));
            g_oom_runs++;
        }
    }
    aimg_image_free(&m), aimg_image_free(&g);
}

/* ------------------------------------------------------------------ mutated input */

enum { NGROUPS = 7, MATERIAL = 24, CAP = 1 << 16 };
static const char *const GROUPS[NGROUPS] = {"JPEG", "PNG", "WebP", "QOI", "BMP", "ICO, CUR", "EXIF and strip"};

static void png_checksums(uint8_t *p, size_t n) {
    size_t at = 8;
    while (n - at >= 12 && at < n) {
        const uint32_t len = aim_be32(p + at);
        if (len > n - at - 12) break;
        put32(p + at + 8 + len, crc(p + at + 4, (size_t)len + 4), 1);
        at += 12 + (size_t)len;
    }
}

static size_t mutate(uint8_t *p, size_t n, size_t cap, const file *other);

/* the rows of a PNG changed under a sound Deflate stream and sound checksums */
static size_t png_remix(uint8_t *p, size_t n, size_t cap, const file *other) {
    size_t at, zn = 0, rn, en;
    uint8_t *const z = (uint8_t *)malloc(cap), *const raw = (uint8_t *)malloc(2 * cap), *e, *r = NULL, *d = NULL;
    for (at = 8; at + 12 <= n && aim_be32(p + at) <= n - at - 12; at += 12 + aim_be32(p + at))
        if (!memcmp(p + at + 4, "IDAT", 4)) {
            if (!d) d = p + at;
            memcpy(z + zn, p + at + 8, aim_be32(p + at)), zn += aim_be32(p + at);
        }
    if (d && !apack_inflate(z, zn, APACK_ZLIB, cap, &r, &rn, NULL)) {
        memcpy(raw, r, rn);
        rn = mutate(raw, rn, 2 * cap, other);
        if (!apack_deflate(raw, rn, APACK_ZLIB, 1, &e, &en)) {
            if ((size_t)(d - p) + en + 24 <= cap) d = chunk(chunk(d, "IDAT", e, en), "IEND", NULL, 0), n = (size_t)(d - p);
            apack_free(e);
        }
        apack_free(r);
    }
    free(z), free(raw);
    return n;
}

static size_t mutate(uint8_t *p, size_t n, size_t cap, const file *other) {
    static const uint8_t ODD[] = {0, 1, 2, 0x7f, 0x80, 0xfe, 0xff, 0x10, 0x40, 0xc0};
    int times = 1 + (int)below(6);
    while (times-- && n) {
        const size_t near = below(3) ? below(n) : below(n < 80 ? n : 80); /* headers get more of it */
        size_t len, to;
        switch (below(9)) {
        case 0: p[near] ^= (uint8_t)(1u << below(8)); break;
        case 1: p[near] = ODD[below(sizeof ODD)]; break;
        case 2: p[near] = (uint8_t)rnd(); break;
        case 3: /* a number at the edge */
            for (len = near; len < near + 4 && len < n; len++) p[len] = rnd() & 1 ? 0xff : 0;
            break;
        case 4: if (below(4) == 0) n = near; break;
        case 5: /* a piece again */
            len = 1 + below(60), to = below(n);
            if (len > n - near) len = n - near;
            if (len > n - to) len = n - to;
            memmove(p + to, p + near, len);
            break;
        case 6: /* a piece in between */
            len = 1 + below(40);
            if (len > n - near) len = n - near;
            if (n + len > cap) break;
            memmove(p + near + len, p + near, n - near), n += len;
            break;
        case 7: /* a piece less */
            len = 1 + below(40);
            if (len > n - near) len = n - near;
            memmove(p + near, p + near + len, n - near - len), n -= len;
            break;
        default: /* a piece of another file */
            len = 1 + below(200), to = below(other->n);
            if (len > n - near) len = n - near;
            if (len > other->n - to) len = other->n - to;
            memcpy(p + near, other->p + to, len);
        }
    }
    return n;
}

static void fuzz(int group, int times) {
    static const char *const V[] = {
        "jpeg-sample-2x2-2x1-1x1.jpg", "jpeg-progressive.jpg", "jpeg-cmyk.jpg", "jpeg-progressive-restart.jpg", "jpeg-gray.jpg", NULL,
        "png-type3-4-adam7-trns.png", "png-type2-16.png", "png-type0-1-trns.png", "png-type6-8-adam7.png", "png-p16.png", NULL,
        "webp-ll-p13-m4.webp", "webp-ll-icon-m4.webp", "webp-lossy-photo-q85-m4.webp", "webp-lossy-alpha-q50.webp", "webp-ll-animated.webp", "webp-ll-p4-m4.webp", "webp-lossy-icon-q50-m4.webp", NULL,
        "qoi-rgb.qoi", "qoi-rgba.qoi", NULL,
        "bmp-rle8.bmp", "bmp-rle4.bmp", "bmp-argb-v5.bmp", "bmp-rgb565.bmp", "bmp-p16.bmp", "bmp-bits.bmp", "bmp-rgb.bmp", NULL,
        "ico-png.ico", "ico-bmp.ico", "ico-cursor.cur", "ico-dib-1-24.ico", "ico-dib-RGB-32.ico", NULL};
    file f[MATERIAL];
    int count = 0, i, k = 0, accepted = 0, stripped = 0, slowest = 0;
    const int64_t base0 = live();
    int64_t most = 0;
    uint8_t *const p = (uint8_t *)malloc(CAP + 200000);
    memset(f, 0, sizeof f);
    for (i = 0; k < group && group < 6; i++) k += !V[i];
    if (group < 6)
        for (; V[i]; i++) f[count++] = load(g_vectors, V[i]);
    for (i = 0; i < 8; i++) { /* and files of its own */
        aimg_image m = picture(i % NKINDS, 30 + (uint32_t)i, 25, i & 1 ? AIMG_PIX_RGBA8 : AIMG_PIX_RGB8, 1);
        aimg_enc_opts o;
        uint8_t x[400];
        static const int F[7][2] = {{AIMG_FMT_JPEG, AIMG_FMT_JPEG}, {AIMG_FMT_PNG, AIMG_FMT_PNG}, {AIMG_FMT_WEBP, AIMG_FMT_WEBP}, {AIMG_FMT_QOI, AIMG_FMT_QOI}, {AIMG_FMT_BMP, AIMG_FMT_BMP}, {AIMG_FMT_ICO, AIMG_FMT_ICO}, {0, 0}};
        make_exif(x, 1 + i, i & 1);
        aimg_enc_opts_init(&o, group == 6 ? 1 + i % 3 : F[group][0]);
        o.progressive = i >> 1 & 1, o.lossless = i >> 2 & 1, o.colors = o.format == AIMG_FMT_PNG && i > 4 ? 16 : 0;
        if (group == 6) o.exif = o.icc = x, o.exif_size = o.icc_size = sizeof x;
        CHECK(!aimg_encode(&m, &o, &f[count].p, &f[count].n), "fuzz material");
        if (f[count].n < CAP / 2) count++;
        else aimg_free(f[count].p);
        aimg_image_free(&m);
    }
    if (group == 2) { /* and an animation with frames of an odd size */
        const file *const g = &f[4]; /* webp-ll-animated.webp */
        size_t at = 12, to = 12;
        CHECK((f[count].p = (uint8_t *)aimg_alloc(2 * g->n)) != NULL, "fuzz material");
        for (memcpy(f[count].p, g->p, 12); at < g->n; at += 8 + g->p[at + 4] + g->p[at + 5] * 256u) {
            const size_t len = g->p[at + 4] + g->p[at + 5] * 256u;
            const int frame = !memcmp(g->p + at, "ANMF", 4);
            uint8_t *const d = f[count].p + to;
            memcpy(d + 8, g->p + at + 8, len);
            if (frame) memcpy(d + 8 + len, "junk\1\0\0\0x", 9);
            to = (size_t)(riff_chunk(d, frame ? "ANMF" : (const char *)g->p + at, d + 8, len + (frame ? 9 : 0), 1) - f[count].p);
        }
        put32(f[count].p + 4, (uint32_t)to - 8, 0);
        f[count++].n = to;
    }
    for (i = 0; i < times; i++) {
        const file *const s = &f[below((size_t)count)], *const other = &f[below((size_t)count)];
        const int64_t base = live();
        const clock_t t = clock();
        aimg_image a, b;
        aimg_info info;
        aimg_dec_opts o;
        uint8_t *exact, *q;
        size_t n = s->n, qn;
        int rc, ms, format;
        memcpy(p, s->p, n);
        if (group == 1 && !below(3)) n = png_remix(p, n, CAP, other);
        else n = mutate(p, n, CAP, other);
        if (aimg_detect(p, n) == AIMG_FMT_PNG && below(6)) png_checksums(p, n);
        exact = (uint8_t *)malloc(n ? n : 1);
        memcpy(exact, p, n);
        aim_alloc_reset_peak(), apk_alloc_reset_peak();
        memset(&o, 0, sizeof o);
        o.limits.max_pixels = 1 << 20, o.limits.max_bytes = 16 << 20;
        o.pixfmt = below(3) ? 0 : (int)below(9), o.index = below(4) ? 0 : (int)below(4);
        rc = aimg_decode(exact, n, &o, &a);
        accepted += !rc;
        CHECK(rc <= 0 && rc >= -8 && (rc != 0) == !a.pixels, "a strange answer: %d", rc);
        if (!rc) CHECK((uint64_t)a.w * a.h <= 1 << 20 && a.stride >= (size_t)a.w * aimg_pixel_size(a.pixfmt), "%u x %u", a.w, a.h);
        format = aimg_inspect(exact, n, &info) ? 0 : info.format;
        if (!rc && format) CHECK(info.width && info.height && (o.index || (info.width == a.w && info.height == a.h)), "inspect says %u x %u, decode %u x %u", info.width, info.height, a.w, a.h);
        CHECK(memchr(info.camera_make, 0, sizeof info.camera_make) && memchr(info.camera_model, 0, sizeof info.camera_model) && memchr(info.datetime, 0, sizeof info.datetime), "a text without an end");
        if (!aimg_strip_metadata(exact, n, (int)below(2), &q, &qn)) {
            stripped++;
            CHECK(qn <= n + 64, "strip makes %d of %d bytes", (int)qn, (int)n);
            if (!rc) {
                const int rc2 = aimg_decode(q, qn, &o, &b);
                CHECK(!rc2 && same_pixels(&a, &b), "strip changes the picture: %d, input %d", rc2, i);
                aimg_image_free(&b);
            }
            if (format) {
                const uint32_t frames = info.frame_count;
                CHECK(!aimg_inspect(q, qn, &info) && info.frame_count == frames, "strip leaves %u of %u frames, input %d", info.frame_count, frames, i);
            }
            CHECK(aimg_inspect(q, qn, &info) || (!info.has_exif && !info.has_gps && !info.has_xmp && !info.has_text), "strip leaves metadata, input %d", i);
            aimg_free(q);
        }
        for (k = 1; k <= 2; k++)
            if (!aimg_metadata(exact, n, k, &q, &qn)) {
                if (q && k == 2 && qn < CAP) aim_exif_adapt(q, qn, (int)below(2));
                aimg_free(q);
            }
        o.flags = AIMG_DEC_AUTO_ORIENT | (below(2) ? AIMG_DEC_STRICT : 0);
        if (group == 6 || !group) (void)aimg_decode(exact, n, &o, &b), aimg_image_free(&b);
        aimg_image_free(&a);
        free(exact);
        CHECK(live() == base, "input %d: %d bytes left", i, (int)(live() - base));
        if (peak() - base > most) most = peak() - base;
        ms = (int)((double)(clock() - t) * 1000 / CLOCKS_PER_SEC);
        slowest = ms > slowest ? ms : slowest;
    }
    CHECK(most <= 80 << 20 && slowest < 4000, "%s: %d MiB, %d ms", GROUPS[group], (int)(most >> 20), slowest);
    CHECK(accepted > times / 200, "%s: only %d inputs come through", GROUPS[group], accepted);
    for (i = 0; i < count; i++) aimg_free(f[i].p);
    free(p);
    CHECK(live() == base0, "fuzz: %d bytes left", (int)(live() - base0));
    printf("  fuzz %-15s %d inputs, %d decoded, %d stripped, slowest %d ms, peak %d KiB\n", GROUPS[group], times, accepted, stripped, slowest, (int)(most >> 10));
}

/* ------------------------------------------------------------------ */

static const char *g_only = "";

static void part(const char *name, void (*f)(void)) {
    const int before = g_fails;
    const clock_t t = clock();
    if (!strstr(name, g_only)) return;
    f();
    CHECK(live() == 0, "%s: %d bytes left", name, (int)live());
    printf("%s %s (%.1f s)\n", g_fails == before ? "ok  " : "BAD ", name, (double)(clock() - t) / CLOCKS_PER_SEC);
    fflush(stdout);
}

static int g_times = 2000;
static void test_fuzz(void) {
    int i;
    for (i = 0; i < NGROUPS; i++) fuzz(i, g_times);
}

int main(int argc, char **argv) {
    int i;
    const clock_t t = clock();
    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--vectors")) g_vectors = argv[i + 1];
        else if (!strcmp(argv[i], "--work")) g_work = argv[i + 1];
        else if (!strcmp(argv[i], "--fuzz")) g_times = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--only")) g_only = argv[i + 1];
        else if (!strcmp(argv[i], "--seed")) g_rng ^= (uint64_t)strtoul(argv[i + 1], NULL, 0) * 0x9E3779B97F4A7C15ull, g_rng |= 1;
        else i = argc;
    }
    make_dir(g_work); /* it may be there */
    if (i != argc) {
        fprintf(stderr, "usage: test_image [--vectors DIR] [--work DIR] [--fuzz N] [--seed N] [--only PART]\n");
        return 2;
    }
    part("names, formats, self-test", test_basics);
    part("files of other encoders", test_vectors);
    part("round trips", test_round_trips);
    part("row distances", test_strides);
    part("metadata", test_metadata);
    part("frames without metadata", test_frames);
    part("crop, rotate, flip, orient, pad", test_geometry);
    part("pixel formats", test_formats_of_pixels);
    part("resize", test_resize);
    part("quantize", test_quantize);
    part("hashes", test_hashes);
    part("icons", test_ico);
    part("files", test_files);
    part("bombs and limits", test_bombs);
    part("cut files", test_truncation);
    part("no memory", test_no_memory);
    if (g_times) part("mutated input", test_fuzz);
    printf("test_image: %d checks, %d failures; %d runs with a failing allocation; %d fuzz groups of %d; 0 bytes left; %d s\n", g_checks, g_fails, g_oom_runs, NGROUPS, g_times, (int)((clock() - t) / CLOCKS_PER_SEC));
    return g_fails != 0;
}
