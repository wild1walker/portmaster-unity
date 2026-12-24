// unityfind.c: Object.FindObjectsOfType of a script asks each object's class before the list is sorted (UA_FIND)
#ifndef UNITYFIND_H
#define UNITYFIND_H
#include <stddef.h>
#include <stdint.h>
void unityfind_on_load(uintptr_t base, size_t size);
void unityfind_on_load_patch(uintptr_t base, size_t size);
void unityfind_frame(void);
#endif
