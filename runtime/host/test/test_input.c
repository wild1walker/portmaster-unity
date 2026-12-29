// input.c's d-pad hold, against stand-ins for the runtime (Unity's input calls, the frame count, the
// on-screen keyboard, pointer mode): an SDL virtual gamepad (SDL 2.0.14+, in the process; no uinput)
// pressed and let go as a quick tap would be, the hat axis Unity was sent read back.
//   a tap let go before the game's frames took it (the frame running and the next done) stays sent
//   until they have, or 250 ms went by
//   a press held longer is let go at once; a turn to the other direction is sent at once
//   UA_DPAD_HOLD=0: no hold
//   monkey   UA_INPUT_MONKEY=7 on the frame clock: presses within 20 s of frames, never Select; the same seed the
//            same presses (input_test.sh runs it twice and compares the hashes)
// Built and run by input_test.sh (aarch64, SDL 2.26).
#include "../input.h"
#include "../../jni/unityplayer.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- stand-ins
static unsigned long F;                         // frames shown (and nativeRenders done: frame())
static float hat_x = -9;                        // the last AXIS_HAT_X Unity was sent
static int sends;
unsigned long frames_presented(void) { return F; }
double frames_t_start(void) { return 0; }
void osk_init(int w, int h) { (void)w; (void)h; }
int osk_tick(void) { return 0; }
static int typing;
int osk_typing(void) { return typing; }
int osk_key(int k, int d) { (void)k; (void)d; return 0; }
void osk_axes(int s, float *v) { (void)s; (void)v; }
void osk_hw_key(int k, int d) { (void)k; (void)d; }
void osk_hw_text(const char *t) { (void)t; }
int pointer_init(int w, int h, int *next_id) { (void)w; (void)h; (void)next_id; return 0; }
void pointer_start(void) {}
void pointer_frames(unsigned long n) { (void)n; }
int pointer_key(int k, int d) { (void)k; (void)d; return 0; }
void pointer_axes(int s, float *v) { (void)s; (void)v; }
void pointer_pad(int s, int l) { (void)s; (void)l; }
int pointer_axes_changed(void) { return 0; }
void pointer_warp(double x, double y, int f) { (void)x; (void)y; (void)f; }
int pointer_touch(int ev, long long tid, long long fid, float nx, float ny) { (void)ev; (void)tid; (void)fid; (void)nx; (void)ny; return 0; }
void pointer_touch_cancel(void) {}
void pointer_tick(void) {}
int up_add_input_device(const struct up_input_device *d) { (void)d; return 1; }
void up_remove_input_device(int id) { (void)id; }
static unsigned long long key_hash = 1469598103934665603ull;
static int keys, selects;
int lockstep_pic_released(void) { return 1; }
int up_inject_key(int id, int src, int a, int k, int r, int m)
{
    (void)id; (void)src; (void)r; (void)m;
    keys++;
    if (k == UP_KEYCODE_BUTTON_SELECT) selects++;
    key_hash = (key_hash ^ (unsigned long long)(k * 4 + a) ^ (F << 20)) * 1099511628211ull;
    return 1;
}
int up_inject_axes(int id, int src, int n, const int *axes, const float *v)
{
    (void)id; (void)src;
    for (int i = 0; i < n; i++) if (axes[i] == UP_AXIS_HAT_X) hat_x = v[i];
    sends++;
    return 1;
}

static int touches, action, count, first, last;
static float px, py;
int up_inject_touch(int a, int n, const int *ids, const float *x, const float *y)
{
    touches++; action = a; count = n;
    first = ids[0]; last = ids[n-1]; px = x[0]; py = y[0];
    return 1;
}

static void finger(Uint32 type, SDL_TouchID device, SDL_FingerID id, float x, float y)
{
    SDL_Event e = {0};
    e.type = type; e.tfinger.touchId = device; e.tfinger.fingerId = id;
    e.tfinger.x = x; e.tfinger.y = y;
    CHECK(SDL_PushEvent(&e) == 1);
    input_poll();
}

