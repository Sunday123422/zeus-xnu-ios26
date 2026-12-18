#import <Foundation/Foundation.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <dlfcn.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>

static int gFd = -1;
static void ilog(const char *fmt, ...) {
    char msg[1200]; va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof(msg), fmt, ap); va_end(ap);
    char line[1500];
    int m = snprintf(line, sizeof(line), "INJ[%d %s]: %s\n", getpid(), getprogname(), msg);
    if (m > 0) {
        write(STDERR_FILENO, line, (size_t)m);
        if (gFd < 0) gFd = open("/private/var/db/zeusprobe/inject.log", O_WRONLY | O_APPEND | O_CREAT, 0666);
        if (gFd >= 0) write(gFd, line, (size_t)m);
    }
}

static BOOL (*gOrigConform)(id, SEL, id, NSError **) = NULL;
static BOOL inj_conform(id self, SEL cmd, id expected, NSError **err) {
    static int n = 0;
    BOOL ok = [(NSURL *)self checkResourceIsReachableAndReturnError:err];
    if (n++ < 24) {
        ilog("conform %s expected=%s -> %d", [[(NSURL *)self path] UTF8String],
             expected ? [[expected description] UTF8String] : "nil", ok ? 1 : 0);
    }
    return ok;
}

static BOOL (*gOrigConformVals)(id, SEL, id, NSError **) = NULL;
static int gConformValsCount = 0;
static BOOL inj_conformvals(id self, SEL cmd, id expected, NSError **err) {
    (void)cmd; (void)expected; (void)err;
    if (gConformValsCount++ < 2) {
        ilog("POSTER conformvals %s -> YES", [[(NSURL *)self path] UTF8String]);
    }
    return YES;
}
static void install_conformvals(void) {
    SEL s = sel_registerName("pbf_URLConformsToExpectedResourceValues:error:");
    Class u = objc_getClass("NSURL");
    Method m = u ? class_getInstanceMethod(u, s) : NULL;
    if (m) {
        gOrigConformVals = (BOOL (*)(id, SEL, id, NSError **))method_getImplementation(m);
        if ((IMP)gOrigConformVals != (IMP)inj_conformvals) {
            method_setImplementation(m, (IMP)inj_conformvals);
            ilog("swizzled NSURL pbf_URLConformsToExpectedResourceValues:error:");
        }
    }
}

static char gApplyEnc[64] = "?";
static void *inj_applyRes(id self, SEL cmd, id urls, id expected, BOOL sync) {
    (void)self; (void)cmd; (void)expected;
    static int n = 0;
    if (n++ < 4) {
        unsigned long cnt = 0;
        @try { if ([urls respondsToSelector:@selector(count)]) cnt = (unsigned long)[urls count]; } @catch (id e) { }
        ilog("POSTER applyRes skip enc=%s urls=%lu sync=%d", gApplyEnc, cnt, (int)sync);
    }
    if (gApplyEnc[0] == 'B' || gApplyEnc[0] == 'c') return (void *)1;
    return NULL;
}
static void install_applyres(void) {
    Class c = objc_getClass("PBFPosterModelStoreCoordinator");
    SEL s = sel_registerName("_accessQueue_applyResourceValuesForURLs:expectedResourceValues:synchronous:");
    Method m = (c && s) ? class_getInstanceMethod(c, s) : NULL;
    if (m) {
        const char *enc = method_getTypeEncoding(m);
        if (enc) { strncpy(gApplyEnc, enc, sizeof(gApplyEnc) - 1); gApplyEnc[sizeof(gApplyEnc) - 1] = 0; }
        if (method_getImplementation(m) != (IMP)inj_applyRes) {
            method_setImplementation(m, (IMP)inj_applyRes);
            ilog("swizzled PBFPosterModelStoreCoordinator applyResourceValues enc=%s", gApplyEnc);
        }
    }
}

