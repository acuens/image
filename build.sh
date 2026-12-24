#!/usr/bin/env bash
# Builds, tests, benchmarks and audits acuens/image. Linux, macOS, Windows (MSYS2 or Git Bash with
# MinGW-w64). Runs under Bash 3.2 (macOS /bin/bash) to 5.x.
#
#   ./build.sh                  deps, build, test, bench, audit
#   ./build.sh deps             acuens/pack into build/_deps/acuens-pack-v1.0.0/, every file checked against deps.lock:
#                               from ACUENS_PACK_DIR, else the checked cache, else the locked release URL
#   ./build.sh update-deps TAG  lock a published release of acuens/pack (its tarball and acuens-release.json)
#   ./build.sh build            build/acuens-image (the CLI, one stripped file), build/libacuens_image.a (aim_*.o only)
#                               and build/libacuens_pack.a (hashes, Deflate and predictors of acuens/pack)
#   ./build.sh test [PART]      PART: unit      test_image (every format, bombs, allocation failures, mutation fuzzing),
#                                               embed_test (the public header and the two archives alone),
#                                               cli_fault_test (disk write failures, no half-written file)
#                                     sanitize  test_image and cli_fault_test under Clang's trapping UBSan, and
#                                               under ASan + UBSan + LSan on Linux
#                                     cli       --selftest and test/cli_test.py (the CLI contract, GCC against
#                                               Clang output byte for byte where both exist)
#                                     interop   test/interop_parity.py (Pillow, cjpeg / djpeg, ffmpeg: those it finds)
#                                     all (default): these four, side by side
#   ./build.sh bench            the CLI's --bench; fails when a gate is missed (BENCH_GATE=0: only reports)
#   ./build.sh wasm             build/acuens_image.wasm: the library for wasm32 with no C library, no import
#   ./build.sh audit [PART]     hard gates; PART: binaries, source, workflows, privacy, deps, arm64, wasm or all (default)
#
# Environment (all optional):
#   ACUENS_PACK_DIR  a checkout or unpacked release of acuens/pack (offline); its files must match deps.lock
#   CC          C compiler. Default: cc (gcc on Windows)
#   AR          archiver. Default: ar (llvm-ar where there is no ar)
#   PYTHON      Python 3.8+. Default: .venv's python, then python3, then python. Pillow in it: more of test interop
#   CURL        the curl for deps. Default: curl on PATH
#   SANITIZE=0  skip the sanitizer builds
#   FUZZ        mutations per fuzz group in test_image. Default: 2000
#   INTEROP     more arguments for test/interop_parity.py, such as --require-pillow
#   NODE        the node for test/wasm_host.mjs (audit wasm). Default: node on PATH (none: skipped)
#   REQUIRE_WASM=1  audit wasm fails when there is no clang with a wasm32 target (CI and releases)
#   AUDIT_IDENTITY=0  audit privacy without checking commit authors
set -euo pipefail
cd "$(dirname "$0")"

# the CLI's size in bytes, at most: Windows GCC / Clang, Linux GCC / Clang, macOS; the wasm32 library
MAX_WIN_GCC=235000
MAX_WIN_CLANG=275000
MAX_LINUX_GCC=225000
MAX_LINUX_CLANG=265000
MAX_MACOS=265000
MAX_WASM=174080
MACOS_MIN=12.0
GLIBC_MAX=2.34
DEP=build/_deps/acuens-pack-v1.0.0
WARN=(-std=c99 -O2 -Wall -Wextra -Wpedantic -Werror -ffp-contract=off -Iinclude -Isrc "-I$DEP/include")
CORE_SRC=(src/aim_util.c src/aim_image.c src/aim_jpeg.c src/aim_png.c src/aim_quant.c src/aim_webp.c src/aim_vp8.c src/aim_simple.c
    src/aim_proc.c src/aim_exif.c src/aim_self.c)
LIB_SRC=("${CORE_SRC[@]}" src/aim_os.c)
# acuens/pack's sources that have no operating system in them, as they are; src/aim_dep.h ties their loose ends
PACK_SRC=("$DEP/src/apk_util.c" "$DEP/src/apk_hash.c" "$DEP/src/apk_deflate.c")
PACK_FLAGS=(-include src/aim_dep.h "-I$DEP/src")
SAN=(-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all)
TRAP=(-O1 -g -fsanitize=undefined -fsanitize-trap=all)

