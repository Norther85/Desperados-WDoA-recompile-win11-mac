/*
 * glpresent.c - Desperados' picture on a Mac: the game's OpenGL, scaled into
 * its window with the same five scalings and vivid look the Windows presenter
 * gives it (src/runtime/glpresent.c, of which this is the port).
 *
 * The game draws straight into its window with OpenGL 3.1; here it is made to
 * draw into a framebuffer object at its own size (1024x768 by default) and,
 * at each SDL_GL_SwapWindow, that picture is drawn into the window with the
 * presenter's shader. The game is told the window is the picture's size, so
 * its mouse coordinates are the picture's, and are mapped back here.
 *
 * Where the Windows presenter wraps the game's SDL imports (it is registered
 * ahead of win32hle's), this one stands between the game and its window
 * through the SDL bridge's hooks (win32hle.h): the window hook makes the
 * window the picture's size, the context hook makes the framebuffer, the swap
 * hook draws and swaps, the window-size hook reports the picture, the event
 * hook takes the presenter's keys and maps the mouse, the fullscreen hook
 * takes the game's own Alt+Enter, and the framebuffer hook keeps the game's
 * default framebuffer on ours.
 *
 * What is the Mac's own:
 *   - The window is the picture's size (1024x768 points), resizable, and the
 *     picture is scaled into whatever size it is given; fullscreen is the
 *     desktop's (no mode switch). The game asks for a fullscreen window; it
 *     gets one only when the settings say so (fullscreen = 1, --fullscreen).
 *   - macOS's OpenGL (on Metal) presents the window's framebuffer only if it
 *     is the one bound at the swap: with the game's bound the window stays
 *     black, though the picture is in its back buffer. So the presenter does
 *     the swap itself, with framebuffer 0 bound, and then gives the game its
 *     own bindings back.
 *
 * Keys, on the first press; their releases are not passed on:
 *   F12 or Cmd+1..5   scaling: sharp, smooth, crt, nearest, integer
 *   F9 or Cmd+0       color: natural or vivid
 *   F11 or Cmd+F      fullscreen and back (handed to the game as left
 *                     Alt+Enter, its own toggle)
 * (On a Mac keyboard F9, F11 and F12 may need fn, and macOS may keep F11 for
 * itself: the Cmd keys always work.)
 * Settings: desperados_recomp.ini in the data folder, [display]:
 *   scale = sharp|smooth|crt|nearest|integer, vivid = 0|1, fullscreen = 0|1,
 *   resolution = WxH (the game's picture) or native (the window's own size:
 *   no framebuffer, only vivid applies, through a copy of the back buffer).
 * The command line wins: --scale NAME, --look natural|vivid,
 * --resolution WxH|native, --fullscreen, --window.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>
#include <time.h>
#include <SDL2/SDL.h>
#ifdef __APPLE__
#include <OpenGL/gl.h>
#else
#include <GL/gl.h>
#endif
#include "win32hle.h"
#include "apphost.h"
#include "glpresent.h"

/* ---- GL beyond 1.1, from SDL_GL_GetProcAddress -------------------------- */
typedef char GLchar;
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_READ_FRAMEBUFFER_BINDING
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#endif
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_RENDERBUFFER
#define GL_RENDERBUFFER 0x8D41
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_DEPTH_STENCIL_ATTACHMENT
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#endif
#ifndef GL_DEPTH24_STENCIL8
#define GL_DEPTH24_STENCIL8 0x88F0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER 0x8B30
#endif
#ifndef GL_VERTEX_SHADER
#define GL_VERTEX_SHADER 0x8B31
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS 0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS 0x8B82
#endif
#ifndef GL_CURRENT_PROGRAM
#define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_ACTIVE_TEXTURE
#define GL_ACTIVE_TEXTURE 0x84E0
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_SAMPLER_BINDING
#define GL_SAMPLER_BINDING 0x8919
#endif
#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif
#ifndef GL_PACK_ALIGNMENT
#define GL_PACK_ALIGNMENT 0x0D05
#endif
#ifndef GL_RASTERIZER_DISCARD
#define GL_RASTERIZER_DISCARD 0x8C89
#endif
#ifndef GL_CLIP_DISTANCE0
#define GL_CLIP_DISTANCE0 0x3000
#endif