static BOOL inj_setok(id self, SEL cmd, uintptr_t arg, NSError **err) {
    (void)cmd; (void)arg; (void)err;
    static int n = 0;
    if (n++ < 4) ilog("POSTER setok %s", [[(NSURL *)self path] UTF8String]);
    return YES;
}
static void install_setok(void) {
    static const char *sels[] = {
        "pf_setExcludedFromBackup:error:",
        "pbf_setFileProtection:error:",
        "pbf_setPurgable:error:",
    };
    Class u = objc_getClass("NSURL");
    if (!u) return;
    for (unsigned i = 0; i < 3; i++) {
        SEL s = sel_registerName(sels[i]);
        Method m = class_getInstanceMethod(u, s);
        if (m && method_getImplementation(m) != (IMP)inj_setok) {
            method_setImplementation(m, (IMP)inj_setok);
            ilog("swizzled NSURL %s", sels[i]);
        }
    }
}

static void install_conform(void) {
    SEL s = sel_registerName("pbf_URLIsReachableAndConformToResourceValues:error:");
    Class u = objc_getClass("NSURL");
    Method m = u ? class_getInstanceMethod(u, s) : NULL;
    if (m) {
        gOrigConform = (BOOL (*)(id, SEL, id, NSError **))method_getImplementation(m);
        if ((IMP)gOrigConform != (IMP)inj_conform) {
            method_setImplementation(m, (IMP)inj_conform);
            ilog("swizzled NSURL pbf_URLIsReachableAndConformToResourceValues:error:");
        }
    }
}

static void *poll_thread(void *arg) {
    (void)arg;
    for (int i = 0; i < 400; i++) {
        Class u = objc_getClass("NSURL");
        if (u && class_getInstanceMethod(u, sel_registerName("pbf_URLIsReachableAndConformToResourceValues:error:"))) {
            install_conform();
        }
        if (u && class_getInstanceMethod(u, sel_registerName("pbf_URLConformsToExpectedResourceValues:error:"))) {
            install_conformvals();
        }
        install_applyres();
        install_setok();
        if (gOrigConform && gOrigConformVals) return NULL;
        usleep(100000);
    }
    ilog("poll timeout: methods missing conform=%d conformvals=%d", gOrigConform != NULL, gOrigConformVals != NULL);
    return NULL;
}

