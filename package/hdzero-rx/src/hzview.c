// hzview SOURCE [seconds]: live HDZero 720p60 from the 4+4 bit stream of chip/live4.c (45.28 MS/s; BITS=3: 3+3 bit, live3.c) on HDMI. SOURCE: /dev/aiciq or a recording.
// Threads: read (core 0) -> resample (1) -> FFT, sync, bits (2) -> picture (3); one more waits for the screen refresh.
#define _GNU_SOURCE
#include "dec.h"
#undef H
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#define PKT 23552
#define PSMAX 30720
static int PS = 23040;                 // samples per packet: 23040 with 4+4 bit, 30720 with 3+3 bit (BITS=3)
#define NRP 256                         // packets in the sample ring, 174 ms
#define W 960
#define H 720
#include "screen.h"
static double now(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static int RT = 2; // above the driver threads (1): they go to another core then
static int file, nodrm, fast; static atomic_int done;
#define LD_(x) atomic_load_explicit(&x, memory_order_acquire)
#define ST_(x, v) atomic_store_explicit(&x, v, memory_order_release)
static void setcore(int c, int rt) { cpu_set_t m; CPU_ZERO(&m); CPU_SET(c, &m); sched_setaffinity(0, sizeof m, &m); if (rt) { struct sched_param p = {rt}; sched_setscheduler(0, SCHED_FIFO, &p); } }
static int waits(sem_t *s) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_nsec += 100000000; if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; } return sem_timedwait(s, &t); }
// ---- raw packets
static uint8_t raw[NRP][PKT] __attribute__((aligned(64))); static uint32_t rtag[NRP]; static atomic_long rhead, rtail; static sem_t sraw; static volatile long lost, npkt; static int fd;
// packet n of the stream sits in raw[n % NRP], rtag tells whether it really arrived
static void *reader(void *x) { (void)x; setcore(0, 10); static uint8_t pk[PKT] __attribute__((aligned(64))); uint32_t first = 0; int any = 0; double w0 = 0; long last = -1;
  while (!LD_(done)) {
    if (!file) { struct pollfd p = {fd, POLLIN, 0}; const int r = poll(&p, 1, 1000); if (r <= 0) { if (!r && any) { fprintf(stderr, "stream stopped\n"); break; } continue; } }
    const ssize_t r = read(fd, pk, PKT); if (r != PKT) { if (file) break; if (errno == EINTR || errno == EAGAIN) continue; perror("read"); break; }
    uint32_t ch; memcpy(&ch, pk + 23048, 4); if (!any) { first = ch; any = 1; w0 = now(CLOCK_MONOTONIC); } const long n = (uint32_t)(ch - first) / (PS / 512); if (n <= last || n > last + 100000) continue; lost += n - last - 1; npkt++;
    if (file) { if (!fast) { const double due = w0 + n * PS / 45.28e6, t = now(CLOCK_MONOTONIC); if (t < due) usleep((due - t) * 1e6); } while (n - LD_(rtail) > NRP - 20 && !LD_(done)) usleep(500); }
    for (long k = last + 1 > n - NRP ? last + 1 : n - NRP; k < n; k++) rtag[k % NRP] = ~0u;
    memcpy(raw[n % NRP], pk, PKT); rtag[n % NRP] = n; last = n; ST_(rhead, n + 1); sem_post(&sraw); }
  ST_(done, 1); sem_post(&sraw); return 0; }
// ---- resampler: follows the symbol clock that the next stage tells it
typedef struct { hf r[1024] __attribute__((aligned(16))), i[1024]; double a0, adj; long j; int epoch; } Tsym;
#define NQ 32
static Tsym tq[NQ]; static atomic_long th_, tt_; static sem_t stq, stfree; static atomic_int reacq;
static struct { double dt, dslen, df; long at; } req; static atomic_int reqset;
static int8_t *SI, *SQ; static long have;             // packets unpacked so far
#define RP 4                           // packets of samples kept: all rings between the stages fit the cache
#define RS ((long)RP * PS)
static int npost; // wake the next stage for every 8 symbols, or before going to sleep
#define FLUSHQ() do { if (npost) { npost = 0; sem_post(&stq); } } while (0)
static int need(double t) { // samples up to t + a symbol present? unpack, wait if needed
  const long k = ((long)t + 1024 * 2 + 64) / PS; while (have <= k) { while (LD_(rhead) <= have) { if (LD_(done)) return 0; FLUSHQ(); waits(&sraw); }
    if (LD_(rhead) - have > NRP - 8) return -1; const long s = have % NRP, o = have % RP * PS;
    if (rtag[s] == (uint32_t)have) (BITS == 4 ? unpack4 : unpack3)(raw[s] + 4, SI + o, SQ + o, PS), dcmeas(SI + o, SQ + o, PS); else { memset(SI + o, 0, PS); memset(SQ + o, 0, PS); }
    if (!o) { memcpy(SI + RS, SI, 4096); memcpy(SQ + RS, SQ, 4096); } have++; ST_(rtail, have); }
  return 1; }
