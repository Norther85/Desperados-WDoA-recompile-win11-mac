/*
 * sdl2.c - SDL2.dll for a game that builds its window and GL context with SDL2
 * (Desperados' THQNordic build: SDL2.dll + OPENGL32.dll + msvcr120.dll).
 *
 * The guest's SDL2 is not lifted: these shims answer its imports with the
 * host's SDL2 (Homebrew's, or a framework), so the game runs against the
 * real window system, audio and input. Everything here is cdecl (SDLCALL),
 * so a shim returns with RET(value, 0).
 *
 * What needs care, and why:
 *
 *   - A guest pointer is not a host pointer. An SDL_RWops the guest can read
 *     (it calls context->size and context->read straight through the vtable)
 *     is a guest block whose five function pointers are shim VAs, backed by
 *     the host's SDL_RWops in a table. An SDL_Window* and an SDL_GLContext
 *     are opaque to the game, so they are small handles from that table.
 *   - The audio callback runs on SDL's thread with host buffers; it is
 *     marshalled through a guest buffer and hle_call_guest, which takes the
 *     machine. A call that waits for the audio thread (LockAudioDevice,
 *     PauseAudioDevice, CloseAudioDevice, SwapWindow) must give the machine
 *     up first (hle_block_begin) or the two deadlock.
 *   - SDL_Event is 56 bytes on both sides but the pointer members (drop,
 *     syswm, user, textediting-ext) sit at different offsets on 32 and 64
 *     bits, so events are copied field by field, per type.
 *   - Anything the guest frees with SDL_free (SDL_GetPrefPath,
 *     SDL_iconv_string, SDL_LoadWAV_RW's sample buffer) comes from the guest
 *     heap, because that is what SDL_malloc/free are here.
 *
 * A host's presenter can stand between the game and its window through
 * hle_sdl_*_hook (win32hle.h): it hears the window being made, swaps for it,
 * and rewrites what SDL_GetWindowSize reports and what events the game sees.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <SDL2/SDL.h>
#include "win32hle.h"

/* ------------------------------------------------------------ guest structs
 * The 32-bit SDL2 ABI as the game sees it. */
#define GUEST_SDL_EVENT 56
typedef struct { uint32_t freq; uint16_t format; uint8_t channels, silence; uint16_t samples, padding;
                 uint32_t size; uint32_t callback, userdata; } guest_audiospec;     /* 24 bytes */
typedef struct { uint32_t format, w, h, refresh_rate, driverdata; } guest_displaymode; /* 20 bytes */

static uint32_t a_u32(int i) { return A32(i); }
static int32_t  a_i32(int i) { return (int32_t)A32(i); }

/* ----------------------------------------------------------------- handles
 * Windows and contexts the game only passes back to us. */
#define MAX_WIN 16
static struct { SDL_Window *w; uint32_t handle; } g_win[MAX_WIN];
static struct { SDL_GLContext c; uint32_t handle; } g_ctx[4];
static SDL_Window *g_main_window;

void *hle_sdl_window_obj(uint32_t h);
SDL_Window *hle_sdl_window(uint32_t handle) { return (SDL_Window *)hle_sdl_window_obj(handle); }
SDL_Window *hle_sdl_main_window(void) { return g_main_window; }
int hle_sdl_active(void) { return g_main_window != NULL; }
void (*hle_sdl_context_hook)(SDL_Window *w);
int  (*hle_sdl_swap_hook)(SDL_Window *w);
void (*hle_sdl_window_size_hook)(SDL_Window *w, int *width, int *height);
int  (*hle_sdl_event_hook)(SDL_Event *e);
uint32_t (*hle_sdl_create_window_hook)(int *x, int *y, int *w, int *h, uint32_t flags);
int (*hle_sdl_fullscreen_hook)(SDL_Window *w, uint32_t flags);

static uint32_t window_handle(SDL_Window *w) {
    for (int i = 0; i < MAX_WIN; i++) if (g_win[i].w == w) return g_win[i].handle;
    for (int i = 0; i < MAX_WIN; i++)
        if (!g_win[i].w) {
            g_win[i].w = w, g_win[i].handle = 0x51000000u + 4u * (uint32_t)i;
            return g_win[i].handle;
        }
    hle_fatal("sdl2: too many windows");
    return 0;
}
void *hle_sdl_window_obj(uint32_t h) {
    for (int i = 0; i < MAX_WIN; i++) if (g_win[i].handle == h) return g_win[i].w;
    return NULL;
}
static uint32_t ctx_handle(SDL_GLContext c) {
    for (int i = 0; i < 4; i++) if (g_ctx[i].c == c) return g_ctx[i].handle;
    for (int i = 0; i < 4; i++)
        if (!g_ctx[i].c) {
            g_ctx[i].c = c, g_ctx[i].handle = 0x52000000u + 4u * (uint32_t)i;
            return g_ctx[i].handle;
        }
    hle_fatal("sdl2: too many GL contexts");
    return 0;
}
static SDL_GLContext ctx_obj(uint32_t h) {
    for (int i = 0; i < 4; i++) if (g_ctx[i].handle == h) return g_ctx[i].c;
    return NULL;
}

