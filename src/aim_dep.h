/*
 * aim_dep.h - put in front (-include) of the three sources of acuens/pack that build.sh compiles
 * from build/_deps: hashes, Deflate and predictors, and the utilities. They are used as they are.
 *
 * Two loose ends of that subset are tied here, by macros and without a line of acuens/pack copied:
 * its allocator is the C library's (in WebAssembly the one in aim_wasm.c), which the full library
 * has in apk_os.c; and the one place where the utilities mention Zstandard, a dispatcher nothing
 * here calls, has no Zstandard to go to. The header is read first, so that its declarations keep
 * their names and only the calls behind it change.
 */
#ifndef AIM_DEP_H
#define AIM_DEP_H

#if defined(__wasm__) && !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#define apk_sys_malloc aim_sys_malloc
#define apk_sys_realloc aim_sys_realloc
#define apk_sys_free aim_sys_free
#else
#include <stdlib.h>
#define apk_sys_malloc malloc
#define apk_sys_realloc realloc
#define apk_sys_free free
#endif

#include "acuens_pack.h"
#define apack_zstd_enc_run(z, in, in_n, used, out, cap, out_n, finish) APACK_ERR_UNSUPPORTED
#define apack_zstd_dec_run(z, in, in_n, used, out, cap, out_n, finish) APACK_ERR_UNSUPPORTED
#define apack_zstd_enc_free(z) ((void)0)
#define apack_zstd_dec_free(z) ((void)0)

#endif
