// unityforeach.c: Unity 2017.4's animation for-each jobs in batches (UA_JOB_BATCH)
#ifndef UNITYFOREACH_H
#define UNITYFOREACH_H
#include <stddef.h>
#include <stdint.h>
void unityforeach_on_load(uintptr_t base, size_t size);     // rows checked and the hook made
void unityforeach_frame(void);                              // UnityMain, after each frame
#endif