/* ------------------------------------------------------------ RWops
 * The guest reads the vtable itself, so its SDL_RWops is a guest block whose
 * first five words are shim VAs (cdecl), with our table index at +24. */
#define MAX_RW 128
static struct { SDL_RWops *rw; uint32_t va; } g_rw[MAX_RW];

static SDL_RWops *rw_obj(uint32_t va) {
    for (int i = 0; i < MAX_RW; i++) if (g_rw[i].va == va) return g_rw[i].rw;
    return NULL;
}
static uint32_t rw_new(SDL_RWops *rw) {
    if (!rw) return 0;
    for (int i = 0; i < MAX_RW; i++)
        if (!g_rw[i].va) {
            uint32_t *b = (uint32_t *)hle_alloc(40);
            if (!b) return 0;
            uint32_t va = hle_va(b);
            b[0] = hle_resolve("SDL_RWops_size");
            b[1] = hle_resolve("SDL_RWops_seek");
            b[2] = hle_resolve("SDL_RWops_read");
            b[3] = hle_resolve("SDL_RWops_write");
            b[4] = hle_resolve("SDL_RWops_close");
            b[5] = SDL_RWOPS_UNKNOWN;
            b[6] = (uint32_t)i;
            g_rw[i].rw = rw, g_rw[i].va = va;
            return va;
        }
    hle_fatal("sdl2: too many RWops");
    return 0;
}
static void rw_free(uint32_t va) {
    for (int i = 0; i < MAX_RW; i++)
        if (g_rw[i].va == va) {
            if (hle_heap_ok(hle_ptr(va))) hle_heap_free(hle_ptr(va));
            g_rw[i].va = 0, g_rw[i].rw = NULL;
            return;
        }
}
static void rw_size(void) {                   /* (SDL_RWops *context) -> Sint64 */
    SDL_RWops *rw = rw_obj(a_u32(0));
    Sint64 n = rw ? SDL_RWsize(rw) : -1;
    g_edx = (uint32_t)((uint64_t)n >> 32);
    RET((uint32_t)n, 0);
}
static void rw_seek(void) {                   /* (context, Sint64 offset, int whence) -> Sint64 */
    SDL_RWops *rw = rw_obj(a_u32(0));
    Sint64 off = (Sint64)((uint64_t)a_u32(1) | (uint64_t)a_u32(2) << 32);
    Sint64 at = rw ? SDL_RWseek(rw, off, (int)a_i32(3)) : -1;
    g_edx = (uint32_t)((uint64_t)at >> 32);
    RET((uint32_t)at, 0);
}
static void rw_read(void) {                   /* (context, ptr, size, maxnum) -> objects read */
    SDL_RWops *rw = rw_obj(a_u32(0));
    RET(rw ? (uint32_t)SDL_RWread(rw, APTR(1), a_u32(2), a_u32(3)) : 0u, 0);
}
static void rw_write(void) {
    SDL_RWops *rw = rw_obj(a_u32(0));
    RET(rw ? (uint32_t)SDL_RWwrite(rw, APTR(1), a_u32(2), a_u32(3)) : 0u, 0);
}
static void rw_close(void) {
    uint32_t va = a_u32(0);
    SDL_RWops *rw = rw_obj(va);
    int r = rw ? SDL_RWclose(rw) : -1;
    rw_free(va);
    RET(r, 0);
}

/* ------------------------------------------------------------- memory and strings */
static void s_malloc(void)  { RETP(hle_heap_alloc(a_u32(0) ? a_u32(0) : 1, 0), 0); }
static void s_free(void)    { if (a_u32(0)) hle_heap_free(APTR(0)); RET(0, 0); }
static void s_wcslen(void) {
    const uint16_t *w = (const uint16_t *)APTR(0);
    uint32_t n = 0;
    if (w) while (w[n]) n++;
    RET(n, 0);
}
static void s_isspace(void) {
    int c = (int)a_i32(0);
    RET((c == ' ' || (c >= 9 && c <= 13)) ? 1u : 0u, 0);   /* SDL's, for ASCII */
}
/* SDL_iconv_string(tocode, fromcode, in, inbytesleft): UTF-16LE <-> UTF-8 is
 * what SDL2main converts the command line with. The result is SDL_malloc'd. */
