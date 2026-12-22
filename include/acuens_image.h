/*
 * acuens_image.h - acuens/image: picture files, pixels, metadata and perceptual hashes in pure C99.
 * No third-party code, no libm, no network, no global state: every function may be called from any
 * thread as long as one object is used by one thread at a time. All arithmetic is in integers: the
 * same input gives the same bytes on every CPU and with every compiler.
 *
 *   read and write  JPEG (baseline, progressive), PNG (all types, Adam7, palettes), WebP (lossless
 *                   VP8L, lossy VP8, alpha), QOI, BMP, ICO / CUR, PPM / PGM / PAM
 *   look            format, size, alpha, orientation, DPI, camera, GPS, ICC without decoding a pixel
 *   strip           EXIF, GPS, XMP, comments out of JPEG, PNG and WebP; the coded pixels stay as they are
 *   pixels          resizing in linear light with premultiplied alpha, crop, rotate, flip, pad, the
 *                   eight EXIF orientations, pixel formats, palettes of 2 to 256 colors
 *   hashes          pHash and dHash (64 bits) and their distance
 *
 * Deflate, CRC-32, PNG predictors and BLAKE3 come from acuens/pack (libacuens_pack.a, apack_*).
 *
 * Functions that can fail return AIMG_OK (0) or a negative error; aimg_strerror() names it. Buffers
 * returned through `uint8_t **out` are freed with aimg_free(), pictures with aimg_image_free().
 *
 * MIT License. https://github.com/acuens/image
 */
#ifndef ACUENS_IMAGE_H
#define ACUENS_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AIMG_VERSION "1.0.0"
#define AIMG_SCHEMA "acuens-image/1"

enum {
    AIMG_OK = 0,
    AIMG_ERR = -1,
    AIMG_ERR_ARG = -2,         /* a bad argument */
    AIMG_ERR_NOMEM = -3,       /* out of memory */
    AIMG_ERR_CORRUPT = -4,     /* damaged or truncated data */
    AIMG_ERR_LIMIT = -5,       /* over a size limit (aimg_limits, or what the format can hold) */
    AIMG_ERR_UNSUPPORTED = -6, /* a known format or a variant of one that is not supported */
    AIMG_ERR_IO = -7,          /* reading or writing a file failed */
    AIMG_ERR_CRC = -8          /* the data does not match its checksum */
};

const char *aimg_version(void);
const char *aimg_strerror(int code);
void *aimg_alloc(size_t n);
void aimg_free(void *p);

/* ------------------------------------------------------------------ pictures */

enum { /* bytes of a pixel in memory order; alpha is never premultiplied */
    AIMG_PIX_AUTO = 0,
    AIMG_PIX_GRAY8 = 1,
    AIMG_PIX_GRAYA8 = 2,
    AIMG_PIX_RGB8 = 3,
    AIMG_PIX_RGBA8 = 4,
    AIMG_PIX_BGR8 = 5,
    AIMG_PIX_BGRA8 = 6,
    AIMG_PIX_CMYK8 = 7, /* 0: no ink, 255: full ink */
    AIMG_PIX_YCBCR8 = 8 /* full range; BT.601 unless a function is told BT.709 */
};

enum { AIMG_IMG_TRUNCATED = 1 }; /* aimg_image.flags: the file ended early, the rest is filled in */

typedef struct aimg_image {
    uint32_t w, h;
    size_t stride; /* bytes from one row to the next, at least w * aimg_pixel_size(pixfmt) */
    int pixfmt;    /* AIMG_PIX_* */
    uint32_t flags;
    uint8_t *pixels;
} aimg_image;

unsigned aimg_pixel_size(int pixfmt);                                   /* bytes; 0: not a pixel format */
int aimg_image_new(aimg_image *img, uint32_t w, uint32_t h, int pixfmt); /* all bytes 0; a picture has less than 2 GiB */
void aimg_image_free(aimg_image *img);

/* ------------------------------------------------------------------ looking at a file */

enum {
    AIMG_FMT_UNKNOWN = 0,
    AIMG_FMT_JPEG = 1,
    AIMG_FMT_PNG = 2,
    AIMG_FMT_WEBP = 3,
    AIMG_FMT_QOI = 4,
    AIMG_FMT_BMP = 5,
    AIMG_FMT_ICO = 6, /* and CUR */
    AIMG_FMT_PPM = 7,
    AIMG_FMT_PGM = 8,
    AIMG_FMT_PAM = 9,
    /* recognized; decoding returns AIMG_ERR_UNSUPPORTED */
    AIMG_FMT_TIFF = 10,
    AIMG_FMT_JXL = 11,
    AIMG_FMT_AVIF = 12,
    AIMG_FMT_GIF = 13
};

