/*
 * opengl.c - OPENGL32.dll for a game that loads GL through wglGetProcAddress
 * (Desperados: a GLEW-style table of every entry point there has ever been).
 *
 * The plain entry points are generated (glthunks.c: one stdcall shim each).
 * What is written here is everything a straight marshalling gets wrong:
 *
 *   - wglGetProcAddress hands back our own shim VAs, so the game's loader
 *     gets the same thunks its imports are bound to; a name we do not answer
 *     is NULL, which is what a driver says for an entry point it has not got,
 *     and what the game's loader is built to take.
 *   - A pointer argument can be a byte offset when a buffer object is bound:
 *     glDrawElements' indices, glVertexAttribPointer's pointer, the pixels of
 *     glTexImage2D under a pixel-unpack buffer. glthunks.c asks
 *     hle_gl_ptr_is_offset(kind) before turning a guest address into a host
 *     one, and the bindings are tracked here (glBindBuffer).
 *   - glMapBuffer hands the guest a pointer it will read and write, so the
 *     mapping is a guest buffer that is copied in and out (glUnmapBuffer).
 *   - glGetString returns a guest string, and glShaderSource's argument is an
 *     array of guest strings, not one host array.
 *   - A GLsync is a host pointer the guest keeps in 32 bits: a handle here.
 *   - glBindFramebuffer goes through the host's hook, so a presenter can keep
 *     the game's default framebuffer on its own (glpresent.c).
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL2/SDL.h>
#include "win32hle.h"

#define RET64(v) do { uint64_t _v = (uint64_t)(v); g_eax = (uint32_t)_v; g_edx = (uint32_t)(_v >> 32); g_esp += 4; return; } while (0)
static inline float a_f32(int i) { uint32_t v = A32(i); float f; memcpy(&f, &v, 4); return f; }
static inline double a_f64(int i) {
    uint64_t b = (uint64_t)A32(i) | (uint64_t)A32(i + 1) << 32;
    double d;
    memcpy(&d, &b, 8);
    return d;
}
static inline int32_t a_i32(int i) { return (int32_t)A32(i); }

/* the host's entry points, filled in by hle_gl_load */
typedef void (*PFN_glBindBuffer)(unsigned int, unsigned int);
typedef void (*PFN_glBufferData)(unsigned int, intptr_t, const void *, unsigned int);
typedef void (*PFN_glBufferSubData)(unsigned int, intptr_t, intptr_t, const void *);
typedef void (*PFN_glGetBufferSubData)(unsigned int, intptr_t, intptr_t, void *);
typedef void *(*PFN_glMapBuffer)(unsigned int, unsigned int);
typedef void *(*PFN_glMapBufferRange)(unsigned int, intptr_t, intptr_t, unsigned int);
typedef unsigned char (*PFN_glUnmapBuffer)(unsigned int);
typedef void (*PFN_glFlushMappedBufferRange)(unsigned int, intptr_t, intptr_t);
typedef void (*PFN_glGetBufferPointerv)(unsigned int, unsigned int, void **);
typedef void (*PFN_glGetPointerv)(unsigned int, void **);
typedef const unsigned char *(*PFN_glGetString)(unsigned int);
typedef const unsigned char *(*PFN_glGetStringi)(unsigned int, unsigned int);
typedef void (*PFN_glGetIntegerv)(unsigned int, int *);
typedef void (*PFN_glShaderSource)(unsigned int, int, const char *const *, const int *);
typedef void (*PFN_glTransformFeedbackVaryings)(unsigned int, int, const char *const *, unsigned int);
typedef void (*PFN_glMultiDrawElements)(unsigned int, const int *, unsigned int, const void *const *, int);
typedef void (*PFN_glMultiDrawElementsBaseVertex)(unsigned int, const int *, unsigned int, const void *const *, int, const int *);
typedef uintptr_t (*PFN_glFenceSync)(unsigned int, unsigned int);
typedef unsigned int (*PFN_glClientWaitSync)(uintptr_t, unsigned int, uint64_t);
typedef void (*PFN_glWaitSync)(uintptr_t, unsigned int, uint64_t);
typedef void (*PFN_glDeleteSync)(uintptr_t);
typedef unsigned char (*PFN_glIsSync)(uintptr_t);
typedef void (*PFN_glGetSynciv)(uintptr_t, unsigned int, int, int *, int *);
typedef void (*PFN_glBindFramebuffer)(unsigned int, unsigned int);
typedef void (*PFN_glGenVertexArrays)(int, unsigned int *);
typedef void (*PFN_glBindVertexArray)(unsigned int);