static void window(double t, hf *re, hf *im) { long b = (long)t - 16, m = b / RS * RS; resample_real(SI, SQ, t - m, re, im); }
static double F0 = -2e6; static volatile long jumps, nacq; static atomic_int lagmax, lagnow; static volatile double lagsum, stopmax; static volatile long lagn;
static void order(const hf *c, hf *o) { memcpy(o, c + 576, 896); memcpy(o + 448, c, 896); }
// thresholds for weak signals: frame start (two / one more symbol alike), prefix, share of the pilots' power that must agree
static float C1 = .2f, C2 = .13f, PRE = .2f, OKT = .15f, SPT = .5f;
static volatile float lastq; // prefix match of the last search: about .1 = only noise, .5 = signal as strong as the noise
static int acquire(double *t, double *slen) { // timing and carrier from the cyclic prefix of 100 symbols; 1 = found
  enum { NA = 100, M = NA * 1056 + 1100 }; static cf y[M]; const double t0 = file ? *t + 64 : LD_(rhead) > have ? (double)LD_(rhead) * PS + 64 : *t; f0 = F0 / 45.28e6; have = (long)t0 / PS; ST_(rtail, have); double pw = 0;
  cf ro = 1, st = cexp(-2 * M_PI * I_ * f0 * RIN); for (int i = 0; i < M; i++) { const double u = t0 + i * RIN; if (i % 256 == 0) { const int r = need(u); if (r <= 0) return r; ro = cexp(-2 * M_PI * I_ * fmod(f0 * (u - t0), 1)); } const long k = (long)u; const float a = u - k; const long q = k % RS; const cf z = (SI[q] + I_ * SQ[q]) * (1 - a) + (SI[q + 1] + I_ * SQ[q + 1]) * a; y[i] = z * ro; ro *= st; pw += crealf(z * conjf(z)); }
  static cf fold[1056]; memset(fold, 0, sizeof fold); for (int i = 0; i < NA * 1056; i++) fold[i % 1056] += y[i] * conjf(y[i + 1024]); int best = 0; float bm = 0; cf bz = 0; for (int i = 0; i < 1056; i++) { cf s = 0; for (int k = 0; k < 32; k++) s += fold[(i + k) % 1056]; if (cabsf(s) > bm) { bm = cabsf(s); best = i; bz = s; } }
  const float q = bm / (pw / M * 32 * NA + 1e-9); lastq = q; if (q < PRE) return 0; f0 += -cargf(bz) / (2 * M_PI * 1024) / RIN; *t = t0 + (best + 16) * RIN; *slen = 1056 * RIN; mixer();
  static hf a[1024] __attribute__((aligned(16))), b[1024] __attribute__((aligned(16))), c[1024] __attribute__((aligned(16))), d[1024] __attribute__((aligned(16))); static Sym s[2]; double sc[9] = {0};
  for (int j = 0; j < 40; j++) { if (need(*t) <= 0) return 0; window(*t, a, b); fft(a, b, c, d); Sym *x = s + (j & 1), *p = s + (~j & 1); order(c, x->r); order(d, x->i); *t += *slen; if (j) for (int k = -4; k <= 4; k++) { cf z = 0; for (int v = 1; v < 23; v++) { const int n = PCOL[v] + k; z += (x->r[n] + I_ * x->i[n]) * conjf(p->r[n] + I_ * p->i[n]); } sc[k + 4] += cabsf(z); } }
  int wh = 0; for (int k = 0; k < 9; k++) if (sc[k] > sc[wh + 4]) wh = k - 4; f0 += wh * 27e6 / 1024 / 45.28e6; mixer(); fprintf(stderr, "signal found: carrier %.1f kHz, prefix match %.2f\n", f0 * 45.28e3, q); nacq++; return 1; }
static void *resampler(void *x) { (void)x; setcore(1, RT); double t = 0, slen = 1056 * RIN, ph = 0, adj = 0; long j = 0; int epoch = 0, on = 0; mixer();
  while (!LD_(done) || LD_(rhead) > have) {
    if (atomic_exchange(&reacq, 0)) on = 0;
    if (!on) { const int r = acquire(&t, &slen); if (r < 0 || (!r && !LD_(done))) { have = LD_(rhead); t = (double)have * PS; ST_(rtail, have); if (r == 0) usleep(20000); continue; } if (!r) break; on = 1; epoch++; ST_(reqset, 0); atomic_exchange(&reacq, 0); ph = 0; j = 0; adj = 0; }
    if (!file && LD_(rhead) - have > 60) { on = 0; jumps++; continue; }                // too far behind: start over at the newest data
    if (LD_(reqset) && j >= req.at) { t += req.dt; ph -= 2 * M_PI * f0 * req.dt; adj = req.dt; slen += req.dslen; if (req.df) { f0 += req.df; mixer(); } ST_(reqset, 0); }
    const int r = need(t); if (r < 0) { on = 0; jumps++; continue; } if (!r) break; const int lag = LD_(rhead) - have; lagsum += lag; lagn++; ST_(lagnow, lag); if (lag > LD_(lagmax)) ST_(lagmax, lag);
    const long h = LD_(th_); while (h - LD_(tt_) >= NQ) { if (quit) return 0; FLUSHQ(); waits(&stfree); }
    Tsym *s = tq + h % NQ; { static hf w1[1024] __attribute__((aligned(16))), w2[1024] __attribute__((aligned(16))); window(t, s->r, s->i); fftA(s->r, s->i, w1, w2); } s->a0 = ph; s->adj = adj; s->j = j++; s->epoch = epoch; adj = 0; ST_(th_, h + 1); if (++npost >= 8) FLUSHQ(); t += slen; ph = remainder(ph - 2 * M_PI * f0 * slen, 2 * M_PI); }
  ST_(th_, LD_(th_) + 0); atomic_store(&done, 2); sem_post(&stq); return 0; }
