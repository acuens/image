/*
 * aim_cli.c - the acuens-image program.
 *
 * With --json, anywhere on the command line, stdout gets exactly one line: an RFC 8259 object with
 * "schema", "version", "command", "ok" and, when that is false, "error"; stderr stays empty.
 * Without it results are text on stdout and errors "acuens-image: ..." on stderr. Exit codes: 0 done,
 * 1 a file, its data or a limit, 2 the command line. After "--" every argument is a path.
 *
 * Windows: UTF-8 arguments through wmain, UTF-8 output, LF line ends. No printf anywhere.
 */
#include "aim_internal.h"

#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

/* ------------------------------------------------------------------ the command line */

enum { C_INSPECT, C_CONVERT, C_RESIZE, C_COMPRESS, C_CROP, C_ROTATE, C_STRIP, C_HASH, C_SELFTEST, C_BENCH, NCMD };
static const char CMDS[NCMD][12] = {"inspect", "convert", "resize", "compress", "crop", "rotate", "strip", "hash", "--selftest", "--bench"};

static const char FMTS[10][5] = {"auto", "jpeg", "png", "webp", "qoi", "bmp", "ico", "ppm", "pgm", "pam"}; /* as AIMG_FMT_ */
static const char SUBS[3][4] = {"420", "422", "444"};
static const char MODES[3][6] = {"exact", "fit", "cover"};
static const char FILTERS[6][9] = {"lanczos3", "mitchell", "catmull", "box", "bilinear", "nearest"};
static const char DEGREES[4][4] = {"0", "90", "180", "270"};
static const char FLIPS[3][3] = {"h", "v", "hv"};
static const struct {
    const char *names;
    int row, count;
} WORDS[6] = {{FMTS[0], 5, 10}, {SUBS[0], 4, 3}, {MODES[0], 6, 3}, {FILTERS[0], 9, 6}, {DEGREES[0], 4, 4}, {FLIPS[0], 3, 3}};

enum { O_OUT, O_FORMAT, O_QUALITY, O_LEVEL, O_LOSSLESS, O_PROGRESSIVE, O_SUBSAMPLE, O_COLORS, O_NODITHER, O_ORIENT, O_STRIP, O_KEEPICC, O_SIZES,
       O_WIDTH, O_HEIGHT, O_MODE, O_FILTER, O_SRGB, O_X, O_Y, O_CW, O_CH, O_DEG, O_FLIP, O_JSON, NOPT };
enum { V_NONE, V_TEXT, V_NUMBER, V_WORD }; /* V_WORD + i: of WORDS[i] */
#define ON(c) (1u << (c))
#define MAKES (ON(C_CONVERT) | ON(C_RESIZE) | ON(C_COMPRESS) | ON(C_CROP) | ON(C_ROTATE)) /* commands that encode a picture */
static const struct {
    char name[14], brief[3];
    uint8_t value;
    uint16_t cmds;
    uint32_t lo, hi;
} OPTS[NOPT] = {
    {"--output", "-o", V_TEXT, MAKES | ON(C_STRIP), 0, 0},
    {"--format", "-f", V_WORD, MAKES, 0, 0},
    {"--quality", "-q", V_NUMBER, MAKES, 1, 100},
    {"--level", "", V_NUMBER, MAKES, 0, 9},
    {"--lossless", "", V_NONE, MAKES, 0, 0},
    {"--progressive", "", V_NONE, MAKES, 0, 0},
    {"--subsample", "", V_WORD + 1, MAKES, 0, 0},
    {"--colors", "", V_NUMBER, MAKES, 2, 256},
    {"--no-dither", "", V_NONE, MAKES, 0, 0},
    {"--auto-orient", "", V_NONE, MAKES, 0, 0},
    {"--strip", "", V_NONE, MAKES, 0, 0},
    {"--keep-icc", "", V_NONE, MAKES | ON(C_STRIP), 0, 0},
    {"--sizes", "", V_TEXT, ON(C_CONVERT), 0, 0},
    {"--width", "-w", V_NUMBER, ON(C_RESIZE), 1, 32768},
    {"--height", "-h", V_NUMBER, ON(C_RESIZE), 1, 32768},
    {"--mode", "", V_WORD + 2, ON(C_RESIZE), 0, 0},
    {"--filter", "", V_WORD + 3, ON(C_RESIZE), 0, 0},
    {"--srgb-space", "", V_NONE, ON(C_RESIZE), 0, 0},
    {"--x", "", V_NUMBER, ON(C_CROP), 0, 32767},
    {"--y", "", V_NUMBER, ON(C_CROP), 0, 32767},
    {"--w", "", V_NUMBER, ON(C_CROP), 1, 32768},
    {"--h", "", V_NUMBER, ON(C_CROP), 1, 32768},
    {"--deg", "", V_WORD + 4, ON(C_ROTATE), 0, 0},
    {"--flip", "", V_WORD + 5, ON(C_ROTATE), 0, 0},
    {"--json", "", V_NONE, 0xffff, 0, 0},
};

typedef struct cli {
    int cmd, json, npath;
    uint32_t given; /* bit per option */
    const char *text[NOPT];
    uint32_t num[NOPT];
    uint16_t sizes[256];
    uint32_t nsizes;
    const char **path;
    aim_buf out, err; /* out.rc: some of it did not fit into memory */
} cli;

static int has(const cli *c, int o) { return c->given >> o & 1; }

/* ------------------------------------------------------------------ output */

