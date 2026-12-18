// SPDX-License-Identifier: MIT
// Native Metal API frontend over the bridge (bridge/NativeMetalObjects.h): the metal2vulkan runtime on Turnip, on the Adreno 740 through
// NativeAdreno. Same shape as the offline frontend: the device is a dynamically allocated subclass of the target's own _MTLDevice that
// only adds this file's implementations; every other object is an own class answering the Metal protocol methods it implements.
// Every result comes from the runtime and the GPU: a refused call returns nil/NO with the runtime's reason, an encoder call the runtime
// refuses fails its command buffer (status Error, handlers run) instead of being dropped. A selector this frontend does not implement is
// reported through the missing-selector hook before the usual exception, so a hardware run names the gap.
// Shared events work within this process (no cross-process handle yet). Not yet implemented here: heaps, argument buffers, indirect commands, drawables/presentation.
#import <Foundation/Foundation.h>
#include <stdlib.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <objc/runtime.h>
#import <objc/message.h>   // NegroniMetal (flame/0009): objc_msgSend for the MSL front end's private library accessors
#include <algorithm>
#include <atomic>
#include <mutex>
#include <pthread.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <sys/mman.h>
#include <CommonCrypto/CommonDigest.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <mach/mach.h>
#include "bridge/NativeMetalObjects.h"
#include "NativeBridgeMetalFrontend.h"
#include <sys/sysctl.h>
#include "negroni_msl.h"   // NegroniMetal (flame/0011): Apple's MSL front end in this process (userland/metal/plugin)
#ifndef NMTL_DIR
#define NMTL_DIR "/var/db/negronimetal"   /* NegroniMetal: the plugin's gate directory (the host test sets its own) */
#endif

extern "C" void sys_dcache_flush(void *start, size_t length);

static NmbDevice *gDevice;
static id gDeviceObject;
static uint64_t gRegistryID;
static NSString *gName;
static void (*gMissing)(const char *, const char *);

// What this device has been asked and refused, for the plugin's status line (native_bridge_metal_status): commits, render/compute pipelines made,
// refusals, and the last two refusals' texts. Counters only; nothing here changes a result.
static std::atomic<uint64_t> gCommits,gCommitFailures,gPipelines,gProblems,gCompleted;
// laurel (flame/0020): the Metal objects alive now, native_bridge_metal_objects: a client whose memory grows names them in its memory lines
// (mediaserverd, 2026-11-01: 15 MiB -> 2.6 GB in 4 s, killed by the kernel, no count in the log). Bytes of a heap's buffers lie in the heap's.
static std::atomic<int64_t> gLiveTextures,gLiveSurfaceTextures,gLiveBuffers,gLiveBufferBytes,gLiveHeaps,gLiveHeapBytes,gLiveCommandBuffers,gLivePipelines,gInFlightBuffers;
static std::atomic<bool> gPipelinesStopped;
// What the render server actually asks of the GPU (int-141: 59 commits in 200 s, and a desktop that behaves like CPU compositing): render passes,
// draws, the pixels of their first colour attachment, compute dispatches, blits and the largest pass (pixels).
static std::atomic<uint64_t> gPasses,gDraws,gPassPixels,gDispatches,gBlits,gBiggestPass,gFullScreenPasses;
// Where the time goes on the CPU side of the bridge: pipeline, library and function creation (count, total and slowest, in microseconds), and the
// last commits with what each held and how long the GPU took (commit to completion).
static uint64_t nowUs() {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000;}
struct Timed {std::atomic<uint64_t> count{0},total{0},slowest{0};
 void add(uint64_t began){const uint64_t took=nowUs()-began;count++;total+=took;uint64_t seen=slowest.load();while(took>seen && !slowest.compare_exchange_weak(seen,took)){}}};
static Timed gTimePipeline,gTimeLibrary,gTimeFunction,gTimeEncodeToCommit;
static Timed gTimeWaitScheduled,gTimeWaitCompleted;
static Timed gTimeResourceWait;
static std::atomic<uint64_t> gResourceChecks,gResourceSkipped;
// NegroniMetal (flame/0006): no-copy buffers whose deallocator ran while command buffers were in flight, and of those the ones a
// runtime command buffer still used (its pages may be unmapped under the GPU work); m2v's host-import invalidations (m2v/0002).
static std::atomic<uint64_t> gNoCopyDeallocInFlight,gNoCopyDeallocUsed;
extern "C" uint64_t m2v_negroni_host_invalidate_stat(uint32_t which);
static Timed gTimeSurfaceFlush;
static std::atomic<uint64_t> gSurfaceFlushBytes,gSurfaceFlushDuplicates;
struct EncodedWork {uint32_t passes,draws,dispatches,blits;uint64_t pixels;};
struct CommitRecord {uint64_t committedUs=0,callbackUs=0,ageUs=0;int64_t scheduledUs=-1;uint32_t index=0;EncodedWork work={};};
static CommitRecord gCommitRing[32];
static std::mutex gCommitLock;
static std::mutex gProblemLock;
static char gLastProblems[2][200];
static void noteProblem(NSString *what) {
 gProblems++;
 std::lock_guard<std::mutex> lock(gProblemLock);
 memcpy(gLastProblems[1],gLastProblems[0],sizeof gLastProblems[0]);
 strlcpy(gLastProblems[0],what.UTF8String?:"?",sizeof gLastProblems[0]);
}
extern "C" void sm2_logs(const char *);
#define NBLOG(...) do{NSString *nbText=[NSString stringWithFormat:__VA_ARGS__];sm2_logs(nbText.UTF8String);noteProblem(nbText);}while(0)
// HD3 (background diagnosis): selective logs of large texture creation/upload and the Hello background/fade/text draws.
static std::atomic<int> gH3TexNew{0},gH3Replace{0};
static bool h3IsBgName(NSString *n) {
 if(!n)return false;
 const char *s=n.UTF8String;
 return strstr(s,"background")||strstr(s,"Background")||strstr(s,"fadeFragment")||strstr(s,"textFragment")||strstr(s,"textVertex");
}
// per-tag counters: kind 0 pipe, 1 draw, 2 tex bind, 3 bytes/buffer bind; tag class 0 background, 1 fade, 2 text/other (capped low)
static bool h3TagLog(NSString *tag,int kind,int cap) {
 static std::atomic<int> c[4][3];
 int k=[tag rangeOfString:@"background"].location!=NSNotFound?0:([tag rangeOfString:@"fadeFragment"].location!=NSNotFound?1:2);
 if(k==2 && cap>14)cap=14;
 return c[kind][k]++ < cap;
}
static NSString *h3ObjDesc(id o) {
 if(!o)return @"nil";
 if([(NSObject *)o respondsToSelector:@selector(debugDescription)]) {
  @try { NSString *d=[(NSObject *)o debugDescription]; if(d)return d; } @catch(id e) {}
 }
 return NSStringFromClass([(id)o class]);
}
// HD4: swizzle the SetupAssistantSupportUI wallpaper fetchers in SpringBoard to see which fetcher runs and why it fails.
static void (*h3_wp_fetch)(id,SEL);
static void h3_wp_fetch_hook(id s,SEL c){ NBLOG(@"HD4 WP fetchWallpapers"); if(h3_wp_fetch)h3_wp_fetch(s,c); }
static void (*h3_wp_user)(id,SEL,id);
static void h3_wp_user_hook(id s,SEL c,id f){ NBLOG(@"HD4 WP _fetchWallpaperUsingFetcher %@",NSStringFromClass([(id)f class])); if(h3_wp_user)h3_wp_user(s,c,f); }
static void (*h3_wp_fail)(id,SEL,id,id);
static void h3_wp_fail_hook(id s,SEL c,id f,id err){
 NSString *e=nil; if([(NSObject *)err respondsToSelector:@selector(localizedDescription)])e=[(NSError *)err localizedDescription];
 NBLOG(@"HD4 WP failedToLoad fetcher=%@ err=%@ desc=%@",NSStringFromClass([(id)f class]),e?e:@"nil",h3ObjDesc(err));
 if(h3_wp_fail)h3_wp_fail(s,c,f,err);
}
static void (*h3_wp_img)(id,SEL,id,id);
static void h3_wp_img_hook(id s,SEL c,id f,id img){
 NBLOG(@"HD4 WP didFinishWithImage fetcher=%@ img=%@",NSStringFromClass([(id)f class]),h3ObjDesc(img));
 if(h3_wp_img)h3_wp_img(s,c,f,img);
}
static void (*h3_wp_tex)(id,SEL,id,id);
static void h3_wp_tex_hook(id s,SEL c,id f,id t){
 NSMutableString *m=[NSMutableString stringWithFormat:@"HD4 WP didFinishWithTexture fetcher=%@ tex=%@",NSStringFromClass([(id)f class]),NSStringFromClass([(id)t class])];
 if(t && [(NSObject *)t respondsToSelector:@selector(width)])[m appendFormat:@" %lux%lu fmt=%lu",(unsigned long)[(id<MTLTexture>)t width],(unsigned long)[(id<MTLTexture>)t height],(unsigned long)[(id<MTLTexture>)t pixelFormat]];
 NBLOG(@"%@",m);
 if(h3_wp_tex)h3_wp_tex(s,c,f,t);
}
static id (*h3_wp_initvar)(id,SEL,long,id);
static id h3_wp_initvar_hook(id s,SEL c,long v,id d){
 NBLOG(@"HD4 WP _initWithVariant=%ld delegate=%@",v,NSStringFromClass([(id)d class]));
 return h3_wp_initvar?h3_wp_initvar(s,c,v,d):nil;
}
static id (*h3_wp_makesr)(id,SEL);
static id h3_wp_makesr_hook(id s,SEL c){ NBLOG(@"HD4 WP _makeSnapshotRequestFetcher"); return h3_wp_makesr?h3_wp_makesr(s,c):nil; }
static id (*h3_wp_makews)(id,SEL);
static id h3_wp_makews_hook(id s,SEL c){ NBLOG(@"HD4 WP _makeWorkspaceSnapshotFetcher"); return h3_wp_makews?h3_wp_makews(s,c):nil; }
static void (*h3_ws_fetch)(id,SEL);
static void h3_ws_fetch_hook(id s,SEL c){ NBLOG(@"HD4 WS fetch"); if(h3_ws_fetch)h3_ws_fetch(s,c); }
static void (*h3_ws_snap)(id,SEL,id);
static void h3_ws_snap_hook(id s,SEL c,id ws){ NBLOG(@"HD4 WS snapshotFromWorkSpace ws=%@",h3ObjDesc(ws)); if(h3_ws_snap)h3_ws_snap(s,c,ws); }
static void (*h3_ws_tex)(id,SEL,id,long);
static void h3_ws_tex_hook(id s,SEL c,id snap,long o){
 NSMutableString *m=[NSMutableString stringWithFormat:@"HD4 WS textureFromSceneSnapshot snap=%@ orient=%ld",snap?NSStringFromClass([(id)snap class]):@"nil",o];
 if(snap && [(NSObject *)snap respondsToSelector:NSSelectorFromString(@"IOSurface")]){
  SEL isel=NSSelectorFromString(@"IOSurface");
  IOSurfaceRef sf=((IOSurfaceRef(*)(id,SEL))[(NSObject *)snap methodForSelector:isel])(snap,isel);
  if(sf)[m appendFormat:@" surf=%ux%u fmt=0x%x",IOSurfaceGetWidth(sf),IOSurfaceGetHeight(sf),IOSurfaceGetPixelFormat(sf)]; else [m appendString:@" surf=nil"];
 }
 NBLOG(@"%@",m);
 if(h3_ws_tex)h3_ws_tex(s,c,snap,o);
}
static void (*h3_ws_active)(id,SEL,id);
static void h3_ws_active_hook(id s,SEL c,id cfg){ NBLOG(@"HD4 WS activeConfigurationDidUpdate cfg=%@",h3ObjDesc(cfg)); if(h3_ws_active)h3_ws_active(s,c,cfg); }
static void (*h3_ws_add)(id,SEL,id,id);
static void h3_ws_add_hook(id s,SEL c,id w,id i){ NBLOG(@"HD4 WS posterWorkspace didAddInstance ws=%@ inst=%@",NSStringFromClass([(id)w class]),h3ObjDesc(i)); if(h3_ws_add)h3_ws_add(s,c,w,i); }
static void (*h3_ws_upd)(id,SEL,id,id);
static void h3_ws_upd_hook(id s,SEL c,id w,id i){ NBLOG(@"HD4 WS posterWorkspace didUpdateInstance ws=%@ inst=%@",NSStringFromClass([(id)w class]),h3ObjDesc(i)); if(h3_ws_upd)h3_ws_upd(s,c,w,i); }
static void (*h3_ps_fetch)(id,SEL);
static void h3_ps_fetch_hook(id s,SEL c){ NBLOG(@"HD4 PS fetch"); if(h3_ps_fetch)h3_ps_fetch(s,c); }
static void (*h3_ps_img)(id,SEL,id);
static void h3_ps_img_hook(id s,SEL c,id snap){ NBLOG(@"HD4 PS _imageFromSnapshot snap=%@",h3ObjDesc(snap)); if(h3_ps_img)h3_ps_img(s,c,snap); }
static NSString *h3Trunc(NSString *s,NSUInteger max) {
 if(!s)return @"nil";
 if(s.length<=max)return s;
 return [[s substringToIndex:max] stringByAppendingString:@"..."];
}
// HD6: PosterBoardServices wallpaper observer diagnostics (PRSWallpaper* in SpringBoard).
static void *(*h3_lso_set)(id,SEL,id);
static void *h3_lso_set_hook(id s,SEL c,id h){
 static int n; if(n++<10)NBLOG(@"HD6 LSO setHandler %@",h?@"block":@"nil");
 return h3_lso_set?h3_lso_set(s,c,h):0;
}
static void *(*h3_lso_locs)(id,SEL,NSUInteger);
static void *h3_lso_locs_hook(id s,SEL c,NSUInteger m){
 static int n; if(n++<10)NBLOG(@"HD6 LSO setLocations 0x%llx",(unsigned long long)m);
 return h3_lso_locs?h3_lso_locs(s,c,m):0;
}
static void h21_raw(const char *);
static void *(*h3_wo_act)(id,SEL,id);
static void *h3_wo_act_hook(id s,SEL c,id cfg){
 static int n; int k=n++; if(k<10){ if(k<4)h21_raw("wo_act enter"); NBLOG(@"HD6 WO activate cfg=%@",h3Trunc(h3ObjDesc(cfg),160)); }
 void *r=h3_wo_act?h3_wo_act(s,c,cfg):0;
 if(k<10)h21_raw(k<4?"wo_act ret":"wo_act ret2");
 return r;
}
static void *(*h3_wo_inval)(id,SEL);
static void *h3_wo_inval_hook(id s,SEL c){
 static int n;
 if(n++<10){
  void *bt[20]; int k=backtrace(bt,20);
  NBLOG(@"HD8 WO invalidate bt n=%d",k);
  for(int i=1;i<k && i<12;i++){
   uintptr_t ip=(uintptr_t)bt[i]&0xFFFFFFFFFULL; Dl_info di;
   if(dladdr((void *)ip,&di)&&di.dli_fname){ const char *b=strrchr(di.dli_fname,'/'); NBLOG(@"HD8 bt%d %s+0x%lx",i,b?b+1:di.dli_fname,(unsigned long)(ip-(uintptr_t)di.dli_fbase)); }
   else NBLOG(@"HD8 bt%d 0x%lx",i,(unsigned long)ip);
  }
 }
 return h3_wo_inval?h3_wo_inval(s,c):0;
}
static void *(*h3_ws_inval)(id,SEL);
static void *h3_ws_inval_hook(id s,SEL c){
 static int n; if(n++<10)NBLOG(@"HD8 WS invalidate");
 return h3_ws_inval?h3_ws_inval(s,c):0;
}
static void *(*h3_ws_invobs)(id,SEL);
static void *h3_ws_invobs_hook(id s,SEL c){
 static int n; if(n++<10)NBLOG(@"HD8 WS _invalidateWorkspaceObservation");
 return h3_ws_invobs?h3_ws_invobs(s,c):0;
}
static void *(*h3_wo_init)(id,SEL);
static void *h3_wo_init_hook(id s,SEL c){
 static int n; if(n++<10)NBLOG(@"HD6 WO notifyInitialUpdatesComplete");
 return h3_wo_init?h3_wo_init(s,c):0;
}
static void *(*h3_wo_wall)(id,SEL,id);
static void *h3_wo_wall_hook(id s,SEL c,id u){
 static int n; if(n++<20)NBLOG(@"HD6 WO notifyWallpaperUpdates %@",h3Trunc(h3ObjDesc(u),180));
 return h3_wo_wall?h3_wo_wall(s,c,u):0;
}
static void *(*h3_wo_role)(id,SEL,id);
static void *h3_wo_role_hook(id s,SEL c,id u){
 static int n; if(n++<20)NBLOG(@"HD6 WO notifyRoleActivePosterUpdates %@",h3Trunc(h3ObjDesc(u),180));
 return h3_wo_role?h3_wo_role(s,c,u):0;
}
static void *(*h3_wo_coll)(id,SEL,id);
static void *h3_wo_coll_hook(id s,SEL c,id u){
 static int n; if(n++<20)NBLOG(@"HD6 WO notifyRolePosterCollectionUpdates %@",h3Trunc(h3ObjDesc(u),180));
 return h3_wo_coll?h3_wo_coll(s,c,u):0;
}
static void *(*h3_wo_snap)(id,SEL,id);
static void *h3_wo_snap_hook(id s,SEL c,id u){
 static int n; if(n++<20)NBLOG(@"HD6 WO notifySnapshotUpdates %@",h3Trunc(h3ObjDesc(u),180));
 return h3_wo_snap?h3_wo_snap(s,c,u):0;
}
// HD7: BSServiceConnection endpoint/connection diagnostics.
static void h3_hook_class(Class cls,const char *name,IMP imp,IMP *orig) {
 if(!cls)return;
 Method m=class_getClassMethod(cls,sel_registerName(name));
 if(!m || *orig)return;
 *orig=method_getImplementation(m);
 method_setImplementation(m,imp);
}
static void *(*h3_bs_endpoint)(id,SEL,id,id,id);
static void *h3_bs_endpoint_hook(id self,SEL c,id mach,id svc,id inst){
 void *r=h3_bs_endpoint?h3_bs_endpoint(self,c,mach,svc,inst):0;
 static int n; if(n++<20)NBLOG(@"HD7 BS endpoint mach=%@ svc=%@ inst=%@ -> %@",h3ObjDesc(mach),h3ObjDesc(svc),h3ObjDesc(inst),r?NSStringFromClass([(__bridge id)r class]):@"nil");
 return r;
}
static NSString *h3EpDesc(id ep){
 if(!ep)return @"nil";
 NSString *svc=nil,*inst=nil;
 @try {
  if([ep respondsToSelector:sel_registerName("service")]) svc=((id(*)(id,SEL))objc_msgSend)(ep,sel_registerName("service"));
  if([ep respondsToSelector:sel_registerName("instance")]) inst=((id(*)(id,SEL))objc_msgSend)(ep,sel_registerName("instance"));
 } @catch(id e){}
 return [NSString stringWithFormat:@"%@ svc=%@ inst=%@ desc=%@",NSStringFromClass([ep class]),svc?h3Trunc(h3ObjDesc(svc),60):@"nil",inst?h3Trunc(h3ObjDesc(inst),60):@"nil",h3Trunc(h3ObjDesc(ep),220)];
}
static void *(*h3_bs_conn)(id,SEL,id,id);
static void *h3_bs_conn_hook(id self,SEL c,id ep,id builder){
 void *r=h3_bs_conn?h3_bs_conn(self,c,ep,builder):0;
 static int n; if(n++<20)NBLOG(@"HD7 BS connection ep=%@ -> %@",h3EpDesc(ep),r?NSStringFromClass([(__bridge id)r class]):@"nil");
 return r;
}
// HD9: SASCaptureSessionTextureDataSource / SASFigCaptureSession capture-path diagnostics.
typedef uint32_t (*h3_cvfmt_fn)(void *);
typedef size_t (*h3_cvsize_fn)(void *);
static uint32_t h3CvFmt(void *pb){ static h3_cvfmt_fn f; if(!f)f=(h3_cvfmt_fn)dlsym(RTLD_DEFAULT,"CVPixelBufferGetPixelFormatType"); return (f&&pb)?f(pb):0; }
static size_t h3CvSize(void *pb,int w){ static h3_cvsize_fn fw, fh; if(!fw){fw=(h3_cvsize_fn)dlsym(RTLD_DEFAULT,"CVPixelBufferGetWidth"); fh=(h3_cvsize_fn)dlsym(RTLD_DEFAULT,"CVPixelBufferGetHeight");} return pb?(w?(fw?fw(pb):0):(fh?fh(pb):0)):0; }
static NSString *h3TexDesc(id t){
 if(!t)return @"nil";
 if([(NSObject *)t respondsToSelector:@selector(width)])return [NSString stringWithFormat:@"%@ %lux%lu fmt=%lu",NSStringFromClass([(id)t class]),(unsigned long)[(id<MTLTexture>)t width],(unsigned long)[(id<MTLTexture>)t height],(unsigned long)[(id<MTLTexture>)t pixelFormat]];
 return h3ObjDesc(t);
}
// HD12: PBUIPosterViewController / PaperBoardUI poster configuration and rendering diagnostics.
static void *(*h3_pvc_assoc)(id,SEL);
static void *h3_pvc_assoc_hook(id s,SEL c){ void *r=h3_pvc_assoc?h3_pvc_assoc(s,c):0; static int n; if(n++<10)NBLOG(@"HD12 PVC associatedConfiguration cls=%@ -> %@",NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),150):@"nil"); return r; }
static void *(*h3_pvc_active)(id,SEL);
static void *h3_pvc_active_hook(id s,SEL c){ void *r=h3_pvc_active?h3_pvc_active(s,c):0; static int n; if(n++<10)NBLOG(@"HD12 PVC activeConfiguration cls=%@ -> %@",NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),150):@"nil"); return r; }
static void *(*h3_pvc_update)(id,SEL,id,void *);
static void *h3_pvc_update_hook(id s,SEL c,id upd,void *errp){
 void *r=h3_pvc_update?h3_pvc_update(s,c,upd,errp):0;
 static int n; if(n++<12){ id e=(errp && *(void **)errp)?(__bridge id)(*(void **)errp):nil; NBLOG(@"HD12 PVC updateCurrentPoster cls=%@ ret=%ld err=%@",NSStringFromClass([(id)s class]),(long)(intptr_t)r,e?h3Trunc(h3ObjDesc(e),160):@"nil"); }
 return r;
}
static void *(*h3_pvc_activate)(id,SEL,id);
static void *h3_pvc_activate_hook(id s,SEL c,id b){ static int n; if(n++<10)NBLOG(@"HD12 PVC activateWithCompletion %@",b?@"block":@"nil"); return h3_pvc_activate?h3_pvc_activate(s,c,b):0; }
static void *(*h3_pvc_avg)(id,SEL,long);
static void *h3_pvc_avg_hook(id s,SEL c,long v){ void *r=h3_pvc_avg?h3_pvc_avg(s,c,v):0; static int n; if(n++<10)NBLOG(@"HD12 PVC averageColorForVariant cls=%@ %ld -> %@",NSStringFromClass([(id)s class]),v,r?h3Trunc(h3ObjDesc((__bridge id)r),120):@"nil"); return r; }
static void *(*h3_pvc_img)(id,SEL,long,long,id);
static void *h3_pvc_img_hook(id s,SEL c,long st,long v,id tc){ void *r=h3_pvc_img?h3_pvc_img(s,c,st,v,tc):0; static int n; if(n++<10)NBLOG(@"HD12 PVC imageForWallpaperStyle %ld variant %ld -> %@",st,v,r?h3Trunc(h3ObjDesc((__bridge id)r),120):@"nil"); return r; }
static void *(*h3_pvc_fallback)(id,SEL);
static void *h3_pvc_fallback_hook(id s,SEL c){ static int n; if(n++<10)NBLOG(@"HD12 PVC _updateFallbackView"); return h3_pvc_fallback?h3_pvc_fallback(s,c):0; }
static void *(*h3_pvc_imgview)(id,SEL);
static void *h3_pvc_imgview_hook(id s,SEL c){ void *r=h3_pvc_imgview?h3_pvc_imgview(s,c):0; static int n; if(n++<10){ Class wmx=objc_getClass("PBUIWallpaperConfigurationManager"); id wmgr=nil; @try{ wmgr=[(NSObject *)s valueForKey:@"wallpaperConfigurationManager"]; }@catch(id e){} NBLOG(@"HD12 PVC newImageProviderView cls=%@ -> %@ wmcls=%d wmgr=%@",NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),160):@"nil",wmx!=nil,wmgr?h3Trunc(h3ObjDesc(wmgr),140):@"nil"); } return r; }
static void *(*h3_pvc_scenes)(id,SEL,unsigned long long,id);
static void *h3_pvc_scenes_hook(id s,SEL c,unsigned long long reasons,id completion){ static int n; if(n++<10)NBLOG(@"HD12 PVC _updatePosterScenesForReasons 0x%llx completion=%@",reasons,completion?@"block":@"nil"); return h3_pvc_scenes?h3_pvc_scenes(s,c,reasons,completion):0; }
static void *(*h3_pvc_connect)(id,SEL,id,id);
static void *h3_pvc_connect_hook(id s,SEL c,id sc,id client){ static int n; if(n++<10)NBLOG(@"HD12 PVC scene:clientDidConnect %@",h3Trunc(h3ObjDesc(client),120)); return h3_pvc_connect?h3_pvc_connect(s,c,sc,client):0; }
// HD13: configuration plumbing on PBUIPoster* controllers (separate orig per class method).
static void *(*h3_pwr_setcfg)(id,SEL,id,id);
static void *h3_pwr_setcfg_hook(id s,SEL c,id cfg,id anim){ static int n; if(n++<12)NBLOG(@"HD13 PWR setConfiguration %@ anim=%@",cfg?h3Trunc(h3ObjDesc(cfg),220):@"nil",anim?h3ObjDesc(anim):@"nil"); return h3_pwr_setcfg?h3_pwr_setcfg(s,c,cfg,anim):0; }
static void *(*h3_pwr_setassoc)(id,SEL,id,id);
static void *h3_pwr_setassoc_hook(id s,SEL c,id cfg,id anim){ static int n; if(n++<12)NBLOG(@"HD13 PWR setAssociatedPosterConfiguration %@ anim=%@",cfg?h3Trunc(h3ObjDesc(cfg),220):@"nil",anim?h3ObjDesc(anim):@"nil"); return h3_pwr_setassoc?h3_pwr_setassoc(s,c,cfg,anim):0; }
static void *(*h3_pwr_wallcfg)(id,SEL,id,unsigned long long);
static void *h3_pwr_wallcfg_hook(id s,SEL c,id mgr,unsigned long long variants){ static int n; if(n++<12)NBLOG(@"HD13 PWR wallpaperConfigurationManager didChange variants=0x%llx mgr=%@",variants,h3Trunc(h3ObjDesc(mgr),160)); return h3_pwr_wallcfg?h3_pwr_wallcfg(s,c,mgr,variants):0; }
static void *(*h3_pvc_updcfg)(id,SEL,id);
static void *h3_pvc_updcfg_hook(id s,SEL c,id cfg){ static int n; if(n++<12)NBLOG(@"HD13 PVC updateConfiguration %@",cfg?h3Trunc(h3ObjDesc(cfg),220):@"nil"); return h3_pvc_updcfg?h3_pvc_updcfg(s,c,cfg):0; }
static void *(*h3_pvc_updassoc)(id,SEL,id);
static void *h3_pvc_updassoc_hook(id s,SEL c,id cfg){ static int n; if(n++<12)NBLOG(@"HD13 PVC updateAssociatedPosterConfiguration %@",cfg?h3Trunc(h3ObjDesc(cfg),220):@"nil"); return h3_pvc_updassoc?h3_pvc_updassoc(s,c,cfg):0; }
static void *(*h3_pvw_updcfg)(id,SEL,id,id);
static void *h3_pvw_updcfg_hook(id s,SEL c,id cfg,id anim){ static int n; if(n++<12)NBLOG(@"HD13 PVW updateConfiguration %@ anim=%@",cfg?h3Trunc(h3ObjDesc(cfg),220):@"nil",anim?h3ObjDesc(anim):@"nil"); return h3_pvw_updcfg?h3_pvw_updcfg(s,c,cfg,anim):0; }
static void *(*h3_pvw_updassoc)(id,SEL,id,id);
static void *h3_pvw_updassoc_hook(id s,SEL c,id cfg,id anim){ static int n; if(n++<12)NBLOG(@"HD13 PVW updateAssociatedPosterConfiguration %@ anim=%@",cfg?h3Trunc(h3ObjDesc(cfg),220):@"nil",anim?h3ObjDesc(anim):@"nil"); return h3_pvw_updassoc?h3_pvw_updassoc(s,c,cfg,anim):0; }
static void *(*h3_pvv_lockcfg)(id,SEL);
static void *h3_pvv_lockcfg_hook(id s,SEL c){ void *r=h3_pvv_lockcfg?h3_pvv_lockcfg(s,c):0; static int n; if(n++<12)NBLOG(@"HD13 PVV lockScreenConfiguration -> %@",r?h3Trunc(h3ObjDesc((__bridge id)r),200):@"nil"); return r; }
static void *(*h3_pvh_homecfg)(id,SEL);
static void *h3_pvh_homecfg_hook(id s,SEL c){ void *r=h3_pvh_homecfg?h3_pvh_homecfg(s,c):0; static int n; if(n++<12)NBLOG(@"HD13 PVH homeScreenConfiguration -> %@",r?h3Trunc(h3ObjDesc((__bridge id)r),200):@"nil"); return r; }
// HD14: WallpaperKit/PBUIWallpaperConfigurationManager state and class names.
static void *(*h3_wm_cfgvar)(id,SEL,long);
static void *h3_wm_cfgvar_hook(id s,SEL c,long v){ void *r=h3_wm_cfgvar?h3_wm_cfgvar(s,c,v):0; static int n; if(n++<12)NBLOG(@"HD14 WM cfgForVariant %ld cls=%@ -> %@",v,NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),300):@"nil"); return r; }
static void *(*h3_wm_cfgvar2)(id,SEL,long,unsigned long long);
static void *h3_wm_cfgvar2_hook(id s,SEL c,long v,unsigned long long types){ void *r=h3_wm_cfgvar2?h3_wm_cfgvar2(s,c,v,types):0; static int n; if(n++<12)NBLOG(@"HD16 WM cfgForVariantTypes %ld types=0x%llx cls=%@ -> %@",v,types,NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),320):@"nil"); return r; }
static void *(*h3_wm_cfgvar3)(id,SEL,long,unsigned long long,long);
static void *h3_wm_cfgvar3_hook(id s,SEL c,long v,unsigned long long types,long mode){ void *r=h3_wm_cfgvar3?h3_wm_cfgvar3(s,c,v,types,mode):0; static int n; if(n++<12)NBLOG(@"HD16 WM cfgForVariantTypesMode %ld types=0x%llx mode=%ld cls=%@ -> %@",v,types,mode,NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),320):@"nil"); return r; }
static void *(*h3_pvw_cfgvar3)(id,SEL,long,unsigned long long,long);
static void *h3_pvw_cfgvar3_hook(id s,SEL c,long v,unsigned long long types,long mode){ void *r=h3_pvw_cfgvar3?h3_pvw_cfgvar3(s,c,v,types,mode):0; static int n; if(n++<12)NBLOG(@"HD16 PVW cfgForVariantTypesMode %ld types=0x%llx mode=%ld -> %@",v,types,mode,r?h3Trunc(h3ObjDesc((__bridge id)r),320):@"nil"); return r; }
static void *(*h3_wm_restore)(id,SEL,BOOL);
static void *h3_wm_restore_hook(id s,SEL c,BOOL notify){ static int n; if(n++<10)NBLOG(@"HD14 WM restoreDefaultWallpaperForAllVariantsAndNotify %d cls=%@",notify?1:0,NSStringFromClass([(id)s class])); return h3_wm_restore?h3_wm_restore(s,c,notify):0; }
static void *(*h3_wm_setdef)(id,SEL,id,unsigned long long,long,id);
static void *h3_wm_setdef_hook(id s,SEL c,id cfg,unsigned long long variants,long mode,id name){ static int n; if(n++<10)NBLOG(@"HD14 WM setWallpaperConfigurationFromDefault cfg=%@ variants=0x%llx mode=%ld name=%@",cfg?h3Trunc(h3ObjDesc(cfg),180):@"nil",variants,mode,h3ObjDesc(name)); return h3_wm_setdef?h3_wm_setdef(s,c,cfg,variants,mode,name):0; }
static void *(*h3_pwr_setwcm)(id,SEL,id);
static void *h3_pwr_setwcm_hook(id s,SEL c,id m){ static int n; if(n++<10)NBLOG(@"HD14 PWR setWallpaperConfigurationManager cls=%@ mgr=%@",NSStringFromClass([(id)s class]),m?h3Trunc(h3ObjDesc(m),180):@"nil"); return h3_pwr_setwcm?h3_pwr_setwcm(s,c,m):0; }
static void *gH20Pwr;
static void *(*h3_pwr_getwcm)(id,SEL);
static void *(*h3_pwr_getwcm2)(id,SEL);
static void *h3_pwr_getwcm_hook(id s,SEL c){
 if(s)gH20Pwr=(__bridge void *)s;
 void *r=h3_pwr_getwcm?h3_pwr_getwcm(s,c):0;
 static int n;
 if(n++<10){
  NBLOG(@"HD14 PWR wallpaperConfigurationManager cls=%@ -> %@",NSStringFromClass([(id)s class]),r?h3Trunc(h3ObjDesc((__bridge id)r),520):@"nil");
  if(r){
   Class wmc=objc_getClass("PBUIWallpaperConfigurationManager");
   if(wmc && [(__bridge id)r isKindOfClass:wmc]){
    for(long v=0;v<2;v++){
     @try {
      id cfg=((id(*)(id,SEL,long))objc_msgSend)((__bridge id)r, sel_registerName("wallpaperConfigurationForVariant:"), v);
      NBLOG(@"HD17 WM query variant=%ld -> %@",v,cfg?h3Trunc(h3ObjDesc(cfg),360):@"nil");
      id cfg2=((id(*)(id,SEL,long,unsigned long long))objc_msgSend)((__bridge id)r, sel_registerName("wallpaperConfigurationForVariant:includingValuesForTypes:"), v, ~0ULL);
      NBLOG(@"HD17 WM query2 variant=%ld -> %@",v,cfg2?h3Trunc(h3ObjDesc(cfg2),360):@"nil");
     } @catch(id e) { NBLOG(@"HD17 query variant %ld exception %@",v,h3Trunc(h3ObjDesc(e),160)); }
    }
   }
   static bool wkLogged=false;
   if(!wkLogged){
    wkLogged=true;
    @try {
    Class wk=objc_getClass("WKDefaultWallpaperManager");
    Class bridgeCls=objc_getClass("PBFWallpaperKitBridge");
    id bridge=bridgeCls?((id(*)(id,SEL))objc_msgSend)((id)bridgeCls, sel_registerName("defaultBridge")):nil;
    NBLOG(@"HD18 WK cls=%d bridge=%@",wk!=nil,bridge?h3Trunc(h3ObjDesc(bridge),200):@"nil");
    if(wk){
     id dm=((id(*)(id,SEL))objc_msgSend)((id)wk, sel_registerName("defaultWallpaperManager"));
     NBLOG(@"HD18 WK dm=%@",dm?h3Trunc(h3ObjDesc(dm),300):@"nil");
     if(dm){
      SEL sPT=sel_registerName("deviceProductType"); SEL sLSC=sel_registerName("deviceLogicalScreenClass");
      SEL sB=sel_registerName("defaultWallpaperBundle"); SEL sLU=sel_registerName("_defaultWallpaperLookup");
      id pt=[dm respondsToSelector:sPT]?((id(*)(id,SEL))objc_msgSend)(dm,sPT):nil;
      long lsc=[dm respondsToSelector:sLSC]?((long(*)(id,SEL))objc_msgSend)(dm,sLSC):-1;
      id bundle=[dm respondsToSelector:sB]?((id(*)(id,SEL))objc_msgSend)(dm,sB):nil;
      id lookup=[dm respondsToSelector:sLU]?((id(*)(id,SEL))objc_msgSend)(dm,sLU):nil;
      NBLOG(@"HD18 WK pt=%@ lsc=%ld bundle=%@ lookup=%@",pt?h3Trunc(h3ObjDesc(pt),80):@"nil",lsc,bundle?h3Trunc(h3ObjDesc(bundle),360):@"nil",lookup?h3Trunc(h3ObjDesc(lookup),520):@"nil");
     }
    }
    } @catch(id e) { NBLOG(@"HD18 WK exception %@",h3Trunc(h3ObjDesc(e),200)); }
   }
  }
 }
 return r;
}
static void *(*h3_wm_init)(id,SEL);
static void *h3_wm_init_hook(id s,SEL c){ void *r=h3_wm_init?h3_wm_init(s,c):0; static int n; if(n++<5)NBLOG(@"HD14 WM init cls=%@ -> %@",NSStringFromClass([(id)s class]),r?@"ok":@"nil"); return r; }
static NSString *h3TexPix(id t);
static void *(*h3_cap_settex)(id,SEL,id);
static void *h3_cap_settex_hook(id s,SEL c,id t){ static int n; if(n++<8)NBLOG(@"HD9 CAP setCurrentTexture %@ %@",h3TexDesc(t),h3TexPix(t)); return h3_cap_settex?h3_cap_settex(s,c,t):0; }
static void *(*h3_cap_bookend)(id,SEL);
static void *h3_cap_bookend_hook(id s,SEL c){ static int n; void *r=h3_cap_bookend?h3_cap_bookend(s,c):0; int k=n++; if(k<4 || (k%20)==0)NBLOG(@"HD10 CAP bookendTexture #%d -> %@ %@",k,h3TexDesc((__bridge id)r),h3TexPix((__bridge id)r)); return r; }
static void *(*h3_layer_opaque)(id,SEL,BOOL);
static void *h3_layer_opaque_hook(id s,SEL c,BOOL o){
 NSString *cn=NSStringFromClass([(id)s class]);
 if([cn rangeOfString:@"HelloMetalLayer"].location!=NSNotFound || [cn rangeOfString:@"Bookend"].location!=NSNotFound){ static int n; if(n++<20){ uint8_t en=0; if([cn rangeOfString:@"HelloMetalLayer"].location!=NSNotFound)en=*((const uint8_t *)(__bridge void *)s+0xb0); NBLOG(@"HD10 layer setOpaque %@=%d en=%u",cn,o?1:0,(unsigned)en); } }
 return h3_layer_opaque?h3_layer_opaque(s,c,o):0;
}
static void *(*h3_cap_onready)(id,SEL,id);
static void *h3_cap_onready_hook(id s,SEL c,id b){ static int n; if(n++<20)NBLOG(@"HD9 CAP setOnReadyBlock %@",b?@"block":@"nil"); return h3_cap_onready?h3_cap_onready(s,c,b):0; }
static void *(*h3_cap_init)(id,SEL);
static void *h3_cap_init_hook(id s,SEL c){ static int n; void *r=h3_cap_init?h3_cap_init(s,c):0; if(n++<10)NBLOG(@"HD9 CAP init"); return r; }
static void *(*h3_cap_recv)(id,SEL,id,id);
static void *h3_cap_recv_hook(id s,SEL c,id cs,id sb){ static int n; if(n++<20)NBLOG(@"HD9 CAP receivedSampleBuffer sb=%@",h3ObjDesc(sb)); return h3_cap_recv?h3_cap_recv(s,c,cs,sb):0; }
static void *(*h3_cap_disp)(id,SEL,id);
static void *h3_cap_disp_hook(id s,SEL c,id sb){ static int n; if(n++<20)NBLOG(@"HD9 CAP displaySampleBuffer enter sb=%@",h3ObjDesc(sb)); void *r=h3_cap_disp?h3_cap_disp(s,c,sb):0; if(n<20)NBLOG(@"HD9 CAP displaySampleBuffer done"); return r; }
static void *(*h3_cap_inval)(id,SEL);
static void *h3_cap_inval_hook(id s,SEL c){ static int n; if(n++<10)NBLOG(@"HD9 CAP invalidate"); return h3_cap_inval?h3_cap_inval(s,c):0; }
static void *(*h3_fig_recv)(id,SEL,id,id,unsigned long long);
static void *h3_fig_recv_hook(id s,SEL c,id ctrl,id sb,unsigned long long flags){
 static int n; if(n++<20)NBLOG(@"HD9 FIG didReceiveSampleBuffer sb=%p fmt=0x%x %zux%zu flags=0x%llx",sb,h3CvFmt((__bridge void *)sb),h3CvSize((__bridge void *)sb,1),h3CvSize((__bridge void *)sb,0),flags);
 return h3_fig_recv?h3_fig_recv(s,c,ctrl,sb,flags):0;
}
static void *(*h3_fig_capview)(id,SEL,id,void *);
static void *h3_fig_capview_hook(id s,SEL c,id v,void *err){ static int n; if(n++<10)NBLOG(@"HD9 FIG captureView %@",h3ObjDesc(v)); return h3_fig_capview?h3_fig_capview(s,c,v,err):0; }
static void *(*h3_fig_caplayer)(id,SEL,id,void *);
static void *h3_fig_caplayer_hook(id s,SEL c,id l,void *err){ static int n; if(n++<10)NBLOG(@"HD9 FIG captureLayer %@",h3ObjDesc(l)); return h3_fig_caplayer?h3_fig_caplayer(s,c,l,err):0; }
static void h3_hook(Class cls,const char *name,IMP imp,IMP *orig) {
 if(!cls)return;
 Method m=class_getInstanceMethod(cls,sel_registerName(name));
 if(!m || *orig)return;
 *orig=method_getImplementation(m);
 method_setImplementation(m,imp);
}
static bool h3_swizzle_done(void);
static void h3_try_swizzle(void) {
 static std::mutex lock; std::lock_guard<std::mutex> g(lock);
 static bool done=false;
 Class wp=objc_getClass("SASBookendWallpaperProvider");
 Class ws=objc_getClass("SASWallpaperWorkspaceSnapshotFetcher");
 Class ps=objc_getClass("SASWallpaperPosterSnapshotRequestFetcher");
 if(!wp||!ws||!ps)goto pbs;
 if(done)goto pbs;
 done=true;
 h3_hook(wp,"fetchWallpapers",(IMP)h3_wp_fetch_hook,(IMP *)&h3_wp_fetch);
 h3_hook(wp,"_fetchWallpaperUsingFetcher:",(IMP)h3_wp_user_hook,(IMP *)&h3_wp_user);
 h3_hook(wp,"wallpaperFetcher:failedToLoadWithError:",(IMP)h3_wp_fail_hook,(IMP *)&h3_wp_fail);
 h3_hook(wp,"wallpaperFetcher:didFinishWithImage:",(IMP)h3_wp_img_hook,(IMP *)&h3_wp_img);
 h3_hook(wp,"wallpaperFetcher:didFinishWithTexture:",(IMP)h3_wp_tex_hook,(IMP *)&h3_wp_tex);
 h3_hook(wp,"_initWithVariant:delegate:",(IMP)h3_wp_initvar_hook,(IMP *)&h3_wp_initvar);
 h3_hook(wp,"_makeSnapshotRequestFetcher",(IMP)h3_wp_makesr_hook,(IMP *)&h3_wp_makesr);
 h3_hook(wp,"_makeWorkspaceSnapshotFetcher",(IMP)h3_wp_makews_hook,(IMP *)&h3_wp_makews);
 h3_hook(ws,"fetch",(IMP)h3_ws_fetch_hook,(IMP *)&h3_ws_fetch);
 h3_hook(ws,"snapshotFromWorkSpace:",(IMP)h3_ws_snap_hook,(IMP *)&h3_ws_snap);
 h3_hook(ws,"textureFromSceneSnapshot:orientation:",(IMP)h3_ws_tex_hook,(IMP *)&h3_ws_tex);
 h3_hook(ws,"activeConfigurationDidUpdate:",(IMP)h3_ws_active_hook,(IMP *)&h3_ws_active);
 h3_hook(ws,"posterWorkspace:didAddInstance:",(IMP)h3_ws_add_hook,(IMP *)&h3_ws_add);
 h3_hook(ws,"posterWorkspace:didUpdateInstance:",(IMP)h3_ws_upd_hook,(IMP *)&h3_ws_upd);
 h3_hook(ws,"invalidate",(IMP)h3_ws_inval_hook,(IMP *)&h3_ws_inval);
 h3_hook(ws,"_invalidateWorkspaceObservation",(IMP)h3_ws_invobs_hook,(IMP *)&h3_ws_invobs);
 h3_hook(ps,"fetch",(IMP)h3_ps_fetch_hook,(IMP *)&h3_ps_fetch);
 h3_hook(ps,"_imageFromSnapshot:",(IMP)h3_ps_img_hook,(IMP *)&h3_ps_img);
pbs:;
 static bool pbs_done=false; if(pbs_done)return;
 static bool pbs_logged=false;
 Class lso=objc_getClass("PRSWallpaperLocationStateObserver");
 Class wo=objc_getClass("PRSWallpaperObserver");
 if(!lso&&!wo)return;
 h3_hook(lso,"setHandler:",(IMP)h3_lso_set_hook,(IMP *)&h3_lso_set);
 h3_hook(lso,"setLocations:",(IMP)h3_lso_locs_hook,(IMP *)&h3_lso_locs);
 h3_hook(wo,"activateWithConfiguration:",(IMP)h3_wo_act_hook,(IMP *)&h3_wo_act);
 h3_hook(wo,"invalidate",(IMP)h3_wo_inval_hook,(IMP *)&h3_wo_inval);
 h3_hook(wo,"notifyInitialUpdatesComplete",(IMP)h3_wo_init_hook,(IMP *)&h3_wo_init);
 h3_hook(wo,"notifyWallpaperUpdates:",(IMP)h3_wo_wall_hook,(IMP *)&h3_wo_wall);
 h3_hook(wo,"notifyRoleActivePosterUpdates:",(IMP)h3_wo_role_hook,(IMP *)&h3_wo_role);
 h3_hook(wo,"notifyRolePosterCollectionUpdates:",(IMP)h3_wo_coll_hook,(IMP *)&h3_wo_coll);
 h3_hook(wo,"notifySnapshotUpdates:",(IMP)h3_wo_snap_hook,(IMP *)&h3_wo_snap);
 Class bse=objc_getClass("BSServiceConnectionEndpoint");
 Class bs=objc_getClass("BSServiceConnection");
 if(bse){
  h3_hook_class(bse,"endpointForMachName:service:instance:",(IMP)h3_bs_endpoint_hook,(IMP *)&h3_bs_endpoint);
 }
 if(bs){
  h3_hook_class(bs,"connectionWithEndpoint:clientContextBuilder:",(IMP)h3_bs_conn_hook,(IMP *)&h3_bs_conn);
 }
 Class cap=objc_getClass("SASCaptureSessionTextureDataSource");
 Class fig=objc_getClass("SASFigCaptureSession");
 if(cap){
  h3_hook(cap,"setCurrentTexture:",(IMP)h3_cap_settex_hook,(IMP *)&h3_cap_settex);
  h3_hook(cap,"bookendTexture",(IMP)h3_cap_bookend_hook,(IMP *)&h3_cap_bookend);
  h3_hook(cap,"setOnReadyBlock:",(IMP)h3_cap_onready_hook,(IMP *)&h3_cap_onready);
  h3_hook(cap,"init",(IMP)h3_cap_init_hook,(IMP *)&h3_cap_init);
  h3_hook(cap,"captureSession:receivedSampleBuffer:",(IMP)h3_cap_recv_hook,(IMP *)&h3_cap_recv);
  h3_hook(cap,"onTextureQueue_displaySampleBuffer:",(IMP)h3_cap_disp_hook,(IMP *)&h3_cap_disp);
  h3_hook(cap,"invalidate",(IMP)h3_cap_inval_hook,(IMP *)&h3_cap_inval);
 }
 if(fig){
  h3_hook(fig,"screenCaptureController:didReceiveSampleBuffer:transformFlags:",(IMP)h3_fig_recv_hook,(IMP *)&h3_fig_recv);
  h3_hook(fig,"captureView:error:",(IMP)h3_fig_capview_hook,(IMP *)&h3_fig_capview);
  h3_hook(fig,"captureLayer:error:",(IMP)h3_fig_caplayer_hook,(IMP *)&h3_fig_caplayer);
 }
 Class layer=objc_getClass("CALayer");
 if(layer)h3_hook(layer,"setOpaque:",(IMP)h3_layer_opaque_hook,(IMP *)&h3_layer_opaque);
 Class pvc=objc_getClass("PBUIPosterViewController");
 Class pwr=objc_getClass("PBUIPosterWallpaperRemoteViewController");
 Class pvw=objc_getClass("PBUIPosterWallpaperViewController");
 Class pvv=objc_getClass("PBUIPosterVariantViewController");
 Class pvh=objc_getClass("PBUIPosterHomeViewController");
 h3_hook(pwr,"setConfiguration:withAnimationSettings:",(IMP)h3_pwr_setcfg_hook,(IMP *)&h3_pwr_setcfg);
 h3_hook(pwr,"setAssociatedPosterConfiguration:withAnimationSettings:",(IMP)h3_pwr_setassoc_hook,(IMP *)&h3_pwr_setassoc);
 h3_hook(pwr,"wallpaperConfigurationManager:didChangeWallpaperConfigurationForVariants:",(IMP)h3_pwr_wallcfg_hook,(IMP *)&h3_pwr_wallcfg);
 h3_hook(pvc,"updateConfiguration:",(IMP)h3_pvc_updcfg_hook,(IMP *)&h3_pvc_updcfg);
 h3_hook(pvc,"updateAssociatedPosterConfiguration:",(IMP)h3_pvc_updassoc_hook,(IMP *)&h3_pvc_updassoc);
 h3_hook(pvw,"updateConfiguration:withAnimationSettings:",(IMP)h3_pvw_updcfg_hook,(IMP *)&h3_pvw_updcfg);
 h3_hook(pvw,"updateAssociatedPosterConfiguration:withAnimationSettings:",(IMP)h3_pvw_updassoc_hook,(IMP *)&h3_pvw_updassoc);
 h3_hook(pvv,"lockScreenConfiguration",(IMP)h3_pvv_lockcfg_hook,(IMP *)&h3_pvv_lockcfg);
 h3_hook(pvh,"homeScreenConfiguration",(IMP)h3_pvh_homecfg_hook,(IMP *)&h3_pvh_homecfg);
 h3_hook(pwr,"setWallpaperConfigurationManager:",(IMP)h3_pwr_setwcm_hook,(IMP *)&h3_pwr_setwcm);
 h3_hook(pwr,"wallpaperConfigurationManager",(IMP)h3_pwr_getwcm_hook,(IMP *)&h3_pwr_getwcm);
 Class wm=objc_getClass("PBUIWallpaperConfigurationManager");
 h3_hook(wm,"wallpaperConfigurationForVariant:",(IMP)h3_wm_cfgvar_hook,(IMP *)&h3_wm_cfgvar);
 h3_hook(wm,"wallpaperConfigurationForVariant:includingValuesForTypes:",(IMP)h3_wm_cfgvar2_hook,(IMP *)&h3_wm_cfgvar2);
 h3_hook(wm,"wallpaperConfigurationForVariant:includingValuesForTypes:wallpaperMode:",(IMP)h3_wm_cfgvar3_hook,(IMP *)&h3_wm_cfgvar3);
 h3_hook(pvw,"wallpaperConfigurationForVariant:includingValuesForTypes:wallpaperMode:",(IMP)h3_pvw_cfgvar3_hook,(IMP *)&h3_pvw_cfgvar3);
 h3_hook(wm,"restoreDefaultWallpaperForAllVariantsAndNotify:",(IMP)h3_wm_restore_hook,(IMP *)&h3_wm_restore);
 h3_hook(wm,"setWallpaperConfigurationFromDefaultWallpaperConfiguration:forVariants:wallpaperMode:name:",(IMP)h3_wm_setdef_hook,(IMP *)&h3_wm_setdef);
 Class targets[2]={pvc,pwr};
 for(int ti=0;ti<2;ti++){
  Class tc=targets[ti]; if(!tc)continue;
  h3_hook(tc,"associatedConfiguration",(IMP)h3_pvc_assoc_hook,(IMP *)&h3_pvc_assoc);
  h3_hook(tc,"activeConfiguration",(IMP)h3_pvc_active_hook,(IMP *)&h3_pvc_active);
  h3_hook(tc,"updateCurrentPosterWithUpdates:error:",(IMP)h3_pvc_update_hook,(IMP *)&h3_pvc_update);
  h3_hook(tc,"activateWithCompletion:",(IMP)h3_pvc_activate_hook,(IMP *)&h3_pvc_activate);
  h3_hook(tc,"averageColorForVariant:",(IMP)h3_pvc_avg_hook,(IMP *)&h3_pvc_avg);
  h3_hook(tc,"imageForWallpaperStyle:variant:traitCollection:",(IMP)h3_pvc_img_hook,(IMP *)&h3_pvc_img);
  h3_hook(tc,"_updateFallbackView",(IMP)h3_pvc_fallback_hook,(IMP *)&h3_pvc_fallback);
  h3_hook(tc,"newImageProviderView",(IMP)h3_pvc_imgview_hook,(IMP *)&h3_pvc_imgview);
  h3_hook(tc,"_updatePosterScenesForReasons:completion:",(IMP)h3_pvc_scenes_hook,(IMP *)&h3_pvc_scenes);
  h3_hook(tc,"scene:clientDidConnect:",(IMP)h3_pvc_connect_hook,(IMP *)&h3_pvc_connect);
 }
 if(!pbs_logged && (lso||wo||wp||pwr)){
  pbs_logged=true;
  NBLOG(@"HD15 SWZ classes wp=%d pwr=%d pvc=%d pvw=%d pvv=%d pvh=%d wm=%d cap=%d fig=%d lso=%d wo=%d bs=%d",
   wp!=nil,pwr!=nil,pvc!=nil,pvw!=nil,pvv!=nil,pvh!=nil,wm!=nil,cap!=nil,fig!=nil,lso!=nil,wo!=nil,bs!=nil);
 }
 pbs_done = (lso&&wo&&pwr&&pvc&&wm&&cap&&fig&&layer&&bs&&h3_pwr_setcfg&&h3_wm_cfgvar&&h3_cap_bookend&&h3_fig_recv&&h3_lso_set);
}
static bool h3_swizzle_done(void) {
 Class wp=objc_getClass("SASBookendWallpaperProvider"), wo=objc_getClass("PRSWallpaperObserver");
 return wp&&wo&&h3_lso_set&&h3_wo_act&&h3_pwr_setcfg&&h3_wm_cfgvar&&h3_cap_bookend&&h3_fig_recv&&h3_cap_recv;
}
static void h21_prs_query(void);
static void *h3_watch(void *arg) {
 (void)arg;
 for(int i=0;i<600;i++){ h3_try_swizzle(); if(h3_swizzle_done())break; usleep(100000); }
 const char *prog=getprogname();
 NBLOG(@"H23 watch done proc=%s pid=%d",prog?prog:"?",getpid());
 if(prog && strstr(prog,"SpringBoard")){ sleep(45); h21_prs_query(); }
 return NULL;
}
static void *h20_probe_thread(void *);