// ---- FFT, frame sync, channel, bits
#define NF 4
static int SOFT = 1; static float NM_ = 1, SG_ = .4f; static int HC = 0;
// the slots of a picture go through 128 KB of memory per array, mapped again and again behind itself
#define WR 131072
#define WL (3 * WR)
typedef struct { uint8_t *hp, *lp, *ci, *cq, *li, *lq; uint8_t bad[5600]; atomic_int slots; double t; long id; } Fr; static Fr fr_[NF]; static atomic_long fhead, ftail; static sem_t spic, spfree; static volatile long badsym, missed, nframes; static volatile double snr, posn; static double dfs;
static sem_t shelp;
#define POSTP() do { sem_post(&spic); sem_post(&shelp); } while (0)
static void slotmem(void) { for (int k = 0; k < NF; k++) { static int mf[2]; if (k < 2) { mf[k] = memfd_create("slots", 0); if (mf[k] < 0 || ftruncate(mf[k], 6 * WR)) { perror("memfd"); exit(1); } }
    uint8_t **p[6] = {&fr_[k].hp, &fr_[k].lp, &fr_[k].ci, &fr_[k].cq, &fr_[k].li, &fr_[k].lq}; for (int a = 0; a < 6; a++) { uint8_t *m = mmap(0, WL, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); for (int q = 0; q < WL / WR; q++) if (mmap(m + q * WR, WR, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED | MAP_POPULATE, mf[k & 1], a * WR) == MAP_FAILED) { perror("mmap"); exit(1); } *p[a] = m; } } }
