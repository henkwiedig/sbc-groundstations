// HDZero 720p60 decoder steps, used by hzview.c
#define _GNU_SOURCE
#include <arm_neon.h>
#include <complex.h>
#include <math.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#undef I
#define I_ _Complex_I
#include "tables.h"
typedef float16_t hf; typedef float complex cf;
#define RIN (45.28 / 27)              // input samples per signal sample
#define NT 16
#define NP 128
// ---- 1: 3+3 bit packets of chip/live3.c -> int8 planes (-14..14)
static void unpack3(const uint8_t *p, int8_t *I, int8_t *Q, int n) {
  const uint8x16_t m7 = vdupq_n_u8(7); const int8x16_t c7 = vdupq_n_s8(7);
  for (int i = 0; i < n; i += 64, p += 48) { const uint32x4x3_t v = vld3q_u32((const uint32_t *)p); uint8x16_t w[4] = {vreinterpretq_u8_u32(v.val[0]), vreinterpretq_u8_u32(v.val[1]), vreinterpretq_u8_u32(v.val[2])};
    w[3] = vorrq_u8(vorrq_u8(vandq_u8(vshrq_n_u8(w[0], 2), vdupq_n_u8(0x30)), vandq_u8(vshrq_n_u8(w[1], 4), vdupq_n_u8(12))), vshrq_n_u8(w[2], 6)); uint32x4x4_t a, b;
    for (int k = 0; k < 4; k++) { const uint8x16_t r = vrev32q_u8(w[k]); const uint16x8_t h = vreinterpretq_u16_s8(vsubq_s8(vreinterpretq_s8_u8(vshlq_n_u8(vandq_u8(vshrq_n_u8(r, 3), m7), 1)), c7)), l = vreinterpretq_u16_s8(vsubq_s8(vreinterpretq_s8_u8(vshlq_n_u8(vandq_u8(r, m7), 1)), c7)); a.val[k] = vreinterpretq_u32_u16(vtrn1q_u16(h, l)); b.val[k] = vreinterpretq_u32_u16(vtrn2q_u16(h, l)); }
    vst4q_u32((uint32_t *)(I + i), a); vst4q_u32((uint32_t *)(Q + i), b); }
}
// 4+4 bit packets of chip/live4.c -> int8 planes (-15..15), n a multiple of 16
static void unpack4(const uint8_t *p, int8_t *I, int8_t *Q, int n) {
  const int8x16_t c15 = vdupq_n_s8(15); const uint8x16_t m = vdupq_n_u8(30);
  for (int i = 0; i < n; i += 16, p += 16) { const uint8x16_t r = vrev32q_u8(vld1q_u8(p)); const uint16x8_t h = vreinterpretq_u16_s8(vsubq_s8(vreinterpretq_s8_u8(vandq_u8(vshrq_n_u8(r, 3), m)), c15)), l = vreinterpretq_u16_s8(vsubq_s8(vreinterpretq_s8_u8(vandq_u8(vshlq_n_u8(r, 1), m)), c15));
    vst1q_s8(I + i, vreinterpretq_s8_u16(vtrn1q_u16(h, l))); vst1q_s8(Q + i, vreinterpretq_s8_u16(vtrn2q_u16(h, l))); }
}
static int BITS = 4;                  // of I and Q; same range either way, so 4 bit numbers are twice as big: mixer() evens that out
// ---- 2: one symbol: resample to 27 MS/s, move the centre to 0
static int8_t tr[NP + 1][NT] __attribute__((aligned(16))); static hf mr[1024] __attribute__((aligned(16))), mi[1024] __attribute__((aligned(16)));
static double f0 = -2e6 / 45.28e6;    // signal centre, cycles per input sample
static void mixer(void) { for (int n = 0; n < 1024; n++) { const double a = -2 * M_PI * f0 * n * RIN; mr[n] = cos(a) / (BITS == 4 ? 2048 : 1024); mi[n] = sin(a) / (BITS == 4 ? 2048 : 1024); } }
static double FC = 11.8;
// The receiver adds a constant to I and Q = a tone on its own frequency, right on one carrier of the signal. Average it over about 64 packets, take it off after the resampler
static float dcI, dcQ; static int ndc, DCOFF = 1;
#define TSUM 190
static void dcmeas(const int8_t *I, const int8_t *Q, int n) { int32_t a = 0, b = 0; for (int i = 0; i < n; i += 16) { a += vaddlvq_s8(vld1q_s8(I + i)); b += vaddlvq_s8(vld1q_s8(Q + i)); } if (ndc < 64) ndc++; dcI += ((float)a / n - dcI) / ndc; dcQ += ((float)b / n - dcQ) / ndc; }
static void taps(void) { for (int p = 0; p <= NP; p++) { double g[NT], s = 0; for (int k = 0; k < NT; k++) { const double x = k - (NT / 2 - 1) - (double)p / NP, fc = FC / 45.28, w = .5 + .5 * cos(M_PI * x / (NT / 2 + .3)); g[k] = (fabs(x) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x)) * w; s += g[k]; }
    for (int k = 0; k < NT; k++) tr[p][k] = lrint(g[k] / s * TSUM); } }
