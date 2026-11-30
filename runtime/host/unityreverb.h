// unityreverb.c: FMOD Ex's SFX reverb computed to the same bits with fewer instructions (UA_FMOD_REVERB)
#ifndef UNITYREVERB_H
#define UNITYREVERB_H
#include <stddef.h>
#include <stdint.h>
void unityreverb_on_load(uintptr_t base, size_t size);      // rows checked and the hook made
void unityreverb_frame(void);                               // UnityMain, after each frame
#endif
