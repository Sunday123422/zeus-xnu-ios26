#import <Foundation/Foundation.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/proc.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <dlfcn.h>

static int gLogFd = -1;
static int gFileFd = -1;
static void zlog(const char *fmt, ...) {
    char msg[1800];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (gLogFd >= 0) {
        char line[1900];
        int m = snprintf(line, sizeof(line), "ZPROBE %s\n", msg);
        if (m > 0) { ssize_t w = write(gLogFd, line, (size_t)m); (void)w; if (gFileFd >= 0) { ssize_t w2 = write(gFileFd, line, (size_t)m); (void)w2; } }
    }
}

static void zlog_clean(const char *prefix, NSString *s, int maxlen) {
    if (!s) { zlog("%s (nil)", prefix); return; }
    if (![s isKindOfClass:[NSString class]]) s = [s description];
    NSMutableString *m = [NSMutableString stringWithString:(NSString *)s];
    [m replaceOccurrencesOfString:@"\n" withString:@" | " options:0 range:NSMakeRange(0, m.length)];
    [m replaceOccurrencesOfString:@"\r" withString:@"" options:0 range:NSMakeRange(0, m.length)];
    if (maxlen > 0 && (int)m.length > maxlen) {
        zlog("%s %.900s...(len=%lu)", prefix, [m UTF8String] ?: "", (unsigned long)m.length);
    } else {
        zlog("%s %s", prefix, [m UTF8String] ?: "");
    }
}

static void zlistdir(const char *path, int maxent) {
    DIR *d = opendir(path);
    if (!d) { zlog("DIR %s open FAIL errno=%d", path, errno); return; }
    zlog("DIR %s:", path);
    struct dirent *de;
    int n = 0;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0)
            zlog(" entry %s type=%d size=%lld mtime=%lld", de->d_name, (int)(st.st_mode & S_IFMT), (long long)st.st_size, (long long)st.st_mtime);
        else
            zlog(" entry %s stat_errno=%d", de->d_name, errno);
        if (++n >= maxent) { zlog(" entry ... truncated"); break; }
    }
    closedir(d);
}

static void zdump_plist(NSString *path, int maxkeys) {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:path];
    if (!d) {
        NSData *raw = [NSData dataWithContentsOfFile:path];
        zlog("PLIST %s missing/parse_fail raw=%lu", path.UTF8String, (unsigned long)raw.length);
        if (raw.length > 0) {
            NSMutableString *hex = [NSMutableString string];
            const uint8_t *p = raw.bytes;
            NSUInteger lim = raw.length < 64 ? raw.length : 64;
            for (NSUInteger i = 0; i < lim; i++) [hex appendFormat:@"%02x", p[i]];
            zlog("PLIST %s hex %s", path.UTF8String, hex.UTF8String);
        }
        return;
    }
    zlog("PLIST %s keys=%lu", path.UTF8String, (unsigned long)d.count);
    int i = 0;
    for (id k in d) {
        if (i++ >= maxkeys) { zlog("PLIST ... truncated"); break; }
        id v = d[k];
        NSString *vs = [v isKindOfClass:[NSString class]] ? v : [v description];
        zlog_clean([[NSString stringWithFormat:@"PLIST %@ key=%@ val=", path.lastPathComponent, k] UTF8String], vs, 180);
    }
}

