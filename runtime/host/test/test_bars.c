// Test of UA_ASPECT's bars drawn in place (glbars.c's wrappers, display.c's display_gpu_in_place: where the EGL
// driver presents the whole screen itself) without a device: Mesa llvmpipe on its surfaceless platform, a pbuffer
// as the window. Unity's calls go through glbars.c's wrappers: four coloured quarters drawn into the window as
// Unity draws them (its viewport and scissor at its frame's size), Unity's reads and blits of the window, another
// framebuffer bound and unbound, then display_present_scaled and the window read back through the driver: each
// quarter in the frame's place, the bars black, and Unity's GL state as it was. One case a process (the frame's
// place is set up once, as in ua_host): test_bars <case>. Built and run by bars_test.sh (aarch64).
#define _GNU_SOURCE
#include "../display.h"
#include "../glbars.h"
#include "../../android/egl_glue.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext;
typedef int32_t EGLint;
#define EGL_NONE 0x3038
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES3_BIT 0x0040
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define GL_FRAMEBUFFER 0x8D40
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA8 0x8058
#define GL_SCISSOR_TEST 0x0C11
#define GL_SCISSOR_BOX 0x0C10
#define GL_VIEWPORT 0x0BA2
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_COLOR_CLEAR_VALUE 0x0C22
#define GL_NEAREST 0x2600
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401

// the driver's functions (what the host's own code calls)
static struct {
    void (*BindFramebuffer)(unsigned, unsigned), (*Enable)(unsigned), (*Disable)(unsigned), (*Scissor)(int, int, int, int);
    void (*ClearColor)(float, float, float, float), (*Clear)(unsigned), (*Viewport)(int, int, int, int);
    void (*ReadPixels)(int, int, int, int, unsigned, unsigned, void *), (*GetIntegerv)(unsigned, int *);
    void (*GetFloatv)(unsigned, float *), (*Finish)(void);
    void (*GenTextures)(int, unsigned *), (*BindTexture)(unsigned, unsigned), (*TexStorage2D)(unsigned, int, unsigned, int, int);
    void (*GenFramebuffers)(int, unsigned *), (*FramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
    unsigned char (*IsEnabled)(unsigned);
} gl;
// Unity's: glbars.c's wrappers
static struct {
    void (*BindFramebuffer)(unsigned, unsigned), (*Viewport)(int, int, int, int), (*Scissor)(int, int, int, int);
    void (*GetIntegerv)(unsigned, int *), (*ReadPixels)(int, int, int, int, unsigned, unsigned, void *);
    void (*CopyTexSubImage2D)(unsigned, int, int, int, int, int, int, int);
    void (*BlitFramebuffer)(int, int, int, int, int, int, int, int, unsigned, unsigned);
} u;

enum { RED, GREEN, BLUE, WHITE, BLACK };
static const unsigned char rgb[5][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 }, { 0, 0, 0 } };

static void *wrapper(const so_shim *t, const char *name)
{
    for (; t && t->name; t++) if (!strcmp(t->name, name)) return t->fn;
    return NULL;
}

static int same(const int *a, int x, int y, int w, int h)
{
    int ok = a[0] == x && a[1] == y && a[2] == w && a[3] == h;
    if (!ok) fprintf(stderr, "  %d %d %d %d, want %d %d %d %d\n", a[0], a[1], a[2], a[3], x, y, w, h);
    return ok;
}

// (rgba: what was read)
static int is(const unsigned char *p, int want)
{
    int ok = p[0] == rgb[want][0] && p[1] == rgb[want][1] && p[2] == rgb[want][2];
    if (!ok) fprintf(stderr, "  read %d %d %d, want %d %d %d\n", p[0], p[1], p[2], rgb[want][0], rgb[want][1], rgb[want][2]);
    return ok;
}

// the window's pixel, through the driver (the host's view: the frame where it lands)
static int window_is(int x, int y, int want)
{
    unsigned char p[4];
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    gl.ReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    if (!is(p, want)) { fprintf(stderr, "  at window (%d,%d)\n", x, y); return 0; }
    return 1;
}

// as Unity: what it reads at (x, y) of the framebuffer bound for reading
static int unity_reads(int x, int y, int want)
{
    unsigned char p[4];
    u.ReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    if (!is(p, want)) { fprintf(stderr, "  Unity's read at (%d,%d)\n", x, y); return 0; }
    return 1;
}

// as Unity: its frame (rw x rh, GL's rows) into the framebuffer bound: bottom left red, bottom right green, top
// left blue, top right white (scissored clears: the scissor box is Unity's)
static void draw_frame(int rw, int rh)
{
    u.Viewport(0, 0, rw, rh);
    gl.Enable(GL_SCISSOR_TEST);
    static const int q[4][3] = { { 0, 0, RED }, { 1, 0, GREEN }, { 0, 1, BLUE }, { 1, 1, WHITE } };
    for (int i = 0; i < 4; i++) {
        u.Scissor(q[i][0] * rw / 2, q[i][1] * rh / 2, rw / 2, rh / 2);
        const unsigned char *c = rgb[q[i][2]];
        gl.ClearColor(c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, 1);
        gl.Clear(GL_COLOR_BUFFER_BIT);
    }
}