static PFN_glBindBuffer P_glBindBuffer;
static PFN_glBufferData P_glBufferData;
static PFN_glBufferSubData P_glBufferSubData;
static PFN_glGetBufferSubData P_glGetBufferSubData;
static PFN_glMapBuffer P_glMapBuffer;
static PFN_glMapBufferRange P_glMapBufferRange;
static PFN_glUnmapBuffer P_glUnmapBuffer;
static PFN_glFlushMappedBufferRange P_glFlushMappedBufferRange;
static PFN_glGetBufferPointerv P_glGetBufferPointerv;
static PFN_glGetPointerv P_glGetPointerv;
static PFN_glGetString P_glGetString;
static PFN_glGetStringi P_glGetStringi;
static PFN_glGetIntegerv P_glGetIntegerv;
static PFN_glShaderSource P_glShaderSource;
static PFN_glTransformFeedbackVaryings P_glTransformFeedbackVaryings;
static PFN_glMultiDrawElements P_glMultiDrawElements;
static PFN_glMultiDrawElementsBaseVertex P_glMultiDrawElementsBaseVertex;
static PFN_glFenceSync P_glFenceSync;
static PFN_glClientWaitSync P_glClientWaitSync;
static PFN_glWaitSync P_glWaitSync;
static PFN_glDeleteSync P_glDeleteSync;
static PFN_glIsSync P_glIsSync;
static PFN_glGetSynciv P_glGetSynciv;
static PFN_glBindFramebuffer P_glBindFramebuffer;
static PFN_glGenVertexArrays P_glGenVertexArrays;
static PFN_glBindVertexArray P_glBindVertexArray;

void hle_gl_thunk_resolve(void *(*get)(const char *));   /* glthunks.c */

#define GL_ARRAY_BUFFER          0x8892u
#define GL_ELEMENT_ARRAY_BUFFER  0x8893u
#define GL_PIXEL_PACK_BUFFER     0x88EBu
#define GL_PIXEL_UNPACK_BUFFER   0x88ECu
#define GL_BUFFER_SIZE           0x8764u
#define GL_BUFFER_MAP_POINTER    0x88BDu
#define GL_READ_ONLY             0x88B8u
#define GL_WRITE_ONLY            0x88B9u
#define GL_READ_WRITE            0x88BAu
#define GL_MAP_READ_BIT          0x0001u
#define GL_MAP_WRITE_BIT         0x0002u
#define GL_MAP_FLUSH_EXPLICIT_BIT 0x0010u
#define GL_NUM_EXTENSIONS        0x821Du

int hle_gl_ptr_is_offset(int kind);      /* the bindings, tracked below */
/* A pointer argument: a byte offset instead when the matching buffer object
 * is bound (the bindings are tracked below). */
static inline void *glp(uint32_t va, int kind) {
    return kind && hle_gl_ptr_is_offset(kind) ? (void *)(uintptr_t)va : hle_ptr(va);
}

/* ---------------------------------------------------------- buffer bindings */
static unsigned g_bind[4];                                /* array, element, pack, unpack */
#define MAX_BUF 8192
static struct { unsigned id, size; } g_buf[MAX_BUF];
static unsigned buf_size(unsigned id) {
    if (!id) return 0;
    for (int i = 0; i < MAX_BUF; i++) {
        if (g_buf[i].id == id) return g_buf[i].size;
        if (!g_buf[i].id) { g_buf[i].id = id; return 0; }
    }
    return 0;
}
static void buf_size_set(unsigned id, unsigned size) {
    if (!id) return;
    for (int i = 0; i < MAX_BUF; i++) {
        if (g_buf[i].id == id || !g_buf[i].id) { g_buf[i].id = id, g_buf[i].size = size; return; }
    }
}
static unsigned target_slot(unsigned target) {
    switch (target) {
    case GL_ARRAY_BUFFER: return 0;
    case GL_ELEMENT_ARRAY_BUFFER: return 1;
    case GL_PIXEL_PACK_BUFFER: return 2;
    default: return 3;
    }
}
int hle_gl_ptr_is_offset(int kind) {
    switch (kind) {
    case 1: return g_bind[1] != 0;
    case 2: return g_bind[0] != 0;
    case 3: return g_bind[3] != 0;
    case 4: return g_bind[2] != 0;
    default: return 0;
    }
}