die() { echo "build.sh: $*" >&2; exit 1; }

case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*) OS=windows EXE=.exe ;;
    Darwin) OS=macos EXE='' ;;
    Linux) OS=linux EXE='' ;;
    *) die "unsupported system $(uname -s)" ;;
esac
CLI=build/acuens-image$EXE
LIB=build/libacuens_image.a
LIB_PACK=build/libacuens_pack.a

find_python() {
    local c
    for c in "${PYTHON:-}" .venv/bin/python .venv/Scripts/python.exe python3 python; do
        [ -n "$c" ] || continue
        # a python on PATH can be a stub that does not start: run it
        if command -v "$c" >/dev/null 2>&1 && "$c" -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

compiler() {
    local cc=${CC:-cc}
    if [ "$OS" = windows ]; then
        cc=${CC:-gcc}
        "$cc" -dumpmachine 2>/dev/null | grep -Eq 'mingw|windows-gnu' ||
            die "on Windows, CC must be a MinGW-w64 gcc or clang (got $("$cc" -dumpmachine 2>&1))"
    fi
    echo "$cc"
}

# a compiler for this machine's programs, as compiler() requires of CC: on Windows a MinGW-w64
# target, never the MSVC-target clang.exe a hosted runner may have on PATH (other headers and CRT)
is_host_cc() {
    command -v "$1" >/dev/null 2>&1 || return 1
    [ "$OS" != windows ] || "$1" -dumpmachine 2>/dev/null | grep -Eq 'mingw|windows-gnu'
}

is_clang() {
    local defs
    # read whole before matching: no `| grep -q` under pipefail
    defs=$("$1" -dM -E -x c - </dev/null 2>/dev/null || true)
    case $defs in *__clang__*) return 0 ;; *) return 1 ;; esac
}

# ------------------------------------------------------------------ deps.lock

lock_get() { sed -n "s/^$1 //p" deps.lock | head -n 1; }

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1 | tr -d '\\*'
    elif command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -d' ' -f1
    else die "no sha256sum or shasum"; fi
}

lock_files() { sed -n 's/^file [0-9a-f]\{64\} //p' deps.lock; }

# every locked file under dir has its locked SHA-256: 0, else 1 (the first difference on stderr)
verify_tree() {
    local dir=$1 kind sha path got n=0
    while read -r kind sha path; do
        [ "$kind" = file ] || continue
        if [ ! -f "$dir/$path" ]; then echo "deps: $path missing" >&2; return 1; fi
        got=$(sha256_of "$dir/$path")
        if [ "$got" != "$sha" ]; then echo "deps: $path has SHA-256 $got, deps.lock says $sha" >&2; return 1; fi
        n=$((n + 1))
    done <deps.lock
    [ "$n" -gt 0 ] || { echo "deps: deps.lock lists no file" >&2; return 1; }
}

copy_tree() {
    local from=$1 path
    rm -rf "$DEP"
    mkdir -p "$DEP"
    for path in $(lock_files); do
        mkdir -p "$DEP/$(dirname "$path")"
        cp "$from/$path" "$DEP/$path"
    done
}

download() { # url file
    local curl=${CURL:-curl}
    command -v "$curl" >/dev/null 2>&1 || die "deps: no curl to fetch $1 (set ACUENS_PACK_DIR to a local acuens/pack)"
    "$curl" --proto '=https' -fsSL --retry 3 --limit-rate 2M -o "$2" "$1"
}

