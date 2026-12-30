// A fake libEGL for test_glrec.c's thread scenarios: what each thread has current. As a driver does,
// eglMakeCurrent refuses a context another thread still has current (fake_egl_refused counts them).
#include <pthread.h>
#include <EGL/egl.h>

int fake_egl_refused;
static __thread EGLContext t_ctx;
static __thread EGLSurface t_draw;
static __thread char t_me;                       // (its address: this thread)
static struct { EGLContext ctx; void *owner; } g_own[8];
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;

EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c)
{
    (void)d; (void)read;
    EGLBoolean ok = EGL_TRUE;
    pthread_mutex_lock(&g_m);
    int at = -1;
    for (int i = 0; i < 8 && c; i++) {
        if (g_own[i].ctx == c) { at = i; break; }
        if (at < 0 && !g_own[i].ctx) at = i;
    }
    if (c && g_own[at].ctx == c && g_own[at].owner && g_own[at].owner != &t_me) { fake_egl_refused++; ok = EGL_FALSE; }
    else {
        for (int i = 0; i < 8; i++) if (g_own[i].owner == &t_me) g_own[i].owner = NULL;
        if (c) { g_own[at].ctx = c; g_own[at].owner = &t_me; }
        t_ctx = c; t_draw = c ? draw : EGL_NO_SURFACE;
    }
    pthread_mutex_unlock(&g_m);
    return ok;
}
EGLDisplay eglGetCurrentDisplay(void) { return (EGLDisplay)0xd1; }
EGLContext eglGetCurrentContext(void) { return t_ctx; }
EGLSurface eglGetCurrentSurface(EGLint which) { (void)which; return t_draw; }
EGLBoolean eglQueryContext(EGLDisplay d, EGLContext c, EGLint a, EGLint *v) { (void)d; (void)c; *v = a == EGL_CONFIG_ID ? 1 : 3; return EGL_TRUE; }
EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *a, EGLConfig *c, EGLint n, EGLint *num) { (void)d; (void)a; (void)n; *c = (EGLConfig)0xcf; *num = 1; return EGL_TRUE; }
EGLContext eglCreateContext(EGLDisplay d, EGLConfig cfg, EGLContext share, const EGLint *a) { (void)d; (void)cfg; (void)share; (void)a; return (EGLContext)0xa0; }
const char *eglQueryString(EGLDisplay d, EGLint n) { (void)d; (void)n; return "EGL_KHR_surfaceless_context"; }