static void touchscreen(int enabled)
{
    finger(SDL_FINGERDOWN, 1, 42, .5f, .25f);
    if (!enabled) { CHECK(touches == 0); return; }
    CHECK(touches == 1 && action == UP_ACTION_DOWN && count == 1 && first == 0);
    CHECK(px == 320 && py == 120);
    finger(SDL_FINGERDOWN, 1, 42, 0, 0);
    finger(SDL_FINGERUP, 1, 99, 0, 0);
    CHECK(touches == 1);
    finger(SDL_FINGERDOWN, 2, 42, 0, 0);
    CHECK(action == (UP_ACTION_POINTER_DOWN | (1 << 8)) && count == 2 && last == 1);
    finger(SDL_FINGERMOTION, 1, 42, 1, -.1f);
    CHECK(action == UP_ACTION_MOVE && px == 639 && py == 0);
    finger(SDL_FINGERUP, 1, 42, 0, 0);
    CHECK(action == UP_ACTION_POINTER_UP && count == 2 && first == 0);
    finger(SDL_FINGERDOWN, 1, 43, 0, 0);
    CHECK(first == 1 && last == 0);
    finger(SDL_FINGERUP, 1, 43, 0, 0);
    CHECK(action == (UP_ACTION_POINTER_UP | (1 << 8)));
    finger(SDL_FINGERUP, 2, 42, 0, 0);
    CHECK(action == UP_ACTION_UP && count == 1 && first == 1);
    for (int i = 0; i < 11; i++) finger(SDL_FINGERDOWN, 1, i, 0, 0);
    CHECK(count == 10 && touches == 17);
    SDL_Event e = {0};
    e.type = SDL_WINDOWEVENT; e.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    CHECK(SDL_PushEvent(&e) == 1);
    input_poll();
    CHECK(action == UP_ACTION_CANCEL && count == 10);
    finger(SDL_FINGERUP, 1, 0, 0, 0);
    CHECK(touches == 18);
    finger(SDL_FINGERDOWN, 1, 7, .5f, .5f);
    typing = 1;
    input_poll();
    CHECK(action == UP_ACTION_CANCEL && count == 1);
    finger(SDL_FINGERDOWN, 1, 8, 0, 0);
    CHECK(touches == 20);
    typing = 0;
}

static SDL_Joystick *J;
static void dpad(int button, int down) { SDL_JoystickSetVirtualButton(J, button, (Uint8)down); }
static void poll(void) { SDL_Delay(5); input_poll(); }
static void frame(void) { F++; input_main_frame(); }

int main(int argc, char **argv)
{
    int nohold = argc > 1 && !strcmp(argv[1], "nohold"), monkey = argc > 1 && !strcmp(argv[1], "monkey");
    if (monkey) { setenv("UA_INPUT_MONKEY", "7", 1); setenv("UA_INPUT_CLOCK", "frames:60", 1); }
    int touch = argc > 1 && !strcmp(argv[1], "touch");
    int conflict = argc > 1 && !strcmp(argv[1], "conflict");
    if (touch || conflict) setenv("UA_TOUCH", "1", 1);
    else unsetenv("UA_TOUCH");
    if (conflict) setenv("UA_POINTER", "touch", 1);
    else unsetenv("UA_POINTER");
    if (nohold) setenv("UA_DPAD_HOLD", "0", 1);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_GAMECONTROLLER) != 0) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    int idx = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, SDL_CONTROLLER_BUTTON_MAX, 0);
    J = idx >= 0 ? SDL_JoystickOpen(idx) : NULL;
    if (!J) { fprintf(stderr, "no virtual joystick: %s\n", SDL_GetError()); return 1; }
    CHECK(input_init(640, 480) == 0);
    input_started();
    if (!monkey) touchscreen(touch);
    poll();
    if (monkey) {
        for (int i = 0; i < 1200; i++) { frame(); input_poll(); }
        CHECK(keys > 20 && sends > 5 && selects == 0);
        printf("monkey: %d keys, %d axis sends, hash %016llx\n", keys, sends, key_hash);
        printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    const int R = SDL_CONTROLLER_BUTTON_DPAD_RIGHT, L = SDL_CONTROLLER_BUTTON_DPAD_LEFT;

    // a tap within one frame: down and up before the game drew a frame
    dpad(R, 1); poll();
    CHECK(hat_x == 1.f);
    dpad(R, 0); poll(); poll();
    CHECK(hat_x == (nohold ? 0.f : 1.f));       // (without the hold the game never sees it)
    frame(); poll();
    CHECK(hat_x == (nohold ? 0.f : 1.f));       // (the frame running at the press may have begun before it)
    frame(); poll();
    CHECK(hat_x == 0.f);                        // a frame begun after the press is done: let go
    if (nohold) { printf("%d checks, %d failures\n", checks, failures); return failures != 0; }

    // a press held for frames: let go at once
    dpad(R, 1); poll(); frame(); frame(); frame(); poll();
    dpad(R, 0); poll();
    CHECK(hat_x == 0.f);

    // no frames at all (a load): let go after 250 ms
    dpad(R, 1); poll(); dpad(R, 0); poll();
    CHECK(hat_x == 1.f);
    SDL_Delay(260); poll();
    CHECK(hat_x == 0.f);

    // right then left at once: left at once, never held back
    dpad(R, 1); poll(); dpad(R, 0); dpad(L, 1); poll();
    CHECK(hat_x == -1.f);
    dpad(L, 0); poll();
    CHECK(hat_x == -1.f);                       // (a tap of left: held as above)
    frame(); frame(); poll();
    CHECK(hat_x == 0.f);

    // held on while still pressed: nothing re-sent while nothing changed
    int s = sends;
    poll(); poll();
    CHECK(sends == s);
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