static void put(aim_buf *b, const char *s) { aim_put(b, s, strlen(s)); }
static void out(cli *c, const char *s) { put(&c->out, s); }
static void out_num(cli *c, uint64_t v) {
    char s[24];
    size_t n = 0;
    do s[sizeof s - ++n] = (char)('0' + v % 10);
    while (v /= 10);
    aim_put(&c->out, s + sizeof s - n, n);
}
static void out_tenths(cli *c, int64_t v) { /* v / 10 with one decimal */
    if (v < 0) out(c, "-"), v = -v;
    out_num(c, (uint64_t)v / 10);
    out(c, ".");
    out_num(c, (uint64_t)v % 10);
}
static void out_hex(cli *c, const uint8_t *p, size_t n) {
    size_t i;
    for (i = 0; i < 2 * n; i++) aim_put8(&c->out, (unsigned)"0123456789abcdef"[p[i >> 1] >> (i & 1 ? 0 : 4) & 15]);
}
static void out_hash(cli *c, uint64_t v) {
    uint8_t b[8];
    int i;
    for (i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (56 - 8 * i));
    if (c->json) out(c, "\"");
    out_hex(c, b, 8);
    if (c->json) out(c, "\"");
}

/* bytes of the UTF-8 character at s, 0 for something else */
static size_t utf8(const uint8_t *s, size_t n) {
    const unsigned b = s[0];
    const size_t k = b < 0x80 ? 1 : b < 0xc2 ? 0 : b < 0xe0 ? 2 : b < 0xf0 ? 3 : b < 0xf5 ? 4 : 0;
    size_t i;
    if (k > n) return 0;
    for (i = 1; i < k; i++)
        if ((s[i] & 0xc0) != 0x80) return 0;
    if (k > 2 && ((b == 0xe0 && s[1] < 0xa0) || (b == 0xed && s[1] > 0x9f) || (b == 0xf0 && s[1] < 0x90) || (b == 0xf4 && s[1] > 0x8f))) return 0;
    return k;
}
/* text that may be anything: in JSON quoted, on a terminal without control characters */
static void out_text(cli *c, const char *text) {
    const uint8_t *s = (const uint8_t *)text;
    size_t n = strlen(text), k;
    if (c->json) out(c, "\"");
    for (; n; s += k, n -= k) {
        if (!(k = utf8(s, n))) {
            out(c, "\xef\xbf\xbd");
            k = 1;
        } else if (*s < 0x20 || *s == 0x7f) {
            out(c, c->json ? "\\u00" : "?");
            if (c->json) out_hex(c, s, 1);
        } else {
            if (c->json && (*s == '"' || *s == '\\')) out(c, "\\");
            aim_put(&c->out, s, k);
        }
    }
    if (c->json) out(c, "\"");
}

/* ,"key": in JSON; two spaces, the name and room otherwise, for the lines of inspect and hash */
static void key(cli *c, const char *k) {
    if (c->json) {
        out(c, ",\"");
        out(c, k);
        out(c, "\":");
    } else {
        size_t n = strlen(k);
        out(c, "  ");
        out(c, k);
        for (; n < 16; n++) out(c, " ");
    }
}
static void end(cli *c) { /* of a value */
    if (!c->json) out(c, "\n");
}
static void key_num(cli *c, const char *k, uint64_t v) {
    key(c, k);
    out_num(c, v);
    end(c);
}
static void key_text(cli *c, const char *k, const char *v) {
    key(c, k);
    out_text(c, v);
    end(c);
}
static void key_bool(cli *c, const char *k, int v) {
    key(c, k);
    out(c, v ? c->json ? "true" : "yes" : c->json ? "false" : "no");
    end(c);
}

static void head(cli *c, int ok) {
    const char *const name = c->cmd < NCMD ? CMDS[c->cmd] : "";
    out(c, "{\"schema\":\"" AIMG_SCHEMA "\",\"version\":\"" AIMG_VERSION "\",\"command\":\"");
    out(c, *name == '-' ? name + 2 : name);
    out(c, ok ? "\",\"ok\":true" : "\",\"ok\":false");
}

/* "what 'path': why" for the user */
static int fail(cli *c, const char *what, const char *path, int rc) {
    c->err.n = 0;
    put(&c->err, what);
    if (path) {
        put(&c->err, " '");
        put(&c->err, path);
        put(&c->err, "'");
    }
    if (rc) {
        put(&c->err, ": ");
        put(&c->err, aimg_strerror(rc));
    }
    return 1;
}
static int usage_error(cli *c, const char *what, const char *arg) {
    fail(c, what, arg, 0);
    return 2;
}

/* ------------------------------------------------------------------ arguments */

