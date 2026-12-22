/*
 * aim_os.c - what needs an operating system: memory, whole files by UTF-8 path, a clock. Not in the
 * WebAssembly build.
 *
 * A file is written under a temporary name in its own directory and renamed into place when it is
 * complete. Windows: kernel32 only, \\?\ paths. Linux, macOS: POSIX 2008.
 */
#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include "aim_internal.h"

#include <stdlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0601
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
typedef HANDLE os_file;
typedef wchar_t pchar; /* a path's characters */
#define NO_FILE INVALID_HANDLE_VALUE
#else
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
typedef int os_file;
typedef char pchar;
#define NO_FILE (-1)
#endif

enum { TMP_LEN = 24 }; /* ".aim-", 16 digits, ".t", a NUL */

void *aim_sys_malloc(size_t n) { return malloc(n); }
void *aim_sys_realloc(void *p, size_t n) { return realloc(p, n); }
void aim_sys_free(void *p) { free(p); }

#if defined(_WIN32)

uint64_t aim_clock_ns(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)(t.QuadPart / f.QuadPart) * 1000000000u + (uint64_t)(t.QuadPart % f.QuadPart) * 1000000000u / (uint64_t)f.QuadPart;
}

/* the absolute path with \\?\ in front, which lifts MAX_PATH; devices (NUL) stay \\.\NUL */
static wchar_t *full_path(const char *path, int *rc) {
    const size_t len = strlen(path);
    wchar_t *w = NULL, *full = NULL;
    DWORD n, k, pre = 4;
    int m;
    *rc = AIMG_ERR_IO;
    if (!len || len > 65535 || !(m = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)len, NULL, 0))) return NULL;
    *rc = AIMG_ERR_NOMEM;
    if (!(w = (wchar_t *)aim_malloc(((size_t)m + 1) * sizeof *w))) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)len, w, m);
    w[m] = 0;
    n = GetFullPathNameW(w, 0, NULL, NULL);
    if (n && !(full = (wchar_t *)aim_malloc(((size_t)n + 8) * sizeof *full))) {
        aim_free(w);
        return NULL;
    }
    k = n ? GetFullPathNameW(w, n, full + 8, NULL) : 0;
    aim_free(w);
    if (!k || k >= n) {
        aim_free(full);
        *rc = AIMG_ERR_IO;
        return NULL;
    }
    if (full[8] == '\\' && full[9] == '\\') {
        pre = 0;
        if (full[10] != '?' && full[10] != '.') pre = 7; /* \\server\share: \\?\UNC\server\share */
    }
    if (pre == 7) {
        memcpy(full, L"\\\\?\\UNC", 7 * sizeof *full);
        memmove(full + 7, full + 9, (size_t)k * sizeof *full); /* without one of the two, with the NUL */
    } else {
        if (pre) memcpy(full, L"\\\\?\\", 4 * sizeof *full);
        memmove(full + pre, full + 8, ((size_t)k + 1) * sizeof *full);
    }
    *rc = AIMG_OK;
    return full;
}
static size_t plen(const wchar_t *s) { return (size_t)lstrlenW(s); }
static int is_dirsep(wchar_t c) { return c == '\\' || c == '/'; }
static uint64_t noise(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)t.QuadPart ^ (uint64_t)GetCurrentProcessId() << 40 ^ (uint64_t)GetCurrentThreadId() << 20;
}
static int is_dir(const wchar_t *path) {
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static os_file open_read(const wchar_t *path, uint64_t *size) {
    LARGE_INTEGER s;
    const os_file f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == NO_FILE) return f;
    if (GetFileType(f) != FILE_TYPE_DISK || !GetFileSizeEx(f, &s)) {
        CloseHandle(f);
        return NO_FILE;
    }
    *size = (uint64_t)s.QuadPart;
    return f;
}
/* bytes read: all of n unless the file ends or fails */
static size_t os_read(os_file f, uint8_t *p, size_t n) {
    size_t at = 0;
    while (at < n) {
        DWORD got = 0;
        if (!ReadFile(f, p + at, n - at > (1u << 30) ? 1u << 30 : (DWORD)(n - at), &got, NULL) || !got) break;
        at += got;
    }
    return at;
}
static int os_write(os_file f, const uint8_t *p, size_t n) {
    while (n) {
        DWORD put = 0;
        if (!WriteFile(f, p, n > (1u << 30) ? 1u << 30 : (DWORD)n, &put, NULL) || !put) return AIMG_ERR_IO;
        p += put, n -= put;
    }
    return AIMG_OK;
}
static int os_close(os_file f) { return CloseHandle(f) ? AIMG_OK : AIMG_ERR_IO; }