static void resample_real(const int8_t *I, const int8_t *Q, double t, hf *re, hf *im) {
  const int64_t dz = llrint(RIN * 4294967296.0); int64_t z = llrint(t * 4294967296.0) + (1ll << (31 - 7)) - ((int64_t)(NT / 2 - 1) << 32); const int32x4_t o = vdupq_n_s32(0); const float16x8_t eI = vdupq_n_f16(DCOFF ? dcI * TSUM : 0), eQ = vdupq_n_f16(DCOFF ? dcQ * TSUM : 0);
  for (int n = 0; n < 1024; n += 8) { int32x4_t a[8], b[8];
#define ONE(j) { const int64_t i = z >> 32; const int8x16_t c = vld1q_s8(tr[(uint32_t)z >> 25]); z += dz; a[j] = vdotq_s32(o, vld1q_s8(I + i), c); b[j] = vdotq_s32(o, vld1q_s8(Q + i), c); }
    ONE(0) ONE(1) ONE(2) ONE(3) ONE(4) ONE(5) ONE(6) ONE(7)
    const int32x4_t r0 = vpaddq_s32(vpaddq_s32(a[0], a[1]), vpaddq_s32(a[2], a[3])), r1 = vpaddq_s32(vpaddq_s32(a[4], a[5]), vpaddq_s32(a[6], a[7])), q0 = vpaddq_s32(vpaddq_s32(b[0], b[1]), vpaddq_s32(b[2], b[3])), q1 = vpaddq_s32(vpaddq_s32(b[4], b[5]), vpaddq_s32(b[6], b[7]));
    const float16x8_t u = vsubq_f16(vcvtq_f16_s16(vcombine_s16(vqmovn_s32(r0), vqmovn_s32(r1))), eI), v = vsubq_f16(vcvtq_f16_s16(vcombine_s16(vqmovn_s32(q0), vqmovn_s32(q1))), eQ), c = vld1q_f16(mr + n), s = vld1q_f16(mi + n);
    vst1q_f16(re + n, vfmsq_f16(vmulq_f16(u, c), v, s)); vst1q_f16(im + n, vfmaq_f16(vmulq_f16(v, c), u, s)); }
}
// ---- 3: FFT 1024, radix 4, Stockham
static hf tw[6][256 + 64 + 16 + 4 + 8] __attribute__((aligned(16)));
static void fftinit(void) { for (int p = 0; p < 256; p++) for (int k = 1; k < 4; k++) { tw[2 * k - 2][p] = cos(2 * M_PI * p * k / 1024); tw[2 * k - 1][p] = -sin(2 * M_PI * p * k / 1024); } }
#define BF(w1r, w1i, w2r, w2i, w3r, w3i) \
  const float16x8_t ar = vaddq_f16(x0, x2), br = vsubq_f16(x0, x2), cr = vaddq_f16(x1, x3), dr = vsubq_f16(x1, x3), ai = vaddq_f16(y0, y2), bi = vsubq_f16(y0, y2), ci = vaddq_f16(y1, y3), di = vsubq_f16(y1, y3); \
  const float16x8_t o1r = vaddq_f16(br, di), o1i = vsubq_f16(bi, dr), o2r = vsubq_f16(ar, cr), o2i = vsubq_f16(ai, ci), o3r = vsubq_f16(br, di), o3i = vaddq_f16(bi, dr); float16x8x4_t U, V; \
  U.val[0] = vaddq_f16(ar, cr); V.val[0] = vaddq_f16(ai, ci); U.val[1] = vfmsq_f16(vmulq_f16(o1r, w1r), o1i, w1i); V.val[1] = vfmaq_f16(vmulq_f16(o1i, w1r), o1r, w1i); \
  U.val[2] = vfmsq_f16(vmulq_f16(o2r, w2r), o2i, w2i); V.val[2] = vfmaq_f16(vmulq_f16(o2i, w2r), o2r, w2i); U.val[3] = vfmsq_f16(vmulq_f16(o3r, w3r), o3i, w3i); V.val[3] = vfmaq_f16(vmulq_f16(o3i, w3r), o3r, w3i);
