// Frame pacing of converted desktop data. From 2021.1 Unity's Android players ignore
// QualitySettings.vSyncCount and render at Application.targetFrameRate, whose default (-1) is a
// fixed 30 fps (Unity's documentation: "to conserve battery power"); before 2021.1 they follow
// vSyncCount, but with vSyncCount 0 and no targetFrameRate they too render at that default 30 fps
// where a desktop player runs as fast as it can (Forsaken Castle 2018.2, Liberal Crime Squad 2019.1:
// 30 fps on the RG34XX-SP, 59 with the desktop's pacing). A 2021.1+ desktop game that leaves its
// frame rate to vsync, or an older one that switches vsync off, ran at the monitor's rate (or
// faster) on the desktop and runs at 30 fps on the Android player. The host gives it the desktop's
// pacing back:
//   UA_FRAME_RATE=desktop  vSyncCount > 0: the display's rate / vSyncCount (targetFrameRate is
//                          ignored, as on the desktop); 0: targetFrameRate, -1 = the display's rate
//                          (the desktop's "as fast as it can", which vsync caps here)
//                 android  Unity's Android pacing, unchanged (nothing is wrapped)
//                 <n>      n fps whatever the game asks for (a porter's cap for a heavy game)
// While a video is on the screen (a SurfaceTexture latched a picture in the last half second), desktop
// pacing gives at least the display's rate: Unity 6000's SurfaceTexture video path (a player that
// finds no AImageReader, which the API level ua_host reports leaves out) keeps one picture in
// flight: the one it releases in a game frame is latched by the render thread in the next, and it
// releases the following one after that, so a clip shows at most half the game's frame rate.
// Hollow Knight paces its cinematics at the clip's own rate (30 fps): 15 pictures a second, slow
// motion against their music, where the desktop player shows all 30. UA_VIDEO_RATE=game keeps the
// game's rate (a 1080p clip whose decoding is the limit plays slower with more game frames).
// UA_IDLE_FPS=<fps>[:<s>] (off by default): with no press for <s> seconds (60), at most <fps>, so a game
// left running untouched (on a bench, in the pause menu, put down) stops drawing at full speed: on the
// Anbernic RG SP (H700) Hollow Knight at 60 fps held the CPU at 1512 MHz and the SoC near 80 C with no one playing.
// The next press (any pad button, the d-pad, a stick past a quarter, a key; scripted ones too) gives the
// full rate back at the next frame; a video on the screen is never capped. Needs desktop or <n> pacing
// (nothing is wrapped with android). The game reads back what it set, as above.
// The default (ua_host.c): desktop for converted desktop data (any Unity version its
// android_package.json names; games with vsync on are paced as before), android for imported
// Android builds (pmu apk) and packages that do not name their Unity version.
// How: the targetFrameRate setter and getter icalls are wrapped as libunity registers them
// (mono_add_internal_call / il2cpp_add_internal_call, which it gets through dlsym). The game reads
// back what it set; Unity gets the rate above, checked again on UnityMain after each frame, since a
// quality level change sets vSyncCount without a setter call.
#include "framerate.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef void (*add_icall_fn)(const char *name, const void *fn);
typedef void (*set_int_fn)(int);
typedef int (*get_int_fn)(void);

enum { M_ANDROID, M_DESKTOP, M_FIXED };
static int g_mode, g_fixed, g_hz = 60;
static const char *g_mode_name = "android";
static add_icall_fn r_mono_add, r_il2cpp_add;
static set_int_fn r_set_target;
static get_int_fn r_get_target, r_get_vsync;
static int g_game = -1, g_game_known;   // what the game set (Unity's default -1 until read)
static int g_applied = -2;              // what Unity was given (-2: nothing yet)
static int g_logged;
static int g_video_rate = 1;            // UA_VIDEO_RATE: the display's rate while a video shows
static int g_idle_fps;                  // UA_IDLE_FPS: the cap after g_idle_s seconds without a press (0: off)
static double g_idle_s = 60, g_t_init;
static int g_idle_on, g_idle_lines;

double input_last_press_s(void) __attribute__((weak));          // input.c: CLOCK_MONOTONIC s, 0 = none yet

int64_t um_surface_last_latch_us(void) __attribute__((weak));   // the media core (runtime/media)

static double mono_now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int idle(void)
{
    if (g_idle_fps <= 0) return 0;
    double last = input_last_press_s ? input_last_press_s() : 0;
    if (last < g_t_init) last = g_t_init;           // no press yet: counted from the start
    return mono_now_s() - last >= g_idle_s;
}

static int video_on_screen(void)
{
    int64_t t = g_video_rate && um_surface_last_latch_us ? um_surface_last_latch_us() : 0;
    if (!t) return 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000 - t < 500000;
}

