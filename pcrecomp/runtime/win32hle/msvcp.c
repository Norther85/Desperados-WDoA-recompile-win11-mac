/*
 * msvcp.c - msvcp120.dll's part a game calls: the threads, mutexes and
 * condition variables under Visual C++ 2013's std::thread and std::mutex,
 * its time helpers, and the functions that throw for the containers.
 *
 * In VS2013 these take the handle's address (_Mtx_t *, _Cnd_t *), and
 * _Mtx_init/_Cnd_init write a new handle there. A handle here is an index
 * into this file's tables (from 1), each a pthread object. A wait gives the
 * machine up (hle_block_begin) while it blocks, as a Sleep does; a mutex
 * another guest thread holds is waited for the same way.
 *
 * std::thread starts through _Pad: its constructor makes a condition and a
 * locked mutex, _Launch starts the thread at the object's virtual _Go (slot
 * 0, thiscall) and waits until _Go has copied what it needs and called
 * _Release. A _Thrd_t is { handle, id }, by value: an id of our own and the
 * thread's slot here as its handle.
 *
 * The _X* and _Throw_* functions throw C++ exceptions, which lifted code
 * cannot unwind: they say what would have been thrown and end the run.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#include "win32hle.h"

enum { THRD_SUCCESS = 0, THRD_BUSY = 3, THRD_ERROR = 4 };
enum { MTX_PLAIN = 1, MTX_TRY = 2, MTX_TIMED = 4, MTX_RECURSIVE = 0x100 };

/* ---------------------------------------------------------------- tables */
typedef struct { pthread_mutex_t m; uint32_t owner; int count, type, used; } mtx_t_;
typedef struct { pthread_cond_t c; int used; } cnd_t_;
#define MAX_SYNC 4096
static mtx_t_ *g_mtx[MAX_SYNC];
static cnd_t_ *g_cnd[MAX_SYNC];
static pthread_mutex_t g_tab = PTHREAD_MUTEX_INITIALIZER;

static uint32_t new_mtx(int type) {
    pthread_mutex_lock(&g_tab);
    for (uint32_t i = 1; i < MAX_SYNC; i++)
        if (!g_mtx[i] || !g_mtx[i]->used) {
            if (!g_mtx[i]) g_mtx[i] = calloc(1, sizeof *g_mtx[i]);
            mtx_t_ *m = g_mtx[i];
            pthread_mutex_init(&m->m, NULL);
            m->owner = 0, m->count = 0, m->type = type, m->used = 1;
            pthread_mutex_unlock(&g_tab);
            return i;
        }
    pthread_mutex_unlock(&g_tab);
    hle_fatal("msvcp: too many mutexes");
    return 0;
}
static uint32_t new_cnd(void) {
    pthread_mutex_lock(&g_tab);
    for (uint32_t i = 1; i < MAX_SYNC; i++)
        if (!g_cnd[i] || !g_cnd[i]->used) {
            if (!g_cnd[i]) g_cnd[i] = calloc(1, sizeof *g_cnd[i]);
            pthread_cond_init(&g_cnd[i]->c, NULL);
            g_cnd[i]->used = 1;
            pthread_mutex_unlock(&g_tab);
            return i;
        }
    pthread_mutex_unlock(&g_tab);
    hle_fatal("msvcp: too many condition variables");
    return 0;
}
static mtx_t_ *mtx_at(uint32_t h) { return h && h < MAX_SYNC && g_mtx[h] && g_mtx[h]->used ? g_mtx[h] : NULL; }
static cnd_t_ *cnd_at(uint32_t h) { return h && h < MAX_SYNC && g_cnd[h] && g_cnd[h]->used ? g_cnd[h] : NULL; }

