// Unity's display: the EGL window it draws into, picked before up_start (UA_DISPLAY, display.c).
//   fbdev  Mali's fbdev EGL: egl_glue hands Unity's ANativeWindow to the driver as its fbdev_window
//          (Knulli on the Allwinner H700 and other fbdev-flavor Mali blobs); fbdev.c sets up the
//          framebuffer's buffers and makes the driver's flips.
//   sdl    an SDL2 window and the EGL display, config and surface SDL created for it
//          (display_sdl.c): Wayland, KMSDRM, X11, ... with Mesa or vendor GLES drivers.
//   auto   (default) fbdev when the framebuffer exists and libEGL is an fbdev-only one (no
//          window-system platform among its client extensions), else sdl; sdl failing -> fbdev.
// UA_EGL_PBUFFER=1 (tests on Mesa's surfaceless platform) always takes the fbdev code path.
#pragma once
#include <stddef.h>
#include "../android/egl_glue.h"

// Opens the display and sets the ANativeWindow size (before up_start reads it). 0 on success,
// -1 if the requested display cannot be opened (the host should stop).
int display_init(const char *title);
const char *display_backend(void);          // "fbdev" or "sdl"
// EGL wrappers to register (so_add_shims) after the host's GL hooks and before egl_shims[];
// NULL for fbdev.
const so_shim *display_egl_shims(void);
int display_refresh_rate(void);             // the display's refresh rate in Hz, 0 if unknown
int display_quit_requested(void);           // the window was closed (SDL_QUIT)
// What UA_DISPLAY=auto picks ("fbdev" or "sdl") and why. Only looks at files and libEGL's
// client extension string.
const char *display_auto_choice(char *why, size_t n);
// Before anything opens libEGL: on the SDL path the whole process takes SDL's (SDL_VIDEO_EGL_DRIVER; egl_open.h).
// The library ANDROID_SHIM_LIBEGL then names, for the loader's map of Unity's own imports; NULL: the default.
const char *display_choose_egl(void);
int display_sdl_possible(void);   // UA_DISPLAY / auto would take the SDL path (where a present thread can start)

// SDL2 backend (display_sdl.c): window + EGL objects for egl_glue; 0 on success, -1 with SDL's
// video subsystem shut down again.
int display_sdl_open(const char *title, egl_host_display *out, int *width, int *height, int *refresh);
int display_sdl_quit_requested(void);
void *display_sdl_window(void);             // the SDL_Window, NULL if none
// The GPU scaler (UA_RENDER_SIZE / UA_RENDER_SCALE where no display engine scales: SDL windows, and
// framebuffers other than Allwinner's): Unity is told rw x rh and draws its frame in the lower left
// of the dw x dh surface; display_present_scaled (render thread, right before the swap, after the
// screenshots, the on-screen keyboard and the cursor, which are at the frame's size) scales it up over
// the whole surface. Nothing runs unless display_gpu_scale was called.
void display_gpu_scale(int rw, int rh, int dw, int dh);
// Where the frame is on the surface when Unity draws it in place between UA_ASPECT's bars (display_gpu_in_place), for
// what reads or draws on it before display_present_scaled (screenshots); else unchanged.
void display_frame_rect(int *x, int *y, int *w, int *h);
// After display_gpu_scale: UA_ASPECT is placed by the surface itself (fbdev_bars_height): no copy, only the bar cleared.
void display_gpu_spanned(void);
// After display_gpu_scale: UA_ASPECT's bars around a frame of its own size (no render size): Unity draws it in its
// place on the window (glbars.c's wrappers, glbars_start), display_present_scaled clears only the bars. 1 when on
// (not with UA_ASPECT_COPY, a render size, a turned panel or the pans' layout).
int display_gpu_in_place(void);
void display_present_scaled(void);
// After display_gpu_scale: the panel is turned deg degrees (fbdev.c's UA_ROTATE): Unity draws into a
// frame of the host's (glpresent_start_sync) that display_present_rotated (render thread, at the
// swap, after the host's own drawing into the frame) draws turned over the window.
void display_gpu_rotate(int deg);
void display_present_rotated(void);
