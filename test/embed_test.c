/*
 * embed_test.c - the library as an application sees it: only include/acuens_image.h, linked with
 * libacuens_image.a and libacuens_pack.a. What a site does with an uploaded photograph: look at it,
 * turn it upright, make a WebP thumbnail and an icon, take the metadata out of the original, and
 * find it again among others by its hash.
 */
#include "acuens_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define EXPECT(c)                                               \
    do {                                                        \
        checks++;                                               \
        if (!(c)) {                                             \
            fails++;                                            \
            printf("FAIL line %d: %s\n", __LINE__, #c);         \
        }                                                       \
    } while (0)

/* EXIF, little-endian: make "Acme", orientation 6 (turn right), a position */
static const unsigned char EXIF[] = "II*\0\10\0\0\0"
                                    "\3\0"
                                    "\x0f\1\2\0\5\0\0\0\x44\0\0\0"
                                    "\x12\1\3\0\1\0\0\0\6\0\0\0"
                                    "\x25\x88\4\0\1\0\0\0\x32\0\0\0"
                                    "\0\0\0\0"
                                    "\1\0"
                                    "\1\0\2\0\2\0\0\0N\0\0\0"
                                    "\0\0\0\0"
                                    "Acme";

int main(void) {
    static const uint16_t SIZES[] = {16, 32};
    aimg_image photo, back, upright, small, again;
    aimg_enc_opts eo;
    aimg_dec_opts d;
    aimg_info info;
    uint8_t *jpeg = NULL, *webp = NULL, *ico = NULL, *clean = NULL;
    size_t jpeg_n = 0, webp_n = 0, ico_n = 0, clean_n = 0;
    uint64_t h1, h2;
    uint32_t x, y;
    char report[2000];

    EXPECT(!strcmp(aimg_version(), AIMG_VERSION));
    EXPECT(aimg_selftest(report, sizeof report) == AIMG_OK);

    EXPECT(aimg_image_new(&photo, 320, 200, AIMG_PIX_RGB8) == AIMG_OK);
    for (y = 0; y < photo.h; y++)
        for (x = 0; x < photo.w; x++) {
            uint8_t *const p = photo.pixels + y * photo.stride + 3 * (size_t)x;
            const int in = (int)(x - 100) * (int)(x - 100) + (int)(y - 90) * (int)(y - 90) < 3600;
            p[0] = (uint8_t)(in ? 220 : x * 200 / 320), p[1] = (uint8_t)(in ? 180 : 40 + y / 2), p[2] = (uint8_t)(in ? 60 : 200 - y);
        }

    aimg_enc_opts_init(&eo, AIMG_FMT_JPEG);
    eo.quality = 90;
    eo.exif = EXIF, eo.exif_size = sizeof EXIF;
    EXPECT(aimg_encode(&photo, &eo, &jpeg, &jpeg_n) == AIMG_OK && jpeg_n > 1000);

    EXPECT(aimg_inspect(jpeg, jpeg_n, &info) == AIMG_OK);
    EXPECT(info.format == AIMG_FMT_JPEG && info.width == 320 && info.height == 200 && info.orientation == 6 && info.has_gps && !strcmp(info.camera_make, "Acme"));

    memset(&d, 0, sizeof d);
    d.flags = AIMG_DEC_AUTO_ORIENT;
    d.limits.max_pixels = 1000000;
    EXPECT(aimg_decode(jpeg, jpeg_n, &d, &upright) == AIMG_OK && upright.w == 200 && upright.h == 320);

    EXPECT(aimg_resize(&upright, 100, 100, AIMG_FIT_INSIDE, AIMG_FILTER_LANCZOS3, 0, &small) == AIMG_OK && small.w == 63 && small.h == 100);
    aimg_enc_opts_init(&eo, AIMG_FMT_WEBP);
    EXPECT(aimg_encode(&small, &eo, &webp, &webp_n) == AIMG_OK && aimg_detect(webp, webp_n) == AIMG_FMT_WEBP);
    EXPECT(aimg_encode_ico(&small, SIZES, 2, &ico, &ico_n) == AIMG_OK && aimg_detect(ico, ico_n) == AIMG_FMT_ICO);

    EXPECT(aimg_strip_metadata(jpeg, jpeg_n, 0, &clean, &clean_n) == AIMG_OK && clean_n < jpeg_n);
    EXPECT(aimg_inspect(clean, clean_n, &info) == AIMG_OK && !info.has_exif && !info.has_gps && info.orientation == 1);
    EXPECT(aimg_decode(jpeg, jpeg_n, NULL, &back) == AIMG_OK && aimg_decode(clean, clean_n, NULL, &again) == AIMG_OK);
    EXPECT(back.w == again.w && back.h == again.h && back.stride == again.stride && !memcmp(back.pixels, again.pixels, back.stride * back.h));

    aimg_image_free(&back);
    EXPECT(aimg_decode(webp, webp_n, NULL, &back) == AIMG_OK);
    EXPECT(aimg_phash(&upright, &h1) == AIMG_OK && aimg_phash(&back, &h2) == AIMG_OK && aimg_hamming64(h1, h2) <= 6);
    EXPECT(aimg_phash(&photo, &h2) == AIMG_OK && aimg_hamming64(h1, h2) > 10);
    EXPECT(aimg_decode("not a picture", 13, NULL, &small) == AIMG_ERR_UNSUPPORTED && !small.pixels);

    aimg_free(jpeg), aimg_free(webp), aimg_free(ico), aimg_free(clean);
    aimg_image_free(&photo), aimg_image_free(&back), aimg_image_free(&upright), aimg_image_free(&small), aimg_image_free(&again);
    printf("embed_test: %d checks, %d failures (acuens_image.h, libacuens_image.a and libacuens_pack.a alone)\n", checks, fails);
    return fails != 0;
}