static void zscan_tracev3(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return; }
    if (st.st_size <= 0 || st.st_size > 400*1024*1024LL) { close(fd); return; }
    void *map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) { close(fd); return; }
    const char *buf = (const char *)map;
    size_t len = (size_t)st.st_size;
    static const char *keys[] = {
        "PBFInitialPosterHelper", "PBFWallpaperKitBridge", "shouldInstallCollectionsPoster",
        "Hero Poster", "collection extension", "legacy poster", "PBFInitial", "shouldInstallHero",
        "PBUIPoster", "Failed to setup", "Error setting up", NULL
    };
    int hits = 0;
    for (const char **kp = keys; *kp && hits < 40; kp++) {
        const char *k = *kp;
        size_t klen = strlen(k);
        const char *p = buf, *end = buf + len;
        while (p < end && hits < 40) {
            const char *q = memmem(p, (size_t)(end - p), k, klen);
            if (!q) break;
            /* extract printable run around q */
            const char *s = q;
            while (s > buf && (unsigned char)s[-1] >= 0x20 && (unsigned char)s[-1] < 0x7f && (q - s) < 160) s--;
            const char *e = q + klen;
            while (e < end && (unsigned char)*e >= 0x20 && (unsigned char)*e < 0x7f && (e - q) < 300) e++;
            char tmp[512];
            size_t n = (size_t)(e - s);
            if (n > sizeof(tmp)-1) n = sizeof(tmp)-1;
            memcpy(tmp, s, n); tmp[n] = 0;
            for (size_t i = 0; i < n; i++) if (tmp[i] == '\n' || tmp[i] == '\r' || tmp[i] == '\t') tmp[i] = ' ';
            zlog("TLOG %s: %s", path, tmp);
            hits++;
            p = q + klen;
        }
    }
    munmap(map, len);
    close(fd);
}

static void ztry_msgsend(id obj, const char *selname, int wantObj, const char *tag) {
    @try {
        SEL s = sel_registerName(selname);
        if (!obj || ![obj respondsToSelector:s]) { zlog("CALL %s %s not_responds", tag, selname); return; }
        if (wantObj) {
            id (*fn)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
            id r = fn(obj, s);
            zlog_clean([[NSString stringWithFormat:@"CALL %s %s ->", tag, selname] UTF8String], r ? [r description] : nil, 240);
        } else {
            BOOL (*fn)(id, SEL) = (BOOL (*)(id, SEL))objc_msgSend;
            BOOL r = fn(obj, s);
            zlog("CALL %s %s -> %d", tag, selname, (int)r);
        }
    } @catch (NSException *e) {
        zlog("CALL %s %s EXC %s: %s", tag, selname, e.name.UTF8String, e.reason.UTF8String);
    }
}

static void zprocs(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) { zlog("PROCS sysctl size fail errno=%d", errno); return; }
    void *buf = malloc(sz + 4096);
    if (!buf) return;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) { zlog("PROCS sysctl fail errno=%d", errno); free(buf); return; }
    struct kinfo_proc *kp = (struct kinfo_proc *)buf;
    int n = (int)(sz / sizeof(struct kinfo_proc));
    zlog("PROCS n=%d", n);
    for (int i = 0; i < n; i++) {
        const char *name = kp[i].kp_proc.p_comm;
        if (strcasestr(name, "poster") || strcasestr(name, "wallpaper") || strcasestr(name, "SpringBoard") ||
            strcasestr(name, "Setup") || strcasestr(name, "backboard") || strcasestr(name, "lsd") ||
            strcasestr(name, "Legacy") || strcasestr(name, "Collections")) {
            zlog("PROC pid=%d comm=%s stat=%d", kp[i].kp_proc.p_pid, name, kp[i].kp_proc.p_stat);
        }
    }
    free(buf);
}


