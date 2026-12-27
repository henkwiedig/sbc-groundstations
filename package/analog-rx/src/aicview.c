// Live viewer for gapless analog video: /dev/aiciq (one phase byte per sample, 22.64 MS/s) or a recording -> NTSC decoder -> screen.
// Every packet (1 ms, 16 lines): demodulate, follow the line syncs, then two threads decode the lines and fill the rows of the other field.
#define _GNU_SOURCE
#include <arm_neon.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
typedef float16_t hf;
#define PKT 23552
#define NS 23040            // samples per packet
#define HB 4096             // samples kept from the packets before
#define W 720
#define H 484
#define CW 180
#define NB (W/8)
#define LT 40               // luma taps
#define CT 64               // chroma taps
#define PH 32
#define FS 22.64f
#define X0 9.6f             // visible part of a line, us after the sync edge
#define X1 62.2f
static uint8_t *Y0, *C0; static int PI = W;
#define Y(r) (Y0 + (r) * PI)
#define C(r) (C0 + (r) * PI)
#include "screen.h"
static hf lco[PH + 1][LT] __attribute__((aligned(16))), cco[CT] __attribute__((aligned(16))), cs[1600] __attribute__((aligned(16))), sn[1600] __attribute__((aligned(16)));
static double now(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double q = 1438.85; static float LBW = 2.9f;
static void carrier(void) { double w = 2 * M_PI * 227.5 / q; for (int i = 0; i < 1600; i++) { cs[i] = cos(w * i); sn[i] = sin(w * i); } }
static void init(void) {
  for (int p = 0; p <= PH; p++) { float t[LT], a = 0; for (int i = 0; i < LT; i++) { double x = i - (LT / 2 - 1) - (double)p / PH, fc = LBW / FS, w = fabs(x) > LT / 2.0 ? 0 : .54 + .46 * cos(M_PI * x / (LT / 2.0)); t[i] = (fabs(x) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x)) * w; a += t[i]; } for (int i = 0; i < LT; i++) lco[p][i] = t[i] / a; }
  float t[CT], a = 0; for (int i = 0; i < CT; i++) { double x = i - (CT - 1) / 2.0, fc = .6 / FS; t[i] = sin(2 * M_PI * fc * x) / (M_PI * x) * (.54 + .46 * cos(2 * M_PI * x / CT)); a += t[i]; } for (int i = 0; i < CT; i++) cco[i] = t[i] * 2 / a;
  carrier();
}
// ---- input: phase bytes -> frequency in MHz, fb[0] is sample number base
static hf fbuf[8 + HB + NS + 64] __attribute__((aligned(16))); static hf *const fb = fbuf + 8; static double base; static int fill; static uint8_t lastph;
static void demod(const uint8_t *p, int fresh) {
  int8_t d[NS]; d[0] = fresh ? 0 : (int8_t)(p[0] - lastph); int n = 1; for (; n + 16 <= NS; n += 16) vst1q_s8(d + n, vreinterpretq_s8_u8(vsubq_u8(vld1q_u8(p + n), vld1q_u8(p + n - 1)))); for (; n < NS; n++) d[n] = p[n] - p[n - 1];
  lastph = p[NS - 1]; hf *o = fb + fill; const float16x8_t k = vdupq_n_f16(FS / 256);
  for (n = 0; n < NS; n += 16) { int8x16_t v = vld1q_s8(d + n); vst1q_f16(o + n, vmulq_f16(vcvtq_f16_s16(vmovl_s8(vget_low_s8(v))), k)); vst1q_f16(o + n + 8, vmulq_f16(vcvtq_f16_s16(vmovl_high_s8(v)), k)); }
  fill += NS;
}
static inline float mean(int a, int n) { const hf *f = fb + a; float32x4_t s = vdupq_n_f32(0); int i = 0; for (; i + 8 <= n; i += 8) { float16x8_t v = vld1q_f16(f + i); s = vaddq_f32(s, vaddq_f32(vcvt_f32_f16(vget_low_f16(v)), vcvt_high_f32_f16(v))); } float r = vaddvq_f32(s); for (; i < n; i++) r += f[i]; return r / n; }
// ---- sync: P = sync edge of line li (absolute samples), coasting over missing syncs
static double P; static long li; static int lock, V = -1, since; static float tip = -5.5f, bl = -3.7f, occ[525]; static long nsync, nmiss; static double jit; static float GA = .15f;
typedef struct { long l; int n; float fr, sy, oy, sc, ur, ui; } Line; static Line ln[24]; static int nln;
static inline int rowof(long l) { long r = (long)floor(l - V * .5); r = ((r % 525) + 525) % 525; if (r >= 17 && r < 259) return 2 * (r - 17); if (r >= 280 && r < 522) return 2 * (r - 280) + 1; return -1; }
static void acquire(void) {   // no lock: look for one line sync, levels from the lowest 16-sample mean
  int n = fill / 16; float m[(HB + NS) / 16], lo = 1e9; for (int i = 0; i < n; i++) { m[i] = mean(i * 16, 16); } float s[(HB + NS) / 16]; memcpy(s, m, n * 4); qsort(s, n, 4, ({ int cf(const void *a, const void *b) { float x = *(float *)a, y = *(float *)b; return (x > y) - (x < y); } cf; }));
  lo = s[n / 25]; tip = lo; bl = lo + 1.8f; const float th = lo + .9f; int st = -1;
  for (int i = 1; i < n; i++) { if (m[i] < th && m[i - 1] >= th) st = i; else if (m[i] >= th && m[i - 1] < th && st > 0) { const int w = i - st; if (w >= 5 && w <= 8 && st * 16 > 64 && st * 16 + 1700 < fill) { P = base + st * 16 - 8; lock = 1; since = 99; return; } st = -1; } }
}
static void lines(void) {     // all lines that are completely in the buffer
  nln = 0;
  if (!lock) { acquire(); if (!lock) return; }
  while (nln < 24) {
    int p = (int)(P - base); if (p + 1500 > fill) break;
    if (p < 60) { P += q; li++; continue; }
    const float th = (tip + bl) * .5f; int ok = 0; double e = 0;
    { // falling edge of the 8-sample mean within 2 us (more while searching)
      const int r = lock < 60 ? 55 : 40; float a = 0; for (int k = -4; k < 4; k++) a += fb[p - r + k]; int best = 0;
      for (int n = p - r; n < p + r; n++) { const float b = a + fb[n + 4] - fb[n - 4]; if (a >= th * 8 && b < th * 8) { const double x = n + (a - th * 8) / (a - b + 1e-6f); if (mean(n + 12, 72) < th && mean(n + 125, 24) > th && (!best || fabs(x - (P - base)) < fabs(e))) { e = x - (P - base); best = 1; } } a = b; }
      ok = best; }
    since++;
    if (ok) { nsync++; jit += fabs(e); const float g = lock < 60 || since < 8 ? .45f : GA; P += g * e; if (since > 20) q += .0004 * e; if (lock < 2000) lock++;
      p = (int)(P - base); const float a = lock < 300 ? .1f : .01f; tip += a * (mean(p + 25, 64) - tip); bl += a * (mean(p + 180, 24) - bl); }
    else { nmiss++; int broad = 0; for (int h = 0; h < 2; h++) { const int s = p + (int)(h * q / 2); if (mean(s + 130, 416) < th && mean(s + 24, 80) < th) { occ[(((2 * li + h) % 525) + 525) % 525] += 1; broad = 1; } }
      if (broad) since = 0; if ((lock -= broad ? 0 : 3) <= 0) { lock = 0; return; } }
    if (q < 1430 || q > 1448) q = 1438.85;
    static int cnt; if (++cnt % 263 == 0) { int b = -1; float m = 0; for (int i = 0; i < 525; i++) { float s = 0; for (int k = 0; k < 6; k++) s += occ[(i + k) % 525]; if (s > m + .01f) { m = s; b = i; } } if (m > 3) { while (occ[b % 525] < m * .05f) b++; V = b % 525; } for (int i = 0; i < 525; i++) occ[i] *= .8f; carrier(); }
    if (V >= 0 && lock > 40 && rowof(li) >= 0) { Line *x = ln + nln++; x->l = li; x->n = (int)(P - base); x->fr = P - base - x->n; const int b = x->n + (int)(5.9f * FS); const float m = mean(b, 32); float bi = 0, bq = 0; for (int i = 0; i < 32; i++) { bi += (fb[b + i] - m) * cs[b + i - x->n]; bq -= (fb[b + i] - m) * sn[b + i - x->n]; }
      const float ba = sqrtf(bi * bi + bq * bq); x->ur = ba > 1e-3f ? -bi / ba : 0; x->ui = ba > 1e-3f ? bq / ba : 0; x->sy = 219.f / 100 * 40 / (bl - tip); x->oy = 16 - bl * x->sy; x->sc = 40.f / (bl - tip) / 100 * .6f; }
    P += q; li++;
  }
}
// ---- one line: luma and chroma, 720 pixels
static inline float hs(float16x8_t v) { v = vpaddq_f16(v, v); v = vpaddq_f16(v, v); v = vpaddq_f16(v, v); return vgetq_lane_f16(v, 0); }
static inline float16x4_t dot4(const hf *f, const int *n, const int *k) {
  const hf *a = f + n[0], *b = f + n[1], *c = f + n[2], *d = f + n[3], *A = lco[k[0]], *B = lco[k[1]], *C_ = lco[k[2]], *D = lco[k[3]];
  float16x8_t s0 = vmulq_f16(vld1q_f16(a), vld1q_f16(A)), s1 = vmulq_f16(vld1q_f16(b), vld1q_f16(B)), s2 = vmulq_f16(vld1q_f16(c), vld1q_f16(C_)), s3 = vmulq_f16(vld1q_f16(d), vld1q_f16(D));
#define T(o) s0 = vfmaq_f16(s0, vld1q_f16(a + o), vld1q_f16(A + o)); s1 = vfmaq_f16(s1, vld1q_f16(b + o), vld1q_f16(B + o)); s2 = vfmaq_f16(s2, vld1q_f16(c + o), vld1q_f16(C_ + o)); s3 = vfmaq_f16(s3, vld1q_f16(d + o), vld1q_f16(D + o));
  T(8) T(16) T(24) T(32)
  s0 = vpaddq_f16(s0, s1); s2 = vpaddq_f16(s2, s3); s0 = vpaddq_f16(s0, s2); return vpadd_f16(vget_low_f16(s0), vget_high_f16(s0));
}
static inline void dotc(const hf *a, const hf *b, float *x, float *y) {
  float16x8_t s0 = vdupq_n_f16(0), s1 = s0, t0 = s0, t1 = s0;
  for (int i = 0; i < CT; i += 16) { float16x8_t c = vld1q_f16(cco + i), d = vld1q_f16(cco + i + 8); s0 = vfmaq_f16(s0, vld1q_f16(a + i), c); s1 = vfmaq_f16(s1, vld1q_f16(a + i + 8), d); t0 = vfmaq_f16(t0, vld1q_f16(b + i), c); t1 = vfmaq_f16(t1, vld1q_f16(b + i + 8), d); }
  *x = hs(vaddq_f16(s0, s1)); *y = hs(vaddq_f16(t0, t1));
}
static inline uint8_t u8(float v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + .5f); }
// woven picture of the last two fields, difference of each row to itself one frame earlier, horizontal gradient, brightness; per 8 pixels
static uint8_t RY[H + 2][W + 32] __attribute__((aligned(16))), RC[H + 2][W + 32] __attribute__((aligned(16))), sad[H + 4][NB + 8] __attribute__((aligned(16))), grd[H + 4][NB + 8] __attribute__((aligned(16))), lum[H + 4][NB + 8];
static double REP = 2; static int SG = 12, CS = 4; static double PAN;            // test: moves the picture sideways, half cycles per field
static void line(const Line *x) {
  const int row = rowof(x->l); uint8_t ty[W + 16] __attribute__((aligned(16))), tc[W + 16] __attribute__((aligned(16))); const hf *f = fb + x->n;
  const double px = PAN ? 6 * fabs(remainder(x->l / 262.5 * PAN, 2)) : 0; const float s = x->fr + (float)(X0 + px) * FS - .5f, step = (X1 - X0) / W * FS, cstep = (X1 - X0) / CW * FS;
  { const hf *g = f - (LT / 2 - 1); int z = (int)((s + .5f * step) * 65536) + 1024; const int dz = (int)(step * 65536); const float32x4_t vy = vdupq_n_f32(x->sy), vo = vdupq_n_f32(x->oy + .5f); int n[8], k[8];
    for (int i = 0; i < W; i += 8) { for (int j = 0; j < 8; j++, z += dz) { n[j] = z >> 16; k[j] = z >> 11 & 31; }
      int32x4_t r = vcvtq_s32_f32(vfmaq_f32(vo, vcvt_f32_f16(dot4(g, n, k)), vy)), t = vcvtq_s32_f32(vfmaq_f32(vo, vcvt_f32_f16(dot4(g, n + 4, k + 4)), vy)); vst1_u8(ty + i, vqmovun_s16(vcombine_s16(vqmovn_s32(r), vqmovn_s32(t)))); } }
  { hf mi[1616], mq[1616]; const hf *g = f + 160; for (int n = 0; n < 1352; n += 8) { float16x8_t v = vld1q_f16(g + n); vst1q_f16(mi + n, vmulq_f16(v, vld1q_f16(cs + 160 + n))); vst1q_f16(mq + n, vmulq_f16(v, vld1q_f16(sn + 160 + n))); }
    for (int i = 0; i < CW; i++) { const int n = (int)(s + (i + .5f) * cstep + .5f) - CT / 2 - 160; float a, b; dotc(mi + n, mq + n, &a, &b); b = -b; const float u = (a * x->ur - b * x->ui) * x->sc / .493f, v = (a * x->ui + b * x->ur) * x->sc / .877f; tc[4 * i] = tc[4 * i + 2] = u8(128 + 256.5f * u); tc[4 * i + 1] = tc[4 * i + 3] = u8(128 + 182.f * v); } }
  vst1_u8(ty + W, vdup_n_u8(ty[W - 1])); uint8_t *A = RY[row], *B = RC[row];
  for (int i = 0; i < NB; i++) { uint8x8_t y = vld1_u8(ty + 8 * i), c = vld1_u8(tc + 8 * i); uint8x8_t yo = vld1_u8(A + 8 * i); int16x8_t df = vreinterpretq_s16_u16(vsubl_u8(y, yo)); const unsigned sa = vaddvq_s16(vabsq_s16(df)), sg = ({ const int16x8_t t2 = vpaddq_s16(df, df), t4 = vpaddq_s16(t2, t2); abs(vgetq_lane_s16(t4, 0)) + abs(vgetq_lane_s16(t4, 1)); }) ; // whole-edge shifts add up, noise cancels
    unsigned d = (SG * sg + (16 - SG) * sa) / 16 + vaddlv_u8(vabd_u8(c, vld1_u8(B + 8 * i))) * CS / 16, g = vaddlv_u8(vabd_u8(y, vld1_u8(ty + 8 * i + 1))); vst1_u8(A + 8 * i, y); vst1_u8(B + 8 * i, c); sad[row + 2][i] = d > 1020 ? 255 : d >> 2; grd[row + 2][i] = g > 1020 ? 255 : g >> 2; lum[row + 2][i] = vaddlv_u8(y) >> 3; }
  A[W] = A[W + 1] = A[W + 2] = A[W + 3] = A[W - 1]; memcpy(Y(row), A, W); memcpy(C(row), B, W);
}
// ---- the row above a new line belongs to the other field: keep it where nothing moves, else interpolate (along edges)
static float nlv[16], TL = 1.8f, TH = 2.8f, KG = 20, CB = 1; static int MODE = 1; static unsigned hist[2][16][256]; static long mov[2], blk[2];
static int EL = 1;
static inline uint8x16_t avg_edge(const uint8_t *a, const uint8_t *b) {   // direction with the smallest difference, straight up preferred
  uint8x16_t best = vqsubq_u8(vabdq_u8(vld1q_u8(a), vld1q_u8(b)), vdupq_n_u8(6)), o = vrhaddq_u8(vld1q_u8(a), vld1q_u8(b));
  for (int d = 1; d <= EL; d++) for (int s = -1; s < 2; s += 2) { const int k = d * s; uint8x16_t p = vld1q_u8(a + k), r = vld1q_u8(b - k); uint8x16_t e = vmaxq_u8(vabdq_u8(p, r), vmaxq_u8(vabdq_u8(vld1q_u8(a + k - 1), vld1q_u8(b - k - 1)), vabdq_u8(vld1q_u8(a + k + 1), vld1q_u8(b - k + 1)))); e = vqaddq_u8(e, vdupq_n_u8(3 * d)); uint8x16_t m = vcltq_u8(e, best); best = vbslq_u8(m, e, best); o = vbslq_u8(m, vrhaddq_u8(p, r), o); }
  return o;
}
static void fillrow(const Line *x, int who) {
  const int R = rowof(x->l), y = R - 1; if (y < 0) return; const int up = R >= 2 ? R - 2 : R; const uint8_t *a = RY[up], *b = RY[R], *w = RY[y], *ca = RC[up], *cb = RC[R], *cw = RC[y]; uint8_t *oy = Y(y), *oc = C(y); uint8_t al[NB + 2]; int any = 0;
  const uint8_t *s0 = sad[up + 2], *s1 = sad[R + 2], *t0 = sad[y >= 2 ? y : y + 2], *t1 = sad[y + 2], *t2 = sad[y + 2 < H ? y + 4 : y + 2], *g0 = grd[up + 2], *g1 = grd[R + 2], *lm = lum[R + 2];
  uint16_t X[NB + 2], O[NB + 2], G[NB + 2]; for (int i = 0; i < NB; i++) { X[i + 1] = 2 * (s0[i] + s1[i]); O[i + 1] = t0[i] + 2 * t1[i] + t2[i]; G[i + 1] = 2 * (g0[i] + g1[i]); } X[0] = X[1]; O[0] = O[1]; G[0] = G[1]; X[NB + 1] = X[NB]; O[NB + 1] = O[NB]; G[NB + 1] = G[NB];
  for (int i = 0; i < NB; i++) {
    const int p = X[i] + 2 * X[i + 1] + X[i + 2], o = O[i] + 2 * O[i + 1] + O[i + 2], k = lm[i] >> 4, d = p > o ? p : o, g = G[i] + 2 * G[i + 1] + G[i + 2]; hist[who][k][d >> 4 > 255 ? 255 : d >> 4]++;
    float n = nlv[k] < 2 ? 2 : nlv[k], lo = n * TL * 16 + (g > n * 16 ? (g - n * 16) * KG / 16 : 0), hi = lo + n * (TH - TL) * 16;
    if (CB && d > n * 16) { // combing between the rows: wants less proof of motion
      uint8x8_t v = vld1_u8(w + 8 * i), u = vld1_u8(a + 8 * i), l = vld1_u8(b + 8 * i); uint8x8_t c = vqsub_u8(vmax_u8(vmin_u8(vqsub_u8(v, u), vqsub_u8(v, l)), vmin_u8(vqsub_u8(u, v), vqsub_u8(l, v))), vabd_u8(u, l)); const float cm = vaddlv_u8(c) / 8.f; if (cm > 6) { const float r = cm > 20 ? .5f : 1 - (cm - 6) * .5f / 14; lo *= r; hi *= r; } }
    al[i + 1] = MODE == 2 ? 255 : MODE == 0 || d <= lo ? 0 : d >= hi ? 255 : (uint8_t)(255 * (d - lo) / (hi - lo)); any |= al[i + 1]; if (al[i + 1] > 127) mov[who]++; }
  blk[who] += NB; if (!any) { memcpy(oy, w, W); memcpy(oc, cw, W); return; }
  { uint8_t z[NB + 2]; memcpy(z, al, sizeof z); z[0] = z[1]; z[NB + 1] = z[NB]; for (int i = 1; i <= NB; i++) { int m = z[i - 1] > z[i + 1] ? z[i - 1] : z[i + 1]; if (m * 3 / 4 > al[i]) al[i] = m * 3 / 4; } al[0] = al[1]; al[NB + 1] = al[NB]; }   // widen: motion blocks leak 8 pixels
  static const uint8_t k0[8] = {143, 111, 79, 47, 16, 0, 0, 0}, k2[8] = {0, 0, 0, 16, 47, 79, 111, 143}; const uint8x8_t w0 = vld1_u8(k0), w2 = vld1_u8(k2), w1 = vsub_u8(vdup_n_u8(255), vadd_u8(w0, w2));
  for (int i = 0; i < NB; i++) { if (!(al[i] | al[i + 1] | al[i + 2])) { vst1_u8(oy + 8 * i, vld1_u8(w + 8 * i)); vst1_u8(oc + 8 * i, vld1_u8(cw + 8 * i)); continue; }
    uint16x8_t m = vmull_u8(w0, vdup_n_u8(al[i])); m = vmlal_u8(m, w1, vdup_n_u8(al[i + 1])); m = vmlal_u8(m, w2, vdup_n_u8(al[i + 2])); const uint8x8_t f = vrshrn_n_u16(vsraq_n_u16(m, m, 8), 8), g = vmvn_u8(f);
    const uint8x8_t e = i ? vget_low_u8(avg_edge(a + 8 * i, b + 8 * i)) : vrhadd_u8(vld1_u8(a), vld1_u8(b)), c = vrhadd_u8(vld1_u8(ca + 8 * i), vld1_u8(cb + 8 * i));
    m = vmlal_u8(vmull_u8(e, f), vld1_u8(w + 8 * i), g); vst1_u8(oy + 8 * i, vrshrn_n_u16(vsraq_n_u16(m, m, 8), 8)); m = vmlal_u8(vmull_u8(c, f), vld1_u8(cw + 8 * i), g); vst1_u8(oc + 8 * i, vrshrn_n_u16(vsraq_n_u16(m, m, 8), 8)); }
}
static void noise(void) {     // per brightness: lower quartile of the differences, once per field
  static int fields; const float w = fields++ < 60 ? .2f : .03f; for (int b = 0; b < 16; b++) { unsigned n = 0, c = 0; for (int i = 0; i < 256; i++) n += hist[0][b][i] += hist[1][b][i]; if (n < 200) continue; int i = 0; for (; i < 255; i++) { c += hist[0][b][i]; if (c * 4 >= n) break; } float v = i + 1; if (v > 40) v = 40; nlv[b] += w * (v - nlv[b]); } memset(hist, 0, sizeof hist);
}
// ---- two threads, half of the lines each
static sem_t s1, s2, d1, d2; static volatile int stopw; static double wcpu;
static void half(int who, int stage) { for (int i = who; i < nln; i += 2) if (stage) fillrow(ln + i, who); else line(ln + i); }
static void core(int c) { cpu_set_t m; CPU_ZERO(&m); CPU_SET(c, &m); sched_setaffinity(0, sizeof m, &m); struct sched_param sp = {.sched_priority = 10}; if (sched_setscheduler(0, SCHED_FIFO, &sp)) perror("rt"); }
static void *worker(void *x) { (void)x; core(3); int n = 0; for (;;) { while (sem_wait(&s1)) ; if (stopw) return 0; half(1, 0); sem_post(&d1); while (sem_wait(&s2)) ; half(1, 1); sem_post(&d2); if (++n % 128 == 0) wcpu = now(CLOCK_THREAD_CPUTIME_ID); } }
static int cmpf(const void *a, const void *b) { float x = *(float *)a, y = *(float *)b; return (x > y) - (x < y); }
#define E(n, v) if (getenv(n)) v = atof(getenv(n))
int main(int argc, char **argv) {   // source [seconds]
  const char *src = argc > 1 ? argv[1] : "/dev/aiciq"; const double lim = argc > 2 ? atof(argv[2]) : 0; const int file = strncmp(src, "/dev/", 5) != 0; struct sigaction sa = {.sa_handler = on}; sigaction(SIGINT, &sa, 0); sigaction(SIGTERM, &sa, 0); sigaction(SIGUSR1, &sa, 0); core(2);
  E("PAN", PAN); E("KG", KG); E("TL", TL); E("TH", TH); E("CB", CB); E("MODE", MODE); E("GA", GA); E("LBW", LBW); E("REP", REP); E("SG", SG); E("EL", EL); E("CS", CS);
  const int fd = open(src, O_RDONLY | (file ? 0 : O_RDWR)); if (fd < 0) { perror(src); return 1; }
  if (getenv("NODRM")) { static uint8_t by[H][W], bc[H][W]; Y0 = by[0]; C0 = bc[0]; memset(by, 16, sizeof by); memset(bc, 128, sizeof bc); } else if (display()) return 2;
  const char *rec = getenv("REC"), *dump = getenv("DUMP"); int d0 = 60, dn = 60; E("DFIRST", d0); E("DN", dn); long recn = 0, reci = 0; if (rec) { recn = 8000; E("RECN", recn); } uint8_t *rb = recn ? malloc(recn * PKT) : 0; if (rb) memset(rb, 0, recn * PKT); FILE *df = dump ? fopen(dump, "wb") : 0;
  memset(RC, 128, sizeof RC); memset(RY, 16, sizeof RY); init(); sem_init(&s1, 0, 0); sem_init(&s2, 0, 0); sem_init(&d1, 0, 0); sem_init(&d2, 0, 0); pthread_t wt; pthread_create(&wt, 0, worker, 0);
  static uint8_t pk[PKT] __attribute__((aligned(64))); double w0 = now(CLOCK_MONOTONIC), rep = w0, c0 = now(CLOCK_THREAD_CPUTIME_ID), wc0 = 0, off = 1e18; long np = 0, tot = 0, gap = 0, field = 0, nshot = 0, sy0 = 0; uint32_t next = 0; static float lat[4000]; int nl = 0, end = 0; float worst = 0; memset(lat, 0, sizeof lat);
  while (!quit && !end) {
    if (!file) { struct pollfd pf = {fd, POLLIN, 0}; int r = poll(&pf, 1, 1000); if (r <= 0) { if (!r && tot) { fprintf(stderr, "stream stopped\n"); break; } if (now(CLOCK_MONOTONIC) - w0 > 60) { fprintf(stderr, "no data for 60 s\n"); break; } continue; } }
    if (!tot) { w0 = rep = now(CLOCK_MONOTONIC); c0 = now(CLOCK_THREAD_CPUTIME_ID); }
    const ssize_t r = read(fd, pk, PKT); if (r != PKT) { if (file) break; if (errno == EINTR || errno == EAGAIN) continue; perror("read"); break; }
    if (reci < recn) memcpy(rb + PKT * reci++, pk, PKT);
    if (file && !dump && !getenv("FAST")) { const double due = w0 + tot * NS / 22.64e6, t = now(CLOCK_MONOTONIC); if (t < due) usleep((due - t) * 1e6); }
    const uint32_t ch = *(uint32_t *)(pk + 23048); int fresh = !tot; double here = base + fill;
    if (tot && ch != next) { gap += (int32_t)(ch - next) / 90; here += (double)(int32_t)(ch - next) * 256; fresh = 1; } next = ch + 90;
    if (fresh) { fill = 0; base = here; while (lock && P < base + 60) { P += q; li++; } }
    demod(pk + 4, fresh); lines();
    if (nln) { sem_post(&s1); half(0, 0); while (sem_wait(&d1)) ; sem_post(&s2); half(0, 1); while (sem_wait(&d2)) ; }
    if (nln && rowof(ln[nln - 1].l) >= H - 2) { noise(); field++; if (df && field > d0) { for (int y = 0; y < H; y++) fwrite(Y(y), 1, W, df); for (int y = 0; y < H; y++) fwrite(C(y), 1, W, df); if (field >= d0 + dn) end = 1; } }
    { // keep what the next lines need
      int k = fill - HB; if (lock) { const int p = (int)(P - base) - 200; if (p < k) k = p; } if (k < 0) k = 0; if (fill - k > HB) k = fill - HB; k &= ~7; memmove(fb, fb + k, (fill - k) * sizeof(hf)); fill -= k; base += k; }
    np++; tot++; const double e = now(CLOCK_MONOTONIC), o = e - ch * 256 / 22.64e6; if (o < off) off = o; off += 1e-8; if (nl < 4000) lat[nl++] = (o - off) * 1e3;
    if (snap) { snap = 0; char nm[64]; snprintf(nm, 64, "/tmp/snap%ld.yuv", nshot++); FILE *fo = fopen(nm, "wb"); if (fo) { for (int y = 0; y < H; y++) fwrite(Y(y), 1, W, fo); for (int y = 0; y < H; y++) fwrite(C(y), 1, W, fo); fclose(fo); } }
    if (e - rep >= REP) { const double c = now(CLOCK_THREAD_CPUTIME_ID), dt = e - rep; qsort(lat, nl, 4, cmpf); if (lat[nl - 1] > worst) worst = lat[nl - 1];
      fprintf(stderr, "%5.1fs pkt/s %.0f lost %ld | cpu %.0f+%.0f%% | behind best ms: median %.2f p99 %.2f max %.2f | moving %.1f%% noise %.1f | lock %d V %d line %.3f syncs/s %.0f jitter %.2f levels %.2f %.2f\n", e - w0, np / dt, gap, 100 * (c - c0) / dt, 100 * (wcpu - wc0) / dt, lat[nl / 2], lat[nl * 99 / 100], lat[nl - 1], 100. * (mov[0] + mov[1]) / (blk[0] + blk[1] + 1), nlv[4], lock, V, q, (nsync - sy0) / dt, jit / (nsync - sy0 + 1), tip, bl);
      wc0 = wcpu; sy0 = nsync; jit = 0; c0 = c; rep = e; np = nl = 0; mov[0] = mov[1] = blk[0] = blk[1] = 0; }
    if (lim && e - w0 > lim) break; }
  stopw = 1; sem_post(&s1); pthread_join(wt, 0); if (!file && write(fd, "stop", 4) != 4) perror("stop"); close(fd); if (rb) { FILE *fo = fopen(rec, "wb"); if (fo) { fwrite(rb, PKT, reci, fo); fclose(fo); } } if (df) fclose(df);
  fprintf(stderr, "end: %ld packets, %ld lost, worst delay %.1f ms\n", tot, gap, worst); return 0;
}
