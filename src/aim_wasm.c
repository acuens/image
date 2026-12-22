/*
 * aim_wasm.c - the library as a WebAssembly module of its own: nothing is imported, no WASI, no C
 * library. Here are the memory functions the compiler calls, an allocator over linear memory (for
 * acuens/pack, too: aim_dep.h), and a few functions made for calls from JavaScript, with numbers
 * and addresses only.
 *
 * A page gets room with aimg_wasm_alloc, copies a file in, calls, and reads the answer where the
 * returned address says. An answer of 0 is a failure: aimg_wasm_err() has the AIMG_ERR_ code.
 * aimg_wasm_decode, _encode, _resize and _strip answer with six numbers of 32 bits: address and size
 * of the bytes made (to be freed with aimg_wasm_free), width, height, pixel format, flags. They
 * stand until the next call. aimg_wasm_inspect answers with an aimg_info, 244 bytes: see
 * test/wasm_host.mjs for the places in it.
 *
 * The public functions of acuens_image.h are exported as well, but for those that open files.
 */
#include "aim_internal.h"

#if AIM_WASM

void *memcpy(void *d, const void *s, size_t n) { return __builtin_memcpy(d, s, n); } /* the memory.copy instruction */
void *memmove(void *d, const void *s, size_t n) { return __builtin_memmove(d, s, n); }
void *memset(void *d, int c, size_t n) { return __builtin_memset(d, c, n); }

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (; n; n--, x++, y++)
        if (*x != *y) return *x - *y;
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/* ------------------------------------------------------------------ memory */

/* free blocks in a list by address, neighbours merged; the rest of memory is above g_top */
typedef struct block {
    size_t size; /* with this header, a multiple of 16 */
    struct block *next;
    size_t pad[2]; /* data starts at a multiple of 16 */
} block;

extern uint8_t __heap_base;
static block *g_free;
static uintptr_t g_top, g_end; /* at 4 GiB both wrap to 0: that is no sign of a first call */
static int g_init, g_full;     /* full: g_top is at 4 GiB, only the list has memory */

void *aim_sys_malloc(size_t n) {
    block **at, *b;
    size_t need;
    if (n > 0x7ffe0000u) return NULL; /* before anything is rounded up */
    need = (n + sizeof(block) + 15) & ~(size_t)15;
    for (at = &g_free; (b = *at) != NULL; at = &b->next) {
        if (b->size < need) continue;
        if (b->size - need >= 64) { /* the front of it; the rest stays free */
            block *const rest = (block *)(void *)((uint8_t *)b + need);
            rest->size = b->size - need;
            rest->next = b->next;
            *at = rest;
            b->size = need;
        } else {
            *at = b->next;
        }
        return b + 1;
    }
    if (g_full) return NULL;
    if (!g_init) {
        g_init = 1;
        g_top = ((uintptr_t)&__heap_base + 15) & ~(uintptr_t)15;
        g_end = (uintptr_t)__builtin_wasm_memory_size(0) << 16;
    }
    if (need > (uintptr_t)0 - g_top) return NULL; /* past 4 GiB */
    if (g_end - g_top < need) { /* right with a g_end of 0 too */
        const size_t pages = (need - (g_end - g_top) + 65535) >> 16;
        if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) return NULL;
        g_end += pages << 16;
    }
    b = (block *)g_top;
    b->size = need;
    g_top += need;
    if (!g_top) g_full = 1;
    return b + 1;
}

void aim_sys_free(void *p) {
    block *b, *before = NULL, *after;
    if (!p) return;
    b = (block *)p - 1;
    for (after = g_free; after && after < b; after = after->next) before = after;
    b->next = after;
    if (after && (uint8_t *)b + b->size == (uint8_t *)after) b->size += after->size, b->next = after->next;
    if (!before) {
        g_free = b;
    } else if ((uint8_t *)before + before->size == (uint8_t *)b) {
        before->size += b->size;
        before->next = b->next;
    } else {
        before->next = b;
    }
}

void *aim_sys_realloc(void *p, size_t n) {
    size_t have;
    void *q;
    if (!p) return aim_sys_malloc(n);
    have = ((block *)p - 1)->size - sizeof(block);
    if (n <= have && have - n < 65536) return p;
    if (!(q = aim_sys_malloc(n))) return n <= have ? p : NULL;
    memcpy(q, p, n < have ? n : have);
    aim_sys_free(p);
    return q;
}

/* ------------------------------------------------------------------ calls from JavaScript */

#define EXPORT(name) __attribute__((export_name(#name))) name

static int g_err;
static uint32_t g_answer[6];
static aimg_info g_info;

static uint32_t *answer(int rc, uint8_t *p, size_t n, uint32_t w, uint32_t h, int pixfmt, uint32_t flags) {
    g_err = rc;
    g_answer[0] = (uint32_t)(uintptr_t)p, g_answer[1] = (uint32_t)n, g_answer[2] = w;
    g_answer[3] = h, g_answer[4] = (uint32_t)pixfmt, g_answer[5] = flags;
    return rc ? NULL : g_answer;
}
static uint32_t *picture(int rc, const aimg_image *a) {
    return rc ? answer(rc, NULL, 0, 0, 0, 0, 0) : answer(0, a->pixels, a->stride * a->h, a->w, a->h, a->pixfmt, a->flags);
}
/* pixels without gaps between the rows */
static int source(aimg_image *a, uint8_t *pixels, uint32_t w, uint32_t h, int pixfmt) {
    const uint64_t row = (uint64_t)w * aimg_pixel_size(pixfmt);
    memset(a, 0, sizeof *a);
    if (!pixels || !row || !h || row * h > AIM_ALLOC_MAX) return AIMG_ERR_ARG;
    a->pixels = pixels, a->w = w, a->h = h, a->pixfmt = pixfmt, a->stride = (size_t)row;
    return AIMG_OK;
}

