/*
 * pump_selftest.c - proves the message-pump hook drives a guest's own
 * GetMessage loop, SDL-free. A stub hook stands in for the SDL present layer:
 * it posts one WM_KEYDOWN, then WM_QUIT. A synthetic lifted loop calls
 * GetMessageA until it returns 0, and we check it saw exactly one key and then
 * exited — i.e. an empty queue pumped the hook instead of ending the loop.
 *
 * This is the integration the SDL present layer relies on (hle_present_enable
 * sets exactly this hook); here the hook is plain C so the check needs no
 * display.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include "win32hle.h"

#define WM_QUIT    0x0012u
#define WM_KEYDOWN 0x0100u
#define ENTRY_VA   0x00401000u

static int fails;
static void ok(const char *w, int c) { if (!c) { printf("FAIL %s\n", w); fails++; } }

#define GUEST_PROLOGUE(va) \
    uint32_t _cf = 0; uint32_t _flag_k = FK_NONE; uint32_t _flag_a = 0, _flag_b = 0; RECOMP_ENTER(va)

static uint32_t g_msg;          /* a MSG in guest memory */
static uint32_t VA_GetMessageA;
static int      g_keydowns;

/* The stub "present": first empty-queue pump posts a key, the next posts quit. */
static int g_pump_calls;
static void stub_pump(void) {
    g_pump_calls++;
    if (g_pump_calls == 1) hle_post_message(0, WM_KEYDOWN, 0x41 /* 'A' */, 0);
    else                   hle_post_message(0, WM_QUIT, 0, 0);
}

/* The lifted message loop: while (GetMessage(&msg)) count key-downs. */
static void guest_msgloop(void) {
    GUEST_PROLOGUE(ENTRY_VA);
    for (;;) {
        PUSH32(esp, 0); PUSH32(esp, 0); PUSH32(esp, 0); PUSH32(esp, g_msg);
        RECOMP_ICALL(VA_GetMessageA);
        if (eax == 0) break;
        if (MEM32(g_msg + 4) == WM_KEYDOWN) g_keydowns++;
    }
    eax = 0;
}

/* MapVirtualKeyA(vk, MAPVK_VK_TO_CHAR), as a game maps its shortcut keys:
 * a letter's capital whatever Caps Lock says, a digit, Space. */
#define ENTRY_VA2  0x00402000u
static uint32_t VA_MapVirtualKeyA, g_map[4];
static void guest_mapkeys(void) {
    GUEST_PROLOGUE(ENTRY_VA2);
    static const uint32_t vks[4] = { 'C', 'S', '7', 0x20 };
    for (int i = 0; i < 4; i++) {
        PUSH32(esp, 2); PUSH32(esp, vks[i]);
        RECOMP_ICALL(VA_MapVirtualKeyA);
        g_map[i] = eax;
    }
    eax = 0;
}

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { ENTRY_VA, guest_msgloop }, { ENTRY_VA2, guest_mapkeys } };
const uint32_t recomp_dispatch_count = 2;

int main(void) {
    win32hle_register(win32hle_user32);
    VA_GetMessageA = hle_resolve("GetMessageA");
    ok("GetMessageA resolves", VA_GetMessageA != 0);

    hle_set_pump_hook(stub_pump);
    g_msg = hle_va(hle_alloc(28));

    mach_enter();
    guest_msgloop();
    mach_leave();

    ok("loop pumped the hook until messages arrived", g_pump_calls == 2);
    ok("loop saw exactly one WM_KEYDOWN", g_keydowns == 1);

    VA_MapVirtualKeyA = hle_resolve("MapVirtualKeyA");
    hle_input_key_state(0x14, 0);                     /* Caps Lock off */
    mach_enter();
    guest_mapkeys();
    mach_leave();
    ok("MapVirtualKeyA(vk, 2): capitals, a digit, Space",
       g_map[0] == 'C' && g_map[1] == 'S' && g_map[2] == '7' && g_map[3] == ' ');

    if (fails == 0) printf("pump_selftest: all checks passed\n");
    return fails != 0;
}
