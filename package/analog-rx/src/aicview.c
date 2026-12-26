// Live viewer: /dev/aiciq (or a recording) -> decoder -> DRM plane, no frame buffering.
// Analog NTSC decoder for gated AIC8800 IQ captures (2 of 3 lines). Persistent NV16 frame buffer.
#define _GNU_SOURCE
#include <sched.h>
#include <arm_neon.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define N 2880
#define PKT 23552
#define W 720
#define H 484
#define CW 180
#define LT 40            // luma taps
#define CT 64            // chroma taps
#define PH 32            // resampler phases
#define FS (1439.0f/63.5556f)
#define X0 9.6f
#define X1 62.2f
typedef float16_t hf;
static hf lco[PH+1][LT] __attribute__((aligned(16))), cco[CT] __attribute__((aligned(16)));
static hf cs[N+8] __attribute__((aligned(16))), sn[N+8] __attribute__((aligned(16)));
static uint8_t *Y0,*C0; static int PI=W;
#define Y(r) (Y0+(r)*PI)
#define C(r) (C0+(r)*PI)
static _Thread_local double q=63.5556, ph=0; static _Thread_local float tip=-5.5f, bl=-3.7f; static _Thread_local int V=-1, locked=0;
static _Thread_local float occ[525]; static _Thread_local long nsync, nburst;
static double now(clockid_t c){struct timespec t;clock_gettime(c,&t);return t.tv_sec+t.tv_nsec*1e-9;}
static void init(void){
  for(int p=0;p<=PH;p++){float t[LT],a=0;for(int i=0;i<LT;i++){double x=i-(LT/2-1)-(double)p/PH,fc=2.9/FS,w=fabs(x)>LT/2.0?0:.54+.46*cos(M_PI*x/(LT/2.0));
    t[i]=(fabs(x)<1e-9?2*fc:sin(2*M_PI*fc*x)/(M_PI*x))*w;a+=t[i];}for(int i=0;i<LT;i++)lco[p][i]=t[i]/a;}
  float t[CT],a=0;for(int i=0;i<CT;i++){double x=i-(CT-1)/2.0,fc=.6/FS;t[i]=sin(2*M_PI*fc*x)/(M_PI*x)*(.54+.46*cos(2*M_PI*x/CT));a+=t[i];}for(int i=0;i<CT;i++)cco[i]=t[i]*2/a;
}
static void carrier(void){double w=2*M_PI*227.5/q/FS;for(int i=0;i<N;i++){cs[i]=cos(w*i);sn[i]=sin(w*i);}}
static inline float16x8_t at2(float16x8_t y,float16x8_t x){
  float16x8_t ax=vabsq_f16(x),ay=vabsq_f16(y),mx=vaddq_f16(vmaxq_f16(ax,ay),vdupq_n_f16(1e-2f)),mn=vminq_f16(ax,ay);
  float16x8_t r=vrecpeq_f16(mx);r=vmulq_f16(r,vrecpsq_f16(mx,r));
  float16x8_t a=vmulq_f16(mn,r),s=vmulq_f16(a,a);
  float16x8_t p=vfmaq_f16(vdupq_n_f16(0.15931422f),vdupq_n_f16(-0.0464964749f),s);p=vfmaq_f16(vdupq_n_f16(-0.327622764f),p,s);
  p=vfmaq_f16(a,vmulq_f16(p,s),a);
  p=vbslq_f16(vcgtq_f16(ay,ax),vsubq_f16(vdupq_n_f16(1.57079637f),p),p);
  p=vbslq_f16(vcltzq_f16(x),vsubq_f16(vdupq_n_f16(3.14159274f),p),p);
  return vbslq_f16(vcltzq_f16(y),vnegq_f16(p),p);
}
// bytes Q0 Q1 I0 I1 -> f[n] in MHz = phase step n -> n+1
static void fm(const uint8_t*p,hf*f,float dci,float dcq){
  static _Thread_local hf I[N+8] __attribute__((aligned(16))),Q[N+8] __attribute__((aligned(16)));
  float16x8_t oi=vdupq_n_f16(dci/8),oq=vdupq_n_f16(dcq/8);
  for(int n=0;n<N;n+=16,p+=32){uint16x8x2_t v=vld2q_u16((const uint16_t*)p);uint8x16_t bq=vreinterpretq_u8_u16(v.val[0]),bi=vreinterpretq_u8_u16(v.val[1]);
    vst1q_f16(I+n,vsubq_f16(vcvtq_n_f16_u16(vmovl_u8(vget_low_u8(bi)),3),oi));vst1q_f16(I+n+8,vsubq_f16(vcvtq_n_f16_u16(vmovl_high_u8(bi),3),oi));
    vst1q_f16(Q+n,vsubq_f16(vcvtq_n_f16_u16(vmovl_u8(vget_low_u8(bq)),3),oq));vst1q_f16(Q+n+8,vsubq_f16(vcvtq_n_f16_u16(vmovl_high_u8(bq),3),oq));}
  I[N]=I[N-1];Q[N]=Q[N-1];float16x8_t k=vdupq_n_f16(FS/(2*(float)M_PI));
  for(int n=0;n<N;n+=16){
    float16x8_t i0=vld1q_f16(I+n),q0=vld1q_f16(Q+n),i1=vld1q_f16(I+n+1),q1=vld1q_f16(Q+n+1),i2=vld1q_f16(I+n+8),q2=vld1q_f16(Q+n+8),i3=vld1q_f16(I+n+9),q3=vld1q_f16(Q+n+9);
    float16x8_t re=vmulq_f16(i1,i0),im=vmulq_f16(q1,i0),rf=vmulq_f16(i3,i2),jm=vmulq_f16(q3,i2);
    re=vfmaq_f16(re,q1,q0);im=vfmsq_f16(im,i1,q0);rf=vfmaq_f16(rf,q3,q2);jm=vfmsq_f16(jm,i3,q2);
    vst1q_f16(f+n,vmulq_f16(at2(im,re),k));vst1q_f16(f+n+8,vmulq_f16(at2(jm,rf),k));}
}
static inline float hs(float16x8_t v){v=vpaddq_f16(v,v);v=vpaddq_f16(v,v);v=vpaddq_f16(v,v);return vgetq_lane_f16(v,0);}
// four 40-tap filters at once: 4 independent chains per tap block
static inline float16x4_t dot4(const hf*f,const int*n,const int*k){
  const hf*a=f+n[0]-(LT/2-1),*b=f+n[1]-(LT/2-1),*c=f+n[2]-(LT/2-1),*d=f+n[3]-(LT/2-1),*A=lco[k[0]],*B=lco[k[1]],*C=lco[k[2]],*D=lco[k[3]];
  float16x8_t s0=vmulq_f16(vld1q_f16(a),vld1q_f16(A)),s1=vmulq_f16(vld1q_f16(b),vld1q_f16(B)),s2=vmulq_f16(vld1q_f16(c),vld1q_f16(C)),s3=vmulq_f16(vld1q_f16(d),vld1q_f16(D));
#define T(o) s0=vfmaq_f16(s0,vld1q_f16(a+o),vld1q_f16(A+o));s1=vfmaq_f16(s1,vld1q_f16(b+o),vld1q_f16(B+o));s2=vfmaq_f16(s2,vld1q_f16(c+o),vld1q_f16(C+o));s3=vfmaq_f16(s3,vld1q_f16(d+o),vld1q_f16(D+o));
  T(8) T(16) T(24) T(32)
#undef T
  s0=vpaddq_f16(s0,s1);s2=vpaddq_f16(s2,s3);s0=vpaddq_f16(s0,s2);return vpadd_f16(vget_low_f16(s0),vget_high_f16(s0));
}
static inline void dotc(const hf*a,const hf*b,float*x,float*y){
  float16x8_t c=vld1q_f16(cco),d=vld1q_f16(cco+8),s0=vmulq_f16(vld1q_f16(a),c),s1=vmulq_f16(vld1q_f16(a+8),d),t0=vmulq_f16(vld1q_f16(b),c),t1=vmulq_f16(vld1q_f16(b+8),d);
  for(int i=16;i<CT;i+=16){c=vld1q_f16(cco+i);d=vld1q_f16(cco+i+8);s0=vfmaq_f16(s0,vld1q_f16(a+i),c);s1=vfmaq_f16(s1,vld1q_f16(a+i+8),d);t0=vfmaq_f16(t0,vld1q_f16(b+i),c);t1=vfmaq_f16(t1,vld1q_f16(b+i+8),d);}
  *x=hs(vaddq_f16(s0,s1));*y=hs(vaddq_f16(t0,t1));
}
static inline float mean(const hf*f,int a,int b){float s=0;if(a<0)a=0;if(b>N-1)b=N-1;if(b<=a)return 0;for(int i=a;i<b;i++)s+=f[i];return s/(b-a);}
static inline uint8_t u8(float v){return v<0?0:v>255?255:(uint8_t)(v+.5f);}
// Line store + motion adaptive fill. Every captured piece of a line goes to the raw picture (8-pixel blocks, stamped
// with the line number). A few lines later the output rows are written: still blocks show the raw picture (both fields
// woven), moving blocks only what this field captured, with the other rows interpolated between captured lines.
#define NB (W/8)
static uint8_t RY[H][W] __attribute__((aligned(16))),RC[H][W] __attribute__((aligned(16))),sad[H][NB] __attribute__((aligned(16))),grd[H][NB] __attribute__((aligned(16)));
static int32_t stamp[H][NB];static unsigned hist[16][256];static float nlv[16];static float TL=1.35f,TH=1.9f;static double PAN;static int KG=32;static int deint=1;static long emitl=-1;static double movsum;static long movn;
static inline int rowof(long l){long r=(long)floor(l-V*.5);r=((r%525)+525)%525;if(r>=17&&r<259)return 2*(r-17);if(r>=280&&r<522)return 2*(r-280)+1;return -1;}
static inline uint16x8_t sum8(uint16x8_t a,uint16x8_t b,uint16x8_t c,uint16x8_t d){return vpaddq_u16(vpaddq_u16(a,b),vpaddq_u16(c,d));}
static uint8_t lum[H][NB];
static void commit(int row,long l,int i0,int i1,const uint8_t*ty,const uint8_t*tc){ // ty needs one readable pixel after the line
  int32x4_t vl=vdupq_n_s32((int32_t)l);
  for(int i=i0;i<i1;){
    if(i+8<=i1){const uint8_t*p=ty+8*i,*q=tc+8*i;uint8_t*P=RY[row]+8*i,*Q=RC[row]+8*i;uint16x8_t d[4],g[4],m[4];
      for(int k=0;k<4;k++){uint8x16_t y=vld1q_u8(p+16*k),c=vld1q_u8(q+16*k);d[k]=vpadalq_u8(vpaddlq_u8(vabdq_u8(y,vld1q_u8(P+16*k))),vabdq_u8(c,vld1q_u8(Q+16*k)));
        g[k]=vpaddlq_u8(vabdq_u8(y,vld1q_u8(p+16*k+1)));m[k]=vpaddlq_u8(y);vst1q_u8(P+16*k,y);vst1q_u8(Q+16*k,c);}
      vst1_u8(sad[row]+i,vqshrn_n_u16(sum8(d[0],d[1],d[2],d[3]),2));vst1_u8(grd[row]+i,vqshrn_n_u16(sum8(g[0],g[1],g[2],g[3]),2));vst1_u8(lum[row]+i,vshrn_n_u16(sum8(m[0],m[1],m[2],m[3]),3));
      vst1q_s32(stamp[row]+i,vl);vst1q_s32(stamp[row]+i+4,vl);i+=8;continue;}
    uint8x8_t y=vld1_u8(ty+8*i),c=vld1_u8(tc+8*i);unsigned d=vaddlv_u8(vabd_u8(y,vld1_u8(RY[row]+8*i)))+vaddlv_u8(vabd_u8(c,vld1_u8(RC[row]+8*i)));int g=vaddlv_u8(vabd_u8(y,vld1_u8(ty+8*i+1)));
    vst1_u8(RY[row]+8*i,y);vst1_u8(RC[row]+8*i,c);sad[row][i]=d>1020?255:d>>2;grd[row][i]=g>1020?255:g>>2;lum[row][i]=vaddlv_u8(y)>>3;stamp[row][i]=(int32_t)l;i++;}
}
static inline void mix(uint8_t*o,const uint8_t*raw,const uint8_t*u,const uint8_t*d,int wu,uint8x8_t al){ // o = raw + ((u*wu+d*(256-wu))/256 - raw)*al/255
  uint8x8_t a=vld1_u8(raw);uint16x8_t sp=vmull_u8(vld1_u8(u),vdup_n_u8(wu>255?255:wu));sp=vmlal_u8(sp,vld1_u8(d),vdup_n_u8(wu>255?0:255-wu));uint8x8_t s=vrshrn_n_u16(vsraq_n_u16(sp,sp,8),8);
  uint16x8_t m=vmlal_u8(vmull_u8(s,al),a,vmvn_u8(al));vst1_u8(o,vrshrn_n_u16(vsraq_n_u16(m,m,8),8));}