/* over an old file. A virus scanner may hold a new one for a moment. */
static int os_rename(const wchar_t *from, const wchar_t *to) {
    int i;
    for (i = 0; i < 12; i++) {
        DWORD e;
        if (MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING)) return AIMG_OK;
        e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
        Sleep(15);
    }
    return AIMG_ERR_IO;
}
static void os_remove(const wchar_t *path) { DeleteFileW(path); }

/* 1: an existing device, opened; 0: a file to be made; negative: a directory */
static int open_device(const wchar_t *path, os_file *f) {
    if (is_dir(path)) return AIMG_ERR_IO;
    if (path[0] != '\\' || path[1] != '\\' || path[2] != '.') return 0;
    *f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    return *f == NO_FILE ? AIMG_ERR_IO : 1;
}
static os_file open_new(const wchar_t *path, int *again) {
    const os_file f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    *again = f == NO_FILE && GetLastError() == ERROR_FILE_EXISTS;
    return f;
}

#else

uint64_t aim_clock_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static char *full_path(const char *path, int *rc) {
    const size_t n = strlen(path);
    char *const p = (char *)aim_malloc(n + 1);
    *rc = p ? AIMG_OK : AIMG_ERR_NOMEM;
    if (p) memcpy(p, path, n + 1);
    return p;
}
static size_t plen(const char *s) { return strlen(s); }
static int is_dirsep(char c) { return c == '/'; }
static uint64_t noise(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (uint64_t)t.tv_sec << 30 ^ (uint64_t)t.tv_nsec ^ (uint64_t)getpid() << 40;
}

