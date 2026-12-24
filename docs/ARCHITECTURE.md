# Architecture

About 8,700 lines of C99 in fourteen files, one public header, one dependency: acuens/pack.

| File | What it holds |
| --- | --- |
| `src/aim_internal.h` | shared declarations and small helpers |
| `src/aim_util.c` | allocation (counted and made to fail in test builds), growing buffers, limits, length-limited Huffman codes, pixels as RGBA |
| `src/aim_image.c` | which format a file has; decoding and encoding by format |
| `src/aim_jpeg.c` | JPEG |
| `src/aim_png.c`, `src/aim_quant.c` | PNG over acuens/pack; palettes |
| `src/aim_webp.c`, `src/aim_vp8.c` | the WebP container, alpha and VP8L; VP8 |
| `src/aim_simple.c` | QOI, BMP, ICO / CUR, PPM / PGM / PAM |
| `src/aim_proc.c` | resizing, geometry, pixel formats, perceptual hashes |
| `src/aim_exif.c` | inspecting, EXIF, ICC, removing metadata |
| `src/aim_self.c` | the self-test, part of the library |
| `src/aim_os.c` | memory, files by UTF-8 path, a clock; the only one with system headers |
| `src/aim_wasm.c` | instead of `aim_os.c` for wasm32: `memcpy` and friends, an allocator, calls for JavaScript |
| `src/aim_dep.h` | put in front of acuens/pack's sources when they are compiled |
| `src/aim_cli.c` | the program |

## acuens/pack: used, not copied

Deflate, CRC-32, the PNG row predictors and BLAKE3 are public functions of acuens/pack 1.0.0. `deps.lock`
holds its version, commit, URL and the SHA-256 of the six files used. `./build.sh deps` takes them from
`ACUENS_PACK_DIR`, from the cache in `build/_deps/`, or from the release (at most 2 MB/s, the tarball's
hash first), and checks every file each time. `./build.sh update-deps TAG` moves the lock; for the version
that is locked already it only takes the commit and the tarball's hash from the release, and refuses if a
file differs. `LOCK` in `test/audit.py` names version and commit a second time: change it as well.

The three sources (utilities, hashes, Deflate) are compiled as they are into an archive of their own,
`libacuens_pack.a`; `libacuens_image.a` holds `aim_*.o` only. So a program that links acuens/pack itself
has it once. `aim_dep.h`, included in front of them, gives their allocator a home and leaves out the
dispatcher that would need Zstandard. In the wasm32 module both share one allocator.

`./build.sh audit` checks that the lock and the cache agree, that no function here is a second Deflate, CRC
or predictor, that only `apack_*` is called, and that the archives define nothing of each other's.

## The same bytes everywhere

There is no floating point in the library. The DCTs have 13-bit constants; the resizing weights are exact
polynomials and areas in integers, Lanczos a fixed-point polynomial; costs in the encoders use an integer
logarithm; the sRGB curve is a table. `test/golden.json` holds the hashes of 393 outputs; GCC, Clang,
Windows and Linux are compared with it, and with each other byte for byte.

## Limits come first

A picture's size is read, then checked, then allocated. `aim_check_size` compares width, height, pixels
and bytes with `aimg_limits` in 64 bits; no picture may reach 2 GiB, whatever the limits say, so that row
sums fit a 32-bit `size_t`. Beyond that every format has its own trap:

* **PNG**: the size of the filtered rows is known from the header; IDAT may decompress to exactly that.
* **JPEG**: at most 128 scans; a table, component or band used before it is defined is an error; a file that
  ends early is filled up and flagged, or refused with `AIMG_DEC_STRICT`.
* **WebP**: four transforms, each once; prefix codes must be complete; tables have a total limit; copies may
  not reach before the first pixel; an animation's frame must lie on its canvas.
* **BMP, ICO**: every RLE step is checked against the picture; at most 256 icons.
* **EXIF**: at most eight directories, each read once, every offset checked: loops end.

Every allocation goes through `aim_malloc`, which the tests make fail one after another; every file write
fails once as well. Fuzzing mutates seven groups of files under ASan, UBSan and LSan.

## JPEG