static uint32_t utf16_to_utf8(const uint8_t *in, uint32_t n) {
    uint32_t cap = n + 16, len = 0;
    char *o = (char *)hle_heap_alloc(cap, 0);
    if (!o) return 0;
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        uint32_t u = (uint32_t)in[i] | (uint32_t)in[i + 1] << 8;
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < n) {
            uint32_t u2 = (uint32_t)in[i + 2] | (uint32_t)in[i + 3] << 8;
            if (u2 >= 0xDC00 && u2 < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (u2 - 0xDC00), i += 2;
        }
        if (len + 4 >= cap) {
            uint32_t nc = cap * 2;
            char *p = (char *)hle_heap_realloc(o, nc, 0);
            if (!p) break;
            o = p, cap = nc;
        }
        if (u < 0x80) o[len++] = (char)u;
        else if (u < 0x800) { o[len++] = (char)(0xC0 | u >> 6); o[len++] = (char)(0x80 | (u & 63)); }
        else if (u < 0x10000) {
            o[len++] = (char)(0xE0 | u >> 12);
            o[len++] = (char)(0x80 | ((u >> 6) & 63));
            o[len++] = (char)(0x80 | (u & 63));
        } else {
            o[len++] = (char)(0xF0 | u >> 18);
            o[len++] = (char)(0x80 | ((u >> 12) & 63));
            o[len++] = (char)(0x80 | ((u >> 6) & 63));
            o[len++] = (char)(0x80 | (u & 63));
        }
    }
    hle_heap_resize(o, len + 1);
    o[len] = 0;
    return hle_va(o);
}
static void s_iconv_string(void) {
    const char *to = ASTR(0), *from = ASTR(1);
    const uint8_t *in = (const uint8_t *)APTR(2);
    uint32_t n = a_u32(3);
    if (!to || !from || !in) RET(0, 0);
    if (!strcmp(from, "UTF-16LE") && !strcmp(to, "UTF-8")) RET(utf16_to_utf8(in, n), 0);
    if (!strcmp(from, "UTF-8") && !strcmp(to, "UTF-16LE")) {   /* narrow to wide, for the odd caller */
        uint32_t *w = (uint32_t *)hle_heap_alloc(n * 2 + 2, 0);
        if (!w) RET(0, 0);
        uint16_t *d = (uint16_t *)w;
        for (uint32_t i = 0; i < n; i++) d[i] = in[i];          /* Latin-1 in, as a command line here */
        RET(hle_va(w), 0);
    }
    fprintf(stderr, "[sdl2] SDL_iconv_string %s <- %s: not converted\n", to, from);
    RET(0, 0);
}

/* -------------------------------------------------------------------- log */
static uint32_t g_log_fn, g_log_ud;
static void s_LogSetOutputFunction(void) { g_log_fn = a_u32(0), g_log_ud = a_u32(1); RET(0, 0); }
static void s_Log(void) {                    /* (fmt, ...) */
    int n;
    char *msg = hle_crt_format(a_u32(0), g_esp + 8, &n);
    if (g_log_fn) {
        uint32_t va = hle_guest_strdup(msg);
        uint32_t args[4] = { g_log_ud, 0 /* SDL_LOG_CATEGORY_APPLICATION */, 1 /* INFO */, va };
        hle_call_guest(g_log_fn, 4, args);
    } else fprintf(stderr, "[sdl] %s\n", msg);
    free(msg);
    RET(0, 0);
}
static void s_ShowSimpleMessageBox(void) {
    uint32_t flags = a_u32(0);
    SDL_ShowSimpleMessageBox(flags, ASTR(1), ASTR(2), g_main_window);
    RET(0, 0);
}

/* ------------------------------------------------------------------- files */
static void s_RWFromFile(void) {             /* (const char *file, const char *mode) */
    const char *file = ASTR(0), *mode = ASTR(1);
    if (!file || !mode) RET(0, 0);
    char host[1024], m[4];
    int k = 0;
    if (mode[0] == 'r' && !strchr(mode, '+')) {
        if (!hle_host_path(file, host, sizeof host)) {
            if (hle_filetrace()) fprintf(stderr, "[sdl2] SDL_RWFromFile %s: not there\n", file);
            RET(0, 0);
        }
    } else hle_host_path_for_write(file, host, sizeof host, mode[0] != 'w');
    if (mode[0] == 'r' || mode[0] == 'w' || mode[0] == 'a') m[k++] = mode[0];
    if (strchr(mode, '+')) m[k++] = '+';
    m[k++] = 'b', m[k] = 0;
    SDL_RWops *rw = SDL_RWFromFile(host, m);
    if (hle_filetrace()) fprintf(stderr, "[sdl2] SDL_RWFromFile %s \"%s\" -> %s%s\n", file, mode, host, rw ? "" : " (failed)");
    RET(rw_new(rw), 0);
}
static void s_RWFromConstMem(void) { RET(rw_new(SDL_RWFromConstMem(APTR(0), a_u32(1))), 0); }

/* ------------------------------------------------------------------- audio
 * The guest's SDL_AudioSpec is 24 bytes; the callback a guest function of
 * (void *userdata, Uint8 *stream, int len) called on SDL's thread. */
#define MAX_DEV 16
typedef struct {
    SDL_AudioDeviceID id;
    uint32_t cb, ud, buf;
    uint32_t buf_len;
} audio_dev;
static audio_dev g_dev[MAX_DEV];