static void t_glBindBuffer(void) {
    unsigned target = A32(0), id = A32(1);
    g_bind[target_slot(target)] = id;
    if (P_glBindBuffer) P_glBindBuffer(target, id);
    RET(0, 2);
}
static void t_glBufferData(void) {
    unsigned target = A32(0);
    buf_size_set(g_bind[target_slot(target)], (unsigned)A32(1));
    if (P_glBufferData) P_glBufferData(target, (intptr_t)a_i32(1), glp(A32(2), 0), A32(3));
    RET(0, 4);
}
static void t_glBufferSubData(void) {
    if (P_glBufferSubData) P_glBufferSubData(A32(0), (intptr_t)a_i32(1), (intptr_t)a_i32(2), glp(A32(3), 0));
    RET(0, 4);
}
/* ------------------------------------------------------------- mapped buffers
 * The guest gets a buffer of its own to read and write (glMapBuffer returns a
 * pointer it will dereference), copied to and from the real one. */
#define MAX_MAP 8
static struct { unsigned target, va, len, offset, read, write, live; } g_map[MAX_MAP];
static int map_slot(unsigned target) {
    for (int i = 0; i < MAX_MAP; i++) if (g_map[i].live && g_map[i].target == target) return i;
    for (int i = 0; i < MAX_MAP; i++) if (!g_map[i].live) return i;
    return -1;
}
static void t_glMapBuffer(void) {
    unsigned target = A32(0), access = A32(1);
    unsigned size = buf_size(g_bind[target_slot(target)]);
    if (!P_glMapBuffer || !size) RET(0, 0);
    int i = map_slot(target);
    if (i < 0) RET(0, 0);
    void *shadow = hle_heap_alloc(size, 1);
    if (!shadow) RET(0, 0);
    if (access != GL_WRITE_ONLY && P_glGetBufferSubData) P_glGetBufferSubData(target, 0, (intptr_t)size, shadow);
    g_map[i].target = target, g_map[i].va = hle_va(shadow), g_map[i].len = size, g_map[i].offset = 0;
    g_map[i].read = access != GL_WRITE_ONLY, g_map[i].write = access != GL_READ_ONLY, g_map[i].live = 1;
    RET(g_map[i].va, 0);
}
static void t_glMapBufferRange(void) {
    unsigned target = A32(0), access = A32(3);
    uint32_t offset = A32(1), len = A32(2);
    if (!P_glMapBufferRange) RET(0, 0);
    int i = map_slot(target);
    if (i < 0) RET(0, 0);
    void *shadow = hle_heap_alloc(len, 1);
    if (!shadow) RET(0, 0);
    if ((access & GL_MAP_READ_BIT) && P_glGetBufferSubData)
        P_glGetBufferSubData(target, (intptr_t)offset, (intptr_t)len, shadow);
    g_map[i].target = target, g_map[i].va = hle_va(shadow), g_map[i].len = len, g_map[i].offset = offset;
    g_map[i].read = (access & GL_MAP_READ_BIT) != 0, g_map[i].write = (access & GL_MAP_WRITE_BIT) != 0;
    g_map[i].live = 1;
    RET(g_map[i].va, 0);
}
static void t_glUnmapBuffer(void) {
    unsigned target = A32(0);
    for (int i = 0; i < MAX_MAP; i++)
        if (g_map[i].live && g_map[i].target == target) {
            if (g_map[i].write && P_glBufferSubData)
                P_glBufferSubData(target, (intptr_t)g_map[i].offset, (intptr_t)g_map[i].len, hle_ptr(g_map[i].va));
            if (hle_heap_ok(hle_ptr(g_map[i].va))) hle_heap_free(hle_ptr(g_map[i].va));
            g_map[i].live = 0;
            break;
        }
    RET(P_glUnmapBuffer ? P_glUnmapBuffer(target) : 1u, 0);
}
static void t_glFlushMappedBufferRange(void) {
    unsigned target = A32(0);
    uint32_t offset = A32(1), len = A32(2);
    for (int i = 0; i < MAX_MAP; i++)
        if (g_map[i].live && g_map[i].target == target && P_glBufferSubData) {
            P_glBufferSubData(target, (intptr_t)(g_map[i].offset + offset), (intptr_t)len, hle_ptr(g_map[i].va + offset));
            break;
        }
    RET(0, 3);
}
static void t_glGetBufferPointerv(void) {
    unsigned target = A32(0), pname = A32(1);
    uint32_t out = A32(2);
    for (int i = 0; i < MAX_MAP; i++)
        if (g_map[i].live && g_map[i].target == target && pname == GL_BUFFER_MAP_POINTER) {
            if (out) MEM32(out) = g_map[i].va;
            RET(0, 3);
        }
    if (out) MEM32(out) = 0;
    RET(0, 3);
}
static void t_glGetPointerv(void) {
    if (A32(1)) MEM32(A32(1)) = 0;
    RET(0, 2);
}

