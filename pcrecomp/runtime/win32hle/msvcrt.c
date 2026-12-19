/*
 * msvcrt.c - msvcr120.dll, the Visual C++ 2013 C runtime, for a game that
 * links it dynamically (Desperados: Wanted Dead or Alive is the first).
 *
 * Everything here is cdecl: the caller pops the arguments, so each shim
 * returns with RET(value, 0). A double comes back on the x87 stack (st(0)),
 * as the x86 C ABI has it, except for the _libm_sse2_*_precise helpers that
 * /arch:SSE2 code calls with xmm0 (and xmm1) and gets xmm0 back.
 *
 * Startup: WinMainCRTStartup reads the data imports _acmdln, _fmode and
 * _commode (hle_crt_register binds them to guest variables), runs its
 * initialisers through _initterm(_e) and its exit list through _onexit and
 * exit, and hands WinMain the rest of the command line.
 *
 * The C library: the heap is the guest heap (guest_mem.c), strings and
 * memory work on guest memory in place, printf and scanf read their
 * arguments from the guest stack (wide strings are 16-bit, as on Windows),
 * and a FILE is a 32-byte guest block standing for a host FILE, its path
 * through the drive mapping (hle_path.c), writes into the overlay.
 *
 * Exceptions: lifted code has no exception dispatch, so _CxxThrowException
 * says what was thrown and ends the run; the SEH handlers are never called.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include "win32hle.h"

#define X87_PUSH(v) fp_push_impl(g_st, &g_fp_top, (v))
/* a double return: on the x87 stack, then pop only the return address */
#define RET_F64(v) do { X87_PUSH(v); g_esp += 4; return; } while (0)
#define RET64(v) do { uint64_t _v = (uint64_t)(v); g_eax = (uint32_t)_v; g_edx = (uint32_t)(_v >> 32); g_esp += 4; return; } while (0)

static double a_f64(int i) {
    uint64_t b = (uint64_t)A32(i) | (uint64_t)A32(i + 1) << 32;
    double d;
    memcpy(&d, &b, 8);
    return d;
}
static int32_t a_i32(int i) { return (int32_t)A32(i); }

/* ================================================================ startup */

static uint32_t g_acmdln, g_fmode, g_commode, g_argc_var, g_argv_var, g_environ_var;
static uint32_t g_argv, g_env;
static int g_argc;

/* argv from the command line: Windows' rules for quotes and backslashes */
static void build_args(void) {
    if (g_argv) return;
    const char *cl = hle_command_line();
    if (!cl) cl = "";
    char *buf = malloc(strlen(cl) + 1);
    uint32_t vas[64];
    int n = 0;
    const char *p = cl;
    while (*p && n < 63) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        size_t k = 0;
        int quoted = 0;
        while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
            if (*p == '\\') {
                size_t bs = 0;
                while (*p == '\\') bs++, p++;
                if (*p == '"') {
                    for (size_t i = 0; i < bs / 2; i++) buf[k++] = '\\';
                    if (bs & 1) buf[k++] = '"', p++;
                } else for (size_t i = 0; i < bs; i++) buf[k++] = '\\';
            } else if (*p == '"') {
                quoted = !quoted, p++;
            } else buf[k++] = *p++;
        }
        buf[k] = 0;
        vas[n++] = hle_guest_strdup(buf);
    }
    free(buf);
    uint32_t *argv = (uint32_t *)hle_alloc((uint32_t)(n + 1) * 4);
    for (int i = 0; i < n; i++) argv[i] = vas[i];
    g_argv = hle_va(argv), g_argc = n;
    g_env = hle_va(hle_alloc(4));                      /* an empty environment */
}

static uint32_t var(uint32_t *va, uint32_t value) {
    if (!*va) {
        uint32_t *v = (uint32_t *)hle_alloc(4);
        v[0] = value;
        *va = hle_va(v);
    }
    return *va;
}
static uint32_t get_acmdln(void) { return var(&g_acmdln, hle_guest_strdup(hle_command_line() ? hle_command_line() : "")); }
static uint32_t get_fmode(void)   { return var(&g_fmode, 0); }        /* 0: text, as _O_TEXT by default */
static uint32_t get_commode(void) { return var(&g_commode, 0); }
static uint32_t get_argc(void)    { build_args(); return var(&g_argc_var, (uint32_t)g_argc); }
static uint32_t get_argv(void)    { build_args(); return var(&g_argv_var, g_argv); }
static uint32_t get_environ(void) { build_args(); return var(&g_environ_var, g_env); }
static uint32_t iob(void);

void hle_crt_register(void) {
    win32hle_register_data("_acmdln", get_acmdln);
    win32hle_register_data("_fmode", get_fmode);
    win32hle_register_data("_commode", get_commode);
    win32hle_register_data("__argc", get_argc);
    win32hle_register_data("__argv", get_argv);
    win32hle_register_data("_environ", get_environ);
    win32hle_register_data("__initenv", get_environ);
    win32hle_register_data("_iob", iob);
}

static void c_getmainargs(void) {            /* (&argc, &argv, &env, dowildcard, &startinfo) */
    build_args();
    if (A32(0)) MEM32(A32(0)) = (uint32_t)g_argc;
    if (A32(1)) MEM32(A32(1)) = g_argv;
    if (A32(2)) MEM32(A32(2)) = g_env;
    RET(0, 0);
}
static void c_initterm(void) {               /* (begin, end): void (*)(void) each */
    uint32_t a = A32(0), e = A32(1);
    for (; a < e; a += 4) {
        uint32_t fn = MEM32(a);
        if (fn) hle_call_guest(fn, 0, NULL);
    }
    RET(0, 0);
}
static void c_initterm_e(void) {             /* int (*)(void) each: the first nonzero stops it */
    uint32_t a = A32(0), e = A32(1), r = 0;
    for (; a < e && !r; a += 4) {
        uint32_t fn = MEM32(a);
        if (fn) r = hle_call_guest(fn, 0, NULL);
    }
    RET(r, 0);
}
static void c_set_app_type(void)            { RET(0, 0); }
static void c_crtGetShowWindowMode(void)     { RET(10, 0); }      /* SW_SHOWDEFAULT */
static void c_setusermatherr(void)           { RET(0, 0); }
static void c_crtSetUnhandledExceptionFilter(void) { RET(0, 0); }
static void c_crt_debugger_hook(void)        { RET(0, 0); }
static void c_XcptFilter(void)               { RET(0, 0); }       /* EXCEPTION_CONTINUE_SEARCH */
static void c_except_handler(void)           { RET(1, 0); }       /* ExceptionContinueSearch */
static int  g_threadlocale = 2;                                   /* _DISABLE_PER_THREAD_LOCALE */
static void c_configthreadlocale(void) {
    int prev = g_threadlocale, v = a_i32(0);
    if (v == 1 || v == 2) g_threadlocale = v;
    else if (v == -1) g_threadlocale = 2;
    RET((uint32_t)prev, 0);
}
static void c_ismbblead(void)                { RET(0, 0); }       /* codepage 1252: no lead bytes */

