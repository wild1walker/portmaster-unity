// UA_ASPECT's bars where the EGL driver presents the whole screen itself (fbdev.c's fbdev_driver_presents:
// PowerVR's fbdev EGL, the TrimUI Brick on muOS): Unity's frame drawn straight into its place on the window.
//
// There the host's buffer layout for the bars (fbdev.c: the bar above plus the picture, the driver told that
// height) never applies, since the driver pans to its own buffers, and the GPU scaler (display.c) copied every
// frame out of the window and back into the middle of it: two copies a frame. On the Brick (PowerVR GE8300,
// 1024x768, a 2017.4 game at 1024x576 walking through its first level) that was 33 - 38 fps, against 56 - 60 with
// no bars at the same render size (stretched by the display engine), and about 42 with one copy (the frame drawn
// from a texture of the host's onto the window). Drawn in place: 55 - 60.
//
// With it on (glbars_start, from display.c when the frame is not scaled), Unity is told the frame's size (egl_glue's
// report size) and draws into the window as before, but while the window (framebuffer 0) is bound for drawing its
// viewport and scissor box are moved to the frame's place (x, y). What it reads of the window (glReadPixels,
// glCopyTexImage2D, glCopyTexSubImage2D, glBlitFramebuffer's source) and its rectangles on the window
// (glBlitFramebuffer's destination, glInvalidateSubFramebuffer) are moved the same way, and glGetIntegerv answers
// its own viewport and scissor box. The viewport and scissor box belong to the context, not to a framebuffer:
// binding the window or another framebuffer moves them along. display.c clears the bars black right before each
// swap, in the frame's own pass (display_gpu_in_place). What the host draws at the swap (screenshots, the
// on-screen keyboard, the cursor) places itself with display_frame_rect, as after the GPU scaler.
//
// Not moved: gl_FragCoord in Unity's shaders (one that turns it into a position on the screen is y lines off;
// Unity's own screen positions come from the clip space). Followed per thread: each of Unity's contexts is
// current on one thread. Not with glrec.c's UA_GL_REC=thread, which moves Unity's context between threads: the
// frame is copied there, as before.
#include "glbars.h"
#include "display.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned GLenum; typedef unsigned GLuint; typedef int GLint; typedef int GLsizei; typedef unsigned GLbitfield;

#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_VIEWPORT 0x0BA2
#define GL_SCISSOR_BOX 0x0C10

static so_shim g_shims[12];
static int g_wrapped;                           // the wrappers are in
static int g_on;                                // glbars_start: Unity's frame goes to (g_x, g_y)
static int g_x, g_y;

static void (*r_BindFramebuffer)(GLenum, GLuint), (*r_Viewport)(GLint, GLint, GLsizei, GLsizei);
static void (*r_Scissor)(GLint, GLint, GLsizei, GLsizei), (*r_GetIntegerv)(GLenum, GLint *);
static void (*r_ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (*r_CopyTexImage2D)(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint);
static void (*r_CopyTexSubImage2D)(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
static void (*r_BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static void (*r_InvalidateSubFramebuffer)(GLenum, GLsizei, const GLenum *, GLint, GLint, GLsizei, GLsizei);

// this thread's framebuffers (0: the window), and Unity's viewport and scissor box as it set them
static __thread GLuint t_draw, t_read;
static __thread GLint t_vp[4], t_sc[4];
static __thread char t_vp_set, t_sc_set;

static int on(void) { return __atomic_load_n(&g_on, __ATOMIC_ACQUIRE); }
static int to_window(void) { return on() && !t_draw; }
static int from_window(void) { return on() && !t_read; }

static void w_Viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    t_vp[0] = x; t_vp[1] = y; t_vp[2] = w; t_vp[3] = h; t_vp_set = 1;
    if (to_window()) { x += g_x; y += g_y; }
    r_Viewport(x, y, w, h);
}

static void w_Scissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    t_sc[0] = x; t_sc[1] = y; t_sc[2] = w; t_sc[3] = h; t_sc_set = 1;
    if (to_window()) { x += g_x; y += g_y; }
    r_Scissor(x, y, w, h);
}

static void w_BindFramebuffer(GLenum target, GLuint fb)
{
    int was = to_window();
    r_BindFramebuffer(target, fb);
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) t_draw = fb;
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) t_read = fb;
    int now = to_window();
    if (now == was) return;
    int dx = now ? g_x : 0, dy = now ? g_y : 0;   // (the context's: moved along with the window)
    if (t_vp_set) r_Viewport(t_vp[0] + dx, t_vp[1] + dy, t_vp[2], t_vp[3]);
    if (t_sc_set) r_Scissor(t_sc[0] + dx, t_sc[1] + dy, t_sc[2], t_sc[3]);
}