static void emit(long l){
  int R=rowof(l);if(R<0)return;int rw[7];for(int j=0;j<7;j++)rw[j]=rowof(l+j-3); // lines l-3..l+3 of this field, same parity
  for(int j=0;j<7;j++)if(rw[j]>=0&&(rw[j]&1)!=(R&1))rw[j]=-1;
  // difference to the previous picture, averaged over 3 lines x 3 blocks, this field and the other one separately
  static uint8_t zero[NB];const uint8_t*sr[6],*gr[3];for(int j=0;j<6;j++){int y=R-2+j;sr[j]=y>=0&&y<H?sad[y]:zero;}
  gr[0]=R>1?grd[R-2]:zero;gr[1]=grd[R];gr[2]=R+2<H?grd[R+2]:zero;
  uint16_t A[NB+8],O[NB+8],G[NB+8];uint16_t X[NB+8],GG[NB+8];
#define V3(D,p,q,r) for(int i=0;i<NB;i+=8){int n=i+8>NB?NB-8:i;vst1q_u16(D+1+n,vaddw_u8(vaddl_u8(vld1_u8((p)+n),vld1_u8((r)+n)),vld1_u8((q)+n)));vst1q_u16(D+1+n,vaddw_u8(vld1q_u16(D+1+n),vld1_u8((q)+n)));}D[0]=D[1];D[NB+1]=D[NB];
  V3(A,sr[0],sr[2],sr[4]) V3(O,sr[1],sr[3],sr[5]) V3(G,gr[0],gr[1],gr[2])
#define H3(D) vaddq_u16(vaddq_u16(vld1q_u16(D+n),vld1q_u16(D+n+2)),vshlq_n_u16(vld1q_u16(D+n+1),1))
  for(int i=0;i<NB;i+=8){int n=i+8>NB?NB-8:i;vst1q_u16(X+n,vmaxq_u16(H3(A),H3(O)));vst1q_u16(GG+n,H3(G));}
  uint8_t a[NB+2];static float K[16];static int LI[16],GI[16];int any=0;
  if(R<2)for(int b=0;b<16;b++){float n=nlv[b]<2?2:nlv[b];LI[b]=n*TL*16;K[b]=255/(n*(TH-TL))/16;GI[b]=nlv[b]*16;}
  for(int i=0;i<NB;i++){int x=X[i],b=lum[R][i]>>4;hist[b][x>>4]++;int e=x-LI[b];if(e<=0){a[i+1]=0;continue;}int ge=GG[i]-GI[b];if(ge>0)e-=ge*KG>>4;if(e<=0){a[i+1]=0;continue;}
    float f=e*K[b];a[i+1]=f>=255?255:(uint8_t)f;any=1;}
  a[0]=a[1];a[NB+1]=a[NB];
  static const uint8_t t0[8]={143,111,79,47,16,0,0,0},t2[8]={0,0,0,16,47,79,111,143};uint8x8_t w0=vld1_u8(t0),w2=vld1_u8(t2),w1=vsub_u8(vdup_n_u8(255),vadd_u8(w0,w2));
  int first=(R==1)?-1:0;
  for(int h=first;h<2;h++){int y=R+h;if(y<0||y>=H)continue;uint8_t*oy=Y(y),*oc=C(y);const uint8_t*ry=RY[y],*rc=RC[y];
    if(!any){memcpy(oy,ry,W);memcpy(oc,rc,W);continue;}
    for(int i=0;i<NB;i++){
      if(h==0&&stamp[R][i]==(int32_t)l){vst1_u8(oy+8*i,vld1_u8(ry+8*i));vst1_u8(oc+8*i,vld1_u8(rc+8*i));continue;}
      if(!(a[i]|a[i+1]|a[i+2])){vst1_u8(oy+8*i,vld1_u8(ry+8*i));vst1_u8(oc+8*i,vld1_u8(rc+8*i));continue;}
      int u=-1,d=-1; // nearest captured line above / below, index into rw (3 = line l)
      for(int j=h>0?3:2;j>=0;j--)if(rw[j]>=0&&stamp[rw[j]][i]==(int32_t)(l+j-3)){u=j;break;}
      for(int j=h<0?3:4;j<7;j++)if(rw[j]>=0&&stamp[rw[j]][i]==(int32_t)(l+j-3)){d=j;break;}
      if(u<0&&d<0){vst1_u8(oy+8*i,vld1_u8(ry+8*i));vst1_u8(oc+8*i,vld1_u8(rc+8*i));continue;}
      int wu;if(u<0){u=d;wu=256;}else if(d<0){d=u;wu=256;}else{int pu=y-rw[u],pd=rw[d]-y;wu=256*pd/(pu+pd);}
      uint16x8_t q=vmull_u8(w0,vdup_n_u8(a[i]));q=vmlal_u8(q,w1,vdup_n_u8(a[i+1]));q=vmlal_u8(q,w2,vdup_n_u8(a[i+2]));uint8x8_t al=vrshrn_n_u16(vsraq_n_u16(q,q,8),8);
      mix(oy+8*i,ry+8*i,RY[rw[u]]+8*i,RY[rw[d]]+8*i,wu,al);mix(oc+8*i,rc+8*i,RC[rw[u]]+8*i,RC[rw[d]]+8*i,wu,al);}}
  for(int i=0;i<NB;i++)movsum+=a[i+1];movn+=NB;
  if(R>=H-2){ // noise per brightness: lower quartile of the averaged differences
    static int fields;float w=fields++<60?.2f:.03f;for(int b=0;b<16;b++){unsigned n=0,c=0;for(int i=0;i<256;i++)n+=hist[b][i];if(n<200)continue;int i=0;for(;i<255;i++){c+=hist[b][i];if(c*4>=n)break;}
      float v=i+1;if(v>40)v=40;nlv[b]+=w*(v-nlv[b]);}memset(hist,0,sizeof hist);}
}
static void emitupto(long to){if(emitl<0||to-emitl>200||emitl>to+1)emitl=to;for(;emitl<=to;emitl++)emit(emitl);}
#include <pthread.h>
#include <semaphore.h>
static int outthr;static long emitto;static sem_t outsem;static double outcpu;static volatile int outstop;
static void*outrun(void*x){(void)x;cpu_set_t c;CPU_ZERO(&c);CPU_SET(3,&c);sched_setaffinity(0,sizeof c,&c);struct sched_param sp={.sched_priority=10};sched_setscheduler(0,SCHED_FIFO,&sp);
  int n=0;while(!outstop){if(sem_wait(&outsem))continue;while(!sem_trywait(&outsem));emitupto(__atomic_load_n(&emitto,__ATOMIC_ACQUIRE));if(++n%256==0)outcpu=now(CLOCK_THREAD_CPUTIME_ID);}return 0;}
