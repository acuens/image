#!/usr/bin/env python3
"""acuens-image against the programs everybody has: every pixel, both ways.

Reading: files made by Pillow (libjpeg-turbo, libwebp, zlib), by cjpeg and by hand (Adam7, RLE, bit
fields) decode to what Pillow, djpeg or their own numbers say. Writing: what acuens-image writes is
read back by Pillow, djpeg and ffmpeg. Formats without loss must match exactly.

  python -I test/interop_parity.py --cli build/acuens-image [--work build/parity] [--json build/parity.json]
         [--jobs N] [--require-pillow] [--no-4k] [--make-vectors test/vectors]

Needs Pillow and NumPy; without them it says so and passes (test/vectors has a sample of the same
files with the reference's pixels as CRC-32: test_image checks those everywhere). cjpeg / djpeg
(CJPEG, DJPEG) and ffmpeg (FFMPEG) are used when they are found.
"""
import argparse
import base64
import concurrent.futures
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import threading
import time
import zlib

try:
    import numpy as np
    from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageOps, features
except ImportError:
    np = None

LOCK = threading.Lock()
FAILS = []
ROWS = {}
WORK = [""]
CLI = [""]
COUNT = [0]


def check(ok, what):
    with LOCK:
        if not ok:
            FAILS.append(what)
            print("FAIL " + what)
    return ok


def psnr(a, b):
    d = a.astype(np.float64) - b.astype(np.float64)
    m = (d * d).mean()
    return 99.0 if m == 0 else 10 * np.log10(65025 / m)


def record(group, what, got, ref, most=0, mean=None, least=None):
    """got against ref: the largest difference allowed, or the mean and the PSNR"""
    if got is None:
        return check(False, "%s: %s: no picture" % (group, what))
    if got.shape != ref.shape:
        return check(False, "%s: %s: shape %s, want %s" % (group, what, got.shape, ref.shape))
    d = np.abs(got.astype(int) - ref.astype(int))
    p = psnr(got, ref)
    with LOCK:
        r = ROWS.setdefault(group, {"files": 0, "max_diff": 0, "mean_diff": 0.0, "min_psnr": 99.0})
        r["files"] += 1
        r["max_diff"] = max(r["max_diff"], int(d.max()))
        r["mean_diff"] = max(r["mean_diff"], round(float(d.mean()), 4))
        r["min_psnr"] = round(min(r["min_psnr"], float(p)), 2)
    if most is not None:
        return check(d.max() <= most, "%s: %s: differs by up to %d" % (group, what, d.max()))
    return check((mean is None or d.mean() <= mean) and (least is None or p >= least), "%s: %s: mean %.3f, PSNR %.2f dB" % (group, what, d.mean(), p))


# ---------------------------------------------------------------- pictures