/* ---------------------------------------------------------------- mutexes */
static int mtx_lock(mtx_t_ *m) {
    uint32_t me = hle_thread_id();
    if (m->owner == me && m->count > 0) {
        if (!(m->type & MTX_RECURSIVE)) hle_fatal("msvcp: a thread locked a mutex it already holds (sub_%08X)", g_cur_func);
        m->count++;
        return THRD_SUCCESS;
    }
    if (pthread_mutex_trylock(&m->m) != 0) {
        hle_block_begin();
        pthread_mutex_lock(&m->m);
        hle_block_end();
    }
    m->owner = me, m->count = 1;
    return THRD_SUCCESS;
}
static int mtx_unlock(mtx_t_ *m) {
    if (m->count <= 0 || m->owner != hle_thread_id()) return THRD_ERROR;
    if (--m->count == 0) {
        m->owner = 0;
        pthread_mutex_unlock(&m->m);
    }
    return THRD_SUCCESS;
}

static void p_Mtx_init(void) {                /* (_Mtx_t *, type) */
    uint32_t h = new_mtx((int)A32(1));
    if (A32(0)) MEM32(A32(0)) = h;
    RET(THRD_SUCCESS, 0);
}
static void p_Mtx_destroy(void) {
    mtx_t_ *m = A32(0) ? mtx_at(MEM32(A32(0))) : NULL;
    if (m) {
        pthread_mutex_destroy(&m->m);
        m->used = 0;
        MEM32(A32(0)) = 0;
    }
    RET(0, 0);
}
static void p_Mtx_lock(void) {
    mtx_t_ *m = A32(0) ? mtx_at(MEM32(A32(0))) : NULL;
    if (!m) RET(THRD_ERROR, 0);
    RET((uint32_t)mtx_lock(m), 0);
}
static void p_Mtx_trylock(void) {
    mtx_t_ *m = A32(0) ? mtx_at(MEM32(A32(0))) : NULL;
    if (!m) RET(THRD_ERROR, 0);
    uint32_t me = hle_thread_id();
    if (m->owner == me && m->count > 0) {
        if (!(m->type & MTX_RECURSIVE)) RET(THRD_BUSY, 0);
        m->count++;
        RET(THRD_SUCCESS, 0);
    }
    if (pthread_mutex_trylock(&m->m) != 0) RET(THRD_BUSY, 0);
    m->owner = me, m->count = 1;
    RET(THRD_SUCCESS, 0);
}
static void p_Mtx_unlock(void) {
    mtx_t_ *m = A32(0) ? mtx_at(MEM32(A32(0))) : NULL;
    RET(m ? (uint32_t)mtx_unlock(m) : (uint32_t)THRD_ERROR, 0);
}

/* ------------------------------------------------------------- conditions */
static void p_Cnd_init(void) {
    uint32_t h = new_cnd();
    if (A32(0)) MEM32(A32(0)) = h;
    RET(THRD_SUCCESS, 0);
}
static void p_Cnd_destroy(void) {
    cnd_t_ *c = A32(0) ? cnd_at(MEM32(A32(0))) : NULL;
    if (c) {
        pthread_cond_destroy(&c->c);
        c->used = 0;
        MEM32(A32(0)) = 0;
    }
    RET(0, 0);
}
/* Wait with the mutex held once by this thread: it is let go while waiting,
 * and so is the machine. abs (0: none) is a CLOCK_REALTIME deadline. */