deps() {
    local n ver url want got tmp
    n=$(lock_files | wc -l | tr -d ' ')
    ver=$(lock_get version)
    [ -n "$ver" ] && [ "$(lock_get repo)" = acuens/pack ] || die "deps.lock: no acuens/pack version"
    if [ -n "${ACUENS_PACK_DIR:-}" ]; then
        verify_tree "$ACUENS_PACK_DIR" || die "deps: ACUENS_PACK_DIR is not acuens/pack $ver as deps.lock pins it"
        # what is in the cache and right stays: another build may be reading it
        verify_tree "$DEP" 2>/dev/null || copy_tree "$ACUENS_PACK_DIR"
        verify_tree "$DEP" || die "deps: the copy in $DEP does not verify"
        echo "deps: acuens/pack $ver from ACUENS_PACK_DIR, $n files verified against deps.lock, cached in $DEP"
        return 0
    fi
    if [ -d "$DEP" ] && verify_tree "$DEP" 2>/dev/null; then
        echo "deps: acuens/pack $ver from the cache $DEP, $n files verified against deps.lock"
        return 0
    fi
    url=$(lock_get url)
    want=$(lock_get tarball_sha256)
    [ "${#want}" = 64 ] || die "deps: deps.lock has no tarball_sha256 yet: ./build.sh update-deps $(lock_get tag) once that release is published, or set ACUENS_PACK_DIR to a local acuens/pack"
    tmp=build/_deps/fetch
    rm -rf "$tmp"
    mkdir -p "$tmp"
    download "$url" "$tmp/src.tar.gz" || die "deps: cannot fetch $url (set ACUENS_PACK_DIR to a local acuens/pack)"
    got=$(sha256_of "$tmp/src.tar.gz")
    [ "$got" = "$want" ] || die "deps: the tarball has SHA-256 $got, deps.lock says $want"
    tar -xzf "$tmp/src.tar.gz" -C "$tmp"
    verify_tree "$tmp/acuens-pack-$(lock_get tag)" || die "deps: the tarball's files do not match deps.lock"
    copy_tree "$tmp/acuens-pack-$(lock_get tag)"
    rm -rf "$tmp"
    verify_tree "$DEP" || die "deps: the copy in $DEP does not verify"
    echo "deps: acuens/pack $ver fetched from $url (tarball SHA-256 checked), $n files verified against deps.lock"
}

update_deps() {
    local tag=${1:-} py base tmp sha commit path
    [[ $tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "update-deps: give a tag, vMAJOR.MINOR.PATCH"
    py=$(find_python) || die "update-deps: needs Python 3.8+"
    base="https://github.com/acuens/pack/releases/download/$tag"
    tmp=build/_deps/update
    rm -rf "$tmp"
    mkdir -p "$tmp"
    download "$base/acuens-pack-$tag-source.tar.gz" "$tmp/src.tar.gz" || die "update-deps: cannot fetch the $tag tarball"
    download "$base/acuens-release.json" "$tmp/release.json" || die "update-deps: cannot fetch acuens-release.json of $tag"
    sha=$(sha256_of "$tmp/src.tar.gz")
    commit=$("$py" -I -c 'import json,sys; m=json.load(open(sys.argv[1])); a=[x for x in m["artifacts"] if x["kind"]=="source"]
assert m["tag"]==sys.argv[2] and a and a[0]["sha256"]==sys.argv[3], "the release does not list this tarball"
print(m["commit"])' "$tmp/release.json" "$tag" "$sha") || die "update-deps: acuens-release.json does not vouch for the tarball"
    tar -xzf "$tmp/src.tar.gz" -C "$tmp"
    if [ "$tag" = "$(lock_get tag)" ]; then # the same version: its files are locked already and may not change
        verify_tree "$tmp/acuens-pack-$tag" || die "update-deps: the published $tag is not the one deps.lock pins"
    fi
    {
        sed -n '1,2p' deps.lock
        echo "repo acuens/pack"
        echo "version ${tag#v}"
        echo "tag $tag"
        echo "commit $commit"
        echo "url $base/acuens-pack-$tag-source.tar.gz"
        echo "tarball_sha256 $sha"
        for path in $(lock_files); do
            [ -f "$tmp/acuens-pack-$tag/$path" ] || die "update-deps: $tag has no $path"
            echo "file $(sha256_of "$tmp/acuens-pack-$tag/$path") $path"
        done
    } >"$tmp/deps.lock"
    sed "s/acuens-pack-v[0-9][0-9.]*/acuens-pack-$tag/g" "$tmp/deps.lock" >deps.lock
    rm -rf "$tmp" "$DEP"
    sed "s/acuens-pack-v[0-9][0-9.]*/acuens-pack-$tag/g" build.sh >build/build.sh.new
    cat build/build.sh.new >build.sh # keeps the file's mode
    rm -f build/build.sh.new
    echo "update-deps: deps.lock now pins acuens/pack $tag ($commit); run ./build.sh deps"
    exit 0 # this script has changed under the shell that reads it
}

need_deps() {
    if [ -n "${ACUENS_PACK_DIR:-}" ] || ! verify_tree "$DEP" >/dev/null 2>&1; then deps; fi
}

# ------------------------------------------------------------------ flags

# code generation for size: no unrolling, no jump tables, no vectorizing; GCC keeps small and
# called-once functions out of line and packs code (alignment 1)
size_flags() {
    if is_clang "$1"; then
        echo -fno-unroll-loops -fno-jump-tables -fno-inline-functions -fno-vectorize -fno-slp-vectorize
    else
        echo -fno-unroll-loops -fno-jump-tables -fno-inline-small-functions -fno-inline-functions-called-once \
            -falign-functions=1 -falign-jumps=1 -falign-loops=1 -falign-labels=1 -fno-tree-vectorize
    fi
}

# objects of the library and the tests: position-independent and hardened where it matters
target_flags() {
    case $OS in
        # No _GNU_SOURCE anywhere: glibc 2.38+ would redirect symbols past GLIBC_2.34. -U first:
        # some distributions' gcc already define _FORTIFY_SOURCE=3.
        linux) echo -fPIE -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 ;;
        macos) echo "-mmacosx-version-min=$MACOS_MIN" -fstack-protector-strong ;;
        # No -fstack-protector on Windows: MinGW's libssp imports ADVAPI32.
        windows) ;;
    esac
}