#define LD(o, st) const float16x8_t x0 = vld1q_f16(xr + (o)), x1 = vld1q_f16(xr + (o) + 256), x2 = vld1q_f16(xr + (o) + 512), x3 = vld1q_f16(xr + (o) + 768), y0 = vld1q_f16(xi + (o)), y1 = vld1q_f16(xi + (o) + 256), y2 = vld1q_f16(xi + (o) + 512), y3 = vld1q_f16(xi + (o) + 768);
static void fftA(hf *xr, hf *xi, hf *yr, hf *yi) { // steps 1 and 2 of 5; result in xr, xi
  for (int p = 0; p < 256; p += 8) { LD(p, 1) BF(vld1q_f16(tw[0] + p), vld1q_f16(tw[1] + p), vld1q_f16(tw[2] + p), vld1q_f16(tw[3] + p), vld1q_f16(tw[4] + p), vld1q_f16(tw[5] + p)) vst4q_f16(yr + 4 * p, U); vst4q_f16(yi + 4 * p, V); }
  hf *t; 
#define SW t = xr; xr = yr; yr = t; t = xi; xi = yi; yi = t;
  SW
#define D2(k) vcombine_f16(vdup_n_f16(tw[k][4 * p]), vdup_n_f16(tw[k][4 * p + 4]))
  for (int p = 0; p < 64; p += 2) { LD(4 * p, 4) BF(D2(0), D2(1), D2(2), D2(3), D2(4), D2(5)) uint64x2x4_t a, b; for (int k = 0; k < 4; k++) { a.val[k] = vreinterpretq_u64_f16(U.val[k]); b.val[k] = vreinterpretq_u64_f16(V.val[k]); } vst4q_u64((uint64_t *)(yr + 16 * p), a); vst4q_u64((uint64_t *)(yi + 16 * p), b); }
}
static void fftB(hf *xr, hf *xi, hf *yr, hf *yi) { hf *t; SW // steps 3 to 5; result in yr, yi; xr, xi are overwritten
  for (int s = 16; s <= 256; s *= 4) { SW const int m = 256 / s;
    for (int p = 0; p < m; p++) { const float16x8_t a = vdupq_n_f16(tw[0][p * s]), b = vdupq_n_f16(tw[1][p * s]), c = vdupq_n_f16(tw[2][p * s]), d = vdupq_n_f16(tw[3][p * s]), e = vdupq_n_f16(tw[4][p * s]), f = vdupq_n_f16(tw[5][p * s]);
      for (int q = 0; q < s; q += 8) { LD(s * p + q, s) BF(a, b, c, d, e, f) for (int k = 0; k < 4; k++) { vst1q_f16(yr + s * (4 * p + k) + q, U.val[k]); vst1q_f16(yi + s * (4 * p + k) + q, V.val[k]); } } } }
}
static void fft(hf *xr, hf *xi, hf *yr, hf *yi) { fftA(xr, xi, yr, yi); fftB(xr, xi, yr, yi); }
// ---- 4: equalize, hard bits, descramble
typedef struct { hf r[896], i[896]; } Sym;
static Sym Wq;                        // 1 / channel
static uint8_t cmpr[4][56][16], cmpn[4][56];
static void bitinit(void) { for (int o = 0; o < 4; o++) for (int c = 0; c < 56; c++) { int n = 0; memset(cmpr[o][c], 255, 16); for (int k = 15; k >= 0; k--) if (REC[o][16 * (55 - c) + k]) cmpr[o][c][n++] = k; cmpn[o][c] = n; } }
static void cplxramp(double a0, double da, hf *cr, hf *ci, hf *fr, hf *fi) { // coarse and fine phasors by recurrence
  float a = remainder(a0 - 448 * da, 2 * M_PI); cf z = cosf(a) + I_ * sinf(a), s = cosf(32 * da) + I_ * sinf(32 * da); for (int i = 0; i < 28; i++, z *= s) { cr[i] = crealf(z); ci[i] = cimagf(z); }
  z = 1; s = cosf(da) + I_ * sinf(da); for (int i = 0; i < 32; i++, z *= s) { fr[i] = crealf(z); fi[i] = cimagf(z); } }