static void audio_call(void *ud, Uint8 *stream, int len) {
    audio_dev *d = ud;
    if (!d->cb) return;
    if ((uint32_t)len > d->buf_len) {          /* grow the guest buffer the callback fills */
        if (d->buf && hle_heap_ok(hle_ptr(d->buf))) hle_heap_free(hle_ptr(d->buf));
        uint32_t *p = (uint32_t *)hle_heap_alloc((uint32_t)len, 0);
        d->buf = p ? hle_va(p) : 0, d->buf_len = p ? (uint32_t)len : 0;
    }
    if (!d->buf) return;
    memset(hle_ptr(d->buf), 0, (size_t)len);
    uint32_t args[3] = { d->ud, d->buf, (uint32_t)len };
    hle_call_guest(d->cb, 3, args);
    memcpy(stream, hle_ptr(d->buf), (size_t)len);
}
static void spec_in(const guest_audiospec *g, SDL_AudioSpec *h) {
    memset(h, 0, sizeof *h);
    h->freq = (int)g->freq, h->format = g->format, h->channels = g->channels;
    h->samples = g->samples, h->callback = NULL, h->userdata = NULL;
}
static void spec_out(const SDL_AudioSpec *h, guest_audiospec *g) {
    g->freq = (uint32_t)h->freq, g->format = h->format, g->channels = h->channels;
    g->silence = h->silence, g->samples = h->samples, g->padding = 0, g->size = h->size;
}
static void s_OpenAudioDevice(void) {        /* (const char *dev, int iscapture, want, allowed, int changes) */
    const char *dev = ASTR(0);
    guest_audiospec *want = (guest_audiospec *)APTR(2);
    guest_audiospec *allowed = (guest_audiospec *)APTR(3);
    if (!want) RET(0, 0);
    SDL_AudioSpec w, have;
    spec_in(want, &w);
    audio_dev *slot = NULL;
    for (int i = 0; i < MAX_DEV; i++) if (!g_dev[i].id) { slot = &g_dev[i]; break; }
    if (!slot) RET(0, 0);
    memset(slot, 0, sizeof *slot);
    slot->cb = want->callback, slot->ud = want->userdata;
    if (slot->cb) {
        w.callback = audio_call;
        w.userdata = slot;
    }
    hle_block_begin();                        /* may wait while the device opens */
    SDL_AudioDeviceID id = SDL_OpenAudioDevice(dev && *dev ? dev : NULL, (int)a_i32(1), &w, &have,
                                               (int)a_i32(4));
    hle_block_end();
    if (!id) {
        fprintf(stderr, "[sdl2] SDL_OpenAudioDevice(%s): %s\n", dev ? dev : "default", SDL_GetError());
        RET(0, 0);
    }
    slot->id = id;
    if (allowed) spec_out(&have, allowed);
    fprintf(stderr, "[sdl2] audio %u: %d Hz, format 0x%X, %u channels, %u samples\n",
            id, have.freq, have.format, have.channels, have.samples);
    RET(id, 0);
}
static void s_PauseAudioDevice(void) {
    hle_block_begin();
    SDL_PauseAudioDevice(a_u32(0), (int)a_i32(1));
    hle_block_end();
    RET(0, 0);
}
static void s_LockAudioDevice(void)   { hle_block_begin(); SDL_LockAudioDevice(a_u32(0)); hle_block_end(); RET(0, 0); }
static void s_UnlockAudioDevice(void) { SDL_UnlockAudioDevice(a_u32(0)); RET(0, 0); }
static void s_CloseAudioDevice(void) {
    SDL_AudioDeviceID id = a_u32(0);
    for (int i = 0; i < MAX_DEV; i++)
        if (g_dev[i].id == id) {
            if (g_dev[i].buf && hle_heap_ok(hle_ptr(g_dev[i].buf))) hle_heap_free(hle_ptr(g_dev[i].buf));
            memset(&g_dev[i], 0, sizeof g_dev[i]);
        }
    hle_block_begin();
    SDL_CloseAudioDevice(id);
    hle_block_end();
    RET(0, 0);
}
static void s_GetNumAudioDevices(void) { RET((uint32_t)SDL_GetNumAudioDevices((int)a_i32(0)), 0); }
static void s_GetAudioDeviceName(void) {
    const char *n = SDL_GetAudioDeviceName((int)a_i32(0), (int)a_i32(1));
    RET(n ? hle_guest_strdup(n) : 0u, 0);
}
static void s_LoadWAV_RW(void) {             /* (SDL_RWops *src, freesrc, spec, Uint8 **buf, Uint32 *len) */
    SDL_RWops *rw = rw_obj(a_u32(0));
    guest_audiospec *out = (guest_audiospec *)APTR(2);
    if (!rw || !out) RET(0, 0);
    SDL_AudioSpec h;
    Uint8 *buf = NULL;
    Uint32 len = 0;
    if (!SDL_LoadWAV_RW(rw, a_i32(1), &h, &buf, &len)) {
        fprintf(stderr, "[sdl2] SDL_LoadWAV_RW: %s\n", SDL_GetError());
        RET(0, 0);
    }
    spec_out(&h, out);
    out->callback = 0, out->userdata = 0;
    uint32_t va = 0;
    if (buf && len) {
        uint32_t *p = (uint32_t *)hle_heap_alloc(len, 0);
        if (p) memcpy(p, buf, len);
        va = p ? hle_va(p) : 0;
    }
    SDL_free(buf);
    if (a_u32(3)) MEM32(a_u32(3)) = va;
    if (a_u32(4)) MEM32(a_u32(4)) = len;
    RET(hle_va(out), 0);
}