static int cnd_wait(cnd_t_ *c, mtx_t_ *m, const struct timespec *abs) {
    if (m->owner != hle_thread_id() || m->count != 1) return THRD_ERROR;
    m->owner = 0, m->count = 0;
    int r;
    hle_block_begin();
    r = abs ? pthread_cond_timedwait(&c->c, &m->m, abs) : pthread_cond_wait(&c->c, &m->m);
    hle_block_end();
    m->owner = hle_thread_id(), m->count = 1;
    return r == ETIMEDOUT ? 2 /* _Thrd_timedout */ : THRD_SUCCESS;
}
static void p_Cnd_wait(void) {                /* (_Cnd_t *, _Mtx_t *) */
    cnd_t_ *c = A32(0) ? cnd_at(MEM32(A32(0))) : NULL;
    mtx_t_ *m = A32(1) ? mtx_at(MEM32(A32(1))) : NULL;
    if (!c || !m) RET(THRD_ERROR, 0);
    RET((uint32_t)cnd_wait(c, m, NULL), 0);
}
/* an xtime: { __time64_t sec; long nsec } */
static struct timespec xtime_at(uint32_t xt) {
    struct timespec t;
    t.tv_sec = (time_t)(int64_t)((uint64_t)MEM32(xt) | (uint64_t)MEM32(xt + 4) << 32);
    t.tv_nsec = (long)(int32_t)MEM32(xt + 8);
    return t;
}
static void p_Cnd_timedwait(void) {           /* (_Cnd_t *, _Mtx_t *, const xtime *) */
    cnd_t_ *c = A32(0) ? cnd_at(MEM32(A32(0))) : NULL;
    mtx_t_ *m = A32(1) ? mtx_at(MEM32(A32(1))) : NULL;
    if (!c || !m) RET(THRD_ERROR, 0);
    struct timespec t = xtime_at(A32(2));
    RET((uint32_t)cnd_wait(c, m, &t), 0);
}
static void p_Cnd_signal(void) {
    cnd_t_ *c = A32(0) ? cnd_at(MEM32(A32(0))) : NULL;
    if (c) pthread_cond_signal(&c->c);
    RET(c ? THRD_SUCCESS : THRD_ERROR, 0);
}
static void p_Cnd_broadcast(void) {
    cnd_t_ *c = A32(0) ? cnd_at(MEM32(A32(0))) : NULL;
    if (c) pthread_cond_broadcast(&c->c);
    RET(c ? THRD_SUCCESS : THRD_ERROR, 0);
}

/* ---------------------------------------------------------------- threads */
typedef struct { uint32_t pad, tid; volatile int done; uint32_t code; pthread_t pt; int joined; } thrd_;
#define MAX_THRD 256
static thrd_ g_thrd[MAX_THRD];

static void *pad_thread(void *p) {
    thrd_ *t = (thrd_ *)p;
    hle_thread_id_adopt(t->tid);
    mach_enter();
    uint32_t vt = MEM32(t->pad), go = MEM32(vt);         /* _Pad's vtable: _Go first */
    mach_leave();
    t->code = hle_call_guest_this(go, t->pad, 0, NULL);
    t->done = 1;
    return NULL;
}
/* _Pad::_Pad(): [vtable][_Cond][_Mtx][_Started] */
static void p_Pad_ctor(void) {                /* thiscall, this in ecx */
    uint32_t self = g_ecx;
    MEM32(self + 4) = new_cnd();
    MEM32(self + 8) = new_mtx(MTX_PLAIN);
    MEM8(self + 12) = 0;
    mtx_lock(mtx_at(MEM32(self + 8)));
    RET(self, 0);
}
static void p_Pad_dtor(void) {
    uint32_t self = g_ecx;
    mtx_t_ *m = mtx_at(MEM32(self + 8));
    cnd_t_ *c = cnd_at(MEM32(self + 4));
    if (m) { mtx_unlock(m); pthread_mutex_destroy(&m->m); m->used = 0; }
    if (c) { pthread_cond_destroy(&c->c); c->used = 0; }
    RET(0, 0);
}
static void p_Pad_Launch(void) {              /* thiscall (this, _Thrd_t *) */
    uint32_t self = g_ecx, thr = A32(0);
    int slot = -1;
    for (int i = 1; i < MAX_THRD; i++) if (!g_thrd[i].pad && !g_thrd[i].tid) { slot = i; break; }
    if (slot < 0) hle_fatal("msvcp: too many threads");
    thrd_ *t = &g_thrd[slot];
    t->pad = self, t->tid = hle_thread_id_new(), t->done = 0, t->joined = 0;
    if (pthread_create(&t->pt, NULL, pad_thread, t) != 0) hle_fatal("msvcp: cannot start a thread");
    if (thr) MEM32(thr) = (uint32_t)slot, MEM32(thr + 4) = t->tid;
    fprintf(stderr, "[msvcp] std::thread %u started at 0x%08X\n", t->tid, MEM32(MEM32(self)));
    mtx_t_ *m = mtx_at(MEM32(self + 8));
    cnd_t_ *c = cnd_at(MEM32(self + 4));
    while (!MEM8(self + 12)) cnd_wait(c, m, NULL);
    RET(0, 1);
}
static void p_Pad_Release(void) {             /* thiscall */
    uint32_t self = g_ecx;
    mtx_t_ *m = mtx_at(MEM32(self + 8));
    cnd_t_ *c = cnd_at(MEM32(self + 4));
    mtx_lock(m);
    MEM8(self + 12) = 1;
    pthread_cond_signal(&c->c);
    mtx_unlock(m);
    RET(0, 0);
}
static void p_Thrd_current(void) {            /* a _Thrd_t in edx:eax */
    g_edx = hle_thread_id();
    RET(0, 0);
}
static void p_Thrd_equal(void) { RET(A32(1) == A32(3), 0); }   /* ({h0, id0}, {h1, id1}) */
static void p_Thrd_join(void) {               /* ({handle, id}, int *result) */
    uint32_t slot = A32(0), res = A32(2);
    if (!slot || slot >= MAX_THRD || g_thrd[slot].tid != A32(1) || g_thrd[slot].joined) RET(THRD_ERROR, 0);
    thrd_ *t = &g_thrd[slot];
    hle_block_begin();
    pthread_join(t->pt, NULL);
    hle_block_end();
    if (res) MEM32(res) = t->code;
    t->joined = 1, t->pad = 0, t->tid = 0;
    RET(THRD_SUCCESS, 0);
}
static void p_Thrd_detach(void) {
    uint32_t slot = A32(0);
    if (!slot || slot >= MAX_THRD || g_thrd[slot].tid != A32(1)) RET(THRD_ERROR, 0);
    pthread_detach(g_thrd[slot].pt);
    g_thrd[slot].joined = 1;
    RET(THRD_SUCCESS, 0);
}