#define GLFN(ret, name, args) typedef ret (*pfn_##name) args; static pfn_##name p_##name;
GLFN(void, glGenFramebuffers, (GLsizei, GLuint*))
GLFN(void, glBindFramebuffer, (GLenum, GLuint))
GLFN(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))
GLFN(void, glGenRenderbuffers, (GLsizei, GLuint*))
GLFN(void, glBindRenderbuffer, (GLenum, GLuint))
GLFN(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei))
GLFN(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))
GLFN(GLenum, glCheckFramebufferStatus, (GLenum))
GLFN(void, glDeleteFramebuffers, (GLsizei, const GLuint*))
GLFN(void, glDeleteRenderbuffers, (GLsizei, const GLuint*))
GLFN(GLuint, glCreateShader, (GLenum))
GLFN(void, glShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*))
GLFN(void, glCompileShader, (GLuint))
GLFN(void, glGetShaderiv, (GLuint, GLenum, GLint*))
GLFN(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))
GLFN(GLuint, glCreateProgram, (void))
GLFN(void, glAttachShader, (GLuint, GLuint))
GLFN(void, glLinkProgram, (GLuint))
GLFN(void, glGetProgramiv, (GLuint, GLenum, GLint*))
GLFN(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))
GLFN(void, glUseProgram, (GLuint))
GLFN(GLint, glGetUniformLocation, (GLuint, const GLchar*))
GLFN(void, glUniform1i, (GLint, GLint))
GLFN(void, glUniform2f, (GLint, GLfloat, GLfloat))
GLFN(void, glGenVertexArrays, (GLsizei, GLuint*))
GLFN(void, glBindVertexArray, (GLuint))
GLFN(void, glActiveTexture, (GLenum))
GLFN(void, glBindSampler, (GLuint, GLuint))       /* GL 3.3: may be absent */

/* ---- settings ------------------------------------------------------------ */
enum { S_SHARP, S_SMOOTH, S_CRT, S_NEAREST, S_INTEGER, S_COUNT };
static const char *k_scale[S_COUNT] = { "sharp", "smooth", "crt", "nearest", "integer" };
static int g_scale = S_SHARP, g_vivid = 0, g_fullscreen = 0;
static int g_iw = 1024, g_ih = 768;          /* the game's picture; 0: the window's own size */
static double g_mouse = 1.0;                 /* the game's cursor speed, against the Mac's pointer */
static char g_ini[1200];
static int g_cmdline_scale = -1, g_cmdline_vivid = -1, g_cmdline_full = -1;
static double g_cmdline_mouse = 0;
static int g_cmdline_res = 0, g_cmdline_iw, g_cmdline_ih;
static SDL_Window *g_win;
static const char *g_title = "Desperados: Wanted Dead or Alive";

static int parse_res(const char *s, int *w, int *h) {
    if (!strcasecmp(s, "native")) { *w = *h = 0; return 1; }
    int a, b;
    if (sscanf(s, "%dx%d", &a, &b) == 2 && a >= 320 && b >= 200 && a <= 16384 && b <= 16384) { *w = a; *h = b; return 1; }
    return 0;
}
static int scale_by_name(const char *s) {
    for (int i = 0; i < S_COUNT; i++) if (!strcasecmp(s, k_scale[i])) return i;
    return -1;
}
static double mouse_speed(const char *s) {
    double m = atof(s);
    return m >= 0.1 && m <= 10 ? m : 0;
}

int glp_arg(int argc, char **argv, int i) {
    const char *a = argv[i];
    if (!strcmp(a, "--scale") && i + 1 < argc) {
        int s = scale_by_name(argv[i + 1]);
        if (s < 0) fprintf(stderr, "[display] unknown scaling %s (sharp, smooth, crt, nearest, integer)\n", argv[i + 1]);
        else g_cmdline_scale = s;
        return 2;
    }
    if (!strcmp(a, "--look") && i + 1 < argc) { g_cmdline_vivid = !strcasecmp(argv[i + 1], "vivid"); return 2; }
    if (!strcmp(a, "--resolution") && i + 1 < argc) {
        if (parse_res(argv[i + 1], &g_cmdline_iw, &g_cmdline_ih)) g_cmdline_res = 1;
        else fprintf(stderr, "[display] bad resolution %s (WxH or native)\n", argv[i + 1]);
        return 2;
    }
    if (!strcmp(a, "--mouse-speed") && i + 1 < argc) {
        if (!(g_cmdline_mouse = mouse_speed(argv[i + 1])))
            fprintf(stderr, "[display] bad mouse speed %s (0.1 to 10)\n", argv[i + 1]);
        return 2;
    }
    if (!strcmp(a, "--fullscreen")) { g_cmdline_full = 1; return 1; }
    if (!strcmp(a, "--window")) { g_cmdline_full = 0; return 1; }
    return 0;
}