# the program's link: static runtime pieces on Windows (KERNEL32 and the UCRT only), PIE, RELRO,
# BIND_NOW and no executable stack on Linux; link-time optimization; no unwind tables (C without
# exceptions or longjmp)
link_flags() {
    local cc=$1 f
    case $OS in
        linux)
            f="-pie -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections -Wl,--gc-sections"
            f="$f -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -s"
            if ! is_clang "$cc"; then f="$f -flto -flto-partition=one -fipa-pta"; fi
            echo "$f" ;;
        macos) echo "-flto -fno-asynchronous-unwind-tables -fno-unwind-tables -Wl,-dead_strip" ;;
        windows)
            f="-static -s -Wl,--gc-sections -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va -flto -municode"
            f="$f -fno-asynchronous-unwind-tables -fno-unwind-tables"
            if is_clang "$cc"; then
                f="$f -fuse-ld=lld -Wl,-Xlink=-merge:.eh_frame=.rdata -Wl,-Xlink=-merge:.pdata=.rdata -Wl,-Xlink=-merge:.tls=.rdata"
            else
                f="$f -flto-partition=one -fipa-pta"
            fi
            echo "$f" ;;
    esac
}

cli_max() {
    case $OS in
        windows) if is_clang "$1"; then echo $MAX_WIN_CLANG; else echo $MAX_WIN_GCC; fi ;;
        linux) if is_clang "$1"; then echo $MAX_LINUX_CLANG; else echo $MAX_LINUX_GCC; fi ;;
        macos) echo $MAX_MACOS ;;
    esac
}

archiver() {
    local ar=${AR:-ar}
    command -v "$ar" >/dev/null 2>&1 || ar=llvm-ar
    command -v "$ar" >/dev/null 2>&1 || die "no archiver (set AR)"
    echo "$ar"
}

# ------------------------------------------------------------------ build

# acuens/pack's objects into a directory, with more flags; their names on stdout
pack_objects() {
    local cc=$1 dir=$2 src obj pids="" pid bad=0
    shift 2
    mkdir -p "$dir"
    for src in "${PACK_SRC[@]}"; do
        obj=$dir/$(basename "${src%.c}").o
        "$cc" "${WARN[@]}" "${PACK_FLAGS[@]}" ${1+"$@"} -c -o "$obj" "$src" >&2 &
        pids="$pids $!"
        echo "$obj"
    done
    for pid in $pids; do wait "$pid" || bad=1; done
    [ "$bad" = 0 ]
}

