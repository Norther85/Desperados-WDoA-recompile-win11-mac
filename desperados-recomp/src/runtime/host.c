/*
 * Desperados: Wanted Dead or Alive - static recompilation host.
 * Derived from the Commandos: Beyond the Call of Duty host
 * (Commandos-Ammo-Pack-recompilation-win11-mac, ammo-recomp/src/runtime/host.c).
 *
 * A 32-bit host on pcrecomp's runtime/native32 (the native bridge, callbacks
 * and machine lock; see its header). One guest module, lifted: desperados.exe
 * (Spellbound / THQ Nordic, GOG 1.0.2 build 22409, MSVC 2013), at its linked
 * base 0x00400000. Its DLLs are all native: SDL2.dll from the game folder,
 * the VC++ 2013 runtime (msvcr120/msvcp120), OpenGL and Windows' own. The game
 * draws, plays sound and reads input through SDL2, so unlike Commandos there
 * is no DirectDraw presenter, CD or registry to stand in for.
 *
 * Two ways to run:
 *   - installed (install.ps1): this program IS the game's desperados.exe. It
 *     finds desperados.recomp.img (the rebased image) beside itself, takes
 *     its own folder as the game's, starts the game with no flags needed, and
 *     passes every argument it does not know to the game (NOSMOOTHMOUSE,
 *     MOUSEFACTOR 0.5, ...). The original exe is kept as desperados.original.exe.
 *   - development: build\desperados.exe --run [--game game] [--rebased work\rebased]
 *
 * It is linked for the Windows subsystem (no console window when GOG or
 * Explorer starts it). Its log goes to the standard handles when they were
 * redirected or a console is there to attach to, otherwise to
 * desperados_recomp.log beside it; a crash report to desperados_crash.log.
 *
 * Linked at /BASE:0x60000000 (CMakeLists.txt) so 0x00400000 is free.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbghelp.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")

#include "native32.h"
#include "recomp_trace.h"
#include "glpresent.h"

/* ---- the guest module: same base as tools/rebase.py ---------------------- */
#define EXE_NAME "desperados.exe"
#define EXE_BASE 0x00400000u
#define IMAGE_NAME "desperados.recomp.img"   /* the installed image, beside the host */

static char g_game_dir[MAX_PATH];
static char g_host_dir[MAX_PATH];
static const char* g_vtest;          /* --vorbis-test FILE */
static char g_image[MAX_PATH];
static char g_guest_cmdline[4096];
static DWORD g_watchdog_s;
static int g_installed;
/* Bisecting a lift bug (pcrecomp docs/HYBRID.md): --native runs the original
 * exe's own machine code, --lift-range LO HI runs the lifted body of every
 * function in [LO, HI) inside it (more than one range allowed). If the bug is
 * gone with --native, halving the ranges finds the function. */
static int g_native;
static uint32_t g_lift_lo[16], g_lift_hi[16];
static int g_lift_n;

#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static IMAGE_NT_HEADERS32* nt_of(uint32_t base) {
    uint8_t* b = (uint8_t*)(uintptr_t)base;
    return (IMAGE_NT_HEADERS32*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
}

static int is_exe_name(const char* path) {
    const char* p = path;
    for (const char* s = path; *s; s++)
        if (*s == '\\' || *s == '/' || *s == ':') p = s + 1;
    return !_stricmp(p, EXE_NAME);
}