/* The ini, as the Windows presenter's: [display] and its keys */
static void save_settings(void) {
    char res[32];
    FILE *f;
    if (!g_ini[0] || !(f = fopen(g_ini, "w"))) return;
    if (g_iw) snprintf(res, sizeof res, "%dx%d", g_iw, g_ih); else snprintf(res, sizeof res, "native");
    fprintf(f, "[display]\n; scale = sharp|smooth|crt|nearest|integer (F12, Cmd+1..5)\n"
               "; vivid = 0|1 (F9, Cmd+0); fullscreen = 0|1 (F11, Cmd+F)\n"
               "; resolution = WxH, the game's own picture, or native\n"
               "; mouse_speed = 1: the game's cursor as fast as the Mac's pointer (0.1 to 10)\n"
               "scale = %s\nvivid = %d\nfullscreen = %d\nresolution = %s\nmouse_speed = %g\n",
            k_scale[g_scale], g_vivid ? 1 : 0, g_fullscreen ? 1 : 0, res, g_mouse);
    fclose(f);
}
static void load_settings(void) {
    FILE *f = fopen(g_ini, "r");
    int have = f != NULL;
    char line[256];
    while (f && fgets(line, sizeof line, f)) {
        char *s = line, *eq;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == ';' || *s == '#' || *s == '[') continue;
        if (!(eq = strchr(s, '='))) continue;
        *eq = 0;
        char *v = eq + 1 + strspn(eq + 1, " \t");
        v[strcspn(v, "\r\n")] = 0;
        size_t n = strlen(s);
        while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
        if (!strcasecmp(s, "scale")) { int k = scale_by_name(v); if (k >= 0) g_scale = k; }
        else if (!strcasecmp(s, "vivid")) g_vivid = atoi(v) != 0;
        else if (!strcasecmp(s, "fullscreen")) g_fullscreen = atoi(v) != 0;
        else if (!strcasecmp(s, "resolution")) parse_res(v, &g_iw, &g_ih);
        else if (!strcasecmp(s, "mouse_speed")) { double m = mouse_speed(v); if (m) g_mouse = m; }
    }
    if (f) fclose(f);
    if (g_cmdline_scale >= 0) g_scale = g_cmdline_scale;
    if (g_cmdline_vivid >= 0) g_vivid = g_cmdline_vivid;
    if (g_cmdline_full >= 0) g_fullscreen = g_cmdline_full;
    if (g_cmdline_res) { g_iw = g_cmdline_iw; g_ih = g_cmdline_ih; }
    if (g_cmdline_mouse) g_mouse = g_cmdline_mouse;
    if (!have) save_settings();                  /* a file to edit */
    printf("  display: %s, %s, %s, picture %s, mouse speed %g\n", k_scale[g_scale], g_vivid ? "vivid" : "natural",
           g_fullscreen ? "fullscreen" : "window",
           g_iw ? (snprintf(line, sizeof line, "%dx%d", g_iw, g_ih), line) : "native", g_mouse);
}

/* ---- the framebuffer the game draws into, and our draw ------------------ */
static struct {
    int ready, failed;
    GLuint fbo, tex, rb, prog, vao;
    int fw, fh;                       /* the framebuffer's size */
    GLint u_src, u_dst, u_mode, u_look, u_tex;
    int rx, ry, rw, rh;               /* where the picture is in the window (top-left origin) */
    int ww, wh;                       /* the window's drawable size, in pixels */
    int pw, ph;                       /* the window's size in points: where the mouse comes in */
    GLuint copy_tex; int cw, ch;      /* native size: the back buffer copied, for vivid */
} G;

static const char k_vs[] =
"#version 140\n"
"out vec2 uv;\n"
"void main() {\n"
"  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
"  uv = p;\n"
"  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
"}\n";

/* pcrecomp's presenter shader (present_d3d.c, Theme Park's), in GLSL: the
 * texture's origin is its bottom-left, as the framebuffer's, so uv needs no
 * flip; nearest is texelFetch, as GL 3.1 has no second sampler. */
static const char k_fs[] =
"#version 140\n"
"in vec2 uv;\n"
"out vec4 o;\n"
"uniform sampler2D t0;\n"
"uniform vec2 src;\n"
"uniform vec2 dst;\n"
"uniform int mode;\n"
"uniform int look;\n"
"vec3 nearest(vec2 u) { return texelFetch(t0, ivec2(clamp(floor(u * src), vec2(0.0), src - 1.0)), 0).rgb; }\n"
"vec3 sharp(vec2 u) {\n"
"  vec2 scale = max(dst / src, vec2(1.0));\n"
"  vec2 texel = u * src, fl = floor(texel), c = fract(texel) - 0.5;\n"
"  vec2 range = 0.5 - 0.5 / scale;\n"
"  vec2 f = (c - clamp(c, -range, range)) * scale + 0.5;\n"
"  return texture(t0, (fl + f) / src).rgb;\n"
"}\n"
"vec3 crt(vec2 u, vec2 px) {\n"
"  float k = clamp((dst.y / src.y - 1.5) / 1.5, 0.0, 1.0);\n"
"  vec3 col = sharp(u);\n"
"  float d = fract(u.y * src.y) - 0.5;\n"
"  float beam = mix(1.0, exp(-d * d * 8.0) * 1.6, k);\n"
"  int m = int(px.x) % 3;\n"
"  vec3 mask = m == 0 ? vec3(1.25, 0.87, 0.87) : m == 1 ? vec3(0.87, 1.25, 0.87) : vec3(0.87, 0.87, 1.25);\n"
"  return col * beam * mix(vec3(1.0), mask, k);\n"
"}\n"
"void main() {\n"
"  vec3 c;\n"
"  if (mode == 0) c = sharp(uv);\n"
"  else if (mode == 1) c = texture(t0, uv).rgb;\n"
"  else if (mode == 2) c = crt(uv, gl_FragCoord.xy);\n"
"  else c = nearest(uv);\n"
"  if (look == 1) {\n"
"    float l = dot(c, vec3(0.299, 0.587, 0.114));\n"
"    c = mix(vec3(l), c, 1.3);\n"
"    c = clamp((c - 0.5) * 1.08 + 0.5, 0.0, 1.0);\n"
"  }\n"
"  o = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
"}\n";