static id ivar_obj(id o, const char *name) {
    if (!o) return nil;
    Ivar iv = class_getInstanceVariable([o class], name);
    if (!iv) return nil;
    id v = nil;
    @try { v = object_getIvar(o, iv); } @catch (id e) { }
    return v;
}
static void ilog_obj(const char *tag, id o) {
    if (!o) { ilog("%s=nil", tag); return; }
    NSString *s = nil;
    @try { s = [o description]; } @catch (id e) { }
    if (!s) { ilog("%s=<no desc cls=%s>", tag, class_getName([o class])); return; }
    NSString *flat = [s stringByReplacingOccurrencesOfString:@"\n" withString:@" | "];
    const char *u = [flat UTF8String];
    char buf[1000]; snprintf(buf, sizeof(buf), "%s=%s", tag, u ? u : "?");
    ilog("%s", buf);
}
static void ilog_counts(const char *tag, id o) {
    if (!o) { ilog("%s=nil", tag); return; }
    if ([o isKindOfClass:[NSDictionary class]]) {
        NSDictionary *d = (NSDictionary *)o;
        ilog("%s NSDictionary count=%lu keys=%s", tag, (unsigned long)d.count, [[[d allKeys] description] stringByReplacingOccurrencesOfString:@"\n" withString:@" "].UTF8String);
    } else if ([o isKindOfClass:[NSArray class]] || [o isKindOfClass:[NSSet class]]) {
        ilog("%s %s count=%lu", tag, class_getName([o class]), (unsigned long)[o count]);
    } else ilog("%s cls=%s", tag, class_getName([o class]));
}
static void ilog_ivars(id o, const char *label, int maxn) {
    if (!o) return;
    Class c = [o class];
    ilog("POSTER ivars %s cls=%s", label, class_getName(c));
    int shown = 0;
    for (Class cc = c; cc && cc != objc_getClass("NSObject") && shown < maxn; cc = class_getSuperclass(cc)) {
        unsigned int n = 0; Ivar *ivs = class_copyIvarList(cc, &n);
        for (unsigned i = 0; i < n && shown < maxn; i++) {
            const char *nm = ivar_getName(ivs[i]); const char *ty = ivar_getTypeEncoding(ivs[i]);
            if (!ty || ty[0] != '@') continue;
            id v = nil; @try { v = object_getIvar(o, ivs[i]); } @catch (id e) { }
            if (!v) { ilog("POSTER ivar %s.%s=nil", label, nm); }
            else if ([v isKindOfClass:[NSString class]]) ilog("POSTER ivar %s.%s=%s", label, nm, [(NSString *)v UTF8String]);
            else if ([v isKindOfClass:[NSNumber class]]) ilog("POSTER ivar %s.%s=%s", label, nm, [[v description] UTF8String]);
            else if ([v isKindOfClass:[NSArray class]] || [v isKindOfClass:[NSSet class]]) ilog("POSTER ivar %s.%s=%s count=%lu", label, nm, class_getName([v class]), (unsigned long)[v count]);
            else if ([v isKindOfClass:[NSDictionary class]]) ilog("POSTER ivar %s.%s=%s count=%lu", label, nm, class_getName([v class]), (unsigned long)[(NSDictionary *)v count]);
            else ilog("POSTER ivar %s.%s=<cls %s>", label, nm, class_getName([v class]));
            shown++;
        }
        if (ivs) free(ivs);
    }
}
static id first_desc_from(id v) {
    if (!v) return nil;
    if ([v isKindOfClass:[NSArray class]]) { NSArray *a=(NSArray *)v; return a.count?a[0]:nil; }
    if ([v isKindOfClass:[NSSet class]]) { NSSet *st=(NSSet *)v; return st.anyObject; }
    if ([v isKindOfClass:[NSDictionary class]]) { NSDictionary *d=(NSDictionary *)v; return d.count?[[d allValues] objectAtIndex:0]:nil; }
    return v;
}

static id try_msg(id o, const char *selname) {
    if (!o) return nil;
    SEL s = sel_registerName(selname);
    if (![o respondsToSelector:s]) {
        ilog("POSTER sel %s absent on %s", selname, class_getName([o class]));
        return nil;
    }
    return ((id(*)(id, SEL))objc_msgSend)(o, s);
}
static void ilog_statp(const char *tag, const char *path) {
    struct stat sb;
    int r = stat(path, &sb);
    ilog("%s rc=%d errno=%d size=%lld", tag, r, r ? errno : 0, r ? 0LL : (long long)sb.st_size);
}
/* h45: remove (rename to .bak) cached ProviderInfo.plist files before PosterBoard
 * starts so determineRefreshStateWithContext cannot short-circuit static descriptor
 * refresh via the stale StaticPersistentIdentifier cache. */
static void clear_provider_info(void) {
    const char *base = "/private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore/61/Extensions";
    DIR *d = opendir(base);
    if (!d) { ilog("POSTER PID opendir fail errno=%d", errno); return; }
    struct dirent *e; int found = 0, moved = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[600], b[660];
        snprintf(p, sizeof(p), "%s/%s/ProviderInfo.plist", base, e->d_name);
        snprintf(b, sizeof(b), "%s.bak", p);
        if (access(p, F_OK) == 0) {
            found++;
            int r = rename(p, b);
            if (r == 0) moved++;
            ilog("POSTER PID provider %s rename=%d errno=%d", e->d_name, r, r ? errno : 0);
        }
    }
    closedir(d);
    ilog("POSTER PID clear done found=%d moved=%d", found, moved);
}