static volatile long nroom; static atomic_long cur; static atomic_int prog[91];   // painter: picture << 8 | next row to take; columns done per row
static int room(int slots, int *low) { const long n = LD_(fhead); if (LD_(cur) >> 8 != n) return slots + 900 < WR; while (*low < 90 && LD_(prog[*low]) == 61) ++*low; return slots + 900 - *low * 3720 < WR; }
// a special symbol is a copy of the training symbol: compare 224 carriers with it, weighted with the channel's power
static hf SW_[4][224] __attribute__((aligned(16)));
static void spinit(void) { for (int o = 0; o < 4; o++) { float b = 0, w[224]; for (int i = 0; i < 224; i++) { const int k = 32 * (i / 8) + 8 + i % 8; w[i] = Gw[k] * Gw[k] * TRN[o][k]; b += w[i] * TRN[o][k]; } for (int i = 0; i < 224; i++) SW_[o][i] = w[i] / b; } }
static int isspecial(const Sym *e, int o) { float16x8_t a = vdupq_n_f16(0); for (int i = 0; i < 28; i++) a = vfmaq_f16(a, vld1q_f16(e->r + 32 * i + 8), vld1q_f16(SW_[o] + 8 * i)); return vaddvq_f32(vaddq_f32(vcvt_f32_f16(vget_low_f16(a)), vcvt_high_f32_f16(a))) > SPT; }
static void *sync_(void *x_) { (void)x_; setcore(2, RT); static Sym s[2], e; static cf acc[4][896], Hh[896]; static hf c[1024] __attribute__((aligned(16))), d[1024] __attribute__((aligned(16)));
  int state = 0, ntr = 0, an[4] = {0}, o0 = 0, nd = 0, slots = 0, nsp = 0, epoch = 0, fresh = 1, idle = 0; float cprev = 0; int low = 0, nfree = 0; double slope = 0, common = 0, pn = 0, dsum = 0, adjs = 0; long pc = 0; Fr *F = 0; const double KS = 2 * M_PI / (1024 * RIN);
#define ENDF() do { F->t = now(CLOCK_MONOTONIC); atomic_store(&fr_[(LD_(fhead) + 1) % NF].slots, 0); /* or the painter takes the old picture in there */ ST_(fhead, LD_(fhead) + 1); F = 0; POSTP(); } while (0)
  for (;;) { const long h = LD_(tt_); if (h >= LD_(th_)) { if (LD_(done) == 2) break; if (nfree) { nfree = 0; sem_post(&stfree); } waits(&stq); continue; }
    Tsym *q = tq + h % NQ; Sym *x = s + (h & 1), *px = s + (~h & 1); fftB(q->r, q->i, c, d); order(c, x->r); order(d, x->i); const double a0 = q->a0, adj = q->adj; const long j = q->j; const int ep = q->epoch; ST_(tt_, h + 1); if (++nfree >= 8) { nfree = 0; sem_post(&stfree); }
    if (ep != epoch) { epoch = ep; if (F) ENDF(); state = 0; cprev = 0; fresh = 1; idle = 0; }
    if (state == 0 || state == 2) { const float co = fresh ? 0 : coh(px, x); fresh = 0;
      if (state == 0) { if (++idle > 3000) { idle = 0; atomic_store(&reacq, 1); } if (co > C1 && cprev > C1) { state = 2; ntr = 0; memset(acc, 0, sizeof acc); memset(an, 0, sizeof an); } cprev = co; }
      if (state == 2) { if (co > C2) { const int o = j & 3; const cf r = cexpf(I_ * (float)a0); for (int k = 0; k < 896; k++) acc[o][k] += (x->r[k] + I_ * x->i[k]) * r; an[o]++; if (++ntr > 40) { state = 0; cprev = 0; } continue; }
        if (ntr < 8) { state = 0; cprev = 0; continue; } const double ts = now(CLOCK_MONOTONIC); float bs = 1e30; for (int p = 0; p < 4; p++) { float er = 0; for (int k = 4; k < 892; k++) if (SPL[0][k] | SPL[1][k] | SPL[2][k] | SPL[3][k]) { cf u[4], m = 0; int nn = 0; for (int o = 0; o < 4; o++) if (an[o]) { u[o] = acc[o][k] / (an[o] * TRN[(p - o) & 3][k]); m += u[o]; nn++; } m /= nn; for (int o = 0; o < 4; o++) if (an[o]) er += cabsf(u[o] - m) / cabsf(m); } if (er < bs) { bs = er; o0 = p; } }
        cf sl = 0; for (int k = 0; k < 896; k++) { cf m = 0; int nn = 0; for (int o = 0; o < 4; o++) if (an[o] && TRN[0][k]) { m += acc[o][k] / TRN[(o0 - o) & 3][k]; nn += an[o]; } Hh[k] = nn ? m / nn : 0; const cf w = nn ? 1 / Hh[k] : 0; Wq.r[k] = crealf(w); Wq.i[k] = cimagf(w); if (k) sl += Hh[k] * conjf(Hh[k - 1]); }
        { float p = 0; for (int k = 0; k < 896; k++) p += crealf(Hh[k] * conjf(Hh[k])); p = sqrtf(p / 878); for (int k = 0; k < 896; k++) { const float g = 223.6f * fminf(cabsf(Hh[k]) / p, 1.4f); Gw[k] = g; Gt[k] = lrintf(g * 1.5f / 2.2360679775f); } spinit(); }
        const double pos = -cargf(sl) * 1024 / (2 * M_PI) - 16; posn = pos;   // where the window sits in the prefix, 27 MS/s samples off the middle
        state = 1; nd = slots = nsp = 0; slope = common = pn = dsum = adjs = 0; pc = 0; idle = 0;
        low = 0; while (LD_(fhead) - LD_(ftail) >= 2) { if (quit) return 0; waits(&spfree); } F = fr_ + LD_(fhead) % NF; memset(F->bad, 0, sizeof F->bad); atomic_store(&F->slots, 0); F->id = LD_(fhead);
        if (!LD_(reqset)) { req.dt = fabs(pos) > .3 ? (fabs(pos) > 8 ? 1 : .3) * pos * RIN : 0; req.dslen = 0; req.df = dfs * .3; dfs = 0; static double pp; static int hp_; static long pj; static double pd; if (hp_ && j - pj > 400 && j - pj < 450 && fabs(pos) < 8) req.dslen = .1 * ((pos - pp) * RIN + pd) / (j - pj); pp = pos; hp_ = 1; pj = j; pd = req.dt; req.at = j + 100; ST_(reqset, 1); }
        { const double q = now(CLOCK_MONOTONIC) - ts; if (q > stopmax) stopmax = q; }
      } else continue; }
    slope += adj * KS; adjs += adj; int ok;
    hf cr_[28], ci_[28], fr[32], fi[32]; cplxramp(a0 - common, -slope, cr_, ci_, fr, fi);
    { cf z[24], S = 0; float en = 0; for (int p = 0; p < 24; p++) { const int n = PCOL[p]; z[p] = (x->r[n] + I_ * x->i[n]) * (Wq.r[n] + I_ * Wq.i[n]) * PVAL[p] * ((cr_[n / 32] + I_ * ci_[n / 32]) * (fr[n % 32] + I_ * fi[n % 32])); S += z[p]; en += crealf(z[p] * conjf(z[p])); }
      const float am = cabsf(S) / 24; ok = am > .3f && am * am * 24 > OKT * en; if (ok) { const float dc = cargf(S); float u = 0, v = 0, w = 0; const cf r = conjf(S) / (24 * am); for (int p = 0; p < 24; p++) { const int k = PCOL[p] - 448; const cf y = z[p] * r; u += k * cimagf(y); v += (float)k * k * fmaxf(crealf(y), .2f); w += (crealf(y) - 1) * (crealf(y) - 1) + cimagf(y) * cimagf(y); }
        common += dc; dsum += dc; slope += SG_ * u / v; pn += w; pc += 24; // the phase is corrected at once, the slope from the next symbol on
        for (int p = 0; p < 28; p++) { const cf y = (cr_[p] + I_ * ci_[p]) * r; cr_[p] = crealf(y); ci_[p] = cimagf(y); } } }
    equalize(x, cr_, ci_, fr, fi, &e); const int o = (o0 - (j & 3)) & 3;
    while (F && !room(slots, &low)) { if (quit) return 0; nroom++; if (nfree) { nfree = 0; sem_post(&stfree); } ST_(F->slots, slots); POSTP(); waits(&spfree); while (!sem_trywait(&spfree)) ; }
    if (nd < 409) { if (isspecial(&e, o)) nsp++; else { const int k = bitsc(&e, o, F->hp + slots, F->lp + slots, F->ci + slots, F->cq + slots, F->li + slots, F->lq + slots); if (!ok) { badsym++; for (int b = slots / 62; b <= (slots + k) / 62; b++) F->bad[b] = 1; } slots += k; }
      if (++nd == 409) { state = 3; ntr = 0; if (nsp > 3) { const int g = (nsp - 3) * 823; for (int b = slots / 62; b <= (slots + g) / 62 && b < 5400; b++) F->bad[b] = 1; slots += g; } } if (nd % 9 == 0) { ST_(F->slots, slots); POSTP(); } continue; }
    if (ntr < 4 && isspecial(&e, o)) { ntr++; continue; } bitsc(&e, o, F->hp + slots, F->lp + slots, F->ci + slots, F->cq + slots, F->li + slots, F->lq + slots); if (!ok) for (int b = slots / 62; b < 5400; b++) F->bad[b] = 1; if (slots < 330000 || slots > 336000) { missed++; if (slots < 334800) memset(F->bad + slots / 62, 1, 5400 - slots / 62); }
    ST_(F->slots, 334800); ENDF(); nframes++; state = 0; cprev = 0; if (pc) snr = -10 * log10(pn / pc); if (pc) { const float v = pn / pc / 2 * NM_; for (int q = 0; q < 256; q++) PE[q] = 1 / (1 + expf(fminf(.4472f * (q + .5f) / 223.6f / v, 20))); } dfs = dsum / 412 / (2 * M_PI * 1056 * RIN); }
  if (F) ENDF(); atomic_store(&done, 3); POSTP(); return 0; }