static const char HELP[] =
    "acuens-image " AIMG_VERSION " - picture files: look, convert, resize, compress, strip metadata, hash\n"
    "\n"
    "  acuens-image inspect INPUT\n"
    "  acuens-image convert INPUT -o OUT [--sizes 16,32,48,256 (icons)] [OPTIONS]\n"
    "  acuens-image resize INPUT -o OUT [-w W] [-h H] [--mode fit|cover|exact] [--srgb-space]\n"
    "               [--filter lanczos3|mitchell|catmull|box|bilinear|nearest] [OPTIONS]\n"
    "  acuens-image compress INPUT -o OUT [OPTIONS]   a smaller file: PNG with 256 colors, JPEG and WebP with quality 80\n"
    "  acuens-image crop INPUT -o OUT --x X --y Y --w W --h H [OPTIONS]\n"
    "  acuens-image rotate INPUT -o OUT [--deg 0|90|180|270] [--flip h|v|hv] [OPTIONS]\n"
    "  acuens-image strip INPUT -o OUT [--keep-icc]   without EXIF, GPS, XMP, comments; the same pixels\n"
    "  acuens-image hash INPUT [INPUT2]               pHash, dHash, BLAKE3; the distance of two pictures\n"
    "  acuens-image --selftest | --bench | --version | --help\n"
    "\n"
    "OPTIONS\n"
    "  -f, --format auto|jpeg|png|webp|qoi|bmp|ico|ppm|pgm|pam   auto (default): by the extension of OUT\n"
    "  -q, --quality 1..100   JPEG (85) and lossy WebP (80)\n"
    "  --lossless             WebP\n"
    "  --progressive, --subsample 420|422|444   JPEG (420)\n"
    "  --level 0..9, --colors 2..256, --no-dither   PNG (6; a palette of so many colors)\n"
    "  --auto-orient          turn the picture the way its EXIF orientation says\n"
    "  --strip, --keep-icc    no metadata in OUT; but the ICC profile\n"
    "\n"
    "Reads JPEG, PNG, WebP, QOI, BMP, ICO, CUR, PPM, PGM, PAM. OUT appears when it is complete, never in part.\n"
    "All but --version and --help take --json (one JSON object on stdout, errors too). After -- every\n"
    "argument is a path. Exit codes: 0 done, 1 file, data or limit error, 2 command line error.\n";

static int same(const char *a, const char *b) { return !strcmp(a, b); }

static int ends(const char *s, const char *tail) { /* case does not matter */
    const size_t n = strlen(s), k = strlen(tail);
    size_t i;
    if (n <= k) return 0;
    for (i = 0; i < k; i++) {
        const char ch = s[n - k + i];
        if ((ch >= 'A' && ch <= 'Z' ? ch + 32 : ch) != tail[i]) return 0;
    }
    return 1;
}
static int format_of_name(const char *s) {
    static const struct {
        char ext[7], format;
    } T[] = {{".jpg", AIMG_FMT_JPEG}, {".jpeg", AIMG_FMT_JPEG}, {".jpe", AIMG_FMT_JPEG}, {".jfif", AIMG_FMT_JPEG}, {".png", AIMG_FMT_PNG}, {".webp", AIMG_FMT_WEBP},
             {".qoi", AIMG_FMT_QOI}, {".bmp", AIMG_FMT_BMP}, {".dib", AIMG_FMT_BMP}, {".ico", AIMG_FMT_ICO}, {".ppm", AIMG_FMT_PPM}, {".pgm", AIMG_FMT_PGM},
             {".pam", AIMG_FMT_PAM}};
    size_t i;
    for (i = 0; i < sizeof T / sizeof *T; i++)
        if (ends(s, T[i].ext)) return T[i].format;
    return AIMG_FMT_UNKNOWN;
}

/* a number of digits only, up to max; its end, or NULL */
static const char *number(const char *p, uint32_t max, uint32_t *v) {
    uint64_t n = 0;
    const char *const s = p;
    for (; *p >= '0' && *p <= '9' && n <= max; p++) n = n * 10 + (uint32_t)(*p - '0');
    *v = (uint32_t)n;
    return p == s || n > max ? NULL : p;
}

/* options that belong together, once all are known; fmt: the output's format */
static int check(cli *c, int fmt) {
    static const struct {
        uint8_t option, format;
        const char *text;
    } NEEDS[] = {{O_LOSSLESS, AIMG_FMT_WEBP, "--lossless needs webp"}, {O_PROGRESSIVE, AIMG_FMT_JPEG, "--progressive needs jpeg"},
                 {O_SUBSAMPLE, AIMG_FMT_JPEG, "--subsample needs jpeg"}, {O_COLORS, AIMG_FMT_PNG, "--colors needs png"},
                 {O_SIZES, AIMG_FMT_ICO, "--sizes needs ico"}};
    size_t i;
    for (i = 0; i < sizeof NEEDS / sizeof *NEEDS; i++)
        if (has(c, NEEDS[i].option) && fmt != NEEDS[i].format) return usage_error(c, NEEDS[i].text, NULL);
    if (has(c, O_SIZES)) {
        const char *p = c->text[O_SIZES];
        for (;; p++) {
            uint32_t v, k;
            p = number(p, 256, &v);
            for (k = 0; p && k < c->nsizes; k++)
                if (c->sizes[k] == v) p = NULL;
            if (!p || !v || (*p && *p != ',')) return usage_error(c, "bad --sizes (1 to 256, each once, with commas):", c->text[O_SIZES]);
            c->sizes[c->nsizes++] = (uint16_t)v;
            if (!*p) break;
        }
    }
    return 0;
}

static int option(const char *s) { /* its place in OPTS, or NOPT */
    int o;
    for (o = 0; o < NOPT && !same(OPTS[o].name, s) && (!OPTS[o].brief[0] || !same(OPTS[o].brief, s)); o++) {
    }
    return o;
}
/* --json is somewhere, and not as the value of an option or as a path behind -- */
static int wants_json(int argc, char **argv) {
    int i, o;
    for (i = 1; i < argc && !same(argv[i], "--"); i++) {
        if ((o = option(argv[i])) == O_JSON) return 1;
        if (o < NOPT && OPTS[o].value != V_NONE) i++;
    }
    return 0;
}