enum { AIMG_CS_UNKNOWN = 0, AIMG_CS_GRAY = 1, AIMG_CS_RGB = 2, AIMG_CS_YCBCR = 3, AIMG_CS_CMYK = 4, AIMG_CS_YCCK = 5, AIMG_CS_INDEXED = 6 };

typedef struct aimg_info {
    int format; /* AIMG_FMT_* */
    uint32_t width, height;
    int channels;   /* of a decoded pixel: 1 gray, 2 gray and alpha, 3 colors, 4 colors and alpha, or CMYK */
    int bit_depth;  /* per channel; of the index in a palette picture */
    int colorspace; /* AIMG_CS_*, as stored */
    int has_alpha;
    int progressive; /* progressive JPEG, interlaced PNG */
    int animated;
    uint32_t frame_count; /* of an animation; the pictures of an ICO; else 1 */
    int orientation;      /* EXIF, 1 to 8; 1 when there is none */
    uint32_t dpi_x, dpi_y; /* 0: not given */
    int has_exif, has_gps, has_icc, has_xmp, has_text; /* text: comments, text chunks, IPTC */
    size_t icc_offset, icc_size; /* the profile's bytes in the file. PNG: zlib data. JPEG: the first part; icc_size is the sum */
    uint32_t icc_parts;          /* a JPEG splits profiles over 64 KiB */
    char camera_make[64], camera_model[64], datetime[32]; /* printable ASCII, "" when not given */
} aimg_info;

int aimg_detect(const void *p, size_t n); /* AIMG_FMT_* by the first bytes */
const char *aimg_format_name(int format); /* "jpeg", "png", ... */
/* reads headers and metadata only: no picture is allocated or decoded */
int aimg_inspect(const void *p, size_t n, aimg_info *info);

enum { AIMG_META_ICC = 1, AIMG_META_EXIF = 2 };
/* the ICC profile (joined, decompressed) or the EXIF block (from its TIFF header on) of a JPEG, PNG
 * or WebP file; *out NULL and AIMG_OK when there is none */
int aimg_metadata(const void *p, size_t n, int kind, uint8_t **out, size_t *out_n);

enum { AIMG_STRIP_KEEP_ICC = 1 };
/* A JPEG, PNG or WebP file without EXIF, GPS, XMP, IPTC, comments, text, dates, unknown blocks and
 * bytes behind the picture. The coded picture is copied, never coded again: it decodes to the same
 * pixels. Without AIMG_STRIP_KEEP_ICC color profiles go too. Other formats: AIMG_ERR_UNSUPPORTED. */
int aimg_strip_metadata(const void *p, size_t n, int flags, uint8_t **out, size_t *out_n);

/* ------------------------------------------------------------------ decoding and encoding */

typedef struct aimg_limits { /* 0: the default */
    uint32_t max_width, max_height; /* 32768 */
    uint64_t max_pixels;            /* 67108864 (64 MP) */
    uint64_t max_bytes;             /* 268435456 (256 MiB), for the picture and for each working buffer */
} aimg_limits;

enum {
    AIMG_DEC_AUTO_ORIENT = 1, /* turn the picture the way its EXIF orientation says */
    AIMG_DEC_STRICT = 2       /* a JPEG that ends early is an error, not a picture with AIMG_IMG_TRUNCATED */
};

typedef struct aimg_dec_opts { /* all 0: the defaults */
    int flags;
    int pixfmt; /* AIMG_PIX_AUTO: GRAY8, GRAYA8, RGB8 or RGBA8, as the file has it; CMYK files: RGBA8 */
    int index;  /* ICO: 0 the largest picture, else the picture of this number, from 1 */
    aimg_limits limits;
} aimg_dec_opts;

/* 16-bit samples are cut to their high byte. An animation gives its first picture. */
int aimg_decode(const void *p, size_t n, const aimg_dec_opts *opts, aimg_image *img);

enum { AIMG_SUBSAMPLE_420 = 0, AIMG_SUBSAMPLE_422 = 1, AIMG_SUBSAMPLE_444 = 2 };

typedef struct aimg_enc_opts { /* start with aimg_enc_opts_init() */
    int format;        /* AIMG_FMT_JPEG to AIMG_FMT_PAM */
    int quality;       /* JPEG and lossy WebP: 1 to 100; 0: 85 for JPEG, 80 for WebP */
    int lossless;      /* WebP: VP8L */
    int progressive;   /* JPEG */
    int optimize;      /* JPEG: Huffman tables for this picture; default 1. Progressive files always have them */
    int subsample;     /* JPEG: AIMG_SUBSAMPLE_* */
    int level;         /* PNG: 0 to 9; default 6 */
    int colors;        /* PNG: 2 to 256: a palette of at most so many colors; 0: exact pixels */
    int dither;        /* with colors: Floyd-Steinberg; default 1 */
    uint32_t dpi_x, dpi_y; /* JPEG, PNG; 0: none */
    const uint8_t *icc;    /* JPEG, PNG, WebP: a profile to embed */
    size_t icc_size;
    const uint8_t *exif; /* JPEG, PNG, WebP: an EXIF block to embed, from its TIFF header on */
    size_t exif_size;
} aimg_enc_opts;

