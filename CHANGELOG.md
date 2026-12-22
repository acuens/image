# Changelog

All notable user-facing changes to this project are documented here.

## v1.0.0

- **Initial release**: picture files, pixels, metadata and perceptual hashes in pure C99; acuens/pack
  1.0.0 is the only dependency. One static library, one header, one CLI of about 220 KB, and the same
  sources as a wasm32 module of about 158 KB with no import.
- **JPEG** both ways: baseline and progressive, any sampling factors, gray, RGB, CMYK and YCCK; pixels
  equal to libjpeg's; optimized Huffman tables by default.
- **PNG** both ways: every type and depth, Adam7, the smallest lossless type, and palettes of 2 to 256
  colors with alpha and Floyd-Steinberg dithering.
- **WebP** both ways: VP8L, VP8 and alpha; pixels equal to libwebp's; the first picture of an animation.
- **QOI, BMP, ICO / CUR, PPM / PGM / PAM** both ways; favicons of several sizes from one picture.
- **strip** takes EXIF, GPS, XMP, IPTC, comments and text out of JPEG, PNG and WebP and leaves the coded
  picture as it is; **inspect** reports them without decoding.
- **resize** in linear light with premultiplied alpha and six filters; crop, rotate, flip, pad, EXIF
  orientation, pixel formats.
- **pHash, dHash** and their distance; BLAKE3 of the file.
- **Reproducible output**: the same bytes from every compiler and system.