static int parse(cli *c, int argc, char **argv) {
    int i, k, paths = 0;
    c->cmd = NCMD;
    c->json = wants_json(argc, argv);
    for (i = 1; i < argc; i++) {
        const char *const s = argv[i], *v;
        int o;
        if (c->cmd == NCMD && !paths && !same(s, "--json")) {
            for (k = 0; k < NCMD && !same(CMDS[k], s); k++) {
            }
            if ((c->cmd = k) == NCMD) return usage_error(c, s[0] == '-' ? "unknown option" : "unknown command", s);
            continue;
        }
        if (paths || s[0] != '-') {
            c->path[c->npath++] = s;
            continue;
        }
        if (same(s, "--")) {
            paths = 1;
            continue;
        }
        o = option(s);
        if (o == NOPT || (c->cmd < NCMD && !(OPTS[o].cmds >> c->cmd & 1))) return usage_error(c, "unknown option", s);
        if (has(c, o)) return usage_error(c, "option given twice:", s);
        c->given |= 1u << o;
        if (OPTS[o].value == V_NONE) continue;
        v = i + 1 < argc ? argv[++i] : NULL;
        if (!v || !*v || same(v, "-")) return usage_error(c, "missing value after", s);
        c->text[o] = v;
        if (OPTS[o].value == V_NUMBER) {
            const char *const p = number(v, OPTS[o].hi, &c->num[o]);
            if (!p || *p || c->num[o] < OPTS[o].lo) return usage_error(c, "bad number", v);
        } else if (OPTS[o].value >= V_WORD) {
            const int w = OPTS[o].value - V_WORD;
            for (k = 0; k < WORDS[w].count && !same(WORDS[w].names + k * WORDS[w].row, v); k++) {
            }
            if (k == WORDS[w].count) return usage_error(c, "unknown value", v);
            c->num[o] = (uint32_t)k;
        }
    }
    if (c->cmd == NCMD) return usage_error(c, "no command (see --help)", NULL);
    if (c->cmd < C_SELFTEST && !c->npath) return usage_error(c, "no input given", NULL);
    k = c->cmd >= C_SELFTEST ? 0 : c->cmd == C_HASH ? 2 : 1;
    if (c->npath > k) return usage_error(c, "unexpected argument", c->path[k]);
    for (i = 0; i < c->npath; i++)
        if (!*c->path[i]) return usage_error(c, "an empty path", NULL);
    if ((OPTS[O_OUT].cmds >> c->cmd & 1) && !has(c, O_OUT)) return usage_error(c, "-o is missing", NULL);
    if (c->cmd == C_RESIZE && !has(c, O_WIDTH) && !has(c, O_HEIGHT)) return usage_error(c, "-w or -h is missing", NULL);
    if (c->cmd == C_RESIZE && has(c, O_MODE) && c->num[O_MODE] == AIMG_FIT_COVER && !(has(c, O_WIDTH) && has(c, O_HEIGHT)))
        return usage_error(c, "--mode cover needs -w and -h", NULL);
    for (i = O_X; c->cmd == C_CROP && i <= O_CH; i++)
        if (!has(c, i)) return usage_error(c, "option missing:", OPTS[i].name);
    if (c->cmd == C_ROTATE && !has(c, O_DEG) && !has(c, O_FLIP) && !has(c, O_ORIENT)) return usage_error(c, "--deg, --flip or --auto-orient is missing", NULL);
    return 0;
}

/* ------------------------------------------------------------------ commands */

typedef struct file {
    uint8_t *p;
    size_t n;
    aimg_info info;
} file;

static int load(cli *c, const char *path, file *f) {
    int rc = aimg_read_file(path, 0, &f->p, &f->n);
    if (rc) return fail(c, "cannot read", path, rc);
    if ((rc = aimg_inspect(f->p, f->n, &f->info)) != 0) return fail(c, "cannot read the picture", path, rc);
    return 0;
}

static int cmd_inspect(cli *c) {
    static const char *const SPACE[] = {"unknown", "gray", "rgb", "ycbcr", "cmyk", "ycck", "indexed"};
    file f;
    const aimg_info *const i = &f.info;
    uint8_t h[32];
    int code, k, n = 0;
    memset(&f, 0, sizeof f);
    if (!(code = load(c, c->path[0], &f))) {
        const int risk[6] = {i->has_gps, i->camera_make[0] || i->camera_model[0], i->datetime[0] != 0, i->has_exif, i->has_xmp, i->has_text};
        static const char *const NAME[6] = {"gps", "camera", "datetime", "exif", "xmp", "text"};
        apack_blake3(f.p, f.n, h);
        if (c->json) head(c, 1), key(c, "input");
        out_text(c, c->path[0]);
        end(c);
        key_num(c, "bytes", f.n);
        key_text(c, "format", aimg_format_name(i->format));
        key_num(c, "width", i->width);
        key_num(c, "height", i->height);
        key_num(c, "channels", (uint64_t)i->channels);
        key_num(c, "bit_depth", (uint64_t)i->bit_depth);
        key_text(c, "colorspace", SPACE[i->colorspace]);
        key_bool(c, "has_alpha", i->has_alpha);
        key_bool(c, "progressive", i->progressive);
        key_bool(c, "animated", i->animated);
        key_num(c, "frame_count", i->frame_count);
        key_num(c, "orientation", (uint64_t)i->orientation);
        key_num(c, "dpi_x", i->dpi_x);
        key_num(c, "dpi_y", i->dpi_y);
        key_bool(c, "has_exif", i->has_exif);
        key_bool(c, "has_gps", i->has_gps);
        key_bool(c, "has_icc", i->has_icc);
        key_bool(c, "has_xmp", i->has_xmp);
        key_bool(c, "has_text", i->has_text);
        key_num(c, "icc_offset", i->icc_offset);
        key_num(c, "icc_size", i->icc_size);
        key_text(c, "camera_make", i->camera_make);
        key_text(c, "camera_model", i->camera_model);
        key_text(c, "datetime", i->datetime);
        key(c, "risks"); /* what `strip` would take away */
        if (c->json) out(c, "[");
        for (k = 0; k < 6; k++)
            if (risk[k]) {
                if (n++) out(c, c->json ? "," : " ");
                out_text(c, NAME[k]);
            }
        out(c, c->json ? "]" : n ? "" : "none");
        end(c);
        key(c, "blake3");
        if (c->json) out(c, "\"");
        out_hex(c, h, 32);
        out(c, c->json ? "\"}\n" : "\n");
    }
    aim_free(f.p);
    return code;
}