static void equalize(const Sym *x, const hf *cr, const hf *ci, const hf *fr, const hf *fi, Sym *e) {
  for (int i = 0; i < 896; i += 8) { const float16x8_t p = vld1q_f16(fr + i % 32), q = vld1q_f16(fi + i % 32), a = vsubq_f16(vmulq_n_f16(p, cr[i / 32]), vmulq_n_f16(q, ci[i / 32])), b = vaddq_f16(vmulq_n_f16(q, cr[i / 32]), vmulq_n_f16(p, ci[i / 32])), wr = vld1q_f16(Wq.r + i), wi = vld1q_f16(Wq.i + i), xr = vld1q_f16(x->r + i), xi = vld1q_f16(x->i + i);
    const float16x8_t u = vfmsq_f16(vmulq_f16(xr, wr), xi, wi), v = vfmaq_f16(vmulq_f16(xi, wr), xr, wi); vst1q_f16(e->r + i, vfmsq_f16(vmulq_f16(u, a), v, b)); vst1q_f16(e->i + i, vfmaq_f16(vmulq_f16(v, a), u, b)); } }
static hf Gw[896];                     // certainty weight per carrier
static uint8_t Gt[896];                // the inner/outer decision line in the same scale
// one pass: bits, descrambling and the certainty of all four bits of a slot, in 8 bits: q = |x| * weight
static int bitsc(const Sym *e, int o, uint8_t *hp, uint8_t *lp, uint8_t *ci, uint8_t *cq, uint8_t *li, uint8_t *lq) { int n = 0; const uint8x16_t one = vdupq_n_u8(1), two = vdupq_n_u8(2);
  for (int c = 0; c < 56; c++) { const int k = 16 * (55 - c); const float16x8_t a = vld1q_f16(e->r + k), b = vld1q_f16(e->r + k + 8), p = vld1q_f16(e->i + k), q = vld1q_f16(e->i + k + 8), g = vld1q_f16(Gw + k), h = vld1q_f16(Gw + k + 8); const uint8x16_t m = vld1q_u8(cmpr[o][c]), t = vld1q_u8(Gt + k);
#define Q8(x, y) vcombine_u8(vqmovn_u16(vcvtq_u16_f16(vabsq_f16(vmulq_f16(x, g)))), vqmovn_u16(vcvtq_u16_f16(vabsq_f16(vmulq_f16(y, h)))))
#define SGN(x, y) vuzp2q_u8(vreinterpretq_u8_f16(x), vreinterpretq_u8_f16(y))
    const uint8x16_t u = Q8(a, b), v = Q8(p, q); uint8x16_t hh = vshrq_n_u8(vmvnq_u8(SGN(a, b)), 7); hh = vsliq_n_u8(vshrq_n_u8(vmvnq_u8(SGN(p, q)), 7), hh, 1);
    uint8x16_t ll = vorrq_u8(vandq_u8(vcgtq_u8(u, t), two), vandq_u8(vcgtq_u8(v, t), one)); hh = vqtbl1q_u8(hh, m); ll = vqtbl1q_u8(ll, m);
    vst1q_u8(hp + n, veorq_u8(hh, vld1q_u8(HPS + n))); vst1q_u8(lp + n, veorq_u8(ll, vld1q_u8(LPS + n))); vst1q_u8(ci + n, vqtbl1q_u8(u, m)); vst1q_u8(cq + n, vqtbl1q_u8(v, m)); vst1q_u8(li + n, vqtbl1q_u8(vabdq_u8(u, t), m)); vst1q_u8(lq + n, vqtbl1q_u8(vabdq_u8(v, t), m)); n += cmpn[o][c]; }
  return n; }