/* ------------------------------------------------------------------- time
 * xtime_get(&xt, TIME_UTC) and _Thrd_sleep(&xt): the deadline is absolute
 * (std::this_thread::sleep_until). VS2013's steady_clock is the system's. */
static void now_xtime(int64_t *sec, long *nsec) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    *sec = (int64_t)t.tv_sec, *nsec = t.tv_nsec;
}
static void p_xtime_get(void) {               /* (xtime *, base) */
    uint32_t xt = A32(0);
    if (A32(1) != 1 || !xt) RET(0, 0);           /* TIME_UTC only */
    int64_t s; long ns;
    now_xtime(&s, &ns);
    MEM32(xt) = (uint32_t)s, MEM32(xt + 4) = (uint32_t)((uint64_t)s >> 32), MEM32(xt + 8) = (uint32_t)ns;
    RET(1, 0);
}
static int64_t diff_ms(uint32_t a, int64_t bs, long bns) {   /* xtime a minus (bs, bns), rounded up, not below 0 */
    struct timespec t = xtime_at(a);
    int64_t ns = ((int64_t)t.tv_sec - bs) * 1000000000ll + (t.tv_nsec - bns);
    return ns <= 0 ? 0 : (ns + 999999) / 1000000;
}
static void p_Xtime_diff_to_millis2(void) {   /* (xt1, xt2): xt1 - xt2 */
    struct timespec b = xtime_at(A32(1));
    RET((uint32_t)diff_ms(A32(0), (int64_t)b.tv_sec, b.tv_nsec), 0);
}
static void p_Xtime_diff_to_millis(void) {    /* (xt): from now */
    int64_t s; long ns;
    now_xtime(&s, &ns);
    RET((uint32_t)diff_ms(A32(0), s, ns), 0);
}
static void p_Xtime_get_ticks(void) {         /* 100 ns since 1970, in edx:eax */
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    uint64_t v = (uint64_t)t.tv_sec * 10000000ull + (uint64_t)t.tv_nsec / 100u;
    g_edx = (uint32_t)(v >> 32);
    RET((uint32_t)v, 0);
}
static void p_Thrd_sleep(void) {              /* (const xtime *): until then */
    int64_t s; long ns;
    now_xtime(&s, &ns);
    int64_t ms = diff_ms(A32(0), s, ns);
    if (ms > 0) {
        hle_block_begin();
        hle_sleep_us((uint64_t)ms * 1000u);
        hle_block_end();
    }
    RET(0, 0);
}
static void p_Thrd_yield(void) { hle_yield(); RET(0, 0); }