# a program: out dir-for-objects main.c flags...
program() {
    local cc=$1 out=$2 dir=$3 main=$4 objs
    shift 4
    # -Wl, options and libraries among the flags have no use without a link: clang would warn
    objs=$(pack_objects "$cc" "$dir" $(printf '%s\n' ${1+"$@"} | grep -Ev '^(-Wl,|-s$|-pie$|-static$|-municode$|-fuse-ld)' || true)) || return 1
    # shellcheck disable=SC2086
    "$cc" "${WARN[@]}" ${1+"$@"} -o "$out" "${LIB_SRC[@]}" "$main" $objs
}

build_cli() {
    local cc
    cc=$(compiler)
    mkdir -p build
    # plain flags without spaces: split on purpose
    # shellcheck disable=SC2046
    program "$cc" "$CLI" build/obj-cli src/aim_cli.c $(size_flags "$cc") $(target_flags) $(link_flags "$cc")
    if [ "$OS" = macos ]; then
        strip "$CLI"
        codesign --force --sign - "$CLI" # strip invalidates the ad-hoc signature Apple silicon requires
    fi
    echo "cli: $CLI $(wc -c <"$CLI" | tr -d ' ') bytes ($("$CLI" --version), acuens/pack $(lock_get version))"
}

build_lib() {
    local cc ar src obj objs=() extra=() pids="" pid bad=0
    cc=$(compiler)
    ar=$(archiver)
    rm -rf build/obj
    mkdir -p build/obj
    # shellcheck disable=SC2207
    extra=($(size_flags "$cc") $(target_flags) -ffunction-sections -fdata-sections)
    for src in "${LIB_SRC[@]}"; do
        obj=build/obj/$(basename "${src%.c}").o
        "$cc" "${WARN[@]}" "${extra[@]}" -c -o "$obj" "$src" &
        pids="$pids $!"
        objs+=("$obj")
    done
    for pid in $pids; do wait "$pid" || bad=1; done
    [ "$bad" = 0 ] || die "build: a library source does not compile"
    rm -f "$LIB" "$LIB_PACK"
    "$ar" rcs "$LIB" "${objs[@]}"
    # shellcheck disable=SC2046
    "$ar" rcs "$LIB_PACK" $(pack_objects "$cc" build/obj-pack "${extra[@]}")
    echo "lib: $LIB $(wc -c <"$LIB" | tr -d ' ') bytes, ${#objs[@]} objects; $LIB_PACK $(wc -c <"$LIB_PACK" | tr -d ' ') bytes, ${#PACK_SRC[@]} objects"
}

build() {
    build_cli
    build_lib
}

# a test program from the libraries' sources, every allocation counted; extra flags follow
build_test() {
    local cc=$1 out=$2 main=$3
    shift 3
    # shellcheck disable=SC2046
    program "$cc" "$out" "$out.obj" "$main" ${1+"$@"} $(target_flags) -DAIM_TRACK_ALLOC -DAPK_TRACK_ALLOC
}

# ------------------------------------------------------------------ tests

sanitizer_works() {
    local cc=$1
    shift
    echo 'int main(void){return 0;}' >build/san_probe.c
    "$cc" "$@" -o "build/san_probe$EXE" build/san_probe.c >/dev/null 2>&1 && "./build/san_probe$EXE"
}

# the other compiler of this machine, for the GCC-against-Clang determinism check
other_compiler() {
    local cc c
    cc=$(compiler)
    if is_clang "$cc"; then
        for c in gcc cc; do if is_host_cc "$c" && ! is_clang "$c"; then echo "$c"; return 0; fi; done
    else
        if is_host_cc clang && is_clang clang; then echo clang; return 0; fi
    fi
    return 1
}

# a clang for this machine's programs: the tests under the trapping UBSan
host_clang() {
    local c
    for c in "${CC:-}" clang; do
        if [ -n "$c" ] && is_host_cc "$c" && is_clang "$c"; then echo "$c"; return 0; fi
    done
    return 1
}

# any clang, whatever its host target: --target=wasm32 -nostdlib needs no host header or CRT
a_clang() {
    local c
    for c in "${CC:-}" clang; do
        if [ -n "$c" ] && command -v "$c" >/dev/null 2>&1 && is_clang "$c"; then echo "$c"; return 0; fi
    done
    return 1
}

