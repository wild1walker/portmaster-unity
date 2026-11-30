// unityreverb.c: FMOD Ex's SFX reverb (ASfxDsp::DoDSPProcessing, the I3DL2 reverb behind Unity's AudioMixer "SFX
// Reverb" effect and AudioReverbZone) computed to the same bits with fewer instructions (UA_FMOD_REVERB; docs/runtime.md,
// docs/profiling.md "FMOD's mixer in Cuphead").
//
//   UA_FMOD_REVERB=1|check|0   (1 by default where the rows match: 2017.4.40f1 arm64-v8a; 0 off)
//        1      a block whose parameters did not change since the last one (every interpolation flag of the block
//               would be 0) is computed by ours; any other block (a parameter ramp, a line count other than 8, more
//               than 8 or no channels, an empty block) by FMOD's own function
//        check  every block ours would compute is computed twice from the same state: FMOD's function first, then the
//               object, its delay lines and the output put back as they were and ours run; the object, every delay
//               line, the filter states and the output compared byte for byte (`[unityreverb]` lines every 600
//               frames: mismatches must stay 0). A mismatching block keeps FMOD's result
//
// What FMOD does (2017.4.40f1 arm64-v8a, read from the disassembly; FMOD Ex 4.44.56). DoDSPProcessing(this, in, out,
// channels, length, unused, dry, speaker mask) runs once per DSP block on FMOD's mixer thread. It first writes
// in + 1e-15 (even frames) / in - 1e-15 (odd frames) to out, folds out to mono (BlockProcessInput, into this+8), then
// for each parameter compares the new value with the last block's and, where it changed, sets a flag so that the block
// ramps from the old value to the new one ((n - i) * old + i * new) / n. Then per frame: a two-pole lowpass, an
// optional biquad, an early-reflection delay line (one write tap, nine read taps), two allpasses, a delay with eight
// taps, eight late lines (each: early tap * gain + line read * line gain, times the late gain, through a one-pole
// lowpass), a butterfly matrix over the eight lowpass outputs written back into the lines, and per output channel
// the sum of 8/channels taps and line reads (+ in * dry). Every delay index lives in the object and is loaded,
// decremented, masked and stored again on every frame, and every flag and gain is reloaded per frame and per line:
// about 700 instructions a frame. In Cuphead the effect is 39 - 40 % of the mixer thread (muOS: 16 % of a core).
// The parameters change only when the game sets them (a snapshot transition): in all other blocks every flag is 0.
//
// Ours (those blocks): the same setup stores, then the frame loop with the indices, gains and filter states in
// registers and written back once at the end; each value is the same sequence of IEEE single-precision multiplies,
// adds and subtracts as FMOD's (fmul, fadd, fsub only: this file is built without contraction into fused
// multiply-adds, as FMOD's code has none), with the same operands, so the same bits under the same FPCR (the mixer
// thread's own: ours runs on it). Loads and stores keep FMOD's order where a buffer is written and read in the same
// frame (the early line: written, then read at a tap that may be the same index; the eight-tap delay likewise;
// in and out may be one buffer).
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include "unityreverb.h"
#include "unityhooks.h"

#pragma GCC optimize("fp-contract=off")

enum { ISA_A64 = 'x' };
#define row uh_row

#if defined(__aarch64__)
enum { R_DSP, R_BLOCKIN, NROWS };
static const struct row g_rows[NROWS] = {
    { "2017.4.40f1 arm64-v8a", "ASfxDsp::DoDSPProcessing", 0xa5e3b4, 0xb44, ISA_A64, 0x7b86b810c5c43774ull },
    { "2017.4.40f1 arm64-v8a", "ASfxDsp::BlockProcessInput", 0xa5eef8, 0x214, ISA_A64, 0x00a4b6572af72763ull },
};
static const uint32_t g_const_even = 0xf15000 + 1716, g_const_odd = 0xf15000 + 2012;   // +1e-15, -1e-15 (adrp/ldr in the rows)

typedef void (*dsp_fn)(void *, float *, float *, int, unsigned, float, float, unsigned short);
static dsp_fn o_dsp;
static int g_mode;                      // 0 off, 1 ours, 2 check
static float g_even, g_odd;
static unsigned long c_blocks, c_ours, c_fmod, c_check, c_mismatch, c_frame;