static void capture(const uint8_t*p,double t0){
  static _Thread_local hf f[N+16] __attribute__((aligned(16))),mi[N+16] __attribute__((aligned(16))),mq[N+16] __attribute__((aligned(16)));static _Thread_local unsigned cc;
  static _Thread_local float dci=127.5f,dcq=127.5f;
  if(cc++%16==0){uint32_t a=0,b=0;for(int i=0;i<2*N;i+=32){uint16x8x2_t v=vld2q_u16((const uint16_t*)(p+i));b+=vaddlvq_u8(vreinterpretq_u8_u16(v.val[0]));a+=vaddlvq_u8(vreinterpretq_u8_u16(v.val[1]));}
   dci+=.03f*((float)a/N-dci);dcq+=.03f*((float)b/N-dcq);}
  fm(p,f,dci,dcq);
  // sync search on 4-sample averages
  hf d[N/4+8];for(int i=0;i<N;i+=32){float16x8_t a=vpaddq_f16(vld1q_f16(f+i),vld1q_f16(f+i+8)),b=vpaddq_f16(vld1q_f16(f+i+16),vld1q_f16(f+i+24));vst1q_f16(d+i/4,vmulq_n_f16(vpaddq_f16(a,b),.25f));}
  uint8_t lo[N/4+8];{float16x8_t t=vdupq_n_f16((tip+bl)*.5f);for(int i=0;i<N/4;i+=8)vst1_u8(lo+i,vmovn_u16(vcltq_f16(vld1q_f16(d+i),t)));}
  float th=(tip+bl)*.5f;int st=-1;double es=0;int en=0;
  for(int i=1;i<N/4-1;i++){
    if(lo[i]==lo[i-1])continue;
    if(lo[i])st=i;
    else if(st>0){float w=(i-st)*4/FS;int e=st;st=-1;
      if(w>4.0f&&w<5.4f){ // refine falling edge: 8-sample mean crossing
        int s=e*4-8;if(s<4)continue;float a=0;for(int k=-4;k<4;k++)a+=f[s+k];int n=s;float b=a;while(n<e*4+12){b=a+f[n+4]-f[n-4];if(b*.125f<th)break;a=b;n++;}
        double x=n+(a*.125f-th)/((a-b)*.125f+1e-6f),T=t0+x/FS;
        if(locked<200){ph=fmod(T,q);locked+=200;}
        double r=remainder(T-ph,q);if(locked<2000&&fabs(r)>2){if(--locked<200)locked=0;}
        if(fabs(r)<2){es+=r;en++;nsync++;if(locked<5000)locked++;int c=(int)x;float tp=mean(f,c+25,c+90),bk=mean(f,c+180,c+208);tip+=.01f*(tp-tip);if(c+208<N)bl+=.01f*(bk-bl);}
      }else if(w>20&&w<29&&locked>1000){long h=lrint((t0+e*4/FS-ph)/q*2);occ[((h%525)+525)%525]+=1;}
    }}
  double off=en?es/en:0; ph+=.02*off;
  if(locked<1000)return;
  static _Thread_local int cnt;if(++cnt%88==0){int b=-1;float m=0;for(int i=0;i<525;i++){float s=0;for(int k=0;k<6;k++)s+=occ[(i+k)%525];if(s>m+.01f){m=s;b=i;}}if(m>3){while(occ[b%525]<m*.05f)b++;V=b%525;}for(int i=0;i<525;i++)occ[i]*=.9f;}
  if(V<0)return;
  // chroma mix
  for(int n=0;n<N;n+=8){float16x8_t v=vld1q_f16(f+n);vst1q_f16(mi+n,vmulq_f16(v,vld1q_f16(cs+n)));vst1q_f16(mq+n,vmulq_f16(v,vld1q_f16(sn+n)));}
  double base=ph+off-t0; long l0=(long)floor(-base/q),l1=(long)floor((N/FS-base)/q);
  float bi=0,bq=0; for(long l=l0;l<=l1;l++){int a=(int)((l*q+base+5.9)*FS),b=a+32;if(a<0||b>=N)continue;float m=mean(f,a,b);for(int i=a;i<b;i++){bi+=(f[i]-m)*cs[i];bq-=(f[i]-m)*sn[i];}}
  float ba=sqrtf(bi*bi+bq*bq);float ur=0,ui=0;if(ba>1e-3f){ur=-bi/ba;ui=bq/ba;nburst++;}
  float sy=219.f/100.f*40.f/(bl-tip),oy=16-bl*sy, sc=40.f/(bl-tip)/100.f*.6f;
  const float step=(X1-X0)/W*FS,cstep=(X1-X0)/CW*FS;
  for(long l=l0;l<=l1;l++){
    int row=rowof(l);if(row<0)continue;static uint8_t ty[W+16] __attribute__((aligned(16))),tc[W+16] __attribute__((aligned(16)));
    double px=PAN?6*fabs(remainder(l/262.5*PAN,2)):0;float s=(float)((l*q+base+X0+px)*FS)-.5f;uint8_t*o=ty,*c=tc;
    int a=(int)ceilf((LT/2+13-s)/step),b=(int)floorf((N-9-LT/2-s)/step);if(a<0)a=0;if(b>W)b=W;
    int z=(int)((s+(a+.5f)*step)*65536)+1024,dz=(int)(step*65536);float32x4_t vy=vdupq_n_f32(sy),vo=vdupq_n_f32(oy+.5f);
    for(int x=a;x+4<=b;x+=4){int n[4],k[4];for(int j=0;j<4;j++,z+=dz){n[j]=z>>16;k[j]=(z>>11)&31;}
      int32x4_t r=vcvtq_s32_f32(vfmaq_f32(vo,vcvt_f32_f16(dot4(f,n,k)),vy));uint8x8_t e=vqmovun_s16(vcombine_s16(vqmovn_s32(r),vdup_n_s16(0)));vst1_lane_u32((uint32_t*)(o+x),vreinterpret_u32_u8(e),0);}
    int ya=a,yb=a+((b-a)&~3);
    a=(int)ceilf((CT/2+13-s)/cstep);b=(int)floorf((N-9-CT/2-s)/cstep);if(a<0)a=0;if(b>CW)b=CW;
    for(int x=a;x<b;x++){int n=(int)(s+(x+.5f)*cstep+.5f)-CT/2;float i,qq;dotc(mi+n,mq+n,&i,&qq);qq=-qq;
      float u=(i*ur-qq*ui)*sc/.493f,v=(i*ui+qq*ur)*sc/.877f;c[4*x]=c[4*x+2]=u8(128+256.5f*u);c[4*x+1]=c[4*x+3]=u8(128+182.f*v);}
    if(4*a>ya)ya=4*a;if(4*b<yb)yb=4*b;ya=(ya+7)/8;yb/=8;if(yb<=ya)continue;
    if(deint)commit(row,l,ya,yb,ty,tc);else{memcpy(Y(row)+8*ya,ty+8*ya,8*(yb-ya));memcpy(C(row)+8*ya,tc+8*ya,8*(yb-ya));}
  }
  if(deint){if(outthr){__atomic_store_n(&emitto,l1-4,__ATOMIC_RELEASE);sem_post(&outsem);}else emitupto(l1-4);}
}

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <poll.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
static volatile sig_atomic_t quit,snap;
static void on(int s){if(s==SIGUSR1)snap=1;else quit=1;}
#define DIE(...) do{fprintf(stderr,__VA_ARGS__);fprintf(stderr," (%s)\n",strerror(errno));return -1;}while(0)
static int dfd=-1;static uint32_t crtc,plane;
static uint8_t*dumb(int w,int h,int bpp,uint32_t*hd,uint32_t*pitch){
  struct drm_mode_create_dumb c={.width=w,.height=h,.bpp=bpp};if(ioctl(dfd,DRM_IOCTL_MODE_CREATE_DUMB,&c))return 0;
  struct drm_mode_map_dumb m={.handle=c.handle};if(ioctl(dfd,DRM_IOCTL_MODE_MAP_DUMB,&m))return 0;
  uint8_t*p=mmap(0,c.size,PROT_READ|PROT_WRITE,MAP_SHARED,dfd,m.offset);if(p==MAP_FAILED)return 0;*hd=c.handle;*pitch=c.pitch;return p;}
