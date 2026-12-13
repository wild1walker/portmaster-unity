// UA_GL_TEXGRAD: fragment shaders' texture() reads of 2D samplers given explicit gradients (gltexgrad.c).
#ifndef GLTEXGRAD_H
#define GLTEXGRAD_H
#include <stddef.h>

// on (1) or off (0): UA_GL_TEXGRAD=1|0, else (unset or auto) on where PowerVR's kernel driver pvrsrvkm runs (its
// node /dev/pvrsrvkm, or a DRM device in /sys/class/drm it drives). The answer is worked out once and kept.
int texgrad_on(void);
// as texgrad_on, with the node and the DRM class folder to look in given (tests); not kept
int texgrad_setting(const char *env, const char *node, const char *drm);
// <data>/cache: Unity's program binary cache emptied once when the rule's state changed since the last run
// (data/cache/uatexgrad.on), before the player starts
void texgrad_cache(const char *cache_dir);
// the source with its eligible reads rewritten (malloc'd), or NULL when nothing changed; *done and *left count
// the reads rewritten and the texture() calls left as they were
char *texgrad_rewrite(const char *src, size_t n, int *done, int *left);
#endif