#define F(o) (*(float *)(b + (o)))
#define U(o) (*(uint32_t *)(b + (o)))
#define P(o) (*(float **)(b + (o)))
#define B8(o) (*(uint8_t *)(b + (o)))
static inline uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// BlockProcessInput(this, length, channels, out): out (interleaved) folded into the mono buffer at this+8
static void block_in(char *b, unsigned len, int ch, const float *x)
{
    float *m = P(8);
    if (ch == 1) { memmove(m, x, (size_t)len * 4); return; }
    if (ch == 8 || ch == 6) {
        for (unsigned q = len >> 2; q; q--, m += 4)
            for (int s = 0; s < 4; s++, x += ch) {
                float a = x[0] + x[1];
                for (int c = 2; c < ch; c++) a = a + x[c];
                m[s] = a;
            }
        return;
    }
    for (unsigned i = 0, k = 0; i < len; i++, k += (unsigned)ch) {
        m[i] = 0.0f;
        for (int c = 0; c < ch; c++) m[i] = x[k + c] + m[i];
    }
}

// would every interpolation flag of this block be 0? (the comparisons FMOD's setup makes, nothing written)
static int steady(const char *b)
{
    for (int k = 0; k < 9; k++) if (U(1196 + 4 * k) != U(1232 + 4 * k)) return 0;
    for (int k = 0; k < 8; k++) {
        if (U(848 + 4 * k) != U(880 + 4 * k)) return 0;
        if (!(F(536 + 4 * k) == F(600 + 4 * k))) return 0;
        if (!(F(92 + 4 * k) == F(228 + 4 * k))) return 0;
    }
    return F(688) == F(704) && F(684) == F(720) && F(32) == F(48) && F(664) == F(680) && F(724) == F(740);
}