static void w_GetIntegerv(GLenum pname, GLint *v)
{
    r_GetIntegerv(pname, v);
    if (!on() || !v) return;
    if (pname == GL_VIEWPORT && t_vp_set) memcpy(v, t_vp, sizeof t_vp);
    else if (pname == GL_SCISSOR_BOX && t_sc_set) memcpy(v, t_sc, sizeof t_sc);
}

static void w_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *data)
{
    if (from_window()) { x += g_x; y += g_y; }
    r_ReadPixels(x, y, w, h, format, type, data);
}

static void w_CopyTexImage2D(GLenum target, GLint level, GLenum ifmt, GLint x, GLint y, GLsizei w, GLsizei h, GLint border)
{
    if (from_window()) { x += g_x; y += g_y; }
    r_CopyTexImage2D(target, level, ifmt, x, y, w, h, border);
}

static void w_CopyTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (from_window()) { x += g_x; y += g_y; }
    r_CopyTexSubImage2D(target, level, xo, yo, x, y, w, h);
}

static void w_BlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                              GLbitfield mask, GLenum filter)
{
    if (from_window()) { sx0 += g_x; sx1 += g_x; sy0 += g_y; sy1 += g_y; }
    if (to_window()) { dx0 += g_x; dx1 += g_x; dy0 += g_y; dy1 += g_y; }
    r_BlitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
}

static void w_InvalidateSubFramebuffer(GLenum target, GLsizei n, const GLenum *att, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (target == GL_READ_FRAMEBUFFER ? from_window() : to_window()) { x += g_x; y += g_y; }
    r_InvalidateSubFramebuffer(target, n, att, x, y, w, h);
}

static void *gl_driver(const char *name)
{
    static void *h;
    if (!h) h = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
    if (!h) h = dlopen("libGLESv2.so", RTLD_NOW | RTLD_GLOBAL);
    return h ? dlsym(h, name) : NULL;
}

int glbars_wanted(void)
{
    const char *a = getenv("UA_ASPECT"), *c = getenv("UA_ASPECT_COPY"), *r = getenv("UA_GL_REC");
    if (!a || !*a || (c && *c) || display_sdl_possible()) return 0;
    if (r && !strcmp(r, "thread")) {           // (auto: a GL thread only beside the SDL path's present thread)
        fprintf(stderr, "[bars] UA_GL_REC=thread moves Unity's context between threads: UA_ASPECT's frame is copied into its place\n");
        return 0;
    }
    return 1;
}

const so_shim *glbars_table(void *(*next)(const char *name), int wanted)
{
    memset(g_shims, 0, sizeof g_shims);
    g_wrapped = 0;
    if (!wanted) return g_shims;
#define N(f) do { void *p = next ? next("gl" #f) : NULL; *(void **)&r_##f = p ? p : gl_driver("gl" #f); } while (0)
    N(BindFramebuffer); N(Viewport); N(Scissor); N(GetIntegerv); N(ReadPixels); N(CopyTexImage2D); N(CopyTexSubImage2D);
    N(BlitFramebuffer); N(InvalidateSubFramebuffer);
#undef N
    if (!r_BindFramebuffer || !r_Viewport || !r_Scissor || !r_GetIntegerv || !r_ReadPixels || !r_CopyTexImage2D ||
        !r_CopyTexSubImage2D || !r_BlitFramebuffer || !r_InvalidateSubFramebuffer) {
        fprintf(stderr, "[bars] GLES 3 functions missing: UA_ASPECT's frame is copied into its place\n");
        return g_shims;
    }
    int k = 0;
#define W(f) g_shims[k++] = (so_shim){ "gl" #f, (void *)w_##f }
    W(BindFramebuffer); W(Viewport); W(Scissor); W(GetIntegerv); W(ReadPixels); W(CopyTexImage2D); W(CopyTexSubImage2D);
    W(BlitFramebuffer); W(InvalidateSubFramebuffer);
#undef W
    g_wrapped = 1;
    return g_shims;
}

int glbars_start(int x, int y)
{
    if (!g_wrapped) return -1;
    g_x = x;
    g_y = y;
    __atomic_store_n(&g_on, 1, __ATOMIC_RELEASE);
    return 0;
}