static int file_exists(const char* p) {
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* ---- the loader's shims (stdcall, arguments from g_esp) ----------------- */

static void shim_GetModuleHandleA(void) {
    const char* name = (const char*)(uintptr_t)ARG(0);
    g_eax = (!name || is_exe_name(name)) ? EXE_BASE : (uint32_t)(uintptr_t)GetModuleHandleA(name);
    g_esp += 4 + 1 * 4;
}

/* The game's own exit: logged with where it came from, then the real call. */
static void shim_ExitProcess(void) {
    fprintf(stderr, "[exit] ExitProcess(%u) in sub_%08X, last native call %s\n", ARG(0), g_cur_func, g_cur_import);
    fflush(stderr);
    fflush(stdout);
    ExitProcess(ARG(0));
}

/* IsDebuggerPresent: the guest CRT's __report_gsfailure and the game take
 * other paths under a debugger; the recompiled game is never "debugged". */
static void shim_IsDebuggerPresent(void) { g_eax = 0; }

static native32_shim_t g_shims[] = {
    { "ExitProcess", shim_ExitProcess },
    { "GetModuleHandleA", shim_GetModuleHandleA },
    { "IsDebuggerPresent", shim_IsDebuggerPresent },
};

/* ---- diagnostics ---------------------------------------------------------- */

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 2);
}

static const char* module_of(uint32_t va) {
    if (va >= EXE_BASE && native32_in_guest(EXE_BASE) && va < EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.SizeOfImage)
        return EXE_NAME;
    return "";
}

static char g_crash_buf[8192];
static int g_crash_len;
static void crash_emit(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(g_crash_buf + g_crash_len, sizeof g_crash_buf - 1 - g_crash_len, fmt, ap);
    va_end(ap);
    if (n > 0) g_crash_len += n;
}

/* The report and the end of the process: a fault in lifted code (the host
 * image), an execute fault anywhere, or whatever no handler took. */