static void window(int dw, int dh)
{
    EGLDisplay (*GetDisplay)(void *) = egl_glue_real("eglGetDisplay");
    int (*Initialize)(EGLDisplay, EGLint *, EGLint *) = egl_glue_real("eglInitialize");
    int (*ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) = egl_glue_real("eglChooseConfig");
    EGLSurface (*CreatePbuffer)(EGLDisplay, EGLConfig, const EGLint *) = egl_glue_real("eglCreatePbufferSurface");
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) = egl_glue_real("eglCreateContext");
    int (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = egl_glue_real("eglMakeCurrent");
    EGLDisplay d = GetDisplay(NULL);
    Initialize(d, NULL, NULL);
    static const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                                 EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig cfg;
    EGLint n = 0;
    CHECK(ChooseConfig(d, ca, &cfg, 1, &n) && n == 1);
    EGLint pa[] = { EGL_WIDTH, dw, EGL_HEIGHT, dh, EGL_NONE };
    static const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLSurface s = CreatePbuffer(d, cfg, pa);
    EGLContext c = CreateContext(d, cfg, NULL, xa);
    CHECK(s && c && MakeCurrent(d, s, s, c));
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);      // the window starts grey: the bars must be drawn black
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(0.5f, 0.5f, 0.5f, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
}

// a rw x rh frame with bars on a dw x dh window, at (fx, fy) of it (GL's corner)
static void in_place(int rw, int rh, int dw, int dh, int fx, int fy)
{
    fprintf(stderr, "== %dx%d frame in place on a %dx%d window\n", rw, rh, dw, dh);
    window(dw, dh);
    display_gpu_scale(rw, rh, dw, dh);          // (as on_whole_screen: Unity's size, the whole screen)
    CHECK(display_gpu_in_place() == 1);
    int v[4];
    u.BindFramebuffer(GL_FRAMEBUFFER, 0);
    draw_frame(rw, rh);
    gl.GetIntegerv(GL_VIEWPORT, v);             // the driver's: in the frame's place
    CHECK(same(v, fx, fy, rw, rh));
    u.GetIntegerv(GL_VIEWPORT, v);              // Unity's own
    CHECK(same(v, 0, 0, rw, rh));
    u.GetIntegerv(GL_SCISSOR_BOX, v);
    CHECK(same(v, rw / 2, rh / 2, rw / 2, rh / 2));

    // another framebuffer bound: the viewport and scissor box where Unity put them, nothing moved
    unsigned tex, fbo;
    gl.GenTextures(1, &tex);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, rw, rh);
    gl.GenFramebuffers(1, &fbo);
    u.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    gl.GetIntegerv(GL_VIEWPORT, v);
    CHECK(same(v, 0, 0, rw, rh));
    gl.GetIntegerv(GL_SCISSOR_BOX, v);
    CHECK(same(v, rw / 2, rh / 2, rw / 2, rh / 2));
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);

    // Unity's blit of the window into it, in its own coordinates
    u.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    u.BlitFramebuffer(0, 0, rw, rh, 0, 0, rw, rh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    u.BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    CHECK(unity_reads(2, 2, RED));
    CHECK(unity_reads(rw - 3, rh - 3, WHITE));
    // Unity's reads of the window, in its own coordinates
    u.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    CHECK(unity_reads(2, 2, RED));
    CHECK(unity_reads(rw - 3, 2, GREEN));
    CHECK(unity_reads(2, rh - 3, BLUE));
    CHECK(unity_reads(rw - 3, rh - 3, WHITE));
    // a copy of the window's top right quarter into the texture's corner
    u.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, rw / 2, rh / 2, rw / 2, rh / 2);
    u.BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    CHECK(unity_reads(2, 2, WHITE));
    // Unity's blit into the window from the texture, in its own coordinates: the texture's green quarter onto the top left
    u.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    u.BlitFramebuffer(rw / 2, 0, rw, rh / 2, 0, rh / 2, rw / 2, rh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl.GetIntegerv(GL_VIEWPORT, v);             // the window bound for drawing again: moved again
    CHECK(same(v, fx, fy, rw, rh));

    // Unity's state at its swap: the window bound, a scissor, its viewport and clear colour
    u.BindFramebuffer(GL_FRAMEBUFFER, 0);
    u.Scissor(1, 2, 3, 4);
    gl.Enable(GL_SCISSOR_TEST);
    u.Viewport(5, 6, 7, 8);
    gl.ClearColor(0.25f, 0.5f, 0.75f, 1);
    display_present_scaled();
    int fb = -1;
    float cc[4];
    gl.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
    CHECK(fb == 0);
    gl.GetIntegerv(GL_SCISSOR_BOX, v);
    CHECK(same(v, 1 + fx, 2 + fy, 3, 4));
    u.GetIntegerv(GL_SCISSOR_BOX, v);
    CHECK(same(v, 1, 2, 3, 4));
    gl.GetIntegerv(GL_VIEWPORT, v);
    CHECK(same(v, 5 + fx, 6 + fy, 7, 8));
    gl.GetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    CHECK(cc[0] == 0.25f && cc[1] == 0.5f && cc[2] == 0.75f);
    CHECK(gl.IsEnabled(GL_SCISSOR_TEST));
    gl.Disable(GL_SCISSOR_TEST);
    gl.Finish();

    // the window: the frame in its place, the bars black
    CHECK(window_is(fx + 2, fy + 2, RED));
    CHECK(window_is(fx + rw - 3, fy + 2, GREEN));
    CHECK(window_is(fx + 2, fy + rh - 3, GREEN));                   // (Unity's blit)
    CHECK(window_is(fx + rw - 3, fy + rh - 3, WHITE));
    if (fy > 0) {
        CHECK(window_is(dw / 2, fy / 2, BLACK));
        CHECK(window_is(dw / 2, dh - 1 - fy / 2, BLACK));
    }
    if (fx > 0) {
        CHECK(window_is(fx / 2, dh / 2, BLACK));
        CHECK(window_is(dw - 1 - fx / 2, dh / 2, BLACK));
    }
    int x = -1, y = -1, w = -1, h = -1;
    display_frame_rect(&x, &y, &w, &h);         // (screenshots, the on-screen keyboard, the cursor)
    CHECK(x == fx && y == fy && w == rw && h == rh);
}