/* _controlfp_s(&current, new, mask): the CRT's abstract control word, with
 * its rounding and precision copied into the lifted x87's word */
static uint32_t g_cw = 0x0009001Fu;                               /* _PC_53, every exception masked */
static void c_controlfp_s(void) {
    uint32_t cur = A32(0), nw = A32(1), mask = A32(2) & 0x000B031Fu;
    g_cw = (g_cw & ~mask) | (nw & mask);
    uint32_t rc = (g_cw >> 8) & 3, pc = (g_cw >> 16) & 3;          /* _RC_*: 0 near, 1 down, 2 up, 3 chop */
    g_fpu_cw = (uint16_t)((g_fpu_cw & ~0x0F00u) | rc << 10 | (pc == 0 ? 3u : pc == 1 ? 2u : 0u) << 8);
    if (cur) MEM32(cur) = g_cw;
    RET(0, 0);
}

/* --- the exit list (atexit, the static destructors) --- */
static uint32_t *g_onexit;
static int g_onexit_n, g_onexit_cap;
static pthread_mutex_t g_onexit_mx = PTHREAD_MUTEX_INITIALIZER;
static void c_onexit(void) {
    uint32_t fn = A32(0);
    pthread_mutex_lock(&g_onexit_mx);
    if (g_onexit_n == g_onexit_cap) {
        g_onexit_cap = g_onexit_cap ? g_onexit_cap * 2 : 64;
        g_onexit = realloc(g_onexit, (size_t)g_onexit_cap * 4);
    }
    g_onexit[g_onexit_n++] = fn;
    pthread_mutex_unlock(&g_onexit_mx);
    RET(fn, 0);
}
/* __dllonexit(fn, &begin, &end): a DLL's own list, a guest array grown by one */
static void c_dllonexit(void) {
    uint32_t fn = A32(0), pb = A32(1), pe = A32(2);
    uint32_t b = MEM32(pb), e = MEM32(pe), n = b && b != 0xFFFFFFFFu ? (e - b) / 4 : 0;
    uint32_t *old = n ? (uint32_t *)hle_ptr(b) : NULL;
    uint32_t *nw = (uint32_t *)hle_heap_alloc((n + 1) * 4, 0);
    if (!nw) RET(0, 0);
    if (n) memcpy(nw, old, n * 4);
    if (old && hle_heap_ok(old)) hle_heap_free(old);
    nw[n] = fn;
    MEM32(pb) = hle_va(nw), MEM32(pe) = hle_va(nw) + (n + 1) * 4;
    RET(fn, 0);
}
static void run_onexit(void) {
    for (;;) {
        pthread_mutex_lock(&g_onexit_mx);
        uint32_t fn = g_onexit_n > 0 ? g_onexit[--g_onexit_n] : 0;
        pthread_mutex_unlock(&g_onexit_mx);
        if (!fn) break;
        hle_call_guest(fn, 0, NULL);
    }
}
static void c_exit(void) {
    int code = a_i32(0);
    fprintf(stderr, "[msvcrt] exit(%d)\n", code);
    run_onexit();
    hle_exit(code);
}
static void c__exit(void) { fprintf(stderr, "[msvcrt] _exit(%d)\n", a_i32(0)); hle_exit(a_i32(0)); }
static void c_cexit(void) { run_onexit(); fflush(NULL); RET(0, 0); }
static void c_amsg_exit(void) { fprintf(stderr, "[msvcrt] runtime error R6%03u\n", A32(0)); hle_exit(255); }
static void c_crtTerminateProcess(void) { fprintf(stderr, "[msvcrt] __crtTerminateProcess(%u)\n", A32(0)); hle_exit((int)A32(0)); }
static void c_crtUnhandledException(void) {
    fprintf(stderr, "[msvcrt] unhandled exception (a security check failed, or a fault the game reported) in sub_%08X\n", g_cur_func);
    hle_exit(3);
}
static void c_invoke_watson(void) {
    fprintf(stderr, "[msvcrt] invalid parameter passed to a CRT function (from sub_%08X)\n", g_cur_func);
    hle_exit(3);
}
static void c_purecall(void) { hle_fatal("pure virtual function call (from sub_%08X)", g_cur_func); }
static void c_terminate(void) { hle_fatal("std::terminate (from sub_%08X)", g_cur_func); }

/* _CxxThrowException(object, ThrowInfo*): no unwinding here, so it says what
 * was thrown (the first catchable type's decorated name, and what() for a
 * std::exception) and ends the run. */
static void c_CxxThrowException(void) {
    uint32_t obj = A32(0), info = A32(1);
    char names[512] = "";
    int is_std = 0;
    if (info) {
        uint32_t cta = MEM32(info + 12);
        uint32_t n = cta ? MEM32(cta) : 0;
        for (uint32_t i = 0; i < n && i < 8; i++) {
            uint32_t ct = MEM32(cta + 4 + 4 * i), td = ct ? MEM32(ct + 4) : 0;
            if (!td) continue;
            const char *nm = (const char *)hle_ptr(td + 8);
            if (!strcmp(nm, ".?AVexception@std@@")) is_std = 1;
            size_t k = strlen(names);
            snprintf(names + k, sizeof names - k, "%s%s", k ? " " : "", nm);
        }
    }
    fprintf(stderr, "[msvcrt] C++ exception thrown from sub_%08X: %s\n", g_cur_func, info ? names : "(rethrow)");
    if (is_std && obj) {
        uint32_t vt = MEM32(obj), what = vt ? MEM32(vt + 4) : 0;
        if (what) {
            uint32_t s = hle_call_guest_this(what, obj, 0, NULL);
            if (s) fprintf(stderr, "[msvcrt]   what(): %.400s\n", (const char *)hle_ptr(s));
        }
    }
    hle_fatal("an exception was thrown, and lifted code cannot unwind (from sub_%08X)", g_cur_func);
}
static void c_type_info_dtor(void) { RET(0, 0); }   /* thiscall, nothing to free */

