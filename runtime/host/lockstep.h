// The lockstep checker (UA_LOCKSTEP): a play session recorded and replayed frame by frame with the game's
// clock fixed, and the game's state hashed after every frame, so two runs (one with a speedup) can be
// compared frame by frame (setup-rs/crates/lockstep). See lockstep.c and docs/lockstep.md.
#pragma once
#include "../loader/so_loader.h"
void lockstep_early(void);                                // before the Android libraries load: the clocks' zero
void lockstep_init(void);                                 // once, before Unity starts (after input_init)
void *lockstep_dlsym_hook(const char *symbol, void *found);   // the host's dlsym hook chain
void lockstep_frame(void);                                // UnityMain, after each frame
void lockstep_flush(void);                                // at the end: the files written out
int lockstep_on(void);
// the internal call behind SceneManager.LoadScene(Async): calls so far, the last one's CLOCK_MONOTONIC s (frames.c)
void lockstep_scene_loads(unsigned long *n, double *last_s);
long lockstep_main_frame(void);                           // UnityMain frames so far under UA_LOCKSTEP / UA_PIC
int lockstep_pic_released(void);                         // UA_PIC let go (or not in UA_PIC at all)
const so_shim *lockstep_shims(void);                     // UA_PIC, UA_LOCKSTEP: rand/srand of a state of the players' own
void lockstep_rand_stats(long *rands, long *srands);