static LONG crash_report(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if (InterlockedExchange(&once, 1)) {
        char buf[160];
        int n = _snprintf(buf, sizeof buf, "\n[crash] SECOND fault 0x%08lX at %p while reporting; terminating\n",
                          r->ExceptionCode, r->ExceptionAddress);
        DWORD w;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), buf, n > 0 ? (DWORD)n : 0, &w, NULL);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    crash_emit("\n=== fault 0x%08lX at 0x%p, thread %lu, t=%lu ===\n", r->ExceptionCode, r->ExceptionAddress,
               GetCurrentThreadId(), GetTickCount());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        ULONG_PTR op = r->ExceptionInformation[0];
        uint32_t at = (uint32_t)r->ExceptionInformation[1];
        crash_emit("  %s of 0x%08X %s\n", op == 0 ? "read" : op == 1 ? "write" : "execute", at, module_of(at));
    }
    crash_emit("  in lifted sub_%08X (%s), last native call %s\n", g_cur_func, module_of(g_cur_func),
               g_cur_import);
    if (r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        crash_emit("  stack overflow: esp 0x%p\n", (void*)(uintptr_t)ep->ContextRecord->Esp);
    } else {
        HANDLE proc = GetCurrentProcess(), thr = GetCurrentThread();
        STACKFRAME64 sf;
        CONTEXT ctx = *ep->ContextRecord;
        memset(&sf, 0, sizeof sf);
        sf.AddrPC.Offset = ctx.Eip; sf.AddrPC.Mode = AddrModeFlat;
        sf.AddrFrame.Offset = ctx.Ebp; sf.AddrFrame.Mode = AddrModeFlat;
        sf.AddrStack.Offset = ctx.Esp; sf.AddrStack.Mode = AddrModeFlat;
        SymSetOptions(SymGetOptions() | SYMOPT_LOAD_LINES);
        SymInitialize(proc, NULL, TRUE);
        __try {
            char sym[256] = "";
            DWORD64 disp = 0;
            SYMBOL_INFO* si = (SYMBOL_INFO*)sym;
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen = sizeof(sym) - sizeof(SYMBOL_INFO);
            if (SymFromAddr(proc, (DWORD64)(uintptr_t)r->ExceptionAddress, &disp, si))
                crash_emit("  faulting instruction in %s+0x%X\n", si->Name, (unsigned)disp);
            IMAGEHLP_LINE64 ln;
            DWORD ld = 0;
            memset(&ln, 0, sizeof ln);
            ln.SizeOfStruct = sizeof ln;
            if (SymGetLineFromAddr64(proc, (DWORD64)(uintptr_t)r->ExceptionAddress, &ld, &ln))
                crash_emit("  at %s:%lu\n", ln.FileName, ln.LineNumber);
            crash_emit("  native stack:\n");
            for (int i = 0; i < 16; i++) {
                if (!StackWalk64(IMAGE_FILE_MACHINE_I386, proc, thr, &sf, &ctx, NULL,
                                 SymFunctionTableAccess64, SymGetModuleBase64, NULL) || !sf.AddrPC.Offset)
                    break;
                char sname[160] = "";
                DWORD64 sd = 0;
                SYMBOL_INFO* si2 = (SYMBOL_INFO*)sname;
                si2->SizeOfStruct = sizeof(SYMBOL_INFO);
                si2->MaxNameLen = sizeof(sname) - sizeof(SYMBOL_INFO);
                if (SymFromAddr(proc, sf.AddrPC.Offset, &sd, si2))
                    crash_emit("    %p  %s+0x%X\n", (void*)(uintptr_t)sf.AddrPC.Offset, si2->Name, (unsigned)sd);
                else
                    crash_emit("    %p\n", (void*)(uintptr_t)sf.AddrPC.Offset);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            crash_emit("  (native stack walk faulted; the rest of the report stands)\n");
        }
    }
    crash_emit("  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
               g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    crash_emit("last indirect calls (newest first):\n");
    for (int i = 1; i <= 12 && i <= (int)g_icall_trace_idx; i++) {
        uint32_t k = (g_icall_trace_idx - i) & (ICALL_TRACE_SIZE - 1);
        const char* nm = native32_name(g_icall_trace[k]);
        if (!nm) nm = native32_shim_name_by_va(g_icall_trace[k]);
        crash_emit("  0x%08X  from 0x%08X  %s%s\n", g_icall_trace[k], g_icall_from[k], nm ? nm : "",
                   nm ? "" : module_of(g_icall_trace[k]));
    }
    fputs(g_crash_buf, stderr);
    fflush(stderr);
    char path[MAX_PATH];
    _snprintf(path, sizeof path - 1, "%s\\desperados_crash.log", g_host_dir);
    path[sizeof path - 1] = 0;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(f, g_crash_buf, (DWORD)g_crash_len, &w, NULL);
        CloseHandle(f);
    }
    recomp_trace_flush();
    if (g_installed) {
        char msg[MAX_PATH + 200];
        _snprintf(msg, sizeof msg - 1,
                  "The recompiled game stopped with a fault.\n\nThe report is in\n%s\n\n"
                  "To go back to the original game, run install.ps1 -Restore.", path);
        msg[sizeof msg - 1] = 0;
        MessageBoxA(NULL, msg, "Desperados (recompiled)", MB_OK | MB_ICONERROR);
    }
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    /* A fault inside a native DLL that is not an execute fault is first-chance:
     * leave it to the DLL's own __try (the GL driver probes memory); one nobody
     * handles reaches crash_unhandled. */
    if (!(r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
          r->ExceptionInformation[0] == 8)) {
        HMODULE fm = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)r->ExceptionAddress, &fm) && fm && fm != GetModuleHandleA(NULL))
            return EXCEPTION_CONTINUE_SEARCH;
    }
    return crash_report(ep);
}

static LONG WINAPI crash_unhandled(EXCEPTION_POINTERS* ep) { return crash_report(ep); }

/* The game's window: the visible top-level one of this process. */
static BOOL CALLBACK find_game_window(HWND w, LPARAM out) {
    DWORD pid;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && !GetParent(w)) { *(HWND*)out = w; return FALSE; }
    return TRUE;
}
static HWND game_window(void) {
    HWND w = NULL;
    EnumWindows(find_game_window, (LPARAM)&w);
    return w;
}