/* the answer of every command that writes a picture; then the file gets its name */
static int finish(cli *c, const file *f, int format, uint32_t w, uint32_t h, const uint8_t *p, size_t n, int flags, int kept) {
    const char *const path = c->text[O_OUT];
    const int64_t saved = ((int64_t)f->n - (int64_t)n) * 1000 / (int64_t)f->n;
    int rc;
    if (c->json) {
        head(c, 1);
        key_text(c, "input", c->path[0]);
        key_text(c, "output", path);
        key_text(c, "input_format", aimg_format_name(f->info.format));
        key_text(c, "format", aimg_format_name(format));
        key_num(c, "width", w);
        key_num(c, "height", h);
        key_num(c, "orientation", (uint64_t)f->info.orientation);
        key_num(c, "input_bytes", f->n);
        key_num(c, "output_bytes", n);
        key(c, "saved_percent");
        out_tenths(c, saved);
        if (flags & AIMG_IMG_TRUNCATED) key_bool(c, "truncated", 1);
        if (c->cmd == C_COMPRESS) key_bool(c, "kept_original", kept);
        if (c->cmd == C_STRIP) {
            key_bool(c, "had_exif", f->info.has_exif);
            key_bool(c, "had_gps", f->info.has_gps);
            key_bool(c, "had_xmp", f->info.has_xmp);
            key_bool(c, "had_text", f->info.has_text);
            key_bool(c, "had_icc", f->info.has_icc);
        }
        if (c->nsizes) {
            uint32_t i;
            key(c, "sizes");
            for (i = 0; i < c->nsizes; i++) out(c, i ? "," : "["), out_num(c, c->sizes[i]);
            out(c, "]");
        }
        out(c, "}\n");
    } else {
        out_text(c, c->path[0]);
        out(c, " -> ");
        out_text(c, path);
        out(c, ": ");
        out(c, aimg_format_name(format));
        out(c, " ");
        out_num(c, w);
        out(c, "x");
        out_num(c, h);
        out(c, ", ");
        out_num(c, f->n);
        out(c, " -> ");
        out_num(c, n);
        out(c, " bytes, ");
        out_tenths(c, saved);
        out(c, "% saved");
        if (flags & AIMG_IMG_TRUNCATED) out(c, "; the input ends early, the rest is filled in");
        if (kept) out(c, "; nothing smaller found, the picture is as it was");
        if (c->cmd == C_STRIP && f->info.orientation != 1) out(c, "; it had an EXIF orientation, viewers may show it turned now");
        out(c, "\n");
    }
    /* composed: exit code 1 always means that an old file is still there */
    rc = c->out.rc ? c->out.rc : aimg_write_file(path, p, n);
    return rc ? fail(c, "cannot write", path, rc) : 0;
}

/* the profile fits what will be encoded: one for gray, or for RGB */
static int icc_fits(const uint8_t *icc, size_t n, int gray) { return n >= 128 && !memcmp(icc + 16, gray ? "GRAY" : "RGB ", 4); }