static void h20_listdir(NSString *path) {
 NSError *err=nil;
 NSArray *a=[[NSFileManager defaultManager] contentsOfDirectoryAtPath:path error:&err];
 if(!a){ NBLOG(@"H20 dir %@ ERR %@",path,err?err.localizedDescription:@"nil"); return; }
 NBLOG(@"H20 dir %@ n=%lu",path,(unsigned long)a.count);
 int i=0;
 for(NSString *n in a) {
  if(i++>=30){ NBLOG(@"H20 dir ... truncated"); break; }
  NSDictionary *at=[[NSFileManager defaultManager] attributesOfItemAtPath:[path stringByAppendingPathComponent:n] error:nil];
  NBLOG(@"H20 entry %@ type=%@ size=%@",n,at[NSFileType]?:@"?",at[NSFileSize]?:@"?");
 }
}
static void h20_dump_plist(NSString *path) {
 NSDictionary *d=[NSDictionary dictionaryWithContentsOfFile:path];
 if(!d){ NBLOG(@"H20 plist %@ missing",path); return; }
 NBLOG(@"H20 plist %@ keys=%lu",path,(unsigned long)d.count);
 int i=0;
 for(id k in d) {
  if(i++>=25){ NBLOG(@"H20 plist ... truncated"); break; }
  id v=d[k];
  NBLOG(@"H20   %@ = %@",k,h3Trunc([v isKindOfClass:[NSString class]]?v:[v description],150));
 }
}
static void *h20_probe_thread(void *arg) {
 (void)arg;
 sleep(75);
 NBLOG(@"H20 probe start");
 h20_listdir(@"/private/var/mobile/Library");
 h20_listdir(@"/private/var/mobile/Library/PosterBoard");
 h20_listdir(@"/private/var/mobile/Library/PosterBoard/DataStore");
 h20_listdir(@"/private/var/mobile/Library/PosterBoard/DataStore/Posters");
 h20_listdir(@"/private/var/mobile/Library/PosterBoard/DataStore/Collections");
 h20_listdir(@"/private/var/mobile/Library/SpringBoard");
 h20_listdir(@"/private/var/mobile/Library/Preferences");
 h20_dump_plist(@"/private/var/mobile/Library/Preferences/com.apple.PosterBoard.plist");
 h20_dump_plist(@"/private/var/mobile/Library/Preferences/com.apple.PaperBoard.plist");
 h20_dump_plist(@"/private/var/mobile/Library/Preferences/com.apple.springboard.plist");
 void *pb=dlopen("/System/Library/PrivateFrameworks/PosterBoard.framework/PosterBoard",RTLD_NOW|RTLD_GLOBAL);
 NBLOG(@"H20 dlopen PosterBoard %p err=%s",pb,dlerror()?:"(null)");
 Class br=objc_getClass("PBFWallpaperKitBridge");
 NBLOG(@"H20 bridge cls=%p",br);
 if(br) {
  @try {
   SEL sd=sel_registerName("defaultBridge");
   id b=[(id)br respondsToSelector:sd]?((id(*)(id,SEL))objc_msgSend)((id)br,sd):nil;
   NBLOG(@"H20 bridge defaultBridge=%p",b);
   if(b) {
    SEL s1=sel_registerName("shouldInstallHeroPosterAsDefaultLockScreenWallpaper");
    SEL s2=sel_registerName("shouldInstallCollectionsPosterAsDefaultLockScreenWallpaper");
    SEL s3=sel_registerName("dataMigratorDeterminedLegacyWallpaperMigrationRequired");
    if([b respondsToSelector:s1]) NBLOG(@"H20 bridge shouldInstallHero=%d",((BOOL(*)(id,SEL))objc_msgSend)(b,s1));
    if([b respondsToSelector:s2]) NBLOG(@"H20 bridge shouldInstallCollections=%d",((BOOL(*)(id,SEL))objc_msgSend)(b,s2));
    if([b respondsToSelector:s3]) NBLOG(@"H20 bridge migratorRequired=%d",((BOOL(*)(id,SEL))objc_msgSend)(b,s3));
   }
  } @catch(id e) { NBLOG(@"H20 bridge EXC %@",h3Trunc(h3ObjDesc(e),160)); }
 }
 void *pw=gH20Pwr;
 NBLOG(@"H20 pwr inst=%p",pw);
 if(pw) {
  @try {
   id pwr=(__bridge id)pw;
   unsigned int ivc=0; Ivar *ivs=class_copyIvarList([pwr class],&ivc);
   NSMutableString *names=[NSMutableString string];
   for(unsigned i=0;i<ivc && i<24;i++) [names appendFormat:@"%s ",ivar_getName(ivs[i])];
   if(ivs) free(ivs);
   NBLOG(@"H20 pwr ivars %@",names);
  } @catch(id e) { NBLOG(@"H20 pwr EXC %@",h3Trunc(h3ObjDesc(e),160)); }
 }
 NBLOG(@"H20 probe done");
 return NULL;
}
static void h21_raw(const char *s) {
 char b[1280];
 int n=snprintf(b,sizeof b,"NMTL[%d %s]: H25R %s\n",getpid(),getprogname()?getprogname():"?",s);
 if(n>0){ static int fd=-2; if(fd==-2)fd=open("/private/var/db/zeusprobe/h25.log",O_WRONLY|O_APPEND|O_CREAT,0666); if(fd>=0)write(fd,b,(size_t)n); }
}
static void h21_reset_log(void) {
 int fd=open("/private/var/db/zeusprobe/h25.log",O_WRONLY|O_TRUNC|O_CREAT,0666);
 if(fd>=0)close(fd);
 h21_raw("LOG RESET at H21 start (h25.log truncated)");
}
static void h21_raw_obj(const char *tag,id o) {
 char b[1100];
 if(!o){ snprintf(b,sizeof b,"%s=nil",tag); h21_raw(b); return; }
 const char *s=nil;
 @try { s=[[o description] UTF8String]; } @catch(id e){ s="<desc EXC>"; }
 snprintf(b,sizeof b,"%s=%s",tag,s?s:"<null>");
 h21_raw(b);
}
static id h21_role(void) {
 static id role=nil;
 if(role) return role;
 void *sym=dlsym(RTLD_DEFAULT,"PRSPosterRoleLockScreen");
 h21_raw(sym?"roleconst sym present":"roleconst sym missing");
 if(sym){
  @try { id v=(__bridge id)(*(void **)sym); if(v){ h21_raw_obj("roleconst",v); role=v; return role; } } @catch(id e){ h21_raw("roleconst read EXC"); }
 }
 h21_raw("roleconst fallback literal");
 role=@"PRPosterRoleLockScreen";
 return role;
}
static id h21_desc_id(id d) {
 if(!d) return nil;
 const char *keys[]={"identifier","descriptorIdentifier","descriptorID","providerIdentifier","extensionBundleIdentifier"};
 for(unsigned ki=0; ki<sizeof(keys)/sizeof(keys[0]); ki++){
  @try {
   NSString *k=[NSString stringWithUTF8String:keys[ki]];
   id v=[d valueForKey:k];
   if(v && [v isKindOfClass:[NSString class]] && [(NSString *)v length]>0){
    char lb[200]; snprintf(lb,sizeof lb,"desc key %s = %s",keys[ki],[(NSString *)v UTF8String]); h21_raw(lb);
    if(ki==0) return v;
   }
  } @catch(id e) { }
 }
 @try { unsigned int n=0; Method *ms=class_copyMethodList([d class],&n); char mb[700]; int bl=0;
  for(unsigned i=0;i<n && bl<600;i++){ const char *nm=sel_getName(method_getName(ms[i])); if(strstr(nm,"dentifier")||strstr(nm,"xtension")){ int k=snprintf(mb+bl,sizeof(mb)-(size_t)bl,"%s ",nm); if(k>0 && bl+k<700) bl+=k; } }
  if(ms) free(ms); char line[800]; snprintf(line,sizeof line,"desc methods: %s",mb); h21_raw(line);
 } @catch(id e) { }
 return nil;
}
static void h21_prs_query(void) {
 h21_reset_log();
 h21_raw("enter");
 const char *prog=getprogname();
 NBLOG(@"H21 PRS start proc=%s pid=%d uid=%d",prog?prog:"?",getpid(),getuid());
 void *pbs=dlopen("/System/Library/PrivateFrameworks/PosterBoardServices.framework/PosterBoardServices",RTLD_NOW|RTLD_GLOBAL);
 NBLOG(@"H21 dlopen PBS=%p err=%s",pbs,dlerror()?:"(null)");
 Class prs=objc_getClass("PRSService");
 NBLOG(@"H21 PRSService cls=%p",prs);
 if(!prs){ h21_raw("no PRSService"); return; }
 @try {
  id svc=[[prs alloc] init];
  NBLOG(@"H21 svc=%p",svc);
  if(!svc){ h21_raw("nil svc"); return; }
  h21_raw("svc ready");
  id role=h21_role();
  @try { id conn=[svc valueForKey:@"_serviceConnection"]; NBLOG(@"H21 conn=%s",conn?h3Trunc(h3ObjDesc(conn),260).UTF8String:"nil"); } @catch(id e) { NBLOG(@"H21 conn EXC %@",h3Trunc(h3ObjDesc(e),160)); }
  unsigned long long t0=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000ULL;
  SEL sc=sel_registerName("createAndSelectLegacyPosterConfigurationIfNeededWithCompletion:");
  if([svc respondsToSelector:sc]){
   __block volatile int done=0;
   void (^blk)(BOOL,id,id)=^(BOOL created,id cfg,id err){
    NBLOG(@"H21 createSelect done created=%d cfg=%s err=%s",(int)created,cfg?h3Trunc(h3ObjDesc(cfg),220).UTF8String:"nil",err?h3Trunc(h3ObjDesc(err),240).UTF8String:"nil");
    h21_raw(created?"createSelect done created=1":"createSelect done created=0");
    h21_raw_obj("createSelect.cfg",cfg);
    h21_raw_obj("createSelect.err",err);
    done=1;
   };
   id (*fn)(id,SEL,id)=(id(*)(id,SEL,id))objc_msgSend;
   fn(svc,sc,blk);
   NBLOG(@"H21 createSelect called");
   h21_raw("createSelect called, waiting");
   for(int i=0;i<300 && !done;i++) usleep(100000);
   unsigned long long t1=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000ULL;
   char wb[128]; snprintf(wb,sizeof wb,"createSelect waited ms=%llu done=%d",t1-t0,(int)done); h21_raw(wb);
   NBLOG(@"H21 createSelect waited ms=%llu done=%d",t1-t0,(int)done);
  } else { NBLOG(@"H21 createSelect sel absent"); h21_raw("createSelect sel absent"); }
  SEL sf=sel_registerName("fetchActivePosterForRole:error:");
  if([svc respondsToSelector:sf]){
   NSError *err=nil;
   id (*fn)(id,SEL,id,NSError**)=(id(*)(id,SEL,id,NSError**))objc_msgSend;
   id cfg=fn(svc,sf,role,&err);
   NBLOG(@"H21 activeLock=%s err=%s",cfg?h3Trunc(h3ObjDesc(cfg),220).UTF8String:"nil",err?h3Trunc(h3ObjDesc(err),220).UTF8String:"nil");
   h21_raw(cfg?"activeLock nonnil":"activeLock nil");
   h21_raw_obj("active.cfg",cfg);
   if(err) h21_raw_obj("active.err",err);
  } else NBLOG(@"H21 fetchActive sel absent");
  SEL sf2=sel_registerName("fetchPosterConfigurationsForRole:completion:");
  if([svc respondsToSelector:sf2]){
   __block volatile int done2=0;
   void (^blk2)(id,id)=^(id cfgs,id err){
    NBLOG(@"H21 configs=%s err=%s",cfgs?h3Trunc(h3ObjDesc(cfgs),260).UTF8String:"nil",err?h3Trunc(h3ObjDesc(err),180).UTF8String:"nil");
    h21_raw_obj("configs",cfgs);
    if(err) h21_raw_obj("configs.err",err);
    done2=1;
   };
   id (*fn2)(id,SEL,id,id)=(id(*)(id,SEL,id,id))objc_msgSend;
   fn2(svc,sf2,role,blk2);
   NBLOG(@"H21 fetchConfigs called");
   for(int i=0;i<100 && !done2;i++) usleep(100000);
   NBLOG(@"H21 fetchConfigs done=%d",(int)done2);
  } else NBLOG(@"H21 fetchConfigs sel absent");
 } @catch(id e) { NBLOG(@"H21 EXC %@",h3Trunc(h3ObjDesc(e),200)); h21_raw("EXC"); }
 h21_raw("PRS done");
 NBLOG(@"H21 PRS done");
}
__attribute__((constructor)) static void h3_ctor(void) {
 h3_try_swizzle();
 static bool started=false; if(started)return; started=true;
 pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a,PTHREAD_CREATE_DETACHED);
 pthread_create(&t,&a,h3_watch,NULL);
 pthread_attr_destroy(&a);
}
static bool nbInterestingName(NSString *name) {
 if(!name)return false;
 const char *n=name.UTF8String;
 static const char *keys[]={"background","Background","shineFromPoint","haloFromPoint","brightenFromPoint","textVertex","textFragment","fadeFragment","clampToEdges","glow_v1","simplifiedShapeAware","custom_fn"};
 for(const char *k:keys)if(strstr(n,k))return true;
 return false;
}
// The pixel formats textures were asked for (first eight distinct), with how many were refused: native_bridge_metal_formats.
static uint32_t gFormats[8];static unsigned gFormatCount;static std::atomic<uint64_t> gTextureRefusals;
// NegroniMetal (flame/0002; the behaviour follows Chlorophyll src/bgmtl.m and docs/FIXES.md, MIT):
// draws the runtime refused and that were skipped (the command buffer goes on), render pipeline settings refused (the encoder skips its
// draws until a pipeline is accepted), and whether a completed GPU write bumps the IOSurface seed (off in backboardd, see -finish).
static std::atomic<uint64_t> gDrawsSkipped,gPipelineSetsRefused;
static bool gSeedBump=true;
static std::mutex gSkipLock;
static NSMutableSet<NSString *> *gSkipSeen;
static void noteSkipped(NSString *what,bool draw) {
 if(draw)gDrawsSkipped++;else gPipelineSetsRefused++;
 std::lock_guard<std::mutex> lock(gSkipLock);
 if(!gSkipSeen)gSkipSeen=[NSMutableSet set];
 // each distinct text once, at most 64 texts (the counters go on in the telemetry's N row)
 if(gSkipSeen.count>=64 || [gSkipSeen containsObject:what])return;
 [gSkipSeen addObject:what];
 NBLOG(@"native-metal: %@ skipped, the command buffer goes on (logged once): %@",draw?@"draw":@"render pipeline",what);
}
static void noteFormat(uint32_t format,bool made) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 if(!made)gTextureRefusals++;
 for(unsigned i=0;i<gFormatCount;i++)if(gFormats[i]==format)return;
 if(gFormatCount<8)gFormats[gFormatCount++]=format;
}
static NSError *nbError(NSString *why) {
 return [NSError errorWithDomain:@"org.blu-sharky.native-metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:why?:@"refused"}];
}
static NSString *lastError() {return [NSString stringWithUTF8String:nmb_last_error()];}
// NegroniMetal (flame/0008): every refused buffer, texture, library or pipeline is logged once per (what, reason) text with what was
// asked for (length, options, descriptor), so the plugin log names the refusal; the counters go on. At most 128 texts.
static std::mutex gRefuseLock;static NSMutableSet *gRefuseSeen;
static void noteRefused(NSString *what,NSString *reason) {
 NSString *text=[NSString stringWithFormat:@"%@: %@",what,reason?:@"?"];
 {std::lock_guard<std::mutex> lock(gRefuseLock);
  if(!gRefuseSeen)gRefuseSeen=[NSMutableSet set];
  if(gRefuseSeen.count>=128 || [gRefuseSeen containsObject:text]){noteProblem(text);return;}
  [gRefuseSeen addObject:text];}
 NBLOG(@"native-metal: refused (logged once per reason): %@",text);
}
// The options to try after a refused buffer: first without the CPU cache mode (write-combined -> default), then plain shared (0).
// UINT64_MAX: nothing left to try.
static uint64_t bufferRetryOptions(uint64_t options,unsigned step) {
 const uint64_t noCache=options&~(uint64_t)MTLResourceCPUCacheModeMask;
 if(step==0)return noCache!=options?noCache:(options?0:UINT64_MAX);
 if(step==1)return noCache!=0?0:UINT64_MAX;
 return UINT64_MAX;
}
// nmb_buffer_new with the retries: a small buffer (< 1 MiB) is made with the next options when the asked ones are refused, each refusal
// logged once; nil only when every form is refused (the runtime is dead or out of memory).
static NmbBuffer *bufferWithRetries(NSString *what,uint64_t length,MTLResourceOptions *options,const void *bytes) {
 NmbBuffer *handle=nmb_buffer_new(gDevice,length,*options,bytes);
 if(handle)return handle;
 NSString *first=lastError();const uint64_t asked=*options;
 for(unsigned step=0;!handle && length<(1u<<20);step++) {
  const uint64_t next=bufferRetryOptions(asked,step);if(next==UINT64_MAX)break;
  handle=nmb_buffer_new(gDevice,length,next,bytes);
  if(handle){noteRefused([NSString stringWithFormat:@"%@ length %llu options 0x%llx (made again with options 0x%llx)",what,(unsigned long long)length,(unsigned long long)asked,(unsigned long long)next],first);*options=(MTLResourceOptions)next;}
 }
 if(!handle)noteRefused([NSString stringWithFormat:@"%@ length %llu options 0x%llx",what,(unsigned long long)length,(unsigned long long)asked],first);
 return handle;
}
// The render pipeline journal: one line per render pipeline creation (when, on which thread, how long, the outcome, both functions with
// every constant value, the attachments, blending and vertex descriptor) appended to pipelines.log in the runtime's cache directory, which
// the board log exports with the caches (CacheExport.h): every pipeline a boot made, or was refused, can be made again on the host.
static std::mutex gJournalLock;
static std::string gJournalPath;
static uint64_t gJournalBegan;
static void journal(const std::string &line) {
 if(gJournalPath.empty())return;
 std::lock_guard<std::mutex> lock(gJournalLock);
 if(FILE *f=fopen(gJournalPath.c_str(),"a")){fwrite(line.data(),1,line.size(),f);fputc('\n',f);fclose(f);}
}

@interface NBObject : NSObject
@property(atomic,copy) NSString *label;
// Darwin24/25 MTLResource SPI (MTLIOAccelResource: int32 responsibleProcess). QuartzCore's
// CA::OGL::MetalContext::copy_image_to_texture sends setResponsibleProcess: to its staging
// MTLBuffer; without the setter backboardd threw NSInvalidArgumentException (boot 484).
@property(nonatomic) int responsibleProcess;
@end
@implementation NBObject
- (id<MTLDevice>)device {return gDeviceObject;}
// Metal SPI (Metal Performance Shaders asks every encoder and command buffer): an identity for its traces.
- (uint64_t)globalTraceObjectID {return (uint64_t)(uintptr_t)self;}
- (uint64_t)uniqueIdentifier {return (uint64_t)(uintptr_t)self;}   // iOS 26 CoreImage, UIKitCore: every state object has one
- (void)doesNotRecognizeSelector:(SEL)selector {
 if(gMissing)gMissing(class_getName(object_getClass(self)),sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing %s %s",class_getName(object_getClass(self)),sel_getName(selector)]);
 [super doesNotRecognizeSelector:selector];
}
@end

// ---- resources ----
// The wait takes a strong snapshot of already-committed buffers; new commits require the
// caller's usual resource synchronization. Storage dependency checks are in the runtime.
static NSMutableSet *gInFlight;
static void waitForResource(id resource);
@class NBBuffer;
static void noteNoCopyDealloc(__unsafe_unretained NBBuffer *buffer);
// Resource SPI the runtime has no state for: no protected content (Metal's default options), and no owner transfer
// (memory attribution is the kernel driver's, by the importing task), refused as not supported.
#define NB_RESOURCE_SPI \
- (uint64_t)protectionOptions {return 0;} \
- (id<MTLHeap>)heap {return _parentHeap;} \
- (BOOL)isAliasable {return NO;} \
- (int)setOwnerWithIdentity:(unsigned)identity {(void)identity;return 46; /* KERN_NOT_SUPPORTED */} \
- (void)waitUntilComplete {waitForResource(self);} \
- (BOOL)isComplete {return YES;} \
- (NSInteger)sparseTextureTier {return 0;} \
- (NSInteger)sparseBufferTier {return 0;} \
- (NSUInteger)resourceSize {return [(id<MTLResource>)self allocatedSize];} \
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range {(void)marker;(void)range;} \
- (void)removeAllDebugMarkers {}
@interface NBBuffer : NBObject
@property(nonatomic) NmbBuffer *handle;
@property(nonatomic) MTLResourceOptions options;
@property(nonatomic,copy) void (^deallocator)(void *,NSUInteger);
@property(nonatomic) void *wrapped;
@property(nonatomic) IOSurfaceRef surfaceOwner; // keeps a shared import's CPU mapping alive
@property(nonatomic,strong) id<MTLHeap> parentHeap;   // the heap that made the buffer, nil otherwise
@property(nonatomic) NSUInteger heapOffset;
@end
@interface NBTexture : NBObject
@property(nonatomic) NmbTexture *handle;
@property(nonatomic) NmbTextureDescriptor descriptor;
@property(nonatomic,strong) NBBuffer *buffer;
@property(nonatomic) IOSurfaceRef surface;
@property(nonatomic) NSUInteger surfacePlane; // NegroniMetal (flame/0016): the plane newTextureWithDescriptor:iosurface:plane: asked
@property(nonatomic) NSUInteger offset,rowBytes;
@property(nonatomic) NSUInteger parentLevel,parentSlice;   // NegroniMetal: a view's first level and slice in its parent
@property(nonatomic,strong) id<MTLTexture> parent;
@property(nonatomic,strong) id<MTLHeap> parentHeap;
@property(nonatomic) NSUInteger heapOffset;
@end
@implementation NBBuffer
- (MTLTextureCompressionType)compressionType {return MTLTextureCompressionTypeLossless;}   // iOS 26 QuartzCore: a buffer holds no compressed texture
- (void)setHandle:(NmbBuffer *)handle {
 if(!_handle && handle){gLiveBuffers++;gLiveBufferBytes+=(int64_t)nmb_buffer_length(handle);}
 _handle=handle;
}
// laurel (flame/0020): a heap whose resources are never made aliasable fills: FigMetalContext's prewarm makes a heap of 32 bytes (16 KiB here) and each
// 1x1 texture aliasable at once. No-op before: 20 "heap texture: OutOfMemory(Heap)" lines per process in boots 18:40 and 19:34, and the prewarm gave up.
- (void)makeAliasable {if(_parentHeap && !nmb_buffer_make_aliasable(_handle))noteRefused(@"heap buffer makeAliasable",lastError());}
- (void)dealloc {
 if(_deallocator)noteNoCopyDealloc(self);   // NegroniMetal (flame/0006)
 if(_handle){gLiveBuffers--;gLiveBufferBytes-=_parentHeap?0:(int64_t)nmb_buffer_length(_handle);}
 const NSUInteger length=nmb_buffer_length(_handle);nmb_buffer_release(_handle);
 if(_deallocator)_deallocator(_wrapped,length);
 if(_surfaceOwner)CFRelease(_surfaceOwner);
}
- (NSUInteger)length {return nmb_buffer_length(_handle);}
- (void *)contents {return nmb_buffer_contents(_handle);}
- (uint64_t)gpuAddress {return nmb_buffer_gpu_address(_handle);}
- (MTLResourceOptions)resourceOptions {return _options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (MTLHazardTrackingMode)hazardTrackingMode {return (MTLHazardTrackingMode)((_options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);}
- (void)didModifyRange:(NSRange)range {(void)range;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_buffer_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: buffer setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
- (NSUInteger)allocatedSize {return nmb_buffer_length(_handle);}
- (IOSurfaceRef)iosurface {return nullptr;}   // a buffer is never the backing of a surface here (surfaces back textures)
NB_RESOURCE_SPI
@end
// Reuse only an import still held by a texture/view or pending command. Weak
// values never extend a GPU allocation's lifetime. The strong buffer snapshot
// and its retained surface prevent object/address reuse during a hit. A new
// mapping, allocation identity or size needs a separate import; ordinary
// caller-owned no-copy buffers do not enter this cache.
static NSMapTable<NSValue *,NBBuffer *> *gSurfaceImports;
static std::mutex gSurfaceImportLock;
// NegroniMetal: told the surface's CPU range and ID before each import, so a kernel without a user-page import can import
// the IOSurface by ID (Turnip's negroni_drm.c redwood_drm_note_surface). Null: nobody listens.
static void (*gSurfaceHook)(const void *base,uint64_t bytes,uint32_t surface);
extern "C" void native_bridge_metal_set_surface_hook(void (*hook)(const void *,uint64_t,uint32_t)) {gSurfaceHook=hook;}
static NBBuffer *surfaceBuffer(IOSurfaceRef surface,void *base,size_t bytes) {
 struct Key {uint64_t identity,address,bytes;};
 const Key value={IOSurfaceGetID(surface),(uintptr_t)base,bytes};
 NSValue *key=value.identity?[NSValue valueWithBytes:&value objCType:@encode(Key)]:nil;
 std::lock_guard<std::mutex> lock(gSurfaceImportLock);
 if(!gSurfaceImports)gSurfaceImports=[NSMapTable strongToWeakObjectsMapTable];
 NBBuffer *buffer=key?[gSurfaceImports objectForKey:key]:nil;
 if(buffer)return buffer;
 if(gSurfaceHook)gSurfaceHook(base,bytes,IOSurfaceGetID(surface));
 NmbBuffer *handle=nmb_buffer_new_no_copy(gDevice,base,bytes,MTLResourceStorageModeShared);
 if(!handle){
  const uint32_t type=IOSurfaceGetPixelFormat(surface);
  noteRefused([NSString stringWithFormat:@"surface import (OSType 0x%08x, %zu planes)",type,IOSurfaceGetPlaneCount(surface)],lastError());
  return nil;
 }
 buffer=[NBBuffer new];buffer.handle=handle;buffer.options=MTLResourceStorageModeShared;
 buffer.surfaceOwner=(IOSurfaceRef)CFRetain(surface);
 if(key) {
  // Bound metadata without retaining old frames. Evicting an association is
  // harmless: its owners still retain the actual import until their own end.
  if(gSurfaceImports.count>=256) {
   for(NSValue *old in gSurfaceImports.keyEnumerator.allObjects)
    if(![gSurfaceImports objectForKey:old])[gSurfaceImports removeObjectForKey:old];
   if(gSurfaceImports.count>=256)[gSurfaceImports removeObjectForKey:gSurfaceImports.keyEnumerator.nextObject];
  }
  [gSurfaceImports setObject:buffer forKey:key];
 }
 return buffer;
}
static bool textureDescriptor(MTLTextureDescriptor *d,NmbTextureDescriptor *out) {
 if(!d)return false;
 *out={(uint64_t)d.textureType,(uint64_t)d.pixelFormat,d.width,d.height,d.depth,d.mipmapLevelCount,d.sampleCount,d.arrayLength,(uint64_t)d.usage,(uint64_t)d.resourceOptions};
 return true;
}
// MTLResource SPI -allocatedSize for textures: the runtime's tiled size when it can answer
// (heap placement query), else the linear footprint aligned to the kernel page (16 KiB).
static uint64_t nbTextureAllocatedBytes(const NmbTextureDescriptor &d) {
 uint64_t size=0,align=0;
 if(gDevice && nmb_device_heap_texture_size(gDevice,&d,&size,&align) && size) return size;
 uint64_t total=0,w=d.width?:1,h=d.height?:1,depth=d.depth?:1;
 const uint64_t slices=(d.array_length?:1)*(d.type==MTLTextureTypeCube||d.type==MTLTextureTypeCubeArray?6:1);
 const uint64_t levels=d.levels?:1,samples=d.samples?:1;
 for(uint64_t level=0;level<levels;level++){
  uint64_t row=gDevice?nmb_device_linear_bytes_per_row(gDevice,d.format,w):0;
  if(!row)row=w*4;
  total+=row*h*depth*samples;
  w=w>1?w/2:1;h=h>1?h/2:1;depth=depth>1?depth/2:1;
 }
 total*=slices;
 const uint64_t grain=16384;
 return (total+grain-1)/grain*grain;
}
@implementation NBTexture
// iOS 26's descriptor form of a view, read by key: the 16.5 SDK has no MTLTextureViewDescriptor class.
- (id<MTLTexture>)newTextureViewWithDescriptor:(id)d {
 if(!d)return nil;
 const MTLPixelFormat format=(MTLPixelFormat)[[d valueForKey:@"pixelFormat"] unsignedIntegerValue];
 const MTLTextureType type=(MTLTextureType)[[d valueForKey:@"textureType"] unsignedIntegerValue];
 const NSRange levels=[[d valueForKey:@"levelRange"] rangeValue],slices=[[d valueForKey:@"sliceRange"] rangeValue];
 MTLTextureSwizzleChannels swizzle=MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed,MTLTextureSwizzleGreen,MTLTextureSwizzleBlue,MTLTextureSwizzleAlpha);
 if(NSValue *value=[d valueForKey:@"swizzle"])[value getValue:&swizzle size:sizeof swizzle];
 return [(id<MTLTexture>)self newTextureViewWithPixelFormat:format textureType:type levels:levels slices:slices swizzle:swizzle];
}
- (void)setHandle:(NmbTexture *)handle {if(!_handle && handle)gLiveTextures++;_handle=handle;}
- (void)setSurface:(IOSurfaceRef)surface {if(!_surface && surface)gLiveSurfaceTextures++;_surface=surface;}
- (void)makeAliasable {if(_parentHeap && !nmb_texture_make_aliasable(_handle))noteRefused(@"heap texture makeAliasable",lastError());}
- (void)dealloc {if(_handle)gLiveTextures--;if(_surface)gLiveSurfaceTextures--;nmb_texture_release(_handle);if(_surface)CFRelease(_surface);}
- (MTLTextureType)textureType {return (MTLTextureType)_descriptor.type;}
- (MTLPixelFormat)pixelFormat {return (MTLPixelFormat)_descriptor.format;}
- (NSUInteger)width {return _descriptor.width;}
- (NSUInteger)height {return _descriptor.height;}
- (NSUInteger)depth {return _descriptor.depth;}
- (NSUInteger)mipmapLevelCount {return _descriptor.levels;}
- (NSUInteger)sampleCount {return _descriptor.samples;}
- (NSUInteger)arrayLength {return _descriptor.array_length;}
- (MTLTextureUsage)usage {return (MTLTextureUsage)_descriptor.usage;}
- (MTLResourceOptions)resourceOptions {return (MTLResourceOptions)_descriptor.options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_descriptor.options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_descriptor.options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (BOOL)isFramebufferOnly {return NO;}
- (IOSurfaceRef)iosurface {return _surface;}
- (NSUInteger)iosurfacePlane {return _surfacePlane;}
- (id<MTLBuffer>)buffer {return _surface?nil:(id<MTLBuffer>)_buffer;}
- (NSUInteger)bufferOffset {return _offset;}
- (NSUInteger)bufferBytesPerRow {return _rowBytes;}
- (id<MTLTexture>)parentTexture {return _parent;}
- (NSUInteger)rotation {return 0;}
- (BOOL)isDrawable {return _surface!=nullptr;}
- (NSUInteger)numFaces {return (_descriptor.type==MTLTextureTypeCube || _descriptor.type==MTLTextureTypeCubeArray)?6:1;}
- (BOOL)isCompressed {return NO;}
- (NSString *)formattedDescription:(NSUInteger)indent {(void)indent;return [self description];}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_texture_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: texture setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
// MTLIOAccelResource SPI: RenderBox asks a texture's allocatedSize (boot 488 iconservicesagent /
// SpringBoard threw NSInvalidArgumentException: -[NBTexture allocatedSize]).
- (NSUInteger)allocatedSize {return (NSUInteger)nbTextureAllocatedBytes(_descriptor);}
NB_RESOURCE_SPI
- (id<MTLTexture>)view:(NmbTexture *)handle {
 if(!handle){NBLOG(@"native-metal: texture view refused: %@",lastError());return nil;}
 NBTexture *view=[NBTexture new];view.handle=handle;NmbTextureDescriptor descriptor;nmb_texture_describe(handle,&descriptor);view.descriptor=descriptor;
 view.parent=(id<MTLTexture>)self;view.buffer=_buffer;view.offset=_offset;view.rowBytes=_rowBytes;
 if(_surface)view.surface=(IOSurfaceRef)CFRetain(_surface);
 view.surfacePlane=_surfacePlane;
 return (id<MTLTexture>)view;
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format {
 return [self view:nmb_texture_new_view(_handle,format,0,nullptr,nullptr,true)];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 NBTexture *view=(NBTexture *)[self view:nmb_texture_new_view(_handle,format,type,l,s,false)];
 view.parentLevel=levels.location;view.parentSlice=slices.location;
 return (id<MTLTexture>)view;
}
// NegroniMetal: QuartzCore names these MTLTexture selectors (scripts/metal/selector-gap.py). Plain answers for a texture with no
// Apple compression, no sparse tail, no swizzle and no cross-process handle; a non-identity swizzle view is refused (nil, logged).
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices
                                         swizzle:(MTLTextureSwizzleChannels)swizzle {
 if(swizzle.red==MTLTextureSwizzleRed && swizzle.green==MTLTextureSwizzleGreen && swizzle.blue==MTLTextureSwizzleBlue && swizzle.alpha==MTLTextureSwizzleAlpha)
  return [self newTextureViewWithPixelFormat:format textureType:type levels:levels slices:slices];
 if(gMissing)gMissing("NBTexture","newTextureViewWithPixelFormat:textureType:levels:slices:swizzle: (non-identity swizzle)");
 return nil;
}
- (MTLTextureSwizzleChannels)swizzle {return MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed,MTLTextureSwizzleGreen,MTLTextureSwizzleBlue,MTLTextureSwizzleAlpha);}
- (BOOL)allowGPUOptimizedContents {return NO;}
- (MTLTextureCompressionType)compressionType {return MTLTextureCompressionTypeLossless;}
- (BOOL)isSparse {return NO;}
- (NSUInteger)firstMipmapInTail {return _descriptor.levels;}
- (NSUInteger)tailSizeInBytes {return 0;}
- (BOOL)isShareable {return NO;}
- (MTLSharedTextureHandle *)newSharedTextureHandle {if(gMissing)gMissing("NBTexture","newSharedTextureHandle");return nil;}
- (NSUInteger)parentRelativeLevel {return _parentLevel;}
- (NSUInteger)parentRelativeSlice {return _parentSlice;}
- (id<MTLResource>)rootResource {return _parent?[(NBTexture *)_parent rootResource]:(id<MTLResource>)self;}
// NegroniMetal (flame/0011): the runtime's resource ID, the word an argument buffer holds for this texture (hand-written argument buffers
// then reach it as encoded ones do); the object's address only when the runtime has none.
- (MTLResourceID)gpuResourceID {MTLResourceID r;r._impl=nmb_texture_gpu_resource_id(_handle);if(!r._impl)r._impl=(uint64_t)(uintptr_t)self;return r;}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice withBytes:(const void *)bytes bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image {
 const uint64_t region[6]={r.origin.x,r.origin.y,r.origin.z,r.size.width,r.size.height,r.size.depth};
 const uint64_t length=(r.size.depth>1?image*(r.size.depth-1):0)+row*r.size.height;
 if(!nmb_texture_replace(_handle,region,level,slice,bytes,row,image,length))NBLOG(@"native-metal: replaceRegion refused: %@",lastError());
 else if(bytes && length>=1024 && row>=4 && r.size.height>=1 && gH3Replace++<60){
  uint32_t px[4]={0};memcpy(&px[0],bytes,4);
  if(length>=row+4)memcpy(&px[1],(const uint8_t *)bytes+row,4);
  if(length>=2*row+4)memcpy(&px[2],(const uint8_t *)bytes+2*row,4);
  if(length>=3*row+4)memcpy(&px[3],(const uint8_t *)bytes+3*row,4);
  NBLOG(@"HD3 replace %lux%lu fmt=%lu row=%lu first=%08x %08x %08x %08x",(unsigned long)r.size.width,(unsigned long)r.size.height,(unsigned long)self.descriptor.format,(unsigned long)row,px[0],px[1],px[2],px[3]);
 }
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level withBytes:(const void *)bytes bytesPerRow:(NSUInteger)row {
 [self replaceRegion:r mipmapLevel:level slice:0 withBytes:bytes bytesPerRow:row bytesPerImage:row*r.size.height];
}
- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice {
 const uint64_t region[6]={r.origin.x,r.origin.y,r.origin.z,r.size.width,r.size.height,r.size.depth};
 const uint64_t length=(r.size.depth>1?image*(r.size.depth-1):0)+row*r.size.height;
 if(!nmb_texture_get_bytes(_handle,bytes,row,image,length,region,level,slice))NBLOG(@"native-metal: getBytes refused: %@",lastError());
}
- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)row fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level {
 [self getBytes:bytes bytesPerRow:row bytesPerImage:row*r.size.height fromRegion:r mipmapLevel:level slice:0];
}
@end
static NSString *h3TexPix(id t) {
 if(!t || ![(id)t isKindOfClass:[NBTexture class]])return @"";
 NBTexture *bt=(NBTexture *)t; const uint8_t *p=nullptr; size_t w=0,h=0,row=0;
 IOSurfaceRef sf=bt.surface;
 if(sf){ p=(const uint8_t *)IOSurfaceGetBaseAddress(sf); w=IOSurfaceGetWidth(sf); h=IOSurfaceGetHeight(sf); row=IOSurfaceGetBytesPerRow(sf);
  if(!p || !w || !h || row<w*4 || row*h>IOSurfaceGetAllocSize(sf))return @"badsurf";
 } else {
  NBBuffer *b=bt.buffer; if(!b)return @"nobuf";
  void *base=[b contents]; if(!base)return @"nocontents";
  const size_t len=[b length], off=bt.offset; w=bt.descriptor.width; h=bt.descriptor.height; row=bt.rowBytes;
  if(!w || !h || row<w*4 || off>=len || row*h>len-off)return [NSString stringWithFormat:@"bad %zux%zu row=%zu len=%zu off=%zu",w,h,row,len,off];
  p=(const uint8_t *)base+off;
 }
 uint32_t px[4]={0,0,0,0};
 memcpy(&px[0],p+row*(h/2)+(w/2)*4,4);
 memcpy(&px[1],p+row*(h/8)+(w/8)*4,4);
 memcpy(&px[2],p+row*((7*h)/8)+((7*w)/8)*4,4);
 memcpy(&px[3],p,4);
 int nz=0;
 for(int y=0;y<16;y++)for(int x=0;x<16;x++){uint32_t v;memcpy(&v,p+row*((h*(size_t)y)/16)+(((w*(size_t)x)/16)*4),4);if(v)nz++;}
 return [NSString stringWithFormat:@"pix=%08x,%08x,%08x,%08x nz=%d/256",px[0],px[1],px[2],px[3],nz];
}
// A command can use many independent imports/views of one IOSurface. Their
// owners keep the mapping live through this phase. Maintain each exact CPU
// range once; no address identity or decision is carried into another phase
// or command, and distinct/partially overlapping ranges retain their calls.
// NegroniMetal (flame/0010): NEGRONIMETAL_SURFACE_FLUSH=0 turns this CPU-side invalidate off in every process (1 forces it on, also in
// backboardd). Default unchanged: on except backboardd. Each command buffer that rendered into IOSurfaces runs `dc civac` over the whole
// surface (a full-screen BGRA8 layer is ~18 MiB, ~290k lines) on the completion thread; m2v/0001 already invalidates every host import a
// command buffer used (through the kernel's CPU_PREP since turnip 0002), so this is a second pass over the same bytes. The telemetry row
// `J surface cache n= bytes= us=` measures it; the A/B is the owner's (docs/metal-management.md).
static void flushSurfaces(NSMutableSet *surfaces) {
 static int mode=-1;
 if(mode<0){const char *e=getenv("NEGRONIMETAL_SURFACE_FLUSH");mode=e?(e[0]!='0'):(strcmp(getprogname(),"backboardd")!=0);}
 if(!mode)return; // backboardd (default): the compositor's framebuffers are GPU-only, the CPU never reads them
 if(!surfaces.count)return;
 std::vector<std::pair<uintptr_t,size_t>> ranges;
 ranges.reserve(surfaces.count);
 for(NBTexture *texture in surfaces)if(texture.surface)
  ranges.emplace_back(reinterpret_cast<uintptr_t>(IOSurfaceGetBaseAddress(texture.surface)),IOSurfaceGetAllocSize(texture.surface));
 std::sort(ranges.begin(),ranges.end());
 const auto last=std::unique(ranges.begin(),ranges.end());
 gSurfaceFlushDuplicates+=(uint64_t)(ranges.end()-last);
 for(auto it=ranges.begin();it!=last;++it) {
  const uint64_t began=nowUs();
  sys_dcache_flush(reinterpret_cast<void *>(it->first),it->second);
  gSurfaceFlushBytes+=it->second;gTimeSurfaceFlush.add(began);
 }
}
static NBTexture *textureOnBuffer(NBBuffer *buffer,MTLTextureDescriptor *d,NSUInteger offset,NSUInteger row,bool surface) {
 NmbTextureDescriptor descriptor;if(!buffer || !textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new_on_buffer(buffer.handle,&descriptor,offset,row,surface);
 if(!handle){NBLOG(@"native-metal: texture over buffer refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=offset;texture.rowBytes=row;return texture;
}
@implementation NBBuffer (Textures)
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row {
 return (id<MTLTexture>)textureOnBuffer(self,d,offset,row,false);
}
- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new_linear(self.handle,&descriptor,offset,row,image);
 if(!handle){NBLOG(@"native-metal: linear texture refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=self;texture.offset=offset;texture.rowBytes=row;return (id<MTLTexture>)texture;
}
@end

// ---- libraries, functions, states ----
@interface NBLibrary : NBObject {
 @public
 uint8_t _libraryHash[CC_SHA256_DIGEST_LENGTH];
}
@property(nonatomic) NmbLibrary *handle;
- (void)hashBytes:(const void *)bytes length:(size_t)length;
@end
@class NBFunction;
static id<MTLArgumentEncoder> nbFunctionArgumentEncoder(NBFunction *function,NSUInteger index);   // NegroniMetal (flame/0011)
@interface NBFunction : NBObject <MTLFunction> {
 @public
 uint8_t _bitCodeHash[CC_SHA256_DIGEST_LENGTH];
}
@property(nonatomic) NmbFunction *handle;
@property(nonatomic,copy) NSString *name;
@property(nonatomic) MTLFunctionType functionType;
@property(nonatomic) std::string constantsText;   // name:type:hex of each constant value it was specialized with (the journal's)
// 0444: the library the function came from, so a pipeline that needs a visible function the stage
// references (RenderBox's custom_fn in default.metallib) can link it from the same library when
// the descriptor did not list it in MTLLinkedFunctions (RenderBox relies on the binary archive for
// built-in custom effects; this runtime refuses Apple's archive format).
@property(nonatomic,strong) NBLibrary *library;
@end
@implementation NBFunction
// iOS 26 RenderBox and CoreImage read these for their own checks: no reflection on this path (empty, as for a function with no arguments).
- (NSArray *)arguments {return @[];}
- (id)returnType {return nil;}
// Ported from IOS-26-Hot (d249939, MIT): CoreImage and IconServices read 32 bytes through this pointer (-[_MTLFunctionInternal bitCodeHash] ABI), so no nil.
- (void)hashWithLibrary:(const uint8_t *)library {
 std::string buf((const char *)library,CC_SHA256_DIGEST_LENGTH);
 buf+=self.name.UTF8String?:"";buf.push_back(0);buf+=std::to_string((uint64_t)self.functionType);buf.push_back(0);buf+=self.constantsText;
 CC_SHA256(buf.data(),(CC_LONG)buf.size(),_bitCodeHash);
}
- (const void *)bitCodeHash {return _bitCodeHash;}
- (const void *)baseFunctionHash {return _bitCodeHash;}
- (const void *)functionConstantSpecializationHash {return _bitCodeHash;}
- (NSUInteger)bitCodeFileSize {return 0;}
- (NSData *)bitcodeData {return nil;}
- (NSArray *)importedLibraries {return @[];}
- (NSString *)filePath {return nil;}
- (void)dealloc {nmb_function_release(_handle);}
- (id<MTLDevice>)device {return gDeviceObject;}
- (MTLFunctionOptions)options {return MTLFunctionOptionNone;}
- (NSDictionary<NSString *, MTLFunctionConstant *> *)functionConstantsDictionary {return @{};}
- (NSArray<MTLVertexAttribute *> *)vertexAttributes {return @[];}
- (NSArray<MTLAttribute *> *)stageInputAttributes {return @[];}
- (MTLPatchType)patchType {return MTLPatchTypeNone;}
- (NSInteger)patchControlPointCount {return -1;}
// NegroniMetal (flame/0011): the argument buffer the function takes at bufferIndex, laid out from its AIR by metal2vulkan.
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)bufferIndex {return nbFunctionArgumentEncoder(self,bufferIndex);}
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)bufferIndex reflection:(MTLAutoreleasedArgument *)reflection {
 if(reflection)*reflection=nil;   // no MTLArgument reflection objects here
 return nbFunctionArgumentEncoder(self,bufferIndex);
}
- (BOOL)conformsToProtocol:(Protocol *)aProtocol {
 if(protocol_isEqual(aProtocol, @protocol(MTLFunction)))return YES;
 return [super conformsToProtocol:aProtocol];
}
@end
// The target's own accessors of MTLFunctionConstantValues (as the offline frontend reads them); their ABI is checked before any call.
@interface MTLFunctionConstantValues (NBOriginalConstantAccess)
- (NSArray *)newIndexedConstantArray;
- (NSArray *)newNamedConstantArray;
@end
@protocol NBOriginalConstantValue
- (NSUInteger)dataType;
- (void *)data;
- (NSUInteger)index;
- (NSString *)name;
@end
static bool methodABI(id object,SEL selector,const char *encoding) {
 Method method=class_getInstanceMethod(object_getClass(object),selector);
 return method && !strcmp(method_getTypeEncoding(method),encoding);
}
// Bytes of a function constant of MTLDataType `type`: lanes packed tightly, as metal2vulkan takes them (its CLI: bool3 = 3 bytes).
// 3-wide vectors added for iOS 16, whose QuartzCore specialises fixed_frag with uchar3 fc_color_opcodes0/1 (MTLDataTypeUChar3).
static uint64_t constantBytes(uint64_t type) {
 switch(type) {
  case 5:case 31:case 35:return 12;	/* float3, int3, uint3 */
  case 18:case 39:case 43:return 6;	/* half3, short3, ushort3 */
  case 47:case 51:case 55:return 3;	/* char3, uchar3, bool3 */
  case 83:case 87:return 24;		/* long3, ulong3 */
  case 3:case 29:case 33:return 4;
  case 4:case 30:case 34:return 8;
  case 6:case 32:case 36:return 16;
  case 16:case 37:case 41:return 2;
  case 17:case 38:case 42:return 4;
  case 19:case 40:case 44:return 8;
  case 45:case 49:case 53:return 1;
  case 46:case 50:case 54:return 2;
  case 48:case 52:case 56:return 4;
  case 81:case 85:return 8;
  case 82:case 86:return 16;
  case 84:case 88:return 32;
  default:return 0;
 }
}
static std::string quartzCoreCallers();
@implementation NBLibrary
- (void)hashBytes:(const void *)bytes length:(size_t)length {
 if(bytes && length)CC_SHA256(bytes,(CC_LONG)MIN(length,(size_t)0x40000000u),_libraryHash);
 else {const uintptr_t tag=(uintptr_t)self;CC_SHA256(&tag,(CC_LONG)sizeof tag,_libraryHash);}
}
- (const void *)libraryId {return _libraryHash;}
- (NSData *)bitCodeWithHash:(const void *)hash {(void)hash;return nil;}
- (void)dealloc {nmb_library_release(_handle);}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values error:(NSError **)error {
 if(!name || !values || !methodABI(values,@selector(newIndexedConstantArray),"@16@0:8") || !methodABI(values,@selector(newNamedConstantArray),"@16@0:8")) {
  NBLOG(@"native-metal: %@: unqualified function constant values (%s)",name,values?object_getClassName(values):"nil");
  if(error)*error=nbError(@"unqualified function constant values");return nil;
 }
 MTLFunctionConstantValues *snapshot=[values copy];
 NSArray *indexed=[snapshot newIndexedConstantArray],*named=[snapshot newNamedConstantArray];
 std::vector<NmbConstant> constants;
 for(unsigned group=0;group<2;group++)for(id value in (group?named:indexed)) {
  if(!methodABI(value,@selector(dataType),"Q16@0:8") || !methodABI(value,@selector(data),"^v16@0:8") ||
     !methodABI(value,group?@selector(name):@selector(index),group?"@16@0:8":"Q16@0:8")) {
   NBLOG(@"native-metal: %@: unqualified constant value ABI (%s)",name,object_getClassName(value));
   if(error)*error=nbError(@"unqualified constant value ABI");return nil;
  }
  id<NBOriginalConstantValue> v=value;
  const uint64_t bytes=constantBytes(v.dataType);
  if(!bytes || !v.data){NBLOG(@"native-metal: %@: constant type %lu is not qualified",name,(unsigned long)v.dataType);
   if(error)*error=nbError([NSString stringWithFormat:@"constant type %lu is not qualified",(unsigned long)v.dataType]);return nil;}
  constants.push_back({v.dataType,group?0:v.index,group?v.name.UTF8String:nullptr,v.data,bytes});
 }
 std::string text;
 for(const NmbConstant &c:constants) {
  char head[32];if(!c.name)snprintf(head,sizeof head,"#%llu",(unsigned long long)c.index);
  text+=text.empty()?"":" ";text+=c.name?c.name:head;snprintf(head,sizeof head,":%llu:",(unsigned long long)c.type);text+=head;
  for(uint64_t i=0;i<c.length;i++){snprintf(head,sizeof head,"%02x",((const uint8_t *)c.bytes)[i]);text+=head;}
 }
 const uint64_t functionBegan=nowUs();
 NmbFunction *handle=nmb_function_new_specialized(_handle,name.UTF8String,constants.data(),(uint32_t)constants.size());gTimeFunction.add(functionBegan);
 // One S line per specialization (int-155: every QuartzCore pipeline was made on its draw, and a refused generic function would leave its
 // generic pipeline unmade without a word): the function, its constants, the time, the refusal and QuartzCore's callers.
 if(!gJournalPath.empty()) {
  char head[96];snprintf(head,sizeof head,"S t=%llu us=%llu ok=%d name=",(unsigned long long)((functionBegan-gJournalBegan)/1000),
      (unsigned long long)(nowUs()-functionBegan),handle?1:0);
  journal(head+std::string(name.UTF8String?:"?")+" k="+text+(handle?std::string():" err="+std::string(lastError().UTF8String?:"?"))+" | "+quartzCoreCallers());
 }
 if(!handle){
  noteProblem([NSString stringWithFormat:@"specialized function %@: %@",name,lastError()]);
  if(error)*error=nbError([NSString stringWithFormat:@"specialized function: %@",lastError()]);return nil;
 }
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 function.library=self;function.constantsText=text;[function hashWithLibrary:_libraryHash];if(error)*error=nil;return (id<MTLFunction>)function;
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSError *error=nil;id<MTLFunction> function=[self newFunctionWithName:name constantValues:values error:&error];
 handler(function,error);
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values pipelineLibrary:(id)pipelineLibrary error:(NSError **)error {
 (void)pipelineLibrary;
 return [self newFunctionWithName:name constantValues:values error:error];
}
- (MTLLibraryType)type {return MTLLibraryTypeExecutable;}
- (NSArray *)externFunctionNames {return @[];}
- (id)newExternFunctionWithName:(NSString *)name {(void)name;return nil;}
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {(void)url;if(error)*error=nbError(@"serializing a library is not supported");return NO;}
// The descriptor's name and constants; its specialized name only labels Metal's function and its options ask for compile-time work the
// runtime does when the function is made.
- (id<MTLFunction>)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d error:(NSError **)error {
 if(!d.name){if(error)*error=nbError(@"a function name is required");return nil;}
 if(nbInterestingName(d.name)||nbInterestingName(d.specializedName))NBLOG(@"native-metal: function descriptor name='%@' specialized='%@' constants=%@ library=%u funcs",d.name,d.specializedName?:@"",d.constantValues?@"yes":@"no",nmb_library_function_count(_handle));
 if(d.constantValues){
  id<MTLFunction> function=[self newFunctionWithName:d.name constantValues:d.constantValues error:error];
  if(function && d.specializedName.length)nmb_function_set_link_name(((NBFunction *)function).handle,d.specializedName.UTF8String);
  return function;
 }
 id<MTLFunction> function=[self newFunctionWithName:d.name];
 if(!function){if(error)*error=nbError([NSString stringWithFormat:@"function %@: %@",d.name,lastError()]);return nil;}
 if(d.specializedName.length)nmb_function_set_link_name(((NBFunction *)function).handle,d.specializedName.UTF8String);
 if(error)*error=nil;return function;
}
// 0444: RenderBox loads visible functions (custom_fn) asynchronously through this selector
// (MTLLibrary's iOS 15+ completion-handler form); the synchronous form above answers it.
- (void)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSError *error=nil;id<MTLFunction> function=[self newFunctionWithDescriptor:d error:&error];
 if(handler)handler(function,error);
}
- (NSArray<NSString *> *)functionNames {
 NSMutableArray *names=[NSMutableArray array];
 for(uint32_t i=0,n=nmb_library_function_count(_handle);i<n;i++) {
  char name[256];nmb_library_function_name(_handle,i,name,sizeof name);[names addObject:[NSString stringWithUTF8String:name]];
 }
 return names;
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name {
 const uint64_t functionBegan=nowUs();
 NmbFunction *handle=name?nmb_function_new(_handle,name.UTF8String):nullptr;gTimeFunction.add(functionBegan);
 if(!handle){
  static NSMutableSet *missing;static std::mutex missingLock;
  bool first=false;{std::lock_guard<std::mutex> g(missingLock);if(!missing)missing=[NSMutableSet new];NSString *key=name?:@"(nil)";if(![missing containsObject:key]){[missing addObject:key];first=true;}}
  if(first)NBLOG(@"native-metal: function '%@' NOT FOUND in library (%u functions): %@",name?:@"(nil)",nmb_library_function_count(_handle),lastError());
  return nil;
 }
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 function.library=self;[function hashWithLibrary:_libraryHash];
 if(nbInterestingName(name))NBLOG(@"native-metal: interesting function '%@' made (lib %u funcs)",name,nmb_library_function_count(_handle));
 return (id<MTLFunction>)function;
}
@end
@interface NBComputePipeline : NBObject
@property(nonatomic) NmbComputePipeline *handle;
@end
@implementation NBComputePipeline
- (void)setHandle:(NmbComputePipeline *)handle {if(!_handle && handle)gLivePipelines++;_handle=handle;}
- (void)dealloc {if(_handle)gLivePipelines--;nmb_compute_pipeline_release(_handle);}
- (NSUInteger)maxTotalThreadsPerThreadgroup {return nmb_compute_pipeline_max_threads(_handle);}
- (NSUInteger)threadExecutionWidth {return nmb_compute_pipeline_execution_width(_handle);}
- (NSUInteger)staticThreadgroupMemoryLength {return 0;}
- (MTLSize)requiredThreadsPerThreadgroup {return MTLSizeMake(0,0,0);}
- (BOOL)supportIndirectCommandBuffers {return NO;}
- (NSInteger)shaderValidation {return 0;}
- (id)newVisibleFunctionTableWithDescriptor:(id)d {(void)d;return nil;}
- (id)functionHandleWithFunction:(id)f {(void)f;return nil;}
// NegroniMetal: identity for argument tables (not used: no argument buffers here) and no separate shader memory to report
- (MTLResourceID)gpuResourceID {MTLResourceID r;r._impl=(uint64_t)(uintptr_t)self;return r;}
- (NSUInteger)allocatedSize {return 0;}
@end
@interface NBRenderPipeline : NBObject
@property(nonatomic) NmbRenderPipeline *handle;
@property(nonatomic,copy) NSString *h3Tag;
@end
@implementation NBRenderPipeline
- (void)setHandle:(NmbRenderPipeline *)handle {if(!_handle && handle)gLivePipelines++;_handle=handle;}
- (void)dealloc {if(_handle)gLivePipelines--;nmb_render_pipeline_release(_handle);}
// The threadgroup size a tile dispatch of this pipeline could use: the device's limit (no tile shaders are offered).
- (NSUInteger)maxTotalThreadsPerThreadgroup {
 uint64_t s[3]={};if(!nmb_device_max_threads_per_threadgroup(gDevice,s))return 0;
 return s[0];
}
- (id)functionHandleWithFunction:(id)f stage:(NSUInteger)st {(void)f;(void)st;return nil;}
- (id)newVisibleFunctionTableWithDescriptor:(id)d stage:(NSUInteger)st {(void)d;(void)st;return nil;}
- (id)newRenderPipelineStateWithAdditionalBinaryFunctions:(id)f error:(NSError **)error {(void)f;if(error)*error=nbError(@"binary functions are not supported");return nil;}
- (NSUInteger)imageblockSampleLength {return 0;}
- (BOOL)supportIndirectCommandBuffers {return NO;}
- (NSInteger)shaderValidation {return 0;}
- (MTLResourceID)gpuResourceID {MTLResourceID r;r._impl=(uint64_t)(uintptr_t)self;return r;}   // NegroniMetal
- (NSUInteger)allocatedSize {return 0;}
@end
@interface NBSampler : NBObject
@property(nonatomic) NmbSampler *handle;
@end
@implementation NBSampler
- (void)dealloc {nmb_sampler_release(_handle);}
- (NSUInteger)pixelFormat {return MTLPixelFormatInvalid;}   // SPI: a sampler built from a plain descriptor names no format
- (MTLResourceID)gpuResourceID {MTLResourceID r;r._impl=nmb_sampler_gpu_resource_id(_handle);if(!r._impl)r._impl=(uint64_t)(uintptr_t)self;return r;}   // NegroniMetal (flame/0011)
@end
@interface NBDepthStencil : NBObject
@property(nonatomic) NmbDepthStencil *handle;
@end
@implementation NBDepthStencil
- (void)dealloc {nmb_depth_stencil_release(_handle);}
@end

// ---- events and fences ----
@interface NBEvent : NBObject
@property(nonatomic) NmbEvent *handle;
@end
@implementation NBEvent
- (void)dealloc {nmb_event_release(_handle);}
@end
@interface NBSharedEvent : NBEvent
@property(nonatomic) BOOL imported;   // made from another process's port or handle: no kernel-backed event, waits on it are skipped
@end
static void notified(void *context,uint64_t value);
@implementation NBSharedEvent
- (uint64_t)signaledValue {return nmb_shared_event_value(self.handle);}
- (void)setSignaledValue:(uint64_t)value {nmb_shared_event_set_value(self.handle,value);}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds {if(_imported)return YES;return nmb_shared_event_wait(self.handle,value,milliseconds);}
// The block runs on the listener's dispatch queue (Metal's contract); the bridge's listener thread only forwards it there.
- (void)notifyListener:(MTLSharedEventListener *)listener atValue:(uint64_t)value block:(MTLSharedEventNotificationBlock)block {
 if(!block)return;
 dispatch_queue_t queue=listener.dispatchQueue?:dispatch_get_global_queue(QOS_CLASS_DEFAULT,0);
 NSArray *job=@[self,queue,[block copy]];
 if(!nmb_shared_event_notify(self.handle,value,notified,(__bridge_retained void *)job)) {
  (void)(__bridge_transfer NSArray *)(__bridge void *)job;
  NBLOG(@"native-metal: notifyListener refused: %@",lastError());
 }
}
// A handle for another process needs a kernel-backed event this bridge does not have yet: refused, never a handle that could not work.
- (MTLSharedEventHandle *)newSharedEventHandle {
 if(gMissing)gMissing("NBSharedEvent","newSharedEventHandle (cross-process)");
 return nil;
}
@end
static void notified(void *context,uint64_t value) {
 NSArray *job=(__bridge_transfer NSArray *)context;
 id<MTLSharedEvent> event=job[0];MTLSharedEventNotificationBlock block=job[2];
 dispatch_async(job[1],^{block(event,value);});
}
@interface NBFence : NBObject
@property(nonatomic) NmbFence *handle;
@end
@implementation NBFence
- (void)dealloc {nmb_fence_release(_handle);}
@end

// ---- command buffers and encoders ----
@interface NBQueue : NBObject
@property(nonatomic) NmbQueue *handle;
@property(atomic,strong) dispatch_queue_t completionQueue;   // SPI: where command buffers' handlers run (nil: the runtime's thread)
@end
@interface NBCommandBuffer : NBObject {
@public
 EncodedWork encodedWork;   // the command buffer's single encoder thread, not global counter deltas
 uint64_t createdUs;
}
@property(nonatomic) NmbCommandBuffer *handle;
@property(nonatomic,strong) NBQueue *queue;
@property(atomic,copy) NSString *encodeFailure;
@property(atomic) BOOL committed,failedLocally;
@property(nonatomic) uint64_t committedUs;
@property(nonatomic) uint32_t commitIndex;
@property(nonatomic,strong) NSMutableArray *scheduledHandlers,*completedHandlers,*presentedHandlers,*presents;
@property(nonatomic,strong) NSMutableSet *surfaces;
// NegroniMetal: the IOSurfaces (IOSurfaceRef as id) this command buffer's GPU work writes, for the seed bump in -finish
@property(nonatomic,strong) NSMutableSet *writtenSurfaces;
@property(nonatomic,strong) NSMutableDictionary *userDictionary;
// Runtime handles retain GPU storage, but only the Objective-C owner retains
// a no-copy deallocator, its memory owner and texture/heap ancestry.
@property(nonatomic,strong) NSMutableSet *resourceOwners;
// QuartzCore (iOS 26 / 20Q28) attaches a uint32 task-attribution list before encoding.
// Preserve that metadata without changing ownership of kernel BOs or tasks.
@property(atomic,copy) NSData *responsibleTaskIDs;
@property(nonatomic,strong) dispatch_group_t handlers;
@property(nonatomic,strong) dispatch_group_t schedulingHandlers;
@property(nonatomic) BOOL schedulingDelivered;
- (void)refuse:(NSString *)what;
- (void)wroteTexture:(id)texture;
@end
@interface NBHeap : NBObject   // NegroniMetal (flame/0011): declared before the encoders (useHeap:)
@property(nonatomic) NmbHeap *handle;
@property(nonatomic) MTLResourceOptions options;
@property(nonatomic) MTLHeapType heapType;
@end
@interface NBEncoder : NBObject
@property(nonatomic) NmbEncoder *handle;
@property(nonatomic,strong) NBCommandBuffer *commandBuffer;
@property(nonatomic,copy) NSString *h3Tag;
@property(nonatomic,copy) NSString *h3TexDesc;
@property(nonatomic,copy) NSString *h3BufDesc;
@end
static void waitForResource(id resource) {
 const uint64_t began=nowUs();
 NSArray *pending;@synchronized(gInFlight){pending=gInFlight.allObjects;}
 for(NBCommandBuffer *commandBuffer in pending) {
  int dependency=-1;
  if([resource isKindOfClass:[NBBuffer class]])dependency=nmb_command_buffer_uses_buffer(commandBuffer.handle,[(NBBuffer *)resource handle]);
  else if([resource isKindOfClass:[NBTexture class]])dependency=nmb_command_buffer_uses_texture(commandBuffer.handle,[(NBTexture *)resource handle]);
  gResourceChecks++;
  // An unknown result retains the old conservative wait. False means no matching storage
  // (or GPU work already completed), not a fabricated completion for a pending dependency.
  if(dependency!=0)[(id<MTLCommandBuffer>)commandBuffer waitUntilCompleted];else gResourceSkipped++;
 }
 gTimeResourceWait.add(began);
}
// NegroniMetal (flame/0006): a no-copy buffer's memory goes now (its deallocator runs next); is GPU work still using it?
static void noteNoCopyDealloc(__unsafe_unretained NBBuffer *buffer) {
 NSArray *pending=nil;@synchronized(gInFlight){pending=gInFlight.count?gInFlight.allObjects:nil;}
 if(!pending.count)return;
 gNoCopyDeallocInFlight++;
 for(NBCommandBuffer *commandBuffer in pending) {
  if(nmb_command_buffer_uses_buffer(commandBuffer.handle,buffer.handle)<=0)continue;
  if(gNoCopyDeallocUsed++<8)NBLOG(@"native-metal: no-copy buffer %p (+%lu) deallocated while command buffer %@ uses it",
   buffer.wrapped,(unsigned long)nmb_buffer_length(buffer.handle),commandBuffer.label);
  return;
 }
}
@implementation NBEncoder
- (void)barrierAfterQueueStages:(NSUInteger)after beforeStages:(NSUInteger)before {(void)after;(void)before;}
// Residency sets name memory to keep resident: every allocation here stays resident while it lives.
- (void)useResidencySet:(id)set {(void)set;}
- (void)useResidencySets:(const id __unsafe_unretained *)sets count:(NSUInteger)count {(void)sets;(void)count;}
- (void)dealloc {if(_handle)nmb_encoder_discard(_handle);}
- (bool)check:(bool)ok what:(const char *)what {
 if(!ok)[_commandBuffer refuse:[NSString stringWithFormat:@"%s: %@",what,lastError()]];
 return ok;
}
- (void)endEncoding {
 NmbEncoder *handle=_handle;_handle=nullptr;
 if(!handle){[_commandBuffer refuse:@"endEncoding twice"];return;}
 [self check:nmb_encoder_end(handle) what:"endEncoding"];
}
- (void)insertDebugSignpost:(NSString *)s {(void)s;}
- (void)pushDebugGroup:(NSString *)s {(void)s;}
- (void)popDebugGroup {}
// Stage 0 compute, 1 vertex, 2 fragment (the bridge's numbering).
- (void)buffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset index:(NSUInteger)index stage:(uint32_t)stage {
 if(buffer && ![(id)buffer isKindOfClass:[NBBuffer class]]){[_commandBuffer refuse:@"foreign buffer"];return;}
 if(buffer)[_commandBuffer.resourceOwners addObject:buffer];
 [self check:nmb_encoder_set_buffer(_handle,stage,buffer?[(NBBuffer *)buffer handle]:nullptr,offset,(uint32_t)index) what:"setBuffer"];
 if(stage==2 && self.h3Tag && index==0 && buffer && [(id)buffer isKindOfClass:[NBBuffer class]]){
  const void *p=[(NBBuffer *)buffer contents];const NSUInteger n=[(NBBuffer *)buffer length];
  if(p && n>=12 && offset<=n-12){float a,b;int32_t c;memcpy(&a,(const uint8_t *)p+offset,4);memcpy(&b,(const uint8_t *)p+offset+4,4);memcpy(&c,(const uint8_t *)p+offset+8,4);
   NSString *d=[NSString stringWithFormat:@"n=%lu f0=%g f1=%g i2=%d",(unsigned long)n,a,b,c];self.h3BufDesc=d;
   if(h3TagLog(self.h3Tag,3,30))NBLOG(@"HD3 buf0 %@ tag=%@",d,self.h3Tag);}
 }
}
- (void)texture:(id<MTLTexture>)texture index:(NSUInteger)index stage:(uint32_t)stage {
 if(texture && ![(id)texture isKindOfClass:[NBTexture class]]){[_commandBuffer refuse:@"foreign texture"];return;}
 if(texture)[_commandBuffer.resourceOwners addObject:texture];
 if(texture && [(NBTexture *)texture surface])[_commandBuffer.surfaces addObject:texture];
 if(texture && (texture.usage&MTLTextureUsageShaderWrite))[_commandBuffer wroteTexture:texture];   // NegroniMetal: may be written
 [self check:nmb_encoder_set_texture(_handle,stage,texture?[(NBTexture *)texture handle]:nullptr,(uint32_t)index) what:"setTexture"];
 if(stage==2 && self.h3Tag && index==0){
  NSString *d=texture?[NSString stringWithFormat:@"%@ %lux%lu fmt=%lu usage=0x%lx surf=%d",NSStringFromClass([(id)texture class]),(unsigned long)texture.width,(unsigned long)texture.height,(unsigned long)texture.pixelFormat,(unsigned long)texture.usage,([(id)texture isKindOfClass:[NBTexture class]]&&[(NBTexture *)texture surface])?1:0]:@"nil";
  self.h3TexDesc=d;
  if(h3TagLog(self.h3Tag,2,30))NBLOG(@"HD3 tex0 %@ tag=%@",d,self.h3Tag);
 }
}
// NegroniMetal (flame/0015): the per-binding LOD clamps of the ...SamplerState:lodMinClamp:lodMaxClamp:atIndex: forms. WebKit's ANGLE
// binds every sampler with them (mtl::RenderCommandEncoder replays them at endEncoding), normally 0 .. FLT_MAX. The runtime's sampler
// carries its own lod_min/lod_max (NmbSamplerDescriptor) and the bridge has no per-binding clamp: a narrowing clamp is logged once.
- (void)lodClampMin:(float)lo max:(float)hi {
 static std::atomic<bool> logged{false};
 if((lo>0 || hi<FLT_MAX) && !logged.exchange(true))NBLOG(@"native-metal: per-binding sampler LOD clamp %g..%g ignored (the sampler's own range is used)",lo,hi);
}
- (void)sampler:(id<MTLSamplerState>)sampler index:(NSUInteger)index stage:(uint32_t)stage {
 if(sampler && ![(id)sampler isKindOfClass:[NBSampler class]]){[_commandBuffer refuse:@"foreign sampler"];return;}
 [self check:nmb_encoder_set_sampler(_handle,stage,sampler?[(NBSampler *)sampler handle]:nullptr,(uint32_t)index) what:"setSamplerState"];
}
- (void)bytes:(const void *)bytes length:(NSUInteger)length index:(NSUInteger)index stage:(uint32_t)stage {
 [self check:nmb_encoder_set_bytes(_handle,stage,bytes,length,(uint32_t)index) what:"setBytes"];
 if(stage==2 && self.h3Tag && index==0 && bytes && length>=12){
  float a,b;int32_t c;memcpy(&a,bytes,4);memcpy(&b,(const uint8_t *)bytes+4,4);memcpy(&c,(const uint8_t *)bytes+8,4);
  NSString *d=[NSString stringWithFormat:@"n=%lu f0=%g f1=%g i2=%d",(unsigned long)length,a,b,c];self.h3BufDesc=d;
  if(h3TagLog(self.h3Tag,3,30))NBLOG(@"HD3 bytes0 %@ tag=%@",d,self.h3Tag);
 }
}
- (void)fence:(id<MTLFence>)fence stages:(uint64_t)stages update:(bool)update {
 if(![(id)fence isKindOfClass:[NBFence class]]){[_commandBuffer refuse:@"foreign fence"];return;}
 NmbFence *handle=[(NBFence *)fence handle];
 [self check:update?nmb_encoder_update_fence(_handle,handle,stages):nmb_encoder_wait_fence(_handle,handle,stages) what:update?"updateFence":"waitForFence"];
}
- (void)updateFence:(id<MTLFence>)fence {[self fence:fence stages:0 update:true];}
- (void)waitForFence:(id<MTLFence>)fence {[self fence:fence stages:0 update:false];}
// NegroniMetal (flame/0006): useResource(s)/useHeap(s) keep the objects (and so a no-copy buffer's memory, its deallocator,
// a texture's IOSurface, a heap's buffers) until the command buffer finishes, as setBuffer/setTexture do.
// NegroniMetal (flame/0011): they also reach the runtime (nmb_encoder_use_resource / nmb_encoder_use_heap): an argument buffer holds only
// addresses and resource IDs, and metal2vulkan makes resident what the encoder names (residency.rs), as Metal does. A refusal is logged
// once and does not fail the command buffer (the draw then reads what the runtime already holds).
- (void)own:(id)resource {if(resource)[_commandBuffer.resourceOwners addObject:resource];}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {
 if(!r)return;
 [self own:r];
 if([(id)r isKindOfClass:[NBHeap class]]){[self useHeap:(id<MTLHeap>)r stages:s];return;}
 NmbBuffer *b=[(id)r isKindOfClass:[NBBuffer class]]?[(NBBuffer *)r handle]:nullptr;
 NmbTexture *t=[(id)r isKindOfClass:[NBTexture class]]?[(NBTexture *)r handle]:nullptr;
 if(!b && !t){static std::atomic<int> foreign;if(foreign++==0)NBLOG(@"native-metal: useResource: of a %@ is not made resident (logged once)",NSStringFromClass([(id)r class]));return;}
 if(t && (u&MTLResourceUsageWrite))[_commandBuffer wroteTexture:r];
 if(t && [(NBTexture *)r surface])[_commandBuffer.surfaces addObject:r];
 if(!nmb_encoder_use_resource(_handle,b,t,u,s)){static std::atomic<int> refused;if(refused++==0)NBLOG(@"native-metal: useResource: refused (logged once): %@",lastError());}
}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u {[self useResource:r usage:u stages:MTLRenderStageVertex|MTLRenderStageFragment];}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u {
 for(NSUInteger i=0;i<n;i++)[self useResource:r[i] usage:u];
}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {
 for(NSUInteger i=0;i<n;i++)[self useResource:r[i] usage:u stages:s];
}
- (void)useHeap:(id<MTLHeap>)heap stages:(MTLRenderStages)s {
 if(!heap)return;
 [self own:heap];
 if(![(id)heap isKindOfClass:[NBHeap class]])return;
 if(!nmb_encoder_use_heap(_handle,[(NBHeap *)heap handle],s)){static std::atomic<int> refused;if(refused++==0)NBLOG(@"native-metal: useHeap: refused (logged once): %@",lastError());}
}
- (void)useHeap:(id<MTLHeap>)heap {[self useHeap:heap stages:MTLRenderStageVertex|MTLRenderStageFragment];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n {for(NSUInteger i=0;i<n;i++)[self useHeap:h[i]];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n stages:(MTLRenderStages)s {for(NSUInteger i=0;i<n;i++)[self useHeap:h[i] stages:s];}
// NegroniMetal (flame/0011): indirect command buffers are not bridged (metal2vulkan has them, indirect_command_buffer.rs; this frontend
// makes none: newIndirectCommandBufferWithDescriptor: answers nil), so an execution has nothing to run: skipped, logged once.
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)icb withRange:(NSRange)range {
 (void)icb;(void)range;noteSkipped(@"executeCommandsInBuffer:withRange: (indirect command buffers are not bridged)",true);
}
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)icb indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 (void)icb;(void)b;(void)o;noteSkipped(@"executeCommandsInBuffer:indirectBuffer: (indirect command buffers are not bridged)",true);
}
- (void)offset:(NSUInteger)offset index:(NSUInteger)index stage:(uint32_t)stage {
 [self check:nmb_encoder_set_buffer_offset(_handle,stage,offset,(uint32_t)index) what:"setBufferOffset"];
}
@end

@interface NBComputeEncoder : NBEncoder {
 BOOL _skipDispatches;
}
@end
@implementation NBComputeEncoder
- (MTLDispatchType)dispatchType {return MTLDispatchTypeSerial;}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state {
 if(![(id)state isKindOfClass:[NBComputePipeline class]]){_skipDispatches=YES;noteSkipped(state?@"foreign compute pipeline":@"nil compute pipeline",false);return;}
 if(!nmb_compute_set_pipeline(self.handle,[(NBComputePipeline *)state handle])) {
  _skipDispatches=YES;noteSkipped([@"setComputePipelineState: " stringByAppendingString:lastError()],false);return;
 }
 _skipDispatches=NO;
}
- (bool)dispatchAllowed {
 if(_skipDispatches)noteSkipped(@"dispatch after a refused compute pipeline",true);
 return !_skipDispatches;
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:0];}
- (void)setBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:0];}
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:0];
}
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:0];}
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:0];}
- (void)setTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self texture:t[k] index:r.location+k stage:0];
}
- (void)setSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:0];}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:0];
}
- (void)setSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {[self lodClampMin:lo max:hi];[self sampler:s index:i stage:0];}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++){[self lodClampMin:lo[k] max:hi[k]];[self sampler:s[k] index:r.location+k stage:0];}
}
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
 [self check:nmb_compute_set_threadgroup_memory(self.handle,(uint32_t)n,(uint32_t)i) what:"setThreadgroupMemoryLength"];
}
- (void)dispatch:(MTLSize)size group:(MTLSize)group threads:(bool)threads {
 gDispatches++;self.commandBuffer->encodedWork.dispatches++;
 if(![self dispatchAllowed])return;
 const uint64_t s[3]={size.width,size.height,size.depth},g[3]={group.width,group.height,group.depth};
 if(!nmb_compute_dispatch(self.handle,s,g,threads))
  noteSkipped([@"dispatch: " stringByAppendingString:lastError()],true);
}
- (void)dispatchThreads:(MTLSize)t threadsPerThreadgroup:(MTLSize)g {[self dispatch:t group:g threads:true];}
- (void)dispatchThreadgroups:(MTLSize)t threadsPerThreadgroup:(MTLSize)g {[self dispatch:t group:g threads:false];}
// NegroniMetal (flame/0011): metal2vulkan reads the MTLDispatchThreadgroupsIndirectArguments once the work before it completed.
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o threadsPerThreadgroup:(MTLSize)g {
 gDispatches++;self.commandBuffer->encodedWork.dispatches++;
 if(![(id)b isKindOfClass:[NBBuffer class]]){noteSkipped(@"dispatchThreadgroupsWithIndirectBuffer: foreign or nil buffer",true);return;}
 [self own:b];
 if(![self dispatchAllowed])return;
 const uint64_t per[3]={g.width,g.height,g.depth};
 if(!nmb_compute_dispatch_indirect(self.handle,[(NBBuffer *)b handle],o,per))
  noteSkipped([@"dispatchThreadgroupsWithIndirectBuffer: " stringByAppendingString:lastError()],true);
}
- (void)memoryBarrierWithScope:(MTLBarrierScope)s {(void)s;}
- (void)setVisibleFunctionTable:(id)table atBufferIndex:(NSUInteger)i {(void)table;(void)i;noteSkipped(@"visible function tables not supported",true);}
// NegroniMetal (flame/0012): MetalPerformanceShaders (20H392 MPSCore selector references) also sends these three; the runtime
// orders compute work itself (a barrier is a no-op here, like memoryBarrierWithScope:), has no imageblocks and no stage-in region.
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])resources count:(NSUInteger)count {(void)resources;(void)count;}
- (void)setImageblockWidth:(NSUInteger)width height:(NSUInteger)height {(void)width;(void)height;}
- (void)setStageInRegion:(MTLRegion)region {(void)region;}
@end