static os_file open_read(const char *path, uint64_t *size) {
    struct stat s;
    const os_file f = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (f < 0) return NO_FILE;
    if (fstat(f, &s) || !S_ISREG(s.st_mode)) {
        close(f);
        return NO_FILE;
    }
    *size = (uint64_t)s.st_size;
    return f;
}
static size_t os_read(os_file f, uint8_t *p, size_t n) {
    size_t at = 0;
    while (at < n) {
        const ssize_t k = read(f, p + at, n - at > (1u << 30) ? 1u << 30 : n - at);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        at += (size_t)k;
    }
    return at;
}
static int os_write(os_file f, const uint8_t *p, size_t n) {
    while (n) {
        const ssize_t k = write(f, p, n > (1u << 30) ? 1u << 30 : n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return AIMG_ERR_IO;
        p += k, n -= (size_t)k;
    }
    return AIMG_OK;
}
static int os_close(os_file f) { return close(f) ? AIMG_ERR_IO : AIMG_OK; }
static int os_rename(const char *from, const char *to) { return rename(from, to) ? AIMG_ERR_IO : AIMG_OK; }
static void os_remove(const char *path) { unlink(path); }

static int open_device(const char *path, os_file *f) {
    struct stat s;
    if (stat(path, &s) || S_ISREG(s.st_mode)) return 0;
    if (S_ISDIR(s.st_mode)) return AIMG_ERR_IO;
    *f = open(path, O_WRONLY | O_CLOEXEC);
    return *f < 0 ? AIMG_ERR_IO : 1;
}
static os_file open_new(const char *path, int *again) {
    const os_file f = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    *again = f < 0 && errno == EEXIST;
    return f;
}

#endif

/* a temporary file's name; the number changes with every try */
static void temp_name(pchar *p, uint64_t x) {
    static const char pre[] = ".aim-", post[] = ".t";
    int i;
    x = (x ^ x >> 31) * 0x9E3779B97F4A7C15u;
    for (i = 0; i < 5; i++) *p++ = (pchar)pre[i];
    for (i = 60; i >= 0; i -= 4) *p++ = (pchar)"0123456789abcdef"[x >> i & 15];
    for (i = 0; i < 3; i++) *p++ = (pchar)post[i];
}

int aimg_read_file(const char *path, uint64_t max, uint8_t **out, size_t *out_n) {
    pchar *full;
    os_file f;
    uint64_t size = 0;
    uint8_t *p;
    int rc;
    if (!path || !out || !out_n) return AIMG_ERR_ARG;
    *out = NULL;
    *out_n = 0;
    if (!max) max = 1u << 30;
    if (!(full = full_path(path, &rc))) return rc;
    f = open_read(full, &size);
    aim_free(full);
    if (f == NO_FILE) return AIMG_ERR_IO;
    if (size > max || size > AIM_ALLOC_MAX) {
        os_close(f);
        return AIMG_ERR_LIMIT;
    }
    if (!(p = (uint8_t *)aim_malloc((size_t)size + 1))) rc = AIMG_ERR_NOMEM;
    else if (os_read(f, p, (size_t)size) != size) rc = AIMG_ERR_IO;
    os_close(f);
    if (rc) {
        aim_free(p);
        return rc;
    }
    *out = p;
    *out_n = (size_t)size;
    return AIMG_OK;
}

int aimg_write_file(const char *path, const void *p, size_t n) {
    pchar *full, *tmp = NULL;
    os_file f = NO_FILE;
    int rc, i, device;
    size_t dir;
    if (!path || (!p && n)) return AIMG_ERR_ARG;
    if (!(full = full_path(path, &rc))) return rc;
    device = open_device(full, &f);
    if (device < 0) {
        aim_free(full);
        return device;
    }
    if (!device) {
        int again = 1;
        for (dir = plen(full); dir && !is_dirsep(full[dir - 1]); dir--) {
        }
        if (!(tmp = (pchar *)aim_malloc((dir + TMP_LEN) * sizeof *tmp))) {
            aim_free(full);
            return AIMG_ERR_NOMEM;
        }
        if (dir) memcpy(tmp, full, dir * sizeof *tmp);
        for (i = 0; i < 16 && again && f == NO_FILE; i++) {
            temp_name(tmp + dir, noise() + (uint64_t)i);
            f = open_new(tmp, &again);
        }
    }
    if (f == NO_FILE) {
        rc = AIMG_ERR_IO;
    } else {
#ifdef AIM_TRACK_ALLOC
        if (aim_write_fails()) {
            os_write(f, (const uint8_t *)p, n / 2);
            rc = AIMG_ERR_IO;
        } else
#endif
            rc = os_write(f, (const uint8_t *)p, n);
        if (os_close(f) && !rc) rc = AIMG_ERR_IO;
        if (!rc && tmp) rc = os_rename(tmp, full);
        if (rc && tmp) os_remove(tmp);
    }
    aim_free(tmp);
    aim_free(full);
    return rc;
}

int aimg_load_file(const char *path, const aimg_dec_opts *opts, aimg_image *img) {
    uint8_t *p;
    size_t n;
    int rc;
    if (!img) return AIMG_ERR_ARG;
    memset(img, 0, sizeof *img);
    if ((rc = aimg_read_file(path, 0, &p, &n)) != 0) return rc;
    rc = aimg_decode(p, n, opts, img);
    aim_free(p);
    return rc;
}

int aimg_save_file(const char *path, const aimg_image *img, const aimg_enc_opts *opts) {
    uint8_t *p;
    size_t n;
    int rc;
    if (!path) return AIMG_ERR_ARG;
    if ((rc = aimg_encode(img, opts, &p, &n)) != 0) return rc;
    rc = aimg_write_file(path, p, n);
    aim_free(p);
    return rc;
}