/* ---- --shot S FILE: the game's window as a .bmp ---------------------------
 * The game draws with OpenGL, so the picture is copied from the screen where
 * the window is (it has to be visible, not covered). */
static DWORD g_shot_s[8];
static char g_shot_file[8][MAX_PATH];
static int g_shots;

static void shot(const char* file) {
    HWND w = game_window();
    if (!w) { printf("[shot] no game window yet\n"); return; }
    RECT rc;
    GetClientRect(w, &rc);
    POINT o = { 0, 0 };
    ClientToScreen(w, &o);
    int cw = rc.right, ch = rc.bottom;
    if (cw <= 0 || ch <= 0) return;
    HDC sdc = GetDC(NULL), mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), cw, ch, 1, 24, BI_RGB } };
    void* bits = NULL;
    HBITMAP bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(mdc, bm);
    BitBlt(mdc, 0, 0, cw, ch, sdc, o.x, o.y, SRCCOPY);
    GdiFlush();
    DWORD stride = (cw * 3 + 3) & ~3u, size = stride * ch;
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bi.bmiHeader + size, 0, 0, sizeof fh + sizeof bi.bmiHeader };
    FILE* f = fopen(file, "wb");
    if (f) {
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f);
        fwrite(bits, size, 1, f);
        fclose(f);
        printf("[shot] window %dx%d -> %s\n", cw, ch, file);
    }
    SelectObject(mdc, old);
    DeleteObject(bm);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
}

static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_shots; i++) {
        DWORD at = t0 + g_shot_s[i] * 1000, now = GetTickCount();
        if (at > now) Sleep(at - now);
        shot(g_shot_file[i]);
    }
    return 0;
}

/* ---- --key S VK / --click S X Y: input sent to the game at S seconds ------
 * SDL reads the keyboard through raw window messages, so a key is sent with
 * SendInput to the foreground (the game's window is brought forward first). */
static DWORD g_key_s[32], g_key_vk[32];
static int g_key_x[32], g_key_y[32], g_key_click[32];
static int g_keys;

static DWORD WINAPI key_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_keys; i++) {
        DWORD at = t0 + g_key_s[i] * 1000, now = GetTickCount();
        if (at > now) Sleep(at - now);
        HWND w = game_window();
        if (!w) continue;
        if (g_key_click[i]) {
            /* Posted to the window, not SendInput: a click through the real
             * mouse lands wherever the cursor is when Windows refuses to bring
             * the game forward (a background process may not take the
             * foreground), and the user's own mouse moves with it. SDL turns
             * these messages into the same button events. */
            /* SDL takes a button's place from the pointer it last saw, not
             * from the message: the pointer goes there first. */
            POINT p = { g_key_x[i], g_key_y[i] };
            ClientToScreen(w, &p);
            SetCursorPos(p.x, p.y);
            LPARAM xy = MAKELPARAM(g_key_x[i], g_key_y[i]);
            PostMessageA(w, WM_MOUSEMOVE, 0, xy);
            Sleep(100);
            SetCursorPos(p.x, p.y);
            PostMessageA(w, WM_MOUSEMOVE, 0, xy);
            Sleep(50);
            PostMessageA(w, WM_LBUTTONDOWN, MK_LBUTTON, xy);
            Sleep(80);
            PostMessageA(w, WM_LBUTTONUP, 0, xy);
            printf("[click] %lu s: (%d, %d) posted to %p, foreground %s\n", g_key_s[i], g_key_x[i],
                   g_key_y[i], (void*)w, GetForegroundWindow() == w ? "yes" : "no");
        } else {
            SetForegroundWindow(w);
            INPUT in = { INPUT_KEYBOARD };
            in.ki.wVk = (WORD)g_key_vk[i];
            in.ki.wScan = (WORD)MapVirtualKeyA(g_key_vk[i], 0);
            SendInput(1, &in, sizeof in);
            Sleep(80);
            in.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &in, sizeof in);
            Sleep(1500);
            RECT r; GetWindowRect(w, &r);
            printf("[key] %lu s: vk %02lX; window then %ldx%ld at %ld,%ld, style %08lX\n", g_key_s[i], g_key_vk[i],
                   r.right - r.left, r.bottom - r.top, r.left, r.top, (unsigned long)GetWindowLongA(w, GWL_STYLE));
        }
    }
    return 0;
}

