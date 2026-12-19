/*
 * dblclk_selftest.c - double clicks, as Windows makes them: a second press of
 * the same button soon after the first and near it, on a window whose class
 * has CS_DBLCLKS, comes as WM_LBUTTONDBLCLK, and a third press starts over.
 * A press too far away or too late, or on a class without CS_DBLCLKS, stays a
 * press. Commandos runs its men to a place double-clicked. Headless.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "win32hle.h"

#define ENTRY_VA         0x00401000u
#define WS_VISIBLE       0x10000000u
#define CS_DBLCLKS       0x0008u
#define WM_LBUTTONDOWN   0x0201u
#define WM_LBUTTONUP     0x0202u
#define WM_LBUTTONDBLCLK 0x0203u

static int fails;
static void ok(const char *w, int c) { if (!c) { printf("FAIL %s\n", w); fails++; } }

#define GUEST_PROLOGUE(va) \
    uint32_t _cf = 0; uint32_t _flag_k = FK_NONE; uint32_t _flag_a = 0, _flag_b = 0; RECOMP_ENTER(va)

static uint32_t g_args[12], g_nargs, g_fn, g_ret;
static void guest_call(void) {                     /* one stdcall into a shim, as lifted code makes it */
    GUEST_PROLOGUE(ENTRY_VA);
    for (int i = (int)g_nargs - 1; i >= 0; i--) PUSH32(esp, g_args[i]);
    RECOMP_ICALL(g_fn);
    g_ret = eax;
}
const recomp_dispatch_entry_t recomp_dispatch_table[] = { { ENTRY_VA, guest_call } };
const uint32_t recomp_dispatch_count = 1;

static uint32_t call(uint32_t fn, int n, const uint32_t *a) {
    for (int i = 0; i < n; i++) g_args[i] = a[i];
    g_fn = fn, g_nargs = (uint32_t)n;
    mach_enter();
    guest_call();
    mach_leave();
    return g_ret;
}

static uint32_t VA_RegisterClassA, VA_CreateWindowExA, VA_PeekMessageA, VA_DefWindowProcA, VA_DestroyWindow;
static uint32_t g_msg;

/* A window of a class with this style, over the screen's top-left 100x100. */
static uint32_t make_window(const char *name, uint32_t style) {
    uint32_t wc = hle_va(hle_alloc(40)), nm = hle_guest_strdup(name);
    memset(hle_ptr(wc), 0, 40);
    MEM32(wc) = style, MEM32(wc + 4) = VA_DefWindowProcA, MEM32(wc + 36) = nm;
    call(VA_RegisterClassA, 1, (uint32_t[]){ wc });
    return call(VA_CreateWindowExA, 12, (uint32_t[]){ 0, nm, 0, WS_VISIBLE, 0, 0, 100, 100, 0, 0, 0, 0 });
}
static void click(int x, int y) {
    mach_enter();
    hle_input_mouse(WM_LBUTTONDOWN, x, y);
    hle_input_mouse(WM_LBUTTONUP, x, y);
    mach_leave();
}
/* The left-button messages waiting, in order, each as its id's last digit:
 * "1" a press, "2" a release, "3" a double click. */
static const char *presses(void) {
    static char out[64];
    int n = 0;
    while (n < 63 && call(VA_PeekMessageA, 5, (uint32_t[]){ g_msg, 0, WM_LBUTTONDOWN, WM_LBUTTONDBLCLK, 1 }))
        out[n++] = (char)('0' + (MEM32(g_msg + 4) - 0x200));
    out[n] = 0;
    return out;
}

int main(void) {
    win32hle_register(win32hle_user32);
    VA_RegisterClassA = hle_resolve("RegisterClassA");
    VA_CreateWindowExA = hle_resolve("CreateWindowExA");
    VA_PeekMessageA = hle_resolve("PeekMessageA");
    VA_DefWindowProcA = hle_resolve("DefWindowProcA");
    VA_DestroyWindow = hle_resolve("DestroyWindow");
    ok("the shims resolve", VA_RegisterClassA && VA_CreateWindowExA && VA_PeekMessageA && VA_DefWindowProcA && VA_DestroyWindow);
    g_msg = hle_va(hle_alloc(28));

    uint32_t w = make_window("dbl", CS_DBLCLKS);
    ok("a window with CS_DBLCLKS", w != 0);
    presses();                                        /* whatever creating it left */

    click(10, 10), click(11, 10), click(10, 10);
    const char *p = presses();
    ok("press, double click, then a press again", !strcmp(p, "123212"));
    if (strcmp(p, "123212")) printf("  got %s\n", p);

    click(60, 60), click(70, 60);
    ok("a second press 10 pixels away is a press", !strcmp(presses(), "1212"));

    click(30, 30);
    usleep(520 * 1000);
    click(30, 30);
    ok("a second press after 520 ms is a press", !strcmp(presses(), "1212"));

    call(VA_DestroyWindow, 1, (uint32_t[]){ w });
    uint32_t plain = make_window("plain", 0);
    presses();
    click(10, 10), click(10, 10);
    ok("a class without CS_DBLCLKS gets two presses", plain && !strcmp(presses(), "1212"));

    if (fails == 0) printf("dblclk_selftest: all checks passed\n");
    return fails != 0;
}
