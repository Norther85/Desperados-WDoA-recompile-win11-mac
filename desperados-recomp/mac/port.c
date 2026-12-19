/*
 * port.c - the Desperados: Wanted Dead or Alive client on win32hle (macOS,
 * Apple silicon): one file, as apphost.h describes a port.
 *
 * The game is the GOG 1.0.2 (build 22409) Windows build, statically
 * recompiled; it makes its own window and draws with OpenGL 3.1 through
 * SDL2.dll and OPENGL32.dll, so the host opens no window of its own
 * (own_window) and its picture comes from mac/glpresent.c, which stands
 * between the game's GL and the window.
 *
 * There is no registry and no CD: the game's own folder (C:\) holds all of
 * its data, and what it writes goes to the data folder (--data, or the
 * bundle's ~/Library/Application Support/<name>).
 */
#include "apphost.h"
#include "glpresent.h"

static void setup(int argc, char **argv) {
    (void)argc, (void)argv;
    glp_init(apphost_data_dir);
}

static const apphost_game game = {
    .title = "Desperados: Wanted Dead or Alive",
    .id = "desperados",
    .exe = "desperados.exe",
    .shims = NULL,
    .registry = NULL,
    .setup = setup,
    .option = glp_arg,
    .usage = "  --scale NAME       sharp, smooth, crt, nearest, integer (F12, Cmd+1..5)\n"
             "  --look natural|vivid   (F9, Cmd+0)\n"
             "  --fullscreen | --window   (F11, Cmd+F)\n"
             "  --resolution WxH|native   the game's picture size\n"
             "  --mouse-speed X    the game's cursor against the Mac's pointer (1: as fast)",
    .own_window = 1,
};

int main(int argc, char **argv) {
    return apphost_main(&game, argc, argv);
}