/* ---- --profile S N: where the game thread is, sampled each ms for N s ----- */
static DWORD g_prof_s, g_prof_n;
typedef struct { uint32_t key; const char* imp; unsigned n; } prof_t;
static int prof_cmp(const void* a, const void* b) { return (int)((const prof_t*)b)->n - (int)((const prof_t*)a)->n; }
static DWORD WINAPI prof_thread(LPVOID unused) {
    (void)unused;
    enum { N = 4096 };
    static prof_t fn[N], im[256];
    int nf = 0, ni = 0;
    unsigned total = 0;
    timeBeginPeriod(1);
    Sleep(g_prof_s * 1000);
    DWORD end = GetTickCount() + g_prof_n * 1000;
    while (GetTickCount() < end) {
        uint32_t f = g_cur_func;
        const char* i = g_cur_import;
        int k;
        for (k = 0; k < nf && fn[k].key != f; k++) {}
        if (k == nf && nf < N) fn[nf++].key = f;
        if (k < N) fn[k].n++;
        for (k = 0; k < ni && im[k].imp != i; k++) {}
        if (k == ni && ni < 256) im[ni++].imp = i;
        if (k < 256) im[k].n++;
        total++;
        Sleep(1);
    }
    qsort(fn, nf, sizeof *fn, prof_cmp);
    qsort(im, ni, sizeof *im, prof_cmp);
    fprintf(stderr, "\n[profile] %lu s from %lu s: %u samples\n", g_prof_n, g_prof_s, total);
    for (int k = 0; k < nf && k < 20; k++)
        fprintf(stderr, "  %5.1f%%  sub_%08X\n", 100.0 * fn[k].n / total, fn[k].key);
    fprintf(stderr, "  last native call:\n");
    for (int k = 0; k < ni && k < 12; k++)
        fprintf(stderr, "  %5.1f%%  %s\n", 100.0 * im[k].n / total, im[k].imp ? im[k].imp : "?");
    return 0;
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X (%s), last native call %s, %u indirect calls\n",
            g_watchdog_s, g_cur_func, module_of(g_cur_func), g_cur_import, g_icall_count);
    native32_dump_icalls(8);
    recomp_trace_flush();
    fflush(stderr);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

recomp_func_t recomp_lookup_manual(uint32_t va) {
    (void)va;
    return NULL;
}

/* ---- the log ---------------------------------------------------------------
 * A Windows-subsystem program has no console. Started from a terminal with
 * its output redirected it writes there; started from a console it attaches
 * to that one; otherwise (GOG, Explorer) to desperados_recomp.log. */
static int std_ok(DWORD which) {
    HANDLE h = GetStdHandle(which);
    return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}
static void log_setup(void) {
    if (std_ok(STD_ERROR_HANDLE) || std_ok(STD_OUTPUT_HANDLE)) {
        /* redirected: the CRT took the handles at start-up */
    } else if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    } else {
        char path[MAX_PATH];
        _snprintf(path, sizeof path - 1, "%s\\desperados_recomp.log", g_host_dir);
        path[sizeof path - 1] = 0;
        freopen(path, "w", stdout);
        _dup2(_fileno(stdout), _fileno(stderr));
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
}

/* The guest's command line: its exe, then each argument the host did not
 * take, quoted as it came. */
static void cmdline_add(const char* a) {
    size_t n = strlen(g_guest_cmdline);
    int q = !*a || strpbrk(a, " \t") != NULL;
    _snprintf(g_guest_cmdline + n, sizeof g_guest_cmdline - 1 - n, q ? " \"%s\"" : " %s", a);
}