/* convert, resize, compress, crop, rotate */
static int cmd_make(cli *c) {
    file f;
    aimg_image a, b;
    aimg_enc_opts o;
    aimg_dec_opts d;
    uint8_t *icc = NULL, *exif = NULL, *made = NULL, *kept = NULL;
    size_t icc_n = 0, exif_n = 0, n = 0, kept_n = 0;
    const char *what = "cannot decode";
    int fmt = (int)c->num[O_FORMAT], rc = AIMG_OK, code, step = 0, keep = 0;
    memset(&f, 0, sizeof f);
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    memset(&d, 0, sizeof d);
    if (!fmt) fmt = format_of_name(c->text[O_OUT]);
    if (!fmt && c->cmd != C_COMPRESS) return usage_error(c, "cannot tell the format of", c->text[O_OUT]);
    if (fmt && (code = check(c, fmt)) != 0) return code;
    if ((code = load(c, c->path[0], &f)) != 0) goto done;
    if (!fmt) { /* compress: the format it has */
        fmt = f.info.format;
        if ((code = fmt <= AIMG_FMT_WEBP ? check(c, fmt) : usage_error(c, "cannot tell the format of", c->text[O_OUT])) != 0) goto done;
    }
    if (c->cmd == C_COMPRESS && fmt > AIMG_FMT_WEBP) {
        code = usage_error(c, "compress makes jpeg, png or webp, not", aimg_format_name(fmt));
        goto done;
    }
    d.flags = has(c, O_ORIENT) ? AIMG_DEC_AUTO_ORIENT : 0;
    if ((rc = aimg_decode(f.p, f.n, &d, &a)) != 0) goto done;
    what = "cannot work on";
    if (c->cmd == C_RESIZE) {
        const int both = has(c, O_WIDTH) && has(c, O_HEIGHT);
        rc = aimg_resize(&a, c->num[O_WIDTH], c->num[O_HEIGHT], both ? has(c, O_MODE) ? (int)c->num[O_MODE] : AIMG_FIT_INSIDE : AIMG_FIT_EXACT,
                         (int)c->num[O_FILTER], has(c, O_SRGB) ? AIMG_RESIZE_SRGB : AIMG_RESIZE_LINEAR, &b);
        step = 1;
    } else if (c->cmd == C_CROP) {
        if ((uint64_t)c->num[O_X] + c->num[O_CW] > a.w || (uint64_t)c->num[O_Y] + c->num[O_CH] > a.h) {
            code = fail(c, "the crop reaches outside of", c->path[0], 0);
            goto done;
        }
        rc = aimg_crop(&a, c->num[O_X], c->num[O_Y], c->num[O_CW], c->num[O_CH], &b);
        step = 1;
    } else if (c->cmd == C_ROTATE) {
        rc = aimg_rotate(&a, 90 * (int)c->num[O_DEG], &b);
        if (!rc && has(c, O_FLIP)) {
            aimg_image_free(&a);
            a = b;
            memset(&b, 0, sizeof b);
            rc = aimg_flip(&a, c->num[O_FLIP] != 1, c->num[O_FLIP] != 0, &b);
        }
        step = 1;
    }
    if (rc) goto done;
    if (step) {
        b.flags |= a.flags;
        aimg_image_free(&a);
        a = b;
        memset(&b, 0, sizeof b);
    }
    /* metadata goes along unless it is to be stripped */
    if (!has(c, O_STRIP) || has(c, O_KEEPICC)) {
        const int bad = aimg_metadata(f.p, f.n, AIMG_META_ICC, &icc, &icc_n);
        if (bad == AIMG_ERR_NOMEM) rc = bad; /* a damaged profile is left out */
        else if (icc && !icc_fits(icc, icc_n, a.pixfmt <= AIMG_PIX_GRAYA8)) icc_n = 0;
    }
    if (!rc && !has(c, O_STRIP)) {
        const int bad = aimg_metadata(f.p, f.n, AIMG_META_EXIF, &exif, &exif_n);
        if (bad == AIMG_ERR_NOMEM) rc = bad;
        else if (exif) aim_exif_adapt(exif, exif_n, has(c, O_ORIENT));
    }
    if (rc) goto done;
    what = "cannot encode";
    aimg_enc_opts_init(&o, fmt);
    if (c->cmd == C_COMPRESS) o.quality = 80, o.level = 9, o.colors = fmt == AIMG_FMT_PNG ? 256 : 0;
    if (has(c, O_QUALITY)) o.quality = (int)c->num[O_QUALITY];
    if (has(c, O_LEVEL)) o.level = (int)c->num[O_LEVEL];
    if (has(c, O_COLORS)) o.colors = (int)c->num[O_COLORS];
    o.lossless = has(c, O_LOSSLESS);
    o.progressive = has(c, O_PROGRESSIVE);
    o.subsample = (int)c->num[O_SUBSAMPLE];
    o.dither = !has(c, O_NODITHER);
    o.icc = icc, o.icc_size = icc_n;
    o.exif = exif, o.exif_size = exif_n;
    o.dpi_x = f.info.dpi_x, o.dpi_y = f.info.dpi_y;
    rc = fmt == AIMG_FMT_ICO && c->nsizes ? aimg_encode_ico(&a, c->sizes, c->nsizes, &made, &n) : aimg_encode(&a, &o, &made, &n);
    if (rc) goto done;
    if (c->cmd == C_COMPRESS && fmt == f.info.format && !(a.flags & AIMG_IMG_TRUNCATED) && (!has(c, O_ORIENT) || f.info.orientation == 1)) {
        /* the file as it was, when that is not larger */
        kept_n = f.n;
        if (has(c, O_STRIP)) rc = aimg_strip_metadata(f.p, f.n, has(c, O_KEEPICC) ? AIMG_STRIP_KEEP_ICC : 0, &kept, &kept_n);
        if (rc == AIMG_ERR_NOMEM) goto done;
        keep = !rc && kept_n <= n;
        rc = AIMG_OK;
    }
    if (keep) code = finish(c, &f, fmt, f.info.width, f.info.height, kept ? kept : f.p, kept_n, 0, 1);
    else code = finish(c, &f, fmt, a.w, a.h, made, n, (int)a.flags, 0);
done:
    if (!code && rc) code = fail(c, what, c->path[0], rc);
    aim_free(kept);
    aim_free(made);
    aim_free(icc);
    aim_free(exif);
    aimg_image_free(&a);
    aimg_image_free(&b);
    aim_free(f.p);
    return code;
}

static int cmd_strip(cli *c) {
    file f;
    uint8_t *p = NULL;
    size_t n;
    int code, rc;
    memset(&f, 0, sizeof f);
    if (!(code = load(c, c->path[0], &f))) {
        rc = aimg_strip_metadata(f.p, f.n, has(c, O_KEEPICC) ? AIMG_STRIP_KEEP_ICC : 0, &p, &n);
        code = rc ? fail(c, "cannot strip", c->path[0], rc) : finish(c, &f, f.info.format, f.info.width, f.info.height, p, n, 0, 0);
    }
    aim_free(p);
    aim_free(f.p);
    return code;
}