// ours: a steady block (steady() was true), 1 <= ch <= 8, len > 0, 8 lines
__attribute__((target("tune=cortex-a53"), optimize("O3")))
static void dsp_ours(char *b, float *in, float *out, int ch, unsigned len, float dry, unsigned mask)
{
    // the offset copy and the fold (FMOD's first loops: by channel, even frames then odd ones)
    for (int c = 0; c < ch; c++) {
        for (unsigned i = 0, k = (unsigned)c; i < len; i += 2, k += 2u * (unsigned)ch) out[k] = in[k] + g_even;
        for (unsigned i = 1, k = (unsigned)ch + (unsigned)c; i < len; i += 2, k += 2u * (unsigned)ch) out[k] = in[k] + g_odd;
    }
    block_in(b, len, ch, out);
    // the setup's stores in a steady block
    const uint32_t em = U(1284);
    for (int k = 0; k < 9; k++) { U(1292 + 4 * k) = (U(1196 + 4 * k) + U(1288) - 1) & em; B8(1268 + k) = 0; }
    for (int k = 0; k < 8; k++) {
        uint32_t w = U(1016 + 4 * k), m = U(984 + 4 * k);
        U(1048 + 4 * k) = (U(848 + 4 * k) + w - 1) & m;
        U(1112 + 4 * k) = (U(912 + 4 * k) + w - 1) & m;
        B8(976 + k) = 0;
        float g = F(536 + 4 * k);
        F(568 + 4 * k) = g;
        U(632 + 4 * k) = fb(g);
        float l = F(92 + 4 * k);
        F(132 + 4 * k) = l;
        F(164 + 4 * k) = 1.0f - l;
        B8(124 + k) = 0;
    }
    { float s = F(688); F(696) = s; B8(692) = 0; F(704) = s; }
    { float s = F(684); F(712) = s; B8(708) = 0; F(720) = s; }
    { float s = F(32); F(40) = s; B8(36) = 0; }
    { float s = F(664); F(672) = s; B8(668) = 0; F(680) = s; }
    { float s = F(724); F(732) = s; B8(728) = 0; F(740) = s; }

    // the frame loop's constants and state
    const float gA = F(40), gB = F(672), gC = F(732), gD = F(712), gE = F(696), ap = F(744);
    const float nA = 1.0f - gA;
    const int bq = !(F(80) == 0.0f);
    const float c60 = F(60), c64 = F(64), c68 = F(68), c72 = F(72), c76 = F(76);
    float z52 = F(52), z56 = F(56), z84 = F(84), z88 = F(88);
    const float *mono = P(8);
    float *lp = P(520), *mx = P(528);
    float lg[8], l1[8], l2[8], lv[8];
    for (int k = 0; k < 8; k++) { lv[k] = lp[k]; lg[k] = F(568 + 4 * k); l1[k] = F(132 + 4 * k); l2[k] = F(164 + 4 * k); }
    // the 46 delay streams: an index into a ring buffer, decremented and masked before each access, as FMOD does.
    // Run in segments in which no stream wraps: the j-th access of a segment is then buf[x - 1 - j] for the x the
    // segment starts with (x in 1 .. mask + 1, where 0 is taken as mask + 1: (0 - 1) & mask = mask)
    enum { S_EW, S_E0, S_ET, S_A1W = S_ET + 8, S_A1R, S_A2W, S_A2R, S_DW, S_DT, S_LR = S_DT + 7, S_LW = S_LR + 8, S_LO = S_LW + 8, NS = S_LO + 8 };
    uint32_t X[NS], Mk[NS];
    float *Bf[NS];
    unsigned char on[NS];
    static const uint16_t xo[NS] = { 1288, 1292, 1296, 1300, 1304, 1308, 1312, 1316, 1320, 1324, 1520, 1528, 1524, 1532, 1440,
        1444, 1448, 1452, 1456, 1460, 1464, 1468, 1048, 1052, 1056, 1060, 1064, 1068, 1072, 1076, 1016, 1020, 1024, 1028, 1032,
        1036, 1040, 1044, 1112, 1116, 1120, 1124, 1128, 1132, 1136, 1140 };
    const int per = 8 / ch;
    for (int q = 0; q < NS; q++) { X[q] = U(xo[q]); on[q] = 1; }
    for (int q = 0; q < S_A1W; q++) { Bf[q] = P(1144); Mk[q] = em; }
    Bf[S_A1W] = Bf[S_A1R] = P(1472); Mk[S_A1W] = Mk[S_A1R] = U(1512);
    Bf[S_A2W] = Bf[S_A2R] = P(1480); Mk[S_A2W] = Mk[S_A2R] = U(1516);
    for (int q = S_DW; q < S_LR; q++) { Bf[q] = P(1368); Mk[q] = U(1436); }
    for (int k = 0; k < 8; k++)
        for (int t = 0; t < 3; t++) { Bf[S_LR + 8 * t + k] = P(752 + 8 * k); Mk[S_LR + 8 * t + k] = U(984 + 4 * k); }
    for (int k = 0; k < 8; k++)                          // an output read moves only for a channel in the mask
        on[S_LO + k] = k < ch * per && ((1u << (k % ch)) & mask);
    float M[24];
    float T[8];
    float *pp[NS];
#if defined(__ARM_NEON)
    const float32x4_t vgE = vdupq_n_f32(gE), vgC = vdupq_n_f32(gC), vgB = vdupq_n_f32(gB);
    const float32x4_t vlg0 = vld1q_f32(lg), vlg1 = vld1q_f32(lg + 4), vl10 = vld1q_f32(l1), vl11 = vld1q_f32(l1 + 4);
    const float32x4_t vl20 = vld1q_f32(l2), vl21 = vld1q_f32(l2 + 4);
    float32x4_t vl0 = vld1q_f32(lv), vl1 = vld1q_f32(lv + 4), vM0 = vdupq_n_f32(0), vM1 = vM0, vN0 = vM0, vN1 = vM0, vQ0 = vM0, vQ1 = vM0;
    static const uint32_t selp[4] = { ~0u, 0, ~0u, 0 }, selh[4] = { ~0u, ~0u, 0, 0 };
    const uint32x4_t sel_pair = vld1q_u32(selp), sel_half = vld1q_u32(selh);
#endif
    unsigned i = 0;
    while (i < len) {
        unsigned n = len - i;
        for (int q = 0; q < NS; q++) {
            if (!on[q]) continue;
            if (X[q] == 0) X[q] = Mk[q] + 1;
            if (X[q] < n) n = X[q];
            pp[q] = Bf[q] + (X[q] - 1);
        }
        float *const pew = pp[S_EW], *const pe0 = pp[S_E0], *const pa1w = pp[S_A1W], *const pa1r = pp[S_A1R];
        float *const pa2w = pp[S_A2W], *const pa2r = pp[S_A2R], *const pdw = pp[S_DW];
        for (unsigned j = 0; j < n; j++, i++) {
            const long o = -(long)j;
            float x = mono[i] * gA;
            x = x + nA * z52;
            float y = gA * x;
            y = y + nA * z56;
            z52 = x; z56 = y;
            if (bq) {
                float u = y * c60 + z84;
                float v = y * c64 + z88;
                z84 = v + u * c72;
                z88 = y * c68 + u * c76;
                y = u;
            }
            pew[o] = y;
            float e = gD * pe0[o];
            float v1 = pa1r[o] - e * ap;
            pa1w[o] = e + ap * v1;
            float v2 = pa2r[o] - v1 * ap;
            pa2w[o] = v1 + ap * v2;
            T[0] = v2;
            pdw[o] = v2;
            _Pragma("GCC unroll 8") for (int k = 0; k < 7; k++) T[k + 1] = pp[S_DT + k][o];
#if defined(__ARM_NEON)
            // the eight lines side by side (each lane: the scalar code's operations on that line, in its order)
            float32x4_t e0 = vdupq_n_f32(0), e1 = e0, r0 = e0, r1 = e0;
            e0 = vld1q_lane_f32(pp[S_ET + 0] + o, e0, 0); e0 = vld1q_lane_f32(pp[S_ET + 1] + o, e0, 1);
            e0 = vld1q_lane_f32(pp[S_ET + 2] + o, e0, 2); e0 = vld1q_lane_f32(pp[S_ET + 3] + o, e0, 3);
            e1 = vld1q_lane_f32(pp[S_ET + 4] + o, e1, 0); e1 = vld1q_lane_f32(pp[S_ET + 5] + o, e1, 1);
            e1 = vld1q_lane_f32(pp[S_ET + 6] + o, e1, 2); e1 = vld1q_lane_f32(pp[S_ET + 7] + o, e1, 3);
            r0 = vld1q_lane_f32(pp[S_LR + 0] + o, r0, 0); r0 = vld1q_lane_f32(pp[S_LR + 1] + o, r0, 1);
            r0 = vld1q_lane_f32(pp[S_LR + 2] + o, r0, 2); r0 = vld1q_lane_f32(pp[S_LR + 3] + o, r0, 3);
            r1 = vld1q_lane_f32(pp[S_LR + 4] + o, r1, 0); r1 = vld1q_lane_f32(pp[S_LR + 5] + o, r1, 1);
            r1 = vld1q_lane_f32(pp[S_LR + 6] + o, r1, 2); r1 = vld1q_lane_f32(pp[S_LR + 7] + o, r1, 3);
            float32x4_t s0 = vmulq_f32(e0, vgE), s1 = vmulq_f32(e1, vgE);
            float32x4_t q0 = vmulq_f32(vlg0, r0), q1 = vmulq_f32(vlg1, r1);
            s0 = vmulq_f32(vgC, vaddq_f32(s0, q0)); s1 = vmulq_f32(vgC, vaddq_f32(s1, q1));
            vl0 = vaddq_f32(vmulq_f32(s0, vl10), vmulq_f32(vl0, vl20));
            vl1 = vaddq_f32(vmulq_f32(s1, vl11), vmulq_f32(vl1, vl21));
            // the matrix: M (pairs), N (halves), Q (the two vectors); x + gB*y and x - gB*y both made, the lanes chosen
            float32x4_t t0 = vmulq_f32(vgB, vrev64q_f32(vl0)), t1 = vmulq_f32(vgB, vrev64q_f32(vl1));
            vM0 = vbslq_f32(sel_pair, vaddq_f32(vl0, t0), vsubq_f32(vl0, t0));
            vM1 = vbslq_f32(sel_pair, vaddq_f32(vl1, t1), vsubq_f32(vl1, t1));
            t0 = vmulq_f32(vgB, vextq_f32(vM0, vM0, 2)); t1 = vmulq_f32(vgB, vextq_f32(vM1, vM1, 2));
            vN0 = vbslq_f32(sel_half, vaddq_f32(vM0, t0), vsubq_f32(vM0, t0));
            vN1 = vbslq_f32(sel_half, vaddq_f32(vM1, t1), vsubq_f32(vM1, t1));
            vQ0 = vaddq_f32(vN0, vmulq_f32(vgB, vN1));
            vQ1 = vsubq_f32(vN1, vmulq_f32(vgB, vN0));
            vst1q_lane_f32(pp[S_LW + 0] + o, vQ0, 1); vst1q_lane_f32(pp[S_LW + 1] + o, vQ0, 2);
            vst1q_lane_f32(pp[S_LW + 2] + o, vQ0, 3); vst1q_lane_f32(pp[S_LW + 3] + o, vQ1, 0);
            vst1q_lane_f32(pp[S_LW + 4] + o, vQ1, 1); vst1q_lane_f32(pp[S_LW + 5] + o, vQ1, 2);
            vst1q_lane_f32(pp[S_LW + 6] + o, vQ1, 3); vst1q_lane_f32(pp[S_LW + 7] + o, vQ0, 0);
#else
            _Pragma("GCC unroll 8") for (int k = 0; k < 8; k++) {
                float s = pp[S_ET + k][o] * gE;
                float l = lg[k] * pp[S_LR + k][o];
                s = gC * (s + l);
                s = s * l1[k] + lv[k] * l2[k];
                lv[k] = s;
            }
            // the matrix (FMOD's order of operations, into M[0..23] as FMOD stores them)
            float L0 = lv[0], L1 = lv[1], L2 = lv[2], L3 = lv[3], L4 = lv[4], L5 = lv[5], L6 = lv[6], L7 = lv[7];
            float M0 = L0 + gB * L1, M1 = L1 - gB * L0, M2 = L2 + gB * L3, M3 = L3 - gB * L2;
            float M4 = L4 + gB * L5, M5 = L5 - gB * L4, M6 = L6 + gB * L7, M7 = L7 - gB * L6;
            float N0 = M0 + gB * M2, N1 = M1 + gB * M3, N2 = M2 - gB * M0, N3 = M3 - gB * M1;
            float N4 = M4 + gB * M6, N5 = M5 + gB * M7, N6 = M6 - gB * M4, N7 = M7 - gB * M5;
            float Q16 = N0 + gB * N4, Q17 = N1 + gB * N5, Q18 = N2 + gB * N6, Q19 = N3 + gB * N7;
            float Q20 = N4 - gB * N0, Q21 = N5 - gB * N1, Q22 = N6 - gB * N2, Q23 = N7 - gB * N3;
            M[0] = M0; M[1] = M1; M[2] = M2; M[3] = M3; M[4] = M4; M[5] = M5; M[6] = M6; M[7] = M7;
            M[8] = N0; M[9] = N1; M[10] = N2; M[11] = N3; M[12] = N4; M[13] = N5; M[14] = N6; M[15] = N7;
            M[16] = Q16; M[17] = Q17; M[18] = Q18; M[19] = Q19; M[20] = Q20; M[21] = Q21; M[22] = Q22; M[23] = Q23;
            pp[S_LW + 0][o] = Q17; pp[S_LW + 1][o] = Q18; pp[S_LW + 2][o] = Q19; pp[S_LW + 3][o] = Q20;
            pp[S_LW + 4][o] = Q21; pp[S_LW + 5][o] = Q22; pp[S_LW + 6][o] = Q23; pp[S_LW + 7][o] = Q16;
#endif
            // the output
            unsigned base = i * (unsigned)ch;
            for (int c = 0; c < ch; c++) {
                unsigned at = (unsigned)c + base;
                if (!((1u << c) & mask)) { memcpy(&out[at], &in[at], 4); continue; }
                float st = 0.0f, sl = 0.0f;
                for (int jj = 0, q = c; jj < per; jj++, q += ch) {
                    st = st + T[q];
                    sl = sl + pp[S_LO + q][o];
                }
                if (dry == 0.0f) out[at] = sl + st;
                else { st = st + in[at] * dry; out[at] = sl + st; }
            }
        }
        for (int q = 0; q < NS; q++) if (on[q]) X[q] -= n;
    }
    F(52) = z52; F(56) = z56;
    if (bq) { F(84) = z84; F(88) = z88; }
    for (int q = 0; q < NS; q++) if (on[q]) U(xo[q]) = X[q] & Mk[q];
#if defined(__ARM_NEON)
    vst1q_f32(lv, vl0); vst1q_f32(lv + 4, vl1);
    vst1q_f32(M, vM0); vst1q_f32(M + 4, vM1); vst1q_f32(M + 8, vN0); vst1q_f32(M + 12, vN1); vst1q_f32(M + 16, vQ0); vst1q_f32(M + 20, vQ1);
#endif
    for (int k = 0; k < 8; k++) lp[k] = lv[k];
    memcpy(mx, M, sizeof M);
}

