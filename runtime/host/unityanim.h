// unityanim.c: Unity 2017.4's animation without a walk whose answer is known (UA_ANIM_MOTIONX)
#ifndef UNITYANIM_H
#define UNITYANIM_H
#include <stddef.h>
#include <stdint.h>
void unityanim_on_load(uintptr_t base, size_t size);        // rows checked, before any hook changes libunity
void unityanim_on_load_patch(uintptr_t base, size_t size);  // the hooks, after the other hooks
void unityanim_frame(void);                                 // UnityMain, after each frame
#endif