static void usage(void) {
    printf("usage: desperados [--run] [--game DIR] [--rebased DIR] [--watchdog S] [--shot S FILE.bmp]\n"
           "                  [--key S VK] [--click S X Y] [--profile S N] [--native-trace] [--callbacks]\n"
           "                  [--native] [--lift-range LO HI]...   (bisecting a lift bug)\n"
           "                  [-- GAME ARGS...]\n"
           "Installed (desperados.recomp.img beside it) it runs the game at once; the game's own\n"
           "options (NOSMOOTHMOUSE, MOUSEFACTOR 0.5, FORCEBORDERLESS, AUDIODEVICE name) pass through.\n");
    recomp_trace_help();
}

#define GAME_STACK (64u << 20)          /* the game thread's stack reserve */
static int g_run;
static DWORD WINAPI game_thread(LPVOID unused);

int main(int argc, char** argv) {
    const char* game = NULL;
    const char* rebased = NULL;
    GetModuleFileNameA(NULL, g_host_dir, MAX_PATH);
    { char* s = strrchr(g_host_dir, '\\'); if (s) *s = 0; }
    log_setup();

    /* Installed: the image beside the host, the host's folder is the game's. */
    char beside[MAX_PATH];
    _snprintf(beside, sizeof beside - 1, "%s\\%s", g_host_dir, IMAGE_NAME);
    beside[sizeof beside - 1] = 0;
    g_installed = file_exists(beside);
    g_run = g_installed;

    int passthrough = 0;
    char extra[16][MAX_PATH];
    int nextra = 0;
    for (int i = 1; i < argc; i++) {
        if (passthrough) { if (nextra < 16) strcpy_s(extra[nextra++], MAX_PATH, argv[i]); continue; }
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (glp_arg(argc, argv, &i)) continue;
        if (!strcmp(argv[i], "--")) passthrough = 1;
        else if (!strcmp(argv[i], "--run")) g_run = 1;
        else if (!strcmp(argv[i], "--dry-run")) g_run = 0;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--rebased") && i + 1 < argc) rebased = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_shots < 8) {
            g_shot_s[g_shots] = strtoul(argv[++i], NULL, 0);
            GetFullPathNameA(argv[++i], MAX_PATH, g_shot_file[g_shots++], NULL);
        }
        else if (!strcmp(argv[i], "--key") && i + 2 < argc && g_keys < 32) {
            g_key_s[g_keys] = strtoul(argv[++i], NULL, 0);
            g_key_vk[g_keys++] = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--click") && i + 3 < argc && g_keys < 32) {
            g_key_s[g_keys] = strtoul(argv[++i], NULL, 0);
            g_key_x[g_keys] = atoi(argv[++i]);
            g_key_y[g_keys] = atoi(argv[++i]);
            g_key_click[g_keys++] = 1;
        }
        else if (!strcmp(argv[i], "--profile") && i + 2 < argc) {
            g_prof_s = strtoul(argv[++i], NULL, 0);
            g_prof_n = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--native")) g_native = 1;
        else if (!strcmp(argv[i], "--vorbis-test") && i + 1 < argc) g_vtest = argv[++i];
        else if (!strcmp(argv[i], "--lift-range") && i + 2 < argc && g_lift_n < 16) {
            g_native = 1;
            g_lift_lo[g_lift_n] = strtoul(argv[++i], NULL, 16);
            g_lift_hi[g_lift_n++] = strtoul(argv[++i], NULL, 16);
        }
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--callbacks")) native32_trace_callbacks = 1;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (g_installed || argv[i][0] != '-') {
            if (nextra < 16) strcpy_s(extra[nextra++], MAX_PATH, argv[i]);   /* the game's own option */
        }
        else { usage(); return 1; }
    }
    if (g_installed) {
        strcpy_s(g_game_dir, sizeof g_game_dir, g_host_dir);
        strcpy_s(g_image, sizeof g_image, beside);
    } else {
        GetFullPathNameA(game ? game : "game", MAX_PATH, g_game_dir, NULL);
        char p[MAX_PATH];
        _snprintf(p, sizeof p - 1, "%s\\%s", rebased ? rebased : "work\\rebased", EXE_NAME);
        p[sizeof p - 1] = 0;
        GetFullPathNameA(p, MAX_PATH, g_image, NULL);
    }
    if (game && g_installed) GetFullPathNameA(game, MAX_PATH, g_game_dir, NULL);
    _snprintf(g_guest_cmdline, sizeof g_guest_cmdline - 1, "\"%s\\%s\"", g_game_dir, EXE_NAME);
    for (int i = 0; i < nextra; i++) cmdline_add(extra[i]);

    /* The game's span reserved before anything else is placed there. */
    if (!native32_hold_image(g_image, EXE_BASE))
        fprintf(stderr, "warning: could not reserve the game's address range; running without\n");
    /* The lifted code runs on a thread with a large stack (the host links a
     * small /STACK, so that its main stack fits below 0x00400000). */
    HANDLE t = CreateThread(NULL, GAME_STACK, game_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) { fprintf(stderr, "cannot start the game thread (%lu)\n", GetLastError()); return 1; }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 1;
    GetExitCodeThread(t, &code);
    fprintf(stderr, "[host] pid %lu: the game thread ended, %lu\n", GetCurrentProcessId(), code);
    return (int)code;
}