static void zstatdir(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) zlog("STAT %s mode=%o uid=%u gid=%u", path, (unsigned)(st.st_mode & 07777), (unsigned)st.st_uid, (unsigned)st.st_gid);
    else zlog("STAT %s errno=%d", path, errno);
}
static void zscan_crashes(void) {
    const char *dir = "/private/var/mobile/Library/Logs/CrashReporter";
    DIR *d = opendir(dir);
    if (!d) { zlog("CRASHLOG dir fail errno=%d", errno); return; }
    struct dirent *de; int m = 0;
    while ((de = readdir(d)) != NULL && m < 40) {
        if (!(strstr(de->d_name, "Poster") || strstr(de->d_name, "poster") || strstr(de->d_name, "Wallpaper") || strstr(de->d_name, "Collections") || strstr(de->d_name, "SpringBoard"))) continue;
        char full[1024]; snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0) zlog("CRASHLOG %s size=%lld mtime=%lld", de->d_name, (long long)st.st_size, (long long)st.st_mtime);
        m++;
    }
    closedir(d);
}
static void zbridge_query(void) {
    void *pb = dlopen("/System/Library/PrivateFrameworks/PosterBoard.framework/PosterBoard", RTLD_NOW | RTLD_GLOBAL);
    zlog("BRIDGE dlopen PosterBoard=%p err=%s", pb, dlerror() ?: "(null)");
    Class br = objc_getClass("PBFWallpaperKitBridge");
    zlog("BRIDGE cls=%p", br);
    if (br) {
        @try {
            SEL sd = sel_registerName("defaultBridge");
            id b = [(id)br respondsToSelector:sd] ? ((id(*)(id,SEL))objc_msgSend)((id)br, sd) : nil;
            zlog("BRIDGE defaultBridge=%p", b);
            if (b) {
                const char *names[] = { "shouldInstallHeroPosterAsDefaultLockScreenWallpaper", "shouldInstallCollectionsPosterAsDefaultLockScreenWallpaper", "dataMigratorDeterminedLegacyWallpaperMigrationRequired" };
                for (int i = 0; i < 3; i++) {
                    SEL q = sel_registerName(names[i]);
                    if ([b respondsToSelector:q]) zlog("BRIDGE %s=%d", names[i], (int)((BOOL(*)(id,SEL))objc_msgSend)(b, q));
                    else zlog("BRIDGE %s absent", names[i]);
                }
            }
        } @catch (id e) { zlog("BRIDGE EXC %s", [[e description] UTF8String]); }
    }
    Class wk = objc_getClass("WKDefaultWallpaperManager");
    zlog("BRIDGE WKcls=%p", wk);
    if (wk) {
        @try {
            SEL sd = sel_registerName("defaultWallpaperManager");
            id dm = [(id)wk respondsToSelector:sd] ? ((id(*)(id,SEL))objc_msgSend)((id)wk, sd) : nil;
            if (dm) {
                id pt = [dm respondsToSelector:sel_registerName("deviceProductType")] ? ((id(*)(id,SEL))objc_msgSend)(dm, sel_registerName("deviceProductType")) : nil;
                id bundle = [dm respondsToSelector:sel_registerName("defaultWallpaperBundle")] ? ((id(*)(id,SEL))objc_msgSend)(dm, sel_registerName("defaultWallpaperBundle")) : nil;
                zlog("BRIDGE wk pt=%s bundle=%s", pt ? [[pt description] UTF8String] : "nil", bundle ? [[bundle description] UTF8String] : "nil");
            }
        } @catch (id e) { zlog("BRIDGE WK EXC %s", [[e description] UTF8String]); }
    }
}
static void zoslog_query(void) {
    void *ol = dlopen("/System/Library/Frameworks/OSLog.framework/OSLog", RTLD_NOW | RTLD_GLOBAL);
    zlog("OSLOG dlopen OSLog=%p err=%s", ol, dlerror() ?: "(null)");
    void *ls = dlopen("/System/Library/PrivateFrameworks/LoggingSupport.framework/LoggingSupport", RTLD_NOW | RTLD_GLOBAL);
    zlog("OSLOG dlopen LoggingSupport=%p err=%s", ls, dlerror() ?: "(null)");
    Class storeCls = objc_getClass("OSLogStore");
    zlog("OSLOG OSLogStore cls=%p", storeCls);
    if (!storeCls) return;
    @try {
        SEL sl = sel_registerName("localStoreAndReturnError:");
        SEL ss = sel_registerName("storeWithScope:error:");
        zlog("OSLOG responds local=%d scope=%d url=%d", [(id)storeCls respondsToSelector:sl], [(id)storeCls respondsToSelector:ss], [(id)storeCls respondsToSelector:sel_registerName("storeWithURL:error:")]);
        id st = nil; NSError *err = nil;
        if ([(id)storeCls respondsToSelector:sl]) {
            id(*fn)(id,SEL,NSError**) = (id(*)(id,SEL,NSError**))objc_msgSend;
            st = fn((id)storeCls, sl, &err);
            zlog("OSLOG local=%p err=%s", st, err ? err.localizedDescription.UTF8String : "(nil)");
        }
        if (!st && [(id)storeCls respondsToSelector:ss]) {
            err = nil;
            id(*fn)(id,SEL,long,NSError**) = (id(*)(id,SEL,long,NSError**))objc_msgSend;
            st = fn((id)storeCls, ss, 0, &err);
            zlog("OSLOG scope0=%p err=%s", st, err ? err.localizedDescription.UTF8String : "(nil)");
        }
        if (!st) return;
        SEL sp = sel_registerName("positionWithTimeIntervalSinceLatestBoot:");
        id pos = nil;
        @try { id(*fp)(id,SEL,double) = (id(*)(id,SEL,double))objc_msgSend; pos = fp(st, sp, -280.0); } @catch (id e) { zlog("OSLOG pos1 EXC %s", [[e description] UTF8String]); }
        if (!pos) { @try { id(*fd)(id,SEL,id) = (id(*)(id,SEL,id))objc_msgSend; pos = fd(st, sel_registerName("positionWithDate:"), [NSDate dateWithTimeIntervalSinceNow:-280.0]); } @catch (id e) { zlog("OSLOG pos2 EXC %s", [[e description] UTF8String]); } }
        SEL se = sel_registerName("entriesEnumeratorWithOptions:position:predicate:error:");
        id enumerator = nil; NSError *e2 = nil;
        if ([st respondsToSelector:se]) {
            id(*fen)(id,SEL,NSUInteger,id,id,NSError**) = (id(*)(id,SEL,NSUInteger,id,id,NSError**))objc_msgSend;
            @try {
                NSPredicate *pred = [NSPredicate predicateWithFormat:@"process == %@", @"PosterBoard"];
                enumerator = fen(st, se, 0, pos, pred, &e2);
                if (!enumerator && e2) { zlog("OSLOG predfail=%s", e2.localizedDescription.UTF8String); e2 = nil; enumerator = fen(st, se, 0, pos, nil, &e2); }
            } @catch (id e) { zlog("OSLOG enum EXC %s", [[e description] UTF8String]); }
        }
        zlog("OSLOG enum=%p err=%s", enumerator, e2 ? e2.localizedDescription.UTF8String : "(nil)");
        if (enumerator) {
            int count = 0, kept = 0, pbcount = 0;
            for (id entry in enumerator) {
                count++;
                @try {
                    SEL sc = sel_registerName("composedMessage"); SEL spn = sel_registerName("process"); SEL ssub = sel_registerName("subsystem");
                    if ([entry respondsToSelector:sc]) {
                        id(*fm)(id,SEL) = (id(*)(id,SEL))objc_msgSend;
                        NSString *msg = fm(entry, sc);
                        NSString *proc = [entry respondsToSelector:spn] ? ((id(*)(id,SEL))objc_msgSend)(entry, spn) : nil;
                        NSString *sub = [entry respondsToSelector:ssub] ? ((id(*)(id,SEL))objc_msgSend)(entry, ssub) : nil;
                        BOOL isPB = [proc isEqualToString:@"PosterBoard"];
                        if (isPB) pbcount++;
                        BOOL kw = msg && ([msg containsString:@"Poster"] || [msg containsString:@"poster"] || [msg containsString:@"PBF"] || [msg containsString:@"Wallpaper"] || [msg containsString:@"wallpaper"] || [msg containsString:@"Hero"] || [msg containsString:@"extension"] || [msg containsString:@"Extension"] || [msg containsString:@"snapshot"] || [msg containsString:@"Snapshot"] || [msg containsString:@"error"] || [msg containsString:@"Error"] || [msg containsString:@"fail"] || [msg containsString:@"Fail"]);
                        if ((isPB || (proc && [proc containsString:@"Poster"])) && kept < 320) { zlog("OLOG[%s|%s] %.340s", proc ? proc.UTF8String : "?", sub ? sub.UTF8String : "", msg ? msg.UTF8String : ""); kept++; }
                        else if (kept < 320 && kw && ([proc isEqualToString:@"SpringBoard"] || [proc isEqualToString:@"runningboardd"] || [proc isEqualToString:@"lsd"])) { zlog("OLOGB[%s|%s] %.300s", proc.UTF8String, sub ? sub.UTF8String : "", msg.UTF8String); kept++; }
                    }
                } @catch (id e3) {}
                if (count > 300000) break;
            }
            zlog("OSLOG scanned=%d kept=%d pb=%d", count, kept, pbcount);
        }
    } @catch (id e) { zlog("OSLOG EXC %s", [[e description] UTF8String]); }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        gLogFd = STDERR_FILENO; /* launchd StandardErrorPath -> /dev/console; inherited fd, no blocking open */
        gFileFd = open("/private/var/db/negronimetal/metal.log", O_WRONLY | O_TRUNC);
        zlog("start2 pid=%d uid=%d argc=%d", getpid(), getuid(), argc);
        int delay = 110;
        if (argc > 1 && !strcmp(argv[1], "now")) delay = 0;
        else if (argc > 1) delay = atoi(argv[1]);
        if (delay > 0) sleep((unsigned)delay);
        zlog("woke2 t");

        zlistdir("/private/var/mobile/Library", 60);
        zlistdir("/private/var/mobile/Library/PosterBoard", 80);
        zlistdir("/private/var/mobile/Library/PosterBoard/DataStore", 80);
        zlistdir("/private/var/mobile/Library/PosterBoard/DataStore/Collections", 80);
        zlistdir("/private/var/mobile/Library/PosterBoard/DataStore/Posters", 80);
        zlistdir("/private/var/mobile/Library/SpringBoard", 80);
        zlistdir("/private/var/mobile/Library/SpringBoard/PosterBoard", 80);
        zlistdir("/private/var/mobile/Library/Preferences", 80);
        zlistdir("/private/var/mobile/Containers/Shared", 30);
        zlistdir("/private/var/mobile/Containers/Shared/SystemGroup", 30);
        zlistdir("/private/var/db/diagnostics", 40);
        zlistdir("/private/var/db/diagnostics/Persist", 40);
        zlistdir("/private/var/db/diagnostics/Special", 40);
        zlistdir("/private/var/mobile/Library/Logs/CrashReporter", 40);

        zdump_plist(@"/private/var/mobile/Library/Preferences/com.apple.PosterBoard.plist", 40);
        zdump_plist(@"/private/var/mobile/Library/Preferences/com.apple.PaperBoard.plist", 40);
        zdump_plist(@"/private/var/mobile/Library/Preferences/com.apple.springboard.plist", 40);
        zdump_plist(@"/private/var/mobile/Library/Preferences/com.apple.posterboardservices.plist", 40);
        zdump_plist(@"/private/var/mobile/Library/Preferences/com.apple.PosterBoard.unprotectedUserDefaults.plist", 40);
        zdump_plist(@"/private/var/mobile/Library/Preferences/com.apple.SpringBoard.plist", 40);
        zstatdir("/private/var/mobile");
        zstatdir("/private/var/mobile/Library");
        zstatdir("/private/var/mobile/Library/Preferences");
        zstatdir("/private/var/mobile/Library/SpringBoard");
        zstatdir("/private/var/mobile/Library/PosterBoard");
        zscan_crashes();

        zprocs();
        zbridge_query();
        zoslog_query();

        zlog("done2");
        if (argc > 1 && !strcmp(argv[1], "keep")) {
        } else {
            unlink("/System/Library/LaunchDaemons/com.zeus.probe.plist");
            unlink("/private/var/db/zeusprobe/zeusprobe");
        }
        if (gLogFd >= 0) close(gLogFd);
        if (gFileFd >= 0) close(gFileFd);
    }
    return 0;
}