// ---- 5: blocks: bits -> coefficients -> pixels
static inline uint64_t p24(const uint8_t *s) { // 24 slots of 2 bits -> 48 bits, first slot highest
  uint8x16_t v = vld1q_u8(s); uint8x8_t w = vld1_u8(s + 16); uint16x8_t a = vreinterpretq_u16_u8(v); a = vorrq_u16(vshlq_n_u16(a, 2), vshrq_n_u16(a, 8)); uint8x8_t b = vmovn_u16(a); uint16x4_t c = vreinterpret_u16_u8(w); c = vorr_u16(vshl_n_u16(c, 2), vshr_n_u16(c, 8)); uint8x8_t d = vmovn_u16(vcombine_u16(c, c));
  uint16x4_t e = vreinterpret_u16_u8(b); e = vand_u16(vorr_u16(vshl_n_u16(e, 4), vshr_n_u16(e, 8)), vdup_n_u16(255)); uint16x4_t f = vreinterpret_u16_u8(d); f = vand_u16(vorr_u16(vshl_n_u16(f, 4), vshr_n_u16(f, 8)), vdup_n_u16(255));
  const uint64_t x = vget_lane_u64(vreinterpret_u64_u16(e), 0), y = vget_lane_u64(vreinterpret_u64_u16(f), 0);
  return (x & 255) << 40 | (x >> 16 & 255) << 32 | (x >> 32 & 255) << 24 | (x >> 48) << 16 | (y & 255) << 8 | (y >> 16 & 255); }
static hf IA[4][4], IB[4][4];         // even and odd part of the inverse DCT
static void idctinit(void) { for (int n = 0; n < 4; n++) for (int k = 0; k < 4; k++) { IA[k][n] = (k ? .5 : sqrt(.125)) * cos(M_PI * (2 * n + 1) * 2 * k / 16); IB[k][n] = .5 * cos(M_PI * (2 * n + 1) * (2 * k + 1) / 16); } }
static inline void pass(float16x8_t *v) { float16x8_t e[4], o[4]; const float16x4_t a0 = vld1_f16(IA[0]), a1 = vld1_f16(IA[1]), a2 = vld1_f16(IA[2]), a3 = vld1_f16(IA[3]), b0 = vld1_f16(IB[0]), b1 = vld1_f16(IB[1]), b2 = vld1_f16(IB[2]), b3 = vld1_f16(IB[3]);
#define R_(n) e[n] = vfmaq_lane_f16(vfmaq_lane_f16(vfmaq_lane_f16(vmulq_lane_f16(v[0], a0, n), v[2], a1, n), v[4], a2, n), v[6], a3, n); o[n] = vfmaq_lane_f16(vfmaq_lane_f16(vfmaq_lane_f16(vmulq_lane_f16(v[1], b0, n), v[3], b1, n), v[5], b2, n), v[7], b3, n);
  R_(0) R_(1) R_(2) R_(3) for (int n = 0; n < 4; n++) { v[n] = vaddq_f16(e[n], o[n]); v[7 - n] = vsubq_f16(e[n], o[n]); } }