static int cmd_hash(cli *c) {
    uint64_t ph[2], dh[2];
    int i, code = 0;
    if (c->json) head(c, 1);
    for (i = 0; !code && i < c->npath; i++) {
        file f;
        aimg_image a;
        uint8_t h[32];
        int rc;
        memset(&f, 0, sizeof f);
        if (!(code = load(c, c->path[i], &f))) {
            if (!(rc = aimg_decode(f.p, f.n, NULL, &a))) {
                rc = aimg_phash(&a, &ph[i]);
                if (!rc) rc = aimg_dhash(&a, &dh[i]);
                aimg_image_free(&a);
            }
            if (rc) code = fail(c, "cannot decode", c->path[i], rc);
        }
        if (!code) {
            apack_blake3(f.p, f.n, h);
            if (c->json) out(c, i ? ",\"second\":{\"input\":" : ",\"input\":");
            out_text(c, c->path[i]);
            end(c);
            key(c, "phash"), out_hash(c, ph[i]), end(c);
            key(c, "dhash"), out_hash(c, dh[i]), end(c);
            key(c, "blake3");
            if (c->json) out(c, "\"");
            out_hex(c, h, 32);
            if (c->json) out(c, i ? "\"}" : "\"");
            end(c);
        }
        aim_free(f.p);
    }
    if (!code && i == 2) {
        key_num(c, "phash_distance", (uint64_t)aimg_hamming64(ph[0], ph[1]));
        key_num(c, "dhash_distance", (uint64_t)aimg_hamming64(dh[0], dh[1]));
    }
    if (c->json) out(c, "}\n");
    return code;
}

static int cmd_selftest(cli *c) {
    char t[2048];
    const int rc = aimg_selftest(t, sizeof t);
    if (rc) return fail(c, "the self-test failed:\n", NULL, 0), put(&c->err, t), 1;
    if (c->json) head(c, 1), out(c, "}\n");
    else out(c, t);
    return 0;
}

/* ------------------------------------------------------------------ speed */

enum { SIDE = 1024 };
typedef struct bench {
    aimg_image photo, back;
    uint8_t *z;
    size_t zn;
} bench;

/* something like a photograph with a caption: slopes, waves, a little grain, and flat parts */
static void bench_picture(aimg_image *m) {
    uint32_t x, y, seed = 1;
    for (y = 0; y < m->h; y++) {
        uint8_t *d = m->pixels + y * m->stride;
        for (x = 0; x < m->w; x++, d += 3) {
            const int wx = aim_abs((int)((x + y / 3) & 255) - 128), wy = aim_abs((int)((y + x / 5) & 127) - 64);
            int grain;
            seed = seed * 1664525u + 1013904223u;
            grain = (int)(seed >> 29) - 4;
            if (y > 768) grain = (x >> 3 ^ y >> 3) % 7 ? 0 : 90;
            if (y > 768) d[0] = (uint8_t)(230 - grain), d[1] = (uint8_t)(232 - grain), d[2] = (uint8_t)(235 - grain);
            else d[0] = (uint8_t)(60 + wx + (int)(y >> 4) + grain), d[1] = (uint8_t)(50 + wx / 2 + wy + grain), d[2] = (uint8_t)(180 - wy - (int)(x >> 4) + grain);
        }
    }
}

static int bench_encode(bench *b, int format, int lossless) {
    aimg_enc_opts o;
    aimg_enc_opts_init(&o, format);
    o.lossless = lossless;
    aim_free(b->z);
    b->z = NULL;
    return aimg_encode(&b->photo, &o, &b->z, &b->zn);
}
static int bench_decode(bench *b) {
    aimg_image_free(&b->back);
    return aimg_decode(b->z, b->zn, NULL, &b->back);
}