/* ---------------------------------------------------------------- strings */
static uint32_t g_str_va[8];
static void t_glGetString(void) {
    unsigned name = A32(0);
    int k = name == 0x1F00 ? 0 : name == 0x1F01 ? 1 : name == 0x1F02 ? 2 : name == 0x8B8C ? 3 :
            name == 0x1F03 ? 4 : -1;
    if (k >= 0 && g_str_va[k]) RET(g_str_va[k], 0);
    const unsigned char *s = P_glGetString ? P_glGetString(name) : NULL;
    if (!s && name == 0x1F03 && P_glGetStringi && P_glGetIntegerv) {
        /* a core context has no GL_EXTENSIONS string: build one, as the
         * per-extension list it has instead */
        int n = 0;
        P_glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        size_t cap = 256, len = 0;
        char *b = malloc(cap);
        b[0] = 0;
        for (int i = 0; i < n && b; i++) {
            const unsigned char *e = P_glGetStringi(name, (unsigned)i);
            if (!e) continue;
            size_t need = len + strlen((const char *)e) + 2;
            if (need > cap) { cap = need * 2; b = realloc(b, cap); }
            if (!b) break;
            len += (size_t)snprintf(b + len, cap - len, "%s%s", len ? " " : "", (const char *)e);
        }
        uint32_t va = b ? hle_guest_strdup(b) : 0;
        free(b);
        if (k >= 0) g_str_va[k] = va;
        RET(va, 0);
    }
    uint32_t va = s ? hle_guest_strdup((const char *)s) : 0;
    if (k >= 0) g_str_va[k] = va;
    RET(va, 0);
}
static void t_glGetStringi(void) {
    const unsigned char *s = P_glGetStringi ? P_glGetStringi(A32(0), A32(1)) : NULL;
    RET(s ? hle_guest_strdup((const char *)s) : 0u, 0);
}

/* -------------------------------------------------- arrays of guest strings */
static char **strings_from(uint32_t va, int count, uint32_t lens) {
    char **v = (char **)calloc((size_t)(count > 0 ? count : 1), sizeof *v);
    for (int i = 0; i < count && v; i++) {
        uint32_t s = MEM32(va + 4 * (uint32_t)i);
        int n = lens ? (int)(int32_t)MEM32(lens + 4 * (uint32_t)i) : -1;
        if (n < 0) v[i] = strdup(s ? (const char *)hle_ptr(s) : "");
        else {
            v[i] = malloc((size_t)n + 1);
            if (v[i]) {
                if (n) memcpy(v[i], hle_ptr(s), (size_t)n);
                v[i][n] = 0;
            }
        }
    }
    return v;
}
static void strings_free(char **v, int count) {
    for (int i = 0; i < count; i++) free(v[i]);
    free(v);
}
static void t_glShaderSource(void) {
    unsigned shader = A32(0);
    int count = (int)a_i32(1);
    char **v = strings_from(A32(2), count, A32(3));
    if (P_glShaderSource) P_glShaderSource(shader, count, (const char *const *)v, NULL);
    strings_free(v, count);
    RET(0, 4);
}
static void t_glTransformFeedbackVaryings(void) {
    unsigned program = A32(0);
    int count = (int)a_i32(1);
    char **v = strings_from(A32(2), count, 0);
    if (P_glTransformFeedbackVaryings) P_glTransformFeedbackVaryings(program, count, (const char *const *)v, A32(3));
    strings_free(v, count);
    RET(0, 4);
}

