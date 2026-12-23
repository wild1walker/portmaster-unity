// unityrays.c: Unity 2017.4's 2D ray and line casts in one walk of the collider tree (UA_RAYS)
#ifndef UNITYRAYS_H
#define UNITYRAYS_H
#include <stddef.h>
#include <stdint.h>
void unityrays_on_load(uintptr_t base, size_t size);            // rows checked (before any hook changes libunity)
void unityrays_on_load_patch(uintptr_t base, size_t size);      // the hook made
void unityrays_frame(void);                                     // UnityMain, after each frame
#endif