@interface NBRenderEncoder : NBEncoder {
 BOOL _skipDraws;   // NegroniMetal: the last pipeline setting was refused, so the runtime still holds the one before
}
@end
@implementation NBRenderEncoder
// NegroniMetal (Chlorophyll docs/FIXES.md "Black or grey wallpaper", MIT): one refused draw failed the whole command buffer, so the rest of
// the frame was never drawn. A refused (or nil) render pipeline and a refused draw are now skipped and logged once; the command buffer goes
// on. The runtime records nothing for a refused draw and keeps the previous state for a refused pipeline (metal2vulkan-runtime render.rs),
// so the draws after a refused pipeline are skipped too, until a pipeline is accepted.
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)state {
 if(![(id)state isKindOfClass:[NBRenderPipeline class]]){_skipDraws=YES;noteSkipped(state?@"foreign render pipeline":@"nil render pipeline",false);return;}
 if(!nmb_render_set_pipeline(self.handle,[(NBRenderPipeline *)state handle])) {
  _skipDraws=YES;noteSkipped([@"setRenderPipelineState: " stringByAppendingString:lastError()],false);return;
 }
 _skipDraws=NO;
 self.h3Tag=[(NBRenderPipeline *)state h3Tag];
 if(self.h3Tag && h3TagLog(self.h3Tag,0,40))NBLOG(@"HD3 pipe %@",self.h3Tag);
}
- (bool)drawAllowed {
 if(_skipDraws)noteSkipped(@"draw after a refused render pipeline",true);
 return !_skipDraws;
}
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:1];}
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:2];}
- (void)setVertexBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:1];}
- (void)setFragmentBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:2];}
- (void)setVertexBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:1];
}
- (void)setFragmentBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:2];
}
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:1];}
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:2];}
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:1];}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:2];}
- (void)setFragmentTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self texture:t[k] index:r.location+k stage:2];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:1];}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:2];}
// NegroniMetal (flame/0015): the range and LOD-clamp forms (WebKit's ANGLE: setFragmentSamplerState:lodMinClamp:lodMaxClamp:atIndex: on
// every sampler bind; an unimplemented one was an NSInvalidArgumentException that ended the GPU process) and the late store actions
// (ANGLE begins every pass with MTLStoreActionUnknown and decides at endEncoding).
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:1];
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:2];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {[self lodClampMin:lo max:hi];[self sampler:s index:i stage:1];}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {[self lodClampMin:lo max:hi];[self sampler:s index:i stage:2];}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++){[self lodClampMin:lo[k] max:hi[k]];[self sampler:s[k] index:r.location+k stage:1];}
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++){[self lodClampMin:lo[k] max:hi[k]];[self sampler:s[k] index:r.location+k stage:2];}
}
- (void)setColorStoreAction:(MTLStoreAction)a atIndex:(NSUInteger)i {[self check:nmb_render_set_color_store_action(self.handle,a,(uint32_t)i) what:"setColorStoreAction"];}
- (void)setDepthStoreAction:(MTLStoreAction)a {[self check:nmb_render_set_depth_store_action(self.handle,a) what:"setDepthStoreAction"];}
- (void)setStencilStoreAction:(MTLStoreAction)a {[self check:nmb_render_set_stencil_store_action(self.handle,a) what:"setStencilStoreAction"];}
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)o atIndex:(NSUInteger)i {(void)o;(void)i;}   // custom sample positions: not carried
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)o {(void)o;}
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)o {(void)o;}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)state {
 if(state && ![(id)state isKindOfClass:[NBDepthStencil class]]){[self.commandBuffer refuse:@"foreign depth/stencil state"];return;}
 [self check:nmb_render_set_depth_stencil(self.handle,state?[(NBDepthStencil *)state handle]:nullptr) what:"setDepthStencilState"];
}
- (void)setDepthClipMode:(MTLDepthClipMode)depthClipMode {(void)depthClipMode;}
- (void)setViewport:(MTLViewport)v {
 const double values[6]={v.originX,v.originY,v.width,v.height,v.znear,v.zfar};
 [self check:nmb_render_set_viewport(self.handle,values) what:"setViewport"];
}
- (void)setScissorRect:(MTLScissorRect)r {
 const uint64_t values[4]={r.x,r.y,r.width,r.height};
 [self check:nmb_render_set_scissor(self.handle,values) what:"setScissorRect"];
}
// The runtime takes cull mode, winding and fill mode together; this encoder keeps Metal's defaults until each is set.
- (void)raster {
 NSNumber *cull=objc_getAssociatedObject(self,"cull"),*winding=objc_getAssociatedObject(self,"winding"),*fill=objc_getAssociatedObject(self,"fill");
 [self check:nmb_render_set_raster(self.handle,cull.unsignedLongLongValue,winding.unsignedLongLongValue,fill.unsignedLongLongValue) what:"raster state"];
}
- (void)setCullMode:(MTLCullMode)m {objc_setAssociatedObject(self,"cull",@(m),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setFrontFacingWinding:(MTLWinding)w {objc_setAssociatedObject(self,"winding",@(w),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setTriangleFillMode:(MTLTriangleFillMode)f {objc_setAssociatedObject(self,"fill",@(f),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
 [self check:nmb_render_set_depth_bias(self.handle,bias,slope,clamp) what:"setDepthBias"];
}
- (void)setLineWidth:(float)width {[self check:nmb_render_set_line_width(self.handle,width) what:"setLineWidth"];}
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset {
 [self check:nmb_render_set_visibility_mode(self.handle,mode,offset) what:"setVisibilityResultMode"];
}
- (void)setFragmentTexture:(id<MTLTexture>)t atTextureIndex:(NSUInteger)ti samplerState:(id<MTLSamplerState>)s atSamplerIndex:(NSUInteger)si {
 [self texture:t index:ti stage:2];[self sampler:s index:si stage:2];
}
// Tile shaders and imageblock tile memory (Apple GPU families 4 and up) are not offered: supportsTileShaders answers no, and a call that
// reaches one anyway fails its command buffer.
- (NSUInteger)tileWidth {return 0;}
- (NSUInteger)tileHeight {return 0;}
- (void)setTileTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {(void)t;(void)i;noteSkipped(@"tile shaders not supported",false);}
- (void)setTileBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {(void)b;(void)o;(void)i;noteSkipped(@"tile shaders not supported",true);}
- (void)setTileSamplerState:(id<MTLSamplerState>)st atIndex:(NSUInteger)i {(void)st;(void)i;noteSkipped(@"tile shaders not supported",true);}
- (void)setPointSize:(float)size {(void)size;}
- (void)setViewports:(const MTLViewport *)v count:(NSUInteger)c {if(v && c)[self setViewport:v[0]];}
- (void)setScissorRects:(const MTLScissorRect *)r count:(NSUInteger)c {if(r && c)[self setScissorRect:r[0]];}
- (void)memoryBarrierWithScope:(MTLBarrierScope)b afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {(void)b;(void)after;(void)before;}
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)c afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {(void)r;(void)c;(void)after;(void)before;}
- (void)setFragmentVisibleFunctionTable:(id)table atBufferIndex:(NSUInteger)i {(void)table;(void)i;noteSkipped(@"visible function tables not supported",true);}
- (void)setTileBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {(void)p;(void)n;(void)i;noteSkipped(@"tile shaders not supported",false);}
- (void)dispatchThreadsPerTile:(MTLSize)size {(void)size;noteSkipped(@"tile shaders not supported",false);}
- (void)dispatchThreadsPerTile:(MTLSize)size inRegion:(MTLRegion)region {(void)size;(void)region;noteSkipped(@"tile shaders not supported",false);}
- (void)setStencilReferenceValue:(uint32_t)v {[self check:nmb_render_set_stencil_reference(self.handle,v,v) what:"setStencilReferenceValue"];}
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b {
 [self check:nmb_render_set_stencil_reference(self.handle,f,b) what:"setStencilReferenceValues"];
}
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a {
 const float c[4]={r,g,b,a};[self check:nmb_render_set_blend_color(self.handle,c) what:"setBlendColor"];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i baseInstance:(NSUInteger)b {
 gDraws++;self.commandBuffer->encodedWork.draws++;
 if(![self drawAllowed])return;
 if(self.h3Tag && h3TagLog(self.h3Tag,1,40))NBLOG(@"HD3 draw %@ n=%lu t0=%@ b0=%@",self.h3Tag,(unsigned long)n,self.h3TexDesc?:@"-",self.h3BufDesc?:@"-");
 if(!nmb_render_draw(self.handle,t,(uint32_t)s,(uint32_t)n,(uint32_t)i,(uint32_t)b))noteSkipped([@"drawPrimitives: " stringByAppendingString:lastError()],true);
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i {
 [self drawPrimitives:t vertexStart:s vertexCount:n instanceCount:i baseInstance:0];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n {
 [self drawPrimitives:t vertexStart:s vertexCount:n instanceCount:1 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)i baseVertex:(NSInteger)v baseInstance:(NSUInteger)bi {
 gDraws++;self.commandBuffer->encodedWork.draws++;
 if(![(id)b isKindOfClass:[NBBuffer class]]){noteSkipped(b?@"drawIndexedPrimitives: foreign index buffer":@"drawIndexedPrimitives: nil index buffer",true);return;}
 [self.commandBuffer.resourceOwners addObject:b];
 if(![self drawAllowed])return;
 if(!nmb_render_draw_indexed(self.handle,t,(uint32_t)n,k,[(NBBuffer *)b handle],o,(uint32_t)i,(int32_t)v,(uint32_t)bi))
  noteSkipped([@"drawIndexedPrimitives: " stringByAppendingString:lastError()],true);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)i {
 [self drawIndexedPrimitives:t indexCount:n indexType:k indexBuffer:b indexBufferOffset:o instanceCount:i baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o {
 [self drawIndexedPrimitives:t indexCount:n indexType:k indexBuffer:b indexBufferOffset:o instanceCount:1 baseVertex:0 baseInstance:0];
}
// NegroniMetal (flame/0011): indirect draws (MTLDrawPrimitivesIndirectArguments / MTLDrawIndexedPrimitivesIndirectArguments) through
// metal2vulkan's GPU-side draws (render.rs draw_primitives_indirect).
- (void)drawPrimitives:(MTLPrimitiveType)t indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 gDraws++;self.commandBuffer->encodedWork.draws++;
 if(![(id)b isKindOfClass:[NBBuffer class]]){noteSkipped(@"drawPrimitives:indirectBuffer: foreign or nil buffer",true);return;}
 [self own:b];
 if(![self drawAllowed])return;
 if(!nmb_render_draw_indirect(self.handle,t,[(NBBuffer *)b handle],o))noteSkipped([@"drawPrimitives:indirectBuffer: " stringByAppendingString:lastError()],true);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)ib indexBufferOffset:(NSUInteger)io
               indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 gDraws++;self.commandBuffer->encodedWork.draws++;
 if(![(id)ib isKindOfClass:[NBBuffer class]] || ![(id)b isKindOfClass:[NBBuffer class]]){
  noteSkipped(@"drawIndexedPrimitives:indirectBuffer: foreign or nil buffer",true);return;
 }
 [self own:ib];[self own:b];
 if(![self drawAllowed])return;
 if(!nmb_render_draw_indexed_indirect(self.handle,t,k,[(NBBuffer *)ib handle],io,[(NBBuffer *)b handle],o))
  noteSkipped([@"drawIndexedPrimitives:indirectBuffer: " stringByAppendingString:lastError()],true);
}
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages {[self fence:fence stages:stages update:true];}
- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages {[self fence:fence stages:stages update:false];}
@end

@interface NBBlitEncoder : NBEncoder
@end
@implementation NBBlitEncoder
// The arguments are passed as a plain array: an NSArray literal raises on a nil element, and a nil resource (a refused allocation) must fail the
// command buffer like any invalid argument, not abort the host process.
#define NB_OBJECTS(...) ((__unsafe_unretained id[]){__VA_ARGS__})
- (bool)buffers:(__unsafe_unretained id *)objects count:(size_t)count {
 for(size_t i=0;i<count;i++)if(![objects[i] isKindOfClass:[NBBuffer class]]){[self.commandBuffer refuse:@"missing or foreign blit buffer"];return false;}
 for(size_t i=0;i<count;i++)[self.commandBuffer.resourceOwners addObject:objects[i]];
 return true;
}
- (bool)textures:(__unsafe_unretained id *)objects count:(size_t)count {
 for(size_t i=0;i<count;i++) {
  id o=objects[i];
  if(![o isKindOfClass:[NBTexture class]]){[self.commandBuffer refuse:@"missing or foreign blit texture"];return false;}
  [self.commandBuffer.resourceOwners addObject:o];
  if([(NBTexture *)o surface])[self.commandBuffer.surfaces addObject:o];
 }
 return true;
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)so toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)dO size:(NSUInteger)n {
 if(![self buffers:NB_OBJECTS(s,d) count:2])return;
 [self check:nmb_blit_copy_buffer(self.handle,[(NBBuffer *)s handle],so,[(NBBuffer *)d handle],dO,n) what:"copyFromBuffer:toBuffer:"];
}
- (void)fillBuffer:(id<MTLBuffer>)b range:(NSRange)r value:(uint8_t)v {
 if(![self buffers:NB_OBJECTS(b) count:1])return;
 [self check:nmb_blit_fill_buffer(self.handle,[(NBBuffer *)b handle],r.location,r.location+r.length,v) what:"fillBuffer"];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
              toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl destinationOrigin:(MTLOrigin)dO {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 [self.commandBuffer wroteTexture:d];
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self check:nmb_blit_copy_texture(self.handle,[(NBTexture *)s handle],ss,sl,a,size,[(NBTexture *)d handle],ds,dl,b) what:"copyFromTexture:toTexture:"];
}
// The whole-subresource range copy (the wallpaper renderer; iOS 26 aborts without it). The range is checked before anything is encoded.
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl
              toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl
              sliceCount:(NSUInteger)slices levelCount:(NSUInteger)levels {
 NSUInteger sourceSlices=s.arrayLength,destinationSlices=d.arrayLength;
 if(s.textureType==MTLTextureTypeCube || s.textureType==MTLTextureTypeCubeArray)sourceSlices*=6;
 if(d.textureType==MTLTextureTypeCube || d.textureType==MTLTextureTypeCubeArray)destinationSlices*=6;
 if(ss>sourceSlices || slices>sourceSlices-ss || ds>destinationSlices || slices>destinationSlices-ds ||
    sl>s.mipmapLevelCount || levels>s.mipmapLevelCount-sl || dl>d.mipmapLevelCount || levels>d.mipmapLevelCount-dl ||
    s.pixelFormat!=d.pixelFormat || s.sampleCount!=d.sampleCount) {[self.commandBuffer refuse:@"invalid texture copy subresource range"];return;}
 for(NSUInteger level=0;level<levels;level++) {
  const NSUInteger a=sl+level,b=dl+level;
  if(MAX(s.width>>a,(NSUInteger)1)!=MAX(d.width>>b,(NSUInteger)1) || MAX(s.height>>a,(NSUInteger)1)!=MAX(d.height>>b,(NSUInteger)1) ||
     MAX(s.depth>>a,(NSUInteger)1)!=MAX(d.depth>>b,(NSUInteger)1)) {[self.commandBuffer refuse:@"texture copy mip dimensions differ"];return;}
 }
 for(NSUInteger slice=0;slice<slices;slice++)for(NSUInteger level=0;level<levels;level++) {
  const NSUInteger a=sl+level;
  const MTLSize size=MTLSizeMake(MAX(s.width>>a,(NSUInteger)1),MAX(s.height>>a,(NSUInteger)1),MAX(s.depth>>a,(NSUInteger)1));
  [self copyFromTexture:s sourceSlice:ss+slice sourceLevel:a sourceOrigin:MTLOriginMake(0,0,0) sourceSize:size
              toTexture:d destinationSlice:ds+slice destinationLevel:dl+level destinationOrigin:MTLOriginMake(0,0,0)];
 }
}
- (void)copyFromTexture:(id<MTLTexture>)s toTexture:(id<MTLTexture>)d {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 const NSUInteger levels=MIN(s.mipmapLevelCount,d.mipmapLevelCount),slices=MIN(s.arrayLength,d.arrayLength);
 for(NSUInteger slice=0;slice<slices;slice++)for(NSUInteger level=0;level<levels;level++) {
  MTLSize size=MTLSizeMake(MAX(s.width>>level,(NSUInteger)1),MAX(s.height>>level,(NSUInteger)1),MAX(s.depth>>level,(NSUInteger)1));
  [self copyFromTexture:s sourceSlice:slice sourceLevel:level sourceOrigin:MTLOriginMake(0,0,0) sourceSize:size toTexture:d destinationSlice:slice
       destinationLevel:level destinationOrigin:MTLOriginMake(0,0,0)];
 }
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image
            sourceSize:(MTLSize)z toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level
     destinationOrigin:(MTLOrigin)dO {
 if(![self buffers:NB_OBJECTS(s) count:1] || ![self textures:NB_OBJECTS(d) count:1])return;
 [self.commandBuffer wroteTexture:d];
 const uint64_t size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self check:nmb_blit_buffer_to_texture(self.handle,[(NBBuffer *)s handle],o,row,image,size,[(NBTexture *)d handle],slice,level,b) what:"copyFromBuffer:toTexture:"];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
               toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image {
 if(![self textures:NB_OBJECTS(s) count:1] || ![self buffers:NB_OBJECTS(d) count:1])return;
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth};
 [self check:nmb_blit_texture_to_buffer(self.handle,[(NBTexture *)s handle],slice,level,a,size,[(NBBuffer *)d handle],o,row,image) what:"copyFromTexture:toBuffer:"];
}
// NegroniMetal (flame/0011): the options: forms (WebGPU names copyFromBuffer:...toTexture:...options:).
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image
            sourceSize:(MTLSize)z toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level
     destinationOrigin:(MTLOrigin)dO options:(MTLBlitOption)options {
 if(![self buffers:NB_OBJECTS(s) count:1] || ![self textures:NB_OBJECTS(d) count:1])return;
 [self.commandBuffer wroteTexture:d];
 const uint64_t size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self check:nmb_blit_buffer_to_texture_options(self.handle,[(NBBuffer *)s handle],o,row,image,size,[(NBTexture *)d handle],slice,level,b,options)
        what:"copyFromBuffer:toTexture:options:"];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
               toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image
                options:(MTLBlitOption)options {
 if(![self textures:NB_OBJECTS(s) count:1] || ![self buffers:NB_OBJECTS(d) count:1])return;
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth};
 [self check:nmb_blit_texture_to_buffer_options(self.handle,[(NBTexture *)s handle],slice,level,a,size,[(NBBuffer *)d handle],o,row,image,options)
        what:"copyFromTexture:toBuffer:options:"];
}
- (void)generateMipmapsForTexture:(id<MTLTexture>)t {
 if(![self textures:NB_OBJECTS(t) count:1])return;
 [self.commandBuffer wroteTexture:t];
 [self check:nmb_blit_generate_mipmaps(self.handle,[(NBTexture *)t handle]) what:"generateMipmapsForTexture"];
}
- (void)synchronizeResource:(id<MTLResource>)r {(void)r;}
@end

static void completed(void *context);
static void scheduled(void *context);
@implementation NBCommandBuffer
- (instancetype)init {
 if((self=[super init])){_scheduledHandlers=[NSMutableArray array];_completedHandlers=[NSMutableArray array];_presentedHandlers=[NSMutableArray array];_presents=[NSMutableArray array];_surfaces=[NSMutableSet set];_writtenSurfaces=[NSMutableSet set];_resourceOwners=[NSMutableSet set];_handlers=dispatch_group_create();_schedulingHandlers=dispatch_group_create();}
 if(self){createdUs=nowUs();gLiveCommandBuffers++;}
 return self;
}
- (void)dealloc {gLiveCommandBuffers--;nmb_command_buffer_release(_handle);}
- (id<MTLCommandQueue>)commandQueue {return (id<MTLCommandQueue>)_queue;}
- (BOOL)retainedReferences {return YES;}
// Darwin24/25 QuartzCore calls this private command-buffer SPI before encoding
// (CA::OGL::MetalContext::start_command_buffer): encoding v28@0:8r^I16I24, a const
// uint32_t array and a uint32_t count, not NSUInteger. A missing selector made
// backboardd throw NSInvalidArgumentException (boot 482/483).
- (void)setResponsibleTaskIDs:(const uint32_t *)identities count:(uint32_t)count {
 if(self.committed || (count && !identities) || count>4096) {
  [self refuse:@"invalid responsible task attribution list"];return;
 }
 self.responsibleTaskIDs=count?[NSData dataWithBytes:identities length:size_t(count)*sizeof(*identities)]:nil;
}
// Protected content is not supported (the runtime's AppleOnlyCall::SetProtectionOptions takes Metal's default only): any other option fails
// the command buffer.
- (uint64_t)protectionOptions {return 0;}
- (void)setProtectionOptions:(uint64_t)options {if(options)[self refuse:[NSString stringWithFormat:@"protection options 0x%llx",options]];}
- (void)wroteTexture:(id)texture {
 IOSurfaceRef surface=[texture isKindOfClass:[NBTexture class]]?[(NBTexture *)texture surface]:nullptr;
 if(surface)[_writtenSurfaces addObject:(__bridge id)surface];
}
- (void)refuse:(NSString *)what {
 if(!self.encodeFailure){self.encodeFailure=what;NBLOG(@"native-metal: command buffer refused: %@",what);}
}
- (void)presentDrawable:(id<MTLDrawable>)drawable {
 if(!drawable)return;
 [_presents addObject:@[ (id)drawable, @0.0, @0.0 ]];
 if([(id)drawable respondsToSelector:@selector(texture)]) {
  id tex = [(id)drawable texture];
  if(tex)[self wroteTexture:tex];
 }
}
- (void)presentDrawable:(id<MTLDrawable>)drawable atTime:(CFTimeInterval)presentationTime {
 if(!drawable)return;
 [_presents addObject:@[ (id)drawable, @(presentationTime), @0.0 ]];
 if([(id)drawable respondsToSelector:@selector(texture)]) {
  id tex = [(id)drawable texture];
  if(tex)[self wroteTexture:tex];
 }
}
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)duration {
 if(!drawable)return;
 [_presents addObject:@[ (id)drawable, @0.0, @(duration) ]];
 if([(id)drawable respondsToSelector:@selector(texture)]) {
  id tex = [(id)drawable texture];
  if(tex)[self wroteTexture:tex];
 }
}
- (void)presentDrawable:(id<MTLDrawable>)drawable options:(NSDictionary *)options {
 (void)options;
 [self presentDrawable:drawable];
}
- (void)addPresentedHandler:(MTLCommandBufferHandler)block {
 if(block)@synchronized(self){[_presentedHandlers addObject:[block copy]];}
}
- (NSMutableDictionary *)userDictionary {
 if(!_userDictionary)_userDictionary=[NSMutableDictionary new];
 return _userDictionary;
}
- (NSArray<MTLCommandBufferHandler> *)presentedHandlers {
 @synchronized(self){return [_presentedHandlers copy];}
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDescriptor:(id)d {
 (void)d;return [self computeCommandEncoder];
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoderWithDescriptor:(id)d {
 (void)d;return [self blitCommandEncoder];
}
- (MTLCommandBufferStatus)status {
 if(self.failedLocally)return MTLCommandBufferStatusError;
 return (MTLCommandBufferStatus)nmb_command_buffer_status(_handle);
}
- (NSError *)error {
 if(self.failedLocally)return nbError(self.encodeFailure);
 if(self.status!=MTLCommandBufferStatusError)return nil;
 char text[512]={};nmb_command_buffer_error(_handle,text,sizeof text);
 return nbError([NSString stringWithUTF8String:text]);
}
// Debug groups and cache hints name work for tools and the driver's caches; they change nothing the GPU computes here.
- (void)pushDebugGroup:(NSString *)name {(void)name;}
- (void)popDebugGroup {}
- (void)encodeCacheHintTag:(uint64_t)tag resourceGroups:(const id __unsafe_unretained [])groups count:(NSUInteger)count {(void)tag;(void)groups;(void)count;}
- (void)encodeCacheHintFinalize:(uint64_t)tag resourceGroups:(const id __unsafe_unretained [])groups count:(NSUInteger)count {(void)tag;(void)groups;(void)count;}
// The kernel driver's own submission times are not recorded: 0 is Metal's answer where they are unavailable.
- (CFTimeInterval)kernelStartTime {return 0;}
- (CFTimeInterval)kernelEndTime {return 0;}
- (BOOL)commitAndWaitUntilSubmitted {[(id<MTLCommandBuffer>)self commit];[self waitUntilScheduled];return !self.failedLocally;}
- (CFTimeInterval)GPUStartTime {return nmb_command_buffer_gpu_time(_handle,false);}
- (CFTimeInterval)GPUEndTime {return nmb_command_buffer_gpu_time(_handle,true);}
- (id)encoder:(NBEncoder *)encoder handle:(NmbEncoder *)handle what:(NSString *)what {
 if(self.committed){[self refuse:[what stringByAppendingString:@" after commit"]];return nil;}
 if(!handle){[self refuse:[NSString stringWithFormat:@"%@: %@",what,lastError()]];return nil;}
 encoder.handle=handle;encoder.commandBuffer=self;return encoder;
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
 return [self encoder:[NBComputeEncoder new] handle:self.committed?nullptr:nmb_compute_encoder_new(_handle) what:@"computeCommandEncoder"];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDispatchType:(MTLDispatchType)type {
 if(type!=MTLDispatchTypeSerial){[self refuse:@"concurrent compute dispatch"];return nil;}
 return [self computeCommandEncoder];
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
 gBlits++;encodedWork.blits++;
 return [self encoder:[NBBlitEncoder new] handle:self.committed?nullptr:nmb_blit_encoder_new(_handle) what:@"blitCommandEncoder"];
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
 NmbRenderPassDescriptor pass={};
 {
  id<MTLTexture> first=d.colorAttachments[0].texture;
  if(first) {
   const uint64_t pixels=(uint64_t)first.width*first.height;
   gPasses++;gPassPixels+=pixels;encodedWork.passes++;encodedWork.pixels+=pixels;
   uint64_t seen=gBiggestPass.load();while(pixels>seen && !gBiggestPass.compare_exchange_weak(seen,pixels)){}
   if(pixels>=2000000)gFullScreenPasses++;
  }
 }
 auto attachment=[&](MTLRenderPassAttachmentDescriptor *a,NmbPassAttachment &out)->bool {
  if(!a.texture)return true;
  if(![(id)a.texture isKindOfClass:[NBTexture class]])return false;
  NBTexture *texture=(NBTexture *)a.texture;if(texture.surface){[_surfaces addObject:texture];[_writtenSurfaces addObject:(__bridge id)texture.surface];}
  [_resourceOwners addObject:texture];
  out.texture=texture.handle;out.level=a.level;out.slice=a.slice;out.depth_plane=a.depthPlane;out.load=a.loadAction;out.store=a.storeAction;
  // NegroniMetal (flame/0015): the multisample resolve target goes to the runtime with the attachment (before: dropped, and a resolving
  // store action was then refused as ResolveWithoutTexture). WebKit's ANGLE resolves its MSAA WebGL framebuffer (color + depth) this way.
  out.resolve_texture=nullptr;out.resolve_level=out.resolve_slice=out.resolve_depth_plane=0;
  if(a.resolveTexture) {
   if(![(id)a.resolveTexture isKindOfClass:[NBTexture class]])return false;
   NBTexture *resolve=(NBTexture *)a.resolveTexture;
   if(resolve.surface){[_surfaces addObject:resolve];[_writtenSurfaces addObject:(__bridge id)resolve.surface];}
   [_resourceOwners addObject:resolve];
   out.resolve_texture=resolve.handle;out.resolve_level=a.resolveLevel;out.resolve_slice=a.resolveSlice;out.resolve_depth_plane=a.resolveDepthPlane;
  }
  return true;
 };
 for(unsigned i=0;i<8;i++) {
  MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
  if(!attachment(c,pass.colors[i])){[self refuse:@"foreign color attachment"];return nil;}
  pass.colors[i].clear[0]=c.clearColor.red;pass.colors[i].clear[1]=c.clearColor.green;pass.colors[i].clear[2]=c.clearColor.blue;pass.colors[i].clear[3]=c.clearColor.alpha;
  // NegroniMetal (Chlorophyll src/bgmtl.m BGMTLRenderEncoder, MIT): DontCare promises undefined contents, but CoreAnimation builds its
  // rounded-corner masks in DontCare attachments and blends into texels it never wrote, which Apple GPUs start cleared to zero (else: dark
  // wedges at widget and dock corners). Colour attachments that are not IOSurfaces (masks, intermediates) start cleared to zero; IOSurface
  // framebuffers are redrawn whole, and a clear there would cost every frame. With Turnip a DontCare load is the same risk in GMEM [I].
  if(c.texture && c.loadAction==MTLLoadActionDontCare && ![(NBTexture *)c.texture surface]) {
   pass.colors[i].load=MTLLoadActionClear;
   pass.colors[i].clear[0]=pass.colors[i].clear[1]=pass.colors[i].clear[2]=pass.colors[i].clear[3]=0;
  }
 }
 if(!attachment(d.depthAttachment,pass.depth) || !attachment(d.stencilAttachment,pass.stencil)){[self refuse:@"foreign depth/stencil attachment"];return nil;}
 pass.depth.clear[0]=d.depthAttachment.clearDepth;pass.stencil.clear[0]=d.stencilAttachment.clearStencil;
 pass.width=d.renderTargetWidth;pass.height=d.renderTargetHeight;pass.array_length=d.renderTargetArrayLength;pass.samples=d.defaultRasterSampleCount;
 if(d.visibilityResultBuffer) {
  if(![(id)d.visibilityResultBuffer isKindOfClass:[NBBuffer class]]){[self refuse:@"foreign visibility result buffer"];return nil;}
  [_resourceOwners addObject:d.visibilityResultBuffer];
  pass.visibility=[(NBBuffer *)d.visibilityResultBuffer handle];
 }
 return [self encoder:[NBRenderEncoder new] handle:self.committed?nullptr:nmb_render_encoder_new(_handle,&pass) what:@"renderCommandEncoder"];
}
- (void)addScheduledHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_scheduledHandlers addObject:[block copy]];}}
- (void)addCompletedHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_completedHandlers addObject:[block copy]];}}
- (void)enqueue {}
- (void)event:(id<MTLEvent>)event value:(uint64_t)value signal:(bool)signal {
 if(![(id)event isKindOfClass:[NBEvent class]]){[self refuse:@"foreign event"];return;}
 if([(id)event isKindOfClass:[NBSharedEvent class]] && [(NBSharedEvent *)event imported] && !signal)return;   // the client presents after its GPU work ended
 if(self.committed){[self refuse:@"event encoded after commit"];return;}
 NmbEvent *handle=[(NBEvent *)event handle];
 if(!(signal?nmb_command_buffer_signal_event(_handle,handle,value):nmb_command_buffer_wait_event(_handle,handle,value)))
  [self refuse:[NSString stringWithFormat:@"%s: %@",signal?"encodeSignalEvent":"encodeWaitForEvent",lastError()]];
}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value {[self event:event value:value signal:true];}
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value {[self event:event value:value signal:false];}
// The runtime has submitted the work. Deliver scheduling without waiting for GPU completion.
- (void)didSchedule {
 {
  const uint64_t took=nowUs()-self.committedUs;
  std::lock_guard<std::mutex> lock(gCommitLock);
  CommitRecord &r=gCommitRing[self.commitIndex%32];
  if(r.index==self.commitIndex)r.scheduledUs=took;
 }
 NSArray *handlers;
 @synchronized(self){
  _schedulingDelivered=YES;handlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];
 }
 void (^run)(void)=^{
  for(MTLCommandBufferHandler block in handlers)block((id<MTLCommandBuffer>)self);
  dispatch_group_leave(self->_schedulingHandlers);
 };
 // Run on the runtime's scheduled-handler thread, preserving its ordering and own-wait
 // deadlock checks. The queue's completionQueue routes completed handlers only.
 run();
}
// After completion (or a refusal): invalidate the CPU's view of imported surfaces, then completed handlers, once.
- (void)finish {
 flushSurfaces(_surfaces);
 // NegroniMetal (Chlorophyll src/bgmtl.m bgCompleteFrom:, MIT): a GPU write does not move an IOSurface's seed, but consumers cache by it
 // (a compositor re-uploads a surface it copied only when the seed moved; Bergamota's CAMetalLayer drawables showed the frame of one cycle
 // earlier). A write lock and unlock is the defined way to bump the seed. Before the completed handlers, so the consumer that a handler
 // notifies sees the new seed. Not in backboardd (its surfaces are its own framebuffers, which the CPU never reads), not after a local
 // refusal (nothing was written).
 if(gSeedBump && !self.failedLocally)
  for(id surface in _writtenSurfaces){IOSurfaceLock((__bridge IOSurfaceRef)surface,0,nullptr);IOSurfaceUnlock((__bridge IOSurfaceRef)surface,0,nullptr);}
 // Actual GPU completion (or a local refusal that never submitted) is the
 // release point. A retained completed command must not pin every old frame.
 [_surfaces removeAllObjects];[_writtenSurfaces removeAllObjects];[_resourceOwners removeAllObjects];
 @synchronized(gInFlight){[gInFlight removeObject:self];}
 gInFlightBuffers--;
 for(NSArray *p in _presents) {
  id dr = p[0];
  double at = [p[1] doubleValue], after = [p[2] doubleValue];
  if(at > 0 && [dr respondsToSelector:@selector(presentAtTime:)])
   [dr presentAtTime:at];
  else if(after > 0 && [dr respondsToSelector:@selector(presentAfterMinimumDuration:)])
   [dr presentAfterMinimumDuration:after];
  else if([dr respondsToSelector:@selector(present)])
   [dr present];
 }
 [_presents removeAllObjects];
 NSArray *completedHandlers,*presentedHandlers;
 @synchronized(self){
  // A frontend refusal or a failed submission never scheduled. Unblock its waiter without inventing a scheduled event.
  if(!_schedulingDelivered){_schedulingDelivered=YES;[_scheduledHandlers removeAllObjects];dispatch_group_leave(_schedulingHandlers);}
  completedHandlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];
  presentedHandlers=[_presentedHandlers copy];[_presentedHandlers removeAllObjects];
 }
 void (^run)(void)=^{
  for(MTLCommandBufferHandler block in presentedHandlers)block((id<MTLCommandBuffer>)self);
  for(MTLCommandBufferHandler block in completedHandlers)block((id<MTLCommandBuffer>)self);
  dispatch_group_leave(self->_handlers);
 };
 dispatch_queue_t queue=_queue.completionQueue;
 if(queue)dispatch_async(queue,run);else run();
}
- (void)commit {
 if(self.committed){NBLOG(@"native-metal: commit twice");return;}
 self.committed=YES;
 self.committedUs=nowUs();
 {
  std::lock_guard<std::mutex> lock(gCommitLock);
  // Assign once under the same lock as publication. A concurrent commit cannot reuse this index.
  const uint32_t index=(uint32_t)(gCommits.fetch_add(1)+1);self.commitIndex=index;
  CommitRecord &r=gCommitRing[index%32];
  r={};r.index=index;r.committedUs=self.committedUs;r.ageUs=self.committedUs-createdUs;r.work=encodedWork;
 }
 dispatch_group_enter(_handlers);
 dispatch_group_enter(_schedulingHandlers);
 @synchronized(gInFlight){[gInFlight addObject:self];}
 gInFlightBuffers++;
 if(!self.encodeFailure) {
  flushSurfaces(_surfaces);
  // Completion owns this reference; the runtime orders the non-owning scheduled callback before it.
  void *context=(__bridge_retained void *)self;
  if(nmb_command_buffer_on_completed(_handle,completed,context) &&
     nmb_command_buffer_on_scheduled(_handle,scheduled,context) && nmb_command_buffer_commit(_handle)) {
   // NegroniMetal (flame/0005, path from flame/0013): NEGRONIMETAL_SYNC=1 or the file NMTL_DIR/sync (the host test's own directory
   // on a Mac, /var/db/negronimetal on the phone) makes every commit wait for completion.
   static int syncCommit = -1;
   if(syncCommit < 0) {
    const char *env = getenv("NEGRONIMETAL_SYNC");
    syncCommit = (env && env[0] == '1') || access(NMTL_DIR "/sync", F_OK) == 0;
   }
   if(syncCommit == 1) {
    [self waitUntilCompleted];
   }
   return;
  }
  (void)CFBridgingRelease(context);   // refused registration/commit cannot call the registered handlers
  [self refuse:[@"commit: " stringByAppendingString:lastError()]];
 }
 self.failedLocally=YES;gCommitFailures++;
 dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{[self finish];});
}
- (void)waitUntilCompleted {
 if(!self.committed)return;
 const uint64_t began=nowUs();
 if(!self.failedLocally)nmb_command_buffer_wait(_handle,0);
 dispatch_group_wait(_handlers,DISPATCH_TIME_FOREVER);
 gTimeWaitCompleted.add(began);
}
- (void)waitUntilScheduled {
 if(!self.committed)return;
 static int sync = -1;
 if(sync < 0) {
  const char *env = getenv("NEGRONIMETAL_SYNC");
  sync = (env && env[0] == '1') || access(NMTL_DIR "/sync", F_OK) == 0;
 }
 if(sync == 1) {
  [self waitUntilCompleted];
  return;
 }
 const uint64_t began=nowUs();
 if(!self.failedLocally && !nmb_command_buffer_wait_scheduled(_handle)){
  NBLOG(@"native-metal: waitUntilScheduled refused: %@",lastError());return;
 }
 dispatch_group_wait(_schedulingHandlers,DISPATCH_TIME_FOREVER);
 gTimeWaitScheduled.add(began);
}
@end
static void scheduled(void *context) {
 static int deferSched = -1;
 if(deferSched < 0) {
  const char *env = getenv("NEGRONIMETAL_DEFER_SCHEDULED");
  deferSched = (env && env[0] == '1');
 }
 if(deferSched == 1) {
  return;
 }
 [(__bridge NBCommandBuffer *)context didSchedule];
}
// The runtime's completion: the command buffer's own reference, taken at commit, is given back here.
static void completed(void *context) {
 gCompleted++;
 NBCommandBuffer *commandBuffer=(__bridge_transfer NBCommandBuffer *)context;
 {
  const uint64_t took=nowUs()-commandBuffer.committedUs;
  gTimeEncodeToCommit.count++;gTimeEncodeToCommit.total+=took;
  uint64_t seen=gTimeEncodeToCommit.slowest.load();while(took>seen && !gTimeEncodeToCommit.slowest.compare_exchange_weak(seen,took)){}
  std::lock_guard<std::mutex> lock(gCommitLock);
  CommitRecord &r=gCommitRing[commandBuffer.commitIndex%32];
  if(r.index==commandBuffer.commitIndex)r.callbackUs=took;
 }
 if(!commandBuffer.schedulingDelivered) {
  [commandBuffer didSchedule];
 }
 [commandBuffer finish];
}

