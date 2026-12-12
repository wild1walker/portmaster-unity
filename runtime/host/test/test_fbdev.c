// Test of fbdev.c's flips without a device: a fake Mali fbdev driver and a fake display.
//   display  FBIOPAN_DISPLAY returns at the next vblank (every PERIOD_US) and shows the buffer then
//   driver   as Mali's r20p0 fbdev winsys: frames are drawn into the buffers in turn; a frame's buffer
//            is taken (dequeued) by the render thread, the GPU draws into it for gpu_us (one frame at
//            a time, in order), then the driver's thread pans to it, and once the pan returns, the
//            buffer shown before is free again (with UA_FB_FLIP=host that return comes at once)
//   render   Unity's render thread: cpu_us of work, dequeue, hand the frame to the GPU, swap
//            (fbdev_swap, then fbdev_swap_done)
// Checked: the GPU never draws into the buffer on the screen (tearing) nor into one a pending flip
// will show, every frame is flipped to, in order (not with mailbox flips: those drop frames), and
// host flips let the GPU work while a flip waits (frames slower than a refresh at more than half the
// refresh rate); a new window in the middle (fbdev_new_window) restarts at the buffer on the screen.
// A window smaller than the 720x480 screen: from its first frame on, every pan carries its size (the
// display engine's crop) at the same offsets; and the render sizes UA_RENDER_SIZE / UA_RENDER_SCALE
// pick. UA_ASPECT: the sizes it picks; fbdev_setup against a fake framebuffer (the driver told a shorter
// screen, more buffers in the memory, or a copy of the frame when that cannot be); and the flips with
// such buffers, every pan showing a whole panel at the driver's offsets. UA_FB_PACE: host flips paced at a
// frame rate well under the refresh, and not paced near it.
// Built and run by fbdev_test.sh (arm64).
#define _GNU_SOURCE
#include "../fbdev.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

void fbdev_test_init(int mode, int buffers, int queue, double period, int (*pan)(int, unsigned long, ...));
void fbdev_test_bars(int vh, int ph, unsigned vy);
void fbdev_test_fb(long (*fb)(int, unsigned long, void *));
void fbdev_test_pace(double hz);

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define YRES 480
#define PERIOD_US 16000
#define US(x) ((x) * PERIOD_US / 4000)   // times below are for a 4 ms refresh

static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
static void sleep_us(double us) { if (us > 0) { struct timespec t = { (time_t)(us / 1e6), (long)((us - (time_t)(us / 1e6) * 1e6) * 1000) }; nanosleep(&t, NULL); } }

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static int B;
static int on_screen;                    // buffer the display shows
static int drawing = -1;                 // buffer the GPU draws into now
static int pending_flips[64], npending;  // buffers the driver panned to, not shown yet (host flips)
static int tears, overwrites, flips, out_of_order, last_flipped_frame;
static int crop_w, crop_h;               // the size the pans should carry (the window's)
static int pans_full, pans_cropped, pans_wrong;   // pans with the screen's size, the window's, another
static int buf_lines = YRES, panel_h = YRES;      // the lines between the driver's buffers, the panel's
static unsigned panel_vy;                // UA_ASPECT's flips: the virtual height every pan should carry
static int pans_vy_wrong;
static int frame_of_buffer[16];          // the frame last drawn into each buffer
static double t0;

