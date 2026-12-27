// gapless stream: 22.64 MS/s, phase bytes, 23552-byte SDIO packets: header, 23040 samples, trailer at 23044: index, first sample / 256
typedef unsigned int u32; typedef volatile u32 v32;
#define R(a) (*(v32 *)(a))
#define CY R(0x4032011c)
#define US R(0x40320120)
#define MAGIC 0x170ff0
#define RES ((v32 *)0x170d00)
#define PAR ((v32 *)0x170c00)   /* 0: packets, 0xffffffff = endless */
#define SAVE ((u32 *)0x170000)
#define DESC ((v32 *)0x170c80)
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
#define TBL 0x171800              /* 128 x 128: phase of (I, Q), 1/256 turn */
#define TBN 0x4000
static void table(void) {     // integer CORDIC
  static const u32 at[11] = {8192, 4836, 2555, 1297, 651, 326, 163, 81, 41, 20, 10}; int i, q, k;
  for (i = 0; i < 128; i++) for (q = 0; q < 128; q++) { int x = (2 * i - 127) * 4096, y = (2 * q - 127) * 4096, t, z = 0; if (x < 0) { x = -x; y = -y; z = 32768; }
    for (k = 0; k < 11; k++) { if (y > 0) { t = x + (y >> k); y -= x >> k; x = t; z += at[k]; } else { t = x - (y >> k); y += x >> k; x = t; z -= at[k]; } }
    ((unsigned char *)TBL)[i * 128 + q] = (z + 128) >> 8; }
}
__attribute__((naked, noinline)) static void pack(const u32 *p, u32 *o) { __asm__ volatile(   // 256 samples -> 256 bytes
  "push {r4-r11,lr}\n ldr r2,=0x171800\n ldr r11,=0x007f007f\n ldr r12,=0x00800001\n add lr,r0,#1024\n1: ldmia r0!,{r3-r10}\n"
#define A(r) " and " r ",r11," r ",lsr #9\n smuad " r "," r ",r12\n"
  A("r3") A("r4") A("r5") A("r6") A("r7") A("r8") A("r9") A("r10")
#define B(r) " ldrb " r ",[r2," r "]\n"
  B("r3") B("r4") B("r5") B("r6") B("r7") B("r8") B("r9") B("r10")
  " orr r3,r3,r4,lsl #8\n orr r5,r5,r6,lsl #8\n orr r7,r7,r8,lsl #8\n orr r9,r9,r10,lsl #8\n orr r3,r3,r5,lsl #16\n orr r7,r7,r9,lsl #16\n stmia r1!,{r3,r7}\n cmp r0,lr\n bne 1b\n pop {r4-r11,pc}\n .ltorg\n"); }
static void run(void) {
  u32 m, i, j, n = 0, k, t, fr = 0, late = 0, drop = 0, row = 0, part = 0, skip = 0, chunk = 0, mx = 0, why = 0, s0, s1, t1; u32 *o = 0;
  __asm__ volatile("mrs %0, primask\n cpsid i" : "=r"(m)); for (i = 0; i < 32; i++) RES[i] = 0; for (i = 0; i < 6; i++) ((u32 *)&g)[i] = 0;
  for (i = 0; i < NS; i++) for (j = 0; j < SLOT / 4; j++) { const u32 a = slots[i] + 4 * j, w = R(a); if ((w >> 8 & 0xffff) == 0x1aa && n < 380) { SAVE[2 * n] = a; SAVE[2 * n + 1] = w; n++; } }
  table(); s0 = R(0x40342000); s1 = R(0x4034202c); R(0x4034202c) = (s1 & ~0x8fu) | 2; R(0x40342000) = 0x00f00010;
  CTL = 0x361; t = CY; t1 = US;
  for (k = 1;; k++) {
    t += 173681; fr += 277; if (fr >= 283) { fr -= 283; t++; }          // 16384 samples at 22.64 MS/s = 16384 * 3000 / 283 cycles
    if ((int)(CY - t) > 0) late++;
    while ((int)(CY - t) < 720) service();
    CTL = k & 1 ? 0x261 : 0x161; const u32 *p = (const u32 *)(k & 1 ? 0x100000 : 0x110000);
    for (i = 0; i < 64; i++, p += 256, chunk++) {
      if (!part) {
        const u32 q = g.fill - g.done; if (q > g.maxq) g.maxq = q; skip = q >= NS;
        if (skip) { drop++; if (++row > 200) { why = 1; goto out; } } else { row = 0; o = (u32 *)slots[g.fill % NS]; o[0] = 0x1f5bfc; o[5762] = chunk; o++; }
      }
      if (!skip) { pack(p, o); o += 64; }
      if (++part == 90) { part = 0; if (!skip) { ((u32 *)slots[g.fill % NS])[5761] = g.fill; g.fill++; if (g.fill == PAR[0]) goto out; } }
      service();
    }
    CTL = 0x361; const u32 d = CY - t; if (d > mx) mx = d;
  }
out:
  t1 = US - t1; CTL = 0x369; t = CY; while ((R(0x40342228) >> 31) && CY - t < 48000) ; CTL = 0; R(0x40342000) = s0; R(0x4034202c) = s1;
  t = US; while (g.fill != g.done && US - t < 2000000) service();
  for (i = 0; i < n; i++) R(SAVE[2 * i]) = SAVE[2 * i + 1];
  RES[1] = g.fill; RES[2] = g.done; RES[3] = drop; RES[4] = late; RES[5] = mx; RES[6] = g.maxq; RES[7] = g.maxs; RES[8] = t1; RES[9] = why; RES[10] = n; RES[0] = 0x600d;
  __asm__ volatile("msr primask, %0" :: "r"(m));
}
__attribute__((section(".entry"), used)) int entry(int id, u32 *p, int d, int s) { if (p[0] == MAGIC) run(); return ((int (*)(int, u32 *, int, int))0x152519)(id, p, d, s); }
