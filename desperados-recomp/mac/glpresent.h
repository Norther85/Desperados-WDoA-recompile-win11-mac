/*
 * glpresent.h - the Mac port's presenter (glpresent.c): the game's OpenGL
 * picture, scaled into its window with the same five scalings and vivid look
 * the Windows presenter gives it.
 */
#ifndef DESPERADOS_GLPRESENT_H
#define DESPERADOS_GLPRESENT_H

/* Install the hooks (SDL window, GL, events) and read the settings from
 * <data dir>/desperados_recomp.ini. Call before the boot; the first window
 * the game makes is where the picture goes. */
void glp_init(const char *data_dir);

/* The port's own options, as apphost_game.option: --scale NAME,
 * --look natural|vivid, --resolution WxH|native, --fullscreen, --window.
 * Returns how many arguments it took at argv[i] (0: not one of ours). */
int  glp_arg(int argc, char **argv, int i);

#endif
