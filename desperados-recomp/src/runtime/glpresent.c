/*
 * Desperados' picture: scaling and color, as pcrecomp's presenter gives the
 * Commandos games, for a game that draws itself with OpenGL.
 *
 * The presenter (runtime/present) scales a picture the game hands it; this
 * game draws straight into its window with OpenGL 3.1, so here the game is
 * made to draw into a framebuffer object at its original size (1024x768 by
 * default) and, at each SDL_GL_SwapWindow, that picture is drawn into the
 * window with the presenter's shader, ported to GLSL: the same five scalings
 * and the vivid look. The game is told the window is the picture's size
 * (SDL_GetWindowSize, window size events) and the mouse is mapped back.
 *
 * Keys, on the first press; their releases are not passed on:
 *   F12  scaling: sharp, smooth, crt, nearest, integer
 *   F9   color: natural or vivid
 *   F11  fullscreen and back (handed to the game as left Alt+Enter, its own toggle)
 * Settings: desperados_recomp.ini beside the program, [display]:
 *   scale = sharp|smooth|crt|nearest|integer, vivid = 0|1,
 *   resolution = WxH (the game's picture) or native (the window's own size:
 *   no framebuffer, only vivid applies, through a copy of the back buffer).
 * The command line wins: --scale NAME, --look natural|vivid, --resolution WxH|native.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "glpresent.h"

#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

/* ---- GL beyond 1.1, from wglGetProcAddress ------------------------------ */
typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_TEXTURE0 0x84C0
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_SAMPLER_BINDING 0x8919
#define GL_FRAMEBUFFER_SRGB 0x8DB9

#define GLFN(ret, name, args) typedef ret (APIENTRY *pfn_##name) args; static pfn_##name p_##name;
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
GLFN(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))

/* ---- settings ------------------------------------------------------------ */
enum { S_SHARP, S_SMOOTH, S_CRT, S_NEAREST, S_INTEGER, S_COUNT };
static const char* k_scale[S_COUNT] = { "sharp", "smooth", "crt", "nearest", "integer" };
static int g_scale = S_SHARP, g_vivid = 0;
static int g_iw = 1024, g_ih = 768;          /* the game's picture; 0: the window's own size */
static char g_ini[MAX_PATH];
static int g_cmdline_scale = -1, g_cmdline_vivid = -1, g_cmdline_res = 0, g_cmdline_iw, g_cmdline_ih;

static int parse_res(const char* s, int* w, int* h) {
    if (!_stricmp(s, "native")) { *w = *h = 0; return 1; }
    int a, b;
    if (sscanf(s, "%dx%d", &a, &b) == 2 && a >= 320 && b >= 200 && a <= 16384 && b <= 16384) { *w = a; *h = b; return 1; }
    return 0;
}

static int scale_by_name(const char* s) {
    for (int i = 0; i < S_COUNT; i++) if (!_stricmp(s, k_scale[i])) return i;
    return -1;
}

int glp_arg(int argc, char** argv, int* i) {
    const char* a = argv[*i];
    if (!strcmp(a, "--scale") && *i + 1 < argc) {
        int s = scale_by_name(argv[++*i]);
        if (s < 0) fprintf(stderr, "[display] unknown scaling %s (sharp, smooth, crt, nearest, integer)\n", argv[*i]);
        else g_cmdline_scale = s;
        return 1;
    }
    if (!strcmp(a, "--look") && *i + 1 < argc) { g_cmdline_vivid = !_stricmp(argv[++*i], "vivid"); return 1; }
    if (!strcmp(a, "--resolution") && *i + 1 < argc) {
        if (parse_res(argv[++*i], &g_cmdline_iw, &g_cmdline_ih)) g_cmdline_res = 1;
        else fprintf(stderr, "[display] bad resolution %s (WxH or native)\n", argv[*i]);
        return 1;
    }
    return 0;
}

static void save_settings(void) {
    char v[32];
    WritePrivateProfileStringA("display", "scale", k_scale[g_scale], g_ini);
    WritePrivateProfileStringA("display", "vivid", g_vivid ? "1" : "0", g_ini);
    if (g_iw) snprintf(v, sizeof v, "%dx%d", g_iw, g_ih); else strcpy(v, "native");
    WritePrivateProfileStringA("display", "resolution", v, g_ini);
}

