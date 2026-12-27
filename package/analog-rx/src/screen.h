// HDMI output: one NV16 buffer on a plane, written while it is shown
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