// the display: FBIOPAN_DISPLAY returns at the next vblank, showing the buffer from then on
static int fake_pan(int fd, unsigned long req, ...)
{
    (void)fd;
    va_list ap;
    va_start(ap, req);
    struct fb_var_screeninfo *v = va_arg(ap, struct fb_var_screeninfo *);
    va_end(ap);
    if (req != FBIOPAN_DISPLAY) return -1;
    double t = now_us() - t0;
    double next = ((long long)(t / PERIOD_US) + 1) * (double)PERIOD_US;
    sleep_us(next - t);
    pthread_mutex_lock(&m);
    int b = v->yoffset / buf_lines;
    if (v->xres == 720 && (int)v->yres == panel_h) pans_full++;
    if (crop_w && (int)v->xres == crop_w && (int)v->yres == crop_h) pans_cropped++;
    else if (v->xres != 720 || (int)v->yres != panel_h) pans_wrong++;
    if (panel_vy && v->yres_virtual != panel_vy) pans_vy_wrong++;
    on_screen = b;
    if (drawing == b) tears++;                         // the GPU is drawing into what is shown now
    for (int i = 0; i < npending; i++)
        if (pending_flips[i] == b) { memmove(pending_flips + i, pending_flips + i + 1, (npending - i - 1) * sizeof(int)); npending--; break; }
    int f = frame_of_buffer[b];
    if (f != last_flipped_frame + 1) out_of_order++;
    last_flipped_frame = f;
    flips++;
    pthread_cond_broadcast(&c);
    pthread_mutex_unlock(&m);
    return 0;
}

// ---- the driver (Mali's winsys and GPU) ----
static int busy[16];                     // taken by a frame not shown yet, or shown (as the driver sees it)
static int shown_idx;                    // the buffer the driver takes as shown
static int next_idx;                     // the buffer the next frame draws into
static int queue_frames[64], queue_buf[64], qh, qn;   // frames handed to the GPU
static int gpu_us, stop;
static int slow_from = -1, slow_gpu_us;  // from this frame on, the GPU needs slow_gpu_us
static double gpu_work_us, gpu_busy, last_queue;

static void *gpu_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&m);
    for (;;) {
        while (!qn && !stop) pthread_cond_wait(&c, &m);
        if (!qn && stop) break;
        int f = queue_frames[qh], b = queue_buf[qh];
        qh = (qh + 1) % 64; qn--;
        int us = slow_from >= 0 && f >= slow_from ? slow_gpu_us : gpu_us;
        // the GPU draws the frame into its buffer
        for (int i = 0; i < npending; i++) if (pending_flips[i] == b) overwrites++;
        if (b == on_screen) tears++;
        drawing = b;
        frame_of_buffer[b] = f;
        pthread_mutex_unlock(&m);
        double s = now_us();
        sleep_us(us);
        gpu_work_us += now_us() - s;
        pthread_mutex_lock(&m);
        drawing = -1;
        pthread_mutex_unlock(&m);
        // the driver's thread: pan to it (the GPU waits meanwhile: Mali's backend feeds it)
        struct fb_var_screeninfo v;
        memset(&v, 0, sizeof v);
        v.xres = 720;
        v.yres = buf_lines;
        v.yoffset = b * buf_lines;
        pthread_mutex_lock(&m);
        for (int i = 0; i < npending; i++)           // (mailbox flips: a dropped frame's flip)
            if (pending_flips[i] == b) { memmove(pending_flips + i, pending_flips + i + 1, (npending - i - 1) * sizeof(int)); npending--; i--; }
        if (npending < 64) pending_flips[npending++] = b;
        pthread_mutex_unlock(&m);
        ioctl(3, FBIOPAN_DISPLAY, &v);              // fbdev.c: the libc's, or the host's flip thread
        pthread_mutex_lock(&m);
        busy[shown_idx] = 0;                         // the buffer shown before is free again
        shown_idx = b;
        pthread_cond_broadcast(&c);
    }
    pthread_mutex_unlock(&m);
    return NULL;
}

static int start_w = 720, start_h = YRES, new_w = 720, new_h = YRES;   // the windows: at the start, at new_window_at

// ---- a fake framebuffer for fbdev_setup: its geometry, its memory, the most lines it gives (0: any) ----
static struct fb_var_screeninfo fb_var;
static unsigned fb_mem, fb_cap;
static int fb_screens = 2;                      // the screens the driver's virtual height holds at the start