// ---- picture
// repair: a block with a doubtful sign bit is also decoded with that bit turned; the version that fits the neighbours or the last picture wins
static int REP = 1; static uint8_t Y[H * W + 32], C[H * W + 32]; static int LATE = 6, LAGP = 8; static volatile long ncheap; static int THR = 12, NT_ = 1; static float WP = .25f, WMIN = 1, WMAX = .25f, EASY = 5, KEEP = 1.2f; static volatile long nflag, nturn, nkeep, ncand;
#define ABS8(a, b) vaddlvq_u8(vabdq_u8(a, b))
static float cost(const uint8_t *p, const uint8_t *q, const uint8_t *top, const uint8_t *left, float *sp) { // p: 8x8 candidate, q: 8x8 of the last picture
  const float t = (ABS8(vld1q_u8(p), vld1q_u8(q)) + ABS8(vld1q_u8(p + 16), vld1q_u8(q + 16)) + ABS8(vld1q_u8(p + 32), vld1q_u8(q + 32)) + ABS8(vld1q_u8(p + 48), vld1q_u8(q + 48))) / 64.f; float s = 0; int n = 0;
  if (top) { s += vaddlv_u8(vabd_u8(vld1_u8(p), vld1_u8(top))); n += 8; } if (left) { int v = 0; for (int i = 0; i < 8; i++) v += abs(p[8 * i] - left[i]); s += v; n += 8; } s = n ? s / n : t; if (sp) *sp = s;
  return WMIN * fminf(s, t) + WMAX * fmaxf(s, t); }
