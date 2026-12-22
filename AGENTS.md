# AGENTS.md: working on acuens/image

acuens/image is JPEG, PNG, WebP, QOI, BMP, ICO and PNM, resizing, metadata removal and perceptual
hashes in pure C99: `libacuens_image.a`, `include/acuens_image.h`, the CLI `acuens-image`, a wasm32
module. Using it rather than changing it? Read `skills/acuens-image/SKILL.md`. How it works inside:
`docs/ARCHITECTURE.md`.

## Hard rules

- **Pure C99, nothing added**: no third-party code or header, no `<math.h>`, no floating point, no
  network, no system graphics API. The public header includes `<stddef.h>` and `<stdint.h>` only. New
  includes go on `ALLOWED` in `test/audit.py`.
- **acuens/pack is the only dependency** and stays outside: `deps.lock` pins it, `./build.sh deps` checks
  it. Never copy or rewrite Deflate, CRC-32 or PNG predictors here; call `apack_*`. Its three sources
  are compiled unchanged (`src/aim_dep.h` is put in front) into `libacuens_pack.a`.
- **Platform code lives in `src/aim_os.c` only** (and the CLI's `wmain`); `src/aim_wasm.c` takes its place
  under `__wasm__`. Memory goes through `aim_malloc` / `aim_array`, which tests can make fail.
- **Global symbols are `aimg_*` (public) or `aim_*`**; the archive has no `main`.
- **Every size is hostile**: `aim_check_size` before a picture is allocated, products in `uint64_t`; think
  of a 32-bit `size_t`. No pointer or index may wrap: UBSan traps on it.
- **Output never changes by accident**: `test/golden.json` holds the hash of 393 outputs. A better encoder
  may change them (`test/cli_test.py --update-golden`), a refactoring must not. `src/aim_self.c` has
  known answers too. Files under `test/vectors/` come from other encoders
  (`test/interop_parity.py --make-vectors`); never edit them.
- **Zero warnings** with `-std=c99 -O2 -Wall -Wextra -Wpedantic -Werror -ffp-contract=off`: GCC, Clang,
  `aarch64-w64-mingw32`, wasm32. Sources are ASCII with LF line ends; `build.sh` runs in Bash 3.2.
- **Size gates**: the CLI at most 235,000 B (Windows GCC), 275,000 (Windows Clang), 225,000 (Linux GCC),
  265,000 (Linux Clang, macOS); the wasm32 module 174,080 B with no import.
- **CLI contract**: table-driven options in `aim_cli.c`; `--json` anywhere but as an option's value; exit
  2 for the command line, 1 for everything else; with `--json` one line on stdout and nothing on stderr.
- **No private data** in files, commits or remotes (`./build.sh audit privacy`).

## Commands

```sh
./build.sh deps                # acuens/pack by deps.lock, or from ACUENS_PACK_DIR
./build.sh build               # build/acuens-image, build/libacuens_image.a, build/libacuens_pack.a
./build.sh test [PART]         # unit, sanitize, cli, interop; all of them side by side
./build.sh bench               # --bench with its gates
./build.sh audit [PART]        # binaries, source, deps, workflows, privacy, arm64, wasm
```

Environment: `CC`, `PYTHON` (with Pillow for the comparisons), `FUZZ` (mutations per group, default 2000),
`SANITIZE=0`, `INTEROP=--require-pillow`, `NODE`, `REQUIRE_WASM=1`, `BENCH_GATE=0`, `AUDIT_IDENTITY=0`.