@implementation NBQueue
- (void)dealloc {nmb_queue_release(_handle);}
- (id<MTLCommandBuffer>)commandBuffer {
 NmbCommandBuffer *handle=nmb_command_buffer_new(_handle);
 if(!handle){NBLOG(@"native-metal: commandBuffer refused: %@",lastError());return nil;}
 NBCommandBuffer *commandBuffer=[NBCommandBuffer new];commandBuffer.handle=handle;commandBuffer.queue=self;return (id<MTLCommandBuffer>)commandBuffer;
}
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences {return [self commandBuffer];}
- (void)setSubmissionQueue:(dispatch_queue_t)queue {(void)queue;}   // submission happens on the caller's thread here
// setCompletionQueue: is the property's setter.
// GPU priorities are not applied (one hardware queue): reported as not applied.
- (BOOL)setGPUPriority:(NSUInteger)priority {(void)priority;return NO;}
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority {(void)priority;return NO;}
// What a new Metal queue reports (MTLIOAccelCommandQueue: normal 1, background 3). RenderBox and Core Image read both before any frame.
- (NSUInteger)getGPUPriority {return 1;}
- (NSUInteger)getBackgroundGPUPriority {return 3;}
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)d {(void)d;return [self commandBuffer];}
// NegroniMetal: SPI -finish waits for every command buffer of this queue that is committed and not yet complete
- (void)finish {
 NSArray *pending;
 @synchronized(gInFlight){pending=[gInFlight allObjects];}
 for(NBCommandBuffer *commandBuffer in pending)
  if([commandBuffer isKindOfClass:[NBCommandBuffer class]] && commandBuffer.queue==self)[(id<MTLCommandBuffer>)commandBuffer waitUntilCompleted];
}
@end