/* ================================================================= locks */

static pthread_mutex_t g_crt_lock[64];
static pthread_once_t g_crt_lock_once = PTHREAD_ONCE_INIT;
static void crt_lock_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    for (int i = 0; i < 64; i++) pthread_mutex_init(&g_crt_lock[i], &a);
    pthread_mutexattr_destroy(&a);
}
static void c_lock(void) {
    pthread_once(&g_crt_lock_once, crt_lock_init);
    pthread_mutex_t *m = &g_crt_lock[A32(0) & 63];
    if (pthread_mutex_trylock(m) != 0) {      /* held by a thread that needs the machine to let it go */
        hle_block_begin();
        pthread_mutex_lock(m);
        hle_block_end();
    }
    RET(0, 0);
}
static void c_unlock(void) {
    pthread_once(&g_crt_lock_once, crt_lock_init);
    pthread_mutex_unlock(&g_crt_lock[A32(0) & 63]);
    RET(0, 0);
}

/* ================================================================ memory */

static void c_malloc(void)  { RETP(hle_heap_alloc(A32(0) ? A32(0) : 1, 0), 0); }
static void c_calloc(void) {
    uint64_t n = (uint64_t)A32(0) * A32(1);
    if (n > 0xFFFFFFF0ull) RET(0, 0);
    RETP(hle_heap_alloc(n ? (uint32_t)n : 1, 1), 0);
}
static void c_free(void) { if (A32(0)) hle_heap_free(APTR(0)); RET(0, 0); }
static void c_realloc(void) {
    if (!A32(0)) RETP(hle_heap_alloc(A32(1) ? A32(1) : 1, 0), 0);
    if (!A32(1)) { hle_heap_free(APTR(0)); RET(0, 0); }
    RETP(hle_heap_realloc(APTR(0), A32(1), 0), 0);
}
static void c_new(void) {
    void *p = hle_heap_alloc(A32(0) ? A32(0) : 1, 0);
    if (!p) hle_fatal("operator new(%u): out of guest memory", A32(0));
    RETP(p, 0);
}

static void c_memset(void)  { if (A32(2)) memset(APTR(0), (int)A32(1), A32(2)); RET(A32(0), 0); }
static void c_memcpy(void)  { if (A32(2)) memmove(APTR(0), APTR(1), A32(2)); RET(A32(0), 0); }   /* overlap: as msvcr's */
static void c_memchr(void) {
    const uint8_t *p = (const uint8_t *)APTR(0);
    uint32_t n = A32(2);
    const void *r = n ? memchr(p, (int)(A32(1) & 0xFF), n) : NULL;
    RET(r ? A32(0) + (uint32_t)((const uint8_t *)r - p) : 0, 0);
}
static void c_strncmp(void) { RET((uint32_t)(A32(2) ? strncmp(ASTR(0), ASTR(1), A32(2)) : 0), 0); }
static void c_strstr(void) {
    const char *h = ASTR(0), *r = strstr(h, ASTR(1));
    RET(r ? A32(0) + (uint32_t)(r - h) : 0, 0);
}
static void c_strchr(void) {
    const char *s = ASTR(0), *r = strchr(s, (int)(A32(1) & 0xFF));
    RET(r ? A32(0) + (uint32_t)(r - s) : 0, 0);
}
static void c_strcspn(void) { RET((uint32_t)strcspn(ASTR(0), ASTR(1)), 0); }

/* the "C" locale's classes, for the values the functions take (-1..255) */
static int ch(void) { int c = a_i32(0); return c >= -1 && c <= 255 ? c : -2; }
static void c_tolower(void) { int c = a_i32(0); RET((uint32_t)(c >= 'A' && c <= 'Z' ? c + 32 : c), 0); }
static void c_toupper(void) { int c = a_i32(0); RET((uint32_t)(c >= 'a' && c <= 'z' ? c - 32 : c), 0); }
static void c_isspace(void) { int c = ch(); RET(c == ' ' || (c >= 9 && c <= 13) ? 8u : 0u, 0); }
static void c_isdigit(void) { int c = ch(); RET(c >= '0' && c <= '9' ? 4u : 0u, 0); }

static void c_atoi(void) {
    long long v = strtoll(ASTR(0), NULL, 10);
    RET((uint32_t)(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v), 0);
}
static void c_atof(void) { RET_F64(strtod(ASTR(0), NULL)); }

/* MSVC's rand: per thread, 214013 x + 2531011, bits 16..30 */
static __thread uint32_t t_seed = 1;
static void c_srand(void) { t_seed = A32(0); RET(0, 0); }
static void c_rand(void) { t_seed = t_seed * 214013u + 2531011u; RET((t_seed >> 16) & 0x7FFFu, 0); }

/* qsort(base, n, width, cmp): in place, a quicksort with insertion sort for
 * the small runs, the comparator a guest cdecl function of two pointers */