// plane pointer d with pixel step inc (1 luma, 2 chroma); ns slots; returns 1 if the block was written here
static int repair(const uint8_t *h, const uint8_t *l, const uint8_t *ci, const uint8_t *cq, const SL *sl, int ns, uint8_t *d, int inc, int hasleft, int hastop) {
  uint8_t best[3], bp[3]; int nb = 0;
  { const uint8x16_t t = vdupq_n_u8(THR); uint8x16_t m; if (ns == 22) m = vminq_u8(vminq_u8(vld1q_u8(ci), vld1q_u8(cq)), vminq_u8(vld1q_u8(ci + 6), vld1q_u8(cq + 6))); else { const uint8x8_t a = vmin_u8(vmin_u8(vld1_u8(ci), vld1_u8(cq)), vmin_u8(vld1_u8(ci + 1), vld1_u8(cq + 1))); m = vcombine_u8(a, a); } if (!vmaxvq_u8(vcltq_u8(m, t))) return 0; }
  for (int s = 0; s < ns; s++) for (int c = 0; c < 2; c++) { const int v = c ? cq[s] : ci[s]; if (v >= THR) continue; int i = nb < NT_ ? nb++ : v < best[NT_ - 1] ? NT_ - 1 : -1; if (i < 0) continue; for (; i && best[i - 1] > v; i--) { best[i] = best[i - 1]; bp[i] = bp[i - 1]; } best[i] = v; bp[i] = 2 * s + c; }
  uint8_t old[64], cd[2][64], lf[8], tp[8]; int cur = 0; for (int y = 0; y < 8; y++) { const uint8_t *z = d + y * W; if (inc == 1) memcpy(old + 8 * y, z, 8); else for (int x = 0; x < 8; x++) old[8 * y + x] = z[2 * x]; if (hasleft) lf[y] = z[-inc]; } if (hastop) for (int x = 0; x < 8; x++) tp[x] = d[x * inc - W];
  const int hb = 2 * ns - 1; const uint64_t u = p24(h) >> (48 - 2 * ns), w = p24(l) >> (48 - 2 * ns); const uint8_t *T_ = hastop ? tp : 0, *L_2 = hasleft ? lf : 0;
#define DEC(u, o) do { if (inc == 1) lumaq(u, w, o, 8, sl); else chromaq(u, w, o, 8, 1, sl); } while (0)
  DEC(u, cd[0]); float sp, b = cost(cd[0], old, T_, L_2, &sp); nflag++; const uint8_t *win = cd[0];
  if (b > EASY) { for (int i = 0; i < nb; i++) { DEC(u ^ 1ull << (hb - bp[i]), cd[!cur]); float s2; const float c = cost(cd[!cur], old, T_, L_2, &s2) + WP * best[i]; ncand++; if (c < b) { b = c; sp = s2; cur = !cur; win = cd[cur]; if (i >= 0) nturn++; } }
    if (KEEP > 0 && (T_ || L_2)) { float so; cost(old, old, T_, L_2, &so); if (sp > KEEP * so + 6) { win = old; nkeep++; } } }
  for (int y = 0; y < 8; y++) { uint8_t *z = d + y * W; if (inc == 1) memcpy(z, win + 8 * y, 8); else for (int x = 0; x < 8; x++) z[2 * x] = win[8 * y + x]; } return 1; }
static atomic_int ready = -1, shown = 0; static sem_t sdisp; static FILE *dump; static volatile long nshown, badrec, stale; static double bt[3]; static volatile double dly, dlym;
// two threads share the rows of a picture; a row follows the one above it, whose pixels it compares with
static atomic_int rdone; static int back = 1; static double cpup[2];
static void paintrow(long n, int row) { Fr *F = fr_ + n % NF; const int av = LD_(F->slots) / 3720, have_ = row < av, late = av - row > LATE || LD_(lagnow) > LAGP, rep = REP && !late, soft = SOFT && !late; if (late) ncheap++; if (have_ && F->id != n) stale++;
  if (have_) for (int c = 0; c < 60; c++) { if (c) ST_(prog[row], c); const int up = row > 0 && LD_(prog[row - 1]) > c; // without waiting: the row above is nearly always ahead
 const int i = row * 60 + c; if (F->bad[i]) { badrec++; continue; } const uint8_t *h = F->hp + i * 62, *l = F->lp + i * 62; uint8_t *y = Y + row * 8 * W + 16 * c, *q = C + row * 8 * W + 16 * c; const uint8_t *ci = F->ci + i * 62, *cq = F->cq + i * 62;
        static const uint8_t at[4] = {0, 22, 44, 53}; for (int b = 0; b < 4; b++) { const int a = at[b], ns = b < 2 ? 22 : 9; const uint64_t w = p24(l + a) >> (48 - 2 * ns); const SL s_ = {F->li + i * 62 + a, F->lq + i * 62 + a, ns, w}, *sl = soft ? &s_ : 0; uint8_t *z = b < 2 ? y + 8 * b : q + b - 2;
          if (rep && repair(h + a, l + a, ci + a, cq + a, sl, ns, z, b < 2 ? 1 : 2, c > 0 || b == 1, up)) continue; if (b < 2) lumaq(p24(h + a) >> 4, w, z, W, sl); else chromaq(p24(h + a) >> 30, w, z, W, b, sl); } }
  if (!nodrm) for (int y = row * 8; y < row * 8 + 8; y++) { memcpy(VB[back] + y * PI, Y + y * W, W); memcpy(VB[back] + (H + y) * PI, C + y * W, W); }
  ST_(prog[row], 61); atomic_fetch_add(&rdone, 1); sem_post(&spfree); }