static inline void pass4(float16x8_t *v) { float16x8_t e[4], o[4]; const float16x4_t a0 = vld1_f16(IA[0]), a1 = vld1_f16(IA[1]), b0 = vld1_f16(IB[0]), b1 = vld1_f16(IB[1]);
#define R4(n) e[n] = vfmaq_lane_f16(vmulq_lane_f16(v[0], a0, n), v[2], a1, n); o[n] = vfmaq_lane_f16(vmulq_lane_f16(v[1], b0, n), v[3], b1, n);
  R4(0) R4(1) R4(2) R4(3) for (int n = 0; n < 4; n++) { v[n] = vaddq_f16(e[n], o[n]); v[7 - n] = vsubq_f16(e[n], o[n]); } }
static inline void transpose(float16x8_t *v) { float16x8x2_t a = vtrnq_f16(v[0], v[1]), b = vtrnq_f16(v[2], v[3]), c = vtrnq_f16(v[4], v[5]), d = vtrnq_f16(v[6], v[7]);
#define Q32(x) vreinterpretq_f32_f16(x)
  float32x4x2_t e = vtrnq_f32(Q32(a.val[0]), Q32(b.val[0])), f = vtrnq_f32(Q32(a.val[1]), Q32(b.val[1])), g = vtrnq_f32(Q32(c.val[0]), Q32(d.val[0])), h = vtrnq_f32(Q32(c.val[1]), Q32(d.val[1]));
#define LO(x, y) vreinterpretq_f16_f32(vcombine_f32(vget_low_f32(x), vget_low_f32(y)))
#define HI(x, y) vreinterpretq_f16_f32(vcombine_f32(vget_high_f32(x), vget_high_f32(y)))
  v[0] = LO(e.val[0], g.val[0]); v[1] = LO(f.val[0], h.val[0]); v[2] = LO(e.val[1], g.val[1]); v[3] = LO(f.val[1], h.val[1]); v[4] = HI(e.val[0], g.val[0]); v[5] = HI(f.val[0], h.val[0]); v[6] = HI(e.val[1], g.val[1]); v[7] = HI(f.val[1], h.val[1]); }
static inline void block(hf *c, uint8_t *dst, int stride, int inc, float dc0, int low) { // inc 1: luma row, 2: one chroma of an NV16 row
  float16x8_t v[8]; for (int i = 0; i < 8; i++) v[i] = vld1q_f16(c + 8 * i); v[0] = vsetq_lane_f16(vgetq_lane_f16(v[0], 0) + dc0 * 8, v[0], 0); if (low) { pass4(v); transpose(v); pass4(v); } else { pass(v); transpose(v); pass(v); } transpose(v);
  for (int i = 0; i < 8; i++, dst += stride) { const uint8x8_t r = vqmovun_s16(vcvtnq_s16_f16(v[i])); if (inc == 1) vst1_u8(dst, r); else { uint8x8x2_t o = vld2_u8(dst - (inc == 3)); o.val[inc == 3] = r; vst2_u8(dst - (inc == 3), o); } } }
