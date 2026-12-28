// Frame statistics and screenshots, from the EGL glue's hook right before each eglSwapBuffers
// (on Unity's render thread, with Unity's context current):
//   UA_FPS=<seconds>  log fps and frame times every <seconds> (0 = off; default 5): average, 99th
//                     percentile and worst frame, frames over 25 ms (late: a missed vsync; UA_FPS_LATE_MS
//                     sets that line, e.g. 33 for a 30 fps budget) and over
//                     50 ms (hitch), Mono GC collections and heap, and on the fbdev path how long
//                     frames took from their swap to their flip (fbdev.c); any frame over 50 ms is
//                     also logged at once with what happened over its last two frames, its causes (unless
//                     UA_HITCH_CAUSES=0): "[hitch] <ms> ms at <s> s (frame <n>); last 2 frames <ms> ms: main <ms> cpu,
//                     render <ms> cpu[, gc <n>][, log <msgs> msgs <KB> KB][, shaders <n> / <ms> ms][, scene load <s> s
//                     before][, disk <MB> MB][, faults <major> major / <minor> minor][, preempted <n>]": UnityMain's
//                     and this (the render) thread's CPU time, Mono's collections (an IL2CPP heap that shrank: gc~),
//                     __android_log messages, shader compiles / program links / binary loads (glhooks.c), the last
//                     SceneManager.LoadScene(Async) (lockstep.c), blocks read from storage and page faults
//                     (getrusage), involuntary context switches. Per frame: a getrusage, two thread CPU clocks and
//                     a few counters
//   UA_PIC=<f>,...    (lockstep.c: the game's clock fixed until those frames are shown) UnityMain's frames <f>
//                     saved as <root>/pic-<f>.ppm, the picture check's fixed-frame shots (pmu test): lockstep.c asks
//                     for the next swap's picture (frames_pic_next) once the frame before it is shown
//   UA_PIC_TEST_PIXEL=<x>x<y>  (or <x>,<y>; a check's aid that CHANGES the picture) one pixel of every presented frame drawn
//                     magenta before the shots are read: the picture check must catch it
//   touch <root>/shot.req   save the next frame as <root>/shot-<n>.ppm (the back buffer being
//                     presented; checked once a second, the request file is removed). Pointer
//                     mode's cursor is drawn after it (UA_POINTER_SHOTS=1: before), so shots show
//                     the game's own picture; an open on-screen keyboard is in them (UA_OSK_SHOTS=0:
//                     not). The frame is read in the swap; the file is written by a thread of its
//                     own ("[frames] screenshot <path>" once it is), so an SD card's slow write is
//                     not a hitch of the game's
//   UA_FRAME_HASH=<file>  (a check, off by default) every presented frame read back as a screenshot is (the
//                     same rectangle, before the keyboard and cursor) and hashed, FNV-1a 64 over its RGBA bytes:
//                     one line "<frame> <hash>" a frame. Two runs of one lockstep record (docs/lockstep.md) then
//                     compare picture by picture (`diff`). UA_FRAME_HASH_FROM=<n>: from presented frame <n> on;
//                     UA_FRAME_HASH_SHOTS=<f>,<f>...: those frames also saved as shot-<n>.ppm. The readback waits
//                     for the GPU: never time a run with it. Needs the frame on this thread (not UA_GL_REC=auto/thread)
#define _GNU_SOURCE
#include "glprobe.h"
#include "glpresent.h"
#include "frames.h"
#include "display.h"
#include "fbdev.h"
#include "glhooks.h"
#include "hitches.h"
#include "prof.h"
#include "gltrace.h"
#include "glopt.h"
#include "glpass.h"
#include "glspec.h"
#include "glrename.h"
#include "glrec.h"
#include "gpuidle.h"
#include "glmemo.h"
#include "glstate.h"
#include "glarena.h"
#include "msaafix.h"
#include "osk.h"
#include "pointer.h"
#include "../android/android_shims.h"
#include "../android/egl_glue.h"
#include "../loader/so_loader.h"
#include "lockstep.h"

#include <dirent.h>
#include <sys/resource.h>
#include <dlfcn.h>
#include <unistd.h>
#include <stdint.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_VIEWPORT 0x0BA2
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define GL_PIXEL_PACK_BUFFER 0x88EB
#define GL_PIXEL_PACK_BUFFER_BINDING 0x88ED
#define GL_PACK_ALIGNMENT 0x0D05