/* --------------------------------------------- index arrays under a binding */
static void t_glMultiDrawElements(void) {
    unsigned mode = A32(0), type = A32(2);
    int count = (int)a_i32(4);
    uint32_t indices = A32(3);
    const void **v = (const void **)calloc((size_t)(count > 0 ? count : 1), sizeof *v);
    for (int i = 0; i < count && v; i++) {
        uint32_t p = MEM32(indices + 4 * (uint32_t)i);
        v[i] = hle_gl_ptr_is_offset(1) ? (const void *)(uintptr_t)p : hle_ptr(p);
    }
    if (P_glMultiDrawElements) P_glMultiDrawElements(mode, (const int *)hle_ptr(A32(1)), type, v, count);
    free(v);
    RET(0, 5);
}
static void t_glMultiDrawElementsBaseVertex(void) {
    unsigned mode = A32(0), type = A32(2);
    int count = (int)a_i32(4);
    uint32_t indices = A32(3);
    const void **v = (const void **)calloc((size_t)(count > 0 ? count : 1), sizeof *v);
    for (int i = 0; i < count && v; i++) {
        uint32_t p = MEM32(indices + 4 * (uint32_t)i);
        v[i] = hle_gl_ptr_is_offset(1) ? (const void *)(uintptr_t)p : hle_ptr(p);
    }
    if (P_glMultiDrawElementsBaseVertex)
        P_glMultiDrawElementsBaseVertex(mode, (const int *)hle_ptr(A32(1)), type, v, count, (const int *)hle_ptr(A32(5)));
    free(v);
    RET(0, 6);
}

/* -------------------------------------------------------------- GLsync
 * A host pointer the guest keeps in 32 bits, so a handle of ours. */
#define MAX_SYNC 64
static struct { uintptr_t obj; unsigned hnd; } g_glsync[MAX_SYNC];
static uintptr_t sync_obj(uint32_t h) {
    for (int i = 0; i < MAX_SYNC; i++) if (g_glsync[i].hnd == h) return g_glsync[i].obj;
    return 0;
}
static void t_glFenceSync(void) {
    if (!P_glFenceSync) RET(0, 0);
    uintptr_t o = P_glFenceSync(A32(0), A32(1));
    if (!o) RET(0, 0);
    for (int i = 0; i < MAX_SYNC; i++)
        if (!g_glsync[i].hnd) {
            g_glsync[i].obj = o, g_glsync[i].hnd = 0x53000000u + 4u * (uint32_t)i;
            RET(g_glsync[i].hnd, 0);
        }
    RET(0, 0);
}
static void t_glClientWaitSync(void) {
    uint64_t timeout = (uint64_t)A32(2) | (uint64_t)A32(3) << 32;
    RET(P_glClientWaitSync ? P_glClientWaitSync(sync_obj(A32(0)), A32(1), timeout) : 0u, 0);
}
static void t_glWaitSync(void) {
    uint64_t timeout = (uint64_t)A32(2) | (uint64_t)A32(3) << 32;
    if (P_glWaitSync) P_glWaitSync(sync_obj(A32(0)), A32(1), timeout);
    RET(0, 4);
}
static void t_glDeleteSync(void) {
    uint32_t h = A32(0);
    for (int i = 0; i < MAX_SYNC; i++)
        if (g_glsync[i].hnd == h) {
            if (P_glDeleteSync) P_glDeleteSync(g_glsync[i].obj);
            g_glsync[i].hnd = 0, g_glsync[i].obj = 0;
            break;
        }
    RET(0, 1);
}
static void t_glIsSync(void) { RET(sync_obj(A32(0)) && P_glIsSync ? P_glIsSync(sync_obj(A32(0))) : 0u, 0); }
static void t_glGetSynciv(void) {
    if (P_glGetSynciv) P_glGetSynciv(sync_obj(A32(0)), A32(1), (int)a_i32(2), (int *)hle_ptr(A32(3)), (int *)hle_ptr(A32(4)));
    RET(0, 5);
}

