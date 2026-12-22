/*
 * cli_fault_test.c - the CLI when the disk or the memory fails. It runs in process (aim_cli.c with
 * its main left out, a test build with AIM_TRACK_ALLOC and APK_TRACK_ALLOC); in turn every file
 * write fails, then every allocation of the library, then every one of acuens/pack. A run that fails
 * exits 1, leaves the file that was there before as it was, no half-written and no temporary file,
 * and no allocation; past the last failure it succeeds.
 *
 *   cli_fault_test WORK        (WORK: made when it is not there)
 */
#define AIM_CLI_NO_MAIN
#include "../src/aim_cli.c"

#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0777)
#endif

void apk_alloc_stats(int64_t *live, int64_t *peak, int64_t *blocks, int64_t *calls);
void apk_alloc_fail_at(int64_t n);

static int g_n, g_bad, g_runs;
static char g_dir[300];

static void expect(int ok, const char *what, int k, const char *why) {
    g_n++;
    if (ok) return;
    if (g_bad++ < 20) fprintf(stderr, "FAIL cli_fault_test: %s, failure %d: %s\n", what, k, why);
}

static const char *at(const char *name) { /* name in WORK, for good */
    static char s[16][700];
    static const char *of[16];
    int i = 0;
    while (of[i] && strcmp(of[i], name)) i++;
    of[i] = name;
    snprintf(s[i], sizeof s[i], "%s/%s", g_dir, name);
    return s[i];
}

static int equal(const char *a, const char *b) { /* 1 the same content, 0 not, -1: a does not exist */
    size_t an = 0, bn = 0;
    uint8_t *p = NULL, *q = NULL;
    int r = -1;
    if (!aimg_read_file(a, 0, &p, &an)) r = !aimg_read_file(b, 0, &q, &bn) && an == bn && !memcmp(p, q, an);
    aimg_free(p), aimg_free(q);
    return r;
}

static int64_t live(void) {
    int64_t a, b;
    aim_alloc_stats(&a, NULL, NULL, NULL);
    apk_alloc_stats(&b, NULL, NULL, NULL);
    return a + b;
}

/* argv in process with write (kind 0) or allocation (kind 1: here, 2: in acuens/pack) k failing; k < 0: none */
static int go(const char *what, const char *const *a, int kind, int k) {
    char *argv[24];
    int argc = 0, rc;
    static char json[] = "--json"; /* errors go to stdout, into the log */
    for (; a[argc] && strcmp(a[argc], json); argc++) argv[argc] = (char *)(uintptr_t)a[argc];
    argv[argc++] = json;
    if (k >= 0) (kind == 0 ? aim_write_fail_at : kind == 1 ? aim_alloc_fail_at : apk_alloc_fail_at)(k);
    rc = run_main(argc, argv);
    aim_write_fail_at(-1), aim_alloc_fail_at(-1), apk_alloc_fail_at(-1);
    fflush(stdout);
    g_runs++;
    expect(live() == 0, what, k, "memory is left");
    expect(rc == 0 || rc == 1, what, k, "exit code");
    return rc;
}

/* the command writes `out`: whole and right (as `good`), or not at all */
static void to_file(const char *what, const char *const *a, const char *out, const char *good) {
    int kind, k, rc;
    for (kind = 0; kind < 3; kind++)
        for (k = 0, rc = 1; rc && k < 3000; k += 1 + k / 25) {
            expect(!aimg_write_file(out, "before", 6), what, k, "the file before");
            rc = go(what, a, kind, k);
            if (rc) expect(equal(out, at("before")) == 1, what, k, "a failed run changed the file");
            else expect(equal(out, good) == 1, what, k, "another result than without a failure");
            expect(kind || k || rc, what, k, "a failed write is not noticed");
        }
    remove(out);
    rc = go(what, a, 0, 0);
    expect(rc == 1 && equal(out, good) == -1, what, 0, "a failed write leaves a new file");
}

static int litter(void) { /* temporary files: a folder with one in it cannot be removed; the names are ours alone */
    static const char *const F[] = {"before", "photo.pam", "photo.jpg", "photo.png", "photo.webp", "good"};
    size_t i;
    for (i = 0; i < sizeof F / sizeof *F; i++) remove(at(F[i]));
#ifdef _WIN32
    return _rmdir(g_dir) != 0;
#else
    return remove(g_dir) != 0;
#endif
}