static void (*gl_ReadPixels)(int, int, int, int, unsigned, unsigned, void *);
static void (*gl_GetIntegerv)(unsigned, int *);
static void (*gl_BindFramebuffer)(unsigned, unsigned);
static void (*gl_BindBuffer)(unsigned, unsigned);
static void (*gl_PixelStorei)(unsigned, int);

static char g_root[512];
static double g_interval = 5;
static char g_req[600];
static int g_shot_next;                         // frames_shot_next(): a shot of the next swap's frame
static int g_shot_req;                          // req_poll found shot.req
static void *req_poll(void *arg)
{
    (void)arg;
    for (;;) {
        sleep(1);
        if (access(g_req, F_OK) == 0) { unlink(g_req); __atomic_store_n(&g_shot_req, 1, __ATOMIC_RELEASE); }
    }
    return NULL;
}
void frames_shot_next(void) { __atomic_store_n(&g_shot_next, 1, __ATOMIC_RELEASE); }
static char g_pic_name[48];                     // UA_PIC: the next swap's picture, saved under this name
static int g_pic_pending;
void frames_pic_next(const char *name)
{
    snprintf(g_pic_name, sizeof g_pic_name, "%s", name);
    __atomic_store_n(&g_pic_pending, 1, __ATOMIC_RELEASE);
}
static int g_shots;
static int g_width, g_height;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

typedef struct { char path[600]; size_t len; unsigned char data[]; } shot_file;
static void *shot_write(void *arg)
{
    shot_file *sf = arg;
    FILE *f = fopen(sf->path, "wb");
    if (f)
    {
        fwrite(sf->data, 1, sf->len, f);
        fclose(f);
        fprintf(stderr, "[frames] screenshot %s\n", sf->path);
    }
    free(sf);
    return NULL;
}

static int gl_funcs(void)
{
    if (!gl_ReadPixels)
    {
        void *gl = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
        if (!gl) gl = dlopen("libGLESv2.so", RTLD_NOW | RTLD_GLOBAL);
        if (gl)
        {
            gl_ReadPixels = dlsym(gl, "glReadPixels"); gl_GetIntegerv = dlsym(gl, "glGetIntegerv");
            gl_BindFramebuffer = dlsym(gl, "glBindFramebuffer"); gl_BindBuffer = dlsym(gl, "glBindBuffer");
            gl_PixelStorei = dlsym(gl, "glPixelStorei");
        }
    }
    if (!gl_ReadPixels || !gl_GetIntegerv || !gl_BindFramebuffer || !gl_BindBuffer || !gl_PixelStorei)
    { fprintf(stderr, "[frames] screenshot: no GLES functions\n"); return 0; }
    return 1;
}

static void screenshot_as(const char *name);
static void screenshot(void) { screenshot_as(NULL); }
static void screenshot_as(const char *name)
{
    if (!gl_funcs()) return;
    int x0 = 0, y0 = 0, w = g_width, h = g_height, rfb = 0, pbo = 0, align = 4;
    display_frame_rect(&x0, &y0, &w, &h);
    gl_GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    gl_GetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
    gl_GetIntegerv(GL_PACK_ALIGNMENT, &align);
    gl_BindFramebuffer(GL_READ_FRAMEBUFFER, glpresent_fb0());
    gl_BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    gl_PixelStorei(GL_PACK_ALIGNMENT, 4);
    unsigned char *px = malloc((size_t)w * h * 4);
    shot_file *sf = px ? malloc(sizeof *sf + 32 + (size_t)w * h * 3) : NULL;
    if (sf)
    {
        gl_ReadPixels(x0, y0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
        if (name) snprintf(sf->path, sizeof sf->path, "%s/%s", g_root, name);
        else snprintf(sf->path, sizeof sf->path, "%s/shot-%d.ppm", g_root, ++g_shots);
        if (!name && glpresent_active()) {               // (and what the screen shows, after the present thread's scaling)
            char wp[sizeof sf->path + 8];
            snprintf(wp, sizeof wp, "%s/wshot-%d.ppm", g_root, g_shots);
            glpresent_shot(wp);
        }
        int n = snprintf((char *)sf->data, 32, "P6\n%d %d\n255\n", w, h);
        unsigned char *o = sf->data + n;
        for (int y = h - 1; y >= 0; y--)                 // GL rows are bottom-up
            for (int x = 0; x < w; x++, o += 3) memcpy(o, px + ((size_t)y * w + x) * 4, 3);
        sf->len = (size_t)(o - sf->data);
        // the file is written by a thread of its own: a slow SD card stalls it, not the game's frame
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &a, shot_write, sf) != 0) shot_write(sf);
        pthread_attr_destroy(&a);
    }
    free(px);
    gl_PixelStorei(GL_PACK_ALIGNMENT, align);
    gl_BindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    gl_BindFramebuffer(GL_READ_FRAMEBUFFER, rfb);
}