void *EXPORT(aimg_wasm_alloc)(size_t n);
void *aimg_wasm_alloc(size_t n) {
    void *const p = n ? aim_malloc(n) : NULL;
    g_err = p ? AIMG_OK : n ? AIMG_ERR_NOMEM : AIMG_ERR_ARG;
    return p;
}
void EXPORT(aimg_wasm_free)(void *p);
void aimg_wasm_free(void *p) { aim_free(p); }

/* forgets every block at once; the memory stays the module's */
void EXPORT(aimg_wasm_reset)(void);
void aimg_wasm_reset(void) {
    g_free = NULL;
    g_top = ((uintptr_t)&__heap_base + 15) & ~(uintptr_t)15;
    g_end = (uintptr_t)__builtin_wasm_memory_size(0) << 16;
    g_init = 1, g_full = 0, g_err = 0;
}

int EXPORT(aimg_wasm_err)(void);
int aimg_wasm_err(void) { return g_err; }

const aimg_info *EXPORT(aimg_wasm_inspect)(const uint8_t *p, size_t n);
const aimg_info *aimg_wasm_inspect(const uint8_t *p, size_t n) {
    g_err = aimg_inspect(p, n, &g_info);
    return g_err ? NULL : &g_info;
}

/* flags: AIMG_DEC_; pixfmt: AIMG_PIX_ */
uint32_t *EXPORT(aimg_wasm_decode)(const uint8_t *p, size_t n, int flags, int pixfmt);
uint32_t *aimg_wasm_decode(const uint8_t *p, size_t n, int flags, int pixfmt) {
    aimg_dec_opts o;
    aimg_image a;
    memset(&o, 0, sizeof o);
    o.flags = flags, o.pixfmt = pixfmt;
    return picture(aimg_decode(p, n, &o, &a), &a);
}

/* quality 0: the default. flags: 1 lossless, 2 progressive, 4 no dithering, 16 times AIMG_SUBSAMPLE_,
 * 256 times (PNG level + 1). colors: a palette of so many for PNG, else 0 */
uint32_t *EXPORT(aimg_wasm_encode)(uint8_t *pixels, uint32_t w, uint32_t h, int pixfmt, int format, int quality, uint32_t flags, int colors);
uint32_t *aimg_wasm_encode(uint8_t *pixels, uint32_t w, uint32_t h, int pixfmt, int format, int quality, uint32_t flags, int colors) {
    aimg_enc_opts o;
    aimg_image a;
    uint8_t *p = NULL;
    size_t n = 0;
    int rc = source(&a, pixels, w, h, pixfmt);
    aimg_enc_opts_init(&o, format);
    if (quality) o.quality = quality;
    o.lossless = flags & 1, o.progressive = flags >> 1 & 1, o.dither = !(flags & 4), o.subsample = flags >> 4 & 15;
    if (flags >> 8) o.level = (int)(flags >> 8 & 255) - 1;
    o.colors = colors;
    if (!rc) rc = aimg_encode(&a, &o, &p, &n);
    return answer(rc, p, n, w, h, 0, 0);
}

/* to nw x nh by mode (AIMG_FIT_), filter (AIMG_FILTER_) and flags (AIMG_RESIZE_) */
uint32_t *EXPORT(aimg_wasm_resize)(uint8_t *pixels, uint32_t w, uint32_t h, int pixfmt, uint32_t nw, uint32_t nh, int mode, int filter, int flags);
uint32_t *aimg_wasm_resize(uint8_t *pixels, uint32_t w, uint32_t h, int pixfmt, uint32_t nw, uint32_t nh, int mode, int filter, int flags) {
    aimg_image a, b;
    int rc = source(&a, pixels, w, h, pixfmt);
    if (!rc) rc = aimg_resize(&a, nw, nh, mode, filter, flags, &b);
    return picture(rc, &b);
}

/* flags: AIMG_STRIP_ */
uint32_t *EXPORT(aimg_wasm_strip)(const uint8_t *p, size_t n, int flags);
uint32_t *aimg_wasm_strip(const uint8_t *p, size_t n, int flags) {
    uint8_t *q = NULL;
    size_t m = 0;
    const int rc = aimg_strip_metadata(p, n, flags, &q, &m);
    return answer(rc, q, m, 0, 0, 0, 0);
}

/* of a file: 48 bytes, the pHash and the dHash (64 bits each, little-endian), then its BLAKE3 */
const uint8_t *EXPORT(aimg_wasm_hash)(const uint8_t *p, size_t n);
const uint8_t *aimg_wasm_hash(const uint8_t *p, size_t n) {
    static union {
        uint64_t v[2];
        uint8_t b[48];
    } h;
    aimg_image a;
    g_err = aimg_decode(p, n, NULL, &a);
    if (!g_err) {
        g_err = aimg_phash(&a, &h.v[0]);
        if (!g_err) g_err = aimg_dhash(&a, &h.v[1]);
        aimg_image_free(&a);
        apack_blake3(p, n, h.b + 16);
    }
    return g_err ? NULL : h.b;
}

#else
typedef int aim_wasm_only; /* an empty file is not C */
#endif