/* ------------------------------------------------------------ framebuffers */
uint32_t (*hle_gl_framebuffer_hook)(uint32_t target, uint32_t fb);
static void t_glBindFramebuffer(void) {
    unsigned target = A32(0), fb = A32(1);
    if (hle_gl_framebuffer_hook) fb = hle_gl_framebuffer_hook(target, fb);
    if (P_glBindFramebuffer) P_glBindFramebuffer(target, fb);
    RET(0, 2);
}

/* ------------------------------------------------------------------- WGL */
static uint32_t g_ext_string;
static void w_GetProcAddress(void) {              /* (const char *name) */
    const char *name = ASTR(0);
    uint32_t va = name ? hle_resolve(name) : 0;
    if (win32hle_trace) fprintf(stderr, "[gl] wglGetProcAddress %s -> %s\n", name ? name : "?", va ? "here" : "NULL");
    RET(va, 0);
}
static void w_GetCurrentDC(void)   { RET(0x01000001u, 0); }        /* one DC that exists */
static void w_MakeCurrent(void)    { RET(1, 0); }
static void w_CreateContext(void)  { RET(0x52000000u, 0); }
static void w_DeleteContext(void)  { RET(1, 0); }
static void w_SwapInterval(void)   { RET(1, 0); }                  /* vsync: SDL_GL_SetSwapInterval elsewhere */
static void w_SwapIntervalEXT(void) { RET(1, 0); }
static void w_GetExtensionsString(void) {
    if (!g_ext_string) g_ext_string = hle_guest_strdup("");
    RET(g_ext_string, 0);
}

/* ------------------------------------------------------------ the table */
const win32hle_shim win32hle_opengl[] = {
    /* the names a GLEW-style loader asks for first */
    { "wglGetProcAddress", w_GetProcAddress }, { "wglGetCurrentDC", w_GetCurrentDC },
    { "wglGetCurrentContext", w_GetCurrentDC }, { "wglMakeCurrent", w_MakeCurrent },
    { "wglCreateContext", w_CreateContext }, { "wglCreateContextAttribsARB", w_CreateContext },
    { "wglDeleteContext", w_DeleteContext }, { "wglSwapInterval", w_SwapInterval },
    { "wglSwapIntervalEXT", w_SwapIntervalEXT }, { "wglSwapIntervalARB", w_SwapIntervalEXT },
    { "wglGetExtensionsStringARB", w_GetExtensionsString }, { "wglGetExtensionsStringEXT", w_GetExtensionsString },
    /* what a straight marshalling gets wrong */
    { "glBindBuffer", t_glBindBuffer }, { "glBufferData", t_glBufferData }, { "glBufferSubData", t_glBufferSubData },
    { "glMapBuffer", t_glMapBuffer }, { "glMapBufferRange", t_glMapBufferRange },
    { "glUnmapBuffer", t_glUnmapBuffer }, { "glFlushMappedBufferRange", t_glFlushMappedBufferRange },
    { "glGetBufferPointerv", t_glGetBufferPointerv }, { "glGetPointerv", t_glGetPointerv },
    { "glGetString", t_glGetString }, { "glGetStringi", t_glGetStringi },
    { "glShaderSource", t_glShaderSource }, { "glTransformFeedbackVaryings", t_glTransformFeedbackVaryings },
    { "glMultiDrawElements", t_glMultiDrawElements }, { "glMultiDrawElementsBaseVertex", t_glMultiDrawElementsBaseVertex },
    { "glFenceSync", t_glFenceSync }, { "glClientWaitSync", t_glClientWaitSync }, { "glWaitSync", t_glWaitSync },
    { "glDeleteSync", t_glDeleteSync }, { "glIsSync", t_glIsSync }, { "glGetSynciv", t_glGetSynciv },
    { "glBindFramebuffer", t_glBindFramebuffer },
    { NULL, NULL }
};