void framerate_init(const char *default_mode, float refresh_hz)
{
    const char *e = getenv("UA_FRAME_RATE");
    const char *m = e && *e ? e : default_mode;
    if (refresh_hz > 0) g_hz = (int)(refresh_hz + 0.5f);
    const char *v = getenv("UA_VIDEO_RATE");
    g_video_rate = !(v && !strcmp(v, "game"));
    const char *ie = getenv("UA_IDLE_FPS");
    g_idle_fps = ie && atoi(ie) > 0 ? atoi(ie) : 0;
    const char *ic = ie ? strchr(ie, ':') : NULL;
    g_idle_s = ic && atof(ic + 1) > 0 ? atof(ic + 1) : 60;
    g_t_init = mono_now_s(); g_idle_on = 0;
    if (m && !strcmp(m, "desktop")) { g_mode = M_DESKTOP; g_mode_name = "desktop"; }
    else if (m && atoi(m) > 0) { g_mode = M_FIXED; g_fixed = atoi(m); g_mode_name = m; }
    else { g_mode = M_ANDROID; g_mode_name = "android"; }
    if (g_mode != M_ANDROID) fprintf(stderr, "[host] frame rate: %s (display %d Hz)\n", g_mode_name, g_hz);
    if (g_idle_fps) fprintf(stderr, "[host] idle frame rate: %d fps after %g s without a press%s\n", g_idle_fps, g_idle_s,
                            g_mode == M_ANDROID ? " (not with android pacing: off)" : "");
}

static int paced(void)
{
    if (g_mode == M_FIXED) return g_fixed;
    int vs = r_get_vsync ? r_get_vsync() : 1;
    int e = vs > 0 ? (g_hz + vs / 2) / vs : g_game > 0 ? g_game : g_hz;
    return e < g_hz && video_on_screen() ? g_hz : e;
}

static int effective(void)
{
    int e = paced();
    int on = g_idle_fps && (e <= 0 || e > g_idle_fps) && idle() && !video_on_screen();
    if (on != g_idle_on && g_idle_lines < 40)
    {
        g_idle_lines++;
        fprintf(stderr, "[host] idle frame rate %s (UA_IDLE_FPS=%d after %g s)\n",
                on ? "on" : idle() ? "off: a video on the screen" : "off: a press", g_idle_fps, g_idle_s);
    }
    g_idle_on = on;
    return on ? g_idle_fps : e;
}

static void apply(void)
{
    if (!r_set_target) return;
    if (!g_game_known) { g_game = r_get_target ? r_get_target() : -1; g_game_known = 1; }
    int e = effective();
    if (e == g_applied) return;
    r_set_target(e);
    if (g_logged < 20) {
        g_logged++;
        fprintf(stderr, "[host] frame rate %d fps (the game's targetFrameRate %d, vSyncCount %d; UA_FRAME_RATE=%s%s)\n",
                e, g_game, r_get_vsync ? r_get_vsync() : -1, g_mode_name,
                g_mode == M_DESKTOP && video_on_screen() ? ", a video on the screen" : "");
    }
    g_applied = e;
}

static void w_set_target(int v) { g_game = v; g_game_known = 1; apply(); }
static int w_get_target(void) { return g_applied == -2 && r_get_target ? r_get_target() : g_game; }

static int name_is(const char *name, const char *want)
{
    size_t n = strlen(want);
    return !strncmp(name, want, n) && (name[n] == 0 || name[n] == '(');     // IL2CPP adds the signature
}

static const void *wrap(const char *name, const void *fn)
{
    if (!name || !fn) return fn;
    if (name_is(name, "UnityEngine.Application::set_targetFrameRate")) { r_set_target = (set_int_fn)fn; return (const void *)w_set_target; }
    if (name_is(name, "UnityEngine.Application::get_targetFrameRate")) { r_get_target = (get_int_fn)fn; return (const void *)w_get_target; }
    if (name_is(name, "UnityEngine.QualitySettings::get_vSyncCount")) r_get_vsync = (get_int_fn)fn;
    return fn;
}

static void w_mono_add(const char *name, const void *fn) { r_mono_add(name, wrap(name, fn)); }
static void w_il2cpp_add(const char *name, const void *fn) { r_il2cpp_add(name, wrap(name, fn)); }

void *framerate_dlsym_hook(const char *symbol, void *found)
{
    if (g_mode == M_ANDROID || !found) return found;
    if (!strcmp(symbol, "mono_add_internal_call") && found != (void *)w_mono_add)
    { r_mono_add = (add_icall_fn)found; return (void *)w_mono_add; }
    if (!strcmp(symbol, "il2cpp_add_internal_call") && found != (void *)w_il2cpp_add)
    { r_il2cpp_add = (add_icall_fn)found; return (void *)w_il2cpp_add; }
    return found;
}

void framerate_frame(void *user)
{
    (void)user;
    if (g_mode != M_ANDROID) apply();
}

// The rate Unity is given now (0: none, Unity's Android pacing): fbdev.c's UA_FB_PACE paces the flips at it
// where the panel refreshes faster than the mode says (muOS on the RG34XX-SP: 107.5 Hz)
int framerate_target_fps(void) { return g_mode != M_ANDROID && g_applied > 0 ? g_applied : 0; }
int framerate_display_hz(void) { return g_hz; }