static int take(void) { long c = LD_(cur); const long n = c >> 8; const int row = c & 255; if (row >= 90 || (n >= LD_(fhead) && (n > LD_(fhead) || LD_(fr_[n % NF].slots) / 3720 <= row))) return 0; if (atomic_compare_exchange_strong(&cur, &c, c + 1)) paintrow(n, row); return 1; }
static void *helper(void *x) { (void)x; setcore(HC, 0); struct sched_param p = {0}; sched_setscheduler(0, SCHED_IDLE, &p); while (LD_(done) < 4 && !quit) { if (take()) { if (LD_(rdone) == 90) sem_post(&spic); } else waits(&shelp); cpup[1] = now(CLOCK_THREAD_CPUTIME_ID); } return 0; }
#define NEXT() do { for (int q = 0; q < 91; q++) ST_(prog[q], 0); ST_(rdone, 0); ST_(cur, n << 8); sem_post(&shelp); } while (0)
static void *painter(void *x) { (void)x; setcore(3, 0); memset(Y, 16, sizeof Y); memset(C, 128, sizeof C); long n = 0;
  for (;;) { if (take()) continue; if ((LD_(cur) & 255) < 90) { if (LD_(done) == 3 && n >= LD_(fhead)) break; waits(&spic); continue; } if (LD_(rdone) < 90) { waits(&spic); continue; }
    if (n >= LD_(fhead)) { waits(&spic); continue; } Fr *F = fr_ + n % NF; // painted, its end is only announced a moment later
    if (dump) { fwrite(Y, 1, W * H, dump); fwrite(C, 1, W * H, dump); } if (snap) { snap = 0; FILE *o = fopen("/tmp/hzsnap.tmp", "wb"); if (o) { fwrite(Y, 1, W * H, o); fwrite(C, 1, W * H, o); fclose(o); rename("/tmp/hzsnap.tmp", "/tmp/hzsnap.yuv"); } }
    bt[back] = F->t; n++; ST_(ftail, n); const int shown_ = back; sem_post(&spfree); if (nodrm) { nshown++; NEXT(); continue; }
    const int old = atomic_exchange(&ready, shown_); sem_post(&sdisp); back = old >= 0 ? old : 3 - back - LD_(shown); if (back < 0 || back > 2 || back == LD_(shown) || back == LD_(ready)) for (back = 0; back == LD_(shown) || back == LD_(ready); back++) ; NEXT(); }
  fprintf(stderr, "picture stage: %.2f + %.2f ms per frame\n", 1e3 * now(CLOCK_THREAD_CPUTIME_ID) / (n + 1e-9), 1e3 * cpup[1] / (n + 1e-9)); sem_post(&sdisp); atomic_store(&done, 4); return 0; }
static void *shower(void *x) { (void)x; setcore(0, 5); int cur = 0; while (LD_(done) < 3 && !quit) { if (waits(&sdisp)) continue; const int n = LD_(ready); if (n < 0 || n == cur) continue; atomic_store(&shown, n); int e = n; if (!atomic_compare_exchange_strong(&ready, &e, -1)) { continue; } if (flip(n)) perror("flip"); cur = n; nshown++; { const double d = now(CLOCK_MONOTONIC) - bt[n]; dly += d; if (d > dlym) dlym = d; } } return 0; }
// SIGUSR2: the last 200 packets (0.14 s of signal) go to /tmp/hzraw.bin, to be played with "hzview file"
static volatile sig_atomic_t grab; static void ongrab(int s) { (void)s; grab = 1; }
static void saveraw(void) { static uint8_t c[200][PKT]; int m = 0; const long h = LD_(rhead); for (long n = h > 200 ? h - 200 : 0; n < h; n++) if (rtag[n % NRP] == (uint32_t)n) memcpy(c[m++], raw[n % NRP], PKT); // copy first: the ring goes on
  FILE *o = fopen("/tmp/hzraw.tmp", "wb"); if (!o) return; fwrite(c, PKT, m, o); fclose(o); rename("/tmp/hzraw.tmp", "/tmp/hzraw.bin"); }
static void level(float *mean, float *clip) { // of the newest packet: mean of |I|, |Q| in steps of 1..7, and how many are at the limit
  static int8_t a[PSMAX + 64], b[PSMAX + 64]; const int f4 = BITS == 4; long m = 0, c = 0; const long h = LD_(rhead); if (!h) { *mean = *clip = 0; return; } (f4 ? unpack4 : unpack3)(raw[(h - 1) % NRP] + 4, a, b, PS); for (int i = 0; i < PS; i++) { const int x = abs(a[i]), y = abs(b[i]); m += x + y; c += (x >= (f4 ? 15 : 7)) + (y >= (f4 ? 15 : 7)); } *mean = m / (f4 ? 4.f : 2.f) / PS; *clip = 50.f * c / PS; }