void glp_load_settings(const char* dir) {
    char v[64];
    snprintf(g_ini, sizeof g_ini, "%s\\desperados_recomp.ini", dir);
    GetPrivateProfileStringA("display", "scale", "sharp", v, sizeof v, g_ini);
    int s = scale_by_name(v);
    if (s >= 0) g_scale = s;
    g_vivid = GetPrivateProfileIntA("display", "vivid", 0, g_ini) != 0;
    GetPrivateProfileStringA("display", "resolution", "1024x768", v, sizeof v, g_ini);
    parse_res(v, &g_iw, &g_ih);
    if (g_cmdline_scale >= 0) g_scale = g_cmdline_scale;
    if (g_cmdline_vivid >= 0) g_vivid = g_cmdline_vivid;
    if (g_cmdline_res) { g_iw = g_cmdline_iw; g_ih = g_cmdline_ih; }
    if (GetFileAttributesA(g_ini) == INVALID_FILE_ATTRIBUTES) save_settings();   /* a file to edit */
    printf("  display: %s, %s, picture %s\n", k_scale[g_scale], g_vivid ? "vivid" : "natural",
           g_iw ? (snprintf(v, sizeof v, "%dx%d", g_iw, g_ih), v) : "native");
}

/* ---- SDL, called for real ----------------------------------------------- */
static HMODULE sdl(void) {
    static HMODULE m;
    if (!m) m = GetModuleHandleA("SDL2.dll");
    return m;
}
#define SDLFN(ret, name, args) \
    static ret (__cdecl* name##_real(void)) args { \
        static ret (__cdecl* f) args; \
        if (!f) f = (ret (__cdecl*) args)GetProcAddress(sdl(), #name); \
        return f; }
SDLFN(int, SDL_PollEvent, (void*))
SDLFN(void, SDL_GL_SwapWindow, (void*))
SDLFN(void*, SDL_GL_CreateContext, (void*))
SDLFN(void, SDL_GetWindowSize, (void*, int*, int*))
SDLFN(void, SDL_GL_GetDrawableSize, (void*, int*, int*))

/* ---- the framebuffer the game draws into, and our draw ------------------ */
static struct {
    int ready, failed;
    GLuint fbo, tex, rb, prog, vao;
    int fw, fh;                       /* the framebuffer's size */
    GLint u_src, u_dst, u_mode, u_look, u_tex;
    int rx, ry, rw, rh;               /* where the picture is in the window (top-left origin) */
    int ww, wh;                       /* the window's drawable size */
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

static void* glproc(const char* name) {
    void* p = (void*)wglGetProcAddress(name);
    if (p == (void*)1 || p == (void*)2 || p == (void*)3 || p == (void*)-1) p = NULL;
    return p;
}

static GLuint compile(GLenum kind, const char* src) {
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
    LOAD(glBindVertexArray) LOAD(glActiveTexture) LOAD(glBlitFramebuffer)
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
    glViewport(0, 0, w, h);
    G.fw = w; G.fh = h;
    printf("[display] the game draws at %dx%d, scaled into the window\n", w, h);
}

static int redirecting(void) { return G.ready && !G.failed && g_iw; }

/* The game binding framebuffer 0 means the window: here, ours. */
static void APIENTRY my_glBindFramebuffer(GLenum target, GLuint fb) {
    p_glBindFramebuffer(target, (fb == 0 && redirecting()) ? G.fbo : fb);
}
static void APIENTRY my_glBindFramebufferEXT(GLenum target, GLuint fb) { my_glBindFramebuffer(target, fb); }

static void window_size(void* win, int* w, int* h) {
    *w = *h = 0;
    if (SDL_GL_GetDrawableSize_real()) SDL_GL_GetDrawableSize_real()(win, w, h);
    if (*w <= 0 || *h <= 0) SDL_GetWindowSize_real()(win, w, h);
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

/* Our draw, with the game's GL state kept as it was. */
static void draw(GLuint tex, int sw, int sh) {
    GLint prog, vao, active, tex0, vp[4], fb, sampler = 0;
    GLfloat clear[4];
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), blend = glIsEnabled(GL_BLEND),
              depth = glIsEnabled(GL_DEPTH_TEST), cull = glIsEnabled(GL_CULL_FACE),
              stencil = glIsEnabled(GL_STENCIL_TEST), srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    GLboolean cmask[4];
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
    p_glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
    if (p_glBindSampler) { glGetIntegerv(GL_SAMPLER_BINDING, &sampler); p_glBindSampler(0, 0); }

    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB);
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
    p_glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fb);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (blend) glEnable(GL_BLEND);
    if (depth) glEnable(GL_DEPTH_TEST);
    if (cull) glEnable(GL_CULL_FACE);
    if (stencil) glEnable(GL_STENCIL_TEST);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
}