/* --------------------------------------------------------- the host's GL */
static void *gl_get(const char *name) { return SDL_GL_GetProcAddress(name); }

void hle_gl_load(void) {
    static int loaded;
    hle_gl_thunk_resolve(gl_get);
    P_glBindBuffer = (PFN_glBindBuffer)gl_get("glBindBuffer");
    P_glBufferData = (PFN_glBufferData)gl_get("glBufferData");
    P_glBufferSubData = (PFN_glBufferSubData)gl_get("glBufferSubData");
    P_glGetBufferSubData = (PFN_glGetBufferSubData)gl_get("glGetBufferSubData");
    P_glMapBuffer = (PFN_glMapBuffer)gl_get("glMapBuffer");
    P_glMapBufferRange = (PFN_glMapBufferRange)gl_get("glMapBufferRange");
    P_glUnmapBuffer = (PFN_glUnmapBuffer)gl_get("glUnmapBuffer");
    P_glFlushMappedBufferRange = (PFN_glFlushMappedBufferRange)gl_get("glFlushMappedBufferRange");
    P_glGetBufferPointerv = (PFN_glGetBufferPointerv)gl_get("glGetBufferPointerv");
    P_glGetPointerv = (PFN_glGetPointerv)gl_get("glGetPointerv");
    P_glGetString = (PFN_glGetString)gl_get("glGetString");
    P_glGetStringi = (PFN_glGetStringi)gl_get("glGetStringi");
    P_glGetIntegerv = (PFN_glGetIntegerv)gl_get("glGetIntegerv");
    P_glShaderSource = (PFN_glShaderSource)gl_get("glShaderSource");
    P_glTransformFeedbackVaryings = (PFN_glTransformFeedbackVaryings)gl_get("glTransformFeedbackVaryings");
    P_glMultiDrawElements = (PFN_glMultiDrawElements)gl_get("glMultiDrawElements");
    P_glMultiDrawElementsBaseVertex = (PFN_glMultiDrawElementsBaseVertex)gl_get("glMultiDrawElementsBaseVertex");
    P_glFenceSync = (PFN_glFenceSync)gl_get("glFenceSync");
    P_glClientWaitSync = (PFN_glClientWaitSync)gl_get("glClientWaitSync");
    P_glWaitSync = (PFN_glWaitSync)gl_get("glWaitSync");
    P_glDeleteSync = (PFN_glDeleteSync)gl_get("glDeleteSync");
    P_glIsSync = (PFN_glIsSync)gl_get("glIsSync");
    P_glGetSynciv = (PFN_glGetSynciv)gl_get("glGetSynciv");
    P_glBindFramebuffer = (PFN_glBindFramebuffer)gl_get("glBindFramebuffer");
    if (!P_glBindFramebuffer) P_glBindFramebuffer = (PFN_glBindFramebuffer)gl_get("glBindFramebufferEXT");
    P_glGenVertexArrays = (PFN_glGenVertexArrays)gl_get("glGenVertexArrays");
    P_glBindVertexArray = (PFN_glBindVertexArray)gl_get("glBindVertexArray");
    if (!loaded) {
        loaded = 1;
        fprintf(stderr, "[gl] %s / %s\n", P_glGetString ? (const char *)P_glGetString(0x1F00) : "?",
                P_glGetString ? (const char *)P_glGetString(0x1F02) : "?");
        /* A core profile draws only with a vertex array object bound, and a
         * game that never makes one (GL 3.1 had none) would draw nothing:
         * a default one of ours, until the game binds its own. */
        if (P_glGenVertexArrays && P_glBindVertexArray) {
            unsigned vao = 0;
            P_glGenVertexArrays(1, &vao);
            P_glBindVertexArray(vao);
        }
    }
}