static void *glproc(const char *name) {
    void *p = SDL_GL_GetProcAddress(name);
    if (p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) p = NULL;
    return p;
}

static GLuint compile(GLenum kind, const char *src) {
    GLuint s = p_glCreateShader(kind);
    p_glShaderSource(s, 1, &src, NULL);
    p_glCompileShader(s);
    GLint ok = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        p_glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "[display] shader: %s\n", log);
        return 0;
    }
    return s;
}

static int gl_init(void) {
#define LOAD(n) if (!(p_##n = (pfn_##n)glproc(#n))) { fprintf(stderr, "[display] no %s\n", #n); return 0; }
    LOAD(glGenFramebuffers) LOAD(glBindFramebuffer) LOAD(glFramebufferTexture2D)
    LOAD(glGenRenderbuffers) LOAD(glBindRenderbuffer) LOAD(glRenderbufferStorage)
    LOAD(glFramebufferRenderbuffer) LOAD(glCheckFramebufferStatus) LOAD(glDeleteFramebuffers)
    LOAD(glDeleteRenderbuffers) LOAD(glCreateShader) LOAD(glShaderSource) LOAD(glCompileShader)
    LOAD(glGetShaderiv) LOAD(glGetShaderInfoLog) LOAD(glCreateProgram) LOAD(glAttachShader)
    LOAD(glLinkProgram) LOAD(glGetProgramiv) LOAD(glGetProgramInfoLog) LOAD(glUseProgram)
    LOAD(glGetUniformLocation) LOAD(glUniform1i) LOAD(glUniform2f) LOAD(glGenVertexArrays)
    LOAD(glBindVertexArray) LOAD(glActiveTexture)
#undef LOAD
    p_glBindSampler = (pfn_glBindSampler)glproc("glBindSampler");
    GLuint vs = compile(GL_VERTEX_SHADER, k_vs), fs = compile(GL_FRAGMENT_SHADER, k_fs);
    if (!vs || !fs) return 0;
    G.prog = p_glCreateProgram();
    p_glAttachShader(G.prog, vs);
    p_glAttachShader(G.prog, fs);
    p_glLinkProgram(G.prog);
    GLint ok = 0;
    p_glGetProgramiv(G.prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        p_glGetProgramInfoLog(G.prog, sizeof log, NULL, log);
        fprintf(stderr, "[display] link: %s\n", log);
        return 0;
    }
    G.u_src = p_glGetUniformLocation(G.prog, "src");
    G.u_dst = p_glGetUniformLocation(G.prog, "dst");
    G.u_mode = p_glGetUniformLocation(G.prog, "mode");
    G.u_look = p_glGetUniformLocation(G.prog, "look");
    G.u_tex = p_glGetUniformLocation(G.prog, "t0");
    p_glGenVertexArrays(1, &G.vao);
    return 1;
}

/* The game's framebuffer. It is left bound: the game reads which framebuffer
 * is bound when it starts and draws its picture there each frame after. */
static void make_fbo(int w, int h) {
    if (G.fbo) { p_glDeleteFramebuffers(1, &G.fbo); p_glDeleteRenderbuffers(1, &G.rb); glDeleteTextures(1, &G.tex); }
    G.fbo = G.rb = G.tex = 0;
    GLint tex0 = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
    glGenTextures(1, &G.tex);
    glBindTexture(GL_TEXTURE_2D, G.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
    p_glGenRenderbuffers(1, &G.rb);
    p_glBindRenderbuffer(GL_RENDERBUFFER, G.rb);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    p_glGenFramebuffers(1, &G.fbo);
    p_glBindFramebuffer(GL_FRAMEBUFFER, G.fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, G.tex, 0);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, G.rb);
    GLenum st = p_glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "[display] framebuffer incomplete (0x%04X): the game draws into the window\n", st);
        p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
        G.failed = 1;
        return;
    }
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, w, h);
    G.fw = w; G.fh = h;
    printf("[display] the game draws at %dx%d, scaled into the window\n", w, h);
}

