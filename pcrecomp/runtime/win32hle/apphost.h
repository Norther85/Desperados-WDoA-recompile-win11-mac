/*
 * apphost.h - a lifted Win32 game's whole host on win32hle, for macOS (and
 * Linux): main(), the options every port has, the game's drives and CD, its
 * registry, crash reports, and the test hooks a pipeline drives it with.
 *
 * A port is one small file: an apphost_game saying which exe it is and what
 * the game expects to find (registry keys, a CD), its own shims if it needs
 * any, and
 *
 *     int main(int argc, char **argv) { return apphost_main(&game, argc, argv); }
 *
 * The game runs on the process's main thread, because on macOS only that
 * thread may own a window (the program is linked with a large main stack:
 * cmake/pcrecomp_hle.cmake). Its other threads are win32hle's.
 *
 * Drives: C:\ is the game's folder (--game, default ./game), and the current
 * directory; D:\ is the CD (--cd, a folder tools/macport/disc.py made), which
 * reports itself as a CD-ROM with the disc's label and plays its audio tracks;
 * Z:\ is the host's /. With --data DIR, everything the game writes goes to DIR
 * and the game's folder is left as it was.
 *
 * In a .app (tools/macport/macport.py app), the defaults are the bundle's:
 * Contents/Resources/game, disc and rebased, and writes (saves, settings, the
 * registry, crash reports) in ~/Library/Application Support/<the app's name>.
 */
#ifndef WIN32HLE_APPHOST_H
#define WIN32HLE_APPHOST_H
#include <stdint.h>
#include "win32hle.h"

/* A registry value the game expects (an installer wrote it). In a string,
 * $GAME is the game's folder as the guest sees it (C:\) and $CD the CD's root
 * (D:\, or the game's folder when there is no --cd). A value "dword:N" is a
 * REG_DWORD. Roots are the HKEY_ values (HKLM 0x80000002). */
typedef struct {
    uint32_t root;
    const char *path, *name, *value;
} apphost_reg;

#define APPHOST_HKLM 0x80000002u
#define APPHOST_HKCU 0x80000001u

typedef struct apphost_game {
    const char *title;          /* the window's */
    const char *id;             /* short and plain: its crash log, its data folder ("commandos") */
    const char *exe;            /* the lifted exe's file name (work/rebased/<exe> is mapped) */
    const win32hle_shim *shims; /* the port's own answers, ahead of win32hle's; NULL-terminated, or NULL */
    const apphost_reg *registry;/* ended by an entry with a NULL path, or NULL */
    /* Before the boot, with the drives, registry and window set up: a port's
     * own setup (hooks, more shims). argc/argv as main had them. */
    void (*setup)(int argc, char **argv);
    /* A port's own options: return how many arguments it took at argv[*i]
     * (0: not its own). */
    int (*option)(int argc, char **argv, int i);
    const char *usage;          /* a line on the port's own options, or NULL */
    /* 1: the game makes its own window (SDL2 + OpenGL), so the host opens
     * none and its input and pictures go through the SDL bridge instead of
     * the DirectDraw/GDI screen. */
    int own_window;
} apphost_game;

int apphost_main(const apphost_game *game, int argc, char **argv);

/* For a port. */
extern const apphost_game *apphost;   /* the game being run */
extern char apphost_game_dir[1024];   /* the host folder that is C:\ */
extern char apphost_cd_dir[1024];     /* the disc folder that is D:\, or "" */
extern char apphost_data_dir[1024];   /* where the host keeps its own files (its ini, crash log) */
int  apphost_frame_bmp(const char *file);   /* the picture now, as a 24-bit .bmp; 0 if there is none yet */
/* A port that draws its own picture (an OpenGL game) supplies it here instead:
 * the game's picture, top-down, as 3 bytes a pixel, in a buffer of its own
 * (not freed here). Runs on the test thread, with the machine held; a port
 * that must wait for its own thread gives the machine up around the wait. */
extern int (*apphost_frame_hook)(uint8_t **rgb, int *w, int *h);

#endif /* WIN32HLE_APPHOST_H */