/* ---- the shims ----------------------------------------------------------- */

/* SDL_GLContext SDL_GL_CreateContext(SDL_Window*): then the framebuffer. */
static void shim_SDL_GL_CreateContext(void) {
    void* win = (void*)(uintptr_t)ARG(0);
    void* ctx = SDL_GL_CreateContext_real()(win);
    if (ctx && !G.ready && !G.failed) {
        if (gl_init()) {
            G.ready = 1;
            window_size(win, &G.ww, &G.wh);
            if (g_iw) make_fbo(g_iw, g_ih);
        } else {
            G.failed = 1;
            fprintf(stderr, "[display] OpenGL presenter unavailable: the game draws into the window\n");
        }
    }
    g_eax = (uint32_t)(uintptr_t)ctx;
    g_esp += 4;
}

/* void SDL_GL_SwapWindow(SDL_Window*): our picture into the window, then the swap. */
static void shim_SDL_GL_SwapWindow(void) {
    void* win = (void*)(uintptr_t)ARG(0);
    if (G.ready && !G.failed) {
        window_size(win, &G.ww, &G.wh);
        if (G.ww > 0 && G.wh > 0) {
            if (g_iw) {
                place_picture(G.fw, G.fh);
                draw(G.tex, G.fw, G.fh);
            } else if (g_vivid) {
                /* native size: the back buffer copied into a texture, drawn back with the look */
                if (!G.copy_tex || G.cw != G.ww || G.ch != G.wh) {
                    GLint t0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &t0);
                    if (!G.copy_tex) glGenTextures(1, &G.copy_tex);
                    glBindTexture(GL_TEXTURE_2D, G.copy_tex);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, G.ww, G.wh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    glBindTexture(GL_TEXTURE_2D, (GLuint)t0);
                    G.cw = G.ww; G.ch = G.wh;
                }
                GLint t0, fb; glGetIntegerv(GL_TEXTURE_BINDING_2D, &t0); glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
                p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glBindTexture(GL_TEXTURE_2D, G.copy_tex);
                glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, G.ww, G.wh);
                glBindTexture(GL_TEXTURE_2D, (GLuint)t0);
                p_glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fb);
                G.rx = G.ry = 0; G.rw = G.ww; G.rh = G.wh;
                int keep = g_scale; g_scale = S_NEAREST;
                draw(G.copy_tex, G.ww, G.wh);
                g_scale = keep;
            }
        }
    }
    int held = mach_release();                    /* vsync waits: let the sound thread run */
    SDL_GL_SwapWindow_real()(win);
    mach_reacquire(held);
    g_esp += 4;
}

/* void SDL_GetWindowSize(SDL_Window*, int* w, int* h): the picture's size. */
static void shim_SDL_GetWindowSize(void) {
    void* win = (void*)(uintptr_t)ARG(0);
    int* w = (int*)(uintptr_t)ARG(1);
    int* h = (int*)(uintptr_t)ARG(2);
    if (g_iw && !G.failed) { if (w) *w = g_iw; if (h) *h = g_ih; }
    else SDL_GetWindowSize_real()(win, w, h);
    g_esp += 4;
}

/* PROC wglGetProcAddress(LPCSTR): the framebuffer binding goes through us. */
static void shim_wglGetProcAddress(void) {
    const char* name = (const char*)(uintptr_t)ARG(0);
    PROC p = wglGetProcAddress(name);
    if (name && p) {
        if (!strcmp(name, "glBindFramebuffer")) { if (!p_glBindFramebuffer) p_glBindFramebuffer = (pfn_glBindFramebuffer)p; p = (PROC)my_glBindFramebuffer; }
        else if (!strcmp(name, "glBindFramebufferEXT")) { if (!p_glBindFramebuffer) p_glBindFramebuffer = (pfn_glBindFramebuffer)p; p = (PROC)my_glBindFramebufferEXT; }
    }
    g_eax = (uint32_t)(uintptr_t)p;
    g_esp += 8;
}

/* ---- events: our keys, the mouse mapped to the picture, the window's size */
#define SDL_WINDOWEVENT_ 0x200u
#define SDL_KEYDOWN_ 0x300u
#define SDL_KEYUP_ 0x301u
#define SDL_MOUSEMOTION_ 0x400u
#define SDL_MOUSEBUTTONDOWN_ 0x401u
#define SDL_MOUSEBUTTONUP_ 0x402u
#define SC_F9 66u
#define SC_F11 68u
#define SC_F12 69u
#define SC_RETURN 40u