The decoder reads coefficients block by block (all of them first when the file is progressive), then turns
rows of blocks into samples. The inverse DCT, the triangle filter that brings halved chroma back and the
YCbCr tables are the arithmetic that libjpeg made the standard, so pixels are equal to those of djpeg and
Pillow, not just near them. CMYK and YCCK become RGBA, or stay CMYK when asked.

The encoder keeps the quantized coefficients, counts symbols in a first pass, makes Huffman tables of at
most 16 bits for the picture, and writes in a second. Progressive files use the usual ten scans with
tables of their own.

## PNG and palettes

The encoder tries the smallest type without loss: gray of 1 to 8 bits, a palette, gray with alpha, RGB, RGBA.
Predictors are chosen for each row by acuens/pack.

`aim_quant.c` gathers colors into cells of 5, 6, 5 and 4 bits (R, G, B, A) with exact averages, cuts the set
where most of the squared error goes away (Wu's criterion), then moves the colors by k-means. Distances are
taken with premultiplied alpha. Transparent pixels have a color of their own, opaque pixels map to opaque
colors only, and no dithering error crosses a transparent pixel: edges stay clean.

## WebP

**VP8L** decoding is complete. The encoder tries a palette when there are at most 256 colors, else green
subtracted from red and blue with a predictor for each tile, and pictures with long runs without one; the
smallest wins. Matches come from hash chains; the way through them is found by dynamic programming with the
costs of the codes of the round before. The color cache's size is chosen by cost.

**VP8** decoding covers key frames: segments, all modes, eight partitions, both loop filters. Chroma is brought
to full size as libwebp does it, so pixels are equal. The encoder weighs distortion + lambda * bits for each
macroblock, takes the costs from the picture's own statistics in a second round, and picks the loop filter level
that comes nearest to the original. Alpha is a VP8L picture in an `ALPH` chunk.

## Pixels

Resizing turns stored values into 16-bit linear light, multiplies by alpha, averages in two passes with 24-bit
weights, divides by alpha and goes back through a table. Without the multiplication the color of transparent
pixels would bleed into the edges; without linear light, fine patterns would darken. Against the same thing in
double precision the result differs by at most 1.

pHash takes the 8 x 8 low frequencies of a 32 x 32 gray reduction (exact areas) against their median, dHash the
neighbours in a 9 x 8 one.

## Metadata

`aimg_inspect` walks segments and chunks and reads EXIF in place. `aimg_strip_metadata` copies what a picture
needs and leaves out the rest: unknown blocks and bytes after the end go too. Entropy-coded data is never
touched. A WebP file that needs no `VP8X` afterwards loses it. Of an animation's frames only `ALPH`, `VP8 ` and
`VP8L` are copied; a frame in a frame is an unknown chunk, so nothing goes deeper than one level. Sizes and
padding of chunks come from what was written (`aim_chunk_close`), not from the file that was read.

## Files

A file is written under a random name in its own folder and renamed over the old one when it is complete.
Whatever goes wrong while writing, the old file is still whole and no other is left behind.

## WebAssembly

The same sources without `aim_os.c`, `--target=wasm32 -nostdlib`: no WASI, no import. The allocator keeps freed
blocks in a list by address and merges neighbours; sizes near 4 GiB are refused before they are rounded, so the
top of memory cannot wrap. The stack (256 KiB) comes first in memory, `--stack-first`: running over it traps
instead of writing over the data. `test/wasm_host.mjs` runs every format, and those sizes, in Node.

## Room for more formats

`aimg_detect` knows TIFF, JPEG XL, AVIF and GIF already; decoding them returns `AIMG_ERR_UNSUPPORTED`. A new format
is one file with `aim_NAME_decode(p, n, options, picture)` and, if it writes, `aim_NAME_encode(picture, options,
buffer)`, a case in each switch of `aim_image.c`, its header in `aimg_inspect`, and samples in `test/vectors/`.

* **TIFF** is nearest: the EXIF reader walks the same directories, acuens/pack has Deflate and the TIFF
  predictor, `aim_jpeg.c` has the JPEG inside. LZW, PackBits and CCITT would be new.
* **JPEG XL** and **AVIF** (AV1 key frames in HEIF) each need an entropy coder and transforms larger than all of
  VP8. They would come as separate sources, so that a build, and above all the wasm32 module, can leave them out.