static long fake_fb(int fd, unsigned long req, void *arg)
{
    (void)fd;
    if (req == FBIOGET_VSCREENINFO) { *(struct fb_var_screeninfo *)arg = fb_var; return 0; }
    if (req == FBIOGET_FSCREENINFO) {
        struct fb_fix_screeninfo *f = arg;
        memset(f, 0, sizeof *f);
        f->line_length = fb_var.xres * 4;
        f->smem_len = fb_mem;
        return 0;
    }
    if (req == FBIOPUT_VSCREENINFO) {
        fb_var = *(struct fb_var_screeninfo *)arg;
        if (fb_cap && fb_var.yres_virtual > fb_cap) fb_var.yres_virtual = fb_cap;
        return 0;
    }
    return req == FBIOPAN_DISPLAY ? 0 : -1;
}

static void setup_fb(int pw, int ph, unsigned mem, unsigned cap, const char *aspect)
{
    memset(&fb_var, 0, sizeof fb_var);
    fb_var.xres = fb_var.xres_virtual = pw;
    fb_var.yres = ph;
    fb_var.yres_virtual = ph * fb_screens;
    fb_mem = mem;
    fb_cap = cap;
    setenv("ANDROID_FBDEV", "/dev/zero", 1);        // (a character device that maps)
    setenv("UA_ASPECT", aspect, 1);
    fbdev_test_fb(fake_fb);
    fbdev_setup();
}

// the sizes fbdev_gpu_render_size gives: 0 if it gives none
static int gpu_size_is(int w, int h, int pw, int ph)
{
    int a = 0, b = 0, c = 0, d = 0;
    if (!fbdev_gpu_render_size(&a, &b, &c, &d)) return !w;
    if (a != w || b != h || c != pw || d != ph) fprintf(stderr, "  GPU render size %dx%d in %dx%d\n", a, b, c, d);
    return a == w && b == h && c == pw && d == ph;
}