#define MAX_WIN 4096
static float g_win[MAX_WIN];                 // frame times of the current window (ms)
static double g_t_start;

static int cmp_float(const void *a, const void *b)
{
    float d = *(const float *)a - *(const float *)b;
    return d < 0 ? -1 : d > 0;
}

static volatile unsigned long g_presented;
unsigned long frames_presented(void) { return g_presented; }
double frames_t_start(void) { return g_t_start; }

// --- UA_FRAME_HASH
static FILE *g_fh;
static unsigned long g_fh_from;
static char g_fh_shots[512];
static int frame_hash_init(void)
{
    static int st = -1;                     // -1 not read, 0 off, 1 on
    if (st >= 0) return st;
    const char *p = getenv("UA_FRAME_HASH");
    st = 0;
    if (!p || !*p) return 0;
    if (!(g_fh = fopen(p, "w"))) { fprintf(stderr, "[frames] UA_FRAME_HASH: cannot write %s\n", p); return 0; }
    const char *f = getenv("UA_FRAME_HASH_FROM"), *sh = getenv("UA_FRAME_HASH_SHOTS");
    g_fh_from = f ? strtoul(f, NULL, 10) : 0;
    if (sh) snprintf(g_fh_shots, sizeof g_fh_shots, ",%s,", sh);
    fprintf(stderr, "[frames] UA_FRAME_HASH: every frame's picture hashed to %s from frame %lu\n", p, g_fh_from);
    return st = 1;
}
static int frame_hash_shot(unsigned long frame)
{
    char k[32];
    snprintf(k, sizeof k, ",%lu,", frame);
    return g_fh_shots[0] && strstr(g_fh_shots, k) != NULL;
}
static int gl_funcs(void);
static void frame_hash(unsigned long frame)
{
    if (!gl_funcs()) return;
    int x0 = 0, y0 = 0, w = g_width, h = g_height, rfb = 0, pbo = 0, align = 4;
    display_frame_rect(&x0, &y0, &w, &h);
    static unsigned char *px;
    static size_t cap;
    size_t need = (size_t)w * h * 4;
    if (need > cap) { free(px); px = malloc(need); cap = px ? need : 0; }
    if (!px) return;
    gl_GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    gl_GetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
    gl_GetIntegerv(GL_PACK_ALIGNMENT, &align);
    gl_BindFramebuffer(GL_READ_FRAMEBUFFER, glpresent_fb0());
    gl_BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    gl_PixelStorei(GL_PACK_ALIGNMENT, 4);
    gl_ReadPixels(x0, y0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    gl_PixelStorei(GL_PACK_ALIGNMENT, align);
    gl_BindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    gl_BindFramebuffer(GL_READ_FRAMEBUFFER, rfb);
    uint64_t hv = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < need; i++) { hv ^= px[i]; hv *= 0x100000001b3ull; }
    fprintf(g_fh, "%lu %016llx\n", frame, (unsigned long long)hv);
    if (frame % 60 == 0) fflush(g_fh);
}