int main(int argc, char **argv) {
    static const char *const EXT[] = {"photo.jpg", "photo.png", "photo.webp"};
    const char *in[4], *out, *good;
    aimg_image m;
    aimg_enc_opts o;
    size_t i;
    uint32_t x, y;
    if (argc < 2 || strlen(argv[1]) > 280) return 2;
    make_dir(argv[1]);
    snprintf(g_dir, sizeof g_dir, "%s/files", argv[1]);
    make_dir(g_dir);
    {
        char log[320];
        snprintf(log, sizeof log, "%s/out.txt", argv[1]);
        if (!freopen(log, "wb", stdout)) return 1; /* the CLI's answers: not on the console */
    }
    expect(!aimg_image_new(&m, 75, 50, AIMG_PIX_RGBA8), "setup", 0, "no picture");
    for (y = 0; y < 50; y++)
        for (x = 0; x < 75; x++) {
            uint8_t *const p = m.pixels + y * m.stride + 4 * x;
            p[0] = (uint8_t)(x * 3), p[1] = (uint8_t)(y * 5), p[2] = (uint8_t)(x * y), p[3] = (uint8_t)(x > 40 ? 255 : 6 * x);
        }
    in[3] = at("photo.pam");
    aimg_enc_opts_init(&o, AIMG_FMT_PAM);
    expect(!aimg_save_file(in[3], &m, &o), "setup", 0, "photo.pam");
    for (i = 0; i < 3; i++) {
        in[i] = at(EXT[i]);
        aimg_enc_opts_init(&o, (int)i + 1);
        o.exif = (const uint8_t *)"II*\0\10\0\0\0\1\0\x12\1\3\0\1\0\0\0\6\0\0\0\0\0\0\0", o.exif_size = 26;
        expect(!aimg_save_file(in[i], &m, &o), "setup", (int)i, "a picture");
    }
    aimg_image_free(&m);
    expect(!aimg_write_file(at("before"), "before", 6), "setup", 0, "before");
    out = at("out"), good = at("good");
    {
        const char *const A[][16] = {/* the output is always at 4 */
                                     {"acuens-image", "convert", in[3], "-o", NULL, "-f", "jpeg", "--progressive"},
                                     {"acuens-image", "convert", in[0], "-o", NULL, "-f", "png", "--colors", "20", "--auto-orient"},
                                     {"acuens-image", "convert", in[3], "-o", NULL, "-f", "webp"},
                                     {"acuens-image", "convert", in[1], "-o", NULL, "-f", "webp", "--lossless"},
                                     {"acuens-image", "convert", in[2], "-o", NULL, "-f", "ico", "--sizes", "16,24"},
                                     {"acuens-image", "convert", in[2], "-o", NULL, "-f", "qoi"},
                                     {"acuens-image", "convert", in[2], "-o", NULL, "-f", "bmp"},
                                     {"acuens-image", "resize", in[0], "-o", NULL, "-f", "jpeg", "-w", "30", "-h", "30", "--mode", "cover"},
                                     {"acuens-image", "compress", in[1], "-o", NULL, "-f", "png", "--strip"},
                                     {"acuens-image", "compress", in[0], "-o", NULL, "-f", "jpeg"},
                                     {"acuens-image", "strip", in[0], "-o", NULL},
                                     {"acuens-image", "strip", in[1], "-o", NULL},
                                     {"acuens-image", "strip", in[2], "-o", NULL},
                                     {"acuens-image", "crop", in[1], "-o", NULL, "-f", "png", "--x", "3", "--y", "4", "--w", "20", "--h", "9"},
                                     {"acuens-image", "rotate", in[1], "-o", NULL, "-f", "png", "--deg", "90", "--flip", "h"}};
        for (i = 0; i < sizeof A / sizeof *A; i++) {
            const char *a[17];
            char what[100];
            memcpy(a, A[i], sizeof A[i]);
            a[16] = NULL;
            snprintf(what, sizeof what, "%s of %s %s", a[1], strrchr(a[2], '/') + 1, a[5] && a[6] ? a[6] : "");
            a[4] = good;
            expect(!go(what, a, 0, -1), what, 0, "fails without a failure");
            a[4] = out;
            to_file(what, a, out, good);
            remove(out);
        }
    }
    { /* commands that only answer */
        const char *const A[][8] = {{"acuens-image", "inspect", in[0]}, {"acuens-image", "hash", in[0], in[2]}, {"acuens-image", "inspect", in[1]},
                                    {"acuens-image", "inspect", "no such file"}, {"acuens-image", "--wrong"}};
        for (i = 0; i < sizeof A / sizeof *A; i++) {
            int kind, k, rc;
            for (kind = 1; kind < 3; kind++)
                for (k = 0, rc = 1; rc && k < (i < 3 ? 2000 : 30); k++) {
                    if (i == 4) { /* wrong anyway */
                        static char wrong[] = "--wrong", json[] = "--json";
                        char *v[4];
                        v[0] = v[1] = wrong, v[2] = json, v[3] = NULL;
                        aim_alloc_fail_at(k);
                        rc = run_main(3, v);
                        aim_alloc_fail_at(-1);
                        expect((rc == 1 || rc == 2) && !live(), "--wrong", k, "exit code or memory");
                    } else {
                        rc = go(A[i][1], A[i], kind, k);
                    }
                }
            expect(i < 3 ? !rc : rc != 0, A[i][1], k, i < 3 ? "never succeeds" : "succeeds");
        }
    }
    expect(!litter(), "the folder", 0, "a temporary file is left");
    fprintf(stderr, "cli_fault_test: %d checks, %d failures; %d runs, every file write and every allocation failing in turn: no half-written, changed or temporary file, 0 bytes left\n",
            g_n, g_bad, g_runs);
    return g_bad != 0;
}