// one run; returns the frame rate
static double run(const char *name, int mode, int buffers, int queue, int frames, int cpu_us_, int gpu_us_, int new_window_at)
{
    B = buffers;
    fbdev_test_init(mode, buffers, queue, PERIOD_US / 1e6, fake_pan);
    if (panel_vy) fbdev_test_bars(buf_lines, panel_h, panel_vy);
    pthread_mutex_lock(&m);
    memset(busy, 0, sizeof busy);
    memset(frame_of_buffer, 0, sizeof frame_of_buffer);
    on_screen = shown_idx = 0;
    busy[0] = 1;
    next_idx = 1;
    npending = qh = qn = 0;
    tears = overwrites = flips = out_of_order = 0;
    pans_full = pans_cropped = pans_wrong = pans_vy_wrong = 0;
    last_flipped_frame = -1;
    stop = 0;
    gpu_us = gpu_us_;
    gpu_work_us = 0;
    pthread_mutex_unlock(&m);
    fbdev_new_window(start_w, start_h);
    t0 = now_us();
    pthread_t g;
    pthread_create(&g, NULL, gpu_main, NULL);
    double start = now_us();
    for (int f = 0; f < frames; f++) {
        if (f == new_window_at) {
            // the window is made again: the driver's new window starts at the buffer on the screen
            fbdev_new_window(new_w, new_h);
            pthread_mutex_lock(&m);
            while (qn) pthread_cond_wait(&c, &m);     // (the old window's frames are done)
            next_idx = (on_screen + 1) % B;
            shown_idx = on_screen;
            memset(busy, 0, sizeof busy);
            busy[on_screen] = 1;
            pthread_mutex_unlock(&m);
        }
        sleep_us(cpu_us_);
        pthread_mutex_lock(&m);
        int b = next_idx;
        while (busy[b]) pthread_cond_wait(&c, &m);  // the driver's dequeue
        busy[b] = 1;
        next_idx = (b + 1) % B;
        queue_frames[(qh + qn) % 64] = f;
        queue_buf[(qh + qn) % 64] = b;
        qn++;
        pthread_cond_broadcast(&c);
        pthread_mutex_unlock(&m);
        fbdev_swap();
        fbdev_swap_done(1);
    }
    pthread_mutex_lock(&m);
    while (qn || flips < frames - (mode == 2 ? frames : 0) + 0) {
        if (mode == 2) break;
        pthread_cond_wait(&c, &m);
    }
    stop = 1;
    pthread_cond_broadcast(&c);
    pthread_mutex_unlock(&m);
    pthread_join(g, NULL);
    if (mode != 0) usleep(3 * PERIOD_US);           // the flip thread's last pans
    double secs = (now_us() - start) / 1e6;
    double fps = frames / secs;
    gpu_busy = gpu_work_us / (secs * 1e6);
    double avg, mx, waited, qsum;
    int nf = fbdev_take_stats(&avg, &mx, &waited, &qsum);
    last_queue = frames ? qsum / frames : 0;
    (void)nf;
    printf("%-38s %d buffers, queue %d (%.2f): %5.1f fps (refresh %d), GPU busy %3.0f%%, tears %d, overwrites %d, flips %d, out of order %d\n",
           name, buffers, queue, last_queue, fps, 1000000 / PERIOD_US, 100 * gpu_busy, tears, overwrites, flips, out_of_order);
    return fps;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    double hz = 1e6 / PERIOD_US;
    // the driver's own flips, two buffers: no tearing, a frame slower than a refresh at half the rate
    double d2 = run("driver, slow frames", 0, 2, 0, 120, US(300), US(5000), -1);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0);
    CHECK(d2 < hz * 0.55 && gpu_busy < 0.85);       // the GPU waits while the driver's pan waits
    // host flips: no tearing, every frame in order, slow frames above half the rate
    for (int bufs = 3; bufs <= 4; bufs++)
        for (int q = 1; q <= bufs - 2; q++) {
            run("host, slow frames", 1, bufs, q, 120, US(300), US(5000), -1);
            CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 120);
            if (bufs - 2 == q) CHECK(gpu_busy > 0.85);    // the GPU always has the next frame
            run("host, fast frames", 1, bufs, q, 200, US(300), US(600), -1);
            CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 200);
            run("host, fast CPU, GPU at the refresh", 1, bufs, q, 150, US(200), US(3900), -1);
            CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 150);
            run("host, a new window at frame 60", 1, bufs, q, 150, US(300), US(600), 60);
            CHECK(tears == 0 && overwrites == 0 && out_of_order == 0);
        }
    // the automatic queue depth (UA_FB_QUEUE unset): fast frames go down to 1, slow ones keep 2
    // (30 frames at 2 first; a jittery VM or a busy host may see a refresh as missed, and each miss
    // holds 2 again: up to three runs, as a queue that never goes down to 1 stays near 2 in all)
    double qf = 9;
    for (int tries = 0; tries < 3 && qf >= 1.7; tries++) {
        run("host auto, fast frames", 1, 4, 0, 200, US(300), US(600), -1);
        CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 200);
        qf = last_queue;
    }
    CHECK(qf < 1.7);
    // UA_FB_PACE: a refresh almost twice the frame rate (muOS on the RG34XX-SP: 107.5 Hz, 60 fps) gives
    // frames at that rate on average, every one shown in order; a frame rate near the refresh is not paced
    fbdev_test_pace(hz * 0.55);
    double pf = run("host auto, paced at 0.55 x the refresh", 1, 4, 0, 120, US(300), US(600), -1);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 120);
    CHECK(pf > hz * 0.55 * 0.9 && pf < hz * 0.55 * 1.1);
    fbdev_test_pace(hz * 0.95);
    double pn = run("host auto, a rate near the refresh", 1, 4, 0, 120, US(300), US(600), -1);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 120);
    CHECK(pn > hz * 0.9);
    fbdev_test_pace(0);
    run("host auto, slow frames", 1, 4, 0, 120, US(300), US(5000), -1);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 120);
    CHECK(last_queue > 1.9 && gpu_busy > 0.85);
    run("host auto, a new window at frame 60", 1, 4, 0, 150, US(300), US(600), 60);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0);
    // fast, then slow from frame 100: a missed refresh brings the second queued frame back
    slow_from = 100; slow_gpu_us = US(5000);
    run("host auto, fast then slow", 1, 4, 0, 220, US(300), US(600), -1);
    slow_from = -1;
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 220);
    CHECK(last_queue > 1.3);
    // the test sees tearing: mailbox flips (a measurement) tear with fast frames
    run("mailbox, fast frames (tears)", 2, 2, 0, 200, US(100), US(300), -1);
    CHECK(tears + overwrites > 0);
    // a 540x360 window: every pan carries its size, the offsets as before (the driver's flips, and
    // host flips from a new window at frame 60 on)
    crop_w = 540; crop_h = 360;
    start_w = 540; start_h = 360;
    run("driver, a 540x360 window", 0, 2, 0, 120, US(300), US(600), -1);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 120);
    CHECK(pans_wrong == 0 && pans_full == 0 && pans_cropped == 120);
    start_w = 720; start_h = YRES; new_w = 540; new_h = 360;
    run("host, a 540x360 window at frame 60", 1, 4, 0, 150, US(300), US(600), 60);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 150);
    CHECK(pans_wrong == 0 && pans_full == 60 && pans_cropped == 90);
    printf("  pans: %d with the screen's size, %d with the window's\n", pans_full, pans_cropped);
    // and back to a whole-screen window
    start_w = 540; start_h = 360; new_w = 720; new_h = YRES;
    run("host, 540x360, a 720x480 window at frame 60", 1, 4, 0, 150, US(300), US(600), 60);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 150);
    CHECK(pans_wrong == 0 && pans_cropped == 60 && pans_full == 90);
    printf("  pans: %d with the screen's size, %d with the window's\n", pans_full, pans_cropped);
    // UA_ASPECT without a copy: the driver's 4 buffers 562 lines apart on a 720-line panel; every pan
    // shows a whole panel at the driver's offset, and the flips stay in turn
    buf_lines = 562; panel_h = 720; panel_vy = 4 * 562 + 158;
    start_w = new_w = 720; start_h = new_h = 562; crop_w = crop_h = 0;
    run("host, 4 buffers 562 lines apart", 1, 4, 0, 150, US(300), US(600), -1);
    CHECK(tears == 0 && overwrites == 0 && out_of_order == 0 && flips == 150);
    CHECK(pans_wrong == 0 && pans_vy_wrong == 0 && pans_full == 150 && pans_cropped == 0);
    buf_lines = panel_h = YRES; panel_vy = 0;
    start_w = 720; start_h = YRES;
    // the render sizes (UA_RENDER_SIZE / UA_RENDER_SCALE / UA_RENDER_RAM)
    static const struct { int pw, ph; const char *size, *scale, *ram; long kb; int ok, w, h; const char *px; } rs[] = {
        { 720, 480, NULL, "0.75", NULL, 0, 1, 540, 360 },
        { 720, 480, NULL, "0.8333", NULL, 0, 1, 600, 400 },
        { 720, 480, NULL, "0.9167", NULL, 0, 1, 660, 440 },
        { 720, 480, NULL, "0.9", NULL, 0, 1, 648, 432 },
        { 720, 480, "600x400", NULL, NULL, 0, 1, 600, 400 },
        { 720, 480, "576x384", "0.5", NULL, 0, 1, 576, 384 },        // the size before the scale
        { 720, 480, "640x360", NULL, NULL, 0, 1, 540, 360 },         // the panel's aspect within it
        { 720, 480, "601x401", NULL, NULL, 0, 1, 600, 400 },         // even
        { 720, 480, NULL, "0.1", NULL, 0, 1, 180, 120 },             // a quarter at least
        { 720, 480, NULL, "1", NULL, 0, 0, 0, 0 },
        { 720, 480, "720x480", NULL, NULL, 0, 0, 0, 0 },
        { 720, 480, "800x600", NULL, NULL, 0, 0, 0, 0 },
        { 720, 480, "big", NULL, NULL, 0, 0, 0, 0 },
        { 720, 480, NULL, "0", NULL, 0, 0, 0, 0 },
        { 720, 480, NULL, NULL, "1024", 996352, 0, 0, 0 },           // nothing asked
        { 720, 480, NULL, "0.75", "1024", 996352, 1, 540, 360 },     // 973 MB: a 1 GB device
        { 720, 480, NULL, "0.75", "1024", 2 * 1048576L, 0, 0, 0 },   // 2 GB: the panel's size
        { 640, 480, NULL, "0.75", NULL, 0, 1, 480, 360 },
        { 1280, 720, NULL, "0.75", NULL, 0, 1, 960, 540 },
        { 1920, 1152, NULL, "0.5", NULL, 0, 1, 960, 576 },
        { 854, 480, NULL, "0.75", NULL, 0, 1, 640, 360 },           // no whole aspect step: the nearest even sizes
        // UA_RENDER_PIXELS: at most about that many pixels, on every device
        { 1920, 1152, NULL, NULL, NULL, 0, 1, 960, 576, "560000" },
        { 1920, 1080, NULL, NULL, NULL, 0, 1, 992, 558, "560000" },
        { 720, 480, NULL, NULL, NULL, 0, 0, 0, 0, "560000" },        // fewer already: the panel's size
        { 720, 480, NULL, "0.75", NULL, 0, 1, 540, 360, "560000" },   // the scale's smaller size
        { 1920, 1152, NULL, "0.75", NULL, 0, 1, 960, 576, "560000" }, // the cap's smaller size
        { 720, 480, "540x360", NULL, "1024", 996352, 1, 540, 360, "560000" },        // a 1 GB device: the size
        { 640, 480, "540x360", NULL, "1024", 996352, 1, 480, 360, "560000" },
        { 1920, 1152, "540x360", NULL, "1024", 4 * 1048576L, 1, 960, 576, "560000" }, // 4 GB: the cap only
        { 720, 480, "540x360", NULL, "1024", 4 * 1048576L, 0, 0, 0, "560000" },       // 4 GB, small panel: its size
        { 1920, 1152, NULL, NULL, NULL, 0, 0, 0, 0, "lots" },          // not a number: not applied
        { 1920, 1152, NULL, NULL, NULL, 0, 1, 480, 288, "1000" },      // a quarter of the panel at least
        // a player's own size in port.env (with UA_RENDER_RAM= and UA_RENDER_PIXELS= emptied): on every device
        { 1920, 1152, "1280x768", NULL, "", 4 * 1048576L, 1, 1280, 768, "" },
        { 720, 480, "600x400", NULL, "", 996352, 1, 600, 400, "" },
        // ... without emptying them, a 4 GB device keeps the port's cap
        { 1920, 1152, "1280x768", NULL, "1024", 4 * 1048576L, 1, 960, 576, "560000" },
        // one size for each panel shape: the first of the panel's shape, else the first, fitted
        { 720, 720, "540x360", NULL, NULL, 0, 1, 360, 360 },                          // one size: fitted
        { 720, 720, "540x360 440x440", NULL, NULL, 0, 1, 440, 440 },
        { 720, 480, "540x360 440x440", NULL, NULL, 0, 1, 540, 360 },
        { 640, 480, "540x360 440x440", NULL, NULL, 0, 1, 480, 360 },                  // no 4:3 size: the first
        { 640, 480, "540x360 440x440 512x384", NULL, NULL, 0, 1, 512, 384 },
        { 720, 720, " 540x360,  440x440 ", NULL, "1024", 996352, 1, 440, 440, "560000" },
        { 720, 720, "540x360 440x440", NULL, "1024", 2 * 1048576L, 0, 0, 0, "560000" }, // 2 GB: the cap only, above the panel
        { 720, 480, "540x360 44x", NULL, NULL, 0, 0, 0, 0 },                          // a bad size: the panel's
        { 720, 480, " ", NULL, NULL, 0, 0, 0, 0 },
    };
    for (size_t i = 0; i < sizeof rs / sizeof rs[0]; i++) {
        int w = 0, h = 0;
        int ok = fbdev_pick_render_size(rs[i].pw, rs[i].ph, rs[i].size, rs[i].scale, rs[i].ram, rs[i].px, rs[i].kb, &w, &h);
        CHECK(ok == rs[i].ok && (!ok || (w == rs[i].w && h == rs[i].h)));
        if (ok != rs[i].ok || (ok && (w != rs[i].w || h != rs[i].h)))
            fprintf(stderr, "  render size %dx%d size %s scale %s ram %s pixels %s: %d %dx%d\n", rs[i].pw, rs[i].ph,
                    rs[i].size ? rs[i].size : "-", rs[i].scale ? rs[i].scale : "-", rs[i].ram ? rs[i].ram : "-",
                    rs[i].px ? rs[i].px : "-", ok, w, h);
    }
    // the sizes UA_ASPECT picks
    static const struct { int pw, ph; const char *aspect; int ok, w, h; } as[] = {
        { 720, 720, "16:9", 1, 720, 404 },                           // 405: even
        { 640, 480, "16:9", 1, 640, 360 },
        { 1280, 720, "4:3", 1, 960, 720 },                           // bars at the sides
        { 1280, 720, "16:9", 0, 1280, 720 },
        { 854, 480, "16:9", 0, 854, 480 },                           // the panel's within a pixel
        { 720, 720, NULL, 0, 720, 720 },
        { 720, 720, "wide", 0, 720, 720 },
        { 720, 720, "16:0", 0, 720, 720 },
    };
    for (size_t i = 0; i < sizeof as / sizeof as[0]; i++) {
        int w = 0, h = 0;
        int ok = fbdev_fit_aspect(as[i].pw, as[i].ph, as[i].aspect, &w, &h);
        CHECK(ok == as[i].ok && w == as[i].w && h == as[i].h);
        if (ok != as[i].ok || w != as[i].w || h != as[i].h)
            fprintf(stderr, "  aspect %s on %dx%d: %d %dx%d\n", as[i].aspect ? as[i].aspect : "-", as[i].pw, as[i].ph, ok, w, h);
    }
    // fbdev_setup with UA_ASPECT. No copy: a bar above and the picture, 562 lines; 158 below the last buffer
    setup_fb(720, 720, 8 << 20, 0, "16:9");
    CHECK(fbdev_bars_height() == 562 && fbdev_buffers() == 4);
    CHECK(fb_var.yres_virtual == 4 * 562 + 158);
    CHECK(gpu_size_is(720, 404, 720, 562));
    struct fb_var_screeninfo told;                   // the screen the EGL driver is told
    int zfd = open("/dev/zero", O_RDONLY);
    CHECK(ioctl(zfd, FBIOGET_VSCREENINFO, &told) == 0 && told.yres == 562 && told.yres_virtual == 4 * 562);
    close(zfd);
    // three screens of memory: three buffers
    setup_fb(720, 720, 3 * 720 * 720 * 4, 0, "16:9");
    CHECK(fbdev_bars_height() == 562 && fbdev_buffers() == 3 && gpu_size_is(720, 404, 720, 562));
    // a driver that already has more than 4 screens (muOS's 1024x768: 21): still no copy, 4 buffers
    fb_screens = 21;
    setup_fb(1024, 768, 21 * 1024 * 768 * 4, 0, "16:9");
    CHECK(fbdev_bars_height() == 672 && fbdev_buffers() == 4 && fb_var.yres_virtual == 4 * 672 + 96);
    CHECK(gpu_size_is(1024, 576, 1024, 672));
    fb_screens = 2;
    // less memory, a driver that gives fewer lines: the GPU copies the frame into the middle of a panel-sized surface
    setup_fb(720, 720, 2 * 720 * 720 * 4, 0, "16:9");
    CHECK(fbdev_bars_height() == 0 && gpu_size_is(720, 404, 720, 720));
    setup_fb(720, 720, 8 << 20, 1500, "16:9");
    CHECK(fbdev_bars_height() == 0 && gpu_size_is(720, 404, 720, 720));
    setenv("UA_ASPECT_COPY", "1", 1);
    setup_fb(720, 720, 8 << 20, 0, "16:9");
    CHECK(fbdev_bars_height() == 0 && gpu_size_is(720, 404, 720, 720));
    unsetenv("UA_ASPECT_COPY");
    setup_fb(1280, 720, 16 << 20, 0, "4:3");         // bars at the sides: a copy
    CHECK(fbdev_bars_height() == 0 && gpu_size_is(960, 720, 1280, 720));
    // the panel's aspect: nothing
    setup_fb(1280, 720, 16 << 20, 0, "16:9");
    CHECK(fbdev_bars_height() == 0 && gpu_size_is(0, 0, 0, 0));
    // the driver's own flips read the real geometry: whole screens apart
    setenv("UA_FB_FLIP", "driver", 1);
    setup_fb(720, 720, 8 << 20, 0, "16:9");
    CHECK(fbdev_bars_height() == 562 && fbdev_buffers() == 3 && fb_var.yres_virtual == 4 * 562 + 158);
    unsetenv("UA_FB_FLIP");
    // UA_ROTATE: a 480x640 framebuffer (muOS's RG28XX): Unity draws the handheld's 640x480, the GPU turns it
    unsetenv("DISPLAY_ORIENTATION");
    setup_fb(480, 640, 8 << 20, 0, "");
    CHECK(fbdev_rotation() == 270 && fbdev_bars_height() == 0 && gpu_size_is(640, 480, 480, 640));
    setenv("UA_RENDER_SIZE", "540x360 480x480", 1);  // (Hollow Knight's)
    setup_fb(480, 640, 8 << 20, 0, "");
    CHECK(gpu_size_is(480, 360, 480, 640));
    setenv("UA_RENDER_SIZE_VAR", "TEST_RENDER_SIZE_VAR", 1);
    setup_fb(480, 640, 8 << 20, 0, "");
    CHECK(gpu_size_is(640, 480, 480, 640));
    CHECK(getenv("TEST_RENDER_SIZE_VAR") && !strcmp(getenv("TEST_RENDER_SIZE_VAR"), "480x360"));
    unsetenv("UA_RENDER_SIZE_VAR");
    unsetenv("UA_RENDER_SIZE");
    setup_fb(480, 640, 8 << 20, 0, "16:9");          // bars: the GPU's, no taller buffers
    CHECK(fbdev_bars_height() == 0 && gpu_size_is(640, 360, 480, 640));
    setenv("DISPLAY_ORIENTATION", "90", 1);
    setup_fb(480, 640, 8 << 20, 0, "");
    CHECK(fbdev_rotation() == 90 && gpu_size_is(640, 480, 480, 640));
    setup_fb(640, 480, 8 << 20, 0, "");              // (an HDMI screen on the same handheld)
    CHECK(fbdev_rotation() == 0 && gpu_size_is(0, 0, 0, 0));
    unsetenv("DISPLAY_ORIENTATION");
    setenv("DISPLAY_ORIENTATION", "0", 1);           // (muOS's RG28XX: PortMaster said 0)
    setup_fb(480, 640, 8 << 20, 0, "");
    CHECK(fbdev_rotation() == 270 && gpu_size_is(640, 480, 480, 640));
    unsetenv("DISPLAY_ORIENTATION");
    setenv("UA_ROTATE", "90", 1);                    // by number: on any framebuffer
    setup_fb(720, 480, 8 << 20, 0, "");
    CHECK(fbdev_rotation() == 90 && gpu_size_is(480, 720, 720, 480));
    setenv("UA_ROTATE", "0", 1);
    setup_fb(480, 640, 8 << 20, 0, "");
    CHECK(fbdev_rotation() == 0 && gpu_size_is(0, 0, 0, 0));
    unsetenv("UA_ROTATE");
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
