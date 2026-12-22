/* aim_internal.h - shared by the library's sources. Every internal global symbol starts with aim_. */
#ifndef AIM_INTERNAL_H
#define AIM_INTERNAL_H

#include "acuens_image.h"
#include "acuens_pack.h"

#if defined(__wasm__) && !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#define AIM_WASM 1 /* freestanding: no C library, memory from aim_wasm.c */
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
#else
#define AIM_WASM 0
#include <string.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define AIM_INLINE static inline __attribute__((always_inline))
#define AIM_NOINLINE __attribute__((noinline))
#define AIM_LIKELY(x) __builtin_expect(!!(x), 1)
#define AIM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define AIM_INLINE static inline
#define AIM_NOINLINE
#define AIM_LIKELY(x) (x)
#define AIM_UNLIKELY(x) (x)
#endif

/* ------------------------------------------------------------------ memory (aim_util.c) */

/* No request over AIM_ALLOC_MAX is tried: sizes stay clear of ptrdiff_t's range on every target. */
#define AIM_ALLOC_MAX (SIZE_MAX / 2 - 65536)
#define AIM_PICTURE_MAX 0x7fff0000u /* bytes of one picture, on every target */
void *aim_malloc(size_t n);
void *aim_calloc(size_t n);
void *aim_realloc(void *p, size_t n);
void aim_free(void *p);
/* n items of size bytes, or NULL when that is over AIM_ALLOC_MAX */
void *aim_array(uint64_t n, size_t size, int zero);

/* the system's allocator: aim_os.c, or aim_wasm.c */
void *aim_sys_malloc(size_t n);
void *aim_sys_realloc(void *p, size_t n);
void aim_sys_free(void *p);

#ifdef AIM_TRACK_ALLOC /* test builds: count, and fail the nth allocation or file write */
void aim_alloc_stats(int64_t *live, int64_t *peak, int64_t *blocks, int64_t *calls);
void aim_alloc_reset_peak(void);
void aim_alloc_fail_at(int64_t n); /* n more succeed, then one fails; negative: never */
void aim_write_fail_at(int64_t n);
int aim_write_fails(void);
#endif

/* A growing buffer. The first error stays in rc and later writes do nothing: check once, at the end. */
typedef struct aim_buf {
    uint8_t *p;
    size_t n, cap;
    int rc;
} aim_buf;
uint8_t *aim_room(aim_buf *b, size_t n); /* n writable bytes at the end (b->n stays), or NULL */
void aim_put(aim_buf *b, const void *p, size_t n);
void aim_put8(aim_buf *b, unsigned v);
void aim_putbe(aim_buf *b, uint32_t v, int bytes);
void aim_putle(aim_buf *b, uint32_t v, int bytes);
/* hands the buffer over, or frees it when there was an error */
int aim_finish(aim_buf *b, uint8_t **out, size_t *out_n);

int aim_rc(int apack_code); /* an apack_ result as an aimg_ one */

/* ------------------------------------------------------------------ bytes and numbers */

AIM_INLINE uint32_t aim_be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
AIM_INLINE uint32_t aim_be32(const uint8_t *p) { return aim_be16(p) << 16 | aim_be16(p + 2); }
AIM_INLINE uint32_t aim_le16(const uint8_t *p) { return (uint32_t)p[1] << 8 | p[0]; }
AIM_INLINE uint32_t aim_le24(const uint8_t *p) { return aim_le16(p) | (uint32_t)p[2] << 16; }
AIM_INLINE uint32_t aim_le32(const uint8_t *p) { return aim_le16(p) | aim_le16(p + 2) << 16; }
AIM_INLINE uint8_t aim_clamp8(int32_t v) { return (uint8_t)((uint32_t)v < 256 ? v : v < 0 ? 0 : 255); }
AIM_INLINE uint32_t aim_min(uint32_t a, uint32_t b) { return a < b ? a : b; }
AIM_INLINE uint32_t aim_div255(uint32_t v) { return (v + 128 + ((v + 128) >> 8)) >> 8; } /* rounded; v <= 65535 */
AIM_INLINE int aim_abs(int v) { return v < 0 ? -v : v; }

AIM_INLINE unsigned aim_high(uint32_t v) { /* index of the highest bit; v != 0 */
#if defined(__GNUC__) || defined(__clang__)
    return 31u - (unsigned)__builtin_clz(v);
#else
    unsigned r = 0;
    while (v >>= 1) r++;
    return r;
#endif
}

/* ------------------------------------------------------------------ shared pieces (aim_util.c) */

/* what a decoder may do: the caller's options with the defaults filled in */
typedef struct aim_dec {
    aimg_limits lim;
    int flags, index;
    int keep_cmyk; /* AIMG_PIX_CMYK8 was asked for */
} aim_dec;
void aim_limits(aimg_limits *to, const aimg_limits *from);

/* a size read from a file, before anything is allocated for it: AIMG_OK, AIMG_ERR_CORRUPT for an
 * empty picture, AIMG_ERR_LIMIT. per: bytes of a pixel in the largest buffer */
