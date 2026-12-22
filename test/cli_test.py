#!/usr/bin/env python3
"""The acuens-image command line: every command, --json anywhere, exit codes 0 / 1 / 2, limits,
damaged files, files that stay whole; and the same bytes from every build: each output against
test/golden.json (one file for all systems and compilers) and against a second build (--cli2).

  python -I test/cli_test.py --cli build/acuens-image [--cli2 build/acuens-image-alt] [--work build/cli]
                             [--vectors test/vectors] [--golden test/golden.json] [--update-golden] [--jobs N]
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import threading
import zlib

LOCK = threading.Lock()
CHECKS = [0]
FAILS = []
CLI = [""]
WORK = [""]
VECTORS = [""]


def check(ok, what):
    with LOCK:
        CHECKS[0] += 1
        if not ok:
            FAILS.append(what)
            print("FAIL " + what)
    return ok


def run(*args, cli=None, cwd=None):
    p = subprocess.run([cli or CLI[0]] + [str(a) for a in args], stdin=subprocess.DEVNULL, capture_output=True, timeout=300, cwd=cwd)
    return p.returncode, p.stdout, p.stderr


def no_dup(pairs):
    d = dict(pairs)
    assert len(d) == len(pairs), "a key twice"
    return d


def answer(rc, out, err, want, what):
    """one RFC 8259 object on one line and nothing on stderr"""
    try:
        text = out.decode("utf-8")
        assert text.endswith("}\n") and text.count("\n") == 1 and "\r" not in text and err == b"" and not any(ord(c) < 32 for c in text[:-1])
        j = json.loads(text, object_pairs_hook=no_dup, parse_constant=lambda c: 1 / 0)
        assert list(j)[:4] == ["schema", "version", "command", "ok"] and j["schema"] == "acuens-image/1" and j["version"] == "1.0.0"
        assert j["ok"] is (rc == 0) and ("error" in j) == (rc != 0) and (rc == 0 or (isinstance(j["error"], str) and j["error"]))
    except (AssertionError, ValueError, ZeroDivisionError, UnicodeDecodeError) as e:
        check(False, "%s: exit %d, %r, stderr %r: %s" % (what, rc, out[:300], err[:200], e))
        return {}
    check(rc == want, "%s: exit %d, want %d: %s" % (what, rc, want, j.get("error", "")))
    return j


def ask(*args, want=0, cli=None, cwd=None):
    """with --json; the object"""
    return answer(*run(*args, "--json", cli=cli, cwd=cwd), want, " ".join(str(a) for a in args)[-160:])


def lines(out):
    """the words of each line of an answer for people"""
    return [ln.split() for ln in out.splitlines()]


def path(*names):
    p = os.path.join(WORK[0], *names)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    return p


def write(p, data):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data)
    return p


def read(p):
    with open(p, "rb") as f:
        return f.read()


def vector(name):
    return os.path.join(VECTORS[0], name)


# ---------------------------------------------------------------- pictures, the same on every system

def mix(x, y, s):
    h = (x * 374761393 + y * 668265263 + s * 2246822519) & 0xFFFFFFFF
    h = (h ^ h >> 13) * 1274126177 & 0xFFFFFFFF
    return h ^ h >> 16


def picture(kind, w, h):
    """PAM: photo (RGB), screen (RGB), icon (RGBA), gray"""
    out = bytearray()
    cell = 23
    for y in range(h):
        fy = y % cell
        row = [[[mix(x, y // cell + k, c) & 255 for x in range(w // cell + 2)] for k in (0, 1)] for c in range(3)] if kind in ("photo", "gray") else None
        for x in range(w):
            if row:
                i, fx = x // cell, x % cell
                v = [((r[0][i] * (cell - fx) + r[0][i + 1] * fx) * (cell - fy) + (r[1][i] * (cell - fx) + r[1][i + 1] * fx) * fy) * 7 // (8 * cell * cell) + (mix(x, y, 9) & 15) for r in row]
                out += bytes(v[:1] if kind == "gray" else v)
            elif kind == "screen":
                ink = y // 9 % 3 and x > w // 6 and mix(x // 2, y // 3, 1) & 3 == 0
                out += bytes((20, 29, 60) if ink else (225, 228, 230) if x < w // 6 else (250, 250, 252))
            else:
                r = (2 * x - w) ** 2 * 255 // (w * w) + (2 * y - h) ** 2 * 255 // (h * h)
                out += bytes((x * 255 // w, y * 255 // h, 90, 0 if r > 255 else (255 - r) * 4 if r > 200 else 255))
    depth, name = {"gray": (1, b"GRAYSCALE"), "icon": (4, b"RGB_ALPHA")}.get(kind, (3, b"RGB"))
    return b"P7\nWIDTH %d\nHEIGHT %d\nDEPTH %d\nMAXVAL 255\nTUPLTYPE %s\nENDHDR\n" % (w, h, depth, name) + bytes(out)


def pixels(p):
    """width, height, channels and bytes of any picture, by way of PAM"""
    out = path("pixels", "%s-%d.pam" % (os.path.basename(p), threading.get_ident()))
    ask("convert", p, "-o", out)
    head, body = read(out).split(b"ENDHDR\n", 1)
    f = dict(x.split(b" ", 1) for x in head.split(b"\n")[1:] if b" " in x)
    return int(f[b"WIDTH"]), int(f[b"HEIGHT"]), int(f[b"DEPTH"]), body


def exif(orientation=6):
    """little-endian EXIF with make, orientation, a date and a position"""
    e = struct.pack("<2sHIH", b"II", 42, 8, 4)
    e += struct.pack("<HHII", 0x10F, 2, 5, 62) + struct.pack("<HHIHH", 0x112, 3, 1, orientation, 0) + struct.pack("<HHII", 0x132, 2, 20, 67) + struct.pack("<HHII", 0x8825, 4, 1, 88) + bytes(4)
    return e + b"Acme\0" + b"2026:01:02 03:04:05\0\0" + struct.pack("<HHHI4s", 1, 1, 2, 2, b"N\0\0\0") + bytes(4)


def tagged(name, src, ext, *opts):
    """a picture with EXIF, GPS, a comment"""
    p = path("tagged", name + "." + ext)
    ask("convert", src, "-o", p, *opts)
    d = read(p)
    if ext == "jpg":
        x = b"Exif\0\0" + exif()
        d = d[:2] + b"\xff\xe1" + struct.pack(">H", len(x) + 2) + x + b"\xff\xfe\0\x08secret" + d[2:]
    else:
        def chunk(t, b):
            return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
        d = d[:33] + chunk(b"eXIf", exif()) + chunk(b"tEXt", b"Comment\0secret") + d[33:]
    return write(p, d)


# ---------------------------------------------------------------- the command line

def test_usage():
    f, o = write(path("usage", "in.pam"), picture("photo", 20, 10)), path("usage", "out.png")
    c = ["convert", f, "-o", o]
    z = ["resize", f, "-o", o]
    bad = [[], ["bogus"], ["--bogus"], ["-x"], ["inspect"], ["hash"], ["convert", f], ["convert", "-o", o], ["convert", f, "-o"], ["convert", f, f, "-o", o], ["inspect", f, f], ["hash", f, f, f],
           c + ["-o", o], c + ["-q", "0"], c + ["-q", "101"], c + ["-q", "-1"], c + ["-q", "x"], c + ["-q", ""], c + ["-q", "5x"], c + ["-q", "+5"], c + ["-q", " 5"], c + ["-q", "5.0"],
           c + ["-q", "99999999999999999999999"], c + ["-q", "4294967301"], c + ["-q", "5", "--quality", "5"], c + ["-f", "gif"], c + ["-f", "PNG"], c + ["-f", "p"], c + ["-f"],
           c + ["--lossless"], c + ["--progressive"], c + ["--subsample", "444"], c + ["--sizes", "16"], c + ["-f", "jpeg", "--subsample", "411"], c + ["-f", "webp", "--colors", "5"],
           c + ["--level", "10"], c + ["--colors", "1"], c + ["--colors", "257"], c + ["--no-dither", "--no-dither"], c + ["-w", "5"], c + ["--deg", "90"], c + ["--x", "1"], c + ["--mode", "fit"],
           c + ["-f", "ico", "--sizes", "0"], c + ["-f", "ico", "--sizes", "257"], c + ["-f", "ico", "--sizes", "16,"], c + ["-f", "ico", "--sizes", ",16"], c + ["-f", "ico", "--sizes", "16,16"],
           c + ["-f", "ico", "--sizes", "16;32"], ["convert", f, "-o", path("usage", "out.xyz")], ["convert", f, "-o", path("usage", "out")], ["convert", f, "-o", "-"], ["convert", "", "-o", o],
           z, z + ["-w", "0"], z + ["-w", "32769"], z + ["-h", "0"], z + ["-w", "5", "-w", "6"], z + ["-w", "5", "--mode", "cover"], z + ["-w", "5", "--mode", "stretch"], z + ["-w", "5", "--filter", "sinc"],
           z + ["--mode", "fit"], ["compress", f, "-o", path("usage", "out.qoi")], ["compress", f, "-o", o, "-f", "bmp"], ["compress", f], ["strip", f], ["strip", f, "-o", o, "-q", "5"],
           ["strip", f, "-o", o, "--strip"], ["crop", f, "-o", o], ["crop", f, "-o", o, "--x", "1", "--y", "1", "--w", "2"], ["crop", f, "-o", o, "--x", "-1", "--y", "0", "--w", "1", "--h", "1"],
           ["crop", f, "-o", o, "--x", "0", "--y", "0", "--w", "0", "--h", "1"], ["rotate", f, "-o", o, "--deg", "45"], ["rotate", f, "-o", o, "--deg", "360"], ["rotate", f, "-o", o, "--flip", "x"],
           ["rotate", f, "-o", o, "--flip", "vh"], ["--selftest", "x"], ["--bench", "x"], ["convert", "--", f, "-o", o], ["inspect", f, "-o", o]]
    for a in bad:
        rc, out, err = run(*a)
        check(rc == 2 and out == b"" and err.startswith(b"acuens-image: ") and err.count(b"\n") == 1 and b"\r" not in err, "%s: exit %d, %r, %r" % (a, rc, out[:80], err[:200]))
        answer(*run("--json", *a), 2, str(a))
    check(not os.path.exists(o), "a command line error wrote a file")
    for a in ("--version", "-V"):
        check(run(a) == (0, b"acuens-image 1.0.0\n", b"") and run("--json", a) == run(a, "--json") == run(a), a)
    for a in ("--help", "-h"):
        rc, out, err = run(a)
        check(rc == 0 and err == b"" and all(x in out for x in (b"inspect", b"convert", b"resize", b"compress", b"strip", b"crop", b"rotate", b"hash", b"--selftest", b"--bench")) and max(map(len, out.split(b"\n"))) < 120, a)
    # --json at every place between arguments
    for a in (c, ["inspect", f], ["hash", f, f], z + ["-w", "7", "--filter", "box"], ["crop", f, "-o", o, "--x", "1", "--y", "2", "--w", "3", "--h", "4"], ["--selftest"]):
        want = None
        k = 0
        while k <= len(a):
            j = answer(*run(*(a[:k] + ["--json"] + a[k:])), 0, "--json at %d of %s" % (k, a))
            want = want or j
            check(j == want, "--json at %d of %s: another answer" % (k, a))
            k += 2 if k < len(a) and a[k].startswith("-") and a[0] != "--selftest" else 1
    # behind -- everything is a path
    d = path("dash", "x")
    for name in ("-o", "--json", "-"):
        write(os.path.join(os.path.dirname(d), name), read(f))
        rc, out, err = run("inspect", "--", name, cwd=os.path.dirname(d))
        check(rc == 0 and [b"width", b"20"] in lines(out) and err == b"", "inspect -- %s: %d %r" % (name, rc, err))
    answer(*run("convert", "-o", "z.png", "--json", "--", "--json", cwd=os.path.dirname(d)), 0, "convert -- --json")
    # the value of an option is a value, whatever it looks like: --json, --, -q
    src = vector("jpeg-gray.jpg")
    bare = path("value", "bare.jpg")
    ask("strip", src, "-o", bare)
    d = os.path.dirname(bare)
    for name in ("--json", "--", "-q", "--output"):
        for o in ("-o", "--output"):
            rc, out, err = run("strip", src, o, name, cwd=d)
            check(rc == 0 and err == b"" and out.count(b"\n") == 1 and b" -> " + name.encode() + b": jpeg " in out and read(os.path.join(d, name)) == read(bare), "strip %s %s: %d %r %r" % (o, name, rc, out, err))
            os.remove(os.path.join(d, name))
            for a in (["strip", src, o, name, "--json"], ["--json", "strip", o, name, src], ["strip", o, name, "--json", "--", src]):
                j = answer(*run(*a, cwd=d), 0, str(a))
                check(j.get("output") == name and read(os.path.join(d, name)) == read(bare), str(a))
                os.remove(os.path.join(d, name))
    for a in (["strip", src, "-o", "--json", "-o", "x.jpg"], ["convert", src, "-o", "x.jpg", "-q", "--json"], ["convert", src, "-o", "x.jpg", "-f", "--json"], ["convert", src, "-o", "--json"],
              ["resize", src, "-o", "x.jpg", "--width", "--json"], ["convert", src, "-o", "x.ico", "--sizes", "--json"], ["inspect", src, "-o", "--json"]):
        rc, out, err = run(*a, cwd=d)
        check(rc == 2 and out == b"" and err.startswith(b"acuens-image: ") and err.count(b"\n") == 1, "%s: exit %d, %r, %r" % (a, rc, out, err))
        answer(*run(*a, "--json", cwd=d), 2, str(a) + " --json")
    check(sorted(os.listdir(d)) == ["bare.jpg"], "files left: %s" % sorted(os.listdir(d)))


def test_inspect():
    src = write(path("inspect", "a.pam"), picture("photo", 60, 40))
    j = ask("inspect", src)
    check([j[k] for k in ("format", "width", "height", "channels", "bit_depth", "colorspace", "has_alpha", "bytes")] == ["pam", 60, 40, 3, 8, "rgb", False, len(read(src))], str(j))
    for ext, opts, cs, prog in ("jpg", ["--progressive"], "ycbcr", True), ("jpg", [], "ycbcr", False), ("png", [], "rgb", False):
        p = tagged("inspect-%s%d" % (ext, prog), src, ext, *opts)
        j = ask("inspect", p)
        check((j["orientation"], j["has_exif"], j["has_gps"], j["has_text"], j["camera_make"], j["datetime"], j["colorspace"], j["progressive"], j["width"]) ==
              (6, True, True, True, "Acme", "2026:01:02 03:04:05", cs, prog, 60), "inspect %s: %s" % (p, j))
        check(len(j["risks"]) >= 3 and any("gps" in r for r in j["risks"]) and len(j["blake3"]) == 64, "risks: %s" % j.get("risks"))
        rc, out, err = run("inspect", p)
        check(rc == 0 and err == b"" and [b"has_gps", b"yes"] in lines(out) and [b"camera_make", b"Acme"] in lines(out) and b"\r" not in out, "inspect for people: %r" % out)
    for name, fmt, n in ("webp-ll-animated.webp", "webp", 3), ("png-animated.png", "png", 2):
        j = ask("inspect", vector(name))
        check(j["animated"] is True and j["frame_count"] == n and j["format"] == fmt, "%s: %s" % (name, j))
    check(ask("inspect", vector("jpeg-cmyk.jpg"))["colorspace"] == "cmyk" and ask("inspect", vector("png-p16.png"))["colorspace"] == "indexed" and ask("inspect", vector("ico-png.ico"))["frame_count"] == 2, "colorspaces")
    for data, what in (b"GIF89a" + bytes(20), "gif"), (b"II*\0" + bytes(20), "tiff"), (b"hello", ""), (b"", ""):
        p = write(path("inspect", "x-" + (what or str(len(data)))), data)
        for cmd in ["inspect", p], ["hash", p], ["convert", p, "-o", path("inspect", "x.png")], ["strip", p, "-o", path("inspect", "x.png")]:
            check("not supported" in ask(*cmd, want=1)["error"], "%s of %s" % (cmd[0], what or "nothing"))
    check(not os.path.exists(path("inspect", "x.png")), "a picture out of nothing")


def test_convert():
    kinds = {"photo": 3, "icon": 4, "gray": 1, "screen": 3}
    for kind, ch in kinds.items():
        src = write(path("convert", kind + ".pam"), picture(kind, 90, 60))
        want = (90, 60, ch, read(src).split(b"ENDHDR\n", 1)[1])
        for ext, opts in ("png", []), ("png", ["--level", "0"]), ("webp", ["--lossless"]), ("qoi", []), ("bmp", []), ("ppm", []), ("pgm", []):
            if (ext == "ppm" and ch != 3) or (ext == "pgm" and ch != 1):
                continue
            o = path("convert", "%s%s.%s" % (kind, "".join(opts), ext))
            j = ask("convert", src, "-o", o, *opts)
            check((j["width"], j["height"], j["format"], j["input_format"], j["input_bytes"], j["output_bytes"]) == (90, 60, ext, "pam", len(read(src)), len(read(o))), str(j))
            check(j["saved_percent"] == round(100 - 100 * len(read(o)) / len(read(src)), 1) or abs(j["saved_percent"] - (100 - 100 * len(read(o)) / len(read(src)))) < .11, "saved: %s" % j)
            got = pixels(o)
            if ch == 1 and got[2] == 3:  # QOI, BMP and WebP have no gray
                got = got[:2] + (1, got[3][::3])
            check(got == want, "%s through %s %s" % (kind, ext, opts))
        for ext in "jpg", "jpeg", "webp", "JPG":
            o = path("convert", "%s-lossy.%s" % (kind, ext))
            j = ask("convert", src, "-o", o, "-q", "80")
            check(pixels(o)[:2] == (90, 60) and j["format"] == ("webp" if ext == "webp" else "jpeg"), "%s to %s" % (kind, ext))
    src = path("convert", "photo.pam")
    o = path("convert", "named.bin")
    check(ask("convert", src, "-o", o, "-f", "png")["format"] == "png" and read(o)[:4] == b"\x89PNG", "-f png")
    a, b = path("convert", "q30.jpg"), path("convert", "q90.jpg")
    check(ask("convert", src, "-o", a, "-q", "30")["output_bytes"] < ask("convert", src, "-o", b, "-q", "90")["output_bytes"], "quality")
    p = path("convert", "pal.png")
    ask("convert", src, "-o", p, "--colors", "16")
    j = ask("inspect", p)
    check(j["colorspace"] == "indexed" and j["bit_depth"] == 4, "--colors 16: %s" % j)
    i = path("convert", "fav.ico")
    ask("convert", path("convert", "icon.pam"), "-o", i, "--sizes", "16,32,48,256")
    check(ask("inspect", i)["frame_count"] == 4 and pixels(i)[:3] == (256, 256, 4), "--sizes")
    # in place, and over an older file
    q = write(path("convert", "same.png"), read(path("convert", "photo.png")))
    ask("convert", q, "-o", q, "-f", "webp", "--lossless")
    check(read(q)[:4] == b"RIFF" and pixels(q)[3] == pixels(src)[3], "convert in place")
    # names of any language
    u = path("convert", "\u56fe\u7247 \u00e9\u00df \U0001f5bc.png")
    j = ask("convert", src, "-o", u)
    check(j["output"].replace("\\", "/").endswith("\u56fe\u7247 \u00e9\u00df \U0001f5bc.png") and read(u) == read(path("convert", "photo.png")), "a name in Chinese: %s" % j)
    rc, out, err = run("convert", src, "-o", p)
    check(rc == 0 and err == b"" and out.count(b"\n") == 1 and b"90x60" in out, "convert for people: %r" % out)


def test_metadata():
    src = write(path("meta", "a.pam"), picture("photo", 60, 40))
    for ext in "jpg", "png":
        p = tagged("meta", src, ext)
        for cmd in ("convert", "compress", "resize"):
            o = path("meta", "%s-kept.%s" % (cmd, ext))
            ask(cmd, p, "-o", o, *(["-w", "30"] if cmd == "resize" else []))
            j = ask("inspect", o)
            check(j["has_exif"] and j["orientation"] == 6 and j["camera_make"] == "Acme", "%s of %s loses the EXIF: %s" % (cmd, ext, j))
            ask(cmd, p, "-o", o, "--strip", *(["-w", "30"] if cmd == "resize" else []))
            j = ask("inspect", o)
            check(not j["has_exif"] and not j["has_gps"] and not j["has_text"] and j["risks"] == [], "%s --strip of %s: %s" % (cmd, ext, j))
        o = path("meta", "up." + ext)
        j = ask("convert", p, "-o", o, "--auto-orient")
        check((j["width"], j["height"], j["orientation"]) == (40, 60, 6) and ask("inspect", o)["orientation"] == 1, "--auto-orient: %s" % j)
        r = path("meta", "rot." + ext)
        ask("rotate", p, "-o", r, "--deg", "90", "--strip")
        check(pixels(r) == pixels(o) or ext == "jpg", "orientation 6 is a turn by 90 degrees")
        s = path("meta", "bare." + ext)
        j = ask("strip", p, "-o", s)
        check(j["had_exif"] and j["had_gps"] and j["had_text"] and not j["had_icc"] and j["output_bytes"] == len(read(s)), "strip: %s" % j)
        check(b"Acme" not in read(s) and b"secret" not in read(s) and pixels(s) == pixels(p), "strip: the bytes or the pixels")
        ask("strip", s, "-o", s)
    for name in ("bmp-rgb.bmp", "ppm-ppm.ppm", "ico-png.ico"):
        check("not supported" in ask("strip", vector(name), "-o", path("meta", "no.bin"), want=1)["error"], "strip of " + name)


def test_pixels():
    src = write(path("pixels", "a.pam"), picture("icon", 61, 40))
    w, h, ch, px = pixels(src)
    at = lambda x, y: px[(y * w + x) * 4:(y * w + x) * 4 + 4]
    o = path("pixels", "o.png")
    j = ask("crop", src, "-o", o, "--x", "5", "--y", "6", "--w", "20", "--h", "9")
    check((j["width"], j["height"]) == (20, 9) and pixels(o) == (20, 9, 4, b"".join(at(x, y) for y in range(6, 15) for x in range(5, 25))), "crop")
    for x, y, cw, ch in (50, 0, 20, 9), (61, 0, 1, 1), (0, 0, 62, 1), (0, 40, 1, 1), (1, 1, 32768, 32768):
        ask("crop", src, "-o", o, "--x", x, "--y", y, "--w", cw, "--h", ch, want=1)
    turned = {"90": (h, w, [at(y, h - 1 - x) for y in range(w) for x in range(h)]), "180": (w, h, [at(w - 1 - x, h - 1 - y) for y in range(h) for x in range(w)]),
              "270": (h, w, [at(w - 1 - y, x) for y in range(w) for x in range(h)]), "0": (w, h, [at(x, y) for y in range(h) for x in range(w)])}
    for d, (ww, hh, p) in turned.items():
        ask("rotate", src, "-o", o, "--deg", d)
        check(pixels(o) == (ww, hh, 4, b"".join(p)), "rotate by " + d)
    for f, p in (("h", [at(w - 1 - x, y) for y in range(h) for x in range(w)]), ("v", [at(x, h - 1 - y) for y in range(h) for x in range(w)]), ("hv", turned["180"][2])):
        ask("rotate", src, "-o", o, "--flip", f)
        check(pixels(o) == (w, h, 4, b"".join(p)), "flip " + f)
    for opts, size in ((["-w", "30"], (30, 20)), (["-h", "80"], (122, 80)), (["-w", "30", "-h", "30"], (30, 20)), (["-w", "30", "-h", "30", "--mode", "cover"], (30, 30)), (["-w", "30", "-h", "30", "--mode", "exact"], (30, 30))):
        for f in ("lanczos3", "mitchell", "catmull", "box", "bilinear", "nearest"):
            j = ask("resize", src, "-o", o, "--filter", f, *opts)
            check((j["width"], j["height"]) == size, "resize %s: %s" % (opts, j))
    p = pixels(o)[3]
    check(not any(p[i + 3] and not p[i + 2] for i in range(0, len(p), 4)), "nearest: a dark edge")


def test_compress():
    for kind, ext in ("screen", "png"), ("photo", "png"), ("photo", "jpg"), ("photo", "webp"), ("icon", "webp"), ("icon", "png"):
        pam = write(path("compress", kind + ".pam"), picture(kind, 200, 150))
        src = path("compress", "%s.%s" % (kind, ext))
        ask("convert", pam, "-o", src, *(["-q", "97"] if ext == "jpg" else ["--lossless"] if ext == "webp" else ["--level", "3"]))
        o = path("compress", "%s-small.%s" % (kind, ext))
        j = ask("compress", src, "-o", o)
        check(j["output_bytes"] == len(read(o)) <= j["input_bytes"] == len(read(src)), "compress: %s" % j)
        check(kind != "photo" or (j["saved_percent"] > 30 and not j["kept_original"]), "compress %s %s: %s" % (kind, ext, j))
        k = ask("compress", o, "-o", path("compress", "again." + ext), "-q", "97")
        check(k["output_bytes"] <= k["input_bytes"] and (not k["kept_original"] or read(o) == read(path("compress", "again." + ext))), "compress again: %s" % k)
        rc, out, err = run("compress", src, "-o", o)
        check(rc == 0 and b"%" in out and err == b"", "compress for people: %r" % out)
    src = path("compress", "photo.png")
    check(ask("compress", src, "-o", path("compress", "p.webp"))["format"] == "webp" and ask("compress", src, "-o", path("compress", "p.jpg"), "--progressive")["format"] == "jpeg", "compress to another format")


def test_hash():
    a = write(path("hash", "a.pam"), picture("photo", 200, 150))
    b, c = path("hash", "b.jpg"), write(path("hash", "c.pam"), picture("icon", 200, 150))
    ask("resize", a, "-o", b, "-w", "120", "-q", "40")
    j, k = ask("hash", a, b), ask("hash", a, c)
    check(j["phash_distance"] <= 6 and j["dhash_distance"] <= 6 and k["phash_distance"] >= 16, "distances: %s, %s" % (j, k))
    check(bin(int(j["phash"], 16) ^ int(j["second"]["phash"], 16)).count("1") == j["phash_distance"] and len(j["phash"]) == len(j["dhash"]) == 16 and len(j["blake3"]) == 64, str(j))
    check(ask("hash", a)["phash"] == j["phash"] and "second" not in ask("hash", a) and ask("hash", a, a)["phash_distance"] == 0, "one file")
    rc, out, err = run("hash", a, b)
    check(rc == 0 and err == b"" and [b"phash_distance", b"%d" % j["phash_distance"]] in lines(out), "hash for people: %r" % out)
    check(ask("inspect", a)["blake3"] == j["blake3"] != ask("inspect", b)["blake3"], "BLAKE3: inspect and hash")


def test_failures():
    """what goes wrong exits 1 and leaves the old file and no other"""
    d = os.path.dirname(path("fail", "x"))
    good = write(path("fail", "good.png"), b"")
    ask("convert", write(path("fail", "in.pam"), picture("photo", 50, 40)), "-o", good)
    data = read(good)
    old = write(path("fail", "out.png"), b"before")
    bad = {"cut": data[:len(data) // 2], "crc": data[:60] + bytes([data[60] ^ 1]) + data[61:], "head": data[:20]}
    bad["bomb"] = b"\x89PNG\r\n\x1a\n" + struct.pack(">I4sIIBBBBB", 13, b"IHDR", 65535, 65535, 8, 6, 0, 0, 0)
    bad["bomb"] += struct.pack(">I", zlib.crc32(bad["bomb"][12:29]))
    for name, b in bad.items():
        p = write(path("fail", name), b)
        for cmd in ["convert"], ["resize", "-w", "9"], ["compress"], ["crop", "--x", "0", "--y", "0", "--w", "1", "--h", "1"], ["rotate", "--deg", "90"]:
            j = ask(cmd[0], p, "-o", old, *cmd[1:], want=1)
            check(name != "bomb" or "limit" in j["error"], "the bomb: %s" % j)
            rc, out, err = run(cmd[0], p, "-o", old, *cmd[1:])
            check(rc == 1 and out == b"" and err.startswith(b"acuens-image: ") and err.count(b"\n") == 1, "%s of %s: %d %r" % (cmd, name, rc, err))
        ask("hash", good, p, want=1)
    ask("convert", path("fail", "nothing"), "-o", old, want=1)
    ask("convert", d, "-o", old, want=1)
    ask("convert", good, "-o", os.path.join(d, "no", "such", "x.png"), want=1)
    ask("convert", good, "-o", d, "-f", "png", want=1)
    ask("crop", good, "-o", old, "--x", "40", "--y", "0", "--w", "20", "--h", "5", want=1)
    check(read(old) == b"before", "a failure changed the old file")
    check(sorted(os.listdir(d)) == sorted(["good.png", "in.pam", "out.png"] + list(bad)), "files are left: %s" % os.listdir(d))
    part = ask("convert", write(path("fail2", "part.jpg"), read(vector("jpeg-q100.jpg"))[:-200]), "-o", path("fail2", "part.png"))
    check(part.get("truncated") is True, "a cut JPEG: %s" % part)
    if os.path.exists("/dev/full"):
        for a in (["inspect", good], ["--version"], ["--help"], ["hash", good, "--json"]):
            with open("/dev/full", "wb") as full:
                check(subprocess.run([CLI[0]] + a, stdout=full, stderr=subprocess.DEVNULL).returncode == 1, "%s to a full disk" % a)


def test_selftest():
    rc, out, err = run("--selftest")
    check(rc == 0 and err == b"" and out.count(b": ok\n") == out.count(b"\n") == 10, "--selftest: %r" % out)
    ask("--selftest")


# ---------------------------------------------------------------- the same bytes everywhere

def golden_jobs():
    for kind, w, h in ("photo", 300, 200), ("screen", 260, 170), ("icon", 128, 96), ("gray", 111, 77), ("photo", 1, 1):
        src = write(path("golden", "%s-%d.pam" % (kind, w)), picture(kind, w, h))
        name = "%s-%d" % (kind, w)
        for ext, sets in (("jpg", ([], ["-q", "35"], ["-q", "100"], ["--progressive"], ["--subsample", "422"], ["--subsample", "444", "--progressive", "-q", "60"])),
                          ("png", ([], ["--level", "1"], ["--level", "9"], ["--colors", "256"], ["--colors", "13", "--no-dither"])),
                          ("webp", ([], ["-q", "30"], ["-q", "100"], ["--lossless"])), ("qoi", ([],)), ("bmp", ([],)), ("ico", ([], ["--sizes", "16,24"]))):
            for s in sets:
                yield "%s %s %s" % (name, ext, " ".join(s)), "convert", src, ext, s
        for f in "lanczos3", "mitchell", "catmull", "box", "bilinear", "nearest":
            yield "%s resize %s" % (name, f), "resize", src, "pam", ["-w", "97", "-h", "59", "--mode", "exact", "--filter", f]
        yield name + " resize srgb", "resize", src, "pam", ["-w", "150", "-h", "150", "--mode", "cover", "--srgb-space"]
        yield name + " compress", "compress", src, "webp", []
    for v in sorted(os.listdir(VECTORS[0])):
        if v == "index.txt":
            continue
        yield v + " decode", "convert", vector(v), "pam", []
        if v.endswith((".jpg", ".png", ".webp")):
            yield v + " strip", "strip", vector(v), v.rsplit(".", 1)[1], []


def test_golden(pool, golden, update, cli2):
    want = {} if update else json.loads(read(golden))

    def one(job):
        name, cmd, src, ext, opts = job
        o = path("golden", "out", "%s.%s" % ("".join(c if c.isalnum() else "_" for c in name), ext))
        ask(cmd, src, "-o", o, *opts)
        b = read(o)
        h = hashlib.sha256(b).hexdigest()[:24]
        if not update:
            check(want.get(name) == h, "%s: other bytes than in %s" % (name, os.path.basename(golden)))
        if cli2:
            ask(cmd, src, "-o", o + ".2", *(opts + ["-f", {"jpg": "jpeg"}.get(ext, ext)] if cmd != "strip" else opts), cli=cli2)
            check(read(o + ".2") == b, "%s: the second build makes other bytes" % name)
        return name, h
    got = dict(pool.map(one, list(golden_jobs())))
    if update:
        with open(golden, "w", newline="\n") as f:
            json.dump(got, f, indent=0, sort_keys=True)
            f.write("\n")
    else:
        check(set(want) == set(got), "golden.json has other names: %s" % sorted(set(want) ^ set(got))[:5])
    return len(got)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", required=True)
    ap.add_argument("--cli2")
    ap.add_argument("--work", default="build/cli")
    ap.add_argument("--vectors", default="test/vectors")
    ap.add_argument("--golden", default="test/golden.json")
    ap.add_argument("--update-golden", action="store_true")
    ap.add_argument("--jobs", type=int, default=max(2, min(12, os.cpu_count() or 4)))
    o = ap.parse_args()
    CLI[0], WORK[0], VECTORS[0] = os.path.abspath(o.cli), os.path.abspath(o.work), os.path.abspath(o.vectors)
    shutil.rmtree(WORK[0], ignore_errors=True)
    os.makedirs(WORK[0])
    with concurrent.futures.ThreadPoolExecutor(o.jobs) as pool, concurrent.futures.ThreadPoolExecutor(10) as parts:
        done = [(f.__name__, parts.submit(f)) for f in (test_usage, test_inspect, test_convert, test_metadata, test_pixels, test_compress, test_hash, test_failures, test_selftest)]
        n = test_golden(pool, os.path.abspath(o.golden), o.update_golden, os.path.abspath(o.cli2) if o.cli2 else None)
        for name, d in done:
            try:
                d.result()
            except Exception as e:  # noqa: BLE001 - the other parts still count
                check(False, "%s: %s: %s" % (name, type(e).__name__, e))
    print("cli_test: %d checks, %d failures; %d outputs %s%s" % (CHECKS[0], len(FAILS), n, "written to golden.json" if o.update_golden else "as in golden.json",
                                                                 ", byte for byte the same from the second build" if o.cli2 else ""))
    if not FAILS:
        shutil.rmtree(WORK[0], ignore_errors=True)
    return int(bool(FAILS))


if __name__ == "__main__":
    sys.exit(main())