static const float GAIN = 1.14f;
typedef struct { uint64_t a, b; } B2;
static inline unsigned get(B2 *x, int n) { const unsigned v = n ? x->a >> (64 - n) : 0; x->a = n ? x->a << n | x->b >> (64 - n) : x->a; x->b <<= n; return v; }
// doubtful detail bits count with their probability: SL has the certainty of each detail bit, PE the error probability for it
typedef struct { short ss, ms; unsigned char n, z, half, wa, wb; unsigned s; float st; } Seg; typedef struct { const uint8_t *i, *q; int ns; uint64_t w; } SL;
static float PE[256]; static int LTHR = 10, LSB = 1; static uint8_t DV[9][64], RM[9][64];   // o / w, w - 1 - o % w
static void divinit(void) { for (int w = 1; w < 9; w++) for (int o = 0; o < 64; o++) { DV[w][o] = o / w; RM[w][o] = w - 1 - o % w; } }
#define NM(v) vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0)
static void soften(const SL *l, const Seg *sg, int ng, int nb, hf *c) { const uint8x16_t t = vdupq_n_u8(LTHR); const int hb = 2 * l->ns; if (!ng) return;
  uint64_t m[3]; int nv; uint8_t cf_[48]; // detail bit k (I, Q of slot 0, 1, ...) is block bit hb + k
  if (l->ns == 22) { const uint8x16x2_t a = vzipq_u8(vld1q_u8(l->i), vld1q_u8(l->q)); const uint8x8x2_t b = vzip_u8(vld1_u8(l->i + 16), vld1_u8(l->q + 16)); const uint8x16_t e = vcombine_u8(b.val[0], b.val[1]); vst1q_u8(cf_, a.val[0]); vst1q_u8(cf_ + 16, a.val[1]); vst1q_u8(cf_ + 32, e); m[0] = NM(vcltq_u8(a.val[0], t)); m[1] = NM(vcltq_u8(a.val[1], t)); m[2] = NM(vcltq_u8(e, t)) & 0xffffffffffffull; nv = 3; }
  else { const uint8x8x2_t a = vzip_u8(vld1_u8(l->i), vld1_u8(l->q)); const uint8x16_t e = vcombine_u8(a.val[0], a.val[1]); vst1q_u8(cf_, e); cf_[16] = l->i[8]; cf_[17] = l->q[8]; m[0] = NM(vcltq_u8(e, t)); m[1] = (cf_[16] < LTHR ? 15 : 0) | (cf_[17] < LTHR ? 240 : 0); nv = 2; }
  const Seg *e = sg + ng - 1; for (int v = nv - 1; v >= 0; v--) for (uint64_t mm = m[v]; mm; ) { const int b = (63 - __builtin_clzll(mm)) >> 2, k = 16 * v + b, p = hb + k; mm &= (1ull << (4 * b)) - 1;
      while (e->ss > p) { if (e == sg) return; e--; } int o = p - e->ms; if (o < 0) { hf *x = c + ZZ[e->z + p - e->ss]; *x *= 1 - 2 * PE[cf_[k]]; continue; }
      int i, w = e->wa; const int h = e->half * w; if (o < h) i = DV[w][o]; else { w = e->wb; o -= h; if (!w) continue; i = DV[w][o] + e->half; } if (i >= e->n) continue; const int q = RM[w][o]; if (q < LSB && w > 1) continue; // the last bit of a longer number hardly matters
      const float d = (float)(1 << q) * e->st * PE[cf_[k]]; if ((e->s >> (e->n - 1 - i) ^ l->w >> (hb - 1 - k)) & 1) c[ZZ[e->z + i]] -= d; else c[ZZ[e->z + i]] += d; } }