// --- UA_PIC_TEST_PIXEL: one pixel of each presented frame drawn magenta (a deliberate change the picture check catches)
#define GL_SCISSOR_TEST 0x0C11
#define GL_SCISSOR_BOX 0x0C10
#define GL_COLOR_CLEAR_VALUE 0x0C22
#define GL_COLOR_WRITEMASK 0x0C23
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
static int g_tp = -1, g_tp_x, g_tp_y;
static void test_pixel(void)
{
    if (g_tp < 0) {
        const char *e = getenv("UA_PIC_TEST_PIXEL");
        g_tp = e && sscanf(e, "%d%*[,x]%d", &g_tp_x, &g_tp_y) == 2 && g_tp_x >= 0 && g_tp_y >= 0;
        if (g_tp) fprintf(stderr, "[frames] UA_PIC_TEST_PIXEL: pixel (%d,%d) of every frame drawn magenta (a test of the picture check)\n", g_tp_x, g_tp_y);
    }
    if (!g_tp || !gl_funcs()) return;
    static void (*Enable)(unsigned), (*Disable)(unsigned), (*Scissor)(int, int, int, int), (*ClearColor)(float, float, float, float);
    static void (*Clear)(unsigned), (*ColorMask)(unsigned char, unsigned char, unsigned char, unsigned char), (*GetFloatv)(unsigned, float *);
    static void (*GetBooleanv)(unsigned, unsigned char *);
    static unsigned char (*IsEnabled)(unsigned);
    if (!Clear) {
        void *gl = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
        if (!gl) gl = dlopen("libGLESv2.so", RTLD_NOW | RTLD_GLOBAL);
        if (!gl) { g_tp = 0; return; }
        Enable = dlsym(gl, "glEnable"); Disable = dlsym(gl, "glDisable"); Scissor = dlsym(gl, "glScissor");
        ClearColor = dlsym(gl, "glClearColor"); ColorMask = dlsym(gl, "glColorMask"); GetFloatv = dlsym(gl, "glGetFloatv");
        GetBooleanv = dlsym(gl, "glGetBooleanv"); IsEnabled = dlsym(gl, "glIsEnabled"); Clear = dlsym(gl, "glClear");
        if (!Enable || !Disable || !Scissor || !ClearColor || !ColorMask || !GetFloatv || !GetBooleanv || !IsEnabled || !Clear) { g_tp = 0; Clear = NULL; return; }
    }
    int x0 = 0, y0 = 0, w = g_width, h = g_height, dfb = 0, box[4];
    display_frame_rect(&x0, &y0, &w, &h);
    if (g_tp_x >= w || g_tp_y >= h) return;
    float cc[4]; unsigned char cm[4]; unsigned char sc = IsEnabled(GL_SCISSOR_TEST);
    gl_GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);
    gl_GetIntegerv(GL_SCISSOR_BOX, box);
    GetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    GetBooleanv(GL_COLOR_WRITEMASK, cm);
    gl_BindFramebuffer(GL_DRAW_FRAMEBUFFER, glpresent_fb0());
    Enable(GL_SCISSOR_TEST);
    Scissor(x0 + g_tp_x, y0 + h - 1 - g_tp_y, 1, 1);        // (GL rows are bottom-up)
    ColorMask(1, 1, 1, 1);
    ClearColor(1.f, 0.f, 1.f, 1.f);
    Clear(GL_COLOR_BUFFER_BIT);
    ClearColor(cc[0], cc[1], cc[2], cc[3]);
    ColorMask(cm[0], cm[1], cm[2], cm[3]);
    Scissor(box[0], box[1], box[2], box[3]);
    if (!sc) Disable(GL_SCISSOR_TEST);
    gl_BindFramebuffer(GL_DRAW_FRAMEBUFFER, (unsigned)dfb);
}