int main(int argc, char **argv)
{
    int k = argc > 1 ? atoi(argv[1]) : 0;
    void *h = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
    if (!h) { fprintf(stderr, "no libGLESv2\n"); return 1; }
#define L(f) *(void **)&gl.f = dlsym(h, "gl" #f)
    L(BindFramebuffer); L(Enable); L(Disable); L(Scissor); L(ClearColor); L(Clear); L(Viewport); L(ReadPixels);
    L(GetIntegerv); L(GetFloatv); L(Finish); L(IsEnabled); L(GenTextures); L(BindTexture); L(TexStorage2D);
    L(GenFramebuffers); L(FramebufferTexture2D);
#undef L
    const so_shim *t = glbars_table(NULL, 1);
#define W(f) *(void **)&u.f = wrapper(t, "gl" #f)
    W(BindFramebuffer); W(Viewport); W(Scissor); W(GetIntegerv); W(ReadPixels); W(CopyTexSubImage2D); W(BlitFramebuffer);
#undef W
    CHECK(u.BindFramebuffer && u.Viewport && u.Scissor && u.GetIntegerv && u.ReadPixels && u.CopyTexSubImage2D && u.BlitFramebuffer);
    CHECK(glbars_table(NULL, 0)[0].name == NULL);   // (not wanted: no wrappers)
    t = glbars_table(NULL, 1);                      // (in again)
    setenv("UA_ASPECT", "16:9", 1);

    if (k == 0) {                               // where it stays off: the wrappers pass every call through
        window(64, 48);
        display_gpu_scale(32, 18, 64, 48);      // a render size: scaled up by the GPU scaler
        CHECK(display_gpu_in_place() == 0);
        display_gpu_scale(64, 48, 64, 48);      // the panel's aspect: no bars
        CHECK(display_gpu_in_place() == 0);
        setenv("UA_ASPECT_COPY", "1", 1);       // the copy chosen
        display_gpu_scale(64, 36, 64, 48);
        CHECK(display_gpu_in_place() == 0);
        CHECK(glbars_wanted() == 0);
        unsetenv("UA_ASPECT_COPY");
        setenv("UA_DISPLAY", "fbdev", 1);       // (the fbdev path)
        CHECK(glbars_wanted() == 1);
        setenv("UA_GL_REC", "thread", 1);       // Unity's context moved between threads: the copy
        CHECK(glbars_wanted() == 0);
        unsetenv("UA_GL_REC");
        unsetenv("UA_DISPLAY");
        int v[4];
        u.BindFramebuffer(GL_FRAMEBUFFER, 0);
        u.Viewport(1, 2, 3, 4);
        gl.GetIntegerv(GL_VIEWPORT, v);
        CHECK(same(v, 1, 2, 3, 4));
        u.GetIntegerv(GL_VIEWPORT, v);
        CHECK(same(v, 1, 2, 3, 4));
    }
    if (k == 1) in_place(64, 36, 64, 48, 0, 6);    // 16:9 on a 4:3 panel (the Brick's 1024x576 on 1024x768): bars above and below
    if (k == 2) {                                  // 4:3 on a 16:9 panel: bars at the sides
        setenv("UA_ASPECT", "4:3", 1);
        in_place(48, 36, 64, 36, 8, 0);
    }
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