static void prop(uint32_t obj,uint32_t type,const char*n,uint64_t v){
  drmModeObjectProperties*o=drmModeObjectGetProperties(dfd,obj,type);if(!o)return;
  for(unsigned i=0;i<o->count_props;i++){drmModePropertyRes*p=drmModeGetProperty(dfd,o->props[i]);if(p&&!strcmp(p->name,n)&&drmModeObjectSetProperty(dfd,obj,type,p->prop_id,v))fprintf(stderr,"property %s failed\n",n);drmModeFreeProperty(p);}
  drmModeFreeObjectProperties(o);}
static uint64_t gprop(uint32_t obj,uint32_t type,const char*n){uint64_t r=~0ull;
  drmModeObjectProperties*o=drmModeObjectGetProperties(dfd,obj,type);if(!o)return r;
  for(unsigned i=0;i<o->count_props;i++){drmModePropertyRes*p=drmModeGetProperty(dfd,o->props[i]);if(p&&!strcmp(p->name,n))r=o->prop_values[i];drmModeFreeProperty(p);}
  drmModeFreeObjectProperties(o);return r;}
static int display(void){
  const char*cards[]={"/dev/dri/card0","/dev/dri/card1"};drmModeRes*R=0;
  for(int i=0;i<2&&!R;i++){dfd=open(cards[i],O_RDWR|O_CLOEXEC);if(dfd<0)continue;R=drmModeGetResources(dfd);if(R&&!R->count_connectors){drmModeFreeResources(R);R=0;}if(!R)close(dfd);}
  if(!R)DIE("no display device");
  if(drmSetMaster(dfd)&&errno!=EINVAL)DIE("display is in use");
  drmSetClientCap(dfd,DRM_CLIENT_CAP_UNIVERSAL_PLANES,1);
  drmModeConnector*c=0;for(int i=0;i<R->count_connectors;i++){c=drmModeGetConnector(dfd,R->connectors[i]);if(c&&c->connection==DRM_MODE_CONNECTED&&c->count_modes)break;drmModeFreeConnector(c);c=0;}
  if(!c)DIE("no screen connected");
  drmModeModeInfo m=c->modes[0];for(int i=0;i<c->count_modes;i++)if(c->modes[i].hdisplay==1920&&c->modes[i].vdisplay==1080&&c->modes[i].vrefresh==60&&!(c->modes[i].flags&DRM_MODE_FLAG_INTERLACE)){m=c->modes[i];break;}
  int ci=-1;for(int i=0;i<c->count_encoders&&ci<0;i++){drmModeEncoder*e=drmModeGetEncoder(dfd,c->encoders[i]);if(!e)continue;for(int k=0;k<R->count_crtcs;k++)if(e->possible_crtcs&(1u<<k)){ci=k;crtc=R->crtcs[k];break;}drmModeFreeEncoder(e);}
  if(ci<0)DIE("no crtc");
  uint32_t h,p,fb;uint8_t*b=dumb(m.hdisplay,m.vdisplay,32,&h,&p);if(!b)DIE("dumb");memset(b,0,(size_t)p*m.vdisplay);
  if(drmModeAddFB(dfd,m.hdisplay,m.vdisplay,24,32,p,h,&fb))DIE("addfb");
  if(drmModeSetCrtc(dfd,crtc,fb,0,0,&c->connector_id,1,&m))DIE("setcrtc");
  drmModePlaneRes*P=drmModeGetPlaneResources(dfd);for(unsigned i=0;i<P->count_planes;i++){drmModePlane*q=drmModeGetPlane(dfd,P->planes[i]);
    if(!(q->possible_crtcs&(1u<<ci))||gprop(q->plane_id,DRM_MODE_OBJECT_PLANE,"type")==1){drmModeFreePlane(q);continue;}
    int nv=0;for(unsigned k=0;k<q->count_formats;k++)nv|=q->formats[k]==DRM_FORMAT_NV16;if(nv&&!plane)plane=q->plane_id;drmModeFreePlane(q);}
  if(!plane)DIE("no NV16 plane");
  uint32_t vh,vp,vf;uint8_t*v=dumb(W,2*H,8,&vh,&vp);if(!v)DIE("video buffer");Y0=v;C0=v+vp*H;PI=vp;
  memset(Y0,16,(size_t)vp*H);memset(C0,128,(size_t)vp*H);
  uint32_t hs[4]={vh,vh},ps[4]={vp,vp},os[4]={0,vp*H};if(drmModeAddFB2(dfd,W,H,DRM_FORMAT_NV16,hs,ps,os,&vf,0))DIE("addfb2");
  int dh=m.vdisplay,dw=dh*4/3;prop(plane,DRM_MODE_OBJECT_PLANE,"zpos",6);
  if(drmModeSetPlane(dfd,plane,crtc,vf,0,(m.hdisplay-dw)/2,0,dw,dh,0,0,W<<16,H<<16))DIE("setplane");
  fprintf(stderr,"screen %dx%d@%d, plane %u, pitch %u\n",m.hdisplay,m.vdisplay,m.vrefresh,plane,vp);return 0;}