#ifndef UNITYREVERB_CORE_ONLY             // (test/test_unityreverb.c builds the part above alone)
// --- check mode: the regions DoDSPProcessing reads or writes
struct region { void *p; size_t n; };
static int regions(char *b, float *in, float *out, int ch, unsigned len, struct region *r)
{
    int n = 0;
    r[n++] = (struct region){ b, 0x600 };
    r[n++] = (struct region){ P(8), (size_t)len * 4 };
    r[n++] = (struct region){ P(520), 8 * 4 };
    r[n++] = (struct region){ P(528), 24 * 4 };
    r[n++] = (struct region){ P(1144), ((size_t)U(1284) + 1) * 4 };
    r[n++] = (struct region){ P(1472), ((size_t)U(1512) + 1) * 4 };
    r[n++] = (struct region){ P(1480), ((size_t)U(1516) + 1) * 4 };
    r[n++] = (struct region){ P(1368), ((size_t)U(1436) + 1) * 4 };
    for (int k = 0; k < 8; k++) r[n++] = (struct region){ P(752 + 8 * k), ((size_t)U(984 + 4 * k) + 1) * 4 };
    r[n++] = (struct region){ out, (size_t)len * (size_t)ch * 4 };
    if (in != out) r[n++] = (struct region){ in, (size_t)len * (size_t)ch * 4 };
    return n;
}
static void save(const struct region *r, int n, char *to) { for (int i = 0; i < n; i++) { memcpy(to, r[i].p, r[i].n); to += r[i].n; } }
static void put(const struct region *r, int n, const char *from) { for (int i = 0; i < n; i++) { memcpy(r[i].p, from, r[i].n); from += r[i].n; } }
static int same(const struct region *r, int n, const char *as) { for (int i = 0; i < n; i++) { if (memcmp(r[i].p, as, r[i].n)) return 0; as += r[i].n; } return 1; }