static int redirecting(void) { return G.ready && !G.failed && g_iw; }

/* The game binding framebuffer 0 means the window: here, ours. */
static uint32_t redirect_framebuffer(uint32_t target, uint32_t fb) {
    (void)target;
    return (fb == 0 && redirecting()) ? G.fbo : fb;
}

static void window_size(SDL_Window *win, int *w, int *h) {
    *w = *h = 0;
    SDL_GL_GetDrawableSize(win, w, h);
    if (*w <= 0 || *h <= 0) SDL_GetWindowSize(win, w, h);
    int pw = 0, ph = 0;
    SDL_GetWindowSize(win, &pw, &ph);
    if (pw > 0 && ph > 0) G.pw = pw, G.ph = ph;
}

static void show_title(void) {
    char t[160];
    if (!g_win) return;
    if (g_iw) snprintf(t, sizeof t, "%s  (%s, %s)", g_title, k_scale[g_scale], g_vivid ? "vivid" : "natural");
    else snprintf(t, sizeof t, "%s  (%s)", g_title, g_vivid ? "vivid" : "natural");
    SDL_SetWindowTitle(g_win, t);
}

/* ---- the window --------------------------------------------------------- */
#define WIN_FULLSCREEN 0x00000001u
#define WIN_FULLSCREEN_DESKTOP 0x00001001u
#define WIN_RESIZABLE 0x00000020u
#define WIN_ALLOW_HIGHDPI 0x00002000u

/* The window the game gets: as big as the picture it draws (in points), so
 * in a window the game fills it with nothing around it; it can be made bigger
 * and the picture is scaled into it. Fullscreen is the desktop's. */
static uint32_t on_create_window(int *x, int *y, int *w, int *h, uint32_t flags) {
    if (!g_iw) return flags;                         /* native: the game's own window */
    *w = g_iw, *h = g_ih;
    *x = *y = (int)0x2FFF0000;                       /* SDL_WINDOWPOS_CENTERED */
    flags &= ~WIN_FULLSCREEN_DESKTOP;
    flags |= WIN_RESIZABLE | WIN_ALLOW_HIGHDPI;
    if (g_fullscreen) flags |= WIN_FULLSCREEN_DESKTOP;
    return flags;
}

static void set_fullscreen(SDL_Window *win, int on) {
    hle_block_begin();                               /* the window system may take a while */
    if (on) SDL_SetWindowFullscreen(win, WIN_FULLSCREEN_DESKTOP);
    else {
        SDL_SetWindowFullscreen(win, 0);
        if (g_iw) SDL_SetWindowSize(win, g_iw, g_ih);
        SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    hle_block_end();
    if (g_fullscreen != on) { g_fullscreen = on; save_settings(); }
    printf("[display] %s\n", on ? "fullscreen" : "window");
}

/* The game's own toggle (its Alt+Enter, our F11). The game asked for a
 * fullscreen window and was given a window: it would ask for a window first.
 * So its asking is taken as "the other one" whatever it asks: the window it
 * has is the truth. */
static int on_fullscreen(SDL_Window *win, uint32_t flags) {
    (void)flags;
    if (!g_iw) return 0;                             /* native: as the game asks */
    set_fullscreen(win, !(SDL_GetWindowFlags(win) & WIN_FULLSCREEN));
    return 1;
}

static void place_picture(int sw, int sh) {
    int ww = G.ww, wh = G.wh, w, h;
    if (g_scale == S_INTEGER && sw <= ww && sh <= wh) {
        int k = ww / sw < wh / sh ? ww / sw : wh / sh;
        w = sw * k; h = sh * k;
    } else if ((long long)ww * sh > (long long)wh * sw) {
        h = wh; w = (int)((long long)wh * sw / sh);
    } else {
        w = ww; h = (int)((long long)ww * sh / sw);
    }
    G.rw = w; G.rh = h; G.rx = (ww - w) / 2; G.ry = (wh - h) / 2;
}

/* Our draw into the window's framebuffer (left bound: the swap needs it),
 * with the rest of the game's GL state kept as it was. Whatever the game has
 * on (clip distances, rasteriser discard, wireframe) is off while we draw. */
static void draw(GLuint tex, int sw, int sh) {
    GLint prog, vao, active, tex0, vp[4], sampler = 0, pm[2] = { GL_FILL, GL_FILL };
    GLfloat clear[4];
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), blend = glIsEnabled(GL_BLEND),
              depth = glIsEnabled(GL_DEPTH_TEST), cull = glIsEnabled(GL_CULL_FACE),
              stencil = glIsEnabled(GL_STENCIL_TEST), srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB),
              discard = glIsEnabled(GL_RASTERIZER_DISCARD);
    GLboolean clip[6], cmask[4];
    for (int i = 0; i < 6; i++) clip[i] = glIsEnabled(GL_CLIP_DISTANCE0 + i);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_POLYGON_MODE, pm);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
    p_glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
    if (p_glBindSampler) { glGetIntegerv(GL_SAMPLER_BINDING, &sampler); p_glBindSampler(0, 0); }

    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB);
    glDisable(GL_RASTERIZER_DISCARD);
    for (int i = 0; i < 6; i++) glDisable(GL_CLIP_DISTANCE0 + i);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, G.ww, G.wh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    /* GL's viewport origin is the bottom-left */
    glViewport(G.rx, G.wh - G.ry - G.rh, G.rw, G.rh);
    p_glUseProgram(G.prog);
    p_glBindVertexArray(G.vao);
    glBindTexture(GL_TEXTURE_2D, tex);
    p_glUniform1i(G.u_tex, 0);
    p_glUniform2f(G.u_src, (GLfloat)sw, (GLfloat)sh);
    p_glUniform2f(G.u_dst, (GLfloat)G.rw, (GLfloat)G.rh);
    p_glUniform1i(G.u_mode, g_scale == S_INTEGER ? S_NEAREST : g_scale);
    p_glUniform1i(G.u_look, g_vivid);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
    if (p_glBindSampler) p_glBindSampler(0, (GLuint)sampler);
    p_glActiveTexture((GLenum)active);
    p_glBindVertexArray((GLuint)vao);
    p_glUseProgram((GLuint)prog);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glPolygonMode(GL_FRONT_AND_BACK, (GLenum)pm[0]);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (blend) glEnable(GL_BLEND);
    if (depth) glEnable(GL_DEPTH_TEST);
    if (cull) glEnable(GL_CULL_FACE);
    if (stencil) glEnable(GL_STENCIL_TEST);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
    if (discard) glEnable(GL_RASTERIZER_DISCARD);
    for (int i = 0; i < 6; i++) if (clip[i]) glEnable(GL_CLIP_DISTANCE0 + i);
}

