// The one libEGL of the process: every part of the host that opens libEGL opens it here. Two of them in one
// process do not know each other's displays: on a firmware whose SDL_VIDEO_EGL_DRIVER names the vendor's driver
// while libEGL.so.1 is glvnd's (dArkOS: Mesa behind it), Unity's calls that went to the second one got
// EGL_BAD_DISPLAY, then a crash in the driver.
//   ANDROID_SHIM_LIBEGL  the library (a name or path as dlopen takes it); display_choose_egl (host/display.c) sets it
//                        to SDL's own (SDL_VIDEO_EGL_DRIVER) on the SDL path, before anything opens libEGL
//   else                 libEGL.so.1, then libEGL.so
#ifndef EGL_OPEN_H
#define EGL_OPEN_H
#include <dlfcn.h>
#include <stdlib.h>

static inline void *egl_open_first(const char *first, int flags, const char **name)
{
    const char *names[] = { first, "libEGL.so.1", "libEGL.so" };
    for (int i = 0; i < 3; i++) {
        void *h = names[i] && *names[i] ? dlopen(names[i], flags) : NULL;
        if (h) { if (name) *name = names[i]; return h; }
    }
    return NULL;
}
static inline void *egl_open(void) { return egl_open_first(getenv("ANDROID_SHIM_LIBEGL"), RTLD_NOW | RTLD_GLOBAL, NULL); }
#endif
