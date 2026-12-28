// Test of what the host does at a swap when the GPU scaler takes a smaller frame up to the window's size
// (UA_RENDER_SIZE; frames.c's swap hook, display.c's display_present_scaled), without a device: Mesa llvmpipe on its
// surfaceless platform, a pbuffer as the window. Four coloured quarters drawn at the render size, then the hook with a
// screenshot asked for: the shot is the frame, whole, at its own size, without the cursor; the window has the frame
// and the cursor scaled up over all of it. The rest of the host's swap work is stand-ins here. Built and run by
// shot_test.sh (aarch64).
#include "../frames.c"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum { RW = 32, RH = 24, DW = 64, DH = 48 };
#define GL_COLOR_BUFFER_BIT 0x4000

static void (*p_Enable)(unsigned), (*p_Disable)(unsigned), (*p_Scissor)(int, int, int, int);
static void (*p_ClearColor)(float, float, float, float), (*p_Clear)(unsigned);

static void box(int x, int y, int w, int h, float r, float g, float b)
{
    p_Enable(GL_SCISSOR_TEST);
    p_Scissor(x, y, w, h);
    p_ClearColor(r, g, b, 1);
    p_Clear(GL_COLOR_BUFFER_BIT);
    p_Disable(GL_SCISSOR_TEST);
}

// the cursor: at the frame's size, as pointer.c draws it: 4x4, black, in the frame's top right corner
static int g_cursor;
void pointer_draw(void) { g_cursor++; box(RW - 4, RH - 4, 4, 4, 0, 0, 0); }
int pointer_in_shots(void) { return 0; }

// the swap's other layers and the loader: nothing here
void osk_draw(void) {}
int osk_active(void) { return 0; }
int osk_in_shots(void) { return 1; }
void glrec_swap(void) {}
void glprobe_frame(void) {}
void glhooks_first_frame(void) {}
void glhooks_prog_stats(unsigned long *calls, double *ms) { *calls = 0; *ms = 0; }
void hitches_frame(void) {}
void prof_swap(void) {}
void gltrace_frame(void) {}
void glopt_frame(void) {}
void glpass_frame(void) {}
void glspec_frame(void) {}
void glrename_frame(void) {}
void gpuidle_frame(void) {}
void glmemo_frame(void) {}
void glstate_frame(void) {}
void glarena_frame(void) {}
void msaafix_frame(void) {}
long lockstep_main_frame(void) { return 0; }
void lockstep_scene_loads(unsigned long *n, double *last_s) { *n = 0; *last_s = 0; }
void *mono_runtime_lib(void) { return NULL; }
void *so_dlopen(const char *path, int flags) { (void)path; (void)flags; return NULL; }
void *so_dlsym(void *h, const char *name) { (void)h; (void)name; return NULL; }

static int is(const unsigned char *p, int r, int g, int b)
{
    int ok = p[0] == r && p[1] == g && p[2] == b;
    if (!ok) fprintf(stderr, "  read %d %d %d, want %d %d %d\n", p[0], p[1], p[2], r, g, b);
    return ok;
}

int main(void)
{
    void *h = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
    if (!h) { fprintf(stderr, "no libGLESv2\n"); return 1; }
    p_Enable = dlsym(h, "glEnable"); p_Disable = dlsym(h, "glDisable"); p_Scissor = dlsym(h, "glScissor");
    p_ClearColor = dlsym(h, "glClearColor"); p_Clear = dlsym(h, "glClear");

    // the window: a pbuffer
    void *(*GetDisplay)(void *) = egl_glue_real("eglGetDisplay");
    int (*Initialize)(void *, int *, int *) = egl_glue_real("eglInitialize");
    int (*ChooseConfig)(void *, const int *, void **, int, int *) = egl_glue_real("eglChooseConfig");
    void *(*CreatePbuffer)(void *, void *, const int *) = egl_glue_real("eglCreatePbufferSurface");
    void *(*CreateContext)(void *, void *, void *, const int *) = egl_glue_real("eglCreateContext");
    int (*MakeCurrent)(void *, void *, void *, void *) = egl_glue_real("eglMakeCurrent");
    static const int ca[] = { 0x3033, 1, 0x3040, 0x40, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038 };   // pbuffer, ES 3, RGBA8
    static const int pa[] = { 0x3057, DW, 0x3056, DH, 0x3038 }, xa[] = { 0x3098, 3, 0x3038 };
    void *d = GetDisplay(NULL), *cfg = NULL;
    int n = 0;
    Initialize(d, NULL, NULL);
    CHECK(ChooseConfig(d, ca, &cfg, 1, &n) && n == 1);
    void *s = CreatePbuffer(d, cfg, pa), *c = CreateContext(d, cfg, NULL, xa);
    CHECK(s && c && MakeCurrent(d, s, s, c));

    char dir[] = "/tmp/test_shot.XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    frames_init(dir, RW, RH);
    display_gpu_scale(RW, RH, DW, DH);
    for (int k = 1; k <= 2; k++) {              // (the second frame: the scaler set up already)
        box(0, 0, DW, DH, 0.5f, 0.5f, 0.5f);
        box(0, 0, RW / 2, RH / 2, 1, 0, 0);
        box(RW / 2, 0, RW / 2, RH / 2, 0, 1, 0);
        box(0, RH / 2, RW / 2, RH / 2, 0, 0, 1);
        box(RW / 2, RH / 2, RW / 2, RH / 2, 1, 1, 1);
        frames_shot_next();
        on_swap(NULL);
        CHECK(g_cursor == k);

        char path[64];
        snprintf(path, sizeof path, "%s/shot-%d.ppm", dir, k);
        static unsigned char px[DW * DH * 3];
        int w = 0, ht = 0, got = 0;
        for (int i = 0; i < 200 && !got; i++) { // (a thread writes it)
            usleep(20000);
            FILE *f = fopen(path, "rb");
            if (f && fscanf(f, "P6 %d %d 255", &w, &ht) == 2 && fgetc(f) != EOF && w <= DW && ht <= DH)
                got = fread(px, 3, (size_t)w * ht, f) == (size_t)w * ht;
            if (f) fclose(f);
        }
        CHECK(got && w == RW && ht == RH);      // (rows from the top)
#define SHOT(x, y) (px + ((size_t)(y) * RW + (x)) * 3)
        CHECK(is(SHOT(1, RH - 2), 255, 0, 0));
        CHECK(is(SHOT(RW - 2, RH - 2), 0, 255, 0));
        CHECK(is(SHOT(1, 1), 0, 0, 255));
        CHECK(is(SHOT(RW - 2, 1), 255, 255, 255));   // (no cursor in it)
        unlink(path);

        unsigned char p[4];
#define WINDOW(x, y) (gl_ReadPixels((x), (y), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p), p)
        CHECK(is(WINDOW(2, 2), 255, 0, 0));
        CHECK(is(WINDOW(DW - 3, 2), 0, 255, 0));
        CHECK(is(WINDOW(2, DH - 3), 0, 0, 255));
        CHECK(is(WINDOW(DW / 2 + 4, DH / 2 + 4), 255, 255, 255));
        CHECK(is(WINDOW(DW - 3, DH - 3), 0, 0, 0));  // the cursor, in the window's corner
    }
    rmdir(dir);
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