static int cmd_bench(cli *c) {
    /* in this order: a decoder reads what the encoder before it made. least: the MP/s asked for, 0: just to know */
    static const struct {
        char name[16];
        int8_t format, lossless; /* format 0: decode, -1: resize */
        uint8_t least;
    } T[] = {{"jpeg-encode", AIMG_FMT_JPEG, 0, 15}, {"jpeg-decode", 0, 0, 25}, {"png-encode-6", AIMG_FMT_PNG, 0, 6}, {"png-decode", 0, 0, 30},
             {"webp-ll-encode", AIMG_FMT_WEBP, 1, 0}, {"webp-ll-decode", 0, 0, 30}, {"webp-encode", AIMG_FMT_WEBP, 0, 0}, {"webp-decode", 0, 0, 0},
             {"qoi-encode", AIMG_FMT_QOI, 0, 150}, {"qoi-decode", 0, 0, 150}, {"lanczos3-half", -1, 0, 15}};
    bench b;
    size_t i;
    int rc, good = 1;
    memset(&b, 0, sizeof b);
    if ((rc = aimg_image_new(&b.photo, SIDE, SIDE, AIMG_PIX_RGB8)) == 0) bench_picture(&b.photo);
    if (c->json) head(c, 1), out(c, ",\"results\":[");
    for (i = 0; !rc && i < sizeof T / sizeof *T; i++) {
        uint64_t best = UINT64_MAX, sum = 0, rate;
        int runs;
        for (runs = 0; !rc && (runs < 3 || (sum < 300000000 && runs < 60)); runs++) { /* the best of a few: others use this CPU too */
            uint64_t t = aim_clock_ns();
            if (T[i].format > 0) {
                rc = bench_encode(&b, T[i].format, T[i].lossless);
            } else if (!T[i].format) {
                rc = bench_decode(&b);
            } else {
                aimg_image_free(&b.back);
                rc = aimg_resize(&b.photo, SIDE / 2, SIDE / 2, AIMG_FIT_EXACT, AIMG_FILTER_LANCZOS3, 0, &b.back);
            }
            t = aim_clock_ns() - t;
            if (t < best) best = t;
            sum += t;
        }
        if (rc) break;
        rate = (uint64_t)SIDE * SIDE * 10000 / (best ? best : 1); /* tenths of 10^6 pixels a second */
        good &= rate >= 10u * T[i].least;
        if (c->json) {
            out(c, i ? ",{\"name\":" : "{\"name\":");
            out_text(c, T[i].name);
            out(c, ",\"mp_per_s\":");
            out_tenths(c, (int64_t)rate);
            key_num(c, "gate", T[i].least);
            if (T[i].format > 0) key_num(c, "bytes", b.zn);
            out(c, "}");
        } else {
            out(c, T[i].name);
            out(c, &"                "[strlen(T[i].name)]);
            out(c, rate < 100 ? "   " : rate < 1000 ? "  " : rate < 10000 ? " " : "");
            out_tenths(c, (int64_t)rate);
            out(c, " MP/s");
            if (T[i].least) {
                out(c, "  (gate ");
                out_num(c, T[i].least);
                out(c, rate >= 10u * T[i].least ? ")" : ", MISSED)");
            }
            if (T[i].format > 0) out(c, "  to "), out_num(c, b.zn), out(c, " bytes");
            out(c, "\n");
        }
    }
    aim_free(b.z);
    aimg_image_free(&b.photo);
    aimg_image_free(&b.back);
    if (rc) return fail(c, "benchmark", NULL, rc);
    if (c->json) {
        out(c, "],\"gates_met\":");
        out(c, good ? "true}\n" : "false}\n");
    } else {
        out(c, good ? "all gates met\n" : "a gate was MISSED\n");
    }
    return 0;
}

/* ------------------------------------------------------------------ main */

static int run_main(int argc, char **argv) {
    static int (*const RUN[NCMD])(cli *) = {cmd_inspect, cmd_make, cmd_make, cmd_make, cmd_make, cmd_make, cmd_strip, cmd_hash, cmd_selftest, cmd_bench};
    cli *c;
    int i, code;
    for (i = 1; i < argc && same(argv[i], "--json"); i++) {
    }
    if (i < argc && (same(argv[i], "--version") || same(argv[i], "-V"))) return fputs("acuens-image " AIMG_VERSION "\n", stdout) < 0 || fflush(stdout);
    if (i < argc && (same(argv[i], "--help") || same(argv[i], "-h"))) return fputs(HELP, stdout) < 0 || fflush(stdout);
    c = (cli *)aim_calloc(sizeof *c);
    if (c) c->path = (const char **)aim_array((uint64_t)argc + 1, sizeof *c->path, 0);
    if (!c || !c->path) {
        aim_free(c);
        if (wants_json(argc, argv)) fputs("{\"schema\":\"" AIMG_SCHEMA "\",\"version\":\"" AIMG_VERSION "\",\"command\":\"\",\"ok\":false,\"error\":\"out of memory\"}\n", stdout);
        else fputs("acuens-image: out of memory\n", stderr);
        fflush(stdout);
        return 1;
    }
    if (!(code = parse(c, argc, argv))) {
        code = RUN[c->cmd](c);
        if (!code && c->out.rc) code = fail(c, aimg_strerror(AIMG_ERR_NOMEM), NULL, 0);
    }
    if (code) {
        c->out.n = 0, c->out.rc = 0;
        aim_put8(&c->err, 0);
        if (c->json) head(c, 0), key(c, "error");
        else out(c, "acuens-image: ");
        out_text(c, c->err.rc ? aimg_strerror(AIMG_ERR_NOMEM) : (const char *)c->err.p);
        out(c, c->json ? "}\n" : "\n");
        if (c->out.rc) { /* not even room for that */
            static const char J[] = "{\"schema\":\"" AIMG_SCHEMA "\",\"version\":\"" AIMG_VERSION "\",\"command\":\"\",\"ok\":false,\"error\":\"out of memory\"}\n";
            fputs(c->json ? J : "acuens-image: out of memory\n", c->json ? stdout : stderr);
            c->out.n = 0;
        }
    }
    if (c->out.n && fwrite(c->out.p, 1, c->out.n, code && !c->json ? stderr : stdout) != c->out.n && !code) code = 1;
    if (fflush(stdout) && !code) code = 1;
    aim_free(c->path);
    aim_free(c->out.p);
    aim_free(c->err.p);
    aim_free(c);
    return code;
}

#if defined(AIM_CLI_NO_MAIN) /* test/cli_fault_test.c calls run_main itself */
#elif defined(_WIN32)
int wmain(int argc, wchar_t **wargv);
int wmain(int argc, wchar_t **wargv) {
    char **const argv = (char **)calloc((size_t)argc + 1, sizeof *argv);
    int i, code = 1;
    if (!argv) return 1;
    for (i = 0; i < argc; i++) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        if (n <= 0 || !(argv[i] = (char *)malloc((size_t)n))) goto done;
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL);
    }
    SetConsoleOutputCP(CP_UTF8);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    code = run_main(argc, argv);
done:
    for (i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return code;
}
#else
int main(int argc, char **argv) { return run_main(argc, argv); }
#endif