/* ------------------------------------------------------------------ window */
static void s_Init(void) {                   /* (Uint32 flags) */
    int r;
    hle_block_begin();
    r = SDL_Init(a_u32(0));
    hle_block_end();
    if (r != 0) fprintf(stderr, "[sdl2] SDL_Init(0x%X): %s\n", a_u32(0), SDL_GetError());
    RET((uint32_t)r, 0);
}
static void s_SetMainReady(void) { SDL_SetMainReady(); RET(0, 0); }
static void s_CreateWindow(void) {           /* (title, x, y, w, h, flags) */
    int x = (int)a_i32(1), y = (int)a_i32(2), w = (int)a_i32(3), h = (int)a_i32(4);
    uint32_t flags = a_u32(5);
    if (hle_sdl_create_window_hook) flags = hle_sdl_create_window_hook(&x, &y, &w, &h, flags);
    if (y == (int)0x2FFF0000) y = SDL_WINDOWPOS_CENTERED;
    if (x == (int)0x2FFF0000) x = SDL_WINDOWPOS_CENTERED;
    hle_block_begin();
    SDL_Window *win = SDL_CreateWindow(ASTR(0), x, y, w, h, flags);
    hle_block_end();
    if (!win) {
        fprintf(stderr, "[sdl2] SDL_CreateWindow(%s, %dx%d, flags 0x%X): %s\n",
                ASTR(0), w, h, flags, SDL_GetError());
        RET(0, 0);
    }
    uint32_t hnd = window_handle(win);
    if (!g_main_window) g_main_window = win;
    fprintf(stderr, "[sdl2] window %s: %dx%d flags 0x%X\n", ASTR(0), w, h, flags);
    RET(hnd, 0);
}
static void s_DestroyWindow(void) {
    SDL_Window *w = hle_sdl_window(a_u32(0));
    for (int i = 0; i < MAX_WIN; i++) if (g_win[i].w == w) g_win[i].w = NULL, g_win[i].handle = 0;
    if (g_main_window == w) g_main_window = NULL;
    if (w) SDL_DestroyWindow(w);
    RET(0, 0);
}
static void s_GetWindowSize(void) {
    SDL_Window *w = hle_sdl_window(a_u32(0));
    int wd = 0, ht = 0;
    if (w) {
        if (hle_sdl_window_size_hook) hle_sdl_window_size_hook(w, &wd, &ht);
        else SDL_GetWindowSize(w, &wd, &ht);
    }
    if (a_u32(1)) MEM32(a_u32(1)) = (uint32_t)wd;
    if (a_u32(2)) MEM32(a_u32(2)) = (uint32_t)ht;
    RET(0, 0);
}
static void s_GetWindowFlags(void) { RET(hle_sdl_window(a_u32(0)) ? (uint32_t)SDL_GetWindowFlags(hle_sdl_window(a_u32(0))) : 0u, 0); }
static void s_SetWindowFullscreen(void) {
    SDL_Window *w = hle_sdl_window(a_u32(0));
    if (w) {
        if (hle_sdl_fullscreen_hook && hle_sdl_fullscreen_hook(w, a_u32(1))) { RET(0, 0); }
        SDL_SetWindowFullscreen(w, a_u32(1));
    }
    RET(0, 0);
}
static void s_RestoreWindow(void) { if (hle_sdl_window(a_u32(0))) SDL_RestoreWindow(hle_sdl_window(a_u32(0))); RET(0, 0); }
static void s_MaximizeWindow(void) { if (hle_sdl_window(a_u32(0))) SDL_MaximizeWindow(hle_sdl_window(a_u32(0))); RET(0, 0); }
static void s_MinimizeWindow(void) { if (hle_sdl_window(a_u32(0))) SDL_MinimizeWindow(hle_sdl_window(a_u32(0))); RET(0, 0); }
static void s_SetRelativeMouseMode(void) {
    int on = (int)a_i32(0);
    fprintf(stderr, "[sdl2] SDL_SetRelativeMouseMode(%d)\n", on);
    if (hle_input_relative_hook) hle_input_relative_hook(on);   /* the window manager knows too */
    RET((uint32_t)SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE), 0);
}
static void s_GetDesktopDisplayMode(void) {
    SDL_DisplayMode m;
    guest_displaymode *g = (guest_displaymode *)APTR(1);
    if (SDL_GetDesktopDisplayMode((int)a_i32(0), &m) != 0) RET(0xFFFFFFFFu, 0);
    if (g) {
        g->format = m.format, g->w = (uint32_t)m.w, g->h = (uint32_t)m.h;
        g->refresh_rate = (uint32_t)m.refresh_rate, g->driverdata = 0;
    }
    RET(0, 0);
}
static void s_GetKeyFromScancode(void) { RET((uint32_t)SDL_GetKeyFromScancode((SDL_Scancode)a_u32(0)), 0); }