static void ilog_stat_full(const char *tag, const char *path) {
    struct stat sb; errno = 0; int r = stat(path, &sb);
    ilog("%s rc=%d errno=%d mode=%o uid=%u gid=%u flags=%x", tag, r, r ? errno : 0,
         r ? 0u : (unsigned)(sb.st_mode & 07777), r ? 0u : (unsigned)sb.st_uid,
         r ? 0u : (unsigned)sb.st_gid, r ? 0u : (unsigned)sb.st_flags);
}
static void mkdir_test_dir(const char *tag, const char *dir) {
    char p[700]; snprintf(p, sizeof(p), "%s/.zeustestdir", dir);
    errno = 0; int r = mkdir(p, 0777); int e = r ? errno : 0;
    ilog("POSTER MTEST %s rc=%d errno=%d", tag, r, e);
    if (r == 0) rmdir(p);
}
static void write_test_dir(const char *tag, const char *dir) {
    char p[700]; snprintf(p, sizeof(p), "%s/.zeustest", dir);
    errno = 0; int fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0644);
    int e = fd < 0 ? errno : 0;
    ilog("POSTER WTEST %s fd=%d errno=%d", tag, fd, e);
    if (fd >= 0) { (void)write(fd, "x", 1); close(fd); unlink(p); }
}
static void *poster_thread(void *arg) {
    (void)arg;
    sleep(8);
    ilog("POSTER thread begin");
    @try {
        Class glue = objc_getClass("PBFPosterExtensionDataStoreXPCServiceGlue");
        if (!glue) { ilog("POSTER no glue"); return NULL; }
        id g = ((id(*)(id, SEL))objc_msgSend)(glue, sel_registerName("sharedInstance"));
        id store = nil; int polls;
        for (polls = 0; polls < 180 && !store; polls++) {
            store = ivar_obj(g, "_lock_dataStore");
            if (!store) usleep(500000);
        }
        ilog("POSTER store=%p after polls=%d", (__bridge void *)store, polls);
        if (!store) return NULL;
        id st = store;
        NSString *lext = @"com.apple.PaperBoard.LegacyPoster";
        @try { id ep = ((id(*)(id, SEL))objc_msgSend)(st, sel_registerName("extensionProvider")); id sr = ep ? ((id(*)(id,SEL))objc_msgSend)(ep, sel_registerName("supportedRoles")) : nil; ilog_obj("POSTER providerRoles", sr); } @catch (id e) { ilog("POSTER roles EXC %s", [[e description] UTF8String]); }
        ilog_counts("POSTER desc0", ivar_obj(st, "_stateLock_descriptorsForExtensionBundleIdentifier"));
        ilog_counts("POSTER static0", ivar_obj(st, "_stateLock_staticDescriptorsForExtensionBundleIdentifier"));
        // coordinator direct probe (h52: output early)
        @try {
            SEL scox = sel_registerName("_stateLock_extensionStoreCoordinatorForExtensionBundleIdentifier:");
            if ([st respondsToSelector:scox]) {
                id coord = ((id(*)(id, SEL, id))objc_msgSend)(st, scox, lext);
                SEL scc = sel_registerName("createStaticDescriptorStoreCoordinatorForIdentifier:role:error:");
                if (coord && [coord respondsToSelector:scc]) {
                    void *errp = NULL;
                    id sc = ((id(*)(id, SEL, id, id, void **))objc_msgSend)(coord, scc, @"LegacyPoster", @"PRPosterRoleLockScreen", &errp);
                    ilog("POSTER createSC sc=%p errp=%p", (__bridge void *)sc, errp);
                    if ((uintptr_t)errp >= 0x1000) ilog_obj("POSTER createSC.err", (__bridge id)errp);
                    if (sc) ilog_obj("POSTER createSC.sc", sc);
                } else ilog("POSTER coord=%p or sel absent", (__bridge void *)coord);
            } else ilog("POSTER coord sel absent");
        } @catch (id e) { ilog("POSTER coord EXC %s", [[e description] UTF8String]); }
        for (int i = 0; i < 20; i++) {
            id sd = ivar_obj(st, "_stateLock_staticDescriptorsForExtensionBundleIdentifier");
            if ([sd isKindOfClass:[NSDictionary class]] && [(NSDictionary *)sd count] > 0) break;
            usleep(250000);
        }
        ilog_counts("POSTER desc1", ivar_obj(st, "_stateLock_descriptorsForExtensionBundleIdentifier"));
        ilog_counts("POSTER static1", ivar_obj(st, "_stateLock_staticDescriptorsForExtensionBundleIdentifier"));
        @try { id sd = ivar_obj(st, "_stateLock_staticDescriptorsForExtensionBundleIdentifier"); if ([sd isKindOfClass:[NSDictionary class]]) { for (id k in (NSDictionary *)sd) { id v = [(NSDictionary *)sd objectForKey:k]; ilog("POSTER staticKV %s count=%lu", [[k description] UTF8String], [v respondsToSelector:@selector(count)] ? (unsigned long)[v count] : 999UL); } } } @catch (id e) { ilog("POSTER staticKV EXC %s", [[e description] UTF8String]); }
        id pext = nil;
        SEL spp = sel_registerName("providerForExtensionIdentifier:");
        if ([st respondsToSelector:spp]) { @try { pext = ((id(*)(id, SEL, id))objc_msgSend)(st, spp, lext); ilog_obj("POSTER pext", pext); } @catch (id e) { ilog("POSTER pext EXC %s", [[e description] UTF8String]); } }
        if (pext) {
            @try { id pinfo = try_msg(pext, "posterExtensionInfoPlist"); id ids = try_msg(pinfo, "pbf_staticDescriptorIdentifiers"); ilog_obj("POSTER staticIds", ids); SEL sr = sel_registerName("pbf_roleForStaticDescriptorIdentifier:"); if (pinfo && [pinfo respondsToSelector:sr]) { id pr = ((id(*)(id,SEL,id))objc_msgSend)(pinfo, sr, @"LegacyPoster"); ilog_obj("POSTER roleLegacy", pr); } } @catch (id e) { ilog("POSTER pinfo EXC %s", [[e description] UTF8String]); }
        }
        id lstat = nil;
        SEL sks = sel_registerName("_stateLock_knownStaticPosterDescriptorsForExtensionBundleIdentifier:");
        if ([st respondsToSelector:sks]) { @try { lstat = ((id(*)(id, SEL, id))objc_msgSend)(st, sks, lext); ilog_obj("POSTER legacyStatic", lstat); } @catch (id e) { ilog("POSTER legacyStatic EXC %s", [[e description] UTF8String]); } }
        id ldesc = first_desc_from(lstat);
        ilog_obj("POSTER ldesc", ldesc);
        NSString *lDescId = nil;
        if (ldesc) { @try { id v = [ldesc valueForKey:@"identifier"]; if (!v) v = [ldesc valueForKey:@"descriptorIdentifier"]; if (v && [v isKindOfClass:[NSString class]]) { lDescId = (NSString *)v; ilog("POSTER lDescId=%s", lDescId.UTF8String); } } @catch (id e) { ilog("POSTER lDescId EXC %s", [[e description] UTF8String]); } }
        NSMutableArray *lcands = [NSMutableArray array];
        if (lDescId) [lcands addObject:lDescId];
        [lcands addObject:@"LegacyPoster"];
        SEL scrl = sel_registerName("createPosterConfigurationForProviderIdentifier:posterDescriptorIdentifier:role:completion:");
        id lcfg = nil;
        for (NSString *cid in lcands) {
            if (lcfg) break;
            ilog("POSTER createL try desc=%s", cid.UTF8String);
            if (![st respondsToSelector:scrl]) { ilog("POSTER createL sel absent"); break; }
            __block volatile int dc = 0; __block id bcfg = nil, berr = nil;
            void (^bc)(id, id) = ^(id c, id e) {
                if ((uintptr_t)c >= 0x1000) { bcfg = c; ilog_obj("POSTER createL.cfg", c); }
                if ((uintptr_t)e >= 0x1000) { berr = e; ilog_obj("POSTER createL.err", e); }
                dc = 1;
            };
            @try {
                ((void(*)(id, SEL, id, id, id, id))objc_msgSend)(st, scrl, lext, cid, @"PRPosterRoleLockScreen", bc);
                for (int i = 0; i < 30 && !dc; i++) usleep(100000);
                ilog("POSTER createL wait done=%d", (int)dc);
            } @catch (id e) { ilog("POSTER createL EXC %s", [[e description] UTF8String]); }
            if (bcfg) lcfg = bcfg;
        }
        if (lcfg) {
            SEL smk = sel_registerName("markPosterConfigurationAsActive:forRole:");
            if ([st respondsToSelector:smk]) { @try { BOOL ok2 = ((BOOL(*)(id, SEL, id, id))objc_msgSend)(st, smk, lcfg, @"PRPosterRoleLockScreen"); ilog("POSTER markActiveL ret=%d", (int)ok2); } @catch (id e) { ilog("POSTER markActiveL EXC %s", [[e description] UTF8String]); } }
            @try { id apc = ((id(*)(id,SEL))objc_msgSend)(st, sel_registerName("activePosterConfigurations")); ilog_obj("POSTER activeConfigs", apc); } @catch (id e) { ilog("POSTER activeConfigs EXC %s", [[e description] UTF8String]); }
        } else ilog("POSTER no lcfg");
        ilog_counts("POSTER desc2", ivar_obj(st, "_stateLock_descriptorsForExtensionBundleIdentifier"));
        ilog_counts("POSTER static2", ivar_obj(st, "_stateLock_staticDescriptorsForExtensionBundleIdentifier"));
    } @catch (id e) { ilog("POSTER EXC %s", [[e description] UTF8String]); }
    ilog("POSTER thread end");
    return NULL;
}