/* ---------------------------------------------------------- the picture
 * A test's screenshot is the game's own picture (the framebuffer at its
 * size, or the window's back buffer at native size), read back at the next
 * swap and handed over from here. The test thread gives the machine up while
 * it waits (hle_block_begin), so the game can draw the frame it waits for. */
static pthread_mutex_t g_shot_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_shot_cv = PTHREAD_COND_INITIALIZER;
static int g_shot_pending, g_shot_ready;
static uint8_t *g_shot;
static int g_shot_w, g_shot_h;

static int frame_hook(uint8_t **rgb, int *w, int *h) {
    pthread_mutex_lock(&g_shot_mx);
    g_shot_pending = 1;
    hle_block_begin();
    for (int i = 0; i < 200 && !g_shot_ready; i++) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 10000000;
        if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
        pthread_cond_timedwait(&g_shot_cv, &g_shot_mx, &ts);
    }
    hle_block_end();
    int ok = g_shot_ready && g_shot;
    if (ok) {
        *rgb = g_shot, *w = g_shot_w, *h = g_shot_h;
        g_shot = NULL;                     /* the caller frees it (apphost_frame_bmp) */
    }
    g_shot_ready = 0;
    g_shot_pending = 0;
    pthread_mutex_unlock(&g_shot_mx);
    return ok;
}

/* window: what the window shows (the back buffer after our draw), for a
 * test of the scalings (GLP_SHOT_WINDOW=1); else the game's own picture. */
static void maybe_shot(int window) {
    if (!g_shot_pending) return;
    GLuint fb = redirecting() && !window ? G.fbo : 0;
    int w = fb ? G.fw : G.ww, h = fb ? G.fh : G.wh;
    if (w <= 0 || h <= 0) return;
    uint8_t *tmp = malloc((size_t)w * h * 4);
    uint8_t *rgb = malloc((size_t)w * h * 3);
    if (!tmp || !rgb) { free(tmp); free(rgb); return; }
    GLint pack = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    for (int y = 0; y < h; y++) {                 /* GL reads bottom-up */
        const uint8_t *src = tmp + (size_t)(h - 1 - y) * w * 4;
        uint8_t *dst = rgb + (size_t)y * w * 3;
        for (int x = 0; x < w; x++) dst[x * 3] = src[x * 4], dst[x * 3 + 1] = src[x * 4 + 1], dst[x * 3 + 2] = src[x * 4 + 2];
    }
    free(tmp);
    pthread_mutex_lock(&g_shot_mx);
    free(g_shot);
    g_shot = rgb, g_shot_w = w, g_shot_h = h, g_shot_ready = 1;
    pthread_cond_signal(&g_shot_cv);
    pthread_mutex_unlock(&g_shot_mx);
}

/* ---- the hooks ---------------------------------------------------------- */