/* ------------------------------------------------------------- GL contexts */
static void s_GL_SetAttribute(void) {
    int attr = (int)a_i32(0), value = (int)a_i32(1);
#ifndef _WIN32
    /* The game asks for GL 3.1; on a Mac (and under core-profile-only GL) a
     * 3.2 core context is the one that exists, and it runs the game's GLSL
     * 1.40 shaders. Ask for that instead, whatever it requested. */
    if (attr == SDL_GL_CONTEXT_MAJOR_VERSION) value = 3;
    else if (attr == SDL_GL_CONTEXT_MINOR_VERSION) value = 2;
    else if (attr == SDL_GL_CONTEXT_PROFILE_MASK) RET(0, 0);   /* set below */
    else if (attr == SDL_GL_CONTEXT_FLAGS) RET(0, 0);          /* set below */
#endif
    RET((uint32_t)SDL_GL_SetAttribute((SDL_GLattr)attr, value), 0);
}
static void s_GL_CreateContext(void) {
    SDL_Window *w = hle_sdl_window(a_u32(0));
    if (!w) RET(0, 0);
#ifndef _WIN32
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
#endif
    hle_block_begin();
    SDL_GLContext c = SDL_GL_CreateContext(w);
    hle_block_end();
    if (!c) {
        fprintf(stderr, "[sdl2] SDL_GL_CreateContext: %s (retrying without forward-compatible)\n", SDL_GetError());
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
        hle_block_begin();
        c = SDL_GL_CreateContext(w);
        hle_block_end();
    }
    if (!c) {
        fprintf(stderr, "[sdl2] SDL_GL_CreateContext: %s\n", SDL_GetError());
        RET(0, 0);
    }
    SDL_GL_MakeCurrent(w, c);
    uint32_t hnd = ctx_handle(c);
    hle_gl_load();
    if (hle_sdl_context_hook) hle_sdl_context_hook(w);
    fprintf(stderr, "[sdl2] GL context made\n");
    RET(hnd, 0);
}
static void s_GL_SwapWindow(void) {
    SDL_Window *w = hle_sdl_window(a_u32(0));
    if (w) {
        if (hle_sdl_swap_hook && hle_sdl_swap_hook(w)) { RET(0, 0); }
        hle_block_begin();                     /* the driver may wait for the vertical blank */
        SDL_GL_SwapWindow(w);
        hle_block_end();
    }
    RET(0, 0);
}
static void s_GL_DeleteContext(void) {
    SDL_GLContext c = ctx_obj(a_u32(0));
    for (int i = 0; i < 4; i++) if (g_ctx[i].c == c) g_ctx[i].c = NULL, g_ctx[i].handle = 0;
    if (c) SDL_GL_DeleteContext(c);
    RET(0, 0);
}

/* ------------------------------------------------------------- events
 * 56 bytes on both sides, but the pointer members move: each type is copied
 * field by field. A type with a pointer the guest must not keep is dropped. */
