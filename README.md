# Acuens / image

[中文](README_CN.md)

Picture files in pure C99, from scratch: no libjpeg, no libpng, no libwebp, no stb, no graphics
library of the system, not even libm. Deflate, CRC-32, the PNG predictors and BLAKE3 come from
[acuens/pack](https://github.com/acuens/pack), the only dependency, pinned file by file in `deps.lock`.
One static library (`libacuens_image.a`), one header (`include/acuens_image.h`, which includes only
`<stddef.h>` and `<stdint.h>`), one CLI (`acuens-image`, about 220 KB), and the same sources as a
wasm32 module of about 158 KB that imports nothing: a web page can convert, shrink and clean pictures
without uploading them.

* **JPEG**: baseline, extended and progressive files, gray, YCbCr with any sampling factors, RGB, CMYK
  and YCCK, restart markers, files that end early. Decoded pixels are those of libjpeg, bit for bit.
  Written baseline or progressive with Huffman tables made for the picture.
* **PNG**: all color types and depths, Adam7, tRNS, the default picture of an APNG. Written as the
  smallest type that loses nothing, or with a **palette of 2 to 256 colors** with alpha and dithering:
  photos and icons shrink by 60 to 70 %.
* **WebP**: lossless (VP8L) and lossy (VP8) both ways, with alpha, and the first picture of an
  animation. Decoded pixels are those of libwebp, bit for bit; written files are about as small as its own.
* **QOI, BMP** (1 to 32 bits, RLE, bit fields), **ICO / CUR** (one command makes a favicon of many
  sizes), **PPM / PGM / PAM**. TIFF, JPEG XL, AVIF and GIF are recognized and refused by name.
* **Metadata out, pixels untouched**: `strip` removes EXIF, GPS, XMP, IPTC, comments and text from
  JPEG, PNG and WebP by copying the coded picture, never coding it again. `inspect` shows what is in
  a file (camera, date, position, ICC, DPI, orientation) without decoding a pixel.
* **Resizing without dark edges**: Lanczos-3, Mitchell, Catmull-Rom, box, bilinear, nearest; averaged in
  linear light with premultiplied alpha. Crop, rotate, flip, pad, the eight EXIF orientations.
* **pHash and dHash**: find the same picture after it was resized or recompressed.
* **Safe on hostile input**: limits on width, height, pixels and bytes before anything is allocated,
  checked in 64 bits on 32-bit targets as well; no decompression beyond the picture's own size.
* **The same bytes everywhere**: all arithmetic is in integers. GCC, Clang, x86-64, ARM64 and wasm32
  make identical files.

## Install

Take the file for your system from the [releases](https://github.com/acuens/image/releases), check it
against `SHA256SUMS.txt`, and run it. Nothing to install: Windows needs KERNEL32 and the UCRT, Linux
glibc 2.34 or newer, macOS 12 or newer on Apple silicon.

## Use

```sh
acuens-image inspect photo.jpg
acuens-image strip photo.jpg -o clean.jpg
acuens-image compress screenshot.png -o small.png
acuens-image convert photo.png -o photo.webp -q 80
acuens-image convert logo.png -o favicon.ico --sizes 16,32,48,256
acuens-image resize photo.jpg -o thumb.jpg -w 400 -h 400 --mode cover --auto-orient --strip
acuens-image crop scan.png -o part.png --x 100 --y 50 --w 640 --h 480
acuens-image hash a.jpg b.webp
acuens-image --selftest
acuens-image --bench
```

Every command but `--help` and `--version` takes `--json` anywhere (`"schema": "acuens-image/1"`, one
object on one line, errors too); exit status 0 success, 1 error, 2 bad arguments. Options, fields and
the C API in practice: [`skills/acuens-image/SKILL.md`](skills/acuens-image/SKILL.md); the inside:
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

## In C

```c
#include "acuens_image.h"

aimg_image photo, small;
aimg_enc_opts o;
int rc = aimg_load_file("photo.jpg", NULL, &photo); /* the default limits: 64 MP, 256 MiB */
if (!rc) {
    rc = aimg_resize(&photo, 800, 800, AIMG_FIT_INSIDE, AIMG_FILTER_LANCZOS3, 0, &small);
    aimg_image_free(&photo);
}
if (!rc) {
    aimg_enc_opts_init(&o, AIMG_FMT_WEBP);
    o.quality = 80;
    rc = aimg_save_file("small.webp", &small, &o); /* appears when it is complete */
    aimg_image_free(&small);
}
if (rc) puts(aimg_strerror(rc));
```

Files in memory: `aimg_decode`, `aimg_encode`, `aimg_inspect`, `aimg_strip_metadata`. Link
`libacuens_image.a`, then `libacuens_pack.a`; they need the C library and nothing else.

## In a web page

`./build.sh wasm` makes `build/acuens_image.wasm`. It has no import: instantiate it with `{}`, take a
buffer from `aimg_wasm_alloc`, copy a file in, call `aimg_wasm_decode`, `_encode`, `_resize`, `_strip`,
`_inspect` or `_hash`, and copy the answer out. [`test/wasm_host.mjs`](test/wasm_host.mjs) does all of it.

## Speed

One core of a desktop CPU, `acuens-image --bench`, 1024 x 1024: JPEG decoding 190 MP/s and encoding
105, PNG 160 and 11 (level 6), WebP lossless 90 and 3, WebP lossy 110 and 6.5, QOI 220 and 185, Lanczos-3
to half the size 115 MP/s. The code is plain C99: no SIMD, no threads, no assembly.

## Build and check

`./build.sh deps` fetches acuens/pack by `deps.lock` (or takes the folder in `ACUENS_PACK_DIR`) and checks
every file; `./build.sh` builds, tests, benchmarks and audits. The tests: files of other encoders,
round trips, bombs, every allocation and every disk write failing in turn, mutation fuzzing, sanitizers,
the CLI contract, GCC against Clang byte for byte, and more than 1,500 pictures compared pixel by pixel
with Pillow, cjpeg / djpeg and FFmpeg where they are installed. The audit: size, imports, symbols,
sources, the dependency, workflows, privacy, ARM64, wasm32. GCC or Clang on Linux, macOS or Windows
(MSYS2 MinGW-w64). MIT License.