static int qs_cmp(uint32_t cmp, uint32_t a, uint32_t b) {
    uint32_t args[2] = { a, b };
    return (int32_t)hle_call_guest(cmp, 2, args);
}
static void qs_swap(uint8_t *a, uint8_t *b, uint32_t w) {
    uint8_t t[256];
    while (w) {
        uint32_t k = w < sizeof t ? w : (uint32_t)sizeof t;
        memcpy(t, a, k), memcpy(a, b, k), memcpy(b, t, k);
        a += k, b += k, w -= k;
    }
}
static void c_qsort(void) {
    uint32_t base = A32(0), n = A32(1), w = A32(2), cmp = A32(3);
    if (n < 2 || !w) RET(0, 0);
    uint8_t *p = (uint8_t *)hle_ptr(base);
    struct { uint32_t lo, hi; } stack[64];
    int sp = 0;
    stack[sp].lo = 0, stack[sp].hi = n - 1, sp++;
    while (sp) {
        sp--;
        uint32_t lo = stack[sp].lo, hi = stack[sp].hi;
        while (hi > lo) {
            if (hi - lo < 8) {                        /* insertion sort */
                for (uint32_t i = lo + 1; i <= hi; i++)
                    for (uint32_t j = i; j > lo && qs_cmp(cmp, base + (j - 1) * w, base + j * w) > 0; j--)
                        qs_swap(p + (j - 1) * w, p + j * w, w);
                break;
            }
            uint32_t mid = lo + (hi - lo) / 2;          /* median of three, to lo */
            if (qs_cmp(cmp, base + mid * w, base + lo * w) < 0) qs_swap(p + mid * w, p + lo * w, w);
            if (qs_cmp(cmp, base + hi * w, base + lo * w) < 0) qs_swap(p + hi * w, p + lo * w, w);
            if (qs_cmp(cmp, base + hi * w, base + mid * w) < 0) qs_swap(p + hi * w, p + mid * w, w);
            qs_swap(p + mid * w, p + lo * w, w);        /* pivot at lo */
            uint32_t i = lo, j = hi + 1;
            for (;;) {
                do i++; while (i <= hi && qs_cmp(cmp, base + i * w, base + lo * w) < 0);
                do j--; while (qs_cmp(cmp, base + j * w, base + lo * w) > 0);
                if (i >= j) break;
                qs_swap(p + i * w, p + j * w, w);
            }
            qs_swap(p + lo * w, p + j * w, w);
            /* the smaller side next, the larger one kept for later */
            if (j - lo < hi - j) {
                if (j + 1 < hi && sp < 64) stack[sp].lo = j + 1, stack[sp].hi = hi, sp++;
                if (j == 0) break;
                hi = j - 1;
            } else {
                if (j > lo + 1 && sp < 64) stack[sp].lo = lo, stack[sp].hi = j - 1, sp++;
                lo = j + 1;
            }
        }
    }
    RET(0, 0);
}

/* ============================================================== time */

static void c_time64(void) {
    int64_t t = (int64_t)time(NULL);
    if (A32(0)) MEM32(A32(0)) = (uint32_t)t, MEM32(A32(0) + 4) = (uint32_t)((uint64_t)t >> 32);
    RET64(t);
}
static uint32_t g_tm;
static void c_localtime64(void) {
    if (!A32(0)) RET(0, 0);
    time_t t = (time_t)(int64_t)((uint64_t)MEM32(A32(0)) | (uint64_t)MEM32(A32(0) + 4) << 32);
    struct tm tm;
    if (!localtime_r(&t, &tm)) RET(0, 0);
    if (!g_tm) g_tm = hle_va(hle_alloc(36));
    int32_t v[9] = { tm.tm_sec, tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon, tm.tm_year, tm.tm_wday, tm.tm_yday, tm.tm_isdst };
    memcpy(hle_ptr(g_tm), v, 36);
    RET(g_tm, 0);
}

/* ================================================================ math */

static void c_floor(void) { RET_F64(floor(a_f64(0))); }
static void c_ceil(void)  { RET_F64(ceil(a_f64(0))); }
static void c_ldexp(void) { RET_F64(ldexp(a_f64(0), a_i32(2))); }
/* _except1(flags, opcode, arg, result, cw): a math helper's error path; the
 * result as computed */
static void c_except1(void) { RET_F64(a_f64(4)); }
#define SSE2_UNARY(name, fn) \
    static void c_sse2_##name(void) { g_xmm[0].f64[0] = fn(g_xmm[0].f64[0]); g_esp += 4; }
SSE2_UNARY(sqrt, sqrt)
SSE2_UNARY(sin, sin)
SSE2_UNARY(cos, cos)
SSE2_UNARY(tan, tan)
SSE2_UNARY(log, log)
SSE2_UNARY(log10, log10)
SSE2_UNARY(exp, exp)
SSE2_UNARY(atan, atan)
SSE2_UNARY(asin, asin)
SSE2_UNARY(acos, acos)
static void c_sse2_pow(void)   { g_xmm[0].f64[0] = pow(g_xmm[0].f64[0], g_xmm[1].f64[0]); g_esp += 4; }
static void c_sse2_atan2(void) { g_xmm[0].f64[0] = atan2(g_xmm[0].f64[0], g_xmm[1].f64[0]); g_esp += 4; }

/* ===================================================== printf and scanf
 * One formatter for every printf: the format narrow or wide (16-bit), the
 * output narrow or wide, the arguments read from guest memory at args. In a
 * wide printf %s is a wide string and %S a narrow one, the other way round
 * in a narrow one (MSVC's rule); %ls and %hs say which outright. */
typedef struct {
    int wide;                 /* output units: 1 uint16, else bytes */
    uint8_t *n; uint16_t *w;  /* a fixed buffer (guest memory) of cap units, or... */
    char *grow;               /* ...a host buffer that grows (narrow) */
    size_t cap, len;
} gout;
static void put(gout *o, uint32_t c) {
    if (o->grow || o->len + 1 < o->cap) {
        if (o->grow) {
            if (o->len + 1 >= o->cap) { o->cap = o->cap ? o->cap * 2 : 256; o->grow = realloc(o->grow, o->cap); }
            o->grow[o->len] = (char)(c < 256 ? c : '?');
        } else if (o->wide) o->w[o->len] = (uint16_t)c;
        else o->n[o->len] = (uint8_t)(c < 256 ? c : '?');
    }
    o->len++;
}
static void end(gout *o) {
    size_t at = o->grow ? o->len : (o->len < o->cap ? o->len : o->cap - 1);
    if (o->grow) { put(o, 0); o->len--; }
    else if (o->cap) { if (o->wide) o->w[at] = 0; else o->n[at] = 0; }
}
static void put_host(gout *o, const char *s, size_t n) { for (size_t i = 0; i < n; i++) put(o, (uint8_t)s[i]); }
static void put_fmt(gout *o, const char *spec, ...) {
    char small[256], *b = small;
    va_list ap, ap2;
    va_start(ap, spec);
    va_copy(ap2, ap);
    int r = vsnprintf(small, sizeof small, spec, ap);
    if (r >= (int)sizeof small && (b = malloc((size_t)r + 1))) vsnprintf(b, (size_t)r + 1, spec, ap2);
    else if (r >= (int)sizeof small) b = small, r = (int)sizeof small - 1;
    va_end(ap2);
    va_end(ap);
    if (r > 0) put_host(o, b, (size_t)r);
    if (b != small) free(b);
}
static void put_str(gout *o, uint32_t va, int src_wide, int width, int prec, int left) {
    static const char nul[] = "(null)";
    size_t n = 0;
    if (!va) {
        n = 6;
        if (prec >= 0 && (size_t)prec < n) n = (size_t)prec;
    } else if (src_wide) {
        while ((prec < 0 || n < (size_t)prec) && MEM16(va + 2 * n)) n++;
    } else {
        while ((prec < 0 || n < (size_t)prec) && MEM8(va + n)) n++;
    }
    int pad = width > (int)n ? width - (int)n : 0;
    if (!left) while (pad-- > 0) put(o, ' ');
    for (size_t i = 0; i < n; i++)
        put(o, !va ? (uint8_t)nul[i] : src_wide ? MEM16(va + 2 * i) : MEM8(va + i));
    if (left) while (pad-- > 0) put(o, ' ');
}

