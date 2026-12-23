// unitychanges.c: Unity 2017.4's lists of changed transforms without the job system when they are short (UA_CHANGES)
#ifndef UNITYCHANGES_H
#define UNITYCHANGES_H
#include <stddef.h>
#include <stdint.h>
void unitychanges_on_load(uintptr_t base, size_t size);         // rows checked (before any hook changes libunity)
void unitychanges_on_load_patch(uintptr_t base, size_t size);   // the hook made
void unitychanges_frame(void);                                  // UnityMain, after each frame
#endif