static void dsp_hook(void *self, float *in, float *out, int ch, unsigned len, float unused, float dry, unsigned short mask)
{
    char *b = self;
    __atomic_add_fetch(&c_blocks, 1, __ATOMIC_RELAXED);
    if (len == 0 || ch < 1 || ch > 8 || *(int32_t *)(b + 748) != 8 || !steady(b)) {
        __atomic_add_fetch(&c_fmod, 1, __ATOMIC_RELAXED);
        o_dsp(self, in, out, ch, len, unused, dry, mask);
        return;
    }
    if (g_mode == 2) {
        struct region r[20];
        int n = regions(b, in, out, ch, len, r);
        size_t tot = 0;
        for (int i = 0; i < n; i++) tot += r[i].n;
        static __thread char *bufA, *bufR;
        static __thread size_t cap;
        if (tot > cap) { free(bufA); free(bufR); cap = tot; bufA = malloc(cap); bufR = malloc(cap); }
        if (!bufA || !bufR) { cap = 0; o_dsp(self, in, out, ch, len, unused, dry, mask); return; }
        save(r, n, bufA);
        o_dsp(self, in, out, ch, len, unused, dry, mask);
        save(r, n, bufR);
        put(r, n, bufA);
        dsp_ours(b, in, out, ch, len, dry, mask);
        __atomic_add_fetch(&c_check, 1, __ATOMIC_RELAXED);
        if (!same(r, n, bufR)) {
            if (__atomic_add_fetch(&c_mismatch, 1, __ATOMIC_RELAXED) <= 5) {
                const char *as = bufR;
                for (int i = 0; i < n; i++) {
                    if (memcmp(r[i].p, as, r[i].n)) {
                        size_t j = 0; while (((const char *)r[i].p)[j] == as[j]) j++;
                        fprintf(stderr, "[unityreverb] check: mismatch in region %d (%zu bytes) at byte %zu (ch %d len %u dry %g)\n",
                                i, r[i].n, j, ch, len, dry);
                    }
                    as += r[i].n;
                }
            }
            put(r, n, bufR);                             // FMOD's result stays
        }
        return;
    }
    __atomic_add_fetch(&c_ours, 1, __ATOMIC_RELAXED);
    dsp_ours(b, in, out, ch, len, dry, mask);
}