static int gformat(gout *o, uint32_t fmt, int fmt_wide, uint32_t args) {
    uint32_t p = fmt;
#define FC()  (fmt_wide ? (uint32_t)MEM16(p) : (uint32_t)MEM8(p))
#define ADV() (p += fmt_wide ? 2 : 1)
    if (!fmt) return -1;
    for (;;) {
        uint32_t c = FC();
        if (!c) break;
        ADV();
        if (c != '%') { put(o, c); continue; }
        if (FC() == '%') { put(o, '%'); ADV(); continue; }
        char spec[48];
        int s = 0, left = 0, width = 0, prec = -1;
        spec[s++] = '%';
        while ((c = FC()) && strchr("-+ #0", (int)c) && s < 8) { if (c == '-') left = 1; spec[s++] = (char)c; ADV(); }
        if (FC() == '*') {
            width = (int32_t)MEM32(args), args += 4, ADV();
            if (width < 0) left = 1, width = -width, spec[s++] = '-';
            s += snprintf(spec + s, sizeof spec - (size_t)s, "%d", width);
        } else while ((c = FC()) >= '0' && c <= '9') { width = width * 10 + (int)(c - '0'); if (s < 20) spec[s++] = (char)c; ADV(); }
        if (FC() == '.') {
            ADV();
            prec = 0;
            if (FC() == '*') { prec = (int32_t)MEM32(args); args += 4; ADV(); }
            else while ((c = FC()) >= '0' && c <= '9') { prec = prec * 10 + (int)(c - '0'); ADV(); }
            if (prec >= 0) s += snprintf(spec + s, sizeof spec - (size_t)s, ".%d", prec > 9999 ? 9999 : prec);
            else prec = -1;
        }
        spec[s < (int)sizeof spec ? s : (int)sizeof spec - 1] = 0;   /* the flags and digits alone leave it open */
        int size = 0;                              /* 'h', 'l', 'q' (64-bit), 'L' */
        for (;;) {
            c = FC();
            if (c == 'h') { size = 'h'; ADV(); if (FC() == 'h') ADV(); }
            else if (c == 'l') { ADV(); if (FC() == 'l') { size = 'q'; ADV(); } else size = 'l'; }
            else if (c == 'L') { size = 'L'; ADV(); }
            else if (c == 'w') { size = 'l'; ADV(); }
            else if (c == 'z' || c == 't') { ADV(); }
            else if (c == 'j') { size = 'q'; ADV(); }
            else if (c == 'I') {
                ADV();
                uint32_t a = FC();
                if (a == '6') { ADV(); if (FC() == '4') ADV(); size = 'q'; }
                else if (a == '3') { ADV(); if (FC() == '2') ADV(); }
            }
            else break;
        }
        uint32_t conv = FC();
        if (!conv) break;
        ADV();
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
            int sgn = conv == 'd' || conv == 'i';
            char sp[56];
            if (size == 'q') {
                uint64_t v = (uint64_t)MEM32(args) | (uint64_t)MEM32(args + 4) << 32;
                args += 8;
                snprintf(sp, sizeof sp, "%sll%c", spec, (char)conv);
                if (sgn) put_fmt(o, sp, (long long)v); else put_fmt(o, sp, (unsigned long long)v);
            } else {
                uint32_t v = MEM32(args);
                args += 4;
                if (size == 'h') v = sgn ? (uint32_t)(int32_t)(int16_t)v : (v & 0xFFFFu);
                snprintf(sp, sizeof sp, "%s%c", spec, (char)conv);
                if (sgn) put_fmt(o, sp, (int)(int32_t)v); else put_fmt(o, sp, (unsigned)v);
            }
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
            uint64_t bits = (uint64_t)MEM32(args) | (uint64_t)MEM32(args + 4) << 32;
            double d;
            memcpy(&d, &bits, 8);
            args += 8;
            char sp[56];
            snprintf(sp, sizeof sp, "%s%c", spec, (char)conv);
            put_fmt(o, sp, d);
            break;
        }
        case 'c': case 'C': {
            uint32_t v = MEM32(args);
            args += 4;
            int wch = conv == 'C' ? !o->wide : (size == 'l' ? 1 : size == 'h' ? 0 : o->wide);
            uint32_t u = wch ? (v & 0xFFFFu) : (v & 0xFFu);
            int pad = width > 1 ? width - 1 : 0;
            if (!left) while (pad-- > 0) put(o, ' ');
            put(o, u);
            if (left) while (pad-- > 0) put(o, ' ');
            break;
        }
        case 's': case 'S': {
            uint32_t va = MEM32(args);
            args += 4;
            int wsrc = size == 'l' ? 1 : size == 'h' ? 0 : (conv == 'S' ? !o->wide : o->wide);
            put_str(o, va, wsrc, width, prec, left);
            break;
        }
        case 'p': put_fmt(o, "%08X", MEM32(args)); args += 4; break;
        case 'n': args += 4; break;                /* off by default in msvcr120 */
        default: put(o, '%'); put(o, conv); break;
        }
    }
#undef FC
#undef ADV
    end(o);
    return (int)o->len;
}

/* format to a host string (printf, fprintf, SDL_Log); free it */
char *hle_crt_format(uint32_t fmt, uint32_t args, int *len) {
    gout o = { 0 };
    o.grow = malloc(256), o.cap = 256;
    gformat(&o, fmt, 0, args);
    if (len) *len = (int)o.len;
    return o.grow;
}