/* ---- --vorbis-test FILE: the game's Vorbis header decoding, no game -------
 * FILE from tools/ogg_headers.py (a movie's first Vorbis packets). Runs the
 * game's own libvorbis on them: vorbis_info_init (0x00430130),
 * vorbis_comment_init (0x0042FC30), vorbis_synthesis_headerin (0x00430F90)
 * per packet, and prints what it returned and what it set up. With --native
 * (and --lift-range) the same with the original code, or a part lifted, to
 * compare. */
static int vorbis_test(void) {
    FILE* f = fopen(g_vtest, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", g_vtest); return 1; }
    uint32_t n = 0;
    fread(&n, 4, 1, f);
    uint32_t* vi = (uint32_t*)calloc(1, 0x400);
    uint32_t* vc = (uint32_t*)calloc(1, 0x400);
    uint32_t a[3];
    a[0] = (uint32_t)(uintptr_t)vi; native32_call_guest(0x00430130u, 1, a);
    a[0] = (uint32_t)(uintptr_t)vc; native32_call_guest(0x0042FC30u, 1, a);
    int bad = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t len = 0;
        fread(&len, 4, 1, f);
        uint8_t* buf = (uint8_t*)malloc(len);
        fread(buf, 1, len, f);
        uint32_t* op = (uint32_t*)calloc(1, 32);
        op[0] = (uint32_t)(uintptr_t)buf; op[1] = len; op[2] = i == 0; op[6] = i;
        a[0] = (uint32_t)(uintptr_t)vi; a[1] = (uint32_t)(uintptr_t)vc; a[2] = (uint32_t)(uintptr_t)op;
        native32_call_guest(0x00430F90u, 3, a);
        int r = (int)g_eax;
        printf("vorbis packet %u (%u bytes): %d\n", i, len, r);
        if (r) bad = 1;
    }
    printf("vorbis_info: version %d channels %d rate %d bitrate %d/%d/%d\n",
           vi[0], vi[1], vi[2], vi[3], vi[4], vi[5]);
    uint32_t* ci = (uint32_t*)(uintptr_t)vi[7];
    if (ci) {
        printf("codec_setup:");
        for (int k = 0; k < 10; k++) printf(" %d", ci[k]);
        printf("\n");
    }
    fflush(stdout);
    return bad ? 2 : 0;
}