test_unit() {
    local cc
    cc=$(compiler)
    build_test "$cc" "build/test_image$EXE" test/test_image.c
    "./build/test_image$EXE" --vectors test/vectors --work build/unit --fuzz "${FUZZ:-2000}"
    build_test "$cc" "build/cli_fault_test$EXE" test/cli_fault_test.c
    "./build/cli_fault_test$EXE" build/fault
    build_lib
    # the public header alone, no include path to acuens/pack
    "$cc" -std=c99 -O2 -Wall -Wextra -Wpedantic -Werror -Iinclude -o "build/embed_test$EXE" test/embed_test.c -Lbuild -lacuens_image -lacuens_pack
    "./build/embed_test$EXE"
}

# test_image or cli_fault_test (main, name) from compiler cc with a sanitizer's flags, built and run
sanitized() {
    local cc=$1 main=$2 kind=$3 out=build/$2_$3 rc=0
    shift 3
    build_test "$cc" "$out$EXE" "test/$main.c" "$@"
    if [ "$main" = test_image ]; then
        "./$out$EXE" --vectors test/vectors --work "$out.d" --fuzz "${FUZZ:-2000}" >"$out.log" 2>&1 || rc=$?
    else
        "./$out$EXE" "$out.d" >"$out.log" 2>&1 || rc=$?
    fi
    if [ "$rc" != 0 ]; then cat "$out.log"; echo "$main ($kind): exit code $rc"; return 1; fi
    if [ "$kind" = asan ]; then kind="ASan + UBSan + LSan"; else kind="UBSan (trap)"; fi
    echo "$kind: $(tail -n 1 "$out.log")"
}

test_sanitize() {
    local cc clang pids="" pid bad=0 t
    if [ "${SANITIZE:-1}" = 0 ]; then echo "sanitizers: skipped (SANITIZE=0)"; return 0; fi
    cc=$(compiler)
    mkdir -p build
    if clang=$(host_clang) && sanitizer_works "$clang" "${TRAP[@]}"; then
        for t in test_image cli_fault_test; do sanitized "$clang" $t ubsan "${TRAP[@]}" & pids="$pids $!"; done
    else
        echo "UBSan (trap): skipped (no clang for this host that builds -fsanitize-trap=all; on Windows a MinGW-w64 clang)"
    fi
    if [ "$OS" = linux ]; then
        sanitizer_works "$cc" -fsanitize=address,undefined ||
            die "test: the compiler cannot build with -fsanitize=address,undefined (SANITIZE=0 to skip)"
        export ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:quarantine_size_mb=64 UBSAN_OPTIONS=print_stacktrace=1
        for t in test_image cli_fault_test; do sanitized "$cc" $t asan "${SAN[@]}" & pids="$pids $!"; done
    fi
    for pid in $pids; do wait "$pid" || bad=1; done
    [ "$bad" = 0 ]
}

test_cli() {
    local py occ alt=""
    py=$(find_python) || die "test: needs Python 3.8+ (set PYTHON)"
    "$CLI" --selftest | tail -n 1
    # the same program from the other compiler, not optimized for size: its output must match byte for byte
    if occ=$(other_compiler); then
        # shellcheck disable=SC2046
        program "$occ" "build/acuens-image-alt$EXE" build/obj-alt src/aim_cli.c $(target_flags) $([ "$OS" = windows ] && echo -municode)
        alt="--cli2 build/acuens-image-alt$EXE"
    else
        echo "acuens-image-alt: skipped (no other compiler for this host; on Windows a MinGW-w64 one)"
    fi
    # shellcheck disable=SC2086
    "$py" -I test/cli_test.py --cli "$CLI" --work build/cli --vectors test/vectors --golden test/golden.json $alt
}

test_interop() {
    local py
    py=$(find_python) || die "test: needs Python 3.8+ (set PYTHON)"
    # shellcheck disable=SC2086
    "$py" -I test/interop_parity.py --cli "$CLI" --work build/parity --json build/parity.json ${INTEROP:-}
}