static void c_sprintf(void) {                 /* (buf, fmt, ...) */
    gout o = { 0 };
    o.n = (uint8_t *)APTR(0), o.cap = 0x7FFFFFFF;
    RET((uint32_t)gformat(&o, A32(1), 0, g_esp + 12), 0);
}
/* _vswprintf_c_l(buf, count, fmt, locale, va_list): -1 when it did not fit */
static void c_vswprintf_c_l(void) {
    gout o = { 0 };
    o.wide = 1, o.w = (uint16_t *)APTR(0), o.cap = A32(1);
    if (!o.w || !o.cap) RET(0xFFFFFFFFu, 0);
    int n = gformat(&o, A32(2), 1, A32(4));
    RET(n < 0 || (size_t)n >= o.cap ? 0xFFFFFFFFu : (uint32_t)n, 0);
}
static void c_mbstowcs(void) {                /* (dst, src, n): the "C" locale widens each byte */
    uint16_t *d = (uint16_t *)APTR(0);
    const uint8_t *s = (const uint8_t *)APTR(1);
    uint32_t n = A32(2), i = 0;
    if (!s) RET(0xFFFFFFFFu, 0);
    if (!d) RET((uint32_t)strlen((const char *)s), 0);
    for (; i < n && s[i]; i++) d[i] = s[i];
    if (i < n) d[i] = 0;
    RET(i, 0);
}

/* sscanf: what MSVC's does for d i u o x X, the floats, s c [set] and n,
 * with widths, * and the size letters */
static int gscan(const char *in, const char *f, uint32_t args) {
    const char *s = in;
    int assigned = 0, convs = 0;
    while (*f) {
        if (isspace((unsigned char)*f)) {
            while (isspace((unsigned char)*f)) f++;
            while (isspace((unsigned char)*s)) s++;
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') f++;
            if (*s != *f) break;
            s++, f++;
            continue;
        }
        f++;
        int suppress = 0, width = 0, size = 0;
        if (*f == '*') suppress = 1, f++;
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        for (;;) {
            if (*f == 'h') { size = f[1] == 'h' ? 'H' : 'h'; f += size == 'H' ? 2 : 1; }
            else if (*f == 'l') { size = f[1] == 'l' ? 'q' : 'l'; f += size == 'q' ? 2 : 1; }
            else if (*f == 'L') { size = 'L'; f++; }
            else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') { size = 'q'; f += 3; }
            else if (f[0] == 'I' && f[1] == '3' && f[2] == '2') f += 3;
            else if (*f == 'w' || *f == 'z' || *f == 't') f++;
            else break;
        }
        char conv = *f;
        if (!conv) break;
        f++;
        if (conv != 'c' && conv != '[' && conv != 'n') while (isspace((unsigned char)*s)) s++;
        if (!*s && conv != 'n') return convs ? assigned : -1;
        uint32_t dst = 0;
        if (!suppress) dst = MEM32(args), args += 4;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': {
            char buf[80], *e;
            size_t w = width && width < 79 ? (size_t)width : 79, k = 0;
            while (k < w && s[k]) buf[k] = s[k], k++;
            buf[k] = 0;
            int base = conv == 'd' || conv == 'u' ? 10 : conv == 'i' ? 0 : conv == 'o' ? 8 : 16;
            unsigned long long v = conv == 'd' || conv == 'i' ? (unsigned long long)strtoll(buf, &e, base) : strtoull(buf, &e, base);
            if (e == buf) return assigned;
            s += e - buf;
            if (!suppress) {
                if (size == 'H') MEM8(dst) = (uint8_t)v;
                else if (size == 'h') MEM16(dst) = (uint16_t)v;
                else if (size == 'q') MEM32(dst) = (uint32_t)v, MEM32(dst + 4) = (uint32_t)(v >> 32);
                else MEM32(dst) = (uint32_t)v;
                assigned++;
            }
            break;
        }
        case 'e': case 'E': case 'f': case 'g': case 'G': case 'a': {
            char buf[128], *e;
            size_t w = width && width < 127 ? (size_t)width : 127, k = 0;
            while (k < w && s[k]) buf[k] = s[k], k++;
            buf[k] = 0;
            double v = strtod(buf, &e);
            if (e == buf) return assigned;
            s += e - buf;
            if (!suppress) {
                if (size == 'l' || size == 'L') { uint64_t b; memcpy(&b, &v, 8); MEM32(dst) = (uint32_t)b, MEM32(dst + 4) = (uint32_t)(b >> 32); }
                else { float fv = (float)v; uint32_t b; memcpy(&b, &fv, 4); MEM32(dst) = b; }
                assigned++;
            }
            break;
        }
        case 's': {
            size_t k = 0;
            while (s[k] && !isspace((unsigned char)s[k]) && (!width || k < (size_t)width)) {
                if (!suppress) MEM8(dst + k) = (uint8_t)s[k];
                k++;
            }
            if (!suppress) MEM8(dst + k) = 0, assigned++;
            s += k;
            break;
        }
        case 'c': {
            size_t w = width ? (size_t)width : 1, k = 0;
            for (; k < w && s[k]; k++) if (!suppress) MEM8(dst + k) = (uint8_t)s[k];
            if (k < w) return assigned;
            s += k;
            if (!suppress) assigned++;
            break;
        }
        case '[': {
            uint8_t set[256] = { 0 };
            int neg = 0;
            if (*f == '^') neg = 1, f++;
            if (*f == ']') set[']'] = 1, f++;
            while (*f && *f != ']') {
                if (f[1] == '-' && f[2] && f[2] != ']') {
                    for (int c = (uint8_t)f[0]; c <= (uint8_t)f[2]; c++) set[c] = 1;
                    f += 3;
                } else set[(uint8_t)*f++] = 1;
            }
            if (*f == ']') f++;
            size_t k = 0;
            while (s[k] && (set[(uint8_t)s[k]] != neg) && (!width || k < (size_t)width)) {
                if (!suppress) MEM8(dst + k) = (uint8_t)s[k];
                k++;
            }
            if (!k) return assigned;
            if (!suppress) MEM8(dst + k) = 0, assigned++;
            s += k;
            break;
        }
        case 'n':
            if (!suppress) MEM32(dst) = (uint32_t)(s - in);
            convs--;
            break;
        default:
            return assigned;
        }
        convs++;
    }
    return assigned;
}
static void c_sscanf(void) { RET((uint32_t)gscan(ASTR(0), ASTR(1), g_esp + 12), 0); }

/* ================================================================= files
 * A guest FILE is a 32-byte block (the size of msvcr120's) holding its slot
 * here in _file (+16) and a mark in _tmpfname (+28); the guest's own code
 * never looks inside one. Slots 0..2 are stdin, stdout, stderr: the _iob
 * array __iob_func hands out. */
#define MAX_FILES 256
#define FILE_MARK 0x454C4946u                              /* "FILE" */
static struct { FILE *f; uint32_t va; } g_file[MAX_FILES];
static pthread_mutex_t g_file_mx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_iob;

