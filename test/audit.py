#!/usr/bin/env python3
"""audit.py - the hard gates of acuens/image, Python standard library only.

    audit.py --binaries build --os windows|linux|macos --cli-max N [--glibc-max 2.34]
    audit.py --source .            layout, includes, no libm / socket / network / third-party code, ASCII and LF
    audit.py --deps .              deps.lock pins acuens/pack 1.0.0 file by file, the cache matches it
    audit.py --workflows .github/workflows
    audit.py --privacy . [--any-author]
                                   --any-author (CI, release, other clones): any commit author, and remotes
                                   allowed when their URLs carry no token, password, user path or e-mail
    audit.py --wasm build/acuens_image.wasm --wasm-max N
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

FAILS = []


def check(ok, msg):
    if not ok:
        FAILS.append(msg)
        print("FAIL " + msg)
    return ok


def read(path):
    with open(path, "rb") as f:
        return f.read()


def run(*cmd):
    p = subprocess.run(list(cmd), capture_output=True)
    return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")


def tool(*names):
    for n in names:
        for d in os.environ.get("PATH", "").split(os.pathsep):
            for ext in ("", ".exe"):
                if os.path.isfile(os.path.join(d, n + ext)):
                    return n
    return None


def tracked(root):
    rc, out, _ = run("git", "-C", root, "ls-files", "-z")
    if rc == 0 and out:
        return [f for f in out.split("\0") if f]
    files = []
    for d, dirs, fs in os.walk(root):
        dirs[:] = [x for x in dirs if x not in (".git", "build", ".venv", "__pycache__")]
        files += [os.path.relpath(os.path.join(d, f), root).replace("\\", "/") for f in fs]
    return files


def code_only(text):
    """C source without comments and string literals"""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            out.append(" ")
        elif text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif text[i] in "\"'":
            q, j = text[i], i + 1
            while j < n and text[j] != q:
                j += 2 if text[j] == "\\" else 1
            out.append(q + q)
            i = j + 1
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


# ---------------------------------------------------------------- binaries

ALLOWED_DLL = re.compile(r"(?i)kernel32\.dll|api-ms-win-crt-[a-z0-9-]+\.dll")
BANNED_DLL = re.compile(r"(?i)^(ws2_32|wsock32|winhttp|wininet|schannel|secur32|crypt32|bcrypt|advapi32|ole32|shell32|gdi32|gdiplus|windowscodecs|user32|d2d1|zlib|libpng|libjpeg|libturbojpeg|libwebp|libzstd|libgcc|libwinpthread|libssl|libcrypto)")


def audit_binaries(d, osname, cli_max, glibc_max):
    exe = os.path.join(d, "acuens-image" + (".exe" if osname == "windows" else ""))
    lib = os.path.join(d, "libacuens_image.a")
    if not check(os.path.isfile(exe), "binaries: %s missing" % exe):
        return
    size = os.path.getsize(exe)
    check(size <= cli_max, "binaries: %s is %d bytes, limit %d" % (exe, size, cli_max))
    note = ""
    if osname == "windows":
        od = tool("objdump", "llvm-objdump")
        rc, pe, _ = run(od, "-p", exe)
        dlls = re.findall(r"DLL Name: (\S+)", pe)
        bad = [x for x in dlls if not ALLOWED_DLL.fullmatch(x)]
        check(dlls and not bad, "binaries: imports %s (allowed: KERNEL32 and the UCRT)" % bad)
        check(not any(BANNED_DLL.search(x) for x in dlls), "binaries: a socket, HTTP, COM, GDI, imaging, crypto, compression or runtime DLL in the import table")
        for flag in ("DYNAMIC_BASE", "HIGH_ENTROPY_VA", "NX_COMPAT"):
            check(flag in pe, "binaries: %s missing" % flag)
        ucrt = len([x for x in dlls if x.lower().startswith("api-ms-win-crt")])
        note = "imports %s and %d UCRT sets only, " \
               "DYNAMIC_BASE HIGH_ENTROPY_VA NX_COMPAT" % (" + ".join(sorted(x for x in dlls if not x.lower().startswith("api-ms"))), ucrt)
    elif osname == "linux":
        re_ = tool("readelf", "llvm-readelf")
        _, dyn, _ = run(re_, "-dW", exe)
        _, hdr, _ = run(re_, "-hW", exe)
        _, seg, _ = run(re_, "-lW", exe)
        _, syms, _ = run(re_, "--dyn-syms", "-W", exe)
        needed = re.findall(r"\(NEEDED\).*\[(.*)\]", dyn)
        check(needed == ["libc.so.6"], "binaries: NEEDED %s (allowed: libc.so.6)" % needed)
        check("DYN" in hdr and "PIE" in dyn, "binaries: not a PIE")
        check("GNU_RELRO" in seg and ("BIND_NOW" in dyn or "NOW" in dyn), "binaries: no full RELRO")
        stack = [ln for ln in seg.splitlines() if "GNU_STACK" in ln]
        check(stack and "RWE" not in stack[0], "binaries: executable stack")
        check(not re.search(r" (socket|connect|bind|listen|accept|getaddrinfo|gethostbyname|send|recv|dlopen)(@|\s|$)", syms),
              "binaries: socket or dlopen symbols imported")
        vers = sorted({tuple(int(x) for x in v.split(".")) for v in re.findall(r"GLIBC_([0-9.]+)", syms)})
        newest = ".".join(str(x) for x in vers[-1]) if vers else "none"
        check(not vers or vers[-1] <= tuple(int(x) for x in glibc_max.split(".")), "binaries: needs GLIBC_%s" % newest)
        note = "NEEDED libc.so.6 only, PIE, full RELRO, NX stack, newest GLIBC_%s, no socket import" % newest
    elif osname == "macos":
        rc, libs, _ = run("otool", "-L", exe)
        deps = [ln.strip().split()[0] for ln in libs.splitlines()[1:] if ln.strip()]
        check(deps and all(x == "/usr/lib/libSystem.B.dylib" for x in deps), "binaries: links %s (allowed: libSystem)" % deps)
        rc, cmds, _ = run("otool", "-l", exe)
        least = re.search(r"\bminos ([0-9.]+)|LC_VERSION_MIN_MACOSX(?:.*\n){1,3}?\s*version ([0-9.]+)", cmds)
        check(least and (least.group(1) or least.group(2)).split(".")[0] == "12", "binaries: the oldest macOS is not 12")
        check(run("codesign", "--verify", exe)[0] == 0, "binaries: no valid (ad-hoc) signature")
        note = "links %s only, macOS 12.0 or later, signed ad hoc" % ", ".join(deps)
    rc, out, _ = run(exe, "--selftest")
    check(rc == 0 and len(re.findall(r"(?m)^[a-z]+: ok\r?$", out)) == 10 and "BAD" not in out, "binaries: --selftest failed:\n" + out)
    if os.path.isfile(lib):
        nm = tool("nm", "llvm-nm")
        rc, out, _ = run(nm, "-g", "--defined-only", lib)
        out = out.replace(chr(13), "")
        syms = re.findall(r"^[0-9a-fA-F]+ [TDRBCS] (\S+)$", out, re.M)
        bad = [s for s in syms if not re.match(r"_?(?:aimg|aim)_[a-z0-9_]+$", s)]
        check(len(syms) > 60 and not bad, "binaries: library symbols outside aimg_ and aim_ (acuens/pack belongs in its own archive): %s" % bad[:10])
        check(not any(re.fullmatch(r"_?main|_?wmain", s) for s in syms), "binaries: the library defines main")
        rc, out, _ = run(tool("ar", "llvm-ar"), "t", lib)
        objs = [x.strip() for x in out.splitlines() if x.strip() and not x.startswith("__.SYMDEF")]  # Darwin's table of contents
        want = sorted("aim_%s.o" % x for x in ("util", "image", "jpeg", "png", "quant", "webp", "vp8", "simple", "proc", "exif", "self", "os"))
        check(sorted(objs) == want, "binaries: objects %s in the library, want %s" % (objs, want))
        note += "; %s: %d objects, %d global symbols, all aimg_ or aim_, no main" % (os.path.basename(lib), len(objs), len(syms))
    if not FAILS:
        print("audit binaries (%s): %s %d B (limit %d, %d to spare); %s; --selftest PASS" % (osname, os.path.basename(exe), size, cli_max,
                                                                                          cli_max - size, note))


# ---------------------------------------------------------------- wasm

def leb(b, i):
    r = s = 0
    while True:
        x = b[i]
        i += 1
        r |= (x & 0x7f) << s
        s += 7
        if x < 0x80:
            return r, i


def audit_wasm(path, maxb, header):
    if not check(os.path.isfile(path), "wasm: %s missing" % path):
        return
    b = read(path)
    check(b[:8] == b"\0asm\x01\0\0\0", "wasm: not a WebAssembly 1 module")
    secs, i = {}, 8
    while i < len(b):
        sid = b[i]
        n, i = leb(b, i + 1)
        secs[sid] = (i, n)
        i += n
    imports = 0
    if 2 in secs:
        imports, _ = leb(b, secs[2][0])
    exports = []
    if 7 in secs:
        j = secs[7][0]
        cnt, j = leb(b, j)
        for _ in range(cnt):
            ln, j = leb(b, j)
            exports.append(b[j:j + ln].decode())
            j += ln + 1
            _, j = leb(b, j)
    stack = low = None  # the first global is the stack pointer; low: where the first data segment goes
    if 6 in secs:
        _, j = leb(b, secs[6][0])
        stack = leb(b, j + 3)[0] if b[j:j + 3] == b"\x7f\x01\x41" else None
    if 11 in secs:
        _, j = leb(b, secs[11][0])
        low = leb(b, j + 2)[0] if b[j:j + 2] == b"\0\x41" else None
    want = sorted(set(re.findall(r"\b(aimg_[a-z0-9_]+)\(", read(header).decode())))
    want = [f for f in want if not f.endswith("_file")]  # files on disk
    want += ["aimg_wasm_" + x for x in ("alloc", "free", "reset", "err", "decode", "encode", "resize", "inspect", "strip", "hash")]
    missing = [f for f in want if f not in exports]
    check(len(b) <= maxb, "wasm: %d bytes, limit %d" % (len(b), maxb))
    check(imports == 0, "wasm: %d imports (want none)" % imports)
    check(not missing, "wasm: public functions not exported: %s" % missing[:8])
    check(not [e for e in exports if e not in ("memory", "__indirect_function_table") and not e.startswith("aimg_")], "wasm: exports outside aimg_")
    check("memory" in exports, "wasm: no memory")
    check(stack and low and stack <= low, "wasm: the stack does not come first in memory (it starts at %s, the data at %s): --stack-first" % (stack, low))
    if not FAILS:
        print("audit wasm: %s %d B (limit %d, %d to spare), 0 imports, a stack of %d B below all data, %d exports (memory, the aimg_wasm_ functions and every public function of acuens_image.h but those for files on disk); "
              "built with --target=wasm32 -nostdlib: no C library, no OS header" % (os.path.basename(path), len(b), maxb, maxb - len(b), stack,
                                                                                    len(exports)))


# ---------------------------------------------------------------- source

LAYOUT = ["LICENSE", "README.md", "README_CN.md", "CHANGELOG.md", "AGENTS.md", "build.sh", "deps.lock", ".github/workflows/ci.yml",
          ".github/workflows/release.yml", "docs/ARCHITECTURE.md", "skills/acuens-image/SKILL.md", "include/acuens_image.h",
          "src/aim_internal.h", "src/aim_dep.h", "src/aim_util.c", "src/aim_image.c", "src/aim_jpeg.c", "src/aim_png.c", "src/aim_quant.c",
          "src/aim_webp.c", "src/aim_vp8.c", "src/aim_simple.c", "src/aim_proc.c", "src/aim_exif.c", "src/aim_os.c", "src/aim_self.c",
          "src/aim_wasm.c", "src/aim_cli.c", "test/test_image.c", "test/embed_test.c", "test/cli_fault_test.c", "test/cli_test.py",
          "test/interop_parity.py", "test/audit.py", "test/wasm_host.mjs", "test/golden.json", "test/vectors/index.txt"]
ALLOWED = {
    "include/acuens_image.h": {"stddef.h", "stdint.h"},
    "src/aim_internal.h": {"acuens_image.h", "acuens_pack.h", "string.h"},
    "src/aim_dep.h": {"acuens_pack.h", "stdlib.h"},
    "src/aim_os.c": {"aim_internal.h", "stdlib.h", "windows.h", "errno.h", "fcntl.h", "stdio.h", "sys/stat.h", "time.h", "unistd.h"},
    "src/aim_cli.c": {"aim_internal.h", "stdio.h", "stdlib.h", "fcntl.h", "io.h", "windows.h"},
    "test/test_image.c": {"aim_internal.h", "stdio.h", "stdlib.h", "time.h", "direct.h", "sys/stat.h"},
    "test/cli_fault_test.c": {"../src/aim_cli.c", "direct.h", "sys/stat.h"},
    "test/embed_test.c": {"acuens_image.h", "stdio.h", "stdlib.h", "string.h"},
}
LIBM = re.compile(r"#\s*include\s*<(?:math|tgmath|complex|fenv)\.h>")
CALLS = re.compile(r"(?<![\w.>])(?:sqrtf?|sinf?|cosf?|tanf?|expf?|exp2f?|logf?|log2f?|log10f?|powf?|floorf?|ceilf?|fabsf?|roundf?|lrintf?|fmodf?)\s*\(")
NETWORK = re.compile(r"#\s*include\s*[<\"](?:winsock2?\.h|ws2tcpip\.h|ws2def\.h|mswsock\.h|sys/socket\.h|netinet/|arpa/|netdb\.h|winhttp\.h|wininet\.h|"
                     r"objbase\.h|ole2\.h|unknwn\.h|gdiplus|wincodec|CoreGraphics|ImageIO|jpeglib\.h|turbojpeg\.h|png\w*\.h|webp/|stb_\w+\.h|lodepng\.h|qoi\.h|curl/|zlib\.h|zstd\w*\.h|miniz|minizip|archive\w*\.h|blake3\w*\.h|xxhash\.h|lz4|bzlib\.h|lzma\.h)", re.I)
NET_CALLS = re.compile(r"(?<![\w.>])(?:socket|connect|bind|listen|accept|getaddrinfo|gethostbyname|WSAStartup|InternetOpen\w*|WinHttpOpen|"
                       r"CoCreateInstance\w*|CoInitialize\w*|LoadLibrary\w*|Gdip\w+|CGImage\w+|GetProcAddress|dlopen|system|popen|CreateProcess\w*)\s*\(")


# what acuens/pack does stays there: no second Deflate, CRC-32, Adler-32 or PNG predictor here
OWN = re.compile(r"(?i)\b(?:static\b[^;{}()]*\b(?:inflate|deflate|crc32|adler32|paeth|unfilter|predictor)\w*\s*\()|0x0*edb88320|0x0*04c11db7|\b65521\b")


def audit_source(root):
    files = tracked(root)
    n = 0
    for f in LAYOUT:
        n += 1
        check(f in files or os.path.isfile(os.path.join(root, f)), "source: %s missing" % f)
    for f in files:
        b = read(os.path.join(root, f))
        n += 1
        if not re.search(r"\.(c|h|py|sh|md|yml|txt|mjs|json)$|^LICENSE$|^\.git", f):
            continue
        check(b"\r\n" not in b, "source: %s has CRLF line endings" % f)
        if f.startswith(("src/", "include/", ".github/")) or f.endswith((".c", ".h", ".py", ".sh", ".mjs", ".json", ".txt")):
            check(all(c < 128 for c in b), "source: %s has non-ASCII bytes" % f)
        else:
            try:
                b.decode("utf-8")
            except UnicodeDecodeError:
                check(False, "source: %s is not UTF-8" % f)
    for f in [x for x in files if x.endswith((".c", ".h"))]:
        text = read(os.path.join(root, f)).decode("utf-8")
        code = code_only(text)
        inc = re.findall(r"^\s*#\s*include\s*[<\"]([^>\"]+)[>\"]", text, re.M)
        allow = ALLOWED.get(f, {"aim_internal.h"})
        n += 6
        check(not [i for i in inc if i not in allow], "source: %s includes %s" % (f, [i for i in inc if i not in allow]))
        check(not LIBM.search(text) and not CALLS.search(code), "source: %s uses libm" % f)
        check(not NETWORK.search(text) and not NET_CALLS.search(code), "source: %s uses the network, COM, another library or another program" % f)
        check(not (f.startswith("src/") and OWN.search(code)), "source: %s does what acuens/pack is there for" % f)
        check("_GNU_SOURCE" not in text and "__int128" not in code, "source: %s defines _GNU_SOURCE or uses __int128" % f)
        check(not (f.startswith("src/") and f not in ("src/aim_os.c", "src/aim_cli.c") and re.search(r"(?<![\w.>])(?:f?printf|fopen|malloc|calloc|realloc|free|time)\s*\(", code)),
              "source: %s calls the C library directly (only aim_os.c and the CLI may)" % f)
    h = read(os.path.join(root, "include/acuens_image.h")).decode()
    check('#define AIMG_VERSION "1.0.0"' in h and '#define AIMG_SCHEMA "acuens-image/1"' in h and 'extern "C"' in h, "source: version, schema, extern C")
    for fn in ("aimg_alloc", "aimg_convert_pixfmt", "aimg_crop", "aimg_decode", "aimg_detect", "aimg_dhash",
               "aimg_enc_opts_init", "aimg_encode", "aimg_encode_ico", "aimg_flatten", "aimg_flip",
               "aimg_format_name", "aimg_free", "aimg_hamming64", "aimg_image_free", "aimg_image_new", "aimg_inspect",
               "aimg_load_file", "aimg_metadata", "aimg_orient", "aimg_pad", "aimg_phash", "aimg_pixel_size",
               "aimg_quantize", "aimg_read_file", "aimg_resize", "aimg_rotate", "aimg_save_file", "aimg_selftest",
               "aimg_strerror", "aimg_strip_metadata", "aimg_version", "aimg_write_file"):
        n += 1
        check(re.search(r"\b%s\(" % fn, h), "source: acuens_image.h lacks %s" % fn)
    sh = read(os.path.join(root, "build.sh")).decode()
    for pat, what in ((r"declare -A", "associative arrays"), (r"\$\{\w+,,\}|\$\{\w+\^\^\}", "case conversion"), (r"\bmapfile\b|\breadarray\b", "mapfile"),
                      (r"\|&|&>>", "|& or &>>"), (r"(?<![\w-])-lm\b", "-lm"), (r"/home/|(?<![A-Za-z])[A-Za-z]:[\\/]", "a machine path"), (r"\bcoproc\b", "coproc")):
        n += 1
        check(not re.search(pat, sh), "source: build.sh uses %s (Bash 3.2 / hygiene)" % what)
    check(sh.startswith("#!/usr/bin/env bash") and "set -euo pipefail" in sh, "source: build.sh header")
    check("-std=c99 -O2 -Wall -Wextra -Wpedantic -Werror -ffp-contract=off" in sh and "-march=native" not in sh, "source: build.sh warning flags")
    check("-fsanitize=undefined -fsanitize-trap=all" in sh and "-fsanitize=address,undefined" in sh and "detect_leaks=1:abort_on_error=1" in sh and
          "--target=wasm32 -nostdlib" in sh and "-Wl,--stack-first" in sh and "aarch64-w64-mingw32" in sh and "#include <windows.h>" in sh,
          "source: build.sh sanitizers, wasm32 and ARM64 checks")
    used = "".join(code_only(read(os.path.join(root, f)).decode("utf-8")) for f in files if re.fullmatch(r"src/aim_\w+\.[ch]", f))
    lent = sorted(set(re.findall(r"\bapack_\w+(?=\()", used)))
    check({"apack_deflate", "apack_crc32", "apack_predict_decode"} <= set(lent), "source: acuens/pack is hardly used: %s" % lent)
    check(not re.search(r"\bapk_\w+\(", re.sub(r"\bapk_alloc_\w+", "", used)), "source: a private function of acuens/pack is called")
    codes = dict(re.findall(r"(AIMG_[A-Z_]+) = (-?[0-9]+)", h))
    for name, v in (("OK", 0), ("ERR", -1), ("ERR_ARG", -2), ("ERR_NOMEM", -3), ("ERR_CORRUPT", -4), ("ERR_LIMIT", -5), ("ERR_UNSUPPORTED", -6),
                    ("ERR_IO", -7), ("ERR_CRC", -8)):
        n += 1
        check(codes.get("AIMG_" + name) == str(v), "source: AIMG_%s is not %d" % (name, v))
    check(not os.path.exists(os.path.join(root, "third_party")), "source: third_party/ exists")
    names = [ln.split()[0] for ln in read(os.path.join(root, "test/vectors/index.txt")).decode().splitlines() if ln and ln[0] != "#"]
    there = sorted(f[len("test/vectors/"):] for f in files if f.startswith("test/vectors/") and not f.endswith("/index.txt"))
    check(len(names) > 100 and sorted(names) == there, "source: test/vectors and its index.txt differ: %s" % sorted(set(names) ^ set(there))[:5])
    rc, out, _ = run("git", "-C", root, "ls-files", "-s", "--", "build.sh", "*.py")
    if rc == 0 and out.strip():
        for line in out.splitlines():
            mode, path = line.split()[0], line.split("\t", 1)[1]
            n += 1
            first = read(os.path.join(root, path))[:2]
            check(mode == "100755" or first != b"#!", "source: %s starts with #! but is mode %s in git (git update-index --chmod=+x)" % (path, mode))
    skill = read(os.path.join(root, "skills/acuens-image/SKILL.md")).decode()
    check(80 <= skill.count("\n") <= 130, "source: SKILL.md has %d lines (80 to 130)" % skill.count("\n"))
    log = read(os.path.join(root, "CHANGELOG.md")).decode()
    check(re.search(r"^## v1\.0\.0\b", log, re.M), "source: CHANGELOG.md lacks ## v1.0.0")
    if not FAILS:
        print("audit source: layout of %d files; headers on the allow-list (the public header: stddef.h and stdint.h); no math.h, libm call "
              "or -lm; no network, COM, GDI+, other library's header or call, no other program started; no third_party/; Deflate, checksums and PNG "
              "predictors only by the public functions of acuens/pack; no C library call in the library outside aim_os.c; no __int128; the public API and its error codes complete; Bash 3.2-safe build.sh, scripts "
              "executable in git; ASCII sources, UTF-8 documents, LF everywhere (%d checks)" % (len(LAYOUT), n))


# ---------------------------------------------------------------- deps.lock

LOCK = {"repo": "acuens/pack", "version": "1.0.0", "tag": "v1.0.0", "commit": "286da3530c886a8f06838ea5dcfea63d289cc6a0",
        "url": "https://github.com/acuens/pack/releases/download/v1.0.0/acuens-pack-v1.0.0-source.tar.gz"}
FILES = ["LICENSE", "include/acuens_pack.h", "src/apk_internal.h", "src/apk_util.c", "src/apk_hash.c", "src/apk_deflate.c"]


def audit_deps(root):
    kv, files = {}, {}
    for line in read(os.path.join(root, "deps.lock")).decode().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split()
        if parts[0] == "file":
            if check(len(parts) == 3 and re.fullmatch(r"[0-9a-f]{64}", parts[1]) and parts[2] not in files, "deps: a bad file line: %s" % line):
                files[parts[2]] = parts[1]
        else:
            check(parts[0] not in kv, "deps: %s twice" % parts[0])
            kv[parts[0]] = " ".join(parts[1:])
    for k, v in LOCK.items():
        check(kv.get(k) == v, "deps: %s is %r, want %r" % (k, kv.get(k), v))
    ball = kv.get("tarball_sha256", "")
    check(ball == "pending" or re.fullmatch(r"[0-9a-f]{64}", ball), "deps: tarball_sha256 is neither a SHA-256 nor pending")
    check(sorted(files) == sorted(FILES), "deps: the locked files: %s" % sorted(set(files) ^ set(FILES)))
    cache = os.path.join(root, "build", "_deps", "acuens-pack-v1.0.0")
    ok = 0
    if os.path.isdir(cache):
        for f, sha in files.items():
            p = os.path.join(cache, f)
            if check(os.path.isfile(p), "deps: %s missing from the cache" % f):
                ok += check(hashlib.sha256(read(p)).hexdigest() == sha, "deps: %s in the cache does not match deps.lock" % f)
    if not FAILS:
        print("audit deps: deps.lock pins acuens/pack %s (%s, commit %s, tarball SHA-256 %s) and its %d files; the cache %s" % (
            kv["version"], kv["tag"], kv["commit"][:12], "pending until its release is out" if ball == "pending" else ball[:16] + "...", len(files),
            "matches every one" if ok == len(files) else "is not there (./build.sh deps)"))


# ---------------------------------------------------------------- workflows

PINS = {"actions/checkout": "3d3c42e5aac5ba805825da76410c181273ba90b1", "actions/upload-artifact": "cf430e030ddbb5b0abf93d22962f4752f3646cd9",
        "actions/download-artifact": "9000827ccba6bdab643e8b6fd33ac0654aef8333",
        "actions/attest-build-provenance": "4d101475d8b20a2381f78447822ac1eab6504dd8"}


def yaml_lines_ok(text, name):
    ok = True
    stack_block = None
    for i, line in enumerate(text.split("\n"), 1):
        if "\t" in line:
            ok = check(False, "workflows: %s:%d has a tab" % (name, i))
        s = line.strip()
        ind = len(line) - len(line.lstrip(" "))
        if stack_block is not None:
            if s and ind <= stack_block:
                stack_block = None
            else:
                continue
        if not s or s.startswith("#"):
            continue
        if ind % 2:
            ok = check(False, "workflows: %s:%d odd indentation" % (name, i))
        m = re.match(r"^(?:- )?([A-Za-z0-9_.-]+|'[^']*'|\"[^\"]*\"):(?:\s+(.*))?$", s)
        if m and m.group(2):
            v = re.sub(r"\s+#.*$", "", m.group(2))
            if v in ("|", ">", "|-", ">-"):
                stack_block = ind
            elif not (v[0] in "'\"[{" or re.match(r"^\$\{\{.*\}\}$", v)) and ": " in v:
                ok = check(False, "workflows: %s:%d an unquoted value with ': '" % (name, i))
    return ok


def audit_workflows(d):
    ci = read(os.path.join(d, "ci.yml")).decode()
    rel = read(os.path.join(d, "release.yml")).decode()
    for name, t in (("ci.yml", ci), ("release.yml", rel)):
        yaml_lines_ok(t, name)
        check(re.search(r"^on:\n  workflow_dispatch:", t, re.M) and not re.search(r"^\s+(push|pull_request|schedule):", t, re.M),
              "workflows: %s must start by hand only" % name)
        for use in re.findall(r"uses: (\S+)", t):
            act, _, ref = use.partition("@")
            check(act in PINS and ref == PINS[act], "workflows: %s uses %s not pinned to the agreed commit" % (name, use))
        check("ubuntu-24.04" in t and "macos-26" in t and "windows-latest" in t, "workflows: %s runners" % name)
        check("retention-days: 1" in t and "persist-credentials: false" in t, "workflows: %s artifact retention / credentials" % name)
        check(not re.search(r"(?i)pwsh|powershell|\.ps1\b|shell: cmd", t), "workflows: %s uses PowerShell or cmd" % name)
        check(re.search(r"^defaults:\n  run:\n    shell: bash$", t, re.M) or len(re.findall(r"^\s+(?:- )?run:", t, re.M)) == len(re.findall(r"^\s+shell: bash$", t, re.M)),
              "workflows: %s has a step without shell: bash" % name)
        check(re.search(r"^permissions:(?: \{\}|\n  contents: read)$", t, re.M), "workflows: %s must start with read-only permissions or none" % name)
    check("./build.sh deps" in ci, "workflows: ci.yml does not resolve deps.lock first")
    check("all_platforms" in ci and "CC: clang" in ci, "workflows: ci (Clang, all_platforms)")
    guard = "if: ${{ !inputs.dry_run && !github.event.repository.private }}"
    check(re.search(re.escape(guard) + r"\n\s+uses: actions/attest-build-provenance@", rel), "workflows: the attestation step lacks its guard: " + guard)
    check("REQUIRE_WASM: 1" in ci and "REQUIRE_WASM=1 ./build.sh audit wasm" in rel and "REQUIRE_WASM: 1" in rel,
          "workflows: the wasm32 audits must run with REQUIRE_WASM=1 (no green run without the module)")
    for needle in ("Extract release highlights", "### What's changed", "### Highlights", "**Full Changelog**", "release-changelog",
                   "SHA256SUMS.txt", "acuens-release.json", "attest-build-provenance", "dry_run", "AIMG_VERSION", "./build.sh deps",
                   "git archive", "gh release create", "acuens_image-$TAG.wasm"):
        check(needle in rel, "workflows: release.yml lacks %r" % needle)
    try:
        import yaml  # noqa: F401  (only where installed)
        for name, t in (("ci.yml", ci), ("release.yml", rel)):
            yaml.safe_load(t)
        parsed = "PyYAML parses both"
    except ImportError:
        parsed = "PyYAML not installed: line checks only"
    if not FAILS:
        print("audit workflows: ci.yml and release.yml start by hand only, actions pinned to the agreed commits, ubuntu-24.04 / "
              "macos-26 / windows-latest, every step in bash, read-only by default, artifacts kept 1 day; release notes standard (CHANGELOG section, git log fallback, Full "
              "Changelog), SHA256SUMS.txt, acuens-release.json, the wasm32 module, SLSA attestation for public repositories; %s" % parsed)


# ---------------------------------------------------------------- privacy

PRIV = [("a Windows user directory", re.compile(rb"(?i)\b[a-z]:[/\\]+(?:users|home)[/\\]+[a-z0-9._-]+")),
        ("an MSYS drive path to a user directory", re.compile(rb"(?i)/[a-z]/(?:users|home)/[a-z0-9._-]+")),
        ("a Unix home directory", re.compile(rb"/(?:home|Users)/[a-z][a-z0-9._-]+/")),
        ("a GitHub token", re.compile(rb"github_pat_[A-Za-z0-9_]{20,}|\bgh[pousr]_[A-Za-z0-9]{30,}")),
        ("a private key", re.compile(rb"-----BEGIN [A-Z ]*PRIV" + rb"ATE KEY-----")),
        ("an API key", re.compile(rb"\bsk-[A-Za-z0-9]{32,}|\bAKIA[0-9A-Z]{16}\b"))]
EMAIL = re.compile(rb"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}")
EMAIL_OK = re.compile(rb"[0-9]+\+[a-z0-9-]+@users\.noreply\.github\.com|noreply@github\.com")
IDENTITY = "Acuens <367625276+acuens@users.noreply.github.com>"


def leaks(data):
    out = [what for what, rx in PRIV if rx.search(data)]
    out += ["an e-mail address %s" % m.group(0).decode("utf-8", "replace") for m in EMAIL.finditer(data) if not EMAIL_OK.fullmatch(m.group(0))]
    return out


def audit_privacy(root, any_author):
    nfiles = nobj = 0
    remotes = []
    for f in tracked(root):
        p = os.path.join(root, f)
        if os.path.isfile(p):
            nfiles += 1
            for what in leaks(read(p)):
                check(False, "privacy: %s in %s" % (what, f))
    rc, out, _ = run("git", "-C", root, "cat-file", "--batch-all-objects", "--batch-check")
    if rc == 0:
        for line in out.splitlines():
            sha = line.split()[0]
            rc2, body, _ = run("git", "-C", root, "cat-file", "-p", sha)
            nobj += 1
            for what in leaks(body.encode("utf-8", "replace")):
                check(False, "privacy: %s in git object %s" % (what, sha))
        rc, who, _ = run("git", "-C", root, "log", "--all", "--format=%an <%ae>%n%cn <%ce>")
        if not any_author:
            for w in set(who.split("\n")) - {""}:
                check(w == IDENTITY, "privacy: commit identity %s (want %s)" % (w, IDENTITY))
        rc, rem, _ = run("git", "-C", root, "remote", "-v")
        for name, url in sorted({tuple(ln.split()[:2]) for ln in rem.splitlines() if len(ln.split()) >= 2}):
            why = remote_problem(url, any_author)
            remotes.append(name if why else "%s %s" % (name, url))
            check(why is None, "privacy: remote %s: %s" % (name, why))  # the URL itself is never printed
    if not FAILS:
        print("audit privacy: %d tracked files and %d git objects without personal paths, tokens, keys, or e-mail addresses other "
              "than GitHub noreply; %s; remotes: %s" % (nfiles, nobj, "any author accepted" if any_author else
                                                                                   "every commit by " + IDENTITY, ", ".join(remotes) or "none"))


OFFICIAL = re.compile(r"https://github\.com/acuens/image(?:\.git)?/?")
CLEAN_URL = re.compile(r"(https://|ssh://git@|git@)[A-Za-z0-9.-]+(?::[0-9]+)?[:/][A-Za-z0-9._~/-]*")


def remote_problem(url, any_author):
    """None for a remote that may stay, else what is wrong with it"""
    if OFFICIAL.fullmatch(url):
        return None
    if not any_author:
        return "only https://github.com/acuens/image before the first push (AUDIT_IDENTITY=0 for other clones)"
    m = CLEAN_URL.fullmatch(url)
    if not m:
        return "not a plain https:// or git@ URL (credentials, a query, a local path?)"
    found = leaks(url[len(m.group(1)):].encode("utf-8"))
    return found[0] if found else None


def remote_selftest():
    """the privacy audit on a throwaway repository with clean and with leaking remotes: exit codes as expected"""
    if not tool("git"):
        print("audit privacy remotes: self-test skipped (no git)")
        return
    token, at, gh, users, home = "ghp_" + "Z" * 36, "@", "github.com/acuens/image", "/Us" + "ers/someone/", "/ho" + "me/someone/"
    cases = [(None, False, 0), ("https://%s.git" % gh, False, 0), ("https://%s.git" % gh, True, 0), ("https://" + gh, True, 0),
             ("https://github.com/someone/fork.git", True, 0), ("git" + at + "github.com:acuens/image.git", True, 0),
             ("https://github.com/someone/fork.git", False, 1), ("https://x-access-token:" + token + at + gh, True, 1),
             ("https://" + token + at + gh, True, 1), ("https://user:secret" + at + gh, True, 1),
             ("https://%s.git?access_token=%s" % (gh, token), True, 1), ("C:" + users + "image", True, 1),
             (home + "image.git", True, 1), ("file:///srv/git/image.git", True, 1), ("../image", True, 1),
             ("https://github.com/someone" + at + "example.com/image", True, 1)]
    base = os.path.abspath("build")
    os.makedirs(base, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="remote-audit-", dir=base)
    name, mail = IDENTITY[:-1].split(" <")
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME=name, GIT_AUTHOR_EMAIL=mail,
               GIT_COMMITTER_NAME=name, GIT_COMMITTER_EMAIL=mail)
    bad = 0
    try:
        with open(os.path.join(tmp, "README"), "w") as f:
            f.write("remote audit fixture" + chr(10))
        for cmd in (["init", "-q"], ["add", "README"], ["commit", "-q", "-m", "fixture"]):
            subprocess.run(["git", "-C", tmp] + cmd, env=env, check=True, capture_output=True)
        for url, aa, want in cases:
            subprocess.run(["git", "-C", tmp, "remote", "remove", "origin"], env=env, capture_output=True)
            if url:
                subprocess.run(["git", "-C", tmp, "remote", "add", "origin", url], env=env, check=True, capture_output=True)
            p = subprocess.run([sys.executable, "-I", os.path.abspath(__file__), "--privacy", tmp, "--no-selftest"] +
                               (["--any-author"] if aa else []), env=env, capture_output=True)
            got = 0 if p.returncode == 0 else 1
            leaked = token.encode() in p.stdout + p.stderr
            if got != want or leaked:
                bad += 1
                check(False, "privacy self-test: remote case %d (%s) exit %d, want %d%s" % (
                    cases.index((url, aa, want)) + 1, "--any-author" if aa else "default", got, want, ", token printed" if leaked else ""))
    finally:
        def unlock(fn, path, _):
            os.chmod(path, 0o700)
            fn(path)
        shutil.rmtree(tmp, onerror=unlock)
    if not bad:
        print("audit privacy remotes: %d cases on a scratch repository: no remote and https://github.com/acuens/image(.git) pass, "
              "with --any-author clean https:// and git@ remotes pass; tokens, passwords, queries, local paths and e-mail "
              "addresses fail (exit 1, the URL never printed)" % len(cases))


def main(argv):
    a = argv[1:]
    if not a:
        print(__doc__)
        return 2
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    i = 0
    any_author = "--any-author" in a
    while i < len(a):
        if a[i] == "--binaries":
            osname = a[a.index("--os") + 1]
            cli_max = int(a[a.index("--cli-max") + 1])
            gmax = a[a.index("--glibc-max") + 1] if "--glibc-max" in a else "2.34"
            audit_binaries(a[i + 1], osname, cli_max, gmax)
            i += 2
        elif a[i] == "--source":
            audit_source(a[i + 1])
            i += 2
        elif a[i] == "--deps":
            audit_deps(a[i + 1])
            i += 2
        elif a[i] == "--workflows":
            audit_workflows(a[i + 1])
            i += 2
        elif a[i] == "--privacy":
            audit_privacy(a[i + 1], any_author)
            if "--no-selftest" not in a:
                remote_selftest()
            i += 2
        elif a[i] == "--wasm":
            audit_wasm(a[i + 1], int(a[a.index("--wasm-max") + 1]), os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "include",
                                                                                 "acuens_image.h"))
            i += 2
        else:
            i += 1
    if FAILS:
        print("audit: %d failures" % len(FAILS))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