// ---- the device ----
template <typename T> static T failWith(NSError **error,NSString *what,T value) {
 noteRefused(what,lastError());   // NegroniMetal (flame/0008): one log line per (what, reason); noteProblem counts every one
 if(error)*error=nbError([NSString stringWithFormat:@"%@: %@",what,lastError()]);
 return value;
}
// Which of QuartzCore's paths asked for a pipeline (int-153: every one was made synchronously on its render thread and no generic pipeline
// was ever asked for): its return addresses as offsets from its image header (header 0x189429000 in the 21H461 cache, so offset +
// 0x189429000 is the address in that image's disassembly), the global feature flags it ORs into every context's flags, and its
// CA_DISABLE_GENERIC_SHADERS, CA_FORCE_GENERIC_SHADERS and CA_DISABLE_PRECOMPILED_PIPELINES debug options (ca_debug_options +0x55..0x57,
// read only where dladdr places that address in QuartzCore).
static std::string quartzCoreCallers() {
 /* SweetMetal2 (iOS 16.7): only the return addresses into QuartzCore, as offsets from its header. UniXNU's version also read
  * MetalContext fields and debug bytes at iPadOS 17.7.11 (21H461) offsets, which mean nothing here. */
 void *frames[24];const int n=backtrace(frames,24);
 std::string out="qc";char item[32];unsigned kept=0;
 for(int i=0;i<n && kept<8;i++) {
  Dl_info info{};
  if(!dladdr(frames[i],&info) || !info.dli_fname || !strstr(info.dli_fname,"/QuartzCore"))continue;
  snprintf(item,sizeof item," %lx",(unsigned long)((uintptr_t)frames[i]-(uintptr_t)info.dli_fbase));out+=item;++kept;
 }
 return out;
}
// What a creation cost beyond its wall time (int-156: a translation the host does in 6 ms took 665 ms on the tablet, whose single core is
// as fast): this thread's CPU time (user and system, microseconds) and the task's page faults, page-ins and context switches. A creation
// whose CPU time is near its wall time computed; one whose faults are many paid the 4 KiB fault path; one far below it waited.
struct NBCost {
 uint64_t user=0,system=0;int64_t faults=0,pageins=0,switches=0;
 static NBCost now() {
  NBCost c;thread_basic_info_data_t t{};mach_msg_type_number_t n=THREAD_BASIC_INFO_COUNT;mach_port_t self=mach_thread_self();
  if(thread_info(self,THREAD_BASIC_INFO,(thread_info_t)&t,&n)==KERN_SUCCESS) {
   c.user=(uint64_t)t.user_time.seconds*1000000+t.user_time.microseconds;c.system=(uint64_t)t.system_time.seconds*1000000+t.system_time.microseconds;
  }
  mach_port_deallocate(mach_task_self(),self);
  task_events_info_data_t e{};n=TASK_EVENTS_INFO_COUNT;
  if(task_info(mach_task_self(),TASK_EVENTS_INFO,(task_info_t)&e,&n)==KERN_SUCCESS){c.faults=e.faults;c.pageins=e.pageins;c.switches=e.csw;}
  return c;
 }
 std::string since(const NBCost &b) const {
  char text[128];snprintf(text,sizeof text," cpu=%llu sys=%llu flt=%lld pin=%lld csw=%lld",(unsigned long long)(user+system-b.user-b.system),
      (unsigned long long)(system-b.system),(long long)(faults-b.faults),(long long)(pageins-b.pageins),(long long)(switches-b.switches));
  return text;
 }
};
// One journal line of a render pipeline creation begun at `began` (microseconds), `refused` its refusal or null. The label is the
// caller's name for the pipeline (QuartzCore's: its spec's encoded name).
static void journalRenderPipeline(MTLRenderPipelineDescriptor *d,uint64_t began,const char *refused,const std::string &cost) {
 if(gJournalPath.empty())return;
 const uint64_t ended=nowUs();uint64_t tid=0;pthread_threadid_np(nullptr,&tid);
 char head[256];
 snprintf(head,sizeof head,"R t=%llu tid=%llu main=%d us=%llu ok=%d samples=%lu topo=%lu ds=%lu/%lu",(unsigned long long)((began-gJournalBegan)/1000),
     (unsigned long long)tid,pthread_main_np(),(unsigned long long)(ended-began),refused?0:1,(unsigned long)d.rasterSampleCount,
     (unsigned long)d.inputPrimitiveTopology,(unsigned long)d.depthAttachmentPixelFormat,(unsigned long)d.stencilAttachmentPixelFormat);
 std::string line=head;
 line+=cost;
 line+=" label=";line+=d.label.length?d.label.UTF8String:"-";
 for(unsigned i=0;i<8;i++) {
  MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];if(a.pixelFormat==MTLPixelFormatInvalid)continue;
  snprintf(head,sizeof head," c%u=%lu:%lu:%d:%lu:%lu:%lu:%lu:%lu:%lu",i,(unsigned long)a.pixelFormat,(unsigned long)a.writeMask,(int)a.blendingEnabled,
      (unsigned long)a.sourceRGBBlendFactor,(unsigned long)a.destinationRGBBlendFactor,(unsigned long)a.rgbBlendOperation,(unsigned long)a.sourceAlphaBlendFactor,
      (unsigned long)a.destinationAlphaBlendFactor,(unsigned long)a.alphaBlendOperation);
  line+=head;
 }
 if(MTLVertexDescriptor *v=d.vertexDescriptor)for(unsigned i=0;i<31;i++) {
  MTLVertexAttributeDescriptor *a=v.attributes[i];if(a.format==MTLVertexFormatInvalid)continue;
  MTLVertexBufferLayoutDescriptor *l=v.layouts[a.bufferIndex<31?a.bufferIndex:0];
  snprintf(head,sizeof head," a%u=%lu:%lu:%lu:%lu:%lu:%lu",i,(unsigned long)a.format,(unsigned long)a.offset,(unsigned long)a.bufferIndex,(unsigned long)l.stride,
      (unsigned long)l.stepFunction,(unsigned long)l.stepRate);
  line+=head;
 }
 NBFunction *vf=[(id)d.vertexFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.vertexFunction:nil;
 NBFunction *ff=[(id)d.fragmentFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.fragmentFunction:nil;
 line+=" | v ";line+=vf?vf.name.UTF8String:"-";line+=" ";line+=vf?vf.constantsText:"";
 line+=" | f ";line+=ff?ff.name.UTF8String:"-";line+=" ";line+=ff?ff.constantsText:"";
 if(refused){line+=" | refused ";line+=refused;}
 line+=" | ";line+=quartzCoreCallers();
 for(char &c:line)if(c=='\n')c=' ';
 journal(line);
}
// MTLLinkedFunctions (iOS 26 RenderBox custom_effect pipelines link visible functions such as
// custom_fn): copy each list into the bridge's fixed-capacity descriptor fields.
static bool fillLinkedList(NSArray<id<MTLFunction>> *list,NmbLinkedFunctionList &out,NSError **error) {
 out.count=0;
 for(id item in list) {
  if(![item isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign linked function");return false;}
  if(out.count>=NMB_LINKED_LIST_MAX){if(error)*error=nbError(@"too many linked functions");return false;}
  out.functions[out.count++]=[(NBFunction *)item handle];
 }
 return true;
}
static bool fillLinkedFunctions(MTLLinkedFunctions *linked,NmbLinkedFunctions &out,NSError **error) {
 memset(&out,0,sizeof(out));
 if(!linked)return true;
 if(!fillLinkedList(linked.functions,out.functions,error))return false;
 if(!fillLinkedList(linked.privateFunctions,out.private_functions,error))return false;
 if(!fillLinkedList(linked.binaryFunctions,out.binary_functions,error))return false;
 NSDictionary<NSString *,NSArray<id<MTLFunction>> *> *groups=linked.groups;
 for(NSString *name in groups) {
  if(out.group_count>=NMB_LINKED_GROUPS_MAX){if(error)*error=nbError(@"too many linked function groups");return false;}
  NmbLinkedFunctionGroup &g=out.groups[out.group_count++];
  strlcpy(g.name,[name UTF8String]?:"",sizeof(g.name));
  if(!fillLinkedList(groups[name],g.list,error))return false;
 }
 return true;
}
// 0444: RenderBox's built-in custom effects (custom_effect_*, primitive_custom_*) call a visible
// function custom_fn defined in RenderBox.framework/default.metallib. On Apple Metal the binary
// archive RenderBox.framework/archive.metallib resolves that reference implicitly; this runtime
// refuses Apple's binary archive format, and the descriptor lists no MTLLinkedFunctions, so the
// compile stops with NeedsInput(LinkedFunction { symbol: "custom_fn" }). When a pipeline compile
// names such a visible function and the stage's own library defines it, link it from there (as
// MTLLinkedFunctions.privateFunctions) and retry. Logged once per symbol.
static bool linkedListHas(const NmbLinkedFunctionList &list,NmbFunction *handle) {
 for(uint64_t i=0;i<list.count;i++)if(list.functions[i]==handle)return true;
 return false;
}
static bool linkedListAdd(NmbLinkedFunctionList &list,NmbFunction *handle) {
 if(linkedListHas(list,handle))return true;
 if(list.count>=NMB_LINKED_LIST_MAX)return false;
 list.functions[list.count++]=handle;return true;
}
static NmbRenderPipeline *renderPipelineWithAutoLink(NmbRenderPipelineDescriptor *p,const NmbPipelineOptions *options,NBFunction *vertex,NBFunction *fragment) {
 NmbRenderPipeline *handle=nmb_render_pipeline_new_with_options(gDevice,p,options);
 for(int attempt=0;!handle && attempt<8;attempt++) {
  NSString *why=lastError();
  NSRange key=[why rangeOfString:@"NeedsInput(LinkedFunction"];
  if(key.location==NSNotFound)break;
  NSRange symRange=[why rangeOfString:@"symbol: \"" options:0 range:NSMakeRange(key.location,why.length-key.location)];
  if(symRange.location==NSNotFound)break;
  NSUInteger start=symRange.location+symRange.length;
  NSRange endRange=[why rangeOfString:@"\"" options:0 range:NSMakeRange(start,why.length-start)];
  if(endRange.location==NSNotFound)break;
  NSString *symbol=[why substringWithRange:NSMakeRange(start,endRange.location-start)];
  NBFunction *extra=nil;
  if(vertex.library) {
   id<MTLFunction> made=[vertex.library newFunctionWithName:symbol];
   if([made isKindOfClass:[NBFunction class]])extra=(NBFunction *)made;
  }
  if(!extra && fragment.library) {
   id<MTLFunction> made=[fragment.library newFunctionWithName:symbol];
   if([made isKindOfClass:[NBFunction class]])extra=(NBFunction *)made;
  }
  if(!extra || !linkedListAdd(p->vertex_linked.private_functions,extra.handle) ||
     !linkedListAdd(p->fragment_linked.private_functions,extra.handle)){NBLOG(@"native-metal: auto-link failed for '%@': %@ (stage lib %s/%s)",symbol,why,vertex.library?"yes":"no",fragment.library?"yes":"no");break;}
  NBLOG(@"native-metal: auto-linked visible function '%@' from the stage library (the descriptor did not list it)",symbol);
  handle=nmb_render_pipeline_new_with_options(gDevice,p,options);
 }
 return handle;
}
// A render pipeline descriptor in the bridge's form; false, with the error, for a function of another device.
static bool renderDescriptor(MTLRenderPipelineDescriptor *d,NmbRenderPipelineDescriptor *p,NSError **error) {
 if(![(id)d.vertexFunction isKindOfClass:[NBFunction class]] || (d.fragmentFunction && ![(id)d.fragmentFunction isKindOfClass:[NBFunction class]])) {
  if(error)*error=nbError(@"foreign function");return false;
 }
 p->vertex=[(NBFunction *)d.vertexFunction handle];p->fragment=d.fragmentFunction?[(NBFunction *)d.fragmentFunction handle]:nullptr;
 for(unsigned i=0;i<8;i++) {
  MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];
  p->colors[i]={(uint64_t)a.pixelFormat,(uint64_t)a.writeMask,(uint64_t)a.blendingEnabled,(uint64_t)a.sourceRGBBlendFactor,(uint64_t)a.destinationRGBBlendFactor,
      (uint64_t)a.rgbBlendOperation,(uint64_t)a.sourceAlphaBlendFactor,(uint64_t)a.destinationAlphaBlendFactor,(uint64_t)a.alphaBlendOperation};
 }
 p->depth_format=d.depthAttachmentPixelFormat;p->stencil_format=d.stencilAttachmentPixelFormat;p->samples=d.rasterSampleCount;
 p->topology=d.inputPrimitiveTopology;p->rasterization=d.rasterizationEnabled;
 if(MTLVertexDescriptor *v=d.vertexDescriptor) {
  for(unsigned i=0;i<31;i++) {
   MTLVertexAttributeDescriptor *a=v.attributes[i];if(a.format==MTLVertexFormatInvalid)continue;
   p->vertex_inputs=1;p->attributes[i]={(uint64_t)a.format,a.offset,a.bufferIndex};
   if(a.bufferIndex<31){MTLVertexBufferLayoutDescriptor *l=v.layouts[a.bufferIndex];p->layouts[a.bufferIndex]={l.stride,(uint64_t)l.stepFunction,l.stepRate};}
  }
 }
 if(!fillLinkedFunctions(d.vertexLinkedFunctions,p->vertex_linked,error))return false;
 if(!fillLinkedFunctions(d.fragmentLinkedFunctions,p->fragment_linked,error))return false;
 if(p->vertex_linked.functions.count||p->vertex_linked.private_functions.count||p->vertex_linked.binary_functions.count||
    p->fragment_linked.functions.count||p->fragment_linked.private_functions.count||p->fragment_linked.binary_functions.count)
  NBLOG(@"native-metal: pipeline '%@' linked v=%u/%u/%u f=%u/%u/%u",d.label?:@"?",
    p->vertex_linked.functions.count,p->vertex_linked.private_functions.count,p->vertex_linked.binary_functions.count,
    p->fragment_linked.functions.count,p->fragment_linked.private_functions.count,p->fragment_linked.binary_functions.count);
 return true;
}

// ---- heaps ----
// Metal heaps over the runtime's: an automatic heap places each resource, a placement heap takes an offset. Resources made from one keep it
// alive (their `heap`); a heap's resources share its storage mode, CPU cache mode and (here) hazard tracking mode.
@implementation NBHeap
- (void)setHandle:(NmbHeap *)handle {if(!_handle && handle){gLiveHeaps++;gLiveHeapBytes+=(int64_t)nmb_heap_size(handle);}_handle=handle;}
- (void)dealloc {if(_handle){gLiveHeaps--;gLiveHeapBytes-=(int64_t)nmb_heap_size(_handle);}nmb_heap_release(_handle);}
- (NSUInteger)size {return nmb_heap_size(_handle);}
- (NSUInteger)usedSize {return nmb_heap_used_size(_handle);}
- (NSUInteger)currentAllocatedSize {return nmb_heap_allocated_size(_handle);}
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment {return nmb_heap_max_available_size(_handle,alignment);}
- (MTLResourceOptions)resourceOptions {return _options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (MTLHazardTrackingMode)hazardTrackingMode {return (MTLHazardTrackingMode)((_options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);}
- (MTLHeapType)type {return _heapType;}
- (uint64_t)protectionOptions {return 0;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_heap_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: heap setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
- (id<MTLBuffer>)bufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(uint64_t)offset {
 NmbBuffer *handle=nmb_heap_new_buffer(_handle,length,options,offset);
 if(!handle){noteRefused(@"heap buffer",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;buffer.parentHeap=(id<MTLHeap>)self;
 gLiveBufferBytes-=(int64_t)nmb_buffer_length(handle);   // laurel (flame/0020): its bytes are the heap's
 buffer.heapOffset=offset==UINT64_MAX?0:offset;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {return [self bufferWithLength:length options:options offset:UINT64_MAX];}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
 return [self bufferWithLength:length options:options offset:offset];
}
- (id<MTLTexture>)textureWithDescriptor:(MTLTextureDescriptor *)d offset:(uint64_t)offset {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_heap_new_texture(_handle,&descriptor,offset);
 if(!handle){
  static std::atomic<bool> told{false};
  if(!told.exchange(true))NBLOG(@"native-metal: first heap texture refused: fmt %lu %lux%lu, heap %lu bytes, %lu used",(unsigned long)d.pixelFormat,(unsigned long)d.width,
    (unsigned long)d.height,(unsigned long)nmb_heap_size(_handle),(unsigned long)nmb_heap_used_size(_handle));
  noteRefused(@"heap texture",lastError());
  return nil;
 }
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.parentHeap=(id<MTLHeap>)self;texture.heapOffset=offset==UINT64_MAX?0:offset;return (id<MTLTexture>)texture;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {return [self textureWithDescriptor:d offset:UINT64_MAX];}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset {return [self textureWithDescriptor:d offset:offset];}
@end
// Apple's SPI resource groups name resources for cache hints (encodeCacheHintTag:/Finalize:); a group only keeps its resources alive.
@interface NBResourceGroup : NBObject
@property(nonatomic,strong) NSArray *resources;
@end
@implementation NBResourceGroup
@end

// Creation and archive population must use the same complete supported descriptor.
static bool computeDescriptor(MTLComputePipelineDescriptor *d,NmbComputePipelineDescriptor *p,NSError **error) {
 if(!d || ![(id)d.computeFunction isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign compute function");return false;}
 // Metal may materialize empty stage/linked descriptors on access. Preserve the
 // default meaning while refusing state this frontend cannot yet represent.
 MTLStageInputOutputDescriptor *stage=d.stageInputDescriptor;
 bool empty=!stage || (stage.indexType==MTLIndexTypeUInt16 && stage.indexBufferIndex==0);
 for(NSUInteger index=0;stage && index<31;++index) {
  MTLAttributeDescriptor *a=stage.attributes[index];MTLBufferLayoutDescriptor *b=stage.layouts[index];
  empty=empty && a.format==MTLAttributeFormatInvalid && !a.offset && !a.bufferIndex && !b.stride &&
        b.stepFunction==MTLStepFunctionPerVertex && b.stepRate==1;
 }
 if(!empty){if(error)*error=nbError(@"compute stage inputs are not implemented");return false;}
 if(!fillLinkedFunctions(d.linkedFunctions,p->linked,error))return false;
 if(d.preloadedLibraries.count || d.insertLibraries.count) {
  if(error)*error=nbError(@"compute dynamic libraries are not implemented");return false;
 }
 p->function=[(NBFunction *)d.computeFunction handle];p->max_threads=d.maxTotalThreadsPerThreadgroup;
 p->multiple_of_execution_width=d.threadGroupSizeIsMultipleOfThreadExecutionWidth;p->indirect=d.supportIndirectCommandBuffers;
 p->max_call_stack_depth=d.maxCallStackDepth;p->adding_binary_functions=d.supportAddingBinaryFunctions;
 for(NSUInteger index=0;index<31;++index)p->mutability[index]=d.buffers[index].mutability;
 return true;
}

// ---- binary archives ----
@interface NBBinaryArchive : NBObject
@property(nonatomic) NmbBinaryArchive *handle;
@end
@implementation NBBinaryArchive
- (void)dealloc {nmb_binary_archive_release(_handle);}
- (NSUInteger)options {return 0;}
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error {
 auto *p=new NmbRenderPipelineDescriptor();
 const bool ok=renderDescriptor(d,p,error) && nmb_binary_archive_add_render(_handle,p);delete p;
 if(!ok)return failWith<BOOL>(error,@"archive render pipeline",NO);
 if(error)*error=nil;return YES;
}
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor *)d error:(NSError **)error {
 NmbComputePipelineDescriptor p={};if(!computeDescriptor(d,&p,error))return NO;
 if(!nmb_binary_archive_add_compute_descriptor(_handle,&p))return failWith<BOOL>(error,@"archive compute pipeline",NO);
 if(error)*error=nil;return YES;
}
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {
 if(!url.isFileURL){if(error)*error=nbError(@"a file URL is required");return NO;}
 if(!nmb_binary_archive_serialize(_handle,url.fileSystemRepresentation))return failWith<BOOL>(error,@"archive serialize",NO);
 if(error)*error=nil;return YES;
}
@end

static bool pipelineArchives(NSArray *list,std::vector<NmbBinaryArchive *> &archives,NSError **error) {
 for(id archive in list) {
  if(![archive isKindOfClass:[NBBinaryArchive class]]){if(error)*error=nbError(@"foreign binary archive");return false;}
  archives.push_back([(NBBinaryArchive *)archive handle]);
 }
 return true;
}

// NegroniMetal (flame/0011): MTLArgumentEncoder over metal2vulkan's ArgumentEncoder. Every setter writes the 8-byte word Metal 3 defines (a
// buffer's GPU address + offset, a texture's or sampler's gpuResourceID) into the argument buffer set, at once, through its mapping.
// A refused call is logged (first 8) and writes nothing. Residency is the encoders' useResource(s)/useHeap(s), as on Metal.
@interface NBArgumentEncoder : NBObject <MTLArgumentEncoder>
@property(nonatomic) NmbArgumentEncoder *handle;
@end
static std::atomic<uint64_t> gArgumentRefusals;
static void argumentRefused(const char *what) {
 if(gArgumentRefusals++<8)NBLOG(@"native-metal: argument encoder %s refused: %@",what,lastError());
}
static id<MTLArgumentEncoder> nbArgumentEncoder(NmbArgumentEncoder *handle) {
 if(!handle)return nil;
 NBArgumentEncoder *e=[NBArgumentEncoder new];e.handle=handle;return (id<MTLArgumentEncoder>)e;
}
static id<MTLArgumentEncoder> nbFunctionArgumentEncoder(NBFunction *function,NSUInteger index) {
 NmbArgumentEncoder *handle=nmb_argument_encoder_new_for_function(function.handle,(uint32_t)index);
 if(!handle){argumentRefused("newArgumentEncoderWithBufferIndex:");return nil;}
 return nbArgumentEncoder(handle);
}
@implementation NBArgumentEncoder
- (void)dealloc {nmb_argument_encoder_release(_handle);}
- (id<MTLDevice>)device {return gDeviceObject;}
- (NSUInteger)encodedLength {return (NSUInteger)nmb_argument_encoder_encoded_length(_handle);}
- (NSUInteger)alignment {return (NSUInteger)nmb_argument_encoder_alignment(_handle);}
- (void)setArgumentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o {[self setArgumentBuffer:b startOffset:o arrayElement:0];}
- (void)setArgumentBuffer:(id<MTLBuffer>)b startOffset:(NSUInteger)o arrayElement:(NSUInteger)element {
 if(b && ![(id)b isKindOfClass:[NBBuffer class]]){gArgumentRefusals++;NBLOG(@"native-metal: argument encoder: foreign argument buffer");return;}
 if(!nmb_argument_encoder_set_argument_buffer(_handle,b?[(NBBuffer *)b handle]:nullptr,o,element))argumentRefused("setArgumentBuffer:");
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
 if(b && ![(id)b isKindOfClass:[NBBuffer class]]){gArgumentRefusals++;return;}
 if(!nmb_argument_encoder_set_buffer(_handle,b?[(NBBuffer *)b handle]:nullptr,o,(uint32_t)i))argumentRefused("setBuffer:");
}
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self setBuffer:b[k] offset:o[k] atIndex:r.location+k];
}
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
 if(t && ![(id)t isKindOfClass:[NBTexture class]]){gArgumentRefusals++;return;}
 if(!nmb_argument_encoder_set_texture(_handle,t?[(NBTexture *)t handle]:nullptr,(uint32_t)i))argumentRefused("setTexture:");
}
- (void)setTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self setTexture:t[k] atIndex:r.location+k];
}
- (void)setSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {
 if(s && ![(id)s isKindOfClass:[NBSampler class]]){gArgumentRefusals++;return;}
 if(!nmb_argument_encoder_set_sampler(_handle,s?[(NBSampler *)s handle]:nullptr,(uint32_t)i))argumentRefused("setSamplerState:");
}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self setSamplerState:s[k] atIndex:r.location+k];
}
- (void *)constantDataAtIndex:(NSUInteger)i {
 void *p=nmb_argument_encoder_constant_data(_handle,(uint32_t)i);
 if(!p)argumentRefused("constantDataAtIndex:");
 return p;
}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)p atIndex:(NSUInteger)i {
 if(p && ![(id)p isKindOfClass:[NBRenderPipeline class]]){gArgumentRefusals++;return;}
 if(!nmb_argument_encoder_set_render_pipeline(_handle,p?[(NBRenderPipeline *)p handle]:nullptr,(uint32_t)i))argumentRefused("setRenderPipelineState:");
}
- (void)setRenderPipelineStates:(const id<MTLRenderPipelineState> __unsafe_unretained [])p withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self setRenderPipelineState:p[k] atIndex:r.location+k];
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p atIndex:(NSUInteger)i {
 if(p && ![(id)p isKindOfClass:[NBComputePipeline class]]){gArgumentRefusals++;return;}
 if(!nmb_argument_encoder_set_compute_pipeline(_handle,p?[(NBComputePipeline *)p handle]:nullptr,(uint32_t)i))argumentRefused("setComputePipelineState:");
}
- (void)setComputePipelineStates:(const id<MTLComputePipelineState> __unsafe_unretained [])p withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self setComputePipelineState:p[k] atIndex:r.location+k];
}
- (id<MTLArgumentEncoder>)newArgumentEncoderForBufferAtIndex:(NSUInteger)i {
 NmbArgumentEncoder *nested=nmb_argument_encoder_new_nested(_handle,(uint32_t)i);
 if(!nested){argumentRefused("newArgumentEncoderForBufferAtIndex:");return nil;}
 return nbArgumentEncoder(nested);
}
// Not bridged: indirect command buffers, ray tracing, function tables (logged once, nothing written).
- (void)unbridged:(const char *)what {static std::atomic<int> n;if(n++==0)NBLOG(@"native-metal: argument encoder %s unsupported (logged once)",what);}
- (void)setIndirectCommandBuffer:(id<MTLIndirectCommandBuffer>)b atIndex:(NSUInteger)i {(void)b;(void)i;[self unbridged:"setIndirectCommandBuffer:"];}
- (void)setIndirectCommandBuffers:(const id<MTLIndirectCommandBuffer> __unsafe_unretained [])b withRange:(NSRange)r {(void)b;(void)r;[self unbridged:"setIndirectCommandBuffers:"];}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)d atIndex:(NSUInteger)i {(void)d;(void)i;[self unbridged:"setDepthStencilState:"];}
- (void)setDepthStencilStates:(const id<MTLDepthStencilState> __unsafe_unretained [])d withRange:(NSRange)r {(void)d;(void)r;[self unbridged:"setDepthStencilStates:"];}
- (void)setAccelerationStructure:(id<MTLAccelerationStructure>)a atIndex:(NSUInteger)i {(void)a;(void)i;[self unbridged:"setAccelerationStructure:"];}
- (void)setVisibleFunctionTable:(id<MTLVisibleFunctionTable>)t atIndex:(NSUInteger)i {(void)t;(void)i;[self unbridged:"setVisibleFunctionTable:"];}
- (void)setVisibleFunctionTables:(const id<MTLVisibleFunctionTable> __unsafe_unretained [])t withRange:(NSRange)r {(void)t;(void)r;[self unbridged:"setVisibleFunctionTables:"];}
- (void)setIntersectionFunctionTable:(id<MTLIntersectionFunctionTable>)t atIndex:(NSUInteger)i {(void)t;(void)i;[self unbridged:"setIntersectionFunctionTable:"];}
- (void)setIntersectionFunctionTables:(const id<MTLIntersectionFunctionTable> __unsafe_unretained [])t withRange:(NSRange)r {(void)t;(void)r;[self unbridged:"setIntersectionFunctionTables:"];}
@end

