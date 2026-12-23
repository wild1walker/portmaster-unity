// unitypolys.c: Unity 2017.4's polygon colliders built again from shapes it cut before (UA_POLYS)
#ifndef UNITYPOLYS_H
#define UNITYPOLYS_H
#include <stddef.h>
#include <stdint.h>
void unitypolys_on_load(uintptr_t base, size_t size);
void unitypolys_on_load_patch(uintptr_t base, size_t size);
void unitypolys_frame(void);
#endif