/* --------------------------------------------------- what would be thrown */
static void thrown(const char *what, const char *detail) {
    hle_fatal("C++ exception %s%s%s, which lifted code cannot unwind (from sub_%08X)",
              what, detail ? ": " : "", detail ? detail : "", g_cur_func);
}
static void p_Xbad_alloc(void)          { thrown("std::bad_alloc", NULL); }
static void p_Xlength_error(void)       { thrown("std::length_error", ASTR(0)); }
static void p_Xout_of_range(void)       { thrown("std::out_of_range", ASTR(0)); }
static void p_Xbad_function_call(void)  { thrown("std::bad_function_call", NULL); }
static void p_Throw_Cpp_error(void)     { char b[32]; snprintf(b, sizeof b, "code %d", (int)A32(0)); thrown("std::system_error", b); }
static void p_Throw_C_error(void)       { char b[32]; snprintf(b, sizeof b, "code %d", (int)A32(0)); thrown("std::system_error", b); }
static void p_Orphan_all(void)          { RET(0, 0); }            /* thiscall: no checked iterators */
static void p_error_map(void)           { RET(0, 0); }            /* no message: the caller says "unknown error" */

const win32hle_shim win32hle_msvcp[] = {
    { "_Mtx_init", p_Mtx_init }, { "_Mtx_destroy", p_Mtx_destroy }, { "_Mtx_lock", p_Mtx_lock },
    { "_Mtx_trylock", p_Mtx_trylock }, { "_Mtx_unlock", p_Mtx_unlock },
    { "_Cnd_init", p_Cnd_init }, { "_Cnd_destroy", p_Cnd_destroy }, { "_Cnd_wait", p_Cnd_wait },
    { "_Cnd_timedwait", p_Cnd_timedwait }, { "_Cnd_signal", p_Cnd_signal }, { "_Cnd_broadcast", p_Cnd_broadcast },
    { "??0_Pad@std@@QAE@XZ", p_Pad_ctor }, { "??1_Pad@std@@QAE@XZ", p_Pad_dtor },
    { "?_Launch@_Pad@std@@QAEXPAU_Thrd_imp_t@@@Z", p_Pad_Launch }, { "?_Release@_Pad@std@@QAEXXZ", p_Pad_Release },
    { "_Thrd_current", p_Thrd_current }, { "_Thrd_equal", p_Thrd_equal }, { "_Thrd_join", p_Thrd_join },
    { "_Thrd_detach", p_Thrd_detach }, { "_Thrd_sleep", p_Thrd_sleep }, { "_Thrd_yield", p_Thrd_yield },
    { "xtime_get", p_xtime_get }, { "_Xtime_get_ticks", p_Xtime_get_ticks },
    { "_Xtime_diff_to_millis2", p_Xtime_diff_to_millis2 }, { "_Xtime_diff_to_millis", p_Xtime_diff_to_millis },
    { "?_Xbad_alloc@std@@YAXXZ", p_Xbad_alloc }, { "?_Xlength_error@std@@YAXPBD@Z", p_Xlength_error },
    { "?_Xout_of_range@std@@YAXPBD@Z", p_Xout_of_range }, { "?_Xbad_function_call@std@@YAXXZ", p_Xbad_function_call },
    { "?_Throw_Cpp_error@std@@YAXH@Z", p_Throw_Cpp_error }, { "?_Throw_C_error@std@@YAXH@Z", p_Throw_C_error },
    { "?_Orphan_all@_Container_base0@std@@QAEXXZ", p_Orphan_all },
    { "?_Winerror_map@std@@YAPBDH@Z", p_error_map }, { "?_Syserror_map@std@@YAPBDH@Z", p_error_map },
    { NULL, NULL }
};
