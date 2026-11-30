// test_unityreverb.c <libunity.so>: FMOD's own ASfxDsp::DoDSPProcessing and BlockProcessInput (their bytes mapped from the
// 2017.4.40f1 arm64-v8a libunity.so the caller names, with the constant page they read; nothing of Unity's is in this
// tree) against unityreverb.c's dsp_ours, from the same random states: 40 states x 60 blocks (2, 3, 4, 6, 8 channels,
// in-place buffers, dry 0 and not, channel masks, the biquad on and off, odd lengths, ring-buffer wraps, ramp blocks
// for FMOD between). Every byte of the object, the delay lines, filter states and output compared. Linux aarch64 only
// (FMOD's code uses x18, which macOS clears): in the ua-build-arm64 image or on a handheld,
//   gcc -O2 -w test/test_unityreverb.c -o /tmp/trv && /tmp/trv <libunity.so>   (SMALL=1: 256-entry lines, many wraps)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <pthread.h>
#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#endif
#ifdef __APPLE__
#define JITFLAG MAP_JIT
#define WP(x) pthread_jit_write_protect_np(x)
#define ICI(p,n) sys_icache_invalidate(p,n)
#else
#define JITFLAG 0
#define WP(x)
#define ICI(p,n) __builtin___clear_cache((char*)(p),(char*)(p)+(n))
#endif
#define UNITYREVERB_CORE_ONLY
#include "../unityreverb.c"
typedef void (*dsp_fn)(void *, float *, float *, int, unsigned, float, float, unsigned short);
static uint32_t rnd(void) { static uint64_t s = 88172645463325252ull; s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)s; }
static float rf(void) { return (rnd() / 4294967296.0f) * 2 - 1; }
struct st { char o[0x600]; float *bufs[16]; };
static int M_EB = 8191, M_A1 = 1023, M_A2 = 511, M_D3 = 2047;
static int LM[8] = { 2047, 2047, 4095, 4095, 2047, 4095, 2047, 4095 };
static void mk(struct st *s, unsigned maxlen)
{
    char *b = s->o; memset(b, 0, sizeof s->o);
    for (int i = 0; i < 0x600; i += 4) { float f = rf() * 0.5f; memcpy(b + i, &f, 4); }
    #define PSET(off, n) do { float *p = calloc((n), 4); for (unsigned q = 0; q < (unsigned)(n); q++) p[q] = rf() * 0.3f; memcpy(b + (off), &p, 8); } while (0)
    PSET(8, maxlen); PSET(520, 8); PSET(528, 24); PSET(1144, M_EB + 1); PSET(1472, M_A1 + 1); PSET(1480, M_A2 + 1); PSET(1368, M_D3 + 1);
    for (int k = 0; k < 8; k++) PSET(752 + 8 * k, LM[k] + 1);
    U(1284) = M_EB; U(1288) = rnd() & M_EB; U(1512) = M_A1; U(1516) = M_A2; U(1436) = M_D3;
    U(1520) = rnd() & M_A1; U(1528) = rnd() & M_A1; U(1524) = rnd() & M_A2; U(1532) = rnd() & M_A2; U(1440) = rnd() & M_D3;
    for (int k = 0; k < 7; k++) U(1444 + 4 * k) = rnd() & M_D3;
    for (int k = 0; k < 9; k++) { U(1196 + 4 * k) = 1 + rnd() % (M_EB / 3); U(1232 + 4 * k) = rnd() % (M_EB / 3); U(1292 + 4 * k) = rnd() & M_EB; U(1328 + 4 * k) = rnd() & M_EB; }
    for (int k = 0; k < 8; k++) { U(984 + 4 * k) = LM[k]; U(1016 + 4 * k) = rnd() & LM[k]; U(848 + 4 * k) = 1 + rnd() % (LM[k] / 2); U(880 + 4 * k) = 7; U(912 + 4 * k) = 1 + rnd() % (LM[k] / 2);
        U(1048 + 4 * k) = rnd() & LM[k]; U(1080 + 4 * k) = rnd() & LM[k]; U(1112 + 4 * k) = rnd() & LM[k]; }
    *(int32_t *)(b + 748) = 8;
    F(80) = 0.5f;
}
static void clone(struct st *d, const struct st *s, unsigned maxlen)
{
    memcpy(d->o, s->o, sizeof d->o); char *b = d->o; const char *sb = s->o;
    int offs[] = { 8, 520, 528, 1144, 1472, 1480, 1368, 752, 760, 768, 776, 784, 792, 800, 808 };
    size_t ns[] = { maxlen, 8, 24, M_EB + 1, M_A1 + 1, M_A2 + 1, M_D3 + 1 };
    for (int i = 0; i < 15; i++) { size_t n = i < 7 ? ns[i] : (size_t)LM[i - 7] + 1; float *p = malloc(n * 4); memcpy(p, *(float **)(sb + offs[i]), n * 4); memcpy(b + offs[i], &p, 8); }
}
static int cmp(const struct st *x, const struct st *y, unsigned maxlen)
{
    const char *a = x->o, *b = y->o; int bad = 0;
    for (int i = 0; i < 0x600; i++) {
        int isptr = (i >= 8 && i < 16) || (i >= 520 && i < 536) || (i >= 1144 && i < 1152) || (i >= 1472 && i < 1488) || (i >= 1368 && i < 1376) || (i >= 752 && i < 816);
        if (!isptr && a[i] != b[i]) { if (bad++ < 5) printf("  obj byte %d differs\n", i); }
    }
    int offs[] = { 8, 520, 528, 1144, 1472, 1480, 1368, 752, 760, 768, 776, 784, 792, 800, 808 };
    size_t ns[] = { maxlen, 8, 24, M_EB + 1, M_A1 + 1, M_A2 + 1, M_D3 + 1 };
    for (int i = 0; i < 15; i++) { size_t n = i < 7 ? ns[i] : (size_t)LM[i - 7] + 1;
        if (memcmp(*(float **)(a + offs[i]), *(float **)(b + offs[i]), n * 4)) { if (bad++ < 5) printf("  buffer at %d differs\n", offs[i]); } }
    return bad;
}
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *lib = malloc(sz); fread(lib, 1, sz, f); fclose(f);
    size_t lo = 0xa5e000, hi = 0xf16000;
    char *m = mmap(NULL, hi - lo, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | JITFLAG, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    WP(0);
    memcpy(m + (0xa5e3b4 - lo), lib + 0xa5e3b4, 0xa5f10c - 0xa5e3b4);
    memcpy(m + (0xf15000 - lo), lib + 0xf15000, 0x1000);
    WP(1);
    ICI(m, hi - lo);
    memcpy(&g_even, lib + 0xf15000 + 1716, 4); memcpy(&g_odd, lib + 0xf15000 + 2012, 4);
    dsp_fn orig = (dsp_fn)(m + (0xa5e3b4 - lo));
    if (getenv("SMALL")) { M_EB = 4095; M_A1 = M_A2 = M_D3 = 255; for (int k = 0; k < 8; k++) LM[k] = 255; }
    unsigned maxlen = 1024; int bad = 0, nours = 0, norig = 0;
    for (int trial = 0; trial < 40; trial++) {
        struct st A, B; mk(&A, maxlen); clone(&B, &A, maxlen);
        int ch = (int[]){ 2, 2, 2, 1, 4, 6, 8, 3 }[trial % 8]; if (ch == 1) ch = 2;   // (ch 1: memmove@plt not mapped)
        float dry = trial % 3 == 0 ? 0.0f : 0.7f; unsigned short mask = trial % 5 == 4 ? 0x1 : 0xffff;
        if (trial % 4 == 1) F2: { char *b = A.o; F(80) = 0.0f; b = B.o; F(80) = 0.0f; }
        for (int blk = 0; blk < 60; blk++) {
            unsigned len = (blk % 7 == 3) ? 1 + rnd() % maxlen : 512;
            if (ch == 8 || ch == 6) len &= ~3u; if (!len) len = 4;
            float *inA = malloc(len * ch * 4), *outA = malloc(len * ch * 4), *inB = malloc(len * ch * 4), *outB = malloc(len * ch * 4);
            for (unsigned q = 0; q < len * ch; q++) inA[q] = inB[q] = rf() * (blk % 9 == 0 ? 0.0f : 1.0f);
            int inplace = blk % 6 == 5;
            if (blk == 20 || blk == 40) { // a parameter change on both (a ramp block for FMOD)
                char *b = A.o; F(536) = rf(); F(688) = rf(); U(1196) = 1 + rnd() % 3000; b = B.o; F(536) = *(float *)(A.o + 536); F(688) = *(float *)(A.o + 688); U(1196) = *(uint32_t *)(A.o + 1196); }
            orig(A.o, inA, inplace ? inA : outA, ch, len, 0.0f, dry, mask);
            if (steady(B.o)) { dsp_ours(B.o, inB, inplace ? inB : outB, ch, len, dry, mask); nours++; }
            else { orig(B.o, inB, inplace ? inB : outB, ch, len, 0.0f, dry, mask); norig++; }
            int d = cmp(&A, &B, maxlen);
            if (memcmp(inplace ? inA : outA, inplace ? inB : outB, len * ch * 4)) { d++; float *x = inplace ? inA : outA, *y = inplace ? inB : outB; unsigned q=0; while (!memcmp(&x[q],&y[q],4)) q++; unsigned nd=0; for (unsigned r=0;r<len*ch;r++) nd += memcmp(&x[r],&y[r],4)!=0; printf("  out differs at %u of %u (%u differ): %.9g %.9g steadyB=%d\n", q, len*ch, nd, x[q], y[q], 0); }
            if (d) { printf("trial %d block %d ch %d len %u: %d differences\n", trial, blk, ch, len, d); bad++; if (bad > 5) return 1; }
            free(inA); free(outA); free(inB); free(outB);
        }
    }
    printf("ours %d blocks, FMOD's %d, %d bad\n", nours, norig, bad);
    return bad != 0;
}
