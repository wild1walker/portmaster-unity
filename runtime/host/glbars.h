// UA_ASPECT's bars where the EGL driver presents the whole screen itself: Unity's frame drawn in its place, see glbars.c
#ifndef GLBARS_H
#define GLBARS_H
#include "../loader/so_loader.h"
// The GL wrappers when wanted (glbars_wanted), else an empty table; next(name): the next layer's function.
// They pass every call through until glbars_start.
const so_shim *glbars_table(void *(*next)(const char *name), int wanted);
// UA_ASPECT set, UA_ASPECT_COPY not, on the fbdev path (display_sdl_possible), not UA_GL_REC=thread: asked before the GL chain is built
int glbars_wanted(void);
// From here on Unity's frame goes to (x, y) of the window (GL's corner, bottom left): 0 when on (the wrappers are in)
int glbars_start(int x, int y);
#endif