static inline void group(B2 *x, hf *c, int z, int n, int wa, int wb, float st) { const unsigned s = get(x, n); for (int i = 0; i < n; i++) { const int m = get(x, i < n / 2 ? wa : wb); if (m) { c[ZZ[z + i]] = (s >> (n - 1 - i) & 1 ? -m : m) * st; } } }
static void lumaq(uint64_t u, uint64_t w, uint8_t *dst, int stride, const SL *sl) { Seg sg[6]; int ng = 0;
#define SEG(...) sg[ng++] = (Seg){__VA_ARGS__}
#define SIGNS(n) (unsigned)(x.a >> (64 - (n)))
  B2 x = {u << 20 | w >> 24, w << 40}; hf c[64] = {0};  const float s = 4.1f * GAIN;
  const int hd = get(&x, 6), W2 = get(&x, 3), g3 = get(&x, 4), W4 = get(&x, 3), W5 = get(&x, 3), W6 = get(&x, 2); int p = 21; const int d = HEAD_D[hd], wd = HEAD_W[hd];
  if (hd) { SEG(p, p + 4, 4, 0, 1, d, wd, SIGNS(4), s); const unsigned sg = get(&x, 4); for (int i = 0; i < 4; i++) { const int m = get(&x, i ? wd : d); if (m) c[ZZ[i]] = (sg >> (3 - i) & 1 ? -m : m) * s; } p += 4 + d + 3 * wd; }
  if (W2) { SEG(p, p + 4, 4, 4, 2, W2, W2, SIGNS(4), 2 * s); group(&x, c, 4, 4, W2, W2, 2 * s); p += 4 + 4 * W2; } if (g3) { SEG(p, p + 4, 4, 8, 2, G3A[g3], G3B[g3], SIGNS(4), s * (1 << ((p >= 39) + (p >= 65)))); group(&x, c, 8, 4, G3A[g3], G3B[g3], s * (1 << ((p >= 39) + (p >= 65)))); p += 4 + 2 * (G3A[g3] + G3B[g3]); }
  if (W4) { SEG(p, p + 4, 4, 12, 2, W4, W4, SIGNS(4), s * (1 << ((p >= 39) + (p >= 65)))); group(&x, c, 12, 4, W4, W4, s * (1 << ((p >= 39) + (p >= 65)))); p += 4 + 4 * W4; } if (W5) { SEG(p, p + 8, 8, 16, 4, W5, W5, SIGNS(8), s / 1.42f * (1 << ((p >= 49) + (p >= 65)))); group(&x, c, 16, 8, W5, W5, s / 1.42f * (1 << ((p >= 49) + (p >= 65)))); p += 8 + 8 * W5; } if (W6) { SEG(p, p + 8, 8, 24, 4, W6, W6, SIGNS(8), s / 1.42f); group(&x, c, 24, 8, W6, W6, s / 1.42f); }
  if (sl) soften(sl, sg, ng, 88, c);
  block(c, dst, stride, 1, 129, !(W4 | W5 | W6 | G3B[g3])); }
static void chromaq(uint64_t u, uint64_t w, uint8_t *dst, int stride, int inc, const SL *sl) { B2 x = {u << 46 | w << 28, 0}; hf c[64] = {0};  const int m0 = get(&x, 5), W2 = get(&x, 3); get(&x, 2); const unsigned sg = get(&x, 4); const int d = HEAD_D[m0], wd = HEAD_W[m0];
  for (int i = 0; i < 4; i++) { const int m = get(&x, i ? wd : d); if (m) c[ZZ[i]] = (sg >> (3 - i) & 1 ? -m : m) * (i ? 8.4f : 12.2f) * GAIN; } const unsigned sg2 = W2 ? SIGNS(4) : 0; if (W2) group(&x, c, 4, 4, W2, W2, 4.1f * GAIN);
  if (sl) { const Seg s2 = {14 + d + 3 * wd, 18 + d + 3 * wd, 4, 4, 2, W2, W2, sg2, 4.1f * GAIN}; soften(sl, &s2, W2 ? 1 : 0, 36, c); } block(c, dst, stride, inc, 128, 1); }
static inline float32x4_t wsum(float32x4_t s, float16x8_t v) { return vaddq_f32(s, vaddq_f32(vcvt_f32_f16(vget_low_f16(v)), vcvt_high_f32_f16(v))); }
static float coh(const Sym *a, const Sym *b) { float32x4_t r = vdupq_n_f32(0), i = r, p = r, q = r; for (int k = 0; k < 896; k += 8) { const float16x8_t x = vld1q_f16(a->r + k), y = vld1q_f16(a->i + k), u = vld1q_f16(b->r + k), v = vld1q_f16(b->i + k); r = wsum(r, vfmaq_f16(vmulq_f16(x, u), y, v)); i = wsum(i, vfmsq_f16(vmulq_f16(x, v), y, u)); p = wsum(p, vfmaq_f16(vmulq_f16(x, x), y, y)); q = wsum(q, vfmaq_f16(vmulq_f16(u, u), v, v)); } const float R = vaddvq_f32(r), J = vaddvq_f32(i); return (R * R + J * J) / (vaddvq_f32(p) * vaddvq_f32(q) + 1e-9f); }
