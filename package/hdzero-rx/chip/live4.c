// gapless stream: 45.28 MS/s, 4+4 bit clipped, 23552-byte SDIO packets: header, 23040 samples, trailer at 23044: index, first sample / 512
typedef unsigned int u32; typedef volatile u32 v32;
#define R(a) (*(v32 *)(a))
#define CY R(0x4032011c)
#define US R(0x40320120)
#define MAGIC 0x174ff0
#define RES ((v32 *)0x174000)
#define PAR ((v32 *)0x174800)   /* 0: packets, 0xffffffff = endless */
#define LOG ((v32 *)0x175000)
#define SAVE ((u32 *)0x172000)
#define DESC ((v32 *)0x174900)
#define CTL R(0x40342004)
#define SD 0x40240000
#define SLOT 0x5c00
#define NS 8
static const u32 slots[NS] = {0x1a8000,0x1adc00,0x1b3800,0x1b9400,0x1c4000,0x1c9c00,0x1cf800,0x1d5400};
static struct { u32 fill, iss, done, t, maxs, maxq; } g;
static void service(void) {
  if (g.iss != g.done) { if (!(R(SD + 0x1c) & 0x800)) return; (void)R(SD + 0x194); R(SD + 0x18) = 0x800; g.done++; const u32 d = CY - g.t; if (d > g.maxs) g.maxs = d; }
  if (g.fill == g.iss) return;
  DESC[0] = slots[g.iss % NS]; DESC[1] = 0; DESC[2] = 0x80000000 + SLOT; g.iss++; g.t = CY; __asm__ volatile("dsb");
  R(SD + 0x148) = 0x40; while (R(SD + 0x148) & 0x80) ; R(SD + 0x168) = (u32)DESC; R(SD + 0x16c)++; R(SD + 0x14c) = 0x40;
}
// 512 samples -> 512 bytes, 4+4 bit, clipped, same range as g3.c (12-bit value +-512, step 64), offset binary 0..15. A word from the top nibble down: I0 I2 I1 I3 Q0 Q2 Q1 Q3
__attribute__((naked, noipa)) static void pack(const u32 *p, u32 *o) { __asm__ volatile(  // p on a multiple of 2048 bytes
  ".macro pr a b\n lsr \\b,\\b,#8\n sel \\a,\\a,\\b\n uqadd8 \\a,\\a,r10\n uqsub8 \\a,\\a,r11\n.endm\n"
  ".macro qd o a b c d\n pr \\a \\b\n pr \\c \\d\n and \\a,r12,\\a,lsl #2\n and \\c,lr,\\c,lsr #2\n orr \\o,\\a,\\c\n.endm\n"
  "push {r4-r11,lr}\n mov r10,#0xa0000\n msr APSR_g,r10\n mov r10,#0x60606060\n mov r11,#0xc0c0c0c0\n mov r12,#0xf0f0f0f0\n mov lr,#0x0f0f0f0f\n .balign 8\n"
  "1:\n.rept 16\n ldmia r0!,{r2-r9}\n qd r2 r2 r3 r4 r5\n qd r3 r6 r7 r8 r9\n stmia r1!,{r2,r3}\n.endr\n"
  " tst r0,#0x600\n bne 1b\n pop {r4-r11,pc}\n"); }
static void run(void) {
  u32 m, i, j, n = 0, k, t, fr = 0, late = 0, drop = 0, row = 0, part = 0, skip = 0, chunk = 0, mx = 0, why = 0, s0, s1, t1, w0; u32 *o = 0;
  __asm__ volatile("mrs %0, primask\n cpsid i" : "=r"(m)); for (i = 0; i < 32; i++) RES[i] = 0; for (i = 0; i < 6; i++) ((u32 *)&g)[i] = 0;
  for (i = 0; i < NS; i++) for (j = 0; j < SLOT / 4; j++) { const u32 a = slots[i] + 4 * j, w = R(a); if ((w >> 8 & 0xffff) == 0x1aa && n < 1000) { SAVE[2 * n] = a; SAVE[2 * n + 1] = w; n++; } }
  w0 = R(0x40330800); R(0x40330800) = PAR[1]; s0 = R(0x40342000); s1 = R(0x4034202c); R(0x4034202c) = (s1 & ~0x8fu) | 2; R(0x40342000) = 0x00f00010; { const u32 z = US; while (US - z < 2000) ; }
  CTL = 0x341; t = CY; t1 = US;
  for (k = 1;; k++) {
    t += 86840; fr += 280; if (fr >= 283) { fr -= 283; t++; }          // 16384 samples at 22.64 MS/s = 16384 * 3000 / 283 cycles
    if ((int)(CY - t) > 0) late++;
    while ((int)(CY - t) < 720) service();
    CTL = k & 1 ? 0x241 : 0x141; const u32 *p = (const u32 *)(k & 1 ? 0x100000 : 0x110000);
    for (i = 0; i < 32; i++, p += 512, chunk++) {
      if (!part) {
        const u32 q = g.fill - g.done; if (q > g.maxq) g.maxq = q; skip = q >= NS;
        if (skip) { drop++; if (++row > 400) { why = 1; goto out; } } else { row = 0; o = (u32 *)slots[g.fill % NS]; o[0] = 0x1f5bfc; o[5762] = chunk; o++; }
      }
      if (!skip) { pack(p, o); o += 128; }
      if (++part == 45) { part = 0; if (!skip) { ((u32 *)slots[g.fill % NS])[5761] = g.fill; g.fill++; if (g.fill == PAR[0]) goto out; } }
      service();
    }
    CTL = 0x341; const u32 d = CY - t; if (d > mx) mx = d;
  }
out:
  t1 = US - t1; CTL = 0x349; t = CY; while ((R(0x40342228) >> 31) && CY - t < 48000) ; CTL = 0; R(0x40342000) = s0; R(0x4034202c) = s1; R(0x40330800) = w0;
  t = US; while (g.fill != g.done && US - t < 2000000) service();
  for (i = 0; i < n; i++) R(SAVE[2 * i]) = SAVE[2 * i + 1];
  RES[1] = g.fill; RES[2] = g.done; RES[3] = drop; RES[4] = late; RES[5] = mx; RES[6] = g.maxq; RES[7] = g.maxs; RES[8] = t1; RES[9] = why; RES[10] = n; RES[0] = 0x600d;
  __asm__ volatile("msr primask, %0" :: "r"(m));
}
__attribute__((section(".entry"), used)) int entry(int id, u32 *p, int d, int s) { if (p[0] == MAGIC) run(); return ((int (*)(int, u32 *, int, int))0x152519)(id, p, d, s); }