void unityreverb_on_load(uintptr_t base, size_t size)
{
    const char *v = getenv("UA_FMOD_REVERB");
    if (!v || !*v) v = "1";                              // (on by default where the rows match: exact, see above; =0 off)
    if (!strcmp(v, "0")) return;
    if (!strcmp(v, "1")) g_mode = 1;
    else if (!strcmp(v, "check")) g_mode = 2;
    else { fprintf(stderr, "[unityreverb] UA_FMOD_REVERB=%s: not 1 or check; off\n", v); return; }
    for (int i = 0; i < NROWS; i++)
        if (!unityhooks_matches(&g_rows[i], base, size)) {
            if (getenv("UA_FMOD_REVERB"))
                fprintf(stderr, "[unityreverb] UA_FMOD_REVERB: this libunity.so is not one whose %s was read; FMOD's own reverb\n", g_rows[i].func);
            g_mode = 0;
            return;
        }
    if (g_const_odd + 4 > size) { g_mode = 0; return; }
    memcpy(&g_even, (const void *)(base + g_const_even), 4);
    memcpy(&g_odd, (const void *)(base + g_const_odd), 4);
    if (unityhooks_hook(base + g_rows[R_DSP].off, ISA_A64, (void *)dsp_hook, (void **)&o_dsp) != 0) {
        fprintf(stderr, "[unityreverb] UA_FMOD_REVERB: hook failed; FMOD's own reverb\n");
        g_mode = 0;
        return;
    }
    fprintf(stderr, "[unityreverb] UA_FMOD_REVERB=%s: FMOD's SFX reverb blocks with unchanged parameters computed by ours "
            "(the same operations, bit for bit; libunity %s; offsets %g %g)\n", g_mode == 1 ? "1" : "check", g_rows[0].unity, g_even, g_odd);
}

void unityreverb_frame(void)
{
    if (!g_mode || ++c_frame % 600) return;
    unsigned long bl = __atomic_exchange_n(&c_blocks, 0, __ATOMIC_RELAXED), ours = __atomic_exchange_n(&c_ours, 0, __ATOMIC_RELAXED),
                  fm = __atomic_exchange_n(&c_fmod, 0, __ATOMIC_RELAXED), ck = __atomic_exchange_n(&c_check, 0, __ATOMIC_RELAXED);
    fprintf(stderr, "[unityreverb] frame %lu: last 600 frames %lu reverb blocks, %lu ours, %lu FMOD's (a parameter ramp)", c_frame, bl, ours, fm);
    if (g_mode == 2) fprintf(stderr, "; check: %lu compared, %lu mismatches in all", ck, __atomic_load_n(&c_mismatch, __ATOMIC_RELAXED));
    fprintf(stderr, "\n");
}
#endif
#else
void unityreverb_on_load(uintptr_t base, size_t size) { (void)base; (void)size; }
void unityreverb_frame(void) {}
#endif