static void ev_copy_out(const SDL_Event *h, uint8_t *g) {
    memset(g, 0, GUEST_SDL_EVENT);
    memcpy(g, h, 8);                                     /* type, timestamp */
    switch (h->type) {
    case SDL_WINDOWEVENT:
    case SDL_SYSWMEVENT:                                 /* (its pointer is not given) */
        memcpy(g + 8, (const uint8_t *)h + 8, 16);
        break;
    case SDL_KEYDOWN: case SDL_KEYUP: case SDL_KEYMAPCHANGED:
        memcpy(g + 8, (const uint8_t *)h + 8, 24);       /* windowID, state, repeat, keysym */
        break;
    case SDL_TEXTINPUT: case SDL_TEXTEDITING:
        memcpy(g + 8, (const uint8_t *)h + 8, 40);       /* windowID + text[32] */
        break;
    case SDL_MOUSEMOTION:
        memcpy(g + 8, (const uint8_t *)h + 8, 28);       /* which, state, x, y, xrel, yrel */
        break;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP:
        memcpy(g + 8, (const uint8_t *)h + 8, 20);       /* which, button, state, clicks, x, y */
        break;
    case SDL_MOUSEWHEEL:
        memcpy(g + 8, (const uint8_t *)h + 8, 20);       /* which, x, y, direction */
        break;
    case SDL_QUIT:
    case SDL_APP_TERMINATING: case SDL_APP_LOWMEMORY: case SDL_APP_WILLENTERBACKGROUND:
    case SDL_APP_DIDENTERBACKGROUND: case SDL_APP_WILLENTERFOREGROUND: case SDL_APP_DIDENTERFOREGROUND:
    case SDL_DISPLAYEVENT:
        break;
    case SDL_DROPFILE: case SDL_DROPTEXT: case SDL_DROPBEGIN: case SDL_DROPCOMPLETE: {
        /* char *file -> a guest string we do not hand out: the event as a
         * type only (the game shows no drag and drop UI) */
        break;
    }
    default:
        if (h->type >= SDL_USEREVENT) {                  /* void *data1, data2: 4 bytes each to the guest */
            memcpy(g + 8, (const uint8_t *)h + 8, 4);    /* windowID */
            const uintptr_t *p = (const uintptr_t *)((const uint8_t *)h + 12);
            uint32_t a = (uint32_t)(p[0] ? (uint32_t)(p[0] - (uintptr_t)g_mem_base) : 0);
            uint32_t b = (uint32_t)(p[1] ? (uint32_t)(p[1] - (uintptr_t)g_mem_base) : 0);
            memcpy(g + 12, &a, 4), memcpy(g + 16, &b, 4);
            g[20] = (uint8_t)h->user.code;
        } else memcpy(g + 8, (const uint8_t *)h + 8, 32);
        break;
    }
}
static int ev_copy_in(const uint8_t *g, SDL_Event *h) {
    uint32_t type;
    memcpy(&type, g, 4);
    memset(h, 0, sizeof *h);
    memcpy(h, g, 8);
    switch (type) {
    case SDL_KEYDOWN: case SDL_KEYUP: case SDL_KEYMAPCHANGED:
        memcpy((uint8_t *)h + 8, g + 8, 24);
        return 1;
    case SDL_TEXTINPUT: case SDL_TEXTEDITING:
        memcpy((uint8_t *)h + 8, g + 8, 40);
        return 1;
    case SDL_MOUSEMOTION:
        memcpy((uint8_t *)h + 8, g + 8, 28);
        return 1;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP:
        memcpy((uint8_t *)h + 8, g + 8, 20);
        return 1;
    case SDL_MOUSEWHEEL:
        memcpy((uint8_t *)h + 8, g + 8, 20);
        return 1;
    case SDL_WINDOWEVENT:
        memcpy((uint8_t *)h + 8, g + 8, 16);
        return 1;
    case SDL_QUIT:
        return 1;
    default:
        if (type >= SDL_USEREVENT) {
            memcpy((uint8_t *)h + 8, g + 8, 4);
            uint32_t a = 0, b = 0;
            memcpy(&a, g + 12, 4), memcpy(&b, g + 16, 4);
            uintptr_t *p = (uintptr_t *)((uint8_t *)h + 12);
            p[0] = a ? (uintptr_t)g_mem_base + a : 0;
            p[1] = b ? (uintptr_t)g_mem_base + b : 0;
            h->user.code = (Sint32)g[20];
            return 1;
        }
        memcpy((uint8_t *)h + 8, g + 8, 32);
        return 1;
    }
}
static void s_PollEvent(void) {
    uint32_t out = a_u32(0);
    if (!out) RET(0, 0);
    SDL_Event h;
    while (SDL_PollEvent(&h)) {
        uint8_t g[GUEST_SDL_EVENT];
        ev_copy_out(&h, g);
        if (hle_sdl_event_hook && !hle_sdl_event_hook((SDL_Event *)g)) continue;   /* the presenter took it */
        memcpy(hle_ptr(out), g, GUEST_SDL_EVENT);
        RET(1, 0);
    }
    RET(0, 0);
}
static void s_PushEvent(void) {
    uint32_t in = a_u32(0);
    if (!in) RET(0xFFFFFFFFu, 0);
    SDL_Event h;
    if (!ev_copy_in((const uint8_t *)hle_ptr(in), &h)) RET(0xFFFFFFFFu, 0);
    RET((uint32_t)SDL_PushEvent(&h), 0);
}