def photo(w, h, seed=1):
    """something like a photograph: noise with a natural spectrum, soft shapes"""
    r = np.random.default_rng(seed)
    fy, fx = np.fft.fftfreq(h)[:, None], np.fft.rfftfreq(w)[None]
    amp = 1 / np.maximum(1, np.hypot(fx, fy) * max(w, h)) ** 1.35

    def noise():
        n = np.fft.irfft2(amp * np.exp(2j * np.pi * r.random(amp.shape)), s=(h, w))
        return (n - n.mean()) / max(n.std(), 1e-9)
    a, b, c = noise(), noise(), noise()
    base = Image.fromarray(np.clip(np.stack([a * 50 + b * 18 + 120, a * 52 - b * 8 + c * 4 + 118, a * 46 - c * 20 + 105], 2), 0, 255).astype(np.uint8))
    im = base.copy()
    d = ImageDraw.Draw(im)
    for _ in range(6):
        x, y = int(r.integers(0, w)), int(r.integers(0, h))
        s = int(r.integers(max(2, min(w, h) // 12), max(3, min(w, h) // 4)))
        d.ellipse([x - s, y - s, x + s, y + s], fill=tuple(int(v) for v in r.integers(0, 256, 3)))
    return Image.blend(im, base, .45)


def screen(w, h, seed=2):
    """a page with text and boxes: hard edges, few colors"""
    im = Image.new("RGB", (w, h), (250, 250, 252))
    d, r = ImageDraw.Draw(im), np.random.default_rng(seed)
    d.rectangle([0, 0, w, h // 12], fill=(36, 41, 47))
    d.rectangle([0, h // 12, w // 5, h], fill=(240, 243, 246))
    font = ImageFont.load_default(max(9, h // 40))
    y = h // 10
    while y < h:
        text = " ".join("".join(chr(97 + int(c)) for c in r.integers(0, 26, r.integers(2, 10))) for _ in range(12))
        d.text((w // 5 + 10, y), text, fill=tuple(int(v) for v in r.integers(0, 120, 3)), font=font)
        y += h // 26 + 2
    for i in range(5 if w >= 160 and h >= 100 else 0):
        d.rounded_rectangle([w // 5 * (i % 4) + 20, h // 3 + i * 30, w // 5 * (i % 4) + w // 8, h // 3 + i * 30 + h // 14], 8, fill=tuple(int(v) for v in r.integers(60, 256, 3)))
    return im


def icon(w, h):
    """soft edges on nothing"""
    im = Image.new("RGBA", (w * 4, h * 4), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.ellipse([w * .2, h * .2, w * 3.8, h * 3.8], fill=(30, 120, 220, 255))
    d.polygon([(w * 1.2, h * .8), (w * 3.2, h * 2), (w * 1.2, h * 3.2)], fill=(255, 255, 255, 200))
    return im.resize((w, h), Image.LANCZOS)


def save(im, fmt, **k):
    b = io.BytesIO()
    im.copy().save(b, fmt, **k)  # a copy: Pillow keeps the options in the picture, and threads share these
    return b.getvalue()


def arr(im):
    a = np.asarray(im)
    return (a.astype(np.uint8) if a.dtype != bool else a.astype(np.uint8) * 255) if a.ndim == 3 else a.astype(np.uint8)[:, :, None] * (255 if a.dtype == bool else 1)


def loaded(data, mode=None):
    im = Image.open(io.BytesIO(data))
    im.load()
    return arr(im.convert(mode) if mode else im)


# ---------------------------------------------------------------- files made by hand

def png_file(w, h, depth, kind, rows, plte=b"", trns=b"", interlace=0, extra=()):
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, kind, 0, 0, interlace))
    out += b"".join(chunk(t, d) for t, d in extra)
    if plte:
        out += chunk(b"PLTE", plte)
    if trns:
        out += chunk(b"tRNS", trns)
    z = zlib.compress(rows, 9)
    return out + b"".join(chunk(b"IDAT", z[i:i + 97]) for i in range(0, len(z), 97)) + chunk(b"IEND", b"")


def png_samples(w, h, r):
    """every color type and depth, plain and Adam7, with and without tRNS: (name, file, pixels)"""
    passes = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))
    for kind, ch, depths in (0, 1, (1, 2, 4, 8, 16)), (2, 3, (8, 16)), (3, 1, (1, 2, 4, 8)), (4, 2, (8, 16)), (6, 4, (8, 16)):
        for depth in depths:
            s = r.integers(0, 1 << depth, (h, w, ch))
            pal = r.integers(0, 256, (1 << min(depth, 8), 3)).astype(np.uint8)
            alpha = r.integers(0, 256, len(pal) // 2 + 1).astype(np.uint8)
            top = (1 << depth) - 1
            v = pal[s[:, :, 0]] if kind == 3 else (s >> 8 if depth == 16 else s * 255 // top).astype(np.uint8)
            for inter in (0, 1):
                for key in ((0, 1) if kind in (0, 2, 3) else (0,)):
                    rows = b""
                    for x0, y0, dx, dy in passes if inter else ((0, 0, 1, 1),):
                        sub = s[y0::dy, x0::dx]
                        for row in sub if sub.size else ():
                            bits = "".join(format(int(q), "0%db" % depth) for q in row.ravel())
                            bits += "0" * (-len(bits) % 8)
                            rows += b"\0" + bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))
                    trns, want = b"", v
                    if key and kind == 3:
                        trns = alpha.tobytes()
                        a = np.concatenate([alpha, np.full(256, 255, np.uint8)])[s[:, :, 0]]
                        want = np.dstack([v, a])
                    elif key:
                        trns = b"".join(struct.pack(">H", int(q)) for q in s[0, 0])
                        a = np.where((s == s[0, 0]).all(2), 0, 255).astype(np.uint8)
                        want = np.dstack([v, a])
                    yield ("type%d-%d%s%s" % (kind, depth, "-adam7" if inter else "", "-trns" if key else ""),
                           png_file(w, h, depth, kind, rows, pal.tobytes() if kind == 3 else b"", trns, inter), want)


def bmp_file(w, h, bits, compression, data, palette=b"", masks=b"", head=40, top_down=False):
    info = struct.pack("<IiiHHIIiiII", head, w, -h if top_down else h, 1, bits, compression, len(data), 2835, 2835, len(palette) // 4, 0)
    info += masks if head == 40 else (masks + bytes(16))[:16] + bytes(head - 56)
    off = 14 + len(info) + len(palette)
    return b"BM" + struct.pack("<IHHI", off + len(data), 0, 0, off) + info + palette + data


def bmp_samples(w, h, r):
    pal = r.integers(0, 256, (256, 4)).astype(np.uint8)
    pal[:, 3] = 0
    for bits, runs in (8, 1), (4, 2):
        ix = np.repeat(r.integers(0, 1 << bits, (h, (w + 3) // 4)), 4, 1)[:, :w]
        ix[h // 2] = r.integers(0, 1 << bits, w)
        out = b""
        for y in range(h - 1, -1, -1):
            row = [int(v) for v in ix[y]]
            x = 0
            while x < w:
                n = 1
                while x + n < w and row[x + n] == row[x] and n < 255:
                    n += 1
                if n == 1 and w - x >= 3 and y == h // 2:  # literal pixels
                    n = min(w - x, 254)
                    p = row[x:x + n]
                    q = bytes(p) if bits == 8 else bytes((p[i] << 4 | (p[i + 1] if i + 1 < n else 0)) for i in range(0, n, 2))
                    out += bytes([0, n]) + q + bytes(len(q) & 1)
                else:
                    out += bytes([n, row[x] if bits == 8 else row[x] * 17])
                x += n
            out += b"\0\0"
        yield "rle%d" % bits, bmp_file(w, h, bits, runs, out + b"\0\1", pal[:1 << bits].tobytes()), pal[ix][:, :, 2::-1]
    v = r.integers(0, 65536, (h, w)).astype("<u2")
    i, up = v.astype(int), lambda x, most: x * 255 // most  # as Pillow has it
    v5 = np.dstack([up(i >> 10 & 31, 31), up(i >> 5 & 31, 31), up(i & 31, 31)]).astype(np.uint8)
    v6 = np.dstack([up(i >> 11 & 31, 31), up(i >> 5 & 63, 63), up(i & 31, 31)]).astype(np.uint8)
    rows = lambda a, o: b"".join(a[y].tobytes() + bytes(-a[y].nbytes % 4) for y in (range(h) if o else range(h - 1, -1, -1)))
    yield "rgb555", bmp_file(w, h, 16, 0, rows(v, 0)), v5
    yield "rgb565", bmp_file(w, h, 16, 3, rows(v, 1), masks=struct.pack("<III", 0xF800, 0x7E0, 0x1F), top_down=True), v6
    a = r.integers(0, 256, (h, w, 4)).astype(np.uint8)
    yield "argb-v5", bmp_file(w, h, 32, 3, rows(a[:, :, [2, 1, 0, 3]], 0), masks=struct.pack("<IIII", 0xFF0000, 0xFF00, 0xFF, 0xFF000000), head=124), a


def tool(env, *names):
    return os.environ.get(env) or next((p for p in map(shutil.which, names) if p), None)


def pipe(cmd, data=b"", **k):
    env = dict(os.environ)
    for d in ("cjpeg", "djpeg", "ffmpeg"):  # libraries next to a tool built for this machine
        p = tool(d.upper(), d)
        if p:
            env["PATH"] = os.path.dirname(p) + os.pathsep + env["PATH"]
    p = subprocess.run(cmd, input=data, capture_output=True, timeout=300, env=env, **k)
    return p.stdout if p.returncode == 0 else None


def samples(size, rich):
    """(group, name, extension, file, pixels the reference makes of it)"""
    w, h = size
    p, ic, sc = photo(w, h), icon(w, h), screen(w, h)
    g = p.convert("L")
    tag = "%dx%d" % size

    def jpeg(name, im, **k):
        d = save(im, "JPEG", **dict(dict(quality=85), **k))
        return "read JPEG (Pillow)", "%s-%s" % (name, tag), "jpg", d, loaded(d, "RGBA" if im.mode == "CMYK" else None)
    yield jpeg("420", p, subsampling=2)
    yield jpeg("422", p, subsampling=1)
    yield jpeg("444", p, subsampling=0)
    yield jpeg("gray", g)
    yield jpeg("progressive", p, progressive=True)
    yield jpeg("progressive-444", p, progressive=True, subsampling=0)
    yield jpeg("progressive-gray", g, progressive=True)
    yield jpeg("q30", p, quality=30, optimize=True)
    yield jpeg("q100", p, quality=100)
    yield jpeg("restart", p, restart_marker_blocks=2)
    yield jpeg("progressive-restart", p, progressive=True, restart_marker_rows=1)
    yield jpeg("rgb", p, keep_rgb=True)
    yield jpeg("cmyk", p.convert("CMYK"), quality=90)
    d = save(p.convert("CMYK"), "JPEG", quality=90)
    i = d.index(b"Adobe") + 11
    d = d[:i] + b"\2" + d[i + 1:]
    yield "read JPEG (Pillow)", "ycck-" + tag, "jpg", d, loaded(d, "RGBA")
    cj, dj = tool("CJPEG", "cjpeg"), tool("DJPEG", "djpeg")
    for s in ("1x2", "4x1", "1x4", "4x2", "3x1", "3x2", "2x2,1x2,1x2", "2x2,2x1,1x1", "1x1,2x2,1x1") if rich else ("1x2", "4x1", "3x1", "2x2,2x1,1x1"):  # 1x2: 4:4:0, 4x1: 4:1:1
        for name, more in ("", []), ("-progressive", ["-progressive"]), ("-restart", ["-restart", "2"]):
            if cj and dj and (rich or not name):
                d = pipe([cj, "-quality", "88", "-sample", s] + more, save(p, "PPM"))
                q = d and pipe([dj, "-dct", "int"], d)
                if check(q, "cjpeg / djpeg do not work: %s %s" % (cj, dj)):
                    yield "read JPEG (cjpeg, by djpeg)", "sample-%s%s-%s" % (s.replace(",", "-"), name, tag), "jpg", d, loaded(q)

    for name, im in ("rgb", p), ("gray", g), ("la", ic.convert("LA")), ("rgba", ic), ("p256", p.quantize(256)), ("p16", p.quantize(16)), ("p2", p.quantize(2)), ("bits", p.convert("1")):
        d = save(im, "PNG")
        yield "read PNG (Pillow)", "%s-%s" % (name, tag), "png", d, arr(im.convert("RGB") if im.mode == "P" else im)
    r = np.random.default_rng(w * 100 + h)
    for name, d, v in png_samples(w, h, r):
        yield "read PNG (all types, by hand)", "%s-%s" % (name, tag), "png", d, v
    if w >= 3 and h >= 3:
        for name, d, v in bmp_samples(w, h, r):
            yield "read BMP", "%s-%s" % (name, tag), "bmp", d, v

    for name, im in ("rgb", p), ("gray", g), ("bits", p.convert("1")), ("p256", p.quantize(200)), ("p16", p.quantize(11)):
        yield "read BMP", "%s-%s" % (name, tag), "bmp", save(im, "BMP"), arr(im.convert("RGB"))
    yield "read BMP", "rgba-" + tag, "bmp", save(ic, "BMP"), loaded(save(ic, "BMP"))
    yield "read PPM, PGM", "ppm-" + tag, "ppm", save(p, "PPM"), arr(p)
    yield "read PPM, PGM", "pgm-" + tag, "pgm", save(g, "PPM"), arr(g)
    if "QOI" in Image.SAVE:
        yield "read QOI (Pillow)", "rgb-" + tag, "qoi", save(p, "QOI"), arr(p)
        yield "read QOI (Pillow)", "rgba-" + tag, "qoi", save(ic, "QOI"), arr(ic)

    flat = dict(photo=p, icon=ic, screen=sc, gray=g, p2=p.quantize(2).convert("RGB"), p4=p.quantize(4).convert("RGB"), p13=p.quantize(13).convert("RGB"), p200=p.quantize(200).convert("RGB"), icon30=ic.quantize(30).convert("RGBA"))
    for name, im in flat.items():
        for m, q in ((0, 0), (3, 50), (6, 100)) if rich else ((4, 80),):
            d = save(im, "WEBP", lossless=True, method=m, quality=q, exact=True)
            yield "read WebP lossless", "%s-m%d-%s" % (name, m, tag), "webp", d, loaded(d)
    for name, im in ("photo", p), ("icon", ic), ("screen", sc):
        for q in (0, 10, 50, 85, 100) if rich else (50, 85):
            for m in (0, 4, 6) if rich else (4,):
                d = save(im, "WEBP", quality=q, method=m)
                yield "read WebP lossy", "%s-q%d-m%d-%s" % (name, q, m, tag), "webp", d, loaded(d)
    for q in (0, 50):
        d = save(ic, "WEBP", quality=60, alpha_quality=q)
        yield "read WebP lossy", "alpha-q%d-%s" % (q, tag), "webp", d, loaded(d)
    d = save(ic, "WEBP", save_all=True, append_images=[photo(w, h, 4).convert("RGBA"), ic], duration=100, lossless=True)
    yield "read WebP lossless", "animated-" + tag, "webp", d, loaded(d)


def icon_samples(small):
    """ICO with PNG and with BMP pictures: the largest one; CUR"""
    ic = icon(48, 48) if small else icon(256, 256)
    sizes = [(16, 16), (24, 24)] if small else [(16, 16), (32, 32), (48, 48), (256, 256)]
    for bf in "png", "bmp":
        d = save(ic, "ICO", sizes=sizes, bitmap_format=bf)
        yield "read ICO", bf, "ico", d, loaded(d, "RGBA")
    for m in "P", "1", "L", "RGB":
        for s in 32, 24:  # at 24 Pillow does not pad the rows of the mask it writes, and does not find it again: all opaque
            im = ic.convert("RGB").resize((s, s)).convert(m)
            d = save(im, "ICO", sizes=[(s, s)], bitmap_format="bmp")
            want = loaded(d, "RGBA") if s == 32 else arr(im.convert("RGB").convert("RGBA"))
            yield "read ICO", "dib-%s-%d" % (m, s), "ico", d, want
            if m == "P" and s == 32:
                yield "read ICO", "cursor", "cur", b"\0\0\2" + d[3:], want


# ---------------------------------------------------------------- the program

def path(name):
    return os.path.join(WORK[0], name)


def put(name, data):
    with open(path(name), "wb") as f:
        f.write(data)
    return path(name)


def get(p):
    with open(p, "rb") as f:
        return f.read()


def run(*args):
    with LOCK:
        COUNT[0] += 1
    p = subprocess.run([CLI[0]] + [str(a) for a in args] + ["--json"], capture_output=True, timeout=300)
    try:
        j = json.loads(p.stdout)
    except ValueError:
        j = {"error": "no JSON: %r %r" % (p.stdout[:200], p.stderr[:200])}
    check(p.returncode == 0, "acuens-image %s: %s" % (" ".join(str(a) for a in args)[-150:], j.get("error")))
    return j


def read_pam(data):
    head, body = data.split(b"ENDHDR\n", 1)
    f = dict(line.split(b" ", 1) for line in head.split(b"\n")[1:] if b" " in line)
    w, h, d = int(f[b"WIDTH"]), int(f[b"HEIGHT"]), int(f[b"DEPTH"])
    return np.frombuffer(body, np.uint8).reshape(h, w, d)


def ours(src, *more):
    out = src + ".pam"
    run("convert", src, "-o", out, *more)
    return read_pam(get(out)) if os.path.exists(out) else None


def pam(name, a):
    kind = {1: b"GRAYSCALE", 2: b"GRAYSCALE_ALPHA", 3: b"RGB", 4: b"RGB_ALPHA"}[a.shape[2]]
    return put(name, b"P7\nWIDTH %d\nHEIGHT %d\nDEPTH %d\nMAXVAL 255\nTUPLTYPE %s\nENDHDR\n" % (a.shape[1], a.shape[0], a.shape[2], kind) + a.tobytes())


# ---------------------------------------------------------------- parts

def t_read(sample):
    group, name, ext, data, want = sample
    got = ours(put("%s-%s.%s" % ("".join(c for c in group if c.isalnum()), name, ext), data))
    if "JPEG" in group:
        record(group, name, got, want, most=None, mean=1.5, least=45)
    elif "lossy" in group:
        record(group, name, got, want, most=None, least=42)
    else:
        record(group, name, got, want)


def by_ffmpeg(p, like):
    fmt = {1: "gray", 3: "rgb24", 4: "rgba"}.get(like.shape[2])
    ff = tool("FFMPEG", "ffmpeg")
    if not ff or not fmt:
        return None
    raw = pipe([ff, "-v", "error", "-i", p, "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", fmt, "-"])
    if not check(raw is not None and len(raw) == like.size, "ffmpeg cannot read " + p):
        return None
    return np.frombuffer(raw, np.uint8).reshape(like.shape)


def t_write_exact(item):
    """(name, picture, extension, options): to a format without loss, read by Pillow and ffmpeg"""
    name, im, ext, opts = item
    a = arr(im)
    src = pam("w-%s-%s.pam" % (name, ext + "".join(opts).replace("-", "")), a)
    out = src[:-4] + "." + ext
    run("convert", src, "-o", out, *opts)
    group = "write %s" % {"webp": "WebP lossless", "ppm": "PPM, PGM", "pgm": "PPM, PGM"}.get(ext, ext.upper())
    p = Image.open(out)
    p.load()
    record(group + ", by Pillow", name, arr(p.convert(im.mode)), a)
    if a.shape[2] != 2 and im.width > 8 and ext != "pgm":
        f = by_ffmpeg(out, a)
        if f is not None:
            record(group + ", by ffmpeg", name, f, a)


def t_write_lossy(item):
    """to JPEG or lossy WebP: Pillow reads the pixels acuens-image reads; near the source, and as good as Pillow's own"""
    name, im, ext, q, opts = item
    a = arr(im)
    src = pam("l-%s-%s-%d%s.pam" % (name, ext, q, "".join(opts).replace("-", "")), a)
    out = src[:-4] + "." + ext
    j = run("convert", src, "-o", out, "-q", q, *opts)
    data = get(out)
    p = Image.open(io.BytesIO(data))
    p.load()
    r = arr(p)
    group = "write %s" % ("JPEG" if ext == "jpg" else "WebP lossy")
    record(group + ", by Pillow = by acuens-image", name, r, ours(out), most=None, mean=1.5, least=45)
    dj = tool("DJPEG", "djpeg")
    if ext == "jpg" and dj:
        record(group + ", by djpeg = by acuens-image", name, loaded(pipe([dj, "-dct", "int"], data)), ours(out), most=None, mean=1.5, least=45)
    if im.mode == "RGBA":
        seen = a[:, :, 3] > 0
        record(group + ", alpha", name, r[:, :, 3:], a[:, :, 3:])
        r, a = r[seen][None, :, :3], a[seen][None, :, :3]
    mode = {"420": 2, "422": 1, "444": 0}[opts[opts.index("--subsample") + 1] if "--subsample" in opts else "420"]
    theirs = save(im, "JPEG", quality=q, subsampling=mode) if ext == "jpg" else save(im, "WEBP", quality=q)
    t = loaded(theirs)
    if im.mode == "RGBA":
        t = t[seen][None, :, :3]
    us, them = psnr(r, a), psnr(t, a)
    with LOCK:
        SIZES.append((group, name, q, " ".join(opts), len(data), round(float(us), 2), len(theirs), round(float(them), 2)))
    if q == 85 and name.startswith("photo"):
        record(group + ", quality 85 against the source", name, r, a, most=None, least=34)
    # half the bytes are worth about 6 dB
    check(im.width < 16 or us + 6 * np.log2(len(theirs) / len(data)) >= them - .6, "%s %s q%d: %d bytes, %.2f dB; Pillow's %d, %.2f dB" % (group, name, q, len(data), us, len(theirs), them))
    ff = by_ffmpeg(out, arr(p)) if im.width > 16 and (ext == "webp" or im.mode == "RGB") else None
    if ff is not None:  # its own way from YCbCr to RGB
        record(group + ", by ffmpeg", name, ff, arr(p), most=None, least=30)
    assert j


SIZES = []
TEXT = []


def t_orient(o):
    im = photo(61, 40)
    e = Image.Exif()
    e[0x112] = o
    e[0x10F] = "Acme"
    e[0x110] = "Lens 3"
    e[0x132] = "2026:01:02 03:04:05"
    e.get_ifd(0x8825)[1] = "N"
    e.get_ifd(0x8825)[2] = (52.0, 30.0, 1.0)
    for ext, fmt, k in ("jpg", "JPEG", dict(quality=90, dpi=(72, 144))), ("png", "PNG", dict(dpi=(72, 144))), ("webp", "WEBP", dict(lossless=True)):
        src = put("orient-%d.%s" % (o, ext), save(im, fmt, exif=e, **k))
        i = run("inspect", src)
        check((i["width"], i["height"], i["orientation"], i["has_gps"], i["has_exif"], i["camera_make"], i["camera_model"], i["datetime"]) ==
              (61, 40, o, True, True, "Acme", "Lens 3", "2026:01:02 03:04:05"), "inspect %s: %s" % (src, i))
        check(ext == "webp" or (i["dpi_x"], i["dpi_y"]) == (72, 144), "dpi of %s: %s" % (src, i))
        record("EXIF orientation 1 to 8", "%d-%s" % (o, ext), ours(src, "--auto-orient"), arr(ImageOps.exif_transpose(Image.open(src))))
        # the whole block goes along, turned to 1; and away with --strip
        run("convert", src, "-o", src + ".2." + ext, "--auto-orient")
        x = Image.open(src + ".2." + ext).getexif()
        check(x.get(0x112) == 1 and x.get(0x10F) == "Acme" and x.get_ifd(0x8825).get(1) == "N", "EXIF after --auto-orient: %s" % dict(x))
        run("convert", src, "-o", src + ".3." + ext, "--strip")
        check(not Image.open(src + ".3." + ext).getexif(), "EXIF after --strip")


def t_strip(ext):
    from PIL import ImageCms, PngImagePlugin
    icc = ImageCms.ImageCmsProfile(ImageCms.createProfile("sRGB")).tobytes()
    big = icc + bytes(150000)
    e = Image.Exif()
    e[0x112] = 6
    e.get_ifd(0x8825)[1] = "S"
    xmp = b"<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF/></x:xmpmeta>"
    fmt = {"jpg": "JPEG", "png": "PNG", "webp": "WEBP"}[ext]
    for name, im, k in ("a", photo(90, 70), {}), ("b", icon(90, 70) if ext != "jpg" else photo(90, 70, 3), dict(progressive=True) if ext == "jpg" else dict(lossless=True)):
        if ext == "png":
            t = PngImagePlugin.PngInfo()
            t.add_text("Author", "somebody")
            t.add_itxt("Comment", "a place", zip=True)
            k = dict(pnginfo=t)
        elif ext == "jpg":
            k = dict(k, comment=b"a comment", xmp=xmp)
        else:
            k = dict(k, xmp=xmp)
        for profile in icc, big:
            data = save(im, fmt, exif=e, icc_profile=profile, **k)
            src = put("strip-%s-%d.%s" % (name, len(profile), ext), data)
            i = run("inspect", src)
            check(i["has_icc"] and i["has_gps"] and i["has_exif"] and (i["has_text"] or ext == "webp"), "inspect %s: %s" % (src, i))
            for keep in [], ["--keep-icc"]:
                out = src + (".keep." if keep else ".bare.") + ext
                run("strip", src, "-o", out, *keep)
                s = get(out)
                p = Image.open(io.BytesIO(s))
                p.load()
                left = [x for x in ("exif", "xmp", "comment", "Author", "Comment") if p.info.get(x)]
                check(not left and not p.getexif() and (p.info.get("icc_profile") == profile if keep else "icc_profile" not in p.info), "%s keeps %s" % (out, left))
                check(b"somebody" not in s and b"xmpmeta" not in s and b"Exif" not in s, "%s: metadata in the bytes" % out)
                record("strip: the same pixels", "%s-%s" % (name, ext), arr(p), loaded(data))
                j = run("inspect", out)
                check(not (j["has_exif"] or j["has_gps"] or j["has_xmp"] or j["has_text"]) and j["has_icc"] == bool(keep), "inspect %s: %s" % (out, j))
            # a profile goes through a conversion whole
            run("convert", src, "-o", src + ".icc.png")
            check(Image.open(src + ".icc.png").info.get("icc_profile") == profile, "convert loses the profile of " + src)


def kernel(f, x):
    x = np.abs(x)
    if f == "lanczos3":
        return np.where(x < 3, np.sinc(x) * np.sinc(x / 3), 0)
    if f == "bilinear":
        return np.maximum(0, 1 - x)
    b, c = {"mitchell": (1 / 3, 1 / 3), "catmull": (0, .5)}[f]
    return np.where(x < 1, ((12 - 9 * b - 6 * c) * x ** 3 + (-18 + 12 * b + 6 * c) * x ** 2 + (6 - 2 * b)) / 6,
                    np.where(x < 2, ((-b - 6 * c) * x ** 3 + (6 * b + 30 * c) * x ** 2 + (-12 * b - 48 * c) * x + (8 * b + 24 * c)) / 6, 0))


def weights(n, m, f):
    j = np.arange(n)[None]
    if f == "box":
        lo = np.arange(m)[:, None] * n / m
        w = np.clip(np.minimum(lo + n / m, j + 1) - np.maximum(lo, j), 0, None)
    else:
        w = kernel(f, (j + .5 - (np.arange(m)[:, None] + .5) * n / m) / max(1, n / m))
    return w / w.sum(1, keepdims=True)


def t_resize(item):
    """against the same mathematics in floating point: within one step of 255"""
    name, a, f, w, h, srgb = item
    x = a / 255.
    al = x[:, :, 3:] if a.shape[2] == 4 else np.ones(x.shape[:2] + (1,))
    c = x[:, :, :3]
    if not srgb:
        c = np.where(c <= .04045, c / 12.92, ((c + .055) / 1.055) ** 2.4)
    v = np.concatenate([c * al, al], 2)
    v = np.einsum("ij,jkc->ikc", weights(a.shape[0], h, f), v)
    v = np.einsum("ij,kjc->kic", weights(a.shape[1], w, f), v)
    al = np.clip(v[:, :, 3:], 0, 1)
    c = np.where(al > 0, np.clip(v[:, :, :3], 0, al) / np.maximum(al, 1e-9), 0)
    if not srgb:
        c = np.where(c <= .0031308, c * 12.92, 1.055 * np.maximum(c, 1e-12) ** (1 / 2.4) - .055)
    want = np.floor((np.concatenate([c, al], 2) if a.shape[2] == 4 else c) * 255 + .5)
    src = pam("r-%s-%s-%d-%d-%d.pam" % (name, f, w, h, srgb), a)
    run("resize", src, "-o", src + ".pam", "-w", w, "-h", h, "--mode", "exact", "--filter", f, *(["--srgb-space"] if srgb else []))
    got = read_pam(get(src + ".pam"))
    if a.shape[2] == 4:  # a color hardly there has few digits
        got = np.where(want[:, :, 3:] > 40, got, want)
    record("resize against floating point", src, got, want.astype(np.uint8), most=1)


def t_quantize(item):
    name, im = item
    a = arr(im)
    src = pam("q-%s.pam" % name, a)
    full, small, plain = src + ".full.png", src + ".256.png", src + ".plain.png"
    run("convert", src, "-o", full)
    run("convert", src, "-o", small, "--colors", 256)
    run("convert", src, "-o", plain, "--colors", 256, "--no-dither")
    n = [len(get(p)) for p in (full, small, plain)]
    p = Image.open(small)
    p.load()
    soft = lambda v: np.asarray(Image.fromarray(v).filter(ImageFilter.GaussianBlur(1.2)))
    r = arr(p.convert(im.mode))
    TEXT.append("PNG with 256 colors, %-7s %8d -> %7d bytes (-%.1f%%), without dithering %7d (-%.1f%%); PSNR %.2f dB, seen from a distance %.2f dB" % (
        name + ":", n[0], n[1], 100 - 100 * n[1] / n[0], n[2], 100 - 100 * n[2] / n[0], psnr(r, a), psnr(soft(r), soft(a))))
    check(p.mode == "P" and psnr(r, a) >= 30, "%s with 256 colors: %s, %.2f dB" % (name, p.mode, psnr(r, a)))
    if name == "photo":
        check(n[1] <= .4 * n[0], "a photograph with 256 colors has %d of %d bytes" % (n[1], n[0]))


def t_optimize(item):
    name, im, q = item
    src = pam("o-%s-%d.pam" % (name, q), arr(im))
    run("convert", src, "-o", src + ".jpg", "-q", q)
    run("convert", src, "-o", src + ".p.jpg", "-q", q, "--progressive")
    std, n, prog = len(save(im, "JPEG", quality=q)), len(get(src + ".jpg")), len(get(src + ".p.jpg"))
    theirs = len(save(im, "JPEG", quality=q, optimize=True))
    TEXT.append("JPEG q%d, %-7s standard tables %7d, optimized %7d (-%.1f%%; Pillow's optimize %7d), progressive %7d (-%.1f%%) bytes" % (
        q, name + ":", std, n, 100 - 100 * n / std, theirs, prog, 100 - 100 * prog / std))
    check(n < std and n <= theirs * 1.001 + 64, "optimized tables: %s has %d bytes, Pillow's %d" % (name, n, theirs))


def t_4k(ext):
    im = photo(3840, 2160, 9)
    if ext == "webp":
        d = ImageDraw.Draw(im)
        d.rectangle([0, 1080, 3840, 2160], fill=(240, 240, 238))
        for i in range(0, 1000, 25):
            d.text((40, 1100 + i), "the quick brown fox jumps over the lazy dog " * 12, fill=(20, 20, 30))
    a = arr(im)
    src = pam("4k-%s.pam" % ext, a)
    out = src[:-4] + "." + ext
    t = time.monotonic()
    run("convert", src, "-o", out, *(["--lossless"] if ext == "webp" else ["-q", "85"] if ext in ("jpg", "lossy.webp") else []))
    t = time.monotonic() - t
    r = loaded(get(out))
    u = time.monotonic()
    mine = ours(out)
    u = time.monotonic() - u
    if ext in ("jpg", "lossy.webp"):
        record("4K, lossy: by Pillow = by acuens-image", ext, r, mine, most=None, least=45)
        check(psnr(r, a) >= 34, "4K %s: %.2f dB" % (ext, psnr(r, a)))
    else:
        record("4K, lossless: by Pillow, by acuens-image", ext, r, a)
        record("4K, lossless: by Pillow, by acuens-image", ext, mine, a)
    TEXT.append("4K %-10s %9d bytes, %.1f s to write, %.1f s to read (whole processes, others running)" % (ext, len(get(out)), t, u))


def t_hash(_):
    pictures = [photo(320, 240, s) for s in (1, 5, 6)] + [screen(320, 240), icon(320, 240).convert("RGB")]
    files = []
    for i, im in enumerate(pictures):
        files.append(put("hash-%d.png" % i, save(im, "PNG")))
        near = [put("hash-%d-q30.jpg" % i, save(im, "JPEG", quality=30)), put("hash-%d-half.webp" % i, save(im.resize((160, 120), Image.LANCZOS), "WEBP", quality=70))]
        for n in near:
            j = run("hash", files[-1], n)
            check(j["phash_distance"] <= 6 and j["dhash_distance"] <= 6, "%s is not near: %s" % (n, j))
    least = 64
    for i in range(len(files)):
        for k in range(i):
            j = run("hash", files[i], files[k])
            least = min(least, j["phash_distance"])
            check(j["phash_distance"] >= 20, "%s and %s are near: %s" % (files[i], files[k], j["phash_distance"]))
    TEXT.append("pHash: the same picture (JPEG q30, WebP at half size) within 6, different pictures at least %d of 64 apart" % least)


def t_icon(_):
    src = pam("favicon.pam", arr(icon(300, 200)))
    run("convert", src, "-o", src + ".ico", "--sizes", "16,32,48,256")
    im = Image.open(src + ".ico")
    check(sorted(im.info["sizes"]) == [(16, 16), (32, 32), (48, 48), (256, 256)], "sizes of the icon: %s" % im.info["sizes"])
    for s in (16, 256):
        im = Image.open(src + ".ico")
        im.size = (s, s)
        im.load()
        a = arr(im.convert("RGBA"))
        check(a.shape == (s, s, 4) and a[0, 0, 3] == 0 and a[s // 2, s // 2, 3] >= 190 and not a[:s // 8, :, 3].any(), "icon of %d: not centered" % s)
    record("write ICO, by Pillow", "favicon", a, ours(src + ".ico"))


def webp_samples():
    """lossless files big enough for libwebp to use every transform, cache and block-wise prefix codes; every alpha filter; odd animations"""
    p, ic = photo(96, 80, 3).filter(ImageFilter.GaussianBlur(1)), icon(72, 60)
    two = Image.new("RGB", (150, 90), (200, 210, 220))
    two.paste(screen(300, 180).crop((60, 0, 150, 90)), (0, 0))
    two.paste(photo(60, 90, 5), (90, 0))
    for name, im, k in ("blur", p, dict(method=6, quality=100)), ("halves", two, dict(method=6, quality=100)), ("halves-fast", two, dict(method=2, quality=40)), ("icon72", ic, dict(method=6, quality=90)):
        d = save(im, "WEBP", lossless=True, exact=True, **k)
        yield "read WebP lossless", name, "webp", d, loaded(d)
    d = save(two, "WEBP", quality=40, method=6)
    yield "read WebP lossy", "halves", "webp", d, loaded(d)
    # the alpha plane uncompressed, by each filter
    base = save(ic, "WEBP", quality=50)
    at = base.index(b"ALPH")
    old = struct.unpack("<I", base[at + 4:at + 8])[0]
    a = np.asarray(ic)[:, :, 3].astype(int)
    left = np.hstack([np.vstack([[[0]], a[:-1, :1]]), a[:, :-1]])
    up = np.vstack([np.hstack([[[0]], a[:1, :-1]]), a[:-1]])
    corner = np.zeros_like(a)
    corner[1:, 1:] = a[:-1, :-1]
    grad = np.clip(left + up - corner, 0, 255)
    grad[0], grad[1:, 0] = left[0], up[1:, 0]
    for f, guess in enumerate((np.zeros_like(a), left, up, grad)):
        plane = bytes([f << 2]) + ((a - guess) & 255).astype(np.uint8).tobytes()
        d = base[:at] + b"ALPH" + struct.pack("<I", len(plane)) + plane + bytes(len(plane) & 1) + base[at + 8 + old + (old & 1):]
        d = d[:4] + struct.pack("<I", len(d) - 8) + d[8:]
        yield "read WebP lossy", "alpha-filter%d" % f, "webp", d, loaded(d)


# VP8 with a sharp loop filter (3 and 7) and other filter levels for some macroblocks, which libwebp's
# encoder never writes: made with a changed copy of the encoder in src/aim_vp8.c, photographs of 33 x 31
SHARP = (
    "UklGRmoBAABXRUJQVlA4IF0BAACwBwCdASohAB8ABt8WI4DQABOt0RoFQVowrNMo6dAtSCN0WilZHaSjOfh/5YLCHJ0K3cRHb+dqFNOrsOQT7UAthI+FhUXgAP7Ocf5pziMH7L1/IzcnTkWBtTPKrE"
    "hlzxJaVALz46kumAIABF9iS+gFqTpfRCKsL1FsWsv9AsaYAD4rAhoNxRyQ7VfdZKb85facOC+XqWbi/wswpkygvhLOm5DyYPFeMgcoLlciQoKKS0ovZQEQochB0Gl8lpiY143Ydn0+PqEbFl9Jwr8D"
    "SgVLUeQLFe0XXemj1wOi1HXCAMW2Qg6oH4CH55fjdczat0pJ/7+DfqifsTY1gG/7RYMeexvwNlR/+v2NOVDz4V+ILsC6BXT78BwJNUrdlxmbXYl6QuooATpuoT/TWB3ky+DQHpRrCsqUxso39XZe9u"
    "HwGMLr1eE3Wp2YEZAzTRJPF+j4v9I5BSIcggsWAAAAAA==",
    "UklGRmoBAABXRUJQVlA4IF0BAACwBwCdASohAB8ABv8AKgDQABOt0RoFQVowrNMo6dAtSCN0WilZHaSjOfh/5YLCHJ0K3cRHb+dqFNOrsOQT7UAthI+FhUXgAP7Ocf5pziMH7L1/IzcnTkWBtTPKrE"
    "hlzxJaVALz46kumAIABF9iS+gFqTpfRCKsL1FsWsv9AsaYAD4rAhoNxRyQ7VfdZKb85facOC+XqWbi/wswpkygvhLOm5DyYPFeMgcoLlciQoKKS0ovZQEQochB0Gl8lpiY143Ydn0+PqEbFl9Jwr8D"
    "SgVLUeQLFe0XXemj1wOi1HXCAMW2Qg6oH4CH55fjdczat0pJ/7+DfqifsTY1gG/7RYMeexvwNlR/+v2NOVDz4V+ILsC6BXT78BwJNUrdlxmbXYl6QuooATpuoT/TWB3ky+DQHpRrCsqUxso39XZe9u"
    "HwGMLr1eE3Wp2YEZAzTRJPF+j4v9I5BSIcggsWAAAAAA==")


def odd_samples():
    """what the usual writers never write"""
    for i, s in enumerate(SHARP):
        d = base64.b64decode(s)
        yield "read WebP lossy", "sharp%d" % i, "webp", d, loaded(d)
    p, ic = photo(21, 13), icon(12, 7)
    # a frame somewhere in a larger canvas, an odd chunk and XMP around it
    for name, k in ("ll", dict(lossless=True, exact=True)), ("lossy", dict(quality=70)):
        f = save(ic, "WEBP", **k)
        body = f[12:] if f[12:16] == b"VP8L" else f[f.index(b"ALPH"):]
        u24 = lambda *v: b"".join(struct.pack("<I", x)[:3] for x in v)
        chunk = lambda t, b: t + struct.pack("<I", len(b)) + b + bytes(len(b) & 1)
        d = chunk(b"VP8X", bytes([0x16, 0, 0, 0]) + u24(29, 16)) + chunk(b"ANIM", bytes(6)) + chunk(b"odd ", b"abc")
        d += chunk(b"ANMF", u24(4, 3, 11, 6, 100) + b"\2" + body) + chunk(b"ANMF", u24(0, 0, 11, 6, 100) + b"\0" + body) + chunk(b"XMP ", b"<x/>")
        d = b"RIFF" + struct.pack("<I", len(d) + 4) + b"WEBP" + d
        yield "read WebP " + ("lossless" if name == "ll" else "lossy"), "part-of-canvas", "webp", d, loaded(d)
    d = save(p, "WEBP", quality=70)  # alpha promised, but none there
    d = b"RIFF" + struct.pack("<I", len(d) + 10) + b"WEBPVP8X\x0a\0\0\0\x10\0\0\0" + struct.pack("<I", 20)[:3] + struct.pack("<I", 12)[:3] + d[12:]
    yield "read WebP lossy", "alpha-promised", "webp", d, loaded(d, "RGBA")
    d = save(p, "PNG", save_all=True, append_images=[ImageOps.flip(p)], duration=50)
    yield "read PNG (Pillow)", "animated", "png", d, arr(p)
    r = np.random.default_rng(77)
    pal = r.integers(0, 256, (16, 3)).astype(np.uint8)
    ix = r.integers(0, 16, (6, 9))
    d = b"".join(bytes(int(a) << 4 | int(b) for a, b in zip(row[::2], list(row[1::2]) + [0])) + bytes(3) for row in ix[::-1])
    d = b"BM" + struct.pack("<IHHIIHHHH", 26 + 48 + len(d), 0, 0, 74, 12, 9, 6, 1, 4) + pal[:, ::-1].tobytes() + d
    yield "read BMP", "os2", "bmp", d, pal[ix]
    v = np.zeros((6, 9), int)  # RLE with jumps: what is jumped over has color 0
    v[5, 2:5], v[3, 6:8], v[0, 8] = 3, 9, 14
    d = b"\0\2\2\0\3\3\0\2\1\2\2\x09\0\2\0\3\1\x0e\0\1"
    pal4 = np.hstack([pal[:, ::-1], np.zeros((16, 1), np.uint8)]).astype(np.uint8)
    yield "read BMP", "rle-jumps", "bmp", bmp_file(9, 6, 8, 1, d, pal4.tobytes()), pal[v]
    for most in 100, 255, 1023, 65535:
        q = r.integers(0, most + 1, (5, 7, 3))
        want = ((q * 255 + most // 2) // most).astype(np.uint8)
        yield "read PPM, PGM", "max%d" % most, "ppm", b"P6 # a comment\n#another\n7 5\n%d\n" % most + q.astype(">u2" if most > 255 else np.uint8).tobytes(), want
        yield "read PPM, PGM", "max%d" % most, "pgm", b"P5\t7\n#\n5 %d\n" % most + q[:, :, 0].astype(">u2" if most > 255 else np.uint8).tobytes(), want[:, :, :1]


def make_vectors(folder):
    """the small files of test/vectors: names, sizes, channels, CRC-32 of the pixels the references make"""
    lines = []
    for f in os.listdir(folder):
        os.remove(os.path.join(folder, f))
    for group, name, ext, data, want in list(samples((21, 13), False)) + list(icon_samples(True)) + list(webp_samples()) + list(odd_samples()):
        name = "%s-%s" % (group.split()[1].strip(",").lower(), name.replace("-21x13", ""))
        if "webp" in group.lower():
            name = name.replace("webp-", "webp-" + ("ll-" if "lossless" in group else "lossy-"))
        with open(os.path.join(folder, name + "." + ext), "wb") as f:
            f.write(data)
        lines.append("%s.%s %d %d %d %08x" % (name, ext, want.shape[1], want.shape[0], want.shape[2], zlib.crc32(np.ascontiguousarray(want).tobytes())))
    with open(os.path.join(folder, "index.txt"), "w", newline="\n") as f:
        f.write("# file, width, height, channels, CRC-32 of the pixels as Pillow %s (libjpeg-turbo %s, libwebp %s),\n# djpeg or the file's maker have them: test/interop_parity.py --make-vectors\n" % (
            Image.__version__, features.version("jpg"), features.version("webp")))
        f.write("\n".join(sorted(lines)) + "\n")
    print("%d vectors, %d bytes" % (len(lines), sum(os.path.getsize(os.path.join(folder, f)) for f in os.listdir(folder))))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli")
    ap.add_argument("--work", default="build/parity")
    ap.add_argument("--json")
    ap.add_argument("--jobs", type=int, default=max(2, min(12, (os.cpu_count() or 4) - 2)))
    ap.add_argument("--require-pillow", action="store_true")
    ap.add_argument("--no-4k", action="store_true")
    ap.add_argument("--make-vectors")
    o = ap.parse_args()
    if np is None:
        print("interop_parity: %s (no Pillow and NumPy here; test/vectors has their pixels)" % ("FAIL" if o.require_pillow else "skipped"))
        return int(o.require_pillow)
    np.seterr(all="ignore")
    Image.init()
    if o.make_vectors:
        make_vectors(o.make_vectors)
        return 0
    start = time.monotonic()
    CLI[0] = os.path.abspath(o.cli)
    WORK[0] = os.path.abspath(o.work)
    shutil.rmtree(WORK[0], ignore_errors=True)
    os.makedirs(WORK[0])
    p, sc, ic = photo(640, 427), screen(640, 427), icon(256, 256)
    jobs = []
    if not o.no_4k:
        jobs += [(t_4k, x) for x in ("webp", "png", "lossy.webp", "jpg")]
    jobs += [(t_strip, x) for x in ("jpg", "png", "webp")] + [(t_hash, 0), (t_icon, 0)] + [(t_orient, i) for i in range(1, 9)]
    jobs += [(t_quantize, x) for x in (("photo", p), ("screen", sc), ("icon", ic))]
    jobs += [(t_optimize, x) for x in (("photo", p, 85), ("photo", p, 50), ("photo", p, 25), ("screen", sc, 85), ("icon", ic.convert("RGB"), 85), ("photo2", photo(1024, 683, 7), 85))]
    for name, a in ("rgb", arr(photo(150, 100))), ("rgba", arr(icon(128, 97))):
        jobs += [(t_resize, (name, a, f, w, h, s)) for f in ("lanczos3", "mitchell", "catmull", "box", "bilinear") for w, h in ((75, 50), (151, 37), (250, 333), (1, 1)) for s in (0, 1)]
    for size in (1, 1), (3, 5), (17, 33), (100, 61), (160, 120):
        q, i, s = photo(*size), icon(*size), screen(*size)
        exact = dict(photo=q, icon=i, screen=s, gray=q.convert("L"), la=i.convert("LA"), p4=q.quantize(4).convert("RGB"), p200=q.quantize(200).convert("RGB"), ip9=i.quantize(9).convert("RGBA"))
        for name, im in exact.items():
            n = "%s-%dx%d" % ((name,) + size)
            jobs += [(t_write_exact, (n, im, "png", ["--level", lv])) for lv in ("0", "6", "9")] + [(t_write_exact, (n, im, "webp", ["--lossless"]))]
            if name in ("photo", "icon", "gray"):
                jobs += [(t_write_exact, (n, im, x, [])) for x in ("bmp", "qoi")] if name != "gray" else [(t_write_exact, (n, im, "pgm", []))]
            if name == "photo":
                jobs.append((t_write_exact, (n, im, "ppm", [])))
    for name, im in ("photo", p), ("photo2", photo(500, 333, 7).filter(ImageFilter.GaussianBlur(1))), ("screen", sc), ("tiny", photo(9, 5)):
        for q in 50, 85, 95:
            jobs += [(t_write_lossy, (name, im, "jpg", q, k)) for k in ([], ["--progressive"], ["--subsample", "422"], ["--subsample", "444", "--progressive"])]
            jobs.append((t_write_lossy, (name, im, "webp", q, [])))
    jobs += [(t_write_lossy, ("icon", ic, "webp", q, [])) for q in (50, 85)] + [(t_write_lossy, ("gray", p.convert("L"), "jpg", 85, []))]

    def guarded(job):
        try:
            job[0](job[1])
        except Exception as e:  # noqa: BLE001 - a failure with a name instead of the end of the run
            check(False, "%s %s: %s: %s" % (job[0].__name__, str(job[1])[:80], type(e).__name__, e))
    with concurrent.futures.ThreadPoolExecutor(o.jobs) as pool:
        done = [pool.submit(guarded, j) for j in jobs]
        for size in (1, 1), (5, 5), (16, 16), (17, 33), (160, 120):
            done += [pool.submit(guarded, (t_read, s)) for s in samples(size, True)]
        done += [pool.submit(guarded, (t_read, s)) for s in list(icon_samples(False)) + list(webp_samples()) + list(odd_samples())]
        for d in done:
            d.result()
    print("Pillow %s, libjpeg-turbo %s, libwebp %s, cjpeg/djpeg %s, ffmpeg %s" % (
        Image.__version__, features.version("jpg"), features.version("webp"), "yes" if tool("DJPEG", "djpeg") else "no", "yes" if tool("FFMPEG", "ffmpeg") else "no"))
    print("%-52s %5s %8s %9s %9s" % ("", "files", "max diff", "mean diff", "min PSNR"))
    for k in sorted(ROWS):
        r = ROWS[k]
        print("%-52s %5d %8d %9.3f %9s" % (k, r["files"], r["max_diff"], r["mean_diff"], "exact" if r["min_psnr"] >= 99 else "%.2f" % r["min_psnr"]))
    for s in sorted(SIZES):
        if s[1] in ("photo", "screen", "icon"):
            print("%-17s %-7s q%-3d %-31s %7d bytes %.2f dB; Pillow %7d bytes %.2f dB" % s)
    print("\n".join(sorted(TEXT)))
    if o.json:
        with open(o.json, "w", newline="\n") as f:
            json.dump({"matrix": ROWS, "sizes": SIZES, "notes": sorted(TEXT), "failures": FAILS}, f, indent=1)
    print("interop_parity: %d pictures compared in %d runs of the program, %d failures, %.0f s" % (sum(r["files"] for r in ROWS.values()), COUNT[0], len(FAILS), time.monotonic() - start))
    if not FAILS:
        shutil.rmtree(WORK[0], ignore_errors=True)
    return int(bool(FAILS))


if __name__ == "__main__":
    sys.exit(main())