static void on_context(SDL_Window *win) {
    if (G.ready || G.failed) return;
    g_win = win;
    if (gl_init()) {
        G.ready = 1;
        window_size(win, &G.ww, &G.wh);
        if (g_iw) make_fbo(g_iw, g_ih);
        show_title();
    } else {
        G.failed = 1;
        fprintf(stderr, "[display] OpenGL presenter unavailable: the game draws into the window\n");
    }
}

/* The game's frame, into the window: our draw, then the swap with the
 * window's framebuffer bound (see the top), then the game's bindings back.
 * 1: we swapped. */
static int on_swap(SDL_Window *win) {
    GLint dfb = 0, rfb = 0;
    if (!G.ready || G.failed) return 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    static int shot_window = -1;
    if (shot_window < 0) shot_window = getenv("GLP_SHOT_WINDOW") != NULL;
    window_size(win, &G.ww, &G.wh);
    if (!shot_window) maybe_shot(0);             /* the game's own picture, before ours */
    if (G.ww > 0 && G.wh > 0) {
        if (g_iw) {
            place_picture(G.fw, G.fh);
            draw(G.tex, G.fw, G.fh);
        } else if (g_vivid) {
            /* native size: the back buffer copied into a texture, drawn
             * back with the look */
            GLint t0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &t0);
            if (!G.copy_tex || G.cw != G.ww || G.ch != G.wh) {
                if (!G.copy_tex) glGenTextures(1, &G.copy_tex);
                glBindTexture(GL_TEXTURE_2D, G.copy_tex);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, G.ww, G.wh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                G.cw = G.ww; G.ch = G.wh;
            }
            p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindTexture(GL_TEXTURE_2D, G.copy_tex);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, G.ww, G.wh);
            glBindTexture(GL_TEXTURE_2D, (GLuint)t0);
            G.rx = G.ry = 0; G.rw = G.ww; G.rh = G.wh;
            int keep = g_scale;
            g_scale = S_NEAREST;
            draw(G.copy_tex, G.ww, G.wh);
            g_scale = keep;
        }
    }
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (shot_window) maybe_shot(1);
    hle_block_begin();                           /* the driver may wait for the vertical blank */
    SDL_GL_SwapWindow(win);
    hle_block_end();
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)dfb);
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)rfb);
    return 1;
}

static void on_window_size(SDL_Window *win, int *w, int *h) {
    if (g_iw && !G.failed) { *w = g_iw; *h = g_ih; }
    else window_size(win, w, h);
}

/* ---- events: our keys, the mouse mapped to the picture, the window's size */
#define SDL_WINDOWEVENT_ 0x200u
#define SDL_KEYDOWN_ 0x300u
#define SDL_KEYUP_ 0x301u
#define SDL_MOUSEMOTION_ 0x400u
#define SDL_MOUSEBUTTONDOWN_ 0x401u
#define SDL_MOUSEBUTTONUP_ 0x402u
#define SC_F 9u
#define SC_1 30u
#define SC_5 34u
#define SC_0 39u
#define SC_F9 66u
#define SC_F11 68u
#define SC_F12 69u
#define SC_RETURN 40u
#define MOD_GUI 0x0C00u                              /* left or right Cmd */

static void map_point(int32_t *x, int32_t *y) {
    if (!G.rw || !G.rh || !G.fw) return;
    long long px = *x, py = *y;
    if (G.pw > 0 && G.ph > 0 && (G.pw != G.ww || G.ph != G.wh)) {   /* points to pixels */
        px = px * G.ww / G.pw;
        py = py * G.wh / G.ph;
    }
    int gx = (int)((px - G.rx) * G.fw / G.rw);
    int gy = (int)((py - G.ry) * G.fh / G.rh);
    *x = gx < 0 ? 0 : gx >= G.fw ? G.fw - 1 : gx;
    *y = gy < 0 ? 0 : gy >= G.fh ? G.fh - 1 : gy;
}

/* The mouse's movement, in the game's own steps. The game keeps its own
 * cursor and moves it by the movement alone, one step to a pixel of its
 * 1920x1080 picture (it clamps it at 1919, 1079: 0x5EFBC6), and draws that
 * picture into the frame letterboxed, 16:9, as big as fits. The Mac gives
 * the movement in points, with its pointer acceleration already in, so it
 * is turned into picture pixels per point on the screen: the game's cursor
 * then goes as far as the Mac's pointer would (times mouse_speed). What is
 * left below one step is carried to the next. */
