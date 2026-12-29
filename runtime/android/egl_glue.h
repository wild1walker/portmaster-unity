// EGL glue: wrapped EGL entry points for Unity (see egl_glue.c).
#ifndef EGL_GLUE_H
#define EGL_GLUE_H
#include "android_shims.h"

#ifdef __cplusplus
extern "C" {
#endif

// eglCreateWindowSurface, eglChooseConfig, eglGetConfigAttrib, eglCreateContext, eglSwapBuffers,
// eglGetProcAddress. Register before the host libEGL so these win; other egl* names (eglSurfaceAttrib
// among them) resolve to the real libEGL. The real libEGL is dlopen'ed from env ANDROID_SHIM_LIBEGL,
// else libEGL.so.1 / libEGL.so. eglGetProcAddress answers NULL for Android's frame-timing functions
// (eglPresentationTimeANDROID, eglGetFrameTimestampsANDROID, ...), which turns Swappy off.
extern so_shim egl_shims[];

// A symbol of the real libEGL (dlsym, then its eglGetProcAddress), for the loader's passthrough.
void *egl_glue_real(const char *name);

// Called on Unity's render thread right before each real eglSwapBuffers (NULL to remove).
void egl_glue_set_swap_hook(void (*hook)(void *ctx), void *ctx);
// Takes Unity's whole swap (the hooks and the real swap: swap(dpy, surface)) to another thread:
// nonzero when it did (Unity is told the swap went through), 0 to have it made here as before
// (NULL to remove). glrec.c's UA_GL_REC=thread.
// (EGLBoolean (*)(EGLDisplay, EGLSurface): this header is included where EGL's is not)
typedef unsigned (*egl_glue_swap_fn)(void *dpy, void *surface);
void egl_glue_set_swap_offload(int (*offload)(egl_glue_swap_fn swap, void *dpy, void *surface));
// Called on Unity's render thread right after each real eglSwapBuffers returned, with its result
// (NULL to remove).
void egl_glue_set_swap_done_hook(void (*hook)(void *ctx, int ok), void *ctx);
// Called on the calling thread after each eglMakeCurrent that succeeded (not with a host display):
// the context made current (NULL: released) and whether it draws into Unity's window surface (NULL
// to remove).
void egl_glue_set_current_hook(void (*hook)(void *ctx, int window));
// Called right before the driver creates a window surface for Unity's window (not with a host
// display, nor for UA_EGL_PBUFFER's pbuffer unless a present function is set; NULL to remove).
void egl_glue_set_window_hook(void (*hook)(void));
// UA_EGL_PBUFFER with the host showing the frames (UA_GL_DRIVER=mesa: Mesa's surfaceless EGL has no
// window surfaces; runtime/host/gldriver.c): Unity's window is a pbuffer of width x height (0: the
// window's size), its swaps call present(display, surface) instead of the real eglSwapBuffers, with
// the swap hooks around it as before (nonzero: shown). NULL to remove.
void egl_glue_set_present(int (*present)(void *dpy, void *surface), int width, int height);

// Single-sampled window configs (0, the default: the driver's list as it is). With it on,
// eglChooseConfig returns only the driver's single-sampled configs (requests for EGL_SAMPLES or
// EGL_SAMPLE_BUFFERS ask for none). Unity 2017.1 - 2017.3 with MSAA pick a multisampled config from
// a request without samples, which they never render MSAA into (runtime/host/msaafix.c). Set before
// Unity's first EGL call; the host display's config (egl_host_shims) is not affected.
void egl_glue_set_single_sample_window(int on);

// ---- host display ------------------------------------------------------------------------------
// A window whose EGL display, config and window surface the host created itself (SDL2:
// runtime/host/display_sdl.c), with the window system's own present path. With one set and
// egl_host_shims[] registered before egl_shims[], Unity's EGL calls are mapped onto it:
//   eglGetDisplay -> the host display; eglInitialize reports its version; eglTerminate keeps it
//   eglChooseConfig -> the host config only (Unity matches it like any other; contexts and the
//                      surface must share one config)
//   eglCreateWindowSurface -> a fixed handle standing for the host surface (the window system may
//                      replace the real one: SDL's KMSDRM driver does after fullscreen and VT
//                      switches); eglDestroySurface of it is a no-op
//   eglGetCurrentSurface / eglQuerySurface -> that handle / the real surface the host has current
//   eglCreateContext -> a new context with the host config (Unity's share context passed on)
//   eglMakeCurrent (host surface) -> make_current; other surfaces or a release -> the real call
//   eglSwapBuffers (host surface) -> swap hook, then swap; eglSwapInterval -> swap_interval
//   eglSurfaceAttrib (host surface, Unity 2020.3+) -> the real surface; set again on a surface the
//                      window system puts in its place
// Display, config and contexts are the real EGL objects, so eglGetCurrentContext,
// eglGetConfigAttrib and eglGetError go to the real libEGL unchanged.
typedef struct egl_host_display {
    // EGLDisplay, EGLConfig, and the EGLSurface the host created (until a thread makes it current
    // through make_current, eglQuerySurface of Unity's handle reads this one)
    void *display, *config, *surface;
    // Make `context` current with the host surface on the calling thread; NULL: release whatever
    // the host made current on this thread. 0 on success.
    int (*make_current)(void *user, void *context);
    // Present the host surface; the calling thread has made it current through make_current.
    // 0 on success, nonzero if this thread has no current host surface (the real
    // eglSwapBuffers is called instead).
    int (*swap)(void *user);
    int (*swap_interval)(void *user, int interval);   // 0 on success
    void *user;
    // the size eglQuerySurface reports for the host surface (0: the surface's own): Unity draws a
    // frame this size into the lower left of the surface, which the host scales up before the swap
    int width, height;
} egl_host_display;

// Set before Unity's first EGL call (NULL: none, the default; Mali fbdev / UA_EGL_PBUFFER path).
void egl_glue_set_host_display(const egl_host_display *d);

// For a host thread that takes Unity's context over with the host surface (glrec.c's GL thread, which makes
// Unity's swaps), so that the window system knows which thread has its window: SDL_GL_SwapWindow does nothing
// on a thread that did not make the window current through SDL, and without it KMSDRM never flips a page.
// Whether the calling thread has the host surface current through make_current (0 too: no host display).
int egl_glue_host_current(void);
// make_current(context) on the calling thread, what this file keeps per thread with it; NULL: release. 0 on success.
int egl_glue_host_make_current(void *context);

// The size eglQuerySurface reports for the window surface (the fbdev path's GPU scaler: Unity draws
// a frame that size in the lower left of the panel-sized surface); 0: the surface's own.
void egl_glue_set_report_size(int width, int height);

// Called (on the thread creating it) when the window surface is the driver's whole screen instead of
// the host's fbdev window (PowerVR's native window 0).
void egl_glue_set_whole_screen_hook(void (*hook)(void));
// The wrappers above (and eglGetProcAddress returning them). Register them with so_add_shims
// before egl_shims[], only when a host display is set.
extern so_shim egl_host_shims[];

#ifdef __cplusplus
}
#endif
#endif