static void map_point(int32_t* x, int32_t* y) {
    if (!G.rw || !G.rh || !G.fw) return;
    int gx = (int)((long long)(*x - G.rx) * G.fw / G.rw);
    int gy = (int)((long long)(*y - G.ry) * G.fh / G.rh);
    *x = gx < 0 ? 0 : gx >= G.fw ? G.fw - 1 : gx;
    *y = gy < 0 ? 0 : gy >= G.fh ? G.fh - 1 : gy;
}

/* 1: pass the event on; 0: it was ours. */
static int filter(uint8_t* ev) {
    uint32_t type = *(uint32_t*)ev;
    if (type == SDL_KEYDOWN_ || type == SDL_KEYUP_) {
        uint32_t sc = *(uint32_t*)(ev + 16);
        int down = type == SDL_KEYDOWN_, repeat = ev[13];
        if (getenv("GLP_LOG_KEYS")) fprintf(stderr, "[keyev] %s sc %u sym %u mod %04X repeat %d ts %u ev %p\n", down ? "down" : "up", sc, *(uint32_t*)(ev + 20), *(uint16_t*)(ev + 24), repeat, *(uint32_t*)(ev + 4), (void*)ev);
        if (sc == SC_F11) {                       /* the game's toggle: left Alt+Enter */
            *(uint32_t*)(ev + 16) = SC_RETURN;
            *(uint32_t*)(ev + 20) = 13;
            *(uint16_t*)(ev + 24) |= 0x0100;
            return 1;
        }
        if (sc == SC_F12 || sc == SC_F9) {
            if (down && !repeat) {
                if (sc == SC_F12) g_scale = (g_scale + 1) % S_COUNT;
                else g_vivid = !g_vivid;
                save_settings();
                printf("[display] %s, %s\n", k_scale[g_scale], g_vivid ? "vivid" : "natural");
            }
            return 0;
        }
        return 1;
    }
    if (getenv("GLP_LOG_KEYS") && (type == SDL_MOUSEBUTTONDOWN_ || type == SDL_MOUSEBUTTONUP_ || type == SDL_WINDOWEVENT_))
        fprintf(stderr, "[ev] %03X b%u %d,%d\n", type, ev[16], *(int32_t*)(ev + 20), *(int32_t*)(ev + 24));
    if (!redirecting()) return 1;
    if (type == SDL_MOUSEMOTION_) {
        int32_t* p = (int32_t*)(ev + 20);
        map_point(&p[0], &p[1]);
        if (G.rw && G.rh) {                      /* relative motion at the picture's scale */
            p[2] = (int32_t)((long long)p[2] * G.fw / G.rw);
            p[3] = (int32_t)((long long)p[3] * G.fh / G.rh);
        }
    } else if (type == SDL_MOUSEBUTTONDOWN_ || type == SDL_MOUSEBUTTONUP_) {
        int32_t* p = (int32_t*)(ev + 20);
        map_point(&p[0], &p[1]);
    } else if (type == SDL_WINDOWEVENT_) {
        uint8_t e = ev[12];
        if (e == 5 || e == 6) {                  /* RESIZED, SIZE_CHANGED: the picture's size */
            *(int32_t*)(ev + 16) = g_iw;
            *(int32_t*)(ev + 20) = g_ih;
        }
    }
    return 1;
}

/* int SDL_PollEvent(SDL_Event*) */
static void shim_SDL_PollEvent(void) {
    uint8_t* ev = (uint8_t*)(uintptr_t)ARG(0);
    int r;
    if (!ev) r = SDL_PollEvent_real()(NULL);
    else
        do r = SDL_PollEvent_real()(ev);
        while (r && !filter(ev));
    g_eax = (uint32_t)r;
    g_esp += 4;
}

native32_shim_t glp_shims[] = {
    { "SDL_PollEvent", shim_SDL_PollEvent },
    { "SDL_GL_CreateContext", shim_SDL_GL_CreateContext },
    { "SDL_GL_SwapWindow", shim_SDL_GL_SwapWindow },
    { "SDL_GetWindowSize", shim_SDL_GetWindowSize },
    { "wglGetProcAddress", shim_wglGetProcAddress },
};
const int glp_nshims = sizeof glp_shims / sizeof glp_shims[0];