static uint32_t iob(void) {
    if (!g_iob) {
        g_iob = hle_va(hle_alloc(3 * 32));
        FILE *std[3] = { stdin, stdout, stderr };
        for (uint32_t i = 0; i < 3; i++) {
            g_file[i].f = std[i], g_file[i].va = g_iob + 32 * i;
            MEM32(g_iob + 32 * i + 16) = i, MEM32(g_iob + 32 * i + 28) = FILE_MARK;
        }
    }
    return g_iob;
}
static FILE *file_of(uint32_t va) {
    if (!va) return NULL;
    iob();
    uint32_t i = MEM32(va + 16);
    if (MEM32(va + 28) != FILE_MARK || i >= MAX_FILES || g_file[i].va != va) return NULL;
    return g_file[i].f;
}
static void c_iob_func(void) { RET(iob(), 0); }

static void c_fopen(void) {                   /* (path, mode) */
    const char *path = ASTR(0), *mode = ASTR(1);
    if (!path || !mode) RET(0, 0);
    iob();
    char host[1024], m[8];
    int k = 0, plus = strchr(mode, '+') != NULL;
    char kind = mode[0];
    if (kind != 'r' && kind != 'w' && kind != 'a') RET(0, 0);
    m[k++] = kind;
    if (plus) m[k++] = '+';
    m[k++] = 'b', m[k] = 0;                     /* text mode: no CR LF here */
    if (kind == 'r' && !plus) {
        if (!hle_host_path(path, host, sizeof host)) {
            if (hle_filetrace()) fprintf(stderr, "[msvcrt] fopen %s \"%s\": not there\n", path, mode);
            errno = ENOENT;
            RET(0, 0);
        }
    } else hle_host_path_for_write(path, host, sizeof host, kind != 'w');
    FILE *f = fopen(host, m);
    if (hle_filetrace()) fprintf(stderr, "[msvcrt] fopen %s \"%s\" -> %s%s\n", path, mode, host, f ? "" : " (failed)");
    if (!f) RET(0, 0);
    pthread_mutex_lock(&g_file_mx);
    int slot = -1;
    for (int i = 3; i < MAX_FILES; i++) if (!g_file[i].f) { slot = i; break; }
    uint32_t va = 0;
    if (slot >= 0 && (va = hle_va(hle_alloc(32)))) {
        g_file[slot].f = f, g_file[slot].va = va;
        MEM32(va + 16) = (uint32_t)slot, MEM32(va + 28) = FILE_MARK;
    }
    pthread_mutex_unlock(&g_file_mx);
    if (!va) { fclose(f); RET(0, 0); }
    RET(va, 0);
}
static void c_fclose(void) {
    uint32_t va = A32(0);
    FILE *f = file_of(va);
    if (!f) RET(0xFFFFFFFFu, 0);
    uint32_t i = MEM32(va + 16);
    if (i < 3) { fflush(f); RET(0, 0); }
    int r = fclose(f);
    pthread_mutex_lock(&g_file_mx);
    g_file[i].f = NULL, g_file[i].va = 0;
    pthread_mutex_unlock(&g_file_mx);
    MEM32(va + 28) = 0;
    hle_free(hle_ptr(va));
    RET(r ? 0xFFFFFFFFu : 0u, 0);
}
static void c_fread(void) {                   /* (buf, size, count, f) */
    FILE *f = file_of(A32(3));
    uint32_t size = A32(1), count = A32(2);
    if (!f || !size || !count) RET(0, 0);
    RET((uint32_t)fread(APTR(0), size, count, f), 0);
}
static void c_fwrite(void) {
    FILE *f = file_of(A32(3));
    uint32_t size = A32(1), count = A32(2);
    if (!f || !size || !count) RET(0, 0);
    RET((uint32_t)fwrite(APTR(0), size, count, f), 0);
}
static void c_fseek(void) {                   /* (f, long offset, origin) */
    FILE *f = file_of(A32(0));
    RET(f && fseeko(f, (off_t)a_i32(1), (int)A32(2)) == 0 ? 0u : 0xFFFFFFFFu, 0);
}
static void c_ftell(void) {
    FILE *f = file_of(A32(0));
    off_t at = f ? ftello(f) : -1;
    RET((uint32_t)(int32_t)(at > INT32_MAX ? -1 : at), 0);
}
static void c_ferror(void) { FILE *f = file_of(A32(0)); RET(f ? (uint32_t)ferror(f) : 0u, 0); }
static void c_fflush(void) {
    if (!A32(0)) RET((uint32_t)fflush(NULL), 0);
    FILE *f = file_of(A32(0));
    RET(f ? (uint32_t)fflush(f) : 0xFFFFFFFFu, 0);
}
static void c_printf(void) {                  /* (fmt, ...) */
    int n;
    char *s = hle_crt_format(A32(0), g_esp + 8, &n);
    fwrite(s, 1, (size_t)n, stdout);
    free(s);
    RET((uint32_t)n, 0);
}
static void c_fprintf(void) {                 /* (f, fmt, ...) */
    FILE *f = file_of(A32(0));
    int n;
    char *s = hle_crt_format(A32(1), g_esp + 12, &n);
    if (f) fwrite(s, 1, (size_t)n, f);
    free(s);
    RET(f ? (uint32_t)n : 0xFFFFFFFFu, 0);
}
static void c_remove(void) {
    char host[1024];
    if (!ASTR(0)) RET(0xFFFFFFFFu, 0);
    hle_host_path_for_write(ASTR(0), host, sizeof host, 0);
    int r = unlink(host);
    hle_path_changed();
    RET(r ? 0xFFFFFFFFu : 0u, 0);
}
/* _stat64i32(path, &st): the 48-byte struct; the drive number in st_dev */
static void c_stat64i32(void) {
    const char *path = ASTR(0);
    uint32_t out = A32(1);
    char host[1024];
    struct stat st;
    if (!path || !out || !hle_host_path(path, host, sizeof host) || stat(host, &st) != 0) { errno = ENOENT; RET(0xFFFFFFFFu, 0); }
    uint8_t *b = (uint8_t *)hle_ptr(out);
    memset(b, 0, 48);
    uint32_t drive = path[0] && path[1] == ':' ? (uint32_t)(tolower((unsigned char)path[0]) - 'a') : 2;
    uint16_t mode = (uint16_t)(S_ISDIR(st.st_mode) ? 0x4000 | 0x0040 : 0x8000);
    mode |= 0x0100;                                       /* _S_IREAD */
    if (st.st_mode & S_IWUSR) mode |= 0x0080;             /* _S_IWRITE */
    const char *dot = strrchr(path, '.');
    if (dot && (!strcasecmp(dot, ".exe") || !strcasecmp(dot, ".bat") || !strcasecmp(dot, ".com") || !strcasecmp(dot, ".cmd"))) mode |= 0x0040;
    mode |= (uint16_t)((mode & 0x01C0) >> 3 | (mode & 0x01C0) >> 6);
    uint16_t nlink = 1;
    int64_t t[3] = { (int64_t)st.st_atime, (int64_t)st.st_mtime, (int64_t)st.st_ctime };
    uint32_t size = st.st_size > 0x7FFFFFFF ? 0x7FFFFFFFu : (uint32_t)st.st_size;
    memcpy(b + 0, &drive, 4);
    memcpy(b + 6, &mode, 2);
    memcpy(b + 8, &nlink, 2);
    memcpy(b + 16, &drive, 4);
    memcpy(b + 20, &size, 4);
    memcpy(b + 24, t, 24);
    RET(0, 0);
}
static void c_getenv(void) {
    if (hle_filetrace() && ASTR(0)) fprintf(stderr, "[msvcrt] getenv %s: not set\n", ASTR(0));
    RET(0, 0);                                            /* nothing set */
}

