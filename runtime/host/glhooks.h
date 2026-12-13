// GL/EGL hooks of the host (glhooks.c): shader dump/override, compute work group limits, swap interval.
#ifndef GLHOOKS_H
#define GLHOOKS_H
#include "../loader/so_loader.h"
const so_shim *glhooks_table(void);   // register with so_add_shims() before the EGL glue
void glhooks_first_frame(void);       // from the swap hook, once a context is current
void glhooks_set_cache_dir(const char *cache_dir);   // UA_GL_PROGCACHE's folder (<data>/cache): before glhooks_table()
void glhooks_set_compute_group(int n);  // android_package.json's compute_group (UA_COMPUTE_GROUP wins): before glhooks_table()
void glhooks_progcache_flush(int ms);                // UA_GL_PROGCACHE: the writer thread's queue written out (at most ms)
void glhooks_progcache_report(const char *when);     // UA_GL_PROGCACHE's counts, logged
void glhooks_texgrad_report(const char *when);       // UA_GL_TEXGRAD's counts, logged (gltexgrad.c)
// shader compiles, program links and binary loads so far, and their milliseconds (the hitch causes, frames.c)
void glhooks_prog_stats(unsigned long *calls, double *ms);
#endif