// --- the hitch causes: counters at every swap, the change over a slow frame's last two frames logged
void glhooks_prog_stats(unsigned long *calls, double *ms);
void android_log_stats(unsigned long *msgs, unsigned long *bytes);
typedef struct {
    double t, main_cpu, rt_cpu, prog_ms;
    long minflt, majflt, inblock, nivcsw;
    long gc;                                    // Mono's collections; IL2CPP: shrinks of the used heap
    unsigned long logs, log_bytes, progs, loads;
} hsnap;
static hsnap g_hs[3];
static int g_hs_n, g_causes = -1;
static pid_t g_main_tid;
static long (*il2cpp_used)(void);
static long g_il2cpp_last, g_il2cpp_shrinks;
static double thread_cpu_ms(pid_t tid)
{
    struct timespec ts;
    clockid_t c = tid ? (clockid_t)(((~(unsigned)tid) << 3) | 6) : CLOCK_THREAD_CPUTIME_ID;   // (CPUCLOCK_SCHED | PERTHREAD)
    if (clock_gettime(c, &ts) != 0) return -1;
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}
static pid_t find_thread(const char *name)
{
    DIR *d = opendir("/proc/self/task");
    if (!d) return 0;
    struct dirent *e;
    pid_t found = 0;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char p[300], comm[32] = "";
        snprintf(p, sizeof p, "/proc/self/task/%s/comm", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        if (fgets(comm, sizeof comm, f)) { comm[strcspn(comm, "\n")] = 0; if (!strcmp(comm, name)) found = atoi(e->d_name); }
        fclose(f);
    }
    closedir(d);
    return found;
}
static int (*mono_gc_count)(int);
static int64_t (*mono_heap)(void);
static void gc_funcs(unsigned long frame)
{
    if (mono_gc_count || il2cpp_used || frame % 60 != 1) return;
    void *h = mono_runtime_lib();
    if (h) { mono_gc_count = (int (*)(int))so_dlsym(h, "mono_gc_collection_count");
             mono_heap = (int64_t (*)(void))so_dlsym(h, "mono_gc_get_heap_size"); }
    if (!mono_gc_count && frame > 120) {           // (no Mono by then: an IL2CPP game's heap)
        void *i = so_dlopen("libil2cpp.so", 4 /* RTLD_NOLOAD */);
        if (i) il2cpp_used = (long (*)(void))so_dlsym(i, "il2cpp_gc_get_used_size");
    }
}
static void take_snap(hsnap *s, double t, unsigned long frame)
{
    memset(s, 0, sizeof *s);
    s->t = t;
    if (!g_main_tid && frame % 60 == 1) g_main_tid = find_thread("UnityMain");
    s->main_cpu = g_main_tid ? thread_cpu_ms(g_main_tid) : -1;
    if (s->main_cpu < 0) g_main_tid = 0;       // (gone: looked for again)
    s->rt_cpu = thread_cpu_ms(0);
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) { s->minflt = ru.ru_minflt; s->majflt = ru.ru_majflt; s->inblock = ru.ru_inblock; s->nivcsw = ru.ru_nivcsw; }
    gc_funcs(frame);
    if (mono_gc_count) s->gc = mono_gc_count(0);
    else if (il2cpp_used) {
        long u = il2cpp_used();
        if (g_il2cpp_last && u < g_il2cpp_last - (256 << 10)) g_il2cpp_shrinks++;
        g_il2cpp_last = u;
        s->gc = g_il2cpp_shrinks;
    }
    android_log_stats(&s->logs, &s->log_bytes);
    glhooks_prog_stats(&s->progs, &s->prog_ms);
    double last_load;
    lockstep_scene_loads(&s->loads, &last_load);
}
// one line for a frame of dt seconds: the counters' change since the snapshot two frames back
static void hitch_line(double dt, double t, unsigned long frame)
{
    char o[512];
    int n = snprintf(o, sizeof o, "[hitch] %.1f ms at %.1f s (frame %lu)", dt * 1000, t - g_t_start, frame);
    if (g_causes && g_hs_n >= 3) {
        const hsnap *a = &g_hs[(g_hs_n - 3) % 3], *b = &g_hs[(g_hs_n - 1) % 3];
        char m[32] = "?";
        if (a->main_cpu >= 0 && b->main_cpu >= 0) snprintf(m, sizeof m, "%.0f ms cpu", b->main_cpu - a->main_cpu);
        n += snprintf(o + n, sizeof o - n, "; last 2 frames %.0f ms: main %s, render %.0f ms cpu", (b->t - a->t) * 1000, m, b->rt_cpu - a->rt_cpu);
        if (b->gc > a->gc) n += snprintf(o + n, sizeof o - n, ", gc%s %ld", mono_gc_count ? "" : "~", b->gc - a->gc);
        if (b->logs > a->logs) n += snprintf(o + n, sizeof o - n, ", log %lu msgs %lu KB", b->logs - a->logs, (b->log_bytes - a->log_bytes + 1023) >> 10);
        if (b->progs > a->progs) n += snprintf(o + n, sizeof o - n, ", shaders %lu / %.0f ms", b->progs - a->progs, b->prog_ms - a->prog_ms);
        unsigned long loads; double last;
        lockstep_scene_loads(&loads, &last);
        if (loads && t - last < 2.0) n += snprintf(o + n, sizeof o - n, ", scene load %.2f s before", t - last);
        if (b->inblock > a->inblock) n += snprintf(o + n, sizeof o - n, ", disk %.1f MB", (b->inblock - a->inblock) * 512.0 / 1048576);
        if (b->majflt > a->majflt || b->minflt - a->minflt >= 256)
            n += snprintf(o + n, sizeof o - n, ", faults %ld major / %ld minor", b->majflt - a->majflt, b->minflt - a->minflt);
        if (b->nivcsw > a->nivcsw) n += snprintf(o + n, sizeof o - n, ", preempted %ld", b->nivcsw - a->nivcsw);
    }
    if (n > (int)sizeof o - 2) n = sizeof o - 2;
    o[n++] = '\n';
    (void)!write(2, o, n);                     // (one write: another thread's line never lands inside it)
}