run_tests() {
    local part pids="" bad=0 pid
    mkdir -p build
    case ${1:-all} in
        unit) test_unit; return ;;
        sanitize) test_sanitize; return ;;
        cli) build_cli; test_cli; return ;;
        interop) build_cli; test_interop; return ;;
        all) ;;
        *) die "test: unknown part $1 (unit, sanitize, cli, interop, all)" ;;
    esac
    build_cli # never test a stale program
    # they share nothing but the program just built: side by side, each with its output in one piece
    for part in unit sanitize cli interop; do
        ("test_$part") >"build/test-$part.log" 2>&1 &
        pids="$pids $!:$part"
    done
    for pid in $pids; do
        part=${pid#*:}
        if wait "${pid%%:*}"; then echo "--- test $part: PASS"; else echo "--- test $part: FAIL"; bad=1; fi
        cat "build/test-$part.log"
    done
    [ "$bad" = 0 ] || die "test: failures above"
}

bench() {
    local text
    text=$("$CLI" --bench)
    echo "$text"
    case $text in
        *"all gates met"*) ;;
        *) [ "${BENCH_GATE:-1}" = 0 ] || die "bench: a gate was missed (BENCH_GATE=0 on a shared machine)" ;;
    esac
}

# ------------------------------------------------------------------ WebAssembly, ARM64

# the library for wasm32: no C library (no header beyond the compiler's own), nothing imported; the
# aimg_wasm_ functions and every public one but those for files exported. The stack comes first in
# memory: running over it traps, where it would otherwise write over the data. Returns 0 with a fresh
# build/acuens_image.wasm; 2 when there is no clang or the probe shows it has no wasm32 target; 1 on
# any other failure (never a stale file)
build_wasm() {
    local c exports=() f src objs=() dir=build/obj-wasm
    mkdir -p "$dir" || return 1
    rm -f build/acuens_image.wasm build/wasm_probe.c build/wasm_probe.o || return 1
    c=$(a_clang) || { echo "wasm: skipped (no clang)"; return 2; }
    if ! echo 'int f(void){return 0;}' >build/wasm_probe.c; then echo "wasm: cannot write build/wasm_probe.c" >&2; return 1; fi
    if ! "$c" --target=wasm32 -nostdlib -c -o build/wasm_probe.o build/wasm_probe.c >/dev/null 2>&1; then
        rm -f build/wasm_probe.c build/wasm_probe.o
        echo "wasm: skipped ($c has no wasm32 target)"
        return 2
    fi
    rm -f build/wasm_probe.c build/wasm_probe.o
    for f in $(grep -oE '\baimg_[a-z0-9_]+\(' include/acuens_image.h | tr -d '(' | sort -u); do
        case $f in *_file) ;; *) exports+=("-Wl,--export=$f") ;; esac
    done
    local flags=(--target=wasm32 -nostdlib "${WARN[@]}" -Oz -flto -mbulk-memory -fvisibility=hidden)
    for src in "${PACK_SRC[@]}"; do
        objs+=("$dir/$(basename "${src%.c}").o")
        "$c" "${flags[@]}" "${PACK_FLAGS[@]}" -c -o "$dir/$(basename "${src%.c}").o" "$src" || { echo "wasm: $src does not compile" >&2; return 1; }
    done
    if ! "$c" "${flags[@]}" -Wl,--no-entry -Wl,--stack-first -Wl,-z,stack-size=262144 -Wl,--gc-sections -Wl,--strip-all \
        "${exports[@]}" -o build/acuens_image.wasm "${CORE_SRC[@]}" src/aim_wasm.c "${objs[@]}"; then
        rm -f build/acuens_image.wasm
        echo "wasm: the wasm32 build failed" >&2
        return 1
    fi
    if [ ! -s build/acuens_image.wasm ]; then echo "wasm: no build/acuens_image.wasm" >&2; return 1; fi
    echo "wasm: build/acuens_image.wasm $(wc -c <build/acuens_image.wasm | tr -d ' ') bytes"
}