void aimg_enc_opts_init(aimg_enc_opts *opts, int format);
/* What a format cannot hold is laid on white (alpha in JPEG, PPM, PGM) or converted (CMYK, YCbCr). */
int aimg_encode(const aimg_image *img, const aimg_enc_opts *opts, uint8_t **out, size_t *out_n);
/* a favicon: the picture fitted into each square of sizes[] (1 to 256), stored as PNG */
int aimg_encode_ico(const aimg_image *img, const uint16_t *sizes, size_t count, uint8_t **out, size_t *out_n);

/* Files by UTF-8 path (not in the WebAssembly build). A written file gets its name when it is
 * complete: never a half-written file, and an old one stays until then. */
int aimg_read_file(const char *path, uint64_t max_bytes, uint8_t **out, size_t *out_n); /* max_bytes 0: 1 GiB */
int aimg_write_file(const char *path, const void *p, size_t n);
int aimg_load_file(const char *path, const aimg_dec_opts *opts, aimg_image *img);
int aimg_save_file(const char *path, const aimg_image *img, const aimg_enc_opts *opts);

/* ------------------------------------------------------------------ pixels */

/* Every function below makes a new picture in *out; out may not be src. */

enum { AIMG_FILTER_LANCZOS3 = 0, AIMG_FILTER_MITCHELL = 1, AIMG_FILTER_CATMULL_ROM = 2, AIMG_FILTER_BOX = 3, AIMG_FILTER_BILINEAR = 4, AIMG_FILTER_NEAREST = 5 };
enum { AIMG_RESIZE_LINEAR = 0, AIMG_RESIZE_SRGB = 1 }; /* average light (the default) or stored values */
enum { AIMG_FIT_EXACT = 0, AIMG_FIT_INSIDE = 1, AIMG_FIT_COVER = 2 };

/* mode EXACT: to w x h; one of them 0: by the aspect ratio. INSIDE: the largest that fits into
 * w x h. COVER: fills w x h, what is over is cut from both sides. Alpha is premultiplied while
 * averaging: no dark or gray seams at transparent edges. */
int aimg_resize(const aimg_image *src, uint32_t w, uint32_t h, int mode, int filter, int flags, aimg_image *out);
int aimg_crop(const aimg_image *src, uint32_t x, uint32_t y, uint32_t w, uint32_t h, aimg_image *out);
int aimg_rotate(const aimg_image *src, int degrees, aimg_image *out); /* clockwise: 0, 90, 180, 270 */
int aimg_flip(const aimg_image *src, int horizontal, int vertical, aimg_image *out);
int aimg_orient(const aimg_image *src, int exif_orientation, aimg_image *out); /* 1 to 8, to upright */
int aimg_pad(const aimg_image *src, uint32_t w, uint32_t h, const uint8_t rgba[4], aimg_image *out); /* centered in w x h */

enum { AIMG_CONV_BT709 = 1 }; /* YCbCr by BT.709 */
/* Dropping alpha keeps the colors as they are (lay a picture on a color with aimg_flatten). CMYK is
 * made with full gray component replacement, which RGB comes back from exactly. */
int aimg_convert_pixfmt(const aimg_image *src, int pixfmt, int flags, aimg_image *out);
int aimg_flatten(const aimg_image *src, const uint8_t rgb[3], aimg_image *out); /* onto a color: GRAY8 or RGB8 */

/* At most `colors` (2 to 256) colors with alpha, RGBA in palette[], and w * h indices to be freed
 * with aimg_free. Exact when the picture has no more colors than that. */
int aimg_quantize(const aimg_image *src, unsigned colors, int dither, uint8_t palette[1024], unsigned *count, uint8_t **indices);

/* ------------------------------------------------------------------ perceptual hashes */

int aimg_dhash(const aimg_image *img, uint64_t *hash); /* neighbours in a 9 x 8 gray reduction */
int aimg_phash(const aimg_image *img, uint64_t *hash); /* low frequencies of a 32 x 32 one */
int aimg_hamming64(uint64_t a, uint64_t b);            /* 0 to 64; up to about 6: the same picture */

/* ------------------------------------------------------------------ self-test */

/* known answers and round trips of every part, one line each into report (may be NULL); 0: all passed */
int aimg_selftest(char *report, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* ACUENS_IMAGE_H */
