---
name: acuens-image
description: Inspect, convert, resize, compress, crop, rotate and compare pictures (JPEG, PNG, WebP, QOI, BMP, ICO / CUR, PPM, PGM, PAM) and remove EXIF, GPS and other metadata without re-encoding, with the single-file CLI acuens-image, its C library or its WebAssembly module. Use for thumbnails, format conversion, smaller PNG / JPEG / WebP files, favicons, privacy checks of photos, perceptual hashes and finding duplicate pictures.
---

# acuens-image

One program, no dependency, no network, no configuration. Every command reads files and answers on
stdout. Always pass `--json`: one object on one line, errors too, stderr empty.

## Commands

```sh
acuens-image inspect INPUT
acuens-image convert INPUT -o OUT [--sizes 16,32,48,256] [OPTIONS]
acuens-image resize INPUT -o OUT [-w W] [-h H] [--mode fit|cover|exact] [--srgb-space]
                    [--filter lanczos3|mitchell|catmull|box|bilinear|nearest] [OPTIONS]
acuens-image compress INPUT -o OUT [OPTIONS]
acuens-image crop INPUT -o OUT --x X --y Y --w W --h H [OPTIONS]
acuens-image rotate INPUT -o OUT [--deg 0|90|180|270] [--flip h|v|hv] [OPTIONS]
acuens-image strip INPUT -o OUT [--keep-icc]
acuens-image hash INPUT [INPUT2]
acuens-image --selftest | --bench | --version | --help
# OPTIONS: [-f auto|jpeg|png|webp|qoi|bmp|ico|ppm|pgm|pam] [-q 1..100] [--lossless] [--progressive]
#          [--subsample 420|422|444] [--level 0..9] [--colors 2..256] [--no-dither] [--auto-orient]
#          [--strip] [--keep-icc]
```

## Rules that save a second try

- **Exit codes**: 0 done; 1 a file, its data, a limit or an unsupported format; 2 the command line
  (unknown or repeated option, bad number, missing value). Fix the command on 2, not the file.
- **`-f auto`** goes by OUT's extension (`.jpg .jpeg .png .webp .qoi .bmp .ico .ppm .pgm .pam`); any other
  needs `-f`. INPUT is recognized by its bytes, never by its name.
- **`-h` is the height** in `resize`; help is `--help` (or `-h` alone). `crop` wants all four of `--x --y --w --h`.
- **Options belong to formats**, else exit code 2: `--lossless` to WebP, `--progressive --subsample` to
  JPEG, `--colors` to PNG, `--sizes` to ICO. `-q`, `--level`, `--no-dither` do nothing where they do not apply.
- **Defaults**: JPEG quality 85, WebP 80 and lossy (pass `--lossless` for exact pixels), PNG exact.
- **`compress`** loses detail on purpose: PNG gets a palette of 256 colors, JPEG and WebP quality 80. It
  never makes a file larger: then OUT is INPUT's bytes and `kept_original` is true.
- **`strip` keeps every pixel**, for JPEG, PNG and WebP only. Color profiles go too unless `--keep-icc`.
  It removes the EXIF orientation as well: when `inspect` says `orientation` is not 1, a stripped photo
  lies on its side. Then use `convert --auto-orient --strip` instead (coded again, upright).
- **EXIF and ICC stay** in JPEG, PNG and WebP written by the other commands unless `--strip`. Sizes and
  crop rectangles count in the stored picture; with `--auto-orient` in the upright one.
- **`resize`**: one of `-w`, `-h` alone keeps the aspect ratio; both fit inside (`fit`), fill and cut
  (`cover`) or stretch (`exact`). It enlarges as well.
- **Alpha** in JPEG, PPM and PGM is laid on white. PGM is gray.
- **`-o` is required**, never `-` for stdout. OUT is replaced only by a complete file; on an error the old
  file is still there. OUT may be INPUT.
- **Paths starting with `-`** go behind `--`. After it everything is a path, `--json` too. What follows
  `-o` is OUT whatever it looks like: `-o --json` writes a file of that name, so never leave OUT out.
- **Limits**: 32,768 pixels a side, 64 MP, 256 MiB decoded. A JPEG that ends early is read as far as it
  goes and the answer has `"truncated":true`.
- Not supported (exit code 1, "not supported"): TIFF, JPEG XL, AVIF, GIF, 12-bit, lossless and arithmetic
  JPEG. An animation gives its first picture.

## JSON

Every object starts with `"schema":"acuens-image/1","version","command","ok"`; `"ok":false` comes with
`"error"`.

| Command | Fields |
| --- | --- |
| `inspect` | `input bytes format width height channels bit_depth colorspace has_alpha progressive animated frame_count orientation dpi_x dpi_y has_exif has_gps has_icc has_xmp has_text icc_offset icc_size camera_make camera_model datetime risks[] blake3` |
| `convert resize compress crop rotate strip` | `input output input_format format width height orientation input_bytes output_bytes saved_percent`; `compress`: `kept_original`; `strip`: `had_exif had_gps had_xmp had_text had_icc`; `convert --sizes`: `sizes[]` |
| `hash` | `input phash dhash blake3`; of two files `second{}`, `phash_distance dhash_distance` |
| `--bench` | `results[]` (`name mp_per_s gate`), `gates_met` |

`risks` holds what `strip` would take away: `gps camera datetime exif xmp text`. `orientation` is that of
INPUT. Distances run from 0 to 64: up to 6 the same picture, from about 20 on different ones.

## Recipes

```sh
# is there anything private in this photo? then a clean copy with the same pixels
acuens-image inspect photo.jpg --json
acuens-image strip photo.jpg -o clean.jpg --json
# a square thumbnail, upright, without metadata
acuens-image resize photo.jpg -o thumb.webp -w 300 -h 300 --mode cover --auto-orient --strip --json
# a favicon from a logo; a small PNG without dithering for flat art
acuens-image convert logo.png -o favicon.ico --sizes 16,32,48,256 --json
acuens-image convert chart.png -o chart-small.png --colors 64 --no-dither --json
```

## C library

`#include "acuens_image.h"`, link `libacuens_image.a libacuens_pack.a`. The header documents everything.

- 0 is success, negative an error (`aimg_strerror`). Free buffers with `aimg_free`, pictures with
  `aimg_image_free`; on an error there is nothing to free.
- `aimg_decode(p, n, NULL, &img)` gives GRAY8, GRAYA8, RGB8 or RGBA8, as the file has it; ask for another
  layout with `aimg_dec_opts.pixfmt`. Rows are `img.stride` bytes apart. Alpha is not premultiplied.
- Start `aimg_enc_opts` with `aimg_enc_opts_init(&o, AIMG_FMT_...)`; metadata is written only when you pass
  it (`icc`, `exif`; read it with `aimg_metadata`).
- Pixel functions make a new picture; `out` may not be `src`. One object, one thread; no global state.

## WebAssembly

`acuens_image.wasm` has no import. `aimg_wasm_alloc`, copy a file in, then `aimg_wasm_decode`, `_encode`,
`_resize`, `_strip` (each answers with the address of six u32: address, bytes, width, height, pixel format,
flags), `_inspect`, `_hash`; 0 is a failure, `aimg_wasm_err()` says which. Read `memory.buffer` again after
every call. `test/wasm_host.mjs` is a complete example.