/* ==================================================== ConcRT's two calls
 * std::this_thread::sleep_until asks for the current scheduler (-1: none,
 * so it sleeps with _Thrd_sleep) and, with one, waits through it. */
static void c_scheduler_id(void) { RET(0xFFFFFFFFu, 0); }
static void c_concrt_wait(void) {
    uint32_t ms = A32(0);
    hle_block_begin();
    hle_sleep_us((uint64_t)ms * 1000u);
    hle_block_end();
    RET(0, 0);
}

const win32hle_shim win32hle_msvcrt[] = {
    /* startup and exit */
    { "__getmainargs", c_getmainargs }, { "_initterm", c_initterm }, { "_initterm_e", c_initterm_e },
    { "__set_app_type", c_set_app_type }, { "__crtGetShowWindowMode", c_crtGetShowWindowMode },
    { "__setusermatherr", c_setusermatherr }, { "__crtSetUnhandledExceptionFilter", c_crtSetUnhandledExceptionFilter },
    { "_crt_debugger_hook", c_crt_debugger_hook }, { "_XcptFilter", c_XcptFilter },
    { "_except_handler4_common", c_except_handler }, { "__CxxFrameHandler3", c_except_handler },
    { "_configthreadlocale", c_configthreadlocale }, { "_ismbblead", c_ismbblead }, { "_controlfp_s", c_controlfp_s },
    { "_onexit", c_onexit }, { "__dllonexit", c_dllonexit }, { "exit", c_exit }, { "_exit", c__exit }, { "_cexit", c_cexit },
    { "_amsg_exit", c_amsg_exit }, { "__crtTerminateProcess", c_crtTerminateProcess },
    { "__crtUnhandledException", c_crtUnhandledException }, { "_invoke_watson", c_invoke_watson },
    { "_purecall", c_purecall }, { "?terminate@@YAXXZ", c_terminate }, { "_CxxThrowException", c_CxxThrowException },
    { "??1type_info@@UAE@XZ", c_type_info_dtor }, { "_lock", c_lock }, { "_unlock", c_unlock },
    /* memory */
    { "malloc", c_malloc }, { "calloc", c_calloc }, { "_calloc_crt", c_calloc }, { "realloc", c_realloc }, { "free", c_free },
    { "??2@YAPAXI@Z", c_new }, { "??_U@YAPAXI@Z", c_new }, { "??3@YAXPAX@Z", c_free }, { "??_V@YAXPAX@Z", c_free },
    { "memset", c_memset }, { "memcpy", c_memcpy }, { "memmove", c_memcpy }, { "memchr", c_memchr },
    /* strings and characters */
    { "strncmp", c_strncmp }, { "strstr", c_strstr }, { "strchr", c_strchr }, { "strcspn", c_strcspn },
    { "tolower", c_tolower }, { "toupper", c_toupper }, { "isspace", c_isspace }, { "isdigit", c_isdigit },
    { "atoi", c_atoi }, { "atof", c_atof }, { "srand", c_srand }, { "rand", c_rand }, { "qsort", c_qsort },
    { "sprintf", c_sprintf }, { "sscanf", c_sscanf }, { "printf", c_printf }, { "fprintf", c_fprintf },
    { "_vswprintf_c_l", c_vswprintf_c_l }, { "mbstowcs", c_mbstowcs }, { "getenv", c_getenv },
    /* files */
    { "__iob_func", c_iob_func }, { "fopen", c_fopen }, { "fclose", c_fclose }, { "fread", c_fread }, { "fwrite", c_fwrite },
    { "fseek", c_fseek }, { "ftell", c_ftell }, { "ferror", c_ferror }, { "fflush", c_fflush },
    { "remove", c_remove }, { "_stat64i32", c_stat64i32 },
    /* time */
    { "_time64", c_time64 }, { "_localtime64", c_localtime64 },
    /* math */
    { "floor", c_floor }, { "ceil", c_ceil }, { "ldexp", c_ldexp }, { "_except1", c_except1 },
    { "_libm_sse2_sqrt_precise", c_sse2_sqrt }, { "_libm_sse2_sin_precise", c_sse2_sin },
    { "_libm_sse2_cos_precise", c_sse2_cos }, { "_libm_sse2_tan_precise", c_sse2_tan },
    { "_libm_sse2_log_precise", c_sse2_log }, { "_libm_sse2_log10_precise", c_sse2_log10 },
    { "_libm_sse2_exp_precise", c_sse2_exp }, { "_libm_sse2_atan_precise", c_sse2_atan },
    { "_libm_sse2_asin_precise", c_sse2_asin }, { "_libm_sse2_acos_precise", c_sse2_acos },
    { "_libm_sse2_pow_precise", c_sse2_pow }, { "_libm_sse2_atan2_precise", c_sse2_atan2 },
    /* the concurrency runtime's two */
    { "?_Id@_CurrentScheduler@details@Concurrency@@SAIXZ", c_scheduler_id },
    { "?wait@Concurrency@@YAXI@Z", c_concrt_wait },
    { NULL, NULL }
};