int main(int argc, char **argv) { const char *src = argc > 1 ? argv[1] : "/dev/aiciq"; const double lim = argc > 2 ? atof(argv[2]) : 0; file = strncmp(src, "/dev/", 5) != 0; nodrm = getenv("NODRM") != 0; fast = getenv("FAST") != 0; if (getenv("F0")) F0 = atof(getenv("F0")); if (getenv("FC")) FC = atof(getenv("FC")); if (getenv("DUMP")) dump = fopen(getenv("DUMP"), "wb"); if (getenv("A43")) wide = 0;
#define EV(n, v) if (getenv(n)) v = atof(getenv(n))
  EV("DCOFF", DCOFF); EV("BITS", BITS); if (BITS == 3) { PS = PSMAX; LAGP = 6; } EV("C1", C1); EV("C2", C2); EV("PRE", PRE); EV("OKT", OKT); EV("SPT", SPT); EV("REP", REP); EV("RT", RT); if (file) RT = 0; EV("LATE", LATE); EV("LAGP", LAGP); if (file) LAGP = 1 << 30; EV("SOFT", SOFT); EV("NM", NM_); EV("SGAIN", SG_); EV("LTHR", LTHR); EV("LSB", LSB); EV("HC", HC); EV("THR", THR); EV("NT", NT_); EV("WP", WP); EV("WMIN", WMIN); EV("WMAX", WMAX); EV("EASY", EASY); EV("KEEP", KEEP);
  struct sigaction sa = {.sa_handler = on}; sigaction(SIGINT, &sa, 0); sigaction(SIGTERM, &sa, 0); sigaction(SIGUSR1, &sa, 0); sa.sa_handler = ongrab; sigaction(SIGUSR2, &sa, 0); double every = 2; EV("STAT", every); fd = open(src, O_RDONLY | (file ? 0 : O_RDWR)); if (fd < 0) { perror(src); return 1; } if (!nodrm && display()) return 2;
  SI = calloc(1, RS + 4096); SQ = calloc(1, RS + 4096); memset(rtag, 255, sizeof rtag); fftinit(); bitinit(); idctinit(); divinit(); slotmem(); taps(); sem_init(&sraw, 0, 0); sem_init(&stq, 0, 0); sem_init(&stfree, 0, 0); sem_init(&spic, 0, 0); sem_init(&spfree, 0, 0); sem_init(&sdisp, 0, 0);
  sem_init(&shelp, 0, 0); pthread_t ht; pthread_create(&ht, 0, helper, 0); pthread_t t[5]; void *(*fn[5])(void *) = {reader, resampler, sync_, painter, shower}; clockid_t ck[5]; double c0[5] = {0}; for (int i = 0; i < 5 - nodrm; i++) { pthread_create(t + i, 0, fn[i], 0); pthread_getcpuclockid(t[i], ck + i); }
  const double w0 = now(CLOCK_MONOTONIC); double rep = w0, hp0 = 0, l0 = w0; /* the time limit counts from the first packet */ long a = 0, b = 0, g = 0, br = 0, nf = 0; fprintf(stderr, "start at uptime %.1f s\n", w0);
  while (LD_(done) < 4) { usleep(100000); const double w = now(CLOCK_MONOTONIC); if (grab) { grab = 0; saveraw(); } if (!npkt) l0 = w; if (quit || (lim && w - l0 > lim)) { quit = 1; if (!LD_(done)) atomic_store(&done, 1); break; }
    if (w - rep >= every && LD_(done) == 0) { double c[5] = {0}; for (int i = 0; i < 5 - nodrm; i++) { const double v = now(ck[i]); c[i] = 100 * (v - c0[i]) / (w - rep); c0[i] = v; } const int lg = atomic_exchange(&lagmax, 0); float lv, cl; level(&lv, &cl);
      fprintf(stderr, "%5.1fs decoded %.1f shown %.1f fps | packets %ld lost %ld | bad symbols %ld kept blocks %.2f%% odd frames %ld | SNR %.1f dB window %+.1f | behind mean %.1f max %d packets, channel %.2f ms, restarts %ld+%ld | cpu %.0f %.0f %.0f %.0f %.0f +%.0f %% | level %.2f clipped %.1f %% doubtful %ld search %.2f\n", w - w0, (nframes - a) / (w - rep), (nshown - b) / (w - rep), npkt, lost, badsym - g, 100. * (badrec - br) / (5400. * (nframes - a) + 1), missed, snr, posn, lagsum / (lagn + 1e-9), lg, 1e3 * stopmax, nacq, jumps, c[0], c[1], c[2], c[3], c[4], 100 * (cpup[1] - hp0) / (w - rep), lv, cl, nframes > a ? (nflag - nf) / (nframes - a) : 0, lastq); nf = nflag; hp0 = cpup[1]; rep = w; a = nframes; b = nshown; g = badsym; br = badrec; lagsum = lagn = 0; stopmax = 0; } }
  for (int i = 0; i < 5 - nodrm; i++) { sem_post(&sraw); sem_post(&stq); sem_post(&spic); sem_post(&sdisp); if (i == 0 || LD_(done) >= 4 || quit) { struct timespec q; clock_gettime(CLOCK_REALTIME, &q); q.tv_sec += 2; pthread_timedjoin_np(t[i], 0, &q); } }
  if (!file && write(fd, "stop", 4) != 4) perror("stop"); if (dump) fclose(dump); fprintf(stderr, "end: %ld packets, %ld lost, %ld frames decoded, %ld shown, %ld blocks kept, %ld stale, %ld odd, restarts %ld+%ld\n", npkt, lost, nframes, nshown, badrec, stale, missed, nacq, jumps); if (nframes) fprintf(stderr, "repair: per picture %ld blocks with doubtful bits, %ld tries, %ld turned, %ld kept old; waits for room %ld, rows without repair %.0f %%\n", nflag / nframes, ncand / nframes, nturn / nframes, nkeep / nframes, nroom, 100. * ncheap / 90 / nframes); fprintf(stderr, "last symbol to screen: mean %.1f ms, max %.1f ms\n", 1e3 * dly / (nshown + 1e-9), 1e3 * dlym); fflush(0); _exit(0); }