# ARM64: the sources compile for Windows on ARM (Clang, -Werror), the same C as everywhere. Without
# an aarch64 sysroot the MinGW CRT headers next to clang serve: they are the same for both CPUs.
# The probe includes windows.h: a Linux clang finds some stdlib.h but no Windows header.
arm64_check() {
    local c d inc="" sys=() to
    for c in clang "${CC:-}"; do
        [ -n "$c" ] && command -v "$c" >/dev/null 2>&1 && is_clang "$c" || continue
        if ! echo '#include <windows.h>' | "$c" --target=aarch64-w64-mingw32 -x c -fsyntax-only - >/dev/null 2>&1; then
            d=$(dirname "$(command -v "$c")")
            for inc in "$d/../aarch64-w64-mingw32/include" "$d/../include" "$d/../x86_64-w64-mingw32/include" /usr/x86_64-w64-mingw32/include; do
                [ -f "$inc/windows.h" ] && break
            done
            [ -f "$inc/windows.h" ] || { echo "audit arm64: skipped (no MinGW headers for clang)"; return 0; }
            if command -v cygpath >/dev/null 2>&1; then inc=$(cygpath -m "$inc"); fi
            sys=(-isystem "$inc")
        fi
        to=("$c" --target=aarch64-w64-mingw32 ${sys[@]+"${sys[@]}"} "${WARN[@]}" -fsyntax-only)
        "${to[@]}" "${LIB_SRC[@]}" src/aim_cli.c src/aim_wasm.c test/embed_test.c
        "${to[@]}" "${PACK_FLAGS[@]}" "${PACK_SRC[@]}"
        "${to[@]}" -DAIM_TRACK_ALLOC -DAPK_TRACK_ALLOC test/test_image.c test/cli_fault_test.c
        echo "audit arm64: ${#LIB_SRC[@]} library sources, acuens/pack's ${#PACK_SRC[@]}, the CLI and the tests compile for aarch64-w64-mingw32 with -Werror"
        return 0
    done
    echo "audit arm64: skipped (no clang)"
}

wasm_check() {
    local py rc=0
    py=$(find_python) || die "audit: needs Python 3.8+"
    build_wasm || rc=$?
    if [ "$rc" = 1 ]; then echo "audit wasm: FAIL (the wasm32 module was not built)" >&2; return 1; fi
    if [ "$rc" = 2 ]; then
        if [ "${REQUIRE_WASM:-0}" = 1 ]; then echo "audit wasm: FAIL (REQUIRE_WASM=1 and no clang with a wasm32 target)" >&2; return 1; fi
        return 0
    fi
    "$py" -I test/audit.py --wasm build/acuens_image.wasm --wasm-max "$MAX_WASM"
    # the module in a real engine: every format both ways, sizes at the 32-bit edge
    if command -v "${NODE:-node}" >/dev/null 2>&1; then "${NODE:-node}" test/wasm_host.mjs build/acuens_image.wasm test/vectors
    else echo "wasm_host: skipped (no node: set NODE)"; fi
}

audit() {
    local py
    py=$(find_python) || die "audit: needs Python 3.8+"
    case ${1:-all} in
        binaries)
            [ -x "$CLI" ] || build_cli
            [ -f "$LIB" ] || build_lib
            "$py" -I test/audit.py --binaries build --os "$OS" --cli-max "$(cli_max "$(compiler)")" --glibc-max "$GLIBC_MAX" ;;
        source) "$py" -I test/audit.py --source . ;;
        deps) "$py" -I test/audit.py --deps . ;;
        workflows) "$py" -I test/audit.py --workflows .github/workflows ;;
        privacy)
            if [ "${AUDIT_IDENTITY:-1}" = 0 ]; then "$py" -I test/audit.py --privacy . --any-author
            else "$py" -I test/audit.py --privacy .; fi ;;
        arm64) arm64_check ;;
        wasm) wasm_check ;;
        all)
            audit binaries
            "$py" -I test/audit.py --source . --deps . --workflows .github/workflows
            audit privacy
            arm64_check
            wasm_check
            echo "audit: all gates PASS" ;;
        *) die "audit: unknown part $1 (binaries, source, deps, workflows, privacy, arm64, wasm, all)" ;;
    esac
}

case ${1:-all} in
    deps) deps ;;
    update-deps) update_deps "${2:-}" ;;
    build) need_deps; build ;;
    test) need_deps; run_tests "${2:-all}" ;;
    bench) need_deps; [ -x "$CLI" ] || build_cli; bench ;;
    wasm) need_deps; build_wasm ;;
    audit) need_deps; audit "${2:-all}" ;;
    all) deps; build; run_tests; bench; audit all ;;
    *) die "unknown command $1 (deps, update-deps, build, test, bench, wasm, audit)" ;;
esac