/* ------------------------------------------------- input a test script gives */
void hle_sdl_push_key(int down, int sdl_scancode) {
    SDL_Event e;
    SDL_zero(e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.scancode = (SDL_Scancode)sdl_scancode;
    e.key.keysym.sym = SDL_GetKeyFromScancode((SDL_Scancode)sdl_scancode);
    e.key.windowID = g_main_window ? SDL_GetWindowID(g_main_window) : 0;
    SDL_PushEvent(&e);
}
void hle_sdl_push_mouse(int kind, int x, int y) {
    SDL_Event e;
    SDL_zero(e);
    e.button.windowID = g_main_window ? SDL_GetWindowID(g_main_window) : 0;
    switch (kind) {
    case 0:
        e.type = SDL_MOUSEMOTION, e.motion.x = x, e.motion.y = y;
        break;
    case 3:
        e.type = SDL_MOUSEMOTION, e.motion.xrel = x, e.motion.yrel = y;
        break;
    case 1:
        e.type = SDL_MOUSEBUTTONDOWN, e.button.button = SDL_BUTTON_LEFT, e.button.state = SDL_PRESSED;
        e.button.x = x, e.button.y = y, e.button.clicks = 1;
        break;
    default:
        e.type = SDL_MOUSEBUTTONUP, e.button.button = SDL_BUTTON_LEFT, e.button.state = SDL_RELEASED;
        e.button.x = x, e.button.y = y, e.button.clicks = 1;
        break;
    }
    SDL_PushEvent(&e);
}

/* --------------------------------------------------------------- pref path */
/* SDL_GetPrefPath(org, app): where the game keeps its own files, made here
 * under the writable folder (apphost's --data) so a run writes where the
 * rest of its files go. Returns a guest string, as SDL_malloc would. */
void hle_sdl_set_pref_root(const char *host_dir);
static char g_pref_root[1024];
void hle_sdl_set_pref_root(const char *host_dir) { snprintf(g_pref_root, sizeof g_pref_root, "%s", host_dir ? host_dir : ""); }
static void s_GetPrefPath(void) {
    const char *org = ASTR(0), *app = ASTR(1);
    if (!org || !app) RET(0, 0);
    char guest[512];
    if (g_pref_root[0]) {
        /* the host folder the guest's U:\ maps to: make it, and give the game
         * the Windows path it will open through the drive mapping */
        char host[1100];
        hle_guest_path(g_pref_root, guest, sizeof guest);
        size_t k = strlen(guest);
        if (k && guest[k - 1] != '\\') guest[k++] = '\\';
        snprintf(guest + k, sizeof guest - k, "%s\\", app);
        snprintf(host, sizeof host, "%s/%s", g_pref_root, app);
        mkdir(host, 0755);
    } else {
        /* U:\org\app\, as Windows' %APPDATA%\org\app\: the profile's
         * folder made and mapped, and the two below it */
        char host[1100];
        snprintf(guest, sizeof guest, "U:\\%s", org);
        if (hle_profile_ready()) {
            hle_host_path_for_write(guest, host, sizeof host, 0);
            mkdir(host, 0755);
        }
        size_t k = strlen(guest);
        snprintf(guest + k, sizeof guest - k, "\\%s", app);
        if (hle_profile_ready()) {
            hle_host_path_for_write(guest, host, sizeof host, 0);
            mkdir(host, 0755);
            hle_path_changed();
        }
        k = strlen(guest);
        snprintf(guest + k, sizeof guest - k, "\\");
    }
    RET(hle_guest_strdup(guest), 0);
}

/* --------------------------------------------------------------- the table */
const win32hle_shim win32hle_sdl2[] = {
    /* the RWops vtable the guest calls through */
    { "SDL_RWops_size", rw_size }, { "SDL_RWops_seek", rw_seek }, { "SDL_RWops_read", rw_read },
    { "SDL_RWops_write", rw_write }, { "SDL_RWops_close", rw_close },
    /* memory and strings */
    { "SDL_malloc", s_malloc }, { "SDL_free", s_free }, { "SDL_wcslen", s_wcslen },
    { "SDL_isspace", s_isspace }, { "SDL_iconv_string", s_iconv_string },
    /* log */
    { "SDL_Log", s_Log }, { "SDL_LogSetOutputFunction", s_LogSetOutputFunction },
    { "SDL_ShowSimpleMessageBox", s_ShowSimpleMessageBox },
    /* files */
    { "SDL_RWFromFile", s_RWFromFile }, { "SDL_RWFromConstMem", s_RWFromConstMem },
    /* audio */
    { "SDL_OpenAudioDevice", s_OpenAudioDevice }, { "SDL_PauseAudioDevice", s_PauseAudioDevice },
    { "SDL_LockAudioDevice", s_LockAudioDevice }, { "SDL_UnlockAudioDevice", s_UnlockAudioDevice },
    { "SDL_CloseAudioDevice", s_CloseAudioDevice }, { "SDL_GetNumAudioDevices", s_GetNumAudioDevices },
    { "SDL_GetAudioDeviceName", s_GetAudioDeviceName }, { "SDL_LoadWAV_RW", s_LoadWAV_RW },
    /* window */
    { "SDL_Init", s_Init }, { "SDL_SetMainReady", s_SetMainReady },
    { "SDL_CreateWindow", s_CreateWindow }, { "SDL_DestroyWindow", s_DestroyWindow },
    { "SDL_GetWindowSize", s_GetWindowSize }, { "SDL_GetWindowFlags", s_GetWindowFlags },
    { "SDL_SetWindowFullscreen", s_SetWindowFullscreen }, { "SDL_RestoreWindow", s_RestoreWindow },
    { "SDL_MaximizeWindow", s_MaximizeWindow }, { "SDL_MinimizeWindow", s_MinimizeWindow },
    { "SDL_SetRelativeMouseMode", s_SetRelativeMouseMode },
    { "SDL_GetDesktopDisplayMode", s_GetDesktopDisplayMode }, { "SDL_GetKeyFromScancode", s_GetKeyFromScancode },
    /* GL */
    { "SDL_GL_SetAttribute", s_GL_SetAttribute }, { "SDL_GL_CreateContext", s_GL_CreateContext },
    { "SDL_GL_SwapWindow", s_GL_SwapWindow }, { "SDL_GL_DeleteContext", s_GL_DeleteContext },
    /* events */
    { "SDL_PollEvent", s_PollEvent }, { "SDL_PushEvent", s_PushEvent },
    /* files the game keeps */
    { "SDL_GetPrefPath", s_GetPrefPath },
    { NULL, NULL }
};