static void on_swap(void *ctx)
{
    (void)ctx;
    g_presented++;
    static double t0, last, worst, sum, checked;
    static int n, total, late, hitch, gc_prev = -1;
    // UA_FRAME_LOCK=<fps> (opt-in, off by default): every frame is held to its slot, 1/<fps> s after the last one's,
    // so frames are shown at an even rate (a frame that misses its slot goes out at once and the next slots count
    // from it): steadier at a lower rate. The game's time still follows the clock (Time.deltaTime), so play is the same
    static double lock_period = -1, slot;
    if (lock_period < 0) {
        const char *e = getenv("UA_FRAME_LOCK");
        lock_period = e && atof(e) > 0 ? 1.0 / atof(e) : 0;
        if (lock_period > 0) fprintf(stderr, "[frames] frame lock: one frame every %.1f ms (UA_FRAME_LOCK=%s)\n", lock_period * 1000, e);
    }
    if (lock_period > 0) {
        double tn = now();
        slot = slot > 0 ? slot + lock_period : tn;
        if (slot < tn - 0.002) slot = tn;                     // late: no catching up, the rhythm starts again here
        else if (slot > tn) {
            struct timespec ts; double w = slot - tn;
            ts.tv_sec = (time_t)w; ts.tv_nsec = (long)((w - (double)ts.tv_sec) * 1e9);
            while (nanosleep(&ts, &ts) == -1) {}
        }
    }
    double t = now();
    if (!g_t_start) g_t_start = t;
    if (g_causes < 0) { const char *e = getenv("UA_HITCH_CAUSES"); g_causes = !(e && !strcmp(e, "0")); }
    if (g_causes && last <= 0) take_snap(&g_hs[g_hs_n++ % 3], t, g_presented);
    int shot = __atomic_exchange_n(&g_shot_next, 0, __ATOMIC_ACQ_REL);
    (void)checked;
    // shot.req is looked for by a thread of its own (req_poll): a file lookup on a busy SD card can block for most
    // of a second, which here would be a frame
    if (__atomic_exchange_n(&g_shot_req, 0, __ATOMIC_ACQ_REL)) shot = 1;
    glrec_swap();                               // the held frame to the driver first (UA_GL_REC)
    int osk_first = !shot || osk_in_shots(), cursor_first = shot && pointer_in_shots();
    if (osk_first) osk_draw();                  // the on-screen keyboard (nothing unless the game opened its own)
    int cursor = !osk_active();                 // no cursor while the keyboard has the pad
    if (cursor && cursor_first) pointer_draw();
    test_pixel();                               // UA_PIC_TEST_PIXEL (a test of the picture check)
    if (frame_hash_init() && g_presented >= g_fh_from) {
        frame_hash(g_presented);
        if (frame_hash_shot(g_presented)) shot = 1;
    }
    if (__atomic_exchange_n(&g_pic_pending, 0, __ATOMIC_ACQ_REL)) {   // UA_PIC: a fixed-frame shot (lockstep.c asked)
        if (getenv("UA_PIC_TRACE")) fprintf(stderr, "[picture] trace: %s at presented %lu, main frame %ld\n", g_pic_name, g_presented, lockstep_main_frame());
        screenshot_as(g_pic_name);
    }
    if (shot) screenshot();
    if (!osk_first) osk_draw();
    if (cursor && !cursor_first) pointer_draw();          // UA_POINTER's cursor (nothing when off)
    glprobe_frame();                            // UA_GL_PROBE: a GPU question, once, in the game's context
    display_present_scaled();                   // a smaller frame, all drawn, up to the window's size (GPU scaler)
    display_present_rotated();                  // a turned panel: the frame, all drawn, turned onto the window
    if (++total == 1) glhooks_first_frame();
    hitches_frame();
    prof_swap();
    gltrace_frame();
    glopt_frame();
    glpass_frame();
    glspec_frame();
    glrename_frame();
    gpuidle_frame();                            // UA_GPU_IDLE: the frame's last fence
    glmemo_frame();
    glstate_frame();                            // UA_GL_STATE: the frame's shadow forgotten
    glarena_frame();                            // UA_GL_ARENA: the frame's fence, ranges the GPU is done with
    msaafix_frame();
    fbdev_swap();                               // the fbdev path's flip times (fbdev.c)
    if (last > 0)
    {
        double dt = t - last;
        sum += dt;
        if (n < MAX_WIN) g_win[n] = (float)(dt * 1000);
        n++;
        if (dt > worst) worst = dt;
        static double late_s = -1;               // UA_FPS_LATE_MS: the late line (default 25 ms)
        if (late_s < 0) { const char *e = getenv("UA_FPS_LATE_MS"); late_s = e && atof(e) > 0 ? atof(e) / 1000 : 0.025; }
        if (dt > late_s) late++;
        if (g_causes) take_snap(&g_hs[g_hs_n++ % 3], t, g_presented);
        if (dt > 0.050) { hitch++; hitch_line(dt, t, g_presented); }
    }
    else t0 = t;
    last = t;
    if (g_interval > 0 && n > 0 && t - t0 >= g_interval)
    {
        int m = n < MAX_WIN ? n : MAX_WIN;
        qsort(g_win, m, sizeof g_win[0], cmp_float);
        float p99 = g_win[(int)(m * 0.99) < m ? (int)(m * 0.99) : m - 1];
        float p50 = g_win[m / 2], p90 = g_win[(int)(m * 0.90) < m ? (int)(m * 0.90) : m - 1];
        if (!mono_gc_count)                   // once Unity has loaded Mono (never loads it here)
        {
            void *h = mono_runtime_lib();
            if (h) { mono_gc_count = (int (*)(int))so_dlsym(h, "mono_gc_collection_count");
                     mono_heap = (int64_t (*)(void))so_dlsym(h, "mono_gc_get_heap_size"); }
        }
        int gc = mono_gc_count ? mono_gc_count(0) : il2cpp_used ? (int)g_il2cpp_shrinks : -1;
        long rss_pages = 0;
        FILE *sm = fopen("/proc/self/statm", "r");
        if (sm) { if (fscanf(sm, "%*s %ld", &rss_pages) != 1) rss_pages = 0; fclose(sm); }
        double shown_avg = 0, shown_max = 0, waited = 0, queued = 0;
        char shown[160] = "";
        if (fbdev_take_stats(&shown_avg, &shown_max, &waited, &queued) > 0)
            snprintf(shown, sizeof shown, ", shown %.1f avg / %.1f worst ms after the swap (%d buffers, queue %.1f, gate %.1f ms a frame)",
                     shown_avg, shown_max, fbdev_buffers(), queued / n, waited / n);
        fprintf(stderr, "[fps] %.1f fps, frame %.1f avg / %.1f p99 / %.1f worst ms, late %d hitch %d, gc %d heap %lld MB (%d frames, %d total, %.0f s) rss %ld MB%s, p50 %.1f p90 %.1f ms\n",
                n / sum, 1000 * sum / n, p99, 1000 * worst, late, hitch, gc_prev >= 0 && gc >= 0 ? gc - gc_prev : 0,
                mono_heap ? (long long)(mono_heap() >> 20) : -1LL, n, total, t - g_t_start, rss_pages * (sysconf(_SC_PAGESIZE) >> 10) >> 10, shown, p50, p90);
        gc_prev = gc;
        t0 = t; sum = 0; worst = 0; n = 0; late = 0; hitch = 0;
    }
}

static void on_swap_done(void *ctx, int ok)
{
    (void)ctx;
    fbdev_swap_done(ok);                        // host flips: wait for the next frame's buffer (fbdev.c)
}

// right before Unity's window surface is made: the size the driver will draw it at
static void on_new_window(void)
{
    ANativeWindow *w = android_window_get();
    fbdev_new_window(ANativeWindow_getWidth(w), ANativeWindow_getHeight(w));
}

void frames_init(const char *root, int width, int height)
{
    snprintf(g_root, sizeof g_root, "%s", root);
    g_width = width; g_height = height;
    if (getenv("UA_FPS")) g_interval = atof(getenv("UA_FPS"));
    snprintf(g_req, sizeof g_req, "%s/shot.req", root);
    { pthread_t t; if (pthread_create(&t, NULL, req_poll, NULL) == 0) pthread_detach(t); }
    egl_glue_set_swap_hook(on_swap, NULL);
    egl_glue_set_swap_done_hook(on_swap_done, NULL);
    egl_glue_set_window_hook(on_new_window);
}