static int cmpf(const void*a,const void*b){float x=*(float*)a,y=*(float*)b;return (x>y)-(x<y);}
#define CYC 190.7879e-6
int main(int argc,char**argv){ // source [seconds]
  const char*src=argc>1?argv[1]:"/dev/aiciq";double lim=argc>2?atof(argv[2]):0;int file=strncmp(src,"/dev/",5)!=0;
  struct sigaction sa={.sa_handler=on};sigaction(SIGINT,&sa,0);sigaction(SIGTERM,&sa,0);sigaction(SIGUSR1,&sa,0);
  cpu_set_t cs_;CPU_ZERO(&cs_);CPU_SET(2,&cs_);sched_setaffinity(0,sizeof cs_,&cs_);struct sched_param sp={.sched_priority=10};if(sched_setscheduler(0,SCHED_FIFO,&sp))perror("rt");
  int fd=open(src,O_RDONLY|(file?0:O_RDWR));if(fd<0){perror(src);return 1;}
  if(getenv("NODRM")){static uint8_t by[H][W],bc[H][W];Y0=by[0];C0=bc[0];memset(by,16,sizeof by);memset(bc,128,sizeof bc);}else if(display())return 2;
  if(getenv("PAN"))PAN=atof(getenv("PAN"));if(getenv("KG"))KG=atoi(getenv("KG"));if(getenv("TL"))TL=atof(getenv("TL"));if(getenv("TH"))TH=atof(getenv("TH"));
  if(getenv("DEINT"))deint=atoi(getenv("DEINT"));memset(RC,128,sizeof RC);memset(RY,16,sizeof RY);memset(stamp,0xff,sizeof stamp);
  const char*rec=getenv("REC"),*dump=getenv("DUMP");long recn=rec?4000:0,reci=0;uint8_t*recb=rec?malloc(recn*PKT):0;if(recb)memset(recb,0,recn*PKT);FILE*fd_=dump?fopen(dump,"wb"):0;
  pthread_t ot;double oc0=0;if(deint&&!fd_){sem_init(&outsem,0,0);outthr=1;pthread_create(&ot,0,outrun,0);}
  init();carrier();static uint8_t pk[PKT] __attribute__((aligned(64)));
  double w0=now(CLOCK_MONOTONIC),rep=w0,cpu0=now(CLOCK_THREAD_CPUTIME_ID),off=1e18;long np=0,tot=0,gap=0,s0=0,b0=0,n=0;uint32_t last=0;int have=0;static float lat[2000];int nl=0;long nshot=0;
  while(!quit){
    if(!file){struct pollfd pf={fd,POLLIN,0};int r=poll(&pf,1,1000);if(r<=0){if(!r&&tot){fprintf(stderr,"stream stopped\n");break;}if(now(CLOCK_MONOTONIC)-w0>30){fprintf(stderr,"no data for 30 s\n");break;}continue;}}
    if(!tot&&!file){w0=rep=now(CLOCK_MONOTONIC);cpu0=now(CLOCK_THREAD_CPUTIME_ID);}
    ssize_t r=read(fd,pk,PKT);if(r!=PKT){if(file&&dump)break;if(file){lseek(fd,0,SEEK_SET);have=0;continue;}if(errno==EINTR||errno==EAGAIN)continue;perror("read");break;}
    if(recb&&reci<recn)memcpy(recb+PKT*reci++,pk,PKT);
    if(file&&!dump){double due=w0+(++n)*4*CYC,t=now(CLOCK_MONOTONIC);if(t<due)usleep((due-t)*1e6);}
    uint32_t K4=*(uint32_t*)(pk+23044+8);uint32_t K=K4-3;if(have&&K!=last+4)gap+=(int32_t)(K-last-4);last=K;have=1;double te=0;
    for(int j=0;j<4;j++){long k=(long)K+j;double t=floor((k*572+(k/175)*191)/3);te=t;capture(pk+4+j*2*N,t);}
    np++;tot++;double e=now(CLOCK_MONOTONIC),o=e-(te+128)*1e-6;if(o<off)off=o;off+=2e-9;if(nl<2000)lat[nl++]=(o-off)*1e3;
    if(fd_&&tot%22==21&&tot>3000&&tot<5200){for(int y=0;y<H;y++)fwrite(Y(y),1,W,fd_);for(int y=0;y<H;y++)fwrite(C(y),1,W,fd_);}
    if(snap){snap=0;char nm[64];snprintf(nm,64,"/tmp/snap%ld.yuv",nshot++);FILE*fo=fopen(nm,"wb");if(fo){for(int y=0;y<H;y++)fwrite(Y(y),1,W,fo);for(int y=0;y<H;y++)fwrite(C(y),1,W,fo);fclose(fo);}}
    if(e-rep>=2){double c=now(CLOCK_THREAD_CPUTIME_ID);qsort(lat,nl,4,cmpf);
      fprintf(stderr,"%5.1fs pkt/s %.0f lost captures %ld | cpu %.0f+%.0f%% | behind best ms: median %.2f p99 %.2f max %.2f | moving %.0f%% noise %.0f | lock %d V %d line %.4f syncs/s %.0f bursts/s %.0f levels %.2f %.2f\n",e-w0,np/(e-rep),gap,100*(c-cpu0)/(e-rep),100*(outcpu-oc0)/(e-rep),lat[nl/2],lat[nl*99/100],lat[nl-1],movn?100*movsum/movn/255:0,nlv[4],locked,V,q,(nsync-s0)/(e-rep),(nburst-b0)/(e-rep),tip,bl);
      oc0=outcpu;s0=nsync;b0=nburst;cpu0=c;rep=e;np=0;nl=0;movsum=0;movn=0;}
    if(lim&&e-w0>lim)break;}
  if(outthr){outstop=1;sem_post(&outsem);pthread_join(ot,0);}
  if(!file&&write(fd,"stop",4)!=4)perror("stop");close(fd);if(recb){FILE*fo=fopen(rec,"wb");if(fo){fwrite(recb,PKT,reci,fo);fclose(fo);}}if(fd_)fclose(fd_);fprintf(stderr,"end: %ld packets, %ld captures lost\n",tot,gap);return 0;}