#define GAME_W 1920.0
#define GAME_H 1080.0
static void map_rel(int32_t *dx, int32_t *dy) {
    static double carry_x, carry_y, last_k;
    double fw = G.fw, fh = G.fh, rw = G.rw, rh = G.rh;
    if (!redirecting()) fw = rw = G.ww, fh = rh = G.wh;       /* native: the game's own window */
    if (fw <= 0 || fh <= 0 || rw <= 0 || rh <= 0 || G.ww <= 0 || G.wh <= 0) return;
    double pic_w = fw, pic_h = fh;                            /* the picture in the frame */
    if (fw * GAME_H > fh * GAME_W) pic_w = fh * GAME_W / GAME_H;
    else pic_h = fw * GAME_H / GAME_W;
    double sx = rw / fw, sy = rh / fh;                        /* frame pixels to window pixels */
    if (G.pw > 0 && G.ph > 0) sx *= (double)G.pw / G.ww, sy *= (double)G.ph / G.wh;   /* to points */
    double kx = GAME_W / (pic_w * sx) * g_mouse, ky = GAME_H / (pic_h * sy) * g_mouse;
    if (kx - last_k > 1e-6 || last_k - kx > 1e-6) {
        last_k = kx;
        printf("[mouse] %.3f game pixels to a point (the picture %.0fx%.0f points)\n",
               kx, pic_w * sx, pic_h * sy);
    }
    carry_x += *dx * kx;
    carry_y += *dy * ky;
    *dx = (int32_t)carry_x, carry_x -= *dx;
    *dy = (int32_t)carry_y, carry_y -= *dy;
}

static void look_changed(void) {
    save_settings();
    show_title();
    printf("[display] %s, %s\n", k_scale[g_scale], g_vivid ? "vivid" : "natural");
}

/* 1: pass the event on; 0: it was ours. The event is the guest's 56 bytes. */
static int on_event(void *evp) {
    uint8_t *ev = (uint8_t *)evp;
    uint32_t type;
    memcpy(&type, ev, 4);
    if (type == SDL_KEYDOWN_ || type == SDL_KEYUP_) {
        uint32_t sc;
        uint16_t mod;
        memcpy(&sc, ev + 16, 4);
        memcpy(&mod, ev + 24, 2);
        int down = type == SDL_KEYDOWN_, repeat = ev[13], first = down && !repeat;
        if (mod & MOD_GUI) {                     /* Cmd: the Mac's own keys, never the game's */
            if (first) {
                if (sc >= SC_1 && sc <= SC_5 && g_iw) g_scale = (int)(sc - SC_1), look_changed();
                else if (sc == SC_0) g_vivid = !g_vivid, look_changed();
                else if (sc == SC_F && g_win && g_iw) set_fullscreen(g_win, !(SDL_GetWindowFlags(g_win) & WIN_FULLSCREEN));
            }
            return 0;
        }
        if (sc == SC_F11) {                      /* the game's toggle: left Alt+Enter */
            uint32_t r = SC_RETURN, sym = 13;
            mod |= 0x0100;
            memcpy(ev + 16, &r, 4);
            memcpy(ev + 20, &sym, 4);
            memcpy(ev + 24, &mod, 2);
            return 1;
        }
        if (sc == SC_F12 || sc == SC_F9) {
            if (first) {
                if (sc == SC_F12) { if (g_iw) g_scale = (g_scale + 1) % S_COUNT; }
                else g_vivid = !g_vivid;
                look_changed();
            }
            return 0;
        }
        return 1;
    }
    if (type == SDL_MOUSEMOTION_) {
        static int log = -1;
        int32_t p[4];
        memcpy(p, ev + 20, 16);
        int32_t ix = p[2], iy = p[3];
        if (redirecting()) map_point(&p[0], &p[1]);
        map_rel(&p[2], &p[3]);
        memcpy(ev + 20, p, 16);
        if (log < 0) log = getenv("GLP_LOG_MOUSE") != NULL;
        if (log) fprintf(stderr, "[mouse] moved %+d,%+d points: %+d,%+d game pixels\n", ix, iy, p[2], p[3]);
        return 1;
    }
    if (!redirecting()) return 1;
    if (type == SDL_MOUSEBUTTONDOWN_ || type == SDL_MOUSEBUTTONUP_) {
        int32_t p[2];
        memcpy(p, ev + 20, 8);
        map_point(&p[0], &p[1]);
        memcpy(ev + 20, p, 8);
    } else if (type == SDL_WINDOWEVENT_) {
        uint8_t e = ev[12];
        if (e == 5 || e == 6) {                  /* RESIZED, SIZE_CHANGED: the picture's size */
            int32_t d[2] = { g_iw, g_ih };
            memcpy(ev + 16, d, 8);
        }
    }
    return 1;
}

void glp_init(const char *data_dir) {
    snprintf(g_ini, sizeof g_ini, "%s/desperados_recomp.ini", data_dir ? data_dir : ".");
    load_settings();
    hle_sdl_create_window_hook = on_create_window;
    hle_sdl_context_hook = on_context;
    hle_sdl_swap_hook = on_swap;
    hle_sdl_window_size_hook = on_window_size;
    hle_sdl_fullscreen_hook = on_fullscreen;
    hle_sdl_event_hook = (int (*)(SDL_Event *))on_event;
    hle_gl_framebuffer_hook = redirect_framebuffer;
    apphost_frame_hook = frame_hook;
}