static void inj_uncaught(NSException *e) {
    const char *nm = e && e.name ? [e.name UTF8String] : "?";
    const char *rs = e && e.reason ? [e.reason UTF8String] : "?";
    ilog("POSTER EXCUNCAUGHT name=%s reason=%.700s", nm ? nm : "?", rs ? rs : "?");
    @try {
        NSArray *cs = e ? [e callStackSymbols] : nil;
        NSUInteger n = cs.count < 12 ? cs.count : 12;
        for (NSUInteger i = 0; i < n; i++) {
            const char *l = [cs[i] UTF8String];
            ilog("POSTER EXCBT %lu %.500s", (unsigned long)i, l ? l : "?");
        }
    } @catch (id x) { (void)x; }
}

__attribute__((constructor)) static void inj_ctor(void) {
    ilog("ctor start");
    @try { NSSetUncaughtExceptionHandler(inj_uncaught); } @catch (id e) { (void)e; }
    clear_provider_info();
    install_conform();
    install_conformvals();
    install_applyres();
    install_setok();
    if (!gOrigConform || !gOrigConformVals) {
        pthread_t t;
        if (pthread_create(&t, NULL, poll_thread, NULL) == 0) pthread_detach(t);
    }
    /* h58: no direct _stateLock_* / store mutation from this dylib (h57 poster_thread corrupted PosterBoard
       os_unfair_lock: 3 __os_unfair_lock_corruption_abort deaths in boot 734). The system's own XPC path
       (PRSService createAndSelectLegacyPosterConfigurationIfNeededWithCompletion) creates/selects posters. */
    ilog("POSTER h58 no poster_thread (swizzles only)");
}
