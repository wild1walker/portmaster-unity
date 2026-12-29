// Unity's frames shown by a present thread of the host's (UA_PRESENT_THREAD), see glpresent.c
#ifndef GLPRESENT_H
#define GLPRESENT_H
#include "../loader/so_loader.h"
// The GL wrappers when UA_PRESENT_THREAD=1 or sync (a turned panel may need glpresent_start_sync),
// else an empty table; next(name): the next layer's function.
const so_shim *glpresent_table(void *(*next)(const char *name), int sync);
int glpresent_wanted(void);
int glpresent_wrapped(void);                    // GL wrappers installed (UA_PRESENT_THREAD or UA_DISPLAY_SRGB fallback)
int glpresent_full(void);                       // UA_PRESENT_THREAD=full: also at the window's own size
// The window's side, from the display backend (display_sdl.c): a context that shares Unity's, made
// current with the window on the present thread, its swap and swap interval there.
typedef struct glpresent_window {
    void *(*create_context)(void *user, void *share);
    int (*make_current)(void *user, void *ctx);
    void (*swap)(void *user);
    void (*swap_interval)(void *user, int interval);
    void *user;
} glpresent_window;
void glpresent_set_srgb(int fbo, int encode);   // fbo: GL_SRGB8_ALPHA8 FB0; encode: linear->sRGB OETF onto linear window
void glpresent_start(int rw, int rh, int dw, int dh, const glpresent_window *w);   // on from here
int glpresent_active(void);
// No thread (fbdev.c's UA_ROTATE): Unity's framebuffer 0 is one rw x rh frame of the host's on the thread
// whose context is made current with the window (glpresent_made_current); display.c draws it onto the
// window. 0 when on (the wrappers are in and no present thread runs).
int glpresent_start_sync(int rw, int rh);
unsigned glpresent_fb0_texture(void);           // the colour texture of this thread's framebuffer 0 (0: off)
void glpresent_made_current(void *ctx);         // Unity's context current (surfaceless) on this thread; NULL: released
int glpresent_swap(void);                       // Unity's swap on this thread: 0 handed on
void glpresent_swap_interval(int interval);
long glpresent_frames(void);
// What the host's own drawing and reading at the swap (screenshots, the on-screen keyboard, the cursor)
// binds for "framebuffer 0" on this thread: the frame Unity just drew (0 when off).
unsigned glpresent_fb0(void);
// Unity's context moved to another thread (glrec.c's UA_GL_REC=thread): what this thread knew of it,
// taken before it lets the context go and given to the thread that makes it current next.
typedef struct { void *ring; int draw0, read0; } glpresent_tstate;
void glpresent_tstate_take(glpresent_tstate *s);
void glpresent_tstate_give(const glpresent_tstate *s);
void glpresent_shot(const char *path);          // the next frame the window shows written there (PPM)
#endif