int aim_check_size(const aimg_limits *l, uint64_t w, uint64_t h, unsigned per);
/* aimg_image_new without clearing the pixels */
int aim_image_make(aimg_image *img, uint64_t w, uint64_t h, int pixfmt);
int aim_image_ok(const aimg_image *img); /* a caller's picture: fields that fit together */

/* Huffman code lengths of at most max bits (<= 16) for the n symbols with freq != 0; the code is
 * complete. Fewer than two used symbols: that one (or none) gets length 1. AIMG_ERR_NOMEM */
int aim_huff_lengths(const uint32_t *freq, unsigned n, unsigned max, uint8_t *lens);

/* log2(v) in 1/65536 for v >= 1, and v * log2(v) in 1/16 bits */
uint32_t aim_log2(uint32_t v);

/* rows as RGBA; from: any pixel format but CMYK and YCbCr */
void aim_row_rgba(const uint8_t *s, int pixfmt, uint32_t w, uint8_t *d);
/* the picture as w * h * 4 bytes RGBA (a copy), CMYK and YCbCr converted. *opaque, *gray: every pixel is */
int aim_to_rgba(const aimg_image *img, uint8_t **out, int *opaque, int *gray);
/* an alpha other than 255 somewhere */
int aim_has_alpha(int pixfmt);

/* ------------------------------------------------------------------ formats */

int aim_jpeg_decode(const uint8_t *p, size_t n, const aim_dec *d, aimg_image *img);
int aim_jpeg_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b);
int aim_png_decode(const uint8_t *p, size_t n, const aim_dec *d, aimg_image *img);
int aim_png_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b);
int aim_webp_decode(const uint8_t *p, size_t n, const aim_dec *d, aimg_image *img);
int aim_webp_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b);
int aim_simple_decode(int format, const uint8_t *p, size_t n, const aim_dec *d, aimg_image *img);
int aim_simple_encode(const aimg_image *img, const aimg_enc_opts *o, aim_buf *b);

/* a key frame of VP8 (aim_vp8.c): its size, its pixels into the colors of an RGBA picture (alpha is
 * left alone), and one made from RGBA */
int aim_vp8_size(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h);
int aim_vp8_decode(const uint8_t *p, size_t n, uint8_t *rgba, size_t stride, uint32_t w, uint32_t h, unsigned per);
int aim_vp8_encode(const uint8_t *rgba, uint32_t w, uint32_t h, int quality, aim_buf *b);

/* A chunk of a RIFF file in b. open: its head; the place its data begins. close: writes the size of the data
 * that is really there and makes it even */
size_t aim_chunk_open(aim_buf *b, const char *tag);
void aim_chunk_close(aim_buf *b, size_t at);

/* the chunks of a WebP file */
typedef struct aim_webp {
    uint32_t w, h;     /* canvas */
    uint32_t flags;    /* of VP8X; 0 without one */
    const uint8_t *img, *alph, *icc, *exif, *xmp;
    size_t img_n, alph_n, icc_n, exif_n, xmp_n;
    int lossless;      /* img is VP8L, else VP8 */
    int alpha;         /* there is some, or may be */
    int extended;      /* a VP8X chunk */
    uint32_t frames;   /* ANMF chunks */
    uint32_t fx, fy, fw, fh; /* the first one's place on the canvas */
    size_t end;        /* of the RIFF chunk */
} aim_webp;
int aim_webp_parse(const uint8_t *p, size_t n, aim_webp *w);

/* the picture headers of the simple formats, into info */
int aim_simple_info(int format, const uint8_t *p, size_t n, aimg_info *info);
int aim_png_info(const uint8_t *p, size_t n, aimg_info *info);

/* ICO: count and entry i (from 0): where its picture is */
typedef struct aim_icon {
    uint32_t w, h, bits;
    size_t off, size;
} aim_icon;
int aim_ico_entry(const uint8_t *p, size_t n, unsigned i, unsigned *count, aim_icon *e);
int aim_ico_pick(const uint8_t *p, size_t n, int index, aim_icon *e);

/* EXIF from its TIFF header on, into info (orientation, dpi, camera, GPS); damage is skipped */
void aim_exif_parse(const uint8_t *p, size_t n, aimg_info *info);
int aim_orientation(const uint8_t *p, size_t n); /* of any file: 1 to 8 */
/* EXIF for a picture that was made anew: without the old one's thumbnail, and (upright) orientation 1 */
void aim_exif_adapt(uint8_t *p, size_t n, int upright);
/* walks JPEG marker segments in front of the scan: *at from 2 on; 1: a segment (its marker in *m,
 * data in *seg, *len), 0: a scan or the end, negative: damage */
int aim_jpeg_segment(const uint8_t *p, size_t n, size_t *at, unsigned *m, const uint8_t **seg, size_t *len);

/* ------------------------------------------------------------------ files (aim_os.c; not in WebAssembly) */

#if !AIM_WASM
uint64_t aim_clock_ns(void); /* monotonic */
#endif

#endif /* AIM_INTERNAL_H */