static void fatal(const char* fmt, const char* arg) {
    char msg[1024];
    _snprintf(msg, sizeof msg - 1, fmt, arg);
    msg[sizeof msg - 1] = 0;
    fprintf(stderr, "%s\n", msg);
    if (g_installed) MessageBoxA(NULL, msg, "Desperados (recompiled)", MB_OK | MB_ICONERROR);
}

static DWORD WINAPI game_thread(LPVOID unused) {
    (void)unused;
    native32_init();
    native32_set_command_line(g_guest_cmdline);
    AddVectoredExceptionHandler(0, crash);
    SetUnhandledExceptionFilter(crash_unhandled);
    printf("Desperados: Wanted Dead or Alive recomp host%s\n  lifted functions in dispatch: %u\n"
           "  game %s\n  image %s\n  command line %s\n",
           g_installed ? " (installed)" : "", recomp_dispatch_count, g_game_dir, g_image, g_guest_cmdline);

    /* SDL2.dll comes from the game folder. */
    SetDllDirectoryA(g_game_dir);

    uint32_t span = native32_map(g_image, EXE_BASE);
    if (!span) { fatal("cannot map the game's image %s", g_image); return 1; }
    printf("  mapped %-14s 0x%08X-0x%08X\n", EXE_NAME, EXE_BASE, EXE_BASE + span);
    /* the host's shims and the picture's (glpresent.c) */
    enum { NHOST = sizeof g_shims / sizeof g_shims[0] };
    static native32_shim_t shims[NHOST + 16];
    int nshims = 0;
    for (int i = 0; i < NHOST; i++) shims[nshims++] = g_shims[i];
    for (int i = 0; i < glp_nshims && nshims < NHOST + 16; i++) shims[nshims++] = glp_shims[i];
    glp_load_settings(g_host_dir);
    int missing = native32_bind(EXE_BASE, shims, nshims);
    printf("  imports: %d unresolved\n", missing);
    if (g_native) {
        native32_set_native(EXE_BASE);
        if (g_lift_n) {
            uint32_t* vas = (uint32_t*)malloc(recomp_dispatch_count * sizeof *vas);
            int n = 0;
            for (uint32_t k = 0; k < recomp_dispatch_count; k++)
                for (int r = 0; r < g_lift_n; r++)
                    if (recomp_dispatch_table[k].address >= g_lift_lo[r] && recomp_dispatch_table[k].address < g_lift_hi[r]) {
                        vas[n++] = recomp_dispatch_table[k].address;
                        break;
                    }
            int got = native32_lift_in_native(vas, n);
            printf("  native exe, %d of %d functions in the ranges lifted\n", got, n);
            free(vas);
        } else {
            printf("  native exe: the original machine code runs, nothing lifted\n");
        }
    }
    if (missing && g_installed)
        fatal("%s: some of the game's DLLs were not found (is the Visual C++ 2013 x86 runtime installed?)", EXE_NAME);

    if (g_vtest) return vorbis_test();

    uint32_t entry = EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.AddressOfEntryPoint;
    if (!g_run) {
        printf("\n(dry run: mapped and bound; --run enters 0x%08X)\n", entry);
        return missing ? 1 : 0;
    }
    if (!SetCurrentDirectoryA(g_game_dir)) { fatal("cannot enter the game folder %s", g_game_dir); return 1; }
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    if (g_shots) CloseHandle(CreateThread(NULL, 0, shot_thread, NULL, 0, NULL));
    if (g_keys) CloseHandle(CreateThread(NULL, 0, key_thread, NULL, 0, NULL));
    if (g_prof_n) CloseHandle(CreateThread(NULL, 0, prof_thread, NULL, 0, NULL));
    printf("  entering 0x%08X\n\n", entry);
    native32_call_guest(entry, 0, NULL);
    printf("\nentry returned eax=%08X\n", g_eax);
    return (DWORD)g_eax;
}