// A residency set that keeps the list only (IOS-26-Hot, MIT): every allocation stays resident while it lives.
@interface NBResidencySet : NBObject {
 NSMutableSet *_allocations;
}
@end
@implementation NBResidencySet
- (instancetype)init {if((self=[super init]))_allocations=[NSMutableSet new];return self;}
- (uint64_t)allocatedSize {
 uint64_t total=0;
 @synchronized(self){for(id a in _allocations)if([a respondsToSelector:@selector(allocatedSize)])total+=[(id<MTLResource>)a allocatedSize];}
 return total;
}
- (NSUInteger)allocationCount {@synchronized(self){return _allocations.count;}}
- (NSArray *)allAllocations {@synchronized(self){return _allocations.allObjects;}}
- (NSArray *)allCommittedAllocations {return [self allAllocations];}
- (BOOL)containsAllocation:(id)a {if(!a)return NO;@synchronized(self){return [_allocations containsObject:a];}}
- (NSUInteger)countForAllocation:(id)a {return [self containsAllocation:a]?1:0;}
- (void)addAllocation:(id)a {if(a)@synchronized(self){[_allocations addObject:a];}}
- (void)addAllocations:(const id __unsafe_unretained [])as count:(NSUInteger)n {if(as)@synchronized(self){for(NSUInteger i=0;i<n;i++)if(as[i])[_allocations addObject:as[i]];}}
- (void)removeAllocation:(id)a {if(a)@synchronized(self){[_allocations removeObject:a];}}
- (void)removeAllocations:(const id __unsafe_unretained [])as count:(NSUInteger)n {if(as)@synchronized(self){for(NSUInteger i=0;i<n;i++)if(as[i])[_allocations removeObject:as[i]];}}
- (void)removeAllAllocations {@synchronized(self){[_allocations removeAllObjects];}}
- (uint64_t)currentGeneration {return 1;}
- (void)setCurrentGeneration:(uint64_t)g {(void)g;}
- (uint64_t)expiredGeneration {return 0;}
- (void)setExpiredGeneration:(uint64_t)g {(void)g;}
- (uint64_t)generationForAllocation:(id)a {return [self containsAllocation:a]?1:0;}
- (void)commit {}
- (void)requestResidency {}
- (void)endResidency {}
@end
@interface NBDeviceMethods : NSObject
@end
// Bytes of one texel of the uncompressed formats Core Animation and RenderBox use (4 for the rest).
static uint64_t sweetTexelBytes(MTLPixelFormat f) {
 switch((NSUInteger)f) {
 case 1: case 10: case 11: case 12: case 13: case 14: return 1;
 case 20: case 22: case 23: case 24: case 25: case 30: case 32: case 33: case 34: case 40: case 41: case 42: case 43: return 2;
 case 103: case 104: case 105: case 110: case 111: case 112: case 113: case 114: case 115: case 552: case 553: return 8;
 case 123: case 124: case 125: return 16;
 default: return 4;
 }
}
typedef struct {uint64_t w[2];} SweetWatermark;   /* AGXTextureLayout's {?=[2Q]} watermark */
// Block footprint and bytes of the compressed formats the A640 samples (ASTC LDR/sRGB, ETC2/EAC); false for the rest.
static bool sweetBlock(MTLPixelFormat f, uint32_t *bw, uint32_t *bh, uint32_t *bytes) {
 static const uint8_t astc[][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{0,0},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
 const NSUInteger n = (NSUInteger)f;
 if((n >= 186 && n <= 200) || (n >= 204 && n <= 218)) {
  const NSUInteger i = n >= 204 ? n - 204 : n - 186;
  if(!astc[i][0]) return false;
  *bw = astc[i][0]; *bh = astc[i][1]; *bytes = 16; return true;
 }
 switch(n) {
 case 170: case 172: case 180: case 181: case 182: case 183: *bw = 4; *bh = 4; *bytes = 8; return true;   /* EAC R11, ETC2 RGB8(A1) */
 case 174: case 176: case 178: case 179: *bw = 4; *bh = 4; *bytes = 16; return true;                          /* EAC RG11, RGBA8 */
 default: return false;
 }
}
// Keeps a no-copy texture's memory owner until the texture goes (its deallocator runs then).
@interface SweetMemoryOwner : NSObject
@property(nonatomic,copy) void (^deallocator)(void *,NSUInteger);
@property(nonatomic) void *bytes;
@property(nonatomic) NSUInteger length;
@end
@implementation SweetMemoryOwner
- (void)dealloc {if(_deallocator)_deallocator(_bytes,_length);}
@end
static char sweetMemoryOwnerKey;
// SweetMetal2's MTLTextureLayout (Metal SPI: AGXTextureLayout's protocol on Apple's GPUs): a linear layout of `row`-byte rows.
@interface SweetTextureLayout : NSObject
- (instancetype)initWithRow:(uint64_t)row height:(uint64_t)height texel:(uint64_t)texel;
- (instancetype)initWithBlocks:(uint32_t)bw by:(uint32_t)bh bytes:(uint32_t)bytes width:(uint64_t)width height:(uint64_t)height;
@end
@implementation SweetTextureLayout {
 uint64_t _row,_height,_texel;
 uint32_t _bw,_bh;     /* block footprint (1x1 uncompressed); _height and _texel count block rows and block bytes */
}
- (instancetype)initWithRow:(uint64_t)row height:(uint64_t)height texel:(uint64_t)texel {
 if((self=[super init])){_row=row;_height=height;_texel=texel?texel:4;_bw=_bh=1;}
 return self;
}
- (instancetype)initWithBlocks:(uint32_t)bw by:(uint32_t)bh bytes:(uint32_t)bytes width:(uint64_t)width height:(uint64_t)height {
 if((self=[super init])){_bw=bw;_bh=bh;_texel=bytes;_row=(width+bw-1)/bw*bytes;_height=(height+bh-1)/bh;}
 return self;
}
- (NSUInteger)size {const uint64_t page=(uint64_t)getpagesize();return (NSUInteger)((_row*_height+page-1)&~(page-1));}
- (NSUInteger)alignment {return (NSUInteger)getpagesize();}
- (MTLSize)copyGranularity {return MTLSizeMake(_bw,_bh,1);}
- (SweetWatermark)watermark {SweetWatermark none={{0,0}};return none;}
- (void)initializeTextureMemory:(void *)memory {(void)memory;}
- (void)finalizeTextureMemory:(void *)memory {(void)memory;}
- (void)copyFromLinearBytes:(const void *)src linearOffset:(NSUInteger)offset linearBytesPerRow:(NSUInteger)srcRow linearBytesPerImage:(NSUInteger)image
            toTextureMemory:(void *)dst textureSlice:(NSUInteger)slice textureLevel:(NSUInteger)level textureRegion:(MTLRegion)r {
 (void)image;if(slice || level)return;
 const NSUInteger x0=r.origin.x/_bw,y0=r.origin.y/_bh,w=(r.size.width+_bw-1)/_bw,h=(r.size.height+_bh-1)/_bh;
 for(NSUInteger y=0;y<h && y0+y<_height;y++)
  memcpy((uint8_t *)dst+(y0+y)*_row+x0*_texel,(const uint8_t *)src+offset+y*srcRow,w*_texel);
}
- (void)copyFromTextureMemory:(const void *)src textureSlice:(NSUInteger)slice textureLevel:(NSUInteger)level textureRegion:(MTLRegion)r
              toLinearBytes:(void *)dst linearOffset:(NSUInteger)offset linearBytesPerRow:(NSUInteger)dstRow linearBytesPerImage:(NSUInteger)image {
 (void)image;if(slice || level)return;
 const NSUInteger x0=r.origin.x/_bw,y0=r.origin.y/_bh,w=(r.size.width+_bw-1)/_bw,h=(r.size.height+_bh-1)/_bh;
 for(NSUInteger y=0;y<h && y0+y<_height;y++)
  memcpy((uint8_t *)dst+offset+y*dstRow,(const uint8_t *)src+(y0+y)*_row+x0*_texel,w*_texel);
}
@end
// NegroniMetal (flame/0002): Metal's private -targetDeviceInfo, type ^{MTLTargetDeviceArch=QI*} on 20H392 (Metal.classdump), the device's
// name at +0x10. -[_MTLDevice targetDeviceInfo] answers NULL on 20H392 ("mov x0, #0; ret" at 0x181aabb14), and 20H392's
// MTLPipelineLibraryBuilder::newLibraryWithFile reads +0x10 of the answer without a check when the device responds to the selector, else
// builds {0, 0, name} itself (0x181a3f604-0x181a3f660) [V]. On iOS 18 the same NULL crashed SpringBoard's Siri orb (Chlorophyll src/bgmtl.m,
// FIXES.md, 9728eb7, MIT). So the answer is Metal's own fallback: zeros and the device's name (filled at open).
struct NBTargetDeviceArch {uint64_t arch;uint32_t subtype;const char *name;};
static NBTargetDeviceArch gTargetDeviceInfo={0,0,"NegroniMetal"};
@implementation NBDeviceMethods
- (NSString *)name {return gName;}
- (const void *)targetDeviceInfo {return &gTargetDeviceInfo;}
// NegroniMetal: _MTLDevice has neither on 20H392 [V Metal.classdump], so each was an unrecognised selector; without them every CIContext
// creation threw (UniXNU NativeMetal NativeBridgeMetalFrontend.mm, MIT: the same two answers). One memory pool shared with the CPU.
- (uint64_t)dedicatedMemorySize {return 0;}
- (uint64_t)sharedMemorySize {return [NSProcessInfo processInfo].physicalMemory;}
// NegroniMetal: public MTLDevice property that _MTLDevice does not answer on 20H392 either (metalprobe prints it); half of RAM [I].
- (uint64_t)recommendedMaxWorkingSetSize {return [NSProcessInfo processInfo].physicalMemory/2;}
- (uint64_t)registryID {return gRegistryID;}
- (NSUInteger)maxBufferLength {return nmb_device_max_buffer_length(gDevice);}
- (BOOL)hasUnifiedMemory {return YES;}
- (BOOL)isLowPower {return NO;}
- (BOOL)isRemovable {return NO;}
- (BOOL)isHeadless {return NO;}
// supportsFamily: and the other queries the runtime answers are installed from it (installAnswers); supportsFamily: also answers the target
// hardware's families (the bridge's TARGET_FAMILIES, journaled with their waived rows as F lines). The base implementation of the legacy
// supportsFeatureSet: reads Apple tables this device does not have, so it is answered here from supportsFamily: (NegroniMetal flame/0014):
// an iOS feature set stands for one iOS GPU family (MTLFeatureSet_iOS_GPUFamilyN_vM -> MTLGPUFamilyAppleN), and the answer is the family's.
// WebKit's ANGLE (20H392 libANGLE-shared, angle::IsMetalRendererAvailable) asks supportsFeatureSet:4 (iOS_GPUFamily3_v1) once per process
// and makes no EGL display on NO: every WebGL context in Safari was lost at creation (docs/metal-webgl-2026-10-27.md).
// macOS (10000+) and tvOS (30000+) sets stay NO.
- (BOOL)supportsFeatureSet:(MTLFeatureSet)set {
 static const uint8_t iosFamily[17]={1,2,1,2,3,1,2,3,1,2,3,4,1,2,3,4,5};   // MTLFeatureSet_iOS_GPUFamily{1_v1..5_v1} = 0..16 (MTLDevice.h)
 if((NSUInteger)set>16)return NO;
 return [(id<MTLDevice>)self supportsFamily:(MTLGPUFamily)(1000+iosFamily[set])];   // MTLGPUFamilyApple1 = 1001 (the methods are copied onto the device class)
}
// The original discovery (_MTLAddDevice) runs these four on every device it registers. The target's own versions fill the base class's limits
// and feature tables from a hardware profile (`featureProfile`, `indirectArgumentBufferCapabilities`, a table of Apple GPUs) that this device
// has not got: running them would claim an Apple GPU's capabilities. They are empty here, so a limit or feature the runtime measured is answered
// by this file's own answers (installAnswers) and any other stays the base class's neutral 0/NO. Nothing is claimed that nothing measured.
- (void)initLimits {}
- (void)initFeatureQueries {}
- (void)initGPUFamilySupport {}
- (void)initWorkarounds {}
- (NSString *)productName {return gName;}
- (NSString *)vendorName {char name[64]={};nmb_device_vendor_name(gDevice,name,sizeof name);return [NSString stringWithUTF8String:name];}
// MTLDevice private SPI: RenderBox asks this for a buffer-backed texture's offset alignment
// (boot 489 iconservicesagent/SpringBoard threw -[NativeBridgeMetalDevice minimumTextureBufferAlignmentForPixelFormat:]).
// Same 16-byte alignment as minimumLinearTextureAlignmentForPixelFormat: for every buffer-backable format.
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)format {
 uint64_t value=0;
 if(gDevice && nmb_device_answer(gDevice,"minimumLinearTextureAlignmentForPixelFormat:",(uint64_t)format,&value) && value) return (NSUInteger)value;
 return 16;
}
// CoreImage's private scalar query (SBRendererService aborted on it on iOS 26): the lowest profile; measured runtime answers stay authoritative.
- (NSUInteger)featureProfile {return 0;}
// _MTLDevice's stitched and dynamic forms schedule MTLCompilerStitchingRequest, which aborts in -[NBFunction libraryData]; refuse with an error callers handle.
- (id)newLibraryWithStitchedDescriptor:(id)descriptor error:(NSError **)error {
 (void)descriptor;if(error)*error=nbError(@"stitched libraries are not supported");return nil;
}
- (void)newLibraryWithStitchedDescriptor:(id)descriptor completionHandler:(void (^)(id,NSError *))handler {
 (void)descriptor;NSError *error=nbError(@"stitched libraries are not supported");
 if(handler)dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{handler(nil,error);});
}
- (id)newLibraryWithStitchedDescriptorSPI:(id)descriptor error:(NSError **)error {return [self newLibraryWithStitchedDescriptor:descriptor error:error];}
- (void)newLibraryWithStitchedDescriptorSPI:(id)descriptor completionHandler:(void (^)(id,NSError *))handler {[self newLibraryWithStitchedDescriptor:descriptor completionHandler:handler];}
- (id)newDynamicLibrary:(id)library error:(NSError **)error {(void)library;if(error)*error=nbError(@"dynamic libraries are not supported");return nil;}
- (id)newDynamicLibraryWithURL:(NSURL *)url error:(NSError **)error {(void)url;if(error)*error=nbError(@"dynamic libraries are not supported");return nil;}
- (id<MTLSharedEvent>)newSharedEventWithMachPort:(mach_port_t)port {
 (void)port;
 static std::atomic<int> told;if(told++==0)NBLOG(@"native-metal: a shared event from another process: a local one, waits on it are skipped");
 NBSharedEvent *event=(NBSharedEvent *)[(id<MTLDevice>)self newSharedEvent];event.imported=YES;return (id<MTLSharedEvent>)event;
}
- (id<MTLSharedEvent>)newSharedEventWithHandle:(MTLSharedEventHandle *)handle {(void)handle;return [self newSharedEventWithMachPort:MACH_PORT_NULL];}
// IOS-26-Hot (MIT): plain answers that _MTLDevice reads from Apple's tables
- (BOOL)supportPriorityBand {return NO;}
- (BOOL)supportsExplicitVisibilityGroups {return NO;}
- (BOOL)supportsExtendedSamplerLODBiasRange {return NO;}
- (BOOL)supportsMXU {return NO;}
- (BOOL)supportsMeshShaders {return NO;}
- (BOOL)supportsPerPlaneCompression {return NO;}
- (BOOL)supportsPlacementSparse {return NO;}
- (BOOL)supportsSampleCount:(NSUInteger)count {return [(id<MTLDevice>)self supportsTextureSampleCount:count];}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane slice:(NSUInteger)slice {
 if(slice!=0)return nil;
 return [(id<MTLDevice>)self newTextureWithDescriptor:d iosurface:surface plane:plane];
}
// Private MTLDevice SPI (Metal.framework's MTLLoader/MTLAssetUpgrader read it). Return a real
// MTLArchitecture object when the class exists; matching the restored iPad7,11 (applegpu_g9p)
// CPUType/subtype/revision, never nil where MTLLoader dereferences it.
- (id)architecture {
 static id cached = nil;
 static dispatch_once_t once;
 dispatch_once(&once, ^{
  Class cls = objc_lookUpClass("MTLArchitecture");
  if(!cls)return;
  id obj = ((id(*)(id, SEL))objc_msgSend)((id)cls, sel_registerName("alloc"));
  SEL sRev = sel_registerName("initWithCPUType:cpuSubtype:revision:");
  SEL sBase = sel_registerName("initWithCPUType:cpuSubtype:");
  if(obj && [obj respondsToSelector:sRev])
   cached = ((id(*)(id, SEL, int32_t, int32_t, id))objc_msgSend)(obj, sRev, 0x1000013, 0x51, @"A0");
  else if(obj && [obj respondsToSelector:sBase])
   cached = ((id(*)(id, SEL, int32_t, int32_t))objc_msgSend)(obj, sBase, 0x1000013, 0x51);
 });
 return cached;
}
- (id)newResidencySetWithDescriptor:(id)d error:(NSError **)error {
 NBResidencySet *set=[NBResidencySet new];
 if([d respondsToSelector:@selector(label)])set.label=[(NBObject *)d label];
 if(error)*error=nil;
 return set;
}
- (MTLSize)maxThreadsPerThreadgroup {
 uint64_t s[3]={};if(!nmb_device_max_threads_per_threadgroup(gDevice,s))NBLOG(@"native-metal: maxThreadsPerThreadgroup: %@",lastError());
 return MTLSizeMake(s[0],s[1],s[2]);
}
- (void)doesNotRecognizeSelector:(SEL)selector {
 if(gMissing)gMissing("NativeBridgeMetalDevice",sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing device %s",sel_getName(selector)]);
 [super doesNotRecognizeSelector:selector];
}
- (id<MTLEvent>)newEvent {
 NmbEvent *handle=nmb_event_new(gDevice,false);if(!handle)return nil;
 NBEvent *event=[NBEvent new];event.handle=handle;return (id<MTLEvent>)event;
}
- (id<MTLSharedEvent>)newSharedEvent {
 NmbEvent *handle=nmb_event_new(gDevice,true);if(!handle)return nil;
 NBSharedEvent *event=[NBSharedEvent new];event.handle=handle;return (id<MTLSharedEvent>)event;
}
- (id<MTLFence>)newFence {
 NmbFence *handle=nmb_fence_new(gDevice);if(!handle)return nil;
 NBFence *fence=[NBFence new];fence.handle=handle;return (id<MTLFence>)fence;
}
// laurel (flame/0020): past the camera's memory limit (camera_mem.c) this process makes no new pipelines until the limit is lifted: one line, the caller gets its error.
static bool pipelinesStopped(NSError **error) {
 if(!gPipelinesStopped.load())return false;
 static std::atomic<bool> told{false};
 if(!told.exchange(true))NBLOG(@"native-metal: no new pipelines: this process is past its memory limit (one line)");
 if(error)*error=nbError(@"no new pipelines: memory limit");
 return true;
}
- (id<MTLCommandQueue>)newCommandQueue {
 NmbQueue *handle=nmb_queue_new(gDevice);if(!handle)return nil;
 NBQueue *queue=[NBQueue new];queue.handle=handle;return (id<MTLCommandQueue>)queue;
}
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)d {
 if(!d)return nil;
 NmbHeap *handle=nmb_heap_new(gDevice,d.type,d.size,(uint64_t)d.resourceOptions);
 if(!handle){NBLOG(@"native-metal: heap refused: %@",lastError());return nil;}
 NBHeap *heap=[NBHeap new];heap.handle=handle;heap.options=d.resourceOptions;heap.heapType=d.type;return (id<MTLHeap>)heap;
}
// NegroniMetal (flame/0012): heap placement sizes. MetalPerformanceShaders sizes its temporary images and buffers with these
// (MPSTemporaryImage, after the protocol check); a missing answer raised an unrecognized-selector exception in the caller. The
// runtime has no placement query, so the answer is an estimate: a linear layout from the runtime's bytes-per-row (4 bytes per
// pixel when it refuses the format), every level, slice and sample added, aligned to 16 KiB (the kernel's page). An
// over-estimate only costs heap space; placement itself goes through nmb_heap_new_texture/buffer, which check for real.
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)d {
 const NSUInteger align=16384;
 if(!d)return (MTLSizeAndAlign){align,align};
 // laurel (boot 2026-11-01 18:40: mediaserverd 41 x heap texture OutOfMemory(Heap)): the answer placement really takes (Turnip's tiled size, alignment),
 // not a linear estimate: a heap sized from the estimate was too small. The estimate stays for a descriptor the runtime cannot answer.
 {NmbTextureDescriptor real;uint64_t size=0,alignment=0;
  if(gDevice && textureDescriptor(d,&real) && nmb_device_heap_texture_size(gDevice,&real,&size,&alignment) && size)
   return (MTLSizeAndAlign){(NSUInteger)size,(NSUInteger)alignment};}
 uint64_t total=0,w=d.width?:1,h=d.height?:1,depth=d.depth?:1;
 const uint64_t slices=(d.arrayLength?:1)*(d.textureType==MTLTextureTypeCube||d.textureType==MTLTextureTypeCubeArray?6:1);
 const uint64_t levels=d.mipmapLevelCount?:1,samples=d.sampleCount?:1;
 for(uint64_t level=0;level<levels;level++){
  uint64_t row=gDevice?nmb_device_linear_bytes_per_row(gDevice,(uint64_t)d.pixelFormat,w):0;
  if(!row)row=w*4;
  total+=row*h*depth*samples;
  w=w>1?w/2:1;h=h>1?h/2:1;depth=depth>1?depth/2:1;}
 total*=slices;
 return (MTLSizeAndAlign){(NSUInteger)((total+align-1)/align*align),align};
}
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
 (void)options;const NSUInteger align=16384;
 return (MTLSizeAndAlign){(length+align-1)/align*align?:align,align};
}
- (MTLSizeAndAlign)heapAccelerationStructureSizeAndAlignWithSize:(NSUInteger)size {
 const NSUInteger align=16384;return (MTLSizeAndAlign){(size+align-1)/align*align?:align,align};
}
- (id)newResourceGroupFromResources:(const id __unsafe_unretained [])resources count:(NSUInteger)count {
 NBResourceGroup *group=[NBResourceGroup new];
 NSMutableArray *held=[NSMutableArray arrayWithCapacity:count];
 for(NSUInteger i=0;i<count;i++)if(resources[i])[held addObject:resources[i]];
 group.resources=held;return group;
}
// SweetMetal2: a texture over raw memory, and the layout object for such memory (MTLTextureLayout SPI), in one linear layout of
// our choosing that both answer alike: rows of the runtime's required linear pitch, level 0 of a 2D texture, page-aligned
// memory (it is imported, not copied). Clients ask the layout for size and alignment, allocate, then wrap the memory
// (RenderBox's drawables; without these: "RBDisplayList: no drawable" and blank widgets). A caller that never asked
// gets the pitch its length implies where the required one does not fit.
- (id<MTLTexture>)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)d deallocator:(void (^)(void *,NSUInteger))deallocator {
 const size_t page=(size_t)getpagesize();
 if(!bytes || !d || !length || ((uintptr_t)bytes&(page-1)) || d.textureType!=MTLTextureType2D || d.mipmapLevelCount>1 || d.arrayLength>1 || d.sampleCount>1){
  NBLOG(@"native-metal: newTextureWithBytesNoCopy refused (%p %lu type %lu levels %lu)",bytes,(unsigned long)length,(unsigned long)d.textureType,(unsigned long)d.mipmapLevelCount);
  return nil;
 }
 uint32_t bw=0,bh=0,bb=0;
 if(sweetBlock(d.pixelFormat,&bw,&bh,&bb)) {
  /* compressed: no linear texture of it exists, so a texture of its own, filled from the caller's blocks (packed rows) */
  const NSUInteger row=(d.width+bw-1)/bw*bb,rows=(d.height+bh-1)/bh;
  if(row*rows>length){NBLOG(@"native-metal: newTextureWithBytesNoCopy: %lux%lu fmt %lu needs %lu bytes, has %lu",(unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.pixelFormat,(unsigned long)(row*rows),(unsigned long)length);return nil;}
  MTLTextureDescriptor *own=[d copy];
  own.storageMode=MTLStorageModeShared;
  id<MTLTexture> texture=[(id<MTLDevice>)self newTextureWithDescriptor:own];
  if(!texture)return nil;
  [texture replaceRegion:MTLRegionMake2D(0,0,d.width,d.height) mipmapLevel:0 withBytes:bytes bytesPerRow:row];
  SweetMemoryOwner *owner=[SweetMemoryOwner new];owner.deallocator=deallocator;owner.bytes=bytes;owner.length=length;
  objc_setAssociatedObject(texture,&sweetMemoryOwnerKey,owner,OBJC_ASSOCIATION_RETAIN);
  return texture;
 }
 uint64_t row=nmb_device_linear_bytes_per_row(gDevice,d.pixelFormat,d.width);
 if(row && row*d.height>length && length%d.height==0)row=length/d.height;
 if(!row || row*d.height>length){NBLOG(@"native-metal: newTextureWithBytesNoCopy: %lux%lu fmt %lu does not fit %lu bytes",(unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.pixelFormat,(unsigned long)length);return nil;}
 id<MTLBuffer> buffer=[(id<MTLDevice>)self newBufferWithBytesNoCopy:bytes length:(length+page-1)&~(page-1) options:MTLResourceStorageModeShared deallocator:deallocator];
 if(!buffer)return nil;
 return (id<MTLTexture>)textureOnBuffer((NBBuffer *)buffer,d,0,row,false);
}
- (id)newTextureLayoutWithDescriptor:(MTLTextureDescriptor *)d isHeapOrBufferBacked:(BOOL)backed {
 (void)backed;
 if(!d || d.textureType!=MTLTextureType2D || d.mipmapLevelCount>1 || d.arrayLength>1 || d.sampleCount>1){
  NBLOG(@"native-metal: newTextureLayoutWithDescriptor refused (type %lu levels %lu)",(unsigned long)d.textureType,(unsigned long)d.mipmapLevelCount);
  return nil;
 }
 uint32_t bw=0,bh=0,bb=0;
 if(sweetBlock(d.pixelFormat,&bw,&bh,&bb))
  return [[SweetTextureLayout alloc] initWithBlocks:bw by:bh bytes:bb width:d.width height:d.height];
 const uint64_t row=nmb_device_linear_bytes_per_row(gDevice,d.pixelFormat,d.width);
 if(!row){NBLOG(@"native-metal: newTextureLayoutWithDescriptor: no linear pitch for fmt %lu: %@",(unsigned long)d.pixelFormat,lastError());return nil;}
 return [[SweetTextureLayout alloc] initWithRow:row height:d.height texel:sweetTexelBytes(d.pixelFormat)];
}
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)count {(void)count;return [(id<MTLDevice>)self newCommandQueue];}
// laurel (flame/0020): -[CMMTLCommandQueue initWithCMMTLDevice:descriptor:] (20H392, CMImaging) asks this; the descriptor's count and logging change nothing here.
- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:(id)d {(void)d;return [(id<MTLDevice>)self newCommandQueue];}
// laurel (flame/0020): -[FigMetalContext bindPixelBufferToMTLBuffer:] (20H392, CMImaging): the surface's pages as a buffer, the import textures over the surface share.
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)surface {
 if(!surface)return nil;
 void *base=IOSurfaceGetBaseAddress(surface);const size_t page=(size_t)getpagesize(),allocation=IOSurfaceGetAllocSize(surface);
 if(!page || (page&(page-1)) || !base || ((uintptr_t)base&(page-1)) || !allocation || allocation>SIZE_MAX-(page-1))return nil;
 return (id<MTLBuffer>)surfaceBuffer(surface,base,(allocation+page-1)&~(page-1));
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
 NmbBuffer *handle=bufferWithRetries(@"buffer",length,&options,nullptr);
 if(!handle)return nil;
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options {
 if(!bytes)return nil;
 NmbBuffer *handle=bufferWithRetries(@"buffer with bytes",length,&options,bytes);
 if(!handle)return nil;
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *,NSUInteger))deallocator {
 NmbBuffer *handle=nmb_buffer_new_no_copy(gDevice,pointer,length,options);
 if(!handle){noteRefused([NSString stringWithFormat:@"no-copy buffer %p length %llu options 0x%llx",pointer,(unsigned long long)length,(unsigned long long)options],lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;
 buffer.wrapped=pointer;buffer.deallocator=deallocator;
 return (id<MTLBuffer>)buffer;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
 h3_try_swizzle();
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new(gDevice,&descriptor);noteFormat((uint32_t)descriptor.format,handle!=nullptr);
 if(!handle){noteRefused([NSString stringWithFormat:@"texture type %lu fmt %lu %lux%lux%lu levels %lu samples %lu array %lu usage 0x%lx options 0x%lx",
   (unsigned long)d.textureType,(unsigned long)d.pixelFormat,(unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.depth,(unsigned long)d.mipmapLevelCount,
   (unsigned long)d.sampleCount,(unsigned long)d.arrayLength,(unsigned long)d.usage,(unsigned long)d.resourceOptions],lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 if((d.width>=64||d.height>=64) && gH3TexNew++<160)NBLOG(@"HD3 texnew %lux%lu fmt=%lu type=%lu usage=0x%lx opt=0x%lx",(unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.pixelFormat,(unsigned long)d.textureType,(unsigned long)d.usage,(unsigned long)d.resourceOptions);
 return (id<MTLTexture>)texture;
}
// The surface's pages are the texels: its mapping in this process is imported without a copy (pinned by the kernel, mapped into the GPU's
// 4 KiB context by Turnip), so every process that imports the surface renders and samples the same memory.
// NegroniMetal (flame/0016): surfaces with planes too. Before, every surface with plane info was nil without a log line: RenderBox's
// widget drawables in chronod (465x465, OSType '_RB4' = RGB10A8_2P_XR10: plane 0 the 10-bit colour words, plane 1 the alpha bytes)
// and the same surfaces in backboardd ("Failed to allocate MTLTexture from IOSurface 0x..."), CA's 'b3a8' framebuffers and the
// posters' '420f' camera/photo surfaces. metal2vulkan (f6a96b7d) makes these over the surface's planes
// (Buffer::new_texture_with_iosurface_plane with the surface's facts: texture/surface_two_planes.rs, ycbcr.rs).
static uint32_t surfaceOSType(IOSurfaceRef surface) {
 const uint32_t type=(uint32_t)IOSurfaceGetPixelFormat(surface);
 // RenderBox names its own two-plane extended-range surface '_RB4' (RB::create_iosurface, 20H392: plane 0 4 bytes a texel, plane 1
 // 1 byte a texel); CoreVideo's OSType of that layout is 'b3a8', the one metal2vulkan's two-plane XR10 texture is measured over.
 if(type=='_RB4' && IOSurfaceGetPlaneCount(surface)==2 && IOSurfaceGetBytesPerElementOfPlane(surface,0)==4 &&
    IOSurfaceGetBytesPerElementOfPlane(surface,1)==1 &&
    IOSurfaceGetWidthOfPlane(surface,1)==IOSurfaceGetWidthOfPlane(surface,0) && IOSurfaceGetHeightOfPlane(surface,1)==IOSurfaceGetHeightOfPlane(surface,0))return 'b3a8';
 return type;
}
static NBTexture *textureOnSurfacePlane(NBBuffer *buffer,MTLTextureDescriptor *d,IOSurfaceRef surface,NSUInteger plane) {
 NmbTextureDescriptor descriptor;if(!buffer || !textureDescriptor(d,&descriptor))return nil;
 const size_t planes=IOSurfaceGetPlaneCount(surface);
 const uintptr_t base=(uintptr_t)IOSurfaceGetBaseAddress(surface),at=(uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface,plane);
 if(at<base)return nil;
 const uint64_t offset=at-base,row=IOSurfaceGetBytesPerRowOfPlane(surface,plane);
 uint64_t offset1=0,row1=0;
 if(planes>1){const uintptr_t one=(uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface,1);if(one>=base){offset1=one-base;row1=IOSurfaceGetBytesPerRowOfPlane(surface,1);}}
 // A plane's bytesPerRow of 0 (the kernel's IOSurface before patch 0390 put it where IOSurface.framework does not read it):
 // rows 0 apart would read every row from the first. Refused, logged once.
 if(!row || (planes>1 && !row1)){noteRefused([NSString stringWithFormat:@"texture over plane %lu of %zu",(unsigned long)plane,planes],
   [NSString stringWithFormat:@"plane bytesPerRow %llu/%llu (kernel IOSurface plane layout, patch 0390)",(unsigned long long)row,(unsigned long long)row1]);return nil;}
 const uint32_t type=surfaceOSType(surface);
 NmbTexture *handle=nmb_texture_new_on_surface_plane(buffer.handle,&descriptor,offset,row,true,type,plane,IOSurfaceGetWidth(surface),
                                                       IOSurfaceGetHeight(surface),offset1,row1);
 if(!handle){
  const uint32_t raw=(uint32_t)IOSurfaceGetPixelFormat(surface);
  noteRefused([NSString stringWithFormat:@"texture fmt %lu usage 0x%lx over plane %lu of %zu of a '%c%c%c%c' surface",(unsigned long)d.pixelFormat,
    (unsigned long)d.usage,(unsigned long)plane,planes,(char)(raw>>24),(char)(raw>>16),(char)(raw>>8),(char)raw],lastError());
  return nil;
 }
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=offset;texture.rowBytes=row;return texture;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
 if(!surface || !d){NBLOG(@"native-metal: iosurface tex: nil surface or desc");return nil;}
 const size_t planes=IOSurfaceGetPlaneCount(surface);
 void *base=IOSurfaceGetBaseAddress(surface);const size_t page=(size_t)getpagesize(),allocation=IOSurfaceGetAllocSize(surface);
 NBLOG(@"native-metal: iosurface tex plane %lu planes %zu base %p page %zu alloc %zu bpr %zu w %zu h %zu fmt 0x%x id %u mtlfmt=%lu",(unsigned long)plane,planes,base,page,allocation,(size_t)IOSurfaceGetBytesPerRow(surface),(size_t)IOSurfaceGetWidth(surface),(size_t)IOSurfaceGetHeight(surface),(unsigned)IOSurfaceGetPixelFormat(surface),(unsigned)IOSurfaceGetID(surface),(unsigned long)d.pixelFormat);
 if(!planes && IOSurfaceGetPixelFormat(surface)==0x77333072 && base && !((uintptr_t)base&3)){
  static std::atomic<int> h3sb{0};
  if(h3sb++<12){
   const uint8_t *sbp=(const uint8_t *)base; const size_t sbw=IOSurfaceGetWidth(surface),sbh=IOSurfaceGetHeight(surface),sbr=IOSurfaceGetBytesPerRow(surface);
   if(sbw && sbh && sbr>=sbw*4 && sbr*sbh<=IOSurfaceGetAllocSize(surface)){
    int nz=0; for(int yy=0;yy<16;yy++)for(int xx=0;xx<16;xx++){uint32_t v;memcpy(&v,sbp+sbr*((sbh*(size_t)yy)/16)+(((sbw*(size_t)xx)/16)*4),4);if(v)nz++;}
    uint32_t p0=0,pc=0; memcpy(&p0,sbp,4); memcpy(&pc,sbp+sbr*(sbh/2)+(sbw/2)*4,4);
    NBLOG(@"HD11 surfpix id=%u %zux%zu row=%zu nz=%d/256 p0=%08x pc=%08x",(unsigned)IOSurfaceGetID(surface),sbw,sbh,sbr,nz,p0,pc);
   }
  }
 }
 if(plane && plane>=planes){NBLOG(@"native-metal: iosurface tex: plane out of range");return nil;}
 if(!page || (page&(page-1)) || !base || ((uintptr_t)base&(page-1)) || !allocation || allocation>SIZE_MAX-(page-1)){NBLOG(@"native-metal: iosurface tex: early gate base/page/alloc");return nil;}
 const size_t bytes=(allocation+page-1)&~(page-1);
 NBBuffer *buffer=surfaceBuffer(surface,base,bytes);if(!buffer){NBLOG(@"native-metal: iosurface tex: surfaceBuffer nil");return nil;}
 NBTexture *texture=planes?textureOnSurfacePlane(buffer,d,surface,plane):textureOnBuffer(buffer,d,0,IOSurfaceGetBytesPerRow(surface),true);
 if(!texture){NBLOG(@"native-metal: iosurface tex: textureOn%s nil",planes?"SurfacePlane":"Buffer");return nil;}
 static std::atomic<bool> told{false};
 if(planes && !told.exchange(true))NBLOG(@"native-metal: first texture over a surface with planes: fmt %lu, plane %lu of %zu, OSType 0x%08x (flame/0016)",
   (unsigned long)d.pixelFormat,(unsigned long)plane,planes,(unsigned)IOSurfaceGetPixelFormat(surface));
 // laurel (flame/0020): the kernel keeps 'w30r', 'l10r', 'w30R' as BGRA for its CPU clients, so backboardd's GL cannot tell from the OSType what is
 // drawn here: BGR10_XR words read as BGRA were the Astronomy poster's false colours (boot 2026-11-01 20:15). The pixel format goes into the surface's values.
 if(!planes && IOSurfaceGetPixelFormat(surface)=='BGRA' && d.pixelFormat!=MTLPixelFormatBGRA8Unorm && d.pixelFormat!=MTLPixelFormatBGRA8Unorm_sRGB){
  IOSurfaceSetValue(surface,CFSTR("LaurelMetalFormat"),(__bridge CFTypeRef)@((int)d.pixelFormat));
  static std::atomic<bool> marked{false};
  if(!marked.exchange(true))NBLOG(@"native-metal: first texture of another format over a BGRA surface: fmt %lu, surface %u: LaurelMetalFormat set (flame/0020)",(unsigned long)d.pixelFormat,(unsigned)IOSurfaceGetID(surface));
 }
 texture.surface=(IOSurfaceRef)CFRetain(surface);texture.surfacePlane=plane;return (id<MTLTexture>)texture;
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
 const void *bytes=nullptr;size_t size=0;dispatch_data_t mapped=dispatch_data_create_map(data,&bytes,&size);
 const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes,size,false);(void)mapped;gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,[NSString stringWithFormat:@"library (data, %zu bytes)",size],nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;[library hashBytes:bytes length:size];if(error)*error=nil;return (id<MTLLibrary>)library;
}
- (id<MTLLibrary>)newLibraryWithFile:(NSString *)path error:(NSError **)error {
 NSData *bytes=path?[NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:error]:nil;if(!bytes)return nil;
 const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes.bytes,bytes.length,false);gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,[NSString stringWithFormat:@"library %@ (%lu bytes)",path,(unsigned long)bytes.length],nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;[library hashBytes:bytes.bytes length:bytes.length];if(error)*error=nil;
 NBLOG(@"native-metal: library loaded %@ (%lu bytes, %u functions)",path,(unsigned long)bytes.length,nmb_library_function_count(handle));
 return (id<MTLLibrary>)library;
}
- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError **)error {
 if(!url.isFileURL){if(error)*error=nbError(@"a file URL is required");return nil;}
 return [(id<MTLDevice>)self newLibraryWithFile:url.path error:error];
}
- (id<MTLLibrary>)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError **)error {
 NSURL *url=[bundle URLForResource:@"default" withExtension:@"metallib"];
 if(!url){if(error)*error=nbError(@"the bundle has no default.metallib");return nil;}
 return [(id<MTLDevice>)self newLibraryWithURL:url error:error];
}
- (id<MTLLibrary>)newDefaultLibrary {return [(id<MTLDevice>)self newDefaultLibraryWithBundle:[NSBundle mainBundle] error:nil];}
// NegroniMetal (flame/0009, flame/0011): MSL source. WebGPU.framework (20H392, Safari's GPU process com.apple.WebKit.GPU) builds every
// shader from WGSL as MSL text ("#include <metal_stdlib>") and calls newLibraryWithSource:options:error: (out/metal/spi/WebGPU.strings.txt),
// as do ANGLE's Metal back end (WebGL) and apps. -[_MTLDevice newLibraryWithSource:...] goes to MTLCompilerService over XPC, which never ran
// on this device (no "exec MTLCompilerService" in any usblog; the caller faulted, metalprobe 2026-10-26 03:33).
// flame/0011: Apple's front end runs in this process instead (negroni_msl.h): libGPUCompiler's MTLGPUCompilerBuildFromSourceToBuffer, the
// call MTLCompilerService's MTLCompilerObject::buildRequest makes (20H392 0x1bbdabd58), gives a metallib (AIR 2.5 per function on 31001.722
// [I]); it goes through nmb_library_new like a file's. A compile error answers nil + an NSError with the compiler's text.
// NEGRONIMETAL_MSL_FRONTEND (NMTL_DIR/env): unset/1/inproc = in this process (default); xpc = the base class's compile (MTLCompilerService);
// 0/off = the clean refusal of flame/0009. Crash guard: a marker file (NMTL_DIR/strikes/msl-<process>, else the temporary directory) holds the
// boot session during each compile; a process that finds its marker from this boot died in a compile and refuses from then on (rm to re-arm).
static std::atomic<uint64_t> gSourceLibraries,gSourceLibraryFailures;
static Timed gTimeSourceCompile;
static int mslFrontEndMode() {   // 0 refuse, 1 in process, 2 XPC (base class)
 static int mode=-1;
 if(mode<0){
  const char *e=getenv("NEGRONIMETAL_MSL_FRONTEND");
  mode=!e || !e[0] || !strcmp(e,"1") || !strcmp(e,"inproc")?1:!strcmp(e,"xpc")?2:0;
 }
 return mode;
}
static std::string bootSession() {
 char uuid[64]={0};size_t n=sizeof(uuid)-1;
 if(sysctlbyname("kern.bootsessionuuid",uuid,&n,nullptr,0)!=0)return "";
 return std::string(uuid);
}
static NSString *mslMarkerPath() {
 static NSString *path;
 static dispatch_once_t once;
 dispatch_once(&once,^{
  NSString *name=[@"msl-" stringByAppendingString:@(getprogname())];
  NSString *dir=@NMTL_DIR "/strikes";
  if(access(dir.UTF8String,W_OK)!=0)dir=NSTemporaryDirectory();
  path=dir?[dir stringByAppendingPathComponent:name]:nil;
 });
 return path;
}
// true: this process may compile. Checks the marker once per process.
static bool mslGuardAllows(NSString **why) {
 static int allowed=-1;
 static std::mutex lock;
 std::lock_guard<std::mutex> g(lock);
 if(allowed<0){
  allowed=1;
  NSString *path=mslMarkerPath();
  NSString *old=path?[NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil]:nil;
  const std::string boot=bootSession();
  if(old.length && !boot.empty() && [old hasPrefix:@(boot.c_str())]){
   allowed=0;
   NBLOG(@"native-metal: newLibraryWithSource: an earlier %s died in the MSL front end this boot (%@): MSL source refused in this process (rm the file to re-arm)",getprogname(),path);
  }
 }
 if(!allowed && why)*why=@"an earlier process of this name died in the MSL front end this boot";
 return allowed==1;
}
// The marker exists while any compile of this process runs (compiles on several threads share it).
static void mslMark(bool on) {
 static std::mutex lock;
 static int running;
 std::lock_guard<std::mutex> g(lock);
 NSString *path=mslMarkerPath();
 if(!path)return;
 if(on){
  if(running++==0){const std::string boot=bootSession()+"\n";[[NSData dataWithBytes:boot.data() length:boot.size()] writeToFile:path atomically:NO];}
 } else if(--running==0)unlink(path.UTF8String);
}
// MTLCompileOptions -> the front end's option text, as Metal's client writes it (20H392 Metal strings "-std=metal%u.%u ", "-std=ios-metal%u.%u ",
// "-ffast-math ", "-fno-fast-math ", "-fpreserve-invariance "), plus NEGRONIMETAL_MSL_OPTIONS.
static std::string mslOptions(MTLCompileOptions *o) {
 std::string out;
 if(!o || o.fastMathEnabled)out+="-ffast-math ";else out+="-fno-fast-math ";
 if(o){
  const NSUInteger v=(NSUInteger)o.languageVersion;
  if(v){char b[48];const unsigned major=(unsigned)(v>>16),minor=(unsigned)(v&0xffff);
   snprintf(b,sizeof(b),major>=3?"-std=metal%u.%u ":"-std=ios-metal%u.%u ",major,minor);out+=b;}
  if(@available(iOS 14.0, macOS 11.0, *)){if(o.preserveInvariance)out+="-fpreserve-invariance ";}
  NSDictionary *macros=o.preprocessorMacros;
  for(NSString *key in macros){
   NSObject *value=macros[key];
   NSString *text=[value isKindOfClass:[NSNumber class]]?[(NSNumber *)value stringValue]:[NSString stringWithFormat:@"%@",value];
   // the front end splits its option text at blanks: a macro whose name or value holds one is skipped (logged once)
   NSCharacterSet *blank=[NSCharacterSet whitespaceAndNewlineCharacterSet];
   if([key rangeOfCharacterFromSet:blank].location!=NSNotFound || [text rangeOfCharacterFromSet:blank].location!=NSNotFound){
    static std::atomic<int> skipped;
    if(skipped++==0)NBLOG(@"native-metal: newLibraryWithSource: preprocessor macro %@ skipped: its name or value holds a blank (logged once)",key);
    continue;
   }
   out+="-D";out+=key.UTF8String;
   if(text.length){out+="=";out+=text.UTF8String;}
   out+=" ";
  }
 }
 if(const char *extra=getenv("NEGRONIMETAL_MSL_OPTIONS")){out+=extra;out+=" ";}
 return out;
}
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error {
 if(!source.length){if(error)*error=nbError(@"newLibraryWithSource: empty source");return nil;}
 const int mode=mslFrontEndMode();
 if(mode==0){
  const uint64_t n=++gSourceLibraryFailures;
  if(n==1)NBLOG(@"native-metal: newLibraryWithSource: refused (%lu chars; NEGRONIMETAL_MSL_FRONTEND=0)",(unsigned long)source.length);
  journal(std::string("L source refused (NEGRONIMETAL_MSL_FRONTEND=0)"));
  if(error)*error=nbError(@"newLibraryWithSource: MSL source is not compiled on this device (NEGRONIMETAL_MSL_FRONTEND=0)");
  return nil;
 }
 const uint64_t began=nowUs();
 NSData *air=nil;
 const char *how="";
 if(mode==1){
  NSString *why=nil;
  if(!mslGuardAllows(&why)){
   gSourceLibraryFailures++;
   if(error)*error=nbError([@"newLibraryWithSource: " stringByAppendingString:why]);
   return nil;
  }
  const std::string opts=mslOptions(options);
  void *lib=nullptr;size_t size=0;char *log=nullptr;int driver=0;
  mslMark(true);
  const int ok=nmsl_compile_msl(source.UTF8String,opts.c_str(),&lib,&size,&log,&driver);
  mslMark(false);
  gTimeSourceCompile.add(began);
  NSString *text=log?[NSString stringWithUTF8String:log]:nil;
  free(log);
  if(!ok){
   const uint64_t n=++gSourceLibraryFailures;
   if(n<=8 || (n&(n-1))==0)
    NBLOG(@"native-metal: newLibraryWithSource: MSL front end refused %lu chars in %llu ms (options \"%s\"%s): %@",(unsigned long)source.length,
          (unsigned long long)((nowUs()-began)/1000),opts.c_str(),driver?", driver flags":"",text?:@"no log");
   journal(std::string("L source failed: ")+std::string(text?text.UTF8String:"no log").substr(0,200));
   if(error)*error=nbError([NSString stringWithFormat:@"Compilation failed: \n\n%@",text?:@"(no compiler log)"]);
   return nil;
  }
  air=[NSData dataWithBytesNoCopy:lib length:size freeWhenDone:YES];
  how=driver?"in process, driver flags":"in process";
 } else {
  id apple=nil;NSError *appleError=nil;
  Class base=objc_getClass("_MTLDevice");
  Method m=base?class_getInstanceMethod(base,@selector(newLibraryWithSource:options:error:)):nullptr;
  if(!m){if(error)*error=nbError(@"newLibraryWithSource: no MSL front end (_MTLDevice lacks the method)");return nil;}
  NBLOG(@"native-metal: newLibraryWithSource: trying MTLCompilerService (%lu chars; NEGRONIMETAL_MSL_FRONTEND=xpc)",(unsigned long)source.length);
  @try{apple=((id(*)(id,SEL,NSString *,MTLCompileOptions *,NSError **))method_getImplementation(m))(self,@selector(newLibraryWithSource:options:error:),source,options,&appleError);}
  @catch(NSException *ex){apple=nil;appleError=nbError([NSString stringWithFormat:@"MSL front end raised %@: %@",ex.name,ex.reason]);}
  if(!apple){
   gSourceLibraryFailures++;
   NSString *why=appleError.localizedDescription?:@"nil without an error";
   NBLOG(@"native-metal: newLibraryWithSource: MTLCompilerService refused %lu chars in %llu ms: %@",(unsigned long)source.length,(unsigned long long)((nowUs()-began)/1000),why);
   if(error)*error=appleError?:nbError(@"MSL front end refused");
   return nil;
  }
  if([apple respondsToSelector:@selector(bitcodeData)])air=((NSData *(*)(id,SEL))objc_msgSend)(apple,@selector(bitcodeData));
  how="MTLCompilerService";
 }
 if(!air.length){
  gSourceLibraryFailures++;
  NBLOG(@"native-metal: newLibraryWithSource: no bitcode from the MSL front end (%s)",how);
  if(error)*error=nbError(@"newLibraryWithSource: no bitcode from the MSL front end");
  return nil;
 }
 const unsigned char *head=(const unsigned char *)air.bytes;
 const bool metallib=air.length>=4 && memcmp(head,"MTLB",4)==0;
 const uint64_t translated=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,air.bytes,air.length,!metallib);gTimeLibrary.add(translated);
 if(!handle){
  gSourceLibraryFailures++;
  NBLOG(@"native-metal: newLibraryWithSource: %lu bytes (%02x%02x%02x%02x, %s, %s) refused by the runtime: %@",(unsigned long)air.length,head[0],head[1],head[2],
        head[3],metallib?"metallib":"bare AIR",how,lastError());
  return failWith<id<MTLLibrary>>(error,@"library (MSL source)",nil);
 }
 const uint64_t n=++gSourceLibraries;
 if(n<=8 || (n&(n-1))==0)
  NBLOG(@"native-metal: newLibraryWithSource #%llu: %lu chars -> %lu bytes %s (%s) in %llu ms, library %llu ms (%s)",(unsigned long long)n,
        (unsigned long)source.length,(unsigned long)air.length,metallib?"metallib":"bare AIR",how,(unsigned long long)((translated-began)/1000),
        (unsigned long long)((nowUs()-translated)/1000),getprogname());
 journal(std::string("L source ")+std::to_string(source.length)+" chars -> "+std::to_string(air.length)+" bytes ("+how+")");
 NBLibrary *library=[NBLibrary new];library.handle=handle;[library hashBytes:air.bytes length:air.length];if(error)*error=nil;return (id<MTLLibrary>)library;
}
- (void)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options completionHandler:(MTLNewLibraryCompletionHandler)handler {
 NSError *error=nil;id<MTLLibrary> library=[(id<MTLDevice>)self newLibraryWithSource:source options:options error:&error];
 if(handler)handler(library,error);
}
// NegroniMetal (flame/0011): argument buffers through metal2vulkan's MTLArgumentEncoder (argument_encoder.rs); WebGPU builds its bind groups
// with newArgumentEncoderWithArguments: (MTLArgumentDescriptor array). argumentBuffersSupport is the runtime's own answer (Tier1 with buffer
// device addresses, Tier2 with descriptor indexing too: metal2vulkan device/metal.rs).
- (id<MTLArgumentEncoder>)newArgumentEncoderWithArguments:(NSArray<MTLArgumentDescriptor *> *)arguments {
 std::vector<NmbArgumentDescriptor> list;
 for(MTLArgumentDescriptor *a in arguments)
  list.push_back(NmbArgumentDescriptor{(uint64_t)a.dataType,(uint64_t)a.index,(uint64_t)a.arrayLength,(uint64_t)a.access,(uint64_t)a.textureType,
                                       (uint64_t)a.constantBlockAlignment});
 NmbArgumentEncoder *handle=nmb_argument_encoder_new(gDevice,list.data(),list.size());
 if(!handle){
  static std::atomic<uint64_t> refused;
  if(refused++<4)NBLOG(@"native-metal: newArgumentEncoderWithArguments: (%lu arguments) refused: %@",(unsigned long)arguments.count,lastError());
  return nil;
 }
 return nbArgumentEncoder(handle);
}
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferBinding:(id<MTLBufferBinding>)binding {
 static std::atomic<uint64_t> asked;
 if(asked++==0)NBLOG(@"native-metal: newArgumentEncoderWithBufferBinding: unsupported (no reflection objects here): nil (logged once)");
 (void)binding;return nil;
}
// NegroniMetal (flame/0011): indirect command buffers are not bridged: nil, logged once (WebGPU then has no render bundles).
- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor maxCommandCount:(NSUInteger)count
                                                               options:(MTLResourceOptions)options {
 static std::atomic<uint64_t> asked;
 if(asked++==0){
  NBLOG(@"native-metal: newIndirectCommandBufferWithDescriptor: (%lu commands) unsupported: nil (logged once)",(unsigned long)count);
  if(gMissing)gMissing("NativeBridgeMetalDevice","newIndirectCommandBufferWithDescriptor:maxCommandCount:options: (answered nil)");
 }
 (void)descriptor;(void)options;return nil;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function error:(NSError **)error {
 return [(id<MTLDevice>)self newComputePipelineStateWithFunction:function options:MTLPipelineOptionNone reflection:nil error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function options:(MTLPipelineOption)options
                                                         reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 if(pipelinesStopped(error))return nil;
 if(![(id)function isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign function");return nil;}
 const NmbPipelineOptions creation={(uint64_t)options,nullptr,0};
 const uint64_t pipelineBegan=nowUs();
 NmbComputePipeline *handle=nmb_compute_pipeline_new_with_options(gDevice,[(NBFunction *)function handle],&creation);gTimePipeline.add(pipelineBegan);
 if(!handle)return failWith<id<MTLComputePipelineState>>(error,[NSString stringWithFormat:@"compute pipeline (%@)",[(id<MTLFunction>)function name]?:@"-"],nil);
 NBComputePipeline *state=[NBComputePipeline new];state.handle=handle;gPipelines++;if(error)*error=nil;return (id<MTLComputePipelineState>)state;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)options
                                                       reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 if(pipelinesStopped(error))return nil;
 NmbComputePipelineDescriptor p={};if(!computeDescriptor(d,&p,error))return nil;
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error))return nil;
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 const uint64_t pipelineBegan=nowUs();
 NmbComputePipeline *handle=nmb_compute_pipeline_new_with_descriptor(gDevice,&p,&creation);gTimePipeline.add(pipelineBegan);
 if(!handle)return failWith<id<MTLComputePipelineState>>(error,[NSString stringWithFormat:@"compute pipeline '%@' (%@)",d.label?:@"",d.computeFunction.name?:@"-"],nil);
 NBComputePipeline *state=[NBComputePipeline new];state.handle=handle;state.label=d.label;gPipelines++;
 if(error)*error=nil;return (id<MTLComputePipelineState>)state;
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error {
 return [(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:d options:MTLPipelineOptionNone reflection:nil error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                                                        reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 if(pipelinesStopped(error))return nil;
 auto *p=new NmbRenderPipelineDescriptor();
 if(!renderDescriptor(d,p,error)){delete p;return nil;}
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error)){delete p;return nil;}
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 NBFunction *vf=(NBFunction *)d.vertexFunction;
 NBFunction *ff=[d.fragmentFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.fragmentFunction:nil;
 const uint64_t pipelineBegan=nowUs();const NBCost costBegan=NBCost::now();
 h3_try_swizzle();
 const bool nbInt=nbInterestingName(vf.name)||nbInterestingName(ff.name);
 if(nbInt)NBLOG(@"native-metal: pipeline begin label='%@' v=%@ f=%@ color=%lu depth=%lu samples=%lu",d.label?:@"",vf.name?:@"-",ff.name?:@"-",(unsigned long)d.colorAttachments[0].pixelFormat,(unsigned long)d.depthAttachmentPixelFormat,(unsigned long)d.rasterSampleCount);
 NmbRenderPipeline *handle=renderPipelineWithAutoLink(p,&creation,vf,ff);delete p;gTimePipeline.add(pipelineBegan);
 journalRenderPipeline(d,pipelineBegan,handle?nullptr:nmb_last_error(),gJournalPath.empty()?std::string():NBCost::now().since(costBegan));
 if(nbInt)NBLOG(@"native-metal: pipeline end label='%@' ok=%d err=%@",d.label?:@"",handle?1:0,handle?@"-":lastError());
 if(!handle)return failWith<id<MTLRenderPipelineState>>(error,[NSString stringWithFormat:@"render pipeline '%@' (%@ / %@, color0 fmt %lu, depth fmt %lu, samples %lu)",
   d.label?:@"",d.vertexFunction.name?:@"-",d.fragmentFunction.name?:@"-",(unsigned long)d.colorAttachments[0].pixelFormat,(unsigned long)d.depthAttachmentPixelFormat,(unsigned long)d.rasterSampleCount],nil);
 NBRenderPipeline *state=[NBRenderPipeline new];state.handle=handle;gPipelines++;
 if(h3IsBgName(vf.name)||h3IsBgName(ff.name))state.h3Tag=[NSString stringWithFormat:@"%@/%@",vf.name?:@"-",ff.name?:@"-"];
 if(error)*error=nil;return (id<MTLRenderPipelineState>)state;
}
// SPI: a precompiled Apple GPU pipeline library holds binaries this GPU cannot execute. Refuse with
// the real reason so the caller builds its pipelines from the Metal library instead.
- (id)newPipelineLibraryWithFilePath:(NSString *)path error:(NSError **)error {
 if(error)*error=nbError([NSString stringWithFormat:@"no pipeline library on this GPU: %@",path.lastPathComponent]);
 return nil;
}
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)d error:(NSError **)error {
 if(d.url && !d.url.isFileURL){if(error)*error=nbError(@"a file URL is required");return nil;}
 NmbBinaryArchive *handle=nmb_binary_archive_new(gDevice,d.url?d.url.fileSystemRepresentation:nullptr);
 if(!handle)return failWith<id<MTLBinaryArchive>>(error,@"binary archive",nil);
 NBBinaryArchive *archive=[NBBinaryArchive new];archive.handle=handle;if(error)*error=nil;return (id<MTLBinaryArchive>)archive;
}
- (NSUInteger)requiredLinearTextureBytesPerRowForDescriptor:(MTLTextureDescriptor *)d {
 const uint64_t row=nmb_device_linear_bytes_per_row(gDevice,d.pixelFormat,d.width);
 if(!row)NBLOG(@"native-metal: requiredLinearTextureBytesPerRow: %@",lastError());
 return row;
}
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
 NmbSamplerDescriptor s={(uint64_t)d.minFilter,(uint64_t)d.magFilter,(uint64_t)d.mipFilter,(uint64_t)d.sAddressMode,(uint64_t)d.tAddressMode,(uint64_t)d.rAddressMode,
     (uint64_t)d.borderColor,(uint64_t)d.normalizedCoordinates,d.maxAnisotropy,(uint64_t)d.compareFunction,(uint64_t)d.lodAverage,d.lodMinClamp,d.lodMaxClamp};
 NmbSampler *handle=nmb_sampler_new(gDevice,&s);
 if(!handle){NBLOG(@"native-metal: sampler refused: %@",lastError());return nil;}
 NBSampler *sampler=[NBSampler new];sampler.handle=handle;return (id<MTLSamplerState>)sampler;
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
 auto face=[](MTLStencilDescriptor *s)->NmbStencil {
  return {(uint64_t)s.stencilCompareFunction,(uint64_t)s.stencilFailureOperation,(uint64_t)s.depthFailureOperation,(uint64_t)s.depthStencilPassOperation,s.readMask,s.writeMask};
 };
 NmbDepthStencilDescriptor s={(uint64_t)d.depthCompareFunction,(uint64_t)d.depthWriteEnabled,face(d.frontFaceStencil),face(d.backFaceStencil)};
 NmbDepthStencil *handle=nmb_depth_stencil_new(gDevice,&s);
 if(!handle){NBLOG(@"native-metal: depth/stencil state refused: %@",lastError());return nil;}
 NBDepthStencil *state=[NBDepthStencil new];state.handle=handle;return (id<MTLDepthStencilState>)state;
}
@end

// The device queries the runtime answers (nmb_device_answer_selector), as methods of the device class. One without an argument is read once
// and installed only where the device has an answer of its own; one with an argument asks the runtime each call, and a refusal answers 0/NO
// with the reason logged.
static std::unordered_map<SEL,uint64_t> gAnswers;
static NSUInteger countAnswer(id,SEL cmd) {return (NSUInteger)gAnswers.at(cmd);}
static BOOL flagAnswer(id,SEL cmd) {return gAnswers.at(cmd)!=0;}
static uint64_t askAnswer(SEL cmd,NSUInteger arg) {
 uint64_t value=0;
 if(!nmb_device_answer(gDevice,sel_getName(cmd),arg,&value)){NBLOG(@"native-metal: %s(%lu): %@",sel_getName(cmd),(unsigned long)arg,lastError());return 0;}
 return value;
}
static NSUInteger countArgAnswer(id,SEL cmd,NSUInteger arg) {return (NSUInteger)askAnswer(cmd,arg);}
static BOOL flagArgAnswer(id,SEL cmd,NSUInteger arg) {return askAnswer(cmd,arg)!=0;}
// NegroniMetal: answers for the queries the runtime has none of its own for on the Adreno 730 (Turnip). Each is what the A730 has or a NO
// that claims nothing: gpuCoreCount = 4 SP cores (Mesa freedreno_devices.py FD730: num_ccu 4 = num_sp_cores); maxComputeThreadgroupMemory
// = the runtime's maxThreadgroupMemoryLength (Turnip's maxComputeSharedMemorySize, 32 KiB); maxVertexAmplificationCount = 2 where the runtime
// supports an amplification count of 2, else 1; isLargeMRTSupported, supportsComputeCompressedTextureWrite and supportsConditionalLoadStore
// are Apple-GPU features (no Vulkan form): NO.
static bool fallbackAnswer(const char *name,uint64_t *value) {
 if(!strcmp(name,"gpuCoreCount")){*value=gName && [gName containsString:@" 610"]?1:4;return true;} // laurel: Mesa FD610 num_ccu 1, FD730 4
 if(!strcmp(name,"maxComputeThreadgroupMemory")){
  if(!nmb_device_answer(gDevice,"maxThreadgroupMemoryLength",0,value) || !*value)*value=32768;
  return true;
 }
 if(!strcmp(name,"maxVertexAmplificationCount")){
  uint64_t two=0;*value=nmb_device_answer(gDevice,"supportsVertexAmplificationCount:",2,&two) && two?2:1;return true;
 }
 if(!strcmp(name,"isLargeMRTSupported") || !strcmp(name,"supportsComputeCompressedTextureWrite") || !strcmp(name,"supportsConditionalLoadStore")){
  *value=0;return true;
 }
 return false;
}
static void installAnswers(Class cls) {
 uint32_t kind=0;
 for(size_t i=0;const char *name=nmb_device_answer_selector(i,&kind);i++) {
  SEL sel=sel_registerName(name);uint64_t value=0;
  switch(kind) {
  case NMB_ANSWER_COUNT: case NMB_ANSWER_FLAG:
   if(!nmb_device_answer(gDevice,name,0,&value)){
    if(!fallbackAnswer(name,&value)){NBLOG(@"native-metal: no device answer: %@",lastError());continue;}
    NBLOG(@"native-metal: %s = %llu (NegroniMetal answer for %@)",name,(unsigned long long)value,gName);
   }
   // Extended-range 10-bit (XR10) framebuffers are withheld: this display chain presents 8-bit BGRX scanout only. The render server picks its
   // wide-gamut 64-bit (and Apple-compressed) framebuffer when a device offers them, and the display driver could not show it (int-089: the
   // swap's surface was '&w4a', 8 bytes per pixel, and every swap was refused).
   if(!strcmp(name,"supportsExtendedXR10Formats"))value=0;
   gAnswers[sel]=value;
   class_addMethod(cls,sel,kind==NMB_ANSWER_COUNT?(IMP)countAnswer:(IMP)flagAnswer,kind==NMB_ANSWER_COUNT?"Q16@0:8":"B16@0:8");
   break;
  case NMB_ANSWER_COUNT_ARG: class_addMethod(cls,sel,(IMP)countArgAnswer,"Q24@0:8Q16");break;
  case NMB_ANSWER_FLAG_ARG: class_addMethod(cls,sel,(IMP)flagArgAnswer,"B24@0:8Q16");break;
  }
 }
}

extern "C" id native_bridge_metal_open(const char *loader,const char *cache,uint64_t registryID,void (*missing)(const char *,const char *)) {
 if(gDeviceObject)return gDeviceObject;
 gMissing=missing;gInFlight=[NSMutableSet set];
 gDevice=nmb_device_open(loader,cache);
 if(!gDevice){NBLOG(@"native-metal: device refused: %s",nmb_last_error());return nil;}
 if(cache){gJournalPath=std::string(cache)+"/pipelines.log";gJournalBegan=nowUs();}
 char name[128]={};nmb_device_name(gDevice,name,sizeof name);gName=[NSString stringWithUTF8String:name];gRegistryID=registryID;
 gTargetDeviceInfo.name=strdup(name);   // NegroniMetal: lives as long as the process
 // NegroniMetal: the IOSurface seed bump after GPU writes (-finish): off in backboardd; NEGRONIMETAL_SEED_BUMP=0/1 overrides
 if(const char *bump=getenv("NEGRONIMETAL_SEED_BUMP"))gSeedBump=bump[0]!='0';else gSeedBump=strcmp(getprogname(),"backboardd")!=0;
 // The target families supportsFamily: answers true, with the rows of Apple's tables the device does not meet in them (nmb_device_family_waivers).
 {char waived[4096]={};nmb_device_family_waivers(gDevice,waived,sizeof waived);
  for(char *line=waived,*next;*line;line=next){next=strchr(line,'\n');if(next)*next++=0;else next=line+strlen(line);journal(std::string("F ")+line);}}
 Class base=objc_getClass("_MTLDevice");
#if !TARGET_OS_IPHONE
 // Host instrument: on NSObject every selector a client sends that this file lacks reaches the missing hook, instead of the host's
 // own _MTLDevice implementation.
 if(getenv("NMB_DEVICE_BASE_NSOBJECT"))base=[NSObject class];
#endif
#if TARGET_OS_IPHONE
 // The dynamic subclass adds no instance variables, so any base size works (iPadOS 17.7.11: 536 bytes).
 if(!base){NBLOG(@"native-metal: no _MTLDevice");return nil;}
 NBLOG(@"native-metal: _MTLDevice is %zu bytes",class_getInstanceSize(base));
#endif
 if(!base)base=[NSObject class];
 Class cls=objc_allocateClassPair(base,"NativeBridgeMetalDevice",0);if(!cls)return nil;
 unsigned count=0;Method *methods=class_copyMethodList([NBDeviceMethods class],&count);
 for(unsigned i=0;i<count;i++)class_addMethod(cls,method_getName(methods[i]),method_getImplementation(methods[i]),method_getTypeEncoding(methods[i]));
 free(methods);installAnswers(cls);class_addProtocol(cls,@protocol(MTLDevice));
 // The original registration (_MTLAddDevice) asserts that a plugin's device conforms to Metal's private device protocol as well; the target's own
 // drivers get it from their IOGPU base class. Conformance only answers conformsToProtocol:, the methods are still looked up one by one.
 if(Protocol *spi=objc_getProtocol("MTLDeviceSPI"))class_addProtocol(cls,spi);
 // SweetMetal2: Metal checks textures against its private implementation protocol too, and NSLogs "texture is not a
 // MTLTextureImplementation." on every miss (~600 lines/s from backboardd while scrolling).
 {Protocol *tp=objc_getProtocol("MTLTextureImplementation");if(tp)class_addProtocol([NBTexture class],tp);
  NBLOG(@"native-metal: MTLTextureImplementation %s",tp?([NBTexture conformsToProtocol:tp]?"adopted":"not adopted"):"missing");}
 // NegroniMetal (flame/0012): the public Metal protocols. MetalPerformanceShaders (20H392 MPSCore) asks
 // `conformsToProtocol:@protocol(MTLCommandBuffer)` in -[MPSCommandBufferImageCache initWithCommandBuffer:computeEncoder:],
 // answers nil on NO, and MPSAutoCache's constructor then dereferences the nil (SpringBoard -[SUICOrbView _drawSiriFrame:],
 // SIGSEGV far 0x18, 2026-10-26). The classes implement the selectors one by one (doesNotRecognizeSelector: reports a gap), so
 // conformance is declared here at run time, not in the @interface (no compile-time audit of the long protocols).
 // @protocol() literals, not objc_getProtocol(name): the runtime only knows a protocol some loaded image references, and 20H392
 // Metal registers MTLCommandBuffer but not MTLCommandQueue, MTLHeap or the encoder protocols (metalprobe: 15 of 20 by name).
 {struct{Class cls;Protocol *proto;}adopt[]={
   {[NBBuffer class],@protocol(MTLBuffer)},{[NBTexture class],@protocol(MTLTexture)},{[NBLibrary class],@protocol(MTLLibrary)},
   {[NBComputePipeline class],@protocol(MTLComputePipelineState)},{[NBRenderPipeline class],@protocol(MTLRenderPipelineState)},
   {[NBSampler class],@protocol(MTLSamplerState)},{[NBDepthStencil class],@protocol(MTLDepthStencilState)},
   {[NBEvent class],@protocol(MTLEvent)},{[NBSharedEvent class],@protocol(MTLSharedEvent)},{[NBFence class],@protocol(MTLFence)},
   {[NBQueue class],@protocol(MTLCommandQueue)},{[NBCommandBuffer class],@protocol(MTLCommandBuffer)},{[NBHeap class],@protocol(MTLHeap)},
   {[NBEncoder class],@protocol(MTLCommandEncoder)},{[NBComputeEncoder class],@protocol(MTLComputeCommandEncoder)},
   {[NBRenderEncoder class],@protocol(MTLRenderCommandEncoder)},{[NBBlitEncoder class],@protocol(MTLBlitCommandEncoder)},
   {[NBBinaryArchive class],@protocol(MTLBinaryArchive)},{[NBArgumentEncoder class],@protocol(MTLArgumentEncoder)},{[NBFunction class],@protocol(MTLFunction)}};
  unsigned adopted=0;
  for(size_t i=0;i<sizeof adopt/sizeof adopt[0];i++){
   if(!class_conformsToProtocol(adopt[i].cls,adopt[i].proto))class_addProtocol(adopt[i].cls,adopt[i].proto);
   if([adopt[i].cls conformsToProtocol:adopt[i].proto])adopted++;}
  NBLOG(@"native-metal: Metal protocols adopted by %u of %zu frontend classes",adopted,sizeof adopt/sizeof adopt[0]);}
 objc_registerClassPair(cls);
 gDeviceObject=[cls new];
 return gDeviceObject;
}

// Bare AIR bitcode (no metallib wrapper), which Metal itself refuses: for the bridge's own fixtures only.
extern "C" id native_bridge_metal_library_with_air(const void *bytes,size_t length) {
 NmbLibrary *handle=gDevice?nmb_library_new(gDevice,bytes,length,true):nullptr;if(!handle)return nil;
 NBLibrary *library=[NBLibrary new];library.handle=handle;[library hashBytes:bytes length:length];return library;
}
extern "C" bool native_bridge_metal_shader_cache_stats(NmbShaderCacheStats *out) {
 return gDevice && nmb_device_shader_cache_stats(gDevice,out);
}
extern "C" bool native_bridge_metal_work_stats(uint64_t out[10]) {
 return gDevice && nmb_device_work_stats(gDevice,out);
}

extern "C" void native_bridge_metal_progress(uint64_t out[4]) {
 uint64_t pending=0,oldest=0;const uint64_t now=nowUs();
 if(gInFlight)@synchronized(gInFlight){
  for(NBCommandBuffer *commandBuffer in gInFlight) {
   if(![commandBuffer isKindOfClass:[NBCommandBuffer class]] || commandBuffer.failedLocally)continue;
   pending++;
   const uint64_t at=commandBuffer.committedUs;
   if(at && now>at && now-at>oldest)oldest=now-at;
  }
 }
 out[0]=gCommits.load();out[1]=gCompleted.load();out[2]=pending;out[3]=oldest;
}

extern "C" size_t native_bridge_metal_status(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 return (size_t)snprintf(out,size,"c%llu/%llu d%llu p%llu x%llu R%llu D%llu F%llu M%llu C%llu B%llu %s | %s",(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),(unsigned long long)gCompleted.load(),
  (unsigned long long)gPipelines.load(),(unsigned long long)gProblems.load(),(unsigned long long)gPasses.load(),(unsigned long long)gDraws.load(),(unsigned long long)gFullScreenPasses.load(),(unsigned long long)(gBiggestPass.load()>>10),(unsigned long long)gDispatches.load(),(unsigned long long)gBlits.load(),gLastProblems[0],gLastProblems[1]);
}

static size_t native_bridge_metal_formats_locked(char *out,size_t size) {
 int n=snprintf(out,size,"tex x%llu f",(unsigned long long)gTextureRefusals.load());
 for(unsigned i=0;i<gFormatCount && n>0 && (size_t)n<size;i++)n+=snprintf(out+n,size-(size_t)n,"%u ",gFormats[i]);
 return n>0?(size_t)n:0;
}
// laurel (flame/0020): the objects alive now, for memory lines. out: textures, of them over surfaces, buffers, buffer bytes, heaps, heap bytes, command buffers
// alive, of them in flight, pipelines.
extern "C" __attribute__((visibility("default"))) void native_bridge_metal_objects(int64_t out[9]) {
 out[0]=gLiveTextures;out[1]=gLiveSurfaceTextures;out[2]=gLiveBuffers;out[3]=gLiveBufferBytes;out[4]=gLiveHeaps;out[5]=gLiveHeapBytes;
 out[6]=gLiveCommandBuffers;out[7]=gInFlightBuffers;out[8]=gLivePipelines;
}
extern "C" __attribute__((visibility("default"))) void native_bridge_metal_stop_new_pipelines(bool stop) {gPipelinesStopped=stop;}
// The benchmark's rows (native_bridge_metal_benchmark), kept for the telemetry table.
static std::mutex gBenchLock;
static char gBench[4][96];
static std::atomic<unsigned> gBenchRuns;
extern "C" size_t native_bridge_metal_benchmark(id device,const char *metallib,unsigned pairs,char *out,size_t size) {
 auto now=[]{return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);};
 // the first run fills rows 0-1 (Y, Y1), a later one rows 2-3 (Z, Z1), so a busy and an idle run are both kept
 const unsigned base=gBenchRuns++?2u:0u;
 auto put=[&](unsigned row,const char *format,auto... args){std::lock_guard<std::mutex> lock(gBenchLock);snprintf(gBench[base+row],sizeof gBench[base+row],format,args...);
  if(base)gBench[base+row][0]='Z';};
 // compute: a dependent integer chain (no memory), 100M steps
 uint64_t t=now(),x=0x9e3779b97f4a7c15ull;
 for(uint32_t i=0;i<100000000u;i++){x^=x<<13;x^=x>>7;x^=x<<17;}
 const uint64_t computeUs=(now()-t)/1000;
 // first touch: 32 MiB of fresh anonymous memory (the tablet's free memory is small), one store per 4 KiB page (the kernel's fault and zero-fill), then four memsets of it
 const size_t bytes=32u<<20;
 uint64_t faultUs=0,fillUs=0,shaUs=0;
 void *m=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
 if(m!=MAP_FAILED) {
  volatile uint8_t *b=(volatile uint8_t *)m;
  t=now();for(size_t at=0;at<bytes;at+=4096)b[at]=1;faultUs=(now()-t)/1000;
  t=now();for(int k=0;k<4;k++)memset(m,k,bytes);fillUs=(now()-t)/1000;
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  t=now();CC_SHA256(m,(CC_LONG)(16u<<20),digest);shaUs=(now()-t)/1000;
  x^=digest[0];
  munmap(m,bytes);
 }
 put(0,"Y cpu=%llums(100M) fault=%lluus/32MiB=%lluns/pg fill=%lluMB/s sha=%lluMB/s %llx",(unsigned long long)(computeUs/1000),
  (unsigned long long)faultUs,(unsigned long long)(faultUs*1000/8192),(unsigned long long)(fillUs?4ull*32*1000000/fillUs:0),
  (unsigned long long)(shaUs?16ull*1000000/shaUs:0),(unsigned long long)(x&0xf));
 // pipelines: the host tool's pairs, in its order
 uint64_t made=0,refused=0,createUs=0,createMax=0,drawUs=0,drawMax=0,libraryUs=0;
 @autoreleasepool {
  id<MTLDevice> dev=(id<MTLDevice>)device;NSError *error=nil;
  t=now();
  id<MTLLibrary> qc=metallib?[dev newLibraryWithURL:[NSURL fileURLWithPath:@(metallib)] error:&error]:nil;
  libraryUs=(now()-t)/1000;
  if(qc) {
   NSArray<NSString *> *names=qc.functionNames;
   id<MTLCommandQueue> queue=[dev newCommandQueue];
   MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:64 height:64 mipmapped:NO];
   td.usage=MTLTextureUsageRenderTarget;
   id<MTLTexture> target=[dev newTextureWithDescriptor:td];
   id<MTLBuffer> zeros=[dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
   unsigned n=0;
   for(NSString *name in names) {
    if(n>=pairs)break;
    id<MTLFunction> f=[qc newFunctionWithName:name];
    if(f.functionType!=MTLFunctionTypeVertex)continue;
    NSString *fragmentName=[name stringByReplacingOccurrencesOfString:@"_vert_" withString:@"_frag_"];
    if([fragmentName isEqualToString:name] || ![names containsObject:fragmentName])continue;
    ++n;
    MTLRenderPipelineDescriptor *d=[MTLRenderPipelineDescriptor new];
    d.vertexFunction=f;d.fragmentFunction=[qc newFunctionWithName:fragmentName];
    d.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    t=now();
    id<MTLRenderPipelineState> state=[dev newRenderPipelineStateWithDescriptor:d error:&error];
    const uint64_t took=(now()-t)/1000;
    if(!state){++refused;continue;}
    ++made;createUs+=took;createMax=std::max(createMax,took);
    t=now();
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=target;pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    id<MTLCommandBuffer> commands=[queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder=[commands renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:state];
    for(NSUInteger i=0;i<8;++i){[encoder setVertexBuffer:zeros offset:0 atIndex:i];[encoder setFragmentBuffer:zeros offset:0 atIndex:i];}
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];[commands commit];[commands waitUntilCompleted];
    const uint64_t drew=(now()-t)/1000;
    drawUs+=drew;drawMax=std::max(drawMax,drew);
   }
  }
 }
 put(1,"Y1 qc lib=%llums made=%llu refused=%llu create=%llums max=%llums draw=%llums max=%llums",(unsigned long long)(libraryUs/1000),
  (unsigned long long)made,(unsigned long long)refused,(unsigned long long)(createUs/1000),(unsigned long long)(createMax/1000),
  (unsigned long long)(drawUs/1000),(unsigned long long)(drawMax/1000));
 size_t at=0;
 if(out && size) {
  std::lock_guard<std::mutex> lock(gBenchLock);
  out[0]=0;for(unsigned r=base;r<base+2;r++)at+=(size_t)snprintf(out+at,size>at?size-at:0,"%s\n",gBench[r]);
 }
 return at;
}
// The telemetry table the plugin streams to the kernel's log: newline-separated rows of at most 90 characters.
extern "C" size_t native_bridge_metal_telemetry(char *out,size_t size) {
 size_t at=0;out[0]=0;
 auto row=[&](const char *format,auto... args){
  char text[200];int n=snprintf(text,sizeof text,format,args...);if(n<=0)return;if(n>90)n=90;
  if(at+(size_t)n+2>=size)return;memcpy(out+at,text,(size_t)n);at+=(size_t)n;out[at++]='\n';out[at]=0;};
 auto ms=[](uint64_t us){return (unsigned long long)(us/1000);};
 {std::lock_guard<std::mutex> lock(gBenchLock);for(unsigned r=0;r<4;r++)if(gBench[r][0])row("%.90s",gBench[r]);}
 row("S c%llu/%llu d%llu p%llu x%llu R%llu D%llu F%llu M%lluk C%llu B%llu",(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),
  (unsigned long long)gCompleted.load(),(unsigned long long)gPipelines.load(),(unsigned long long)gProblems.load(),(unsigned long long)gPasses.load(),
  (unsigned long long)gDraws.load(),(unsigned long long)gFullScreenPasses.load(),(unsigned long long)(gBiggestPass.load()>>10),
  (unsigned long long)gDispatches.load(),(unsigned long long)gBlits.load());
 row("N skipped draws=%llu refused pipelines=%llu seed-bump=%d",(unsigned long long)gDrawsSkipped.load(),
  (unsigned long long)gPipelineSetsRefused.load(),gSeedBump?1:0);   // NegroniMetal (flame/0002)
 row("T pipeline n=%llu total=%llums max=%llums",(unsigned long long)gTimePipeline.count.load(),ms(gTimePipeline.total.load()),ms(gTimePipeline.slowest.load()));
 row("T library n=%llu total=%llums max=%llums",(unsigned long long)gTimeLibrary.count.load(),ms(gTimeLibrary.total.load()),ms(gTimeLibrary.slowest.load()));
 row("T function n=%llu total=%llums max=%llums",
  (unsigned long long)gTimeFunction.count.load(),ms(gTimeFunction.total.load()),ms(gTimeFunction.slowest.load()));
 row("G commit-to-complete n=%llu total=%llums max=%llums mean=%lluus",(unsigned long long)gTimeEncodeToCommit.count.load(),ms(gTimeEncodeToCommit.total.load()),
  ms(gTimeEncodeToCommit.slowest.load()),(unsigned long long)(gTimeEncodeToCommit.count.load()?gTimeEncodeToCommit.total.load()/gTimeEncodeToCommit.count.load():0));
 row("J scheduled wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeWaitScheduled.count.load(),ms(gTimeWaitScheduled.total.load()),ms(gTimeWaitScheduled.slowest.load()));
 row("J completed wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeWaitCompleted.count.load(),ms(gTimeWaitCompleted.total.load()),ms(gTimeWaitCompleted.slowest.load()));
 row("J resource wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeResourceWait.count.load(),ms(gTimeResourceWait.total.load()),ms(gTimeResourceWait.slowest.load()));
 row("J resource checks=%llu skipped=%llu",(unsigned long long)gResourceChecks.load(),(unsigned long long)gResourceSkipped.load());
 row("J nocopy-dealloc inflight=%llu used=%llu | hostinv n=%llu r=%llu kb=%llu",(unsigned long long)gNoCopyDeallocInFlight.load(),
  (unsigned long long)gNoCopyDeallocUsed.load(),(unsigned long long)m2v_negroni_host_invalidate_stat(0),
  (unsigned long long)m2v_negroni_host_invalidate_stat(1),(unsigned long long)(m2v_negroni_host_invalidate_stat(2)>>10));   // flame/0006
 row("J surface cache n=%llu bytes=%llu dup=%llu us=%llu max=%llu",(unsigned long long)gTimeSurfaceFlush.count.load(),
  (unsigned long long)gSurfaceFlushBytes.load(),(unsigned long long)gSurfaceFlushDuplicates.load(),
  (unsigned long long)gTimeSurfaceFlush.total.load(),(unsigned long long)gTimeSurfaceFlush.slowest.load());
 // The runtime's VkPipeline makings (the creation log, METAL2VULKAN_LOG_PIPELINES; they happen at draws, not at the state's creation) and
 // its shader cache: where the driver's compile time goes.
 uint64_t work[10]={};
 if(gDevice && nmb_device_work_stats(gDevice,work)) {
  row("V vkpipe n=%llu total=%llums max=%llums waited=%llums failed=%llu",
   (unsigned long long)work[0],ms(work[1]),ms(work[2]),ms(work[3]),(unsigned long long)work[4]);
  row("V cache hit%llu miss%llu wr%llu | msg i%llu w%llu",(unsigned long long)work[7],(unsigned long long)work[8],(unsigned long long)work[9],(unsigned long long)work[5],
   (unsigned long long)work[6]);
  char warning[200];size_t n=nmb_last_warning(warning,sizeof warning);
  if(n){row("W %.86s",warning);if(n>86)row("Wb %.86s",warning+86);}
 }
 {
  std::lock_guard<std::mutex> lock(gProblemLock);
  char formats[160];native_bridge_metal_formats_locked(formats,sizeof formats);row("F %.86s",formats);
  row("P0 %.86s",gLastProblems[0]);row("P0b %.86s",strlen(gLastProblems[0])>86?gLastProblems[0]+86:"");
  row("P1 %.86s",gLastProblems[1]);row("P1b %.86s",strlen(gLastProblems[1])>86?gLastProblems[1]+86:"");
 }
 {
  std::lock_guard<std::mutex> lock(gCommitLock);
  const uint32_t newest=(uint32_t)gCommits.load();
  row("%s","Q timing v2: per-buffer API counts; ctc=commit-to-callback; age includes caller idle");
  for(uint32_t k=0;k<20 && k<newest;k++) {
   const CommitRecord &r=gCommitRing[(newest-k)%32];
   if(r.index!=newest-k)continue;
   row("K%u t=%llu.%03llus rp%u dr%u kpx%llu cs%u bl%u ctc=%lluus",r.index,(unsigned long long)(r.committedUs/1000000),(unsigned long long)((r.committedUs/1000)%1000),
    r.work.passes,r.work.draws,(unsigned long long)(r.work.pixels>>10),r.work.dispatches,r.work.blits,(unsigned long long)r.callbackUs);
   if(k<4)row("E%u age=%lluus scheduled=%lldus",r.index,(unsigned long long)r.ageUs,(long long)r.scheduledUs);
  }
 }
 return at;
}

extern "C" size_t native_bridge_metal_formats(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 return native_bridge_metal_formats_locked(out,size);
}


/* ---- arm64e PAC boundary shims for the Rust metal2vulkan bridge (native-metal-bridge).
 * Rust's arm64e code does not emit pointer-authentication call sequences: function pointers
 * returned from clang/dyld carry a PAC (ptrauth_key_asia, diversity 0) that a plain Rust
 * indirect call cannot use, and function pointers Rust hands to C must be signed before C
 * calls them with blraaz. These helpers bridge the two sides. ---- */
#include <ptrauth.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdint.h>
#include <mach-o/dyld.h>

extern "C" void _tlv_atexit(void (*func)(void *), void *objAddr);

extern "C" void *nmb_pac_sign(void *raw) {
    return ptrauth_sign_unauthenticated(raw, ptrauth_key_asia, 0);
}

extern "C" void *nmb_pac_strip(void *p) {
    return ptrauth_strip(p, ptrauth_key_asia);
}

extern "C" int nmb_atexit_pac(void *raw) {
    void *sp = ptrauth_sign_unauthenticated(raw, ptrauth_key_asia, 0);
    return atexit((void (*)(void))sp);
}

extern "C" void nmb_tlv_atexit_pac(void *raw, void *arg) {
    void *sp = ptrauth_sign_unauthenticated(raw, ptrauth_key_asia, 0);
    _tlv_atexit((void (*)(void *))sp, arg);
}

extern "C" int nmb_pthread_create_pac(pthread_t *native, const pthread_attr_t *attr, void *raw, void *arg) {
    void *sp = ptrauth_sign_unauthenticated(raw, ptrauth_key_asia, 0);
    return pthread_create(native, attr, (void *(*)(void *))sp, arg);
}

extern "C" void nmb_dyld_register_add_image_pac(void *raw) {
    void *sp = ptrauth_sign_unauthenticated(raw, ptrauth_key_asia, 0);
    _dyld_register_func_for_add_image((void (*)(const struct mach_header *, intptr_t))sp);
}


/* Rust's arm64e code accesses Mach-O thread-local descriptors with `ldr x8,[x0]; blr x8`
 * (plain, no pointer authentication). dyld fills each descriptor's thunk field with a
 * PAC-signed pointer to __tlv_bootstrap, which only clang's `blraaz x8` can use. No
 * clang-compiled code here touches the Rust staticlib's thread-local variables, so strip
 * the signature from every descriptor thunk once at load: Rust's plain blr then works. */
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <string.h>

__attribute__((constructor))
static void nmb_fix_thread_var_thunks(void)
{
	Dl_info info;
	if (dladdr((void *)&nmb_fix_thread_var_thunks, &info) == 0 || info.dli_fbase == NULL)
		return;
	const struct mach_header_64 *mh = (const struct mach_header_64 *)info.dli_fbase;
	if (mh->magic != MH_MAGIC_64)
		return;
	const uintptr_t base = (uintptr_t)mh;
	const struct load_command *lc = (const struct load_command *)((const uint8_t *)mh + sizeof(*mh));
	for (uint32_t i = 0; i < mh->ncmds; i++) {
		if (lc->cmd == LC_SEGMENT_64) {
			const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
			const struct section_64 *sec = (const struct section_64 *)(seg + 1);
			for (uint32_t j = 0; j < seg->nsects; j++, sec++) {
				if (strncmp(sec->sectname, "__thread_vars", sizeof(sec->sectname)) != 0)
					continue;
				for (uint64_t k = 0; k + 24 <= sec->size; k += 24) {
					uintptr_t *slot = (uintptr_t *)(base + sec->addr + k);
					void *thunk = (void *)*slot;
					if (thunk != NULL)
						*slot = (uintptr_t)ptrauth_strip(thunk, ptrauth_key_asia);
				}
			}
		}
		lc = (const struct load_command *)((const uint8_t *)lc + lc->cmdsize);
	}
}
