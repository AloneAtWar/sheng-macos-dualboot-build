// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room native macOS Menu Bar app & CLI companion for Xiaomi Focus Pen
// 1st-Gen (M80p, VID 0x0022 PID 0x4D80) on Xiaomi Pad 6S Pro (UniXNU-sheng).
//
// Modes:
//   ShengPenDock (default / .app launch)     Native macOS Menu Bar app (LSUIElement)
//   sheng-pen-dock --status | --once         Print dock, BLE HID, and kernel [pen] status
//   sheng-pen-dock --pair [--mac ...]        Headless CoreBluetooth pairing helper
//   sheng-pen-dock --daemon                  Headless auto-pair daemon
//   sheng-pen-dock --help                    Show usage

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hid/IOHIDUsageTables.h>
#import <IOKit/ps/IOPSKeys.h>
#import <IOKit/ps/IOPowerSources.h>
#import <UserNotifications/UserNotifications.h>
#import <dlfcn.h>
#import <errno.h>
#import <fcntl.h>
#import <math.h>
#import <objc/message.h>
#import <os/lock.h>
#import <signal.h>
#import <stdatomic.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/file.h>
#import <sys/stat.h>
#import <sys/sysctl.h>
#import <unistd.h>

#import "ShengPenDockCore.h"
#import "ShengPenSettingsCore.h"

static const uint32_t kPenVidXiaomi = 0x0022u;
static const uint32_t kPenPidM80p   = 0x4d80u;
static const uint32_t kPenPidP81c   = 0x4d81u;

static NSString *const kPrefShowBatteryPercent  = @"ShowBatteryPercent";
static NSString *const kPrefEnableNotifications = @"EnableNotifications";
static NSString *const kPrefScrollMode          = @"ScrollMode";
static NSString *const kPrefNaturalScroll       = @"NaturalScroll";
static NSString *const kPrefInertiaEnabled      = @"InertiaEnabled";
static NSString *const kPrefScrollSensitivity   = @"ScrollSensitivity";
static NSString *const kPrefDragThresholdPx     = @"DragThresholdPx";
static NSString *const kPrefLowerKeyAction      = @"LowerKeyAction";
static NSString *const kPrefUpperKeyAction      = @"UpperKeyAction";
static NSString *const kPrefFocusKeyAction      = @"FocusKeyAction";
static NSString *const kPrefBypassBundles       = @"BypassBundles";
static NSString *const kLaunchAgentLabel        = @"com.unixnu.sheng-pen-dock";

static void loadUserConfigFromDefaults(ShengPenUserConfig *cfg) {
    if (!cfg) return;
    sheng_pen_config_init_default(cfg);
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    cfg->scrollMode        = sheng_pen_sanitize_scroll_mode((int)[ud integerForKey:kPrefScrollMode]);
    cfg->naturalScroll     = [ud boolForKey:kPrefNaturalScroll] ? 1u : 0u;
    cfg->inertiaEnabled    = [ud boolForKey:kPrefInertiaEnabled] ? 1u : 0u;
    cfg->scrollSensitivity = [ud doubleForKey:kPrefScrollSensitivity];
    cfg->dragThresholdPx   = [ud doubleForKey:kPrefDragThresholdPx];
    cfg->lowerKeyAction    = sheng_pen_sanitize_action((int)[ud integerForKey:kPrefLowerKeyAction]);
    cfg->upperKeyAction    = sheng_pen_sanitize_action((int)[ud integerForKey:kPrefUpperKeyAction]);
    cfg->focusKeyAction    = sheng_pen_sanitize_action((int)[ud integerForKey:kPrefFocusKeyAction]);
    NSString *bundles      = [ud stringForKey:kPrefBypassBundles];
    if (bundles) {
        sheng_pen_copy_str(cfg->bypassBundles, sizeof(cfg->bypassBundles), bundles.UTF8String);
    }
    sheng_pen_config_sanitize(cfg);
}

static void saveUserConfigToDefaults(const ShengPenUserConfig *cfg) {
    if (!cfg) return;
    ShengPenUserConfig clean = *cfg;
    sheng_pen_config_sanitize(&clean);
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setInteger:(NSInteger)clean.scrollMode forKey:kPrefScrollMode];
    [ud setBool:(clean.naturalScroll != 0u) forKey:kPrefNaturalScroll];
    [ud setBool:(clean.inertiaEnabled != 0u) forKey:kPrefInertiaEnabled];
    [ud setDouble:clean.scrollSensitivity forKey:kPrefScrollSensitivity];
    [ud setDouble:clean.dragThresholdPx forKey:kPrefDragThresholdPx];
    [ud setInteger:(NSInteger)clean.lowerKeyAction forKey:kPrefLowerKeyAction];
    [ud setInteger:(NSInteger)clean.upperKeyAction forKey:kPrefUpperKeyAction];
    [ud setInteger:(NSInteger)clean.focusKeyAction forKey:kPrefFocusKeyAction];
    [ud setObject:[NSString stringWithUTF8String:clean.bypassBundles] forKey:kPrefBypassBundles];
}

static int gInstanceLockFd = -1;

// ============================================================================
// Monotonic clock & single-instance flock guard
// ============================================================================

static uint64_t monotonicNowMs(void) {
    return (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000.0);
}

static BOOL acquireSingleInstanceLock(void) {
    if (gInstanceLockFd >= 0) return YES;
    NSString *cachesDir = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Caches"];
    [[NSFileManager defaultManager] createDirectoryAtPath:cachesDir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    NSString *lockPath = [cachesDir stringByAppendingPathComponent:@"com.unixnu.sheng-pen-dock.lock"];
    int fd = open(lockPath.fileSystemRepresentation, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return YES; // Fail open if Caches is unavailable rather than crashing
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return NO;
    }
    char pidBuf[32];
    int len = snprintf(pidBuf, sizeof(pidBuf), "%d\n", (int)getpid());
    if (ftruncate(fd, 0) == 0 && len > 0) {
        ssize_t written = write(fd, pidBuf, (size_t)len);
        (void)written;
    }
    gInstanceLockFd = fd;
    return YES;
}

static void releaseSingleInstanceLock(void) {
    if (gInstanceLockFd >= 0) {
        flock(gInstanceLockFd, LOCK_UN);
        close(gInstanceLockFd);
        gInstanceLockFd = -1;
    }
}

// ============================================================================
// IOKit & sysctl hardware telemetry readers (zero hardcoding, leak-free)
// ============================================================================

static uint32_t dictU32(NSDictionary *dict, NSString *key) {
    id val = dict[key];
    return [val isKindOfClass:[NSNumber class]] ? [val unsignedIntValue] : 0u;
}

static int32_t dictI32(NSDictionary *dict, NSString *key) {
    id val = dict[key];
    return [val isKindOfClass:[NSNumber class]] ? [val intValue] : 0;
}

static uint64_t dictU64(NSDictionary *dict, NSString *key) {
    id val = dict[key];
    return [val isKindOfClass:[NSNumber class]] ? [val unsignedLongLongValue] : 0ull;
}

static int32_t readBatteryPercentForEntry(io_registry_entry_t entry, NSDictionary *props) {
    id batt = props[@"BatteryPercent"];
    if ([batt isKindOfClass:[NSNumber class]]) {
        int32_t v = [batt intValue];
        if (v >= 0 && v <= 100) return v;
    }
    // Also check children (e.g. AppleDeviceManagementHIDEventService / BAS)
    CFTypeRef childBatt = IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, CFSTR("BatteryPercent"), kCFAllocatorDefault,
        kIORegistryIterateRecursively);
    if (childBatt) {
        int32_t v = -1;
        if (CFGetTypeID(childBatt) == CFNumberGetTypeID()) {
            NSNumber *n = (__bridge NSNumber *)childBatt;
            int32_t candidate = n.intValue;
            if (candidate >= 0 && candidate <= 100) v = candidate;
        }
        CFRelease(childBatt);
        if (v >= 0) return v;
    }
    return -1;
}

static void populateDockTelemetry(ShengPenDockSnapshot *snap) {
    CFMutableDictionaryRef matching = IOServiceMatching("ShengBattery");
    if (!matching) return;

    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) != KERN_SUCCESS) {
        return;
    }

    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("ShengPenState"), kCFAllocatorDefault, 0);
        IOObjectRelease(svc);
        if (prop) {
            if (CFGetTypeID(prop) == CFDictionaryGetTypeID()) {
                NSDictionary *dict = (__bridge NSDictionary *)prop;
                snap->dockFound    = 1u;
                snap->validMask    = dictU32(dict, @"ValidMask");
                snap->sequence     = dictU32(dict, @"Sequence");
                snap->sampleTimeMs = dictU64(dict, @"SampleTimeMs");
                snap->errors       = dictU32(dict, @"Errors");
                snap->lastResult   = dictI32(dict, @"LastResult");
                snap->macLow       = dictU32(dict, @"PenMacLow");
                snap->macHigh      = dictU32(dict, @"PenMacHigh");
                snap->hall3        = dictU32(dict, @"Hall3");
                snap->hall4        = dictU32(dict, @"Hall4");
                snap->txState      = dictU32(dict, @"TxState");
                snap->placeErr     = dictU32(dict, @"PlaceError");
                snap->ioutMa       = dictU32(dict, @"TxIout");
                snap->voutMv       = dictU32(dict, @"TxVout");
                if ((snap->validMask & SHENG_PEN_VALID_SOC) && dict[@"Soc"]) {
                    int32_t soc = dictI32(dict, @"Soc");
                    snap->soc = (soc >= 0 && soc <= 100) ? soc : -1;
                } else {
                    snap->soc = -1;
                }
                snap->macValid = (uint8_t)sheng_pen_dock_mac_from_words(
                    snap->validMask, snap->macLow, snap->macHigh, snap->macBytes, NULL);
            }
            CFRelease(prop);
            if (snap->dockFound) break;
        }
    }
    IOObjectRelease(iter);
}

typedef CFTypeRef (*ShengIOPSCopyPowerSourcesByTypeFn)(int type);
static const int kShengIOPSSourceAll            = 0;
static const int kShengIOPSSourceForAccessories = 4;

static int32_t readBatteryFromPowerSourcesBlob(CFTypeRef blob, NSString *targetProd) {
    if (!blob) return -1;
    CFArrayRef list = IOPSCopyPowerSourcesList(blob);
    if (!list) return -1;

    int32_t result = -1;
    CFIndex count = CFArrayGetCount(list);
    for (CFIndex i = 0; i < count; ++i) {
        CFTypeRef ps = CFArrayGetValueAtIndex(list, i);
        CFDictionaryRef descRef = IOPSGetPowerSourceDescription(blob, ps);
        if (!descRef) continue;
        NSDictionary *desc = (__bridge NSDictionary *)descRef;

        // Exclude InternalBattery / internal transport power sources
        NSString *transport = [desc[@kIOPSTransportTypeKey] isKindOfClass:[NSString class]]
            ? desc[@kIOPSTransportTypeKey] : nil;
        NSString *type = [desc[@kIOPSTypeKey] isKindOfClass:[NSString class]]
            ? desc[@kIOPSTypeKey] : nil;
        if ((transport && [transport isEqualToString:@kIOPSInternalType]) ||
            (type && [type isEqualToString:@kIOPSInternalBatteryType])) {
            continue;
        }

        NSString *name = [desc[@kIOPSNameKey] isKindOfClass:[NSString class]]
            ? desc[@kIOPSNameKey] : nil;
        if (!name || name.length == 0) continue;

        BOOL matched = NO;
        if (targetProd && targetProd.length > 0 &&
            [name caseInsensitiveCompare:targetProd] == NSOrderedSame) {
            matched = YES;
        } else if ([name rangeOfString:@"Focus Pen" options:NSCaseInsensitiveSearch].location != NSNotFound) {
            matched = YES;
        }
        if (!matched) continue;

        id curObj = desc[@kIOPSCurrentCapacityKey];
        if (![curObj isKindOfClass:[NSNumber class]]) continue;
        double cur = [curObj doubleValue];
        if (!isfinite(cur) || cur < 0.0) continue;
        id maxObj = desc[@kIOPSMaxCapacityKey];
        double maxCap = [maxObj isKindOfClass:[NSNumber class]] ? [maxObj doubleValue] : 100.0;
        if (!isfinite(maxCap) || maxCap <= 0.0) maxCap = 100.0;

        int32_t pct = (maxCap > 0.0 && maxCap != 100.0)
            ? (int32_t)llround((cur * 100.0) / maxCap)
            : (int32_t)llround(cur);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        result = pct;
        break;
    }

    CFRelease(list);
    return result;
}

static int32_t readBlePowerSourceBatteryPercent(const char *productName) {
    NSString *targetProd = (productName && productName[0])
        ? [NSString stringWithUTF8String:productName]
        : nil;

    // Resolve IOKit's IOPSCopyPowerSourcesByType dynamically (same source as
    // `pmset -g accps`) without importing private SDK headers: query accessory
    // power sources (4) first, then all power sources (0), then public fallback.
    static ShengIOPSCopyPowerSourcesByTypeFn sCopyByType = NULL;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        sCopyByType = (ShengIOPSCopyPowerSourcesByTypeFn)dlsym(RTLD_DEFAULT, "IOPSCopyPowerSourcesByType");
    });

    if (sCopyByType) {
        CFTypeRef accBlob = sCopyByType(kShengIOPSSourceForAccessories);
        if (accBlob) {
            int32_t pct = readBatteryFromPowerSourcesBlob(accBlob, targetProd);
            CFRelease(accBlob);
            if (pct >= 0) return pct;
        }
        CFTypeRef allBlob = sCopyByType(kShengIOPSSourceAll);
        if (allBlob) {
            int32_t pct = readBatteryFromPowerSourcesBlob(allBlob, targetProd);
            CFRelease(allBlob);
            if (pct >= 0) return pct;
        }
    }

    CFTypeRef pubBlob = IOPSCopyPowerSourcesInfo();
    if (!pubBlob) return -1;
    int32_t pct = readBatteryFromPowerSourcesBlob(pubBlob, targetProd);
    CFRelease(pubBlob);
    return pct;
}

static void populateBleHidTelemetry(ShengPenDockSnapshot *snap) {
    CFMutableDictionaryRef matching = IOServiceMatching("IOHIDUserDevice");
    if (matching) {
        io_iterator_t iter = IO_OBJECT_NULL;
        if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) == KERN_SUCCESS) {
            io_service_t svc;
            while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
                CFMutableDictionaryRef props = NULL;
                if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
                    NSDictionary *dict = (__bridge NSDictionary *)props;
                    uint32_t vid = dictU32(dict, @"VendorID");
                    uint32_t pid = dictU32(dict, @"ProductID");
                    NSString *prod = [dict[@"Product"] isKindOfClass:[NSString class]] ? dict[@"Product"] : nil;
                    NSString *tr   = [dict[@"Transport"] isKindOfClass:[NSString class]] ? dict[@"Transport"] : nil;

                    BOOL exactId = (vid == kPenVidXiaomi && (pid == kPenPidM80p || pid == kPenPidP81c));
                    BOOL fallbackName = (!exactId && tr && [tr isEqualToString:@"Bluetooth Low Energy"] && prod &&
                                         [prod rangeOfString:@"Focus Pen" options:NSCaseInsensitiveSearch].location != NSNotFound);
                    if (exactId || fallbackName) {
                        if (!snap->bleConnected) {
                            snap->bleConnected = 1u;
                            snap->bleVid = vid;
                            snap->blePid = pid;
                            if (prod) strlcpy(snap->bleProduct, prod.UTF8String, sizeof(snap->bleProduct));
                            if (tr) strlcpy(snap->bleTransport, tr.UTF8String, sizeof(snap->bleTransport));
                            id ser = dict[@"SerialNumber"];
                            if ([ser isKindOfClass:[NSString class]]) {
                                strlcpy(snap->bleSerial, [(NSString *)ser UTF8String], sizeof(snap->bleSerial));
                            }
                        }
                        int32_t batt = readBatteryPercentForEntry(svc, dict);
                        if (batt >= 0) {
                            snap->bleBattery = batt;
                            CFRelease(props);
                            IOObjectRelease(svc);
                            break;
                        }
                    }
                    CFRelease(props);
                }
                IOObjectRelease(svc);
            }
            IOObjectRelease(iter);
        }
    }

    // Fallback to public IOKit Power Sources API (same data as `pmset -g accps`)
    // whenever IOHIDUserDevice reports BatteryPercent < 0 on macOS 27.3.
    if (snap->bleConnected && snap->bleBattery < 0) {
        int32_t psBatt = readBlePowerSourceBatteryPercent(snap->bleProduct);
        if (psBatt >= 0) {
            snap->bleBattery = psBatt;
        }
    }
}

static void populateKernelDiag(ShengPenDockSnapshot *snap) {
    static const size_t kMaxDiagBytes = 131072u;
    size_t len = 0;
    if (sysctlbyname("kern.unixnu_disp_diag", NULL, &len, NULL, 0) != 0 || len == 0 || len > kMaxDiagBytes) {
        return;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        size_t pad = (attempt == 0) ? 4096u : 8192u;
        size_t cap = (len + pad <= kMaxDiagBytes) ? (len + pad) : kMaxDiagBytes;
        char *buf = (char *)calloc(1u, cap + 1u);
        if (!buf) return;
        size_t actual = cap;
        int rc = sysctlbyname("kern.unixnu_disp_diag", buf, &actual, NULL, 0);
        if (rc == 0) {
            if (actual > cap) actual = cap;
            buf[actual] = '\0';
            sheng_pen_dock_parse_kernel_diag(buf, &snap->diag);
            free(buf);
            return;
        }
        int err = errno;
        free(buf);
        if (err != ENOMEM) return;
        if (sysctlbyname("kern.unixnu_disp_diag", NULL, &len, NULL, 0) != 0 || len == 0 || len > kMaxDiagBytes) {
            return;
        }
    }
}

static ShengPenDockSnapshot captureSnapshot(BOOL btOn, BOOL pairing) {
    ShengPenDockSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.soc = -1;
    snap.bleBattery = -1;
    snap.btPoweredOn = btOn ? 1u : 0u;
    snap.pairingInProgress = pairing ? 1u : 0u;
    snap.nowMs = monotonicNowMs();

    populateDockTelemetry(&snap);
    populateBleHidTelemetry(&snap);
    populateKernelDiag(&snap);
    return snap;
}

static NSString *normalizeMacString(NSString *raw) {
    if (!raw) return nil;
    uint8_t bytes[6];
    if (!sheng_pen_dock_parse_mac(raw.UTF8String, bytes)) return nil;
    char fmt[18];
    sheng_pen_dock_format_mac(bytes, fmt);
    return [NSString stringWithUTF8String:fmt];
}

static void formatDockMacPair(const ShengPenDockSnapshot *s, NSString **outMsb, NSString **outLsb) {
    uint8_t msb[6], lsb[6];
    if (s && sheng_pen_dock_mac_from_words(s->validMask, s->macLow, s->macHigh, msb, lsb)) {
        char mStr[18], lStr[18];
        sheng_pen_dock_format_mac(msb, mStr);
        sheng_pen_dock_format_mac(lsb, lStr);
        if (outMsb) *outMsb = [NSString stringWithUTF8String:mStr];
        if (outLsb) *outLsb = [NSString stringWithUTF8String:lStr];
    } else {
        if (outMsb) *outMsb = nil;
        if (outLsb) *outLsb = nil;
    }
}

static void printStatus(void) {
    ShengPenDockSnapshot s = captureSnapshot(NO, NO);
    if (!s.dockFound) {
        printf("dock: unavailable (ShengPenState not published on ShengBattery; check touch-pen!=0)\n");
    } else {
        NSString *msb = nil, *lsb = nil;
        formatDockMacPair(&s, &msb, &lsb);
        printf("dock: seq=%u valid=0x%x sampleMs=%llu err=%u lastRes=%d\n",
               s.sequence, s.validMask, (unsigned long long)s.sampleTimeMs, s.errors, s.lastResult);
        printf("dock: hall3=%u hall4=%u soc=%d txState=%u placeErr=%u iout=%u vout=%u\n",
               s.hall3, s.hall4, s.soc, s.txState, s.placeErr, s.ioutMa, s.voutMv);
        printf("dock: macRaw=0x%04x:%08x macMsb=%s macLsb=%s\n",
               s.macHigh & 0xffffu, s.macLow,
               msb ? msb.UTF8String : "none",
               lsb ? lsb.UTF8String : "none");
    }

    if (s.bleConnected) {
        printf("hid: attached=1 vid=0x%04x pid=0x%04x batt=%d transport=\"%s\" product=\"%s\"\n",
               s.bleVid, s.blePid, s.bleBattery, s.bleTransport, s.bleProduct);
    } else {
        printf("hid: attached=0 (no 0022:4D80/4D81 IOHIDUserDevice)\n");
    }

    if (s.diag.present) {
        printf("kernel: mode=%u svc=%u ev=%u ble=%u/%u r5=%u r2=%u key=0x%x pmax=%u palm=%u\n",
               s.diag.mode, s.diag.svcActive, s.diag.svcEvents,
               s.diag.bleSeen, s.diag.bleAttached,
               s.diag.r5Count, s.diag.r2Count, s.diag.lastKey,
               s.diag.pMax, s.diag.palmDrops);
    }
    fflush(stdout);
}

// ============================================================================
// LaunchAgent auto-start helper (zero sudo, atomic write)
// ============================================================================

static NSString *launchAgentPlistPath(void) {
    return [NSHomeDirectory() stringByAppendingPathComponent:
            [NSString stringWithFormat:@"Library/LaunchAgents/%@.plist", kLaunchAgentLabel]];
}

static BOOL isLaunchAgentEnabled(void) {
    return [[NSFileManager defaultManager] fileExistsAtPath:launchAgentPlistPath()];
}

static BOOL setLaunchAgentEnabled(BOOL enable) {
    NSString *plistPath = launchAgentPlistPath();

    // For a RunAtLoad=YES, KeepAlive=NO user LaunchAgent in ~/Library/LaunchAgents/,
    // never synchronously call launchctl bootout/bootstrap on our own running process:
    // bootout would SIGTERM the running Menu Bar app and deadlock the main thread, and
    // bootstrap would immediately spawn a redundant duplicate instance.
    if (!enable) {
        [[NSFileManager defaultManager] removeItemAtPath:plistPath error:nil];
        return !isLaunchAgentEnabled();
    }

    NSString *execPath = NSBundle.mainBundle.executablePath;
    if (!execPath || execPath.length == 0) {
        execPath = NSProcessInfo.processInfo.arguments.firstObject;
    }
    if (!execPath || execPath.length == 0) return NO;

    NSString *agentsDir = [plistPath stringByDeletingLastPathComponent];
    [[NSFileManager defaultManager] createDirectoryAtPath:agentsDir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];

    NSDictionary *plistDict = @{
        @"Label": kLaunchAgentLabel,
        @"ProgramArguments": @[execPath],
        @"RunAtLoad": @YES,
        @"KeepAlive": @NO,
        @"ProcessType": @"Interactive"
    };
    NSError *err = nil;
    NSData *xmlData = [NSPropertyListSerialization dataWithPropertyList:plistDict
                                                                 format:NSPropertyListXMLFormat_v1_0
                                                                options:0
                                                                  error:&err];
    if (!xmlData || err) return NO;

    NSString *tmpPath = [plistPath stringByAppendingString:@".tmp"];
    if (![xmlData writeToFile:tmpPath options:NSDataWritingAtomic error:&err]) {
        return NO;
    }
    if (rename(tmpPath.fileSystemRepresentation, plistPath.fileSystemRepresentation) != 0) {
        unlink(tmpPath.fileSystemRepresentation);
        return NO;
    }
    return YES;
}

// ============================================================================
// Programmatic Retina vector template icon (Light & Dark menu bar adaptive)
// ============================================================================

static NSImage *makeStylusStatusIcon(ShengPenUiStatus status) {
    NSImage *img = [NSImage imageWithSize:NSMakeSize(18.0, 18.0)
                                  flipped:NO
                           drawingHandler:^BOOL(NSRect dstRect) {
        (void)dstRect;
        [[NSColor blackColor] setStroke];
        [[NSColor blackColor] setFill];

        // Diagonal stylus silhouette (bottom-left tip -> top-right cap)
        NSAffineTransform *xf = [NSAffineTransform transform];
        [xf translateXBy:8.5 yBy:9.0];
        [xf rotateByDegrees:-45.0];
        [xf concat];

        // Tapered barrel + tip
        NSBezierPath *body = [NSBezierPath bezierPath];
        [body moveToPoint:NSMakePoint(-1.6, -4.0)];
        [body lineToPoint:NSMakePoint(0.0, -7.6)];   // nib tip
        [body lineToPoint:NSMakePoint(1.6, -4.0)];
        [body lineToPoint:NSMakePoint(1.6, 5.2)];
        [body curveToPoint:NSMakePoint(-1.6, 5.2)
             controlPoint1:NSMakePoint(1.6, 6.8)
             controlPoint2:NSMakePoint(-1.6, 6.8)];
        [body closePath];
        body.lineWidth = 1.25;
        body.lineJoinStyle = NSLineJoinStyleRound;

        if (status == SHENG_PEN_UI_DISCONNECTED) {
            [body stroke];
        } else {
            [body fill];
            // Subtle transparent cap groove
            [NSGraphicsContext saveGraphicsState];
            [NSGraphicsContext currentContext].compositingOperation = NSCompositingOperationClear;
            NSBezierPath *groove = [NSBezierPath bezierPath];
            [groove moveToPoint:NSMakePoint(-1.7, 3.0)];
            [groove lineToPoint:NSMakePoint(1.7, 3.0)];
            groove.lineWidth = 0.9;
            [groove stroke];
            [NSGraphicsContext restoreGraphicsState];
        }

        // Undo rotation for upright overlay badges
        [xf invert];
        [xf concat];

        if (status == SHENG_PEN_UI_CHARGING) {
            // Crisp miniature lightning bolt at bottom-right
            NSBezierPath *bolt = [NSBezierPath bezierPath];
            [bolt moveToPoint:NSMakePoint(14.5, 9.2)];
            [bolt lineToPoint:NSMakePoint(11.4, 5.0)];
            [bolt lineToPoint:NSMakePoint(13.6, 5.0)];
            [bolt lineToPoint:NSMakePoint(12.2, 1.0)];
            [bolt lineToPoint:NSMakePoint(16.2, 6.0)];
            [bolt lineToPoint:NSMakePoint(13.9, 6.0)];
            [bolt closePath];
            [bolt fill];
        } else if (status == SHENG_PEN_UI_MISALIGNED) {
            // Crisp exclamation badge at bottom-right
            NSBezierPath *bar = [NSBezierPath bezierPath];
            [bar moveToPoint:NSMakePoint(14.6, 8.6)];
            [bar lineToPoint:NSMakePoint(14.6, 4.2)];
            bar.lineWidth = 1.8;
            bar.lineCapStyle = NSLineCapStyleRound;
            [bar stroke];
            NSBezierPath *dot = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(13.7, 1.4, 1.8, 1.8)];
            [dot fill];
        } else if (status == SHENG_PEN_UI_PAIRING) {
            // Subtle pairing radio arc at bottom-right
            NSBezierPath *arc = [NSBezierPath bezierPath];
            [arc appendBezierPathWithArcWithCenter:NSMakePoint(13.5, 4.5)
                                            radius:2.6
                                        startAngle:-30.0
                                          endAngle:75.0];
            arc.lineWidth = 1.3;
            arc.lineCapStyle = NSLineCapStyleRound;
            [arc stroke];
        }

        return YES;
    }];
    [img setTemplate:YES];
    return img;
}

static NSImage *cachedStylusStatusIcon(ShengPenUiStatus status) {
    static NSImage *sIconCache[6] = { nil, nil, nil, nil, nil, nil };
    unsigned idx = (unsigned)status;
    if (idx >= 6u) idx = (unsigned)SHENG_PEN_UI_DISCONNECTED;
    if (!sIconCache[idx]) {
        sIconCache[idx] = makeStylusStatusIcon((ShengPenUiStatus)idx);
    }
    return sIconCache[idx];
}

// ============================================================================
// CoreBluetooth Pairing Session (shared by CLI --pair/--daemon & Menu Bar UI)
// ============================================================================

@protocol ShengPenBlePairDelegate <NSObject>
@optional
- (void)blePairingStateDidChange:(BOOL)btPoweredOn pairing:(BOOL)pairing;
- (void)blePairingDidFinish:(BOOL)succeeded message:(NSString *)message;
@end

@interface ShengPenBleManager : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate>
@property (nonatomic, weak) id<ShengPenBlePairDelegate> delegate;
@property (nonatomic, strong) CBCentralManager *central;
@property (nonatomic, strong) CBPeripheral *activePeripheral;
@property (nonatomic, copy) NSString *targetMacPrimary;
@property (nonatomic, copy) NSString *targetMacAlt;
@property (nonatomic, assign) BOOL scanning;
@property (nonatomic, assign) BOOL pairingActive;
@property (nonatomic, assign) BOOL verboseLog;
@property (nonatomic, strong) NSTimer *pairTimeoutTimer;
@end

@implementation ShengPenBleManager

- (instancetype)initWithVerbose:(BOOL)verbose {
    self = [super init];
    if (self) {
        _verboseLog = verbose;
        _central = [[CBCentralManager alloc] initWithDelegate:self
                                                        queue:dispatch_get_main_queue()
                                                      options:@{CBCentralManagerOptionShowPowerAlertKey: @NO}];
        [self attachPairingAgentIfAvailable];
    }
    return self;
}

- (BOOL)isPoweredOn {
    return self.central.state == CBManagerStatePoweredOn;
}

- (void)logLine:(NSString *)msg {
    if (self.verboseLog) {
        printf("%s\n", msg.UTF8String);
        fflush(stdout);
    }
}

- (void)attachPairingAgentIfAvailable {
    SEL agentSel = NSSelectorFromString(@"sharedPairingAgent");
    if (![_central respondsToSelector:agentSel]) return;
    id (*getAgent)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
    id agent = getAgent(_central, agentSel);
    SEL setDelSel = NSSelectorFromString(@"setDelegate:");
    if (agent && [agent respondsToSelector:setDelSel]) {
        void (*setDel)(id, SEL, id) = (void (*)(id, SEL, id))objc_msgSend;
        setDel(agent, setDelSel, self);
    }
}

- (NSString *)addressForPeripheral:(CBPeripheral *)peripheral {
    SEL addrSel = NSSelectorFromString(@"retrieveAddressForPeripheral:");
    if (![_central respondsToSelector:addrSel]) return nil;
    id (*getAddr)(id, SEL, id) = (id (*)(id, SEL, id))objc_msgSend;
    id raw = getAddr(_central, addrSel, peripheral);
    if ([raw isKindOfClass:[NSData class]]) {
        NSData *data = (NSData *)raw;
        if (data.length == 6) {
            const uint8_t *b = (const uint8_t *)data.bytes;
            return [NSString stringWithFormat:@"%02X:%02X:%02X:%02X:%02X:%02X",
                    b[0], b[1], b[2], b[3], b[4], b[5]];
        }
    } else if ([raw isKindOfClass:[NSString class]]) {
        return normalizeMacString((NSString *)raw);
    }
    return nil;
}

- (BOOL)matchesTargetMac:(NSString *)addr {
    if (!addr) return NO;
    if (self.targetMacPrimary && [addr isEqualToString:self.targetMacPrimary]) return YES;
    if (self.targetMacAlt && [addr isEqualToString:self.targetMacAlt]) return YES;
    return NO;
}

- (void)requestPairIfSupported:(CBPeripheral *)peripheral {
    SEL agentSel = NSSelectorFromString(@"sharedPairingAgent");
    if (![_central respondsToSelector:agentSel]) return;
    id (*getAgent)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
    id agent = getAgent(_central, agentSel);
    SEL pairSel = NSSelectorFromString(@"pairPeer:");
    if (agent && [agent respondsToSelector:pairSel]) {
        [self logLine:[NSString stringWithFormat:@"dock-pair: requesting native BLE pairing for %@",
                       peripheral.identifier.UUIDString]];
        void (*pairPeer)(id, SEL, id) = (void (*)(id, SEL, id))objc_msgSend;
        pairPeer(agent, pairSel, peripheral);
    }
}

- (void)pairingAgent:(id)agent peerDidRequestPairing:(id)peer type:(NSInteger)type passkey:(NSNumber *)passkey {
    (void)passkey;
    BOOL match = (self.activePeripheral != nil && [peer isEqual:self.activePeripheral]);
    BOOL accept = (match && type == 0);
    [self logLine:[NSString stringWithFormat:@"dock-pair: pairing request type=%ld match=%d -> %s",
                   (long)type, match ? 1 : 0, accept ? "accept" : "reject"]];
    SEL respSel = NSSelectorFromString(@"respondToPairingRequest:type:accept:data:");
    if (agent && [agent respondsToSelector:respSel]) {
        void (*respond)(id, SEL, id, NSInteger, BOOL, id) =
            (void (*)(id, SEL, id, NSInteger, BOOL, id))objc_msgSend;
        respond(agent, respSel, peer, type, accept, nil);
    }
}

- (void)pairingAgent:(id)agent peerDidCompletePairing:(id)peer {
    (void)agent;
    (void)peer;
    [self logLine:@"dock-pair: pairing completed"];
}

- (void)pairingAgent:(id)agent peerDidFailToCompletePairing:(id)peer error:(NSError *)error {
    (void)agent;
    (void)peer;
    [self logLine:[NSString stringWithFormat:@"dock-pair: pairing failed: %@",
                   error ? error.localizedDescription : @"unknown"]];
    [self finishPairing:NO message:(error ? error.localizedDescription : @"pairing failed")];
}

- (void)stopScan {
    if (self.scanning) {
        [self.central stopScan];
        self.scanning = NO;
    }
}

- (void)cancelTimeout {
    [self.pairTimeoutTimer invalidate];
    self.pairTimeoutTimer = nil;
}

- (void)finishPairing:(BOOL)succeeded message:(NSString *)msg {
    [self stopScan];
    [self cancelTimeout];
    if (!succeeded && self.activePeripheral) {
        [self.central cancelPeripheralConnection:self.activePeripheral];
        self.activePeripheral = nil;
    }
    BOOL wasActive = self.pairingActive;
    self.pairingActive = NO;
    if (wasActive) {
        __weak ShengPenBleManager *weakSelf = self;
        NSString *msgCopy = [msg copy];
        dispatch_async(dispatch_get_main_queue(), ^{
            ShengPenBleManager *strongSelf = weakSelf;
            if (!strongSelf) return;
            id<ShengPenBlePairDelegate> del = strongSelf.delegate;
            if ([del respondsToSelector:@selector(blePairingDidFinish:message:)]) {
                [del blePairingDidFinish:succeeded message:msgCopy];
            } else if ([del respondsToSelector:@selector(blePairingStateDidChange:pairing:)]) {
                [del blePairingStateDidChange:strongSelf.isPoweredOn pairing:NO];
            }
        });
    }
}

- (void)startPairingWithPrimaryMac:(NSString *)primaryMac
                            altMac:(NSString *)altMac
                        timeoutSec:(NSTimeInterval)timeoutSec {
    self.targetMacPrimary = primaryMac;
    self.targetMacAlt = altMac;
    if (!self.isPoweredOn) {
        [self finishPairing:NO message:@"Bluetooth is powered off"];
        return;
    }
    if (self.pairingActive) return;

    self.pairingActive = YES;
    self.activePeripheral = nil;

    [self cancelTimeout];
    if (timeoutSec > 0.0) {
        __weak ShengPenBleManager *weakSelf = self;
        self.pairTimeoutTimer = [NSTimer scheduledTimerWithTimeInterval:timeoutSec
                                                                repeats:NO
                                                                  block:^(NSTimer *t) {
            (void)t;
            [weakSelf finishPairing:NO message:@"timed out waiting for Focus Pen"];
        }];
        [[NSRunLoop mainRunLoop] addTimer:self.pairTimeoutTimer forMode:NSRunLoopCommonModes];
    }

    if (!self.scanning) {
        self.scanning = YES;
        [self logLine:[NSString stringWithFormat:@"dock-pair: scanning BLE for target MAC %@%@%@",
                       self.targetMacPrimary ?: @"<Focus Pen HID>",
                       self.targetMacAlt ? @" / " : @"",
                       self.targetMacAlt ?: @""]];
        [self.central scanForPeripheralsWithServices:nil
                                             options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
    }

    __weak ShengPenBleManager *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        ShengPenBleManager *strongSelf = weakSelf;
        if (!strongSelf) return;
        id<ShengPenBlePairDelegate> del = strongSelf.delegate;
        if ([del respondsToSelector:@selector(blePairingStateDidChange:pairing:)]) {
            [del blePairingStateDidChange:strongSelf.isPoweredOn pairing:strongSelf.pairingActive];
        }
    });
}

- (void)notifyHidAttached {
    if (self.pairingActive) {
        [self finishPairing:YES message:@"HID attached"];
    } else {
        [self stopScan];
    }
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)central {
    [self logLine:[NSString stringWithFormat:@"dock-pair: CoreBluetooth state=%ld", (long)central.state]];
    if (central.state != CBManagerStatePoweredOn && self.pairingActive) {
        [self finishPairing:NO message:@"Bluetooth turned off"];
        return;
    }
    __weak ShengPenBleManager *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        ShengPenBleManager *strongSelf = weakSelf;
        if (!strongSelf) return;
        id<ShengPenBlePairDelegate> del = strongSelf.delegate;
        if ([del respondsToSelector:@selector(blePairingStateDidChange:pairing:)]) {
            [del blePairingStateDidChange:strongSelf.isPoweredOn pairing:strongSelf.pairingActive];
        }
    });
}

- (void)centralManager:(CBCentralManager *)central
 didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)advertisementData
                  RSSI:(NSNumber *)RSSI {
    (void)central;
    if (!self.pairingActive || self.activePeripheral) return;

    NSString *addr = [self addressForPeripheral:peripheral];
    NSString *name = peripheral.name ?: advertisementData[CBAdvertisementDataLocalNameKey];
    BOOL macMatched = [self matchesTargetMac:addr];
    BOOL nameLooksFocusPen = (name &&
        ([name rangeOfString:@"Focus Pen" options:NSCaseInsensitiveSearch].location != NSNotFound ||
         [name rangeOfString:@"Xiaomi" options:NSCaseInsensitiveSearch].location != NSNotFound));

    if (self.targetMacPrimary) {
        if (!macMatched) {
            // Only fall back to name+HID-service match if runtime address lookup is unavailable.
            if (addr != nil || !nameLooksFocusPen) return;
            NSArray<CBUUID *> *svcs = advertisementData[CBAdvertisementDataServiceUUIDsKey];
            BOOL hasHid = NO;
            CBUUID *hidUuid = [CBUUID UUIDWithString:@"1812"];
            for (CBUUID *u in svcs) {
                if ([u isEqual:hidUuid]) { hasHid = YES; break; }
            }
            if (!hasHid) return;
        }
    } else {
        // Manual scan without dock MAC: require Focus Pen name + HID service (0x1812)
        if (!nameLooksFocusPen) return;
        NSArray<CBUUID *> *svcs = advertisementData[CBAdvertisementDataServiceUUIDsKey];
        BOOL hasHid = NO;
        CBUUID *hidUuid = [CBUUID UUIDWithString:@"1812"];
        for (CBUUID *u in svcs) {
            if ([u isEqual:hidUuid]) { hasHid = YES; break; }
        }
        if (!hasHid) return;
    }

    [self logLine:[NSString stringWithFormat:@"dock-pair: matched peripheral uuid=%@ addr=%@ name=\"%@\" rssi=%d",
                   peripheral.identifier.UUIDString, addr ?: @"n/a", name ?: @"", RSSI ? RSSI.intValue : 0]];
    [self stopScan];
    self.activePeripheral = peripheral;
    peripheral.delegate = self;
    [self.central connectPeripheral:peripheral options:nil];
    [self requestPairIfSupported:peripheral];
}

- (void)centralManager:(CBCentralManager *)central didConnectPeripheral:(CBPeripheral *)peripheral {
    (void)central;
    [self logLine:[NSString stringWithFormat:@"dock-pair: connected to %@; discovering HID service 0x1812",
                   peripheral.identifier.UUIDString]];
    [peripheral discoverServices:@[[CBUUID UUIDWithString:@"1812"]]];
}

- (void)centralManager:(CBCentralManager *)central didFailToConnectPeripheral:(CBPeripheral *)peripheral error:(NSError *)error {
    (void)central;
    (void)peripheral;
    [self logLine:[NSString stringWithFormat:@"dock-pair: connect failed: %@",
                   error ? error.localizedDescription : @"unknown"]];
    self.activePeripheral = nil;
    [self finishPairing:NO message:(error ? error.localizedDescription : @"connect failed")];
}

- (void)centralManager:(CBCentralManager *)central didDisconnectPeripheral:(CBPeripheral *)peripheral error:(NSError *)error {
    (void)central;
    (void)peripheral;
    [self logLine:[NSString stringWithFormat:@"dock-pair: disconnected: %@",
                   error ? error.localizedDescription : @"clean"]];
    self.activePeripheral = nil;
}

- (void)peripheral:(CBPeripheral *)peripheral didDiscoverServices:(NSError *)error {
    if (error) {
        [self logLine:[NSString stringWithFormat:@"dock-pair: service discovery error: %@", error.localizedDescription]];
        return;
    }
    for (CBService *svc in peripheral.services) {
        [peripheral discoverCharacteristics:nil forService:svc];
    }
}

- (void)peripheral:(CBPeripheral *)peripheral didDiscoverCharacteristicsForService:(CBService *)service error:(NSError *)error {
    (void)peripheral;
    if (error) return;
    [self logLine:[NSString stringWithFormat:@"dock-pair: discovered %lu characteristics on service %@",
                   (unsigned long)service.characteristics.count, service.UUID.UUIDString]];
}

@end

// ============================================================================
// Safe UserNotifications Wrapper (never crashes outside .app bundle)
// ============================================================================

static BOOL gNotificationsUnavailable = NO;

static BOOL hasValidAppBundleForNotifications(void) {
    if (gNotificationsUnavailable) return NO;
    NSString *bid = NSBundle.mainBundle.bundleIdentifier;
    return (bid != nil && bid.length > 0 && [NSBundle.mainBundle.bundlePath hasSuffix:@".app"]);
}

static void requestNotificationPermissionIfBundled(void) {
    if (!hasValidAppBundleForNotifications()) return;
    if (@available(macOS 10.14, *)) {
        @try {
            UNUserNotificationCenter *center = [UNUserNotificationCenter currentNotificationCenter];
            [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                                  completionHandler:^(BOOL granted, NSError *error) {
                (void)granted;
                (void)error;
            }];
        } @catch (NSException *ex) {
            (void)ex;
            gNotificationsUnavailable = YES;
        }
    }
}

static void postLocalNotificationIfEnabled(NSString *identifier, NSString *title, NSString *body) {
    if (![[NSUserDefaults standardUserDefaults] boolForKey:kPrefEnableNotifications]) return;
    if (!hasValidAppBundleForNotifications()) return;
    if (@available(macOS 10.14, *)) {
        @try {
            UNUserNotificationCenter *center = [UNUserNotificationCenter currentNotificationCenter];
            [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings *settings) {
                if (settings.authorizationStatus != UNAuthorizationStatusAuthorized &&
                    settings.authorizationStatus != UNAuthorizationStatusProvisional) {
                    return;
                }
                UNMutableNotificationContent *content = [[UNMutableNotificationContent alloc] init];
                content.title = title;
                content.body = body;
                UNNotificationRequest *req = [UNNotificationRequest requestWithIdentifier:identifier
                                                                                  content:content
                                                                                  trigger:nil];
                [center addNotificationRequest:req withCompletionHandler:nil];
            }];
        } @catch (NSException *ex) {
            (void)ex;
            gNotificationsUnavailable = YES;
        }
    }
}

// ============================================================================
// Stylus Event Engine (Focus Pen Key Remapper + 3-Mode Smooth Scroll + Inertia)
// ============================================================================

@class ShengPenEventEngine;

@protocol ShengPenEventEngineDelegate <NSObject>
@optional
- (void)eventEngineDidRequestModeToggle:(ShengPenEventEngine *)engine;
@end

@interface ShengPenHidBridge : NSObject
@property (atomic, weak) ShengPenEventEngine *engine;
- (BOOL)isCancelled;
- (void)markCancelled;
@end

@implementation ShengPenHidBridge {
    atomic_bool _cancelled;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        atomic_init(&_cancelled, false);
    }
    return self;
}

- (BOOL)isCancelled {
    return atomic_load(&_cancelled) ? YES : NO;
}

- (void)markCancelled {
    atomic_store(&_cancelled, true);
}

@end

@interface ShengPenEventEngine : NSObject
@property (nonatomic, weak) id<ShengPenEventEngineDelegate> delegate;
@property (nonatomic, assign, readonly) BOOL isRunning;
@property (nonatomic, assign, readonly) BOOL needsTap;
@property (nonatomic, assign) ShengPenUserConfig config;
- (instancetype)initWithConfig:(const ShengPenUserConfig *)cfg;
- (void)updateConfig:(const ShengPenUserConfig *)cfg;
- (void)syncRunningState;
- (void)syncKernelR2BaselineFromDiag:(const ShengPenKernelDiag *)diag nowMs:(uint64_t)nowMs;
- (void)stop;
- (void)handleHidUsage:(uint32_t)usage pressed:(BOOL)pressed;
- (void)handleHidDeviceRemoved;
- (CGEventRef)handleTapEvent:(CGEventRef)event type:(CGEventType)type;
@end

static void focusPenHidInputCallback(void *context, IOReturn result, void *sender, IOHIDValueRef value) {
    (void)result;
    (void)sender;
    if (!context || !value) return;
    ShengPenHidBridge *bridge = (__bridge ShengPenHidBridge *)context;
    if ([bridge isCancelled]) return;
    IOHIDElementRef elem = IOHIDValueGetElement(value);
    if (!elem) return;
    uint32_t page = IOHIDElementGetUsagePage(elem);
    if (page != kHIDPage_KeyboardOrKeypad) return;
    uint32_t usage = IOHIDElementGetUsage(elem);
    if (sheng_pen_key_slot_from_hid_usage(usage) == SHENG_PEN_KEY_NONE) return;
    BOOL pressed = (IOHIDValueGetIntegerValue(value) != 0);
    ShengPenEventEngine *engine = bridge.engine;
    if (engine) {
        [engine handleHidUsage:usage pressed:pressed];
    }
}

static void focusPenHidRemovalCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef device) {
    (void)result;
    (void)sender;
    (void)device;
    if (!context) return;
    ShengPenHidBridge *bridge = (__bridge ShengPenHidBridge *)context;
    if ([bridge isCancelled]) return;
    ShengPenEventEngine *engine = bridge.engine;
    if (engine) {
        [engine handleHidDeviceRemoved];
    }
}

static CGEventRef eventTapCallback(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon) {
    (void)proxy;
    if (!refcon) return event;
    ShengPenEventEngine *engine = (__bridge ShengPenEventEngine *)refcon;
    return [engine handleTapEvent:event type:type];
}

@implementation ShengPenEventEngine {
    ShengPenScrollEngine  _scrollEngine;
    ShengPenButtonGlide   _btnGlide;
    ShengPenFocusPress    _focusPress;
    ShengPenKeySlot       _focusPressSlot;
    ShengPenKeyCorrelator _correlator;
    ShengPenClickTracker  _clickTracker;
    os_unfair_lock        _correlatorLock;
    CFMachPortRef         _eventTap;
    CFRunLoopSourceRef    _tapSource;
    IOHIDManagerRef       _hidManager;
    ShengPenHidBridge    *_hidBridge;
    dispatch_queue_t      _hidQueue;
    atomic_bool           _hidEverDelivered;
    dispatch_source_t     _inertiaTimer;
    dispatch_source_t     _btnGlideTimer;
    dispatch_source_t     _focusLongPressTimer;
    AXUIElementRef        _axSystemWide;
    uint32_t              _lastKernelR2Count;
    BOOL                  _hasKernelR2Baseline;
    uint64_t              _lastPenKeyDownMs;
    BOOL                  _pendingSyntheticUp;
    CGPoint               _pendingSyntheticUpPt;
    int64_t               _pendingSyntheticUpClickCount;
    uint64_t              _pendingSyntheticUpGen;
    BOOL                  _consumedHoldRightDown;
    BOOL                  _consumedHoldOtherDown;
}

- (instancetype)initWithConfig:(const ShengPenUserConfig *)cfg {
    self = [super init];
    if (self) {
        _correlatorLock = OS_UNFAIR_LOCK_INIT;
        atomic_init(&_hidEverDelivered, false);
        if (cfg) {
            _config = *cfg;
            sheng_pen_config_sanitize(&_config);
        } else {
            sheng_pen_config_init_default(&_config);
        }
        sheng_pen_scroll_engine_init(&_scrollEngine);
        sheng_pen_btn_glide_init(&_btnGlide);
        sheng_pen_focus_press_init(&_focusPress);
        _focusPressSlot = SHENG_PEN_KEY_NONE;
        sheng_pen_key_correlator_init(&_correlator);
        sheng_pen_click_tracker_init(&_clickTracker);
        _hidQueue = dispatch_queue_create("com.unixnu.sheng-pen-dock.hid",
                                          dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                                                  QOS_CLASS_USER_INTERACTIVE, 0));
        _axSystemWide = AXUIElementCreateSystemWide();
        if (_axSystemWide) {
            AXUIElementSetMessagingTimeout(_axSystemWide, 0.05f);
        }
    }
    return self;
}

- (void)dealloc {
    [self stop];
    if (_axSystemWide) {
        CFRelease(_axSystemWide);
        _axSystemWide = NULL;
    }
}

- (BOOL)isRunning {
    return (_eventTap != NULL);
}

- (BOOL)needsTap {
    return (sheng_pen_config_needs_event_tap(&_config) != 0);
}

- (void)updateConfig:(const ShengPenUserConfig *)cfg {
    if (!cfg) return;
    ShengPenUserConfig clean = *cfg;
    sheng_pen_config_sanitize(&clean);
    BOOL modeChanged = (clean.scrollMode != _config.scrollMode);
    BOOL focusActionChanged = (_focusPress.active && _focusPressSlot != SHENG_PEN_KEY_NONE &&
                               sheng_pen_config_action_for_slot(&clean, _focusPressSlot) != SHENG_BTN_FOCUS_SMART);
    _config = clean;
    if (focusActionChanged) {
        [self resetFocusPressState];
    }
    if (modeChanged) {
        [self cancelButtonGlide];
        ShengPenScrollOutput cancelOut;
        sheng_pen_scroll_on_cancel_all(&_scrollEngine, &cancelOut);
        [self applyScrollOutput:&cancelOut];
        [self stopInertiaTimer];
        [self flushPendingSyntheticLeftUp];
        sheng_pen_scroll_engine_init(&_scrollEngine);
    }
    [self syncRunningState];
}

- (void)syncRunningState {
    if (!self.needsTap || !AXIsProcessTrusted()) {
        [self stop];
        return;
    }
    if (!_eventTap) {
        [self start];
    }
}

- (void)startHidManagerIfPossible {
    if (_hidManager) return;
    IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (!mgr) return;

    NSArray *criteria = @[
        @{ @kIOHIDVendorIDKey: @(kPenVidXiaomi), @kIOHIDProductIDKey: @(kPenPidM80p) },
        @{ @kIOHIDVendorIDKey: @(kPenVidXiaomi), @kIOHIDProductIDKey: @(kPenPidP81c) }
    ];
    IOHIDManagerSetDeviceMatchingMultiple(mgr, (__bridge CFArrayRef)criteria);

    IOReturn openRc = IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);
    if (openRc != kIOReturnSuccess) {
        CFRelease(mgr);
        return;
    }

    ShengPenHidBridge *bridge = [[ShengPenHidBridge alloc] init];
    bridge.engine = self;

    IOHIDManagerRegisterInputValueCallback(mgr, focusPenHidInputCallback, (__bridge void *)bridge);
    IOHIDManagerRegisterDeviceRemovalCallback(mgr, focusPenHidRemovalCallback, (__bridge void *)bridge);
    IOHIDManagerSetDispatchQueue(mgr, _hidQueue);
    IOHIDManagerSetCancelHandler(mgr, ^{
        // Keep bridge alive until IOHIDManager finishes cancelling all in-flight callbacks.
        (void)bridge;
        IOHIDManagerClose(mgr, kIOHIDOptionsTypeNone);
        CFRelease(mgr);
    });
    IOHIDManagerActivate(mgr);

    _hidBridge = bridge;
    _hidManager = mgr;
}

- (void)stopHidManager {
    if (_hidBridge) {
        [_hidBridge markCancelled];
        _hidBridge.engine = nil;
        _hidBridge = nil;
    }
    if (_hidManager) {
        IOHIDManagerRef mgr = _hidManager;
        _hidManager = NULL;
        IOHIDManagerCancel(mgr);
    }
}

- (void)start {
    if (_eventTap) return;
    if (!AXIsProcessTrusted()) return;

    os_unfair_lock_lock(&_correlatorLock);
    sheng_pen_key_correlator_init(&_correlator);
    os_unfair_lock_unlock(&_correlatorLock);
    atomic_store(&_hidEverDelivered, false);
    _lastPenKeyDownMs = 0ull;
    sheng_pen_scroll_engine_init(&_scrollEngine);
    [self resetFocusPressState];

    // Baseline kernel [pen] r2 counter for fallback key correlation if IOHIDManager
    // cannot open without Input Monitoring permission.
    ShengPenDockSnapshot baseSnap;
    memset(&baseSnap, 0, sizeof(baseSnap));
    populateKernelDiag(&baseSnap);
    if (baseSnap.diag.present) {
        _lastKernelR2Count = baseSnap.diag.r2Count;
        _hasKernelR2Baseline = YES;
    } else {
        _hasKernelR2Baseline = NO;
    }

    [self startHidManagerIfPossible];

    _consumedHoldRightDown = NO;
    _consumedHoldOtherDown = NO;

    CGEventMask mask =
        CGEventMaskBit(kCGEventLeftMouseDown) |
        CGEventMaskBit(kCGEventLeftMouseDragged) |
        CGEventMaskBit(kCGEventLeftMouseUp) |
        CGEventMaskBit(kCGEventRightMouseDown) |
        CGEventMaskBit(kCGEventRightMouseDragged) |
        CGEventMaskBit(kCGEventRightMouseUp) |
        CGEventMaskBit(kCGEventOtherMouseDown) |
        CGEventMaskBit(kCGEventOtherMouseDragged) |
        CGEventMaskBit(kCGEventOtherMouseUp) |
        CGEventMaskBit(kCGEventMouseMoved) |
        CGEventMaskBit(kCGEventTabletProximity) |
        CGEventMaskBit(kCGEventKeyDown) |
        CGEventMaskBit(kCGEventKeyUp) |
        CGEventMaskBit(kCGEventScrollWheel);

    _eventTap = CGEventTapCreate(kCGSessionEventTap,
                                 kCGHeadInsertEventTap,
                                 kCGEventTapOptionDefault,
                                 mask,
                                 eventTapCallback,
                                 (__bridge void *)self);
    if (!_eventTap) {
        [self stopHidManager];
        return;
    }

    _tapSource = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, _eventTap, 0);
    if (!_tapSource) {
        CFMachPortInvalidate(_eventTap);
        CFRelease(_eventTap);
        _eventTap = NULL;
        [self stopHidManager];
        return;
    }

    CFRunLoopAddSource(CFRunLoopGetMain(), _tapSource, kCFRunLoopCommonModes);
    CGEventTapEnable(_eventTap, true);
}

- (void)stop {
    [self resetFocusPressState];
    [self cancelButtonGlide];
    ShengPenScrollOutput cancelOut;
    sheng_pen_scroll_on_cancel_all(&_scrollEngine, &cancelOut);
    [self applyScrollOutput:&cancelOut];
    [self stopInertiaTimer];
    [self flushPendingSyntheticLeftUp];
    if (_eventTap) {
        CGEventTapEnable(_eventTap, false);
    }
    if (_tapSource) {
        CFRunLoopRemoveSource(CFRunLoopGetMain(), _tapSource, kCFRunLoopCommonModes);
        CFRelease(_tapSource);
        _tapSource = NULL;
    }
    if (_eventTap) {
        CFMachPortInvalidate(_eventTap);
        CFRelease(_eventTap);
        _eventTap = NULL;
    }
    [self stopHidManager];

    os_unfair_lock_lock(&_correlatorLock);
    sheng_pen_key_correlator_init(&_correlator);
    os_unfair_lock_unlock(&_correlatorLock);
    atomic_store(&_hidEverDelivered, false);
    _lastPenKeyDownMs = 0ull;
    _consumedHoldRightDown = NO;
    _consumedHoldOtherDown = NO;
    sheng_pen_scroll_engine_init(&_scrollEngine);
    sheng_pen_btn_glide_init(&_btnGlide);
    sheng_pen_click_tracker_init(&_clickTracker);
}

- (void)startButtonGlideTimer {
    if (_btnGlideTimer) return;
    __weak ShengPenEventEngine *weakSelf = self;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer,
                              dispatch_time(DISPATCH_TIME_NOW, (int64_t)(SHENG_PEN_BTN_GLIDE_STEP_MS * NSEC_PER_MSEC)),
                              (uint64_t)(SHENG_PEN_BTN_GLIDE_STEP_MS * NSEC_PER_MSEC),
                              (uint64_t)(1 * NSEC_PER_MSEC));
    dispatch_source_set_event_handler(timer, ^{
        ShengPenEventEngine *strongSelf = weakSelf;
        if (!strongSelf) return;
        ShengPenButtonGlideOutput out;
        sheng_pen_btn_glide_tick(&strongSelf->_btnGlide, monotonicNowMs(), &out);
        [strongSelf applyButtonGlideOutput:&out];
    });
    _btnGlideTimer = timer;
    dispatch_resume(timer);
}

- (void)stopButtonGlideTimer {
    if (_btnGlideTimer) {
        dispatch_source_cancel(_btnGlideTimer);
        _btnGlideTimer = nil;
    }
}

- (void)applyButtonGlideOutput:(const ShengPenButtonGlideOutput *)out {
    if (!out) return;
    if (out->emitCancelPrev) {
        [self postSyntheticScrollDx:0
                                 dy:0
                        scrollPhase:out->prevClosePhase
                      momentumPhase:SHENG_MOMENTUM_NONE];
    }
    if (out->stopTimer) {
        [self stopButtonGlideTimer];
    }
    if (out->emitScroll) {
        [self postSyntheticScrollDx:0
                                 dy:out->scrollDy
                        scrollPhase:out->scrollPhase
                      momentumPhase:SHENG_MOMENTUM_NONE];
    }
    if (out->startTimer) {
        [self startButtonGlideTimer];
    }
}

- (void)cancelButtonGlide {
    ShengPenButtonGlideOutput out;
    sheng_pen_btn_glide_cancel(&_btnGlide, &out);
    [self applyButtonGlideOutput:&out];
    [self stopButtonGlideTimer];
}

- (void)cancelFocusLongPressTimer {
    if (_focusLongPressTimer) {
        dispatch_source_cancel(_focusLongPressTimer);
        _focusLongPressTimer = nil;
    }
}

- (void)resetFocusPressState {
    [self cancelFocusLongPressTimer];
    ShengPenFocusPressOutput out;
    sheng_pen_focus_press_reset(&_focusPress, &out);
    _focusPressSlot = SHENG_PEN_KEY_NONE;
}

- (void)dispatchFocusAction:(ShengPenFocusAction)focusAction nowMs:(uint64_t)nowMs {
    if (focusAction == SHENG_FOCUS_ACT_SCREENSHOT) {
        [self executeButtonAction:SHENG_BTN_SCREENSHOT nowMs:nowMs];
    } else if (focusAction == SHENG_FOCUS_ACT_TOGGLE_MODE) {
        __weak ShengPenEventEngine *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            ShengPenEventEngine *strongSelf = weakSelf;
            if (!strongSelf) return;
            id<ShengPenEventEngineDelegate> del = strongSelf.delegate;
            if ([del respondsToSelector:@selector(eventEngineDidRequestModeToggle:)]) {
                [del eventEngineDidRequestModeToggle:strongSelf];
            }
        });
    }
}

- (void)startFocusLongPressTimerForGeneration:(uint64_t)gen {
    [self cancelFocusLongPressTimer];
    __weak ShengPenEventEngine *weakSelf = self;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer,
                              dispatch_time(DISPATCH_TIME_NOW, (int64_t)(SHENG_PEN_LONG_PRESS_MS * NSEC_PER_MSEC)),
                              DISPATCH_TIME_FOREVER,
                              (uint64_t)(5 * NSEC_PER_MSEC));
    dispatch_source_set_event_handler(timer, ^{
        ShengPenEventEngine *strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf cancelFocusLongPressTimer];
        ShengPenFocusPressOutput out;
        sheng_pen_focus_press_on_timer(&strongSelf->_focusPress, gen, &out);
        if (out.action != SHENG_FOCUS_ACT_NONE) {
            [strongSelf dispatchFocusAction:out.action nowMs:monotonicNowMs()];
        }
    });
    _focusLongPressTimer = timer;
    dispatch_resume(timer);
}

- (void)startInertiaTimer {
    if (_inertiaTimer) return;
    __weak ShengPenEventEngine *weakSelf = self;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer,
                              dispatch_time(DISPATCH_TIME_NOW, (int64_t)(8 * NSEC_PER_MSEC)),
                              (uint64_t)(8 * NSEC_PER_MSEC),
                              (uint64_t)(1 * NSEC_PER_MSEC));
    dispatch_source_set_event_handler(timer, ^{
        ShengPenEventEngine *strongSelf = weakSelf;
        if (!strongSelf) return;
        ShengPenScrollOutput out;
        sheng_pen_scroll_on_inertia_tick(&strongSelf->_scrollEngine, monotonicNowMs(), &out);
        [strongSelf applyScrollOutput:&out];
    });
    _inertiaTimer = timer;
    dispatch_resume(timer);
}

- (void)stopInertiaTimer {
    if (_inertiaTimer) {
        dispatch_source_cancel(_inertiaTimer);
        _inertiaTimer = nil;
    }
}

- (void)handleHidUsage:(uint32_t)usage pressed:(BOOL)pressed {
    ShengPenKeySlot slot = sheng_pen_key_slot_from_hid_usage(usage);
    if (slot == SHENG_PEN_KEY_NONE) return;
    atomic_store(&_hidEverDelivered, true);
    uint64_t nowMs = monotonicNowMs();

    os_unfair_lock_lock(&_correlatorLock);
    sheng_pen_key_correlator_record_hid(&_correlator, slot, pressed ? 1 : 0, nowMs);
    os_unfair_lock_unlock(&_correlatorLock);

    if (!pressed) {
        __weak ShengPenEventEngine *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            ShengPenEventEngine *strongSelf = weakSelf;
            if (!strongSelf) return;
            if (sheng_pen_config_action_for_slot(&strongSelf->_config, slot) == SHENG_BTN_HOLD_SCROLL) {
                ShengPenScrollOutput out;
                sheng_pen_scroll_on_hold_key_released(&strongSelf->_scrollEngine,
                                                      &strongSelf->_config,
                                                      monotonicNowMs(),
                                                      &out);
                [strongSelf applyScrollOutput:&out];
            }
        });
    }
}

- (void)handleHidDeviceRemoved {
    os_unfair_lock_lock(&_correlatorLock);
    sheng_pen_key_correlator_init(&_correlator);
    os_unfair_lock_unlock(&_correlatorLock);

    __weak ShengPenEventEngine *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        ShengPenEventEngine *strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf resetFocusPressState];
    });
}

- (BOOL)isHoldScrollKeyHeld {
    os_unfair_lock_lock(&_correlatorLock);
    int held = sheng_pen_key_correlator_is_hold_scroll_active(&_correlator, &_config);
    os_unfair_lock_unlock(&_correlatorLock);
    return (held != 0);
}

- (CGPoint)currentCursorPoint {
    CGEventRef tmp = CGEventCreate(NULL);
    if (!tmp) return CGPointZero;
    CGPoint pt = CGEventGetLocation(tmp);
    CFRelease(tmp);
    return pt;
}

- (void)postTaggedEvent:(CGEventRef)ev {
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, SHENG_PEN_EVENT_MAGIC);
    CGEventPost(kCGSessionEventTap, ev);
    CFRelease(ev);
}

- (void)postSyntheticScrollDx:(int32_t)dx
                           dy:(int32_t)dy
                  scrollPhase:(ShengPenScrollPhase)scrollPhase
                momentumPhase:(ShengPenMomentumPhase)momentumPhase {
    if (dx == 0 && dy == 0 &&
        scrollPhase == SHENG_SCROLL_PHASE_NONE &&
        momentumPhase == SHENG_MOMENTUM_NONE) {
        return;
    }
    CGEventRef ev = CGEventCreateScrollWheelEvent2(NULL, kCGScrollEventUnitPixel, 2, dy, dx, 0);
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGScrollWheelEventIsContinuous, 1);
    CGEventSetIntegerValueField(ev, kCGScrollWheelEventScrollPhase, (int64_t)scrollPhase);
    CGEventSetIntegerValueField(ev, kCGScrollWheelEventMomentumPhase, (int64_t)momentumPhase);
    [self postTaggedEvent:ev];
}

- (void)flushPendingSyntheticLeftUp {
    if (!_pendingSyntheticUp) return;
    CGPoint pt = _pendingSyntheticUpPt;
    int64_t count = _pendingSyntheticUpClickCount;
    _pendingSyntheticUp = NO;
    _pendingSyntheticUpGen++;
    CGEventRef up = CGEventCreateMouseEvent(NULL, kCGEventLeftMouseUp, pt, kCGMouseButtonLeft);
    if (up) {
        CGEventSetIntegerValueField(up, kCGMouseEventClickState, count);
        [self postTaggedEvent:up];
    }
}

- (void)postSyntheticLeftClickAt:(CGPoint)pt {
    // Preserve strict Down -> Up ordering if another tap arrives within 12 ms.
    [self flushPendingSyntheticLeftUp];

    uint64_t nowMs = monotonicNowMs();
    int64_t clickCount = (int64_t)sheng_pen_click_tracker_next(&_clickTracker, pt.x, pt.y, nowMs);

    CGEventRef down = CGEventCreateMouseEvent(NULL, kCGEventLeftMouseDown, pt, kCGMouseButtonLeft);
    if (down) {
        CGEventSetIntegerValueField(down, kCGMouseEventClickState, clickCount);
        [self postTaggedEvent:down];
    }

    _pendingSyntheticUp = YES;
    _pendingSyntheticUpPt = pt;
    _pendingSyntheticUpClickCount = clickCount;
    uint64_t gen = ++_pendingSyntheticUpGen;

    __weak ShengPenEventEngine *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(12 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        ShengPenEventEngine *strongSelf = weakSelf;
        if (!strongSelf || !strongSelf->_pendingSyntheticUp || strongSelf->_pendingSyntheticUpGen != gen) {
            return;
        }
        [strongSelf flushPendingSyntheticLeftUp];
    });
}

- (void)postSyntheticMouseClick:(CGEventType)downType upType:(CGEventType)upType button:(CGMouseButton)btn {
    CGPoint pt = [self currentCursorPoint];
    CGEventRef down = CGEventCreateMouseEvent(NULL, downType, pt, btn);
    CGEventRef up   = CGEventCreateMouseEvent(NULL, upType, pt, btn);
    [self postTaggedEvent:down];
    [self postTaggedEvent:up];
}

- (void)postSyntheticKey:(CGKeyCode)keyCode flags:(CGEventFlags)flags {
    CGEventRef down = CGEventCreateKeyboardEvent(NULL, keyCode, true);
    CGEventRef up   = CGEventCreateKeyboardEvent(NULL, keyCode, false);
    if (down) {
        CGEventSetFlags(down, flags);
        [self postTaggedEvent:down];
    }
    if (up) {
        CGEventSetFlags(up, flags);
        [self postTaggedEvent:up];
    }
}

- (void)applyScrollOutput:(const ShengPenScrollOutput *)out {
    if (!out) return;
    if (out->stopInertiaTimer) {
        [self stopInertiaTimer];
    }
    if (out->emitClick) {
        [self postSyntheticLeftClickAt:CGPointMake(out->clickX, out->clickY)];
    }
    if (out->emitScroll) {
        [self postSyntheticScrollDx:out->scrollDx
                                 dy:out->scrollDy
                        scrollPhase:out->scrollPhase
                      momentumPhase:out->momentumPhase];
    }
    if (out->startInertiaTimer) {
        [self startInertiaTimer];
    }
}

- (void)executeButtonAction:(ShengPenButtonAction)action nowMs:(uint64_t)nowMs {
    switch (action) {
        case SHENG_BTN_RIGHT_CLICK:
            [self postSyntheticMouseClick:kCGEventRightMouseDown
                                   upType:kCGEventRightMouseUp
                                   button:kCGMouseButtonRight];
            break;
        case SHENG_BTN_MIDDLE_CLICK:
            [self postSyntheticMouseClick:kCGEventOtherMouseDown
                                   upType:kCGEventOtherMouseUp
                                   button:kCGMouseButtonCenter];
            break;
        case SHENG_BTN_UNDO:
            [self postSyntheticKey:6 flags:kCGEventFlagMaskCommand]; // Cmd+Z
            break;
        case SHENG_BTN_REDO:
            [self postSyntheticKey:6 flags:(kCGEventFlagMaskCommand | kCGEventFlagMaskShift)]; // Shift+Cmd+Z
            break;
        case SHENG_BTN_SCREENSHOT:
            [self postSyntheticKey:21 flags:(kCGEventFlagMaskCommand | kCGEventFlagMaskShift)]; // Shift+Cmd+4
            break;
        case SHENG_BTN_BROWSER_BACK:
            [self postSyntheticKey:33 flags:kCGEventFlagMaskCommand]; // Cmd+[
            break;
        case SHENG_BTN_BROWSER_FORWARD:
            [self postSyntheticKey:30 flags:kCGEventFlagMaskCommand]; // Cmd+]
            break;
        case SHENG_BTN_SMOOTH_PAGE_DOWN: {
            [self cancelButtonGlide];
            ShengPenScrollOutput out;
            sheng_pen_scroll_trigger_smooth_page(&_scrollEngine, &_config, 1, nowMs, &out);
            [self applyScrollOutput:&out];
            break;
        }
        case SHENG_BTN_SMOOTH_PAGE_UP: {
            [self cancelButtonGlide];
            ShengPenScrollOutput out;
            sheng_pen_scroll_trigger_smooth_page(&_scrollEngine, &_config, 0, nowMs, &out);
            [self applyScrollOutput:&out];
            break;
        }
        case SHENG_BTN_SCROLL_DOWN:
        case SHENG_BTN_SCROLL_UP: {
            ShengPenScrollOutput cancelOut;
            sheng_pen_scroll_on_cancel_all(&_scrollEngine, &cancelOut);
            [self applyScrollOutput:&cancelOut];
            ShengPenButtonGlideOutput glideOut;
            sheng_pen_btn_glide_start(&_btnGlide, (action == SHENG_BTN_SCROLL_DOWN) ? 1 : 0, nowMs, &glideOut);
            [self applyButtonGlideOutput:&glideOut];
            break;
        }
        case SHENG_BTN_FOCUS_SMART:
        case SHENG_BTN_HOLD_SCROLL:
        case SHENG_BTN_DISABLED:
        case SHENG_BTN_NATIVE:
        default:
            break;
    }
}

- (void)inspectAxElementAt:(CGPoint)pt
               outBundleId:(NSString *__autoreleasing *)outBundleId
                   outRole:(NSString *__autoreleasing *)outRole
               outEditable:(BOOL *)outEditable {
    NSString *bundleId = [NSWorkspace sharedWorkspace].frontmostApplication.bundleIdentifier;
    NSString *roleStr = nil;
    BOOL editable = NO;

    if (_axSystemWide) {
        AXUIElementRef elem = NULL;
        if (AXUIElementCopyElementAtPosition(_axSystemWide, (float)pt.x, (float)pt.y, &elem) == kAXErrorSuccess && elem) {
            pid_t pid = 0;
            if (AXUIElementGetPid(elem, &pid) == kAXErrorSuccess && pid > 0) {
                NSRunningApplication *targetApp = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
                if (targetApp.bundleIdentifier.length > 0) {
                    bundleId = targetApp.bundleIdentifier;
                }
            }

            CFTypeRef roleRef = NULL;
            if (AXUIElementCopyAttributeValue(elem, kAXRoleAttribute, &roleRef) == kAXErrorSuccess && roleRef) {
                if (CFGetTypeID(roleRef) == CFStringGetTypeID()) {
                    roleStr = [(__bridge NSString *)roleRef copy];
                }
                CFRelease(roleRef);
            }

            CFTypeRef subroleRef = NULL;
            if (AXUIElementCopyAttributeValue(elem, kAXSubroleAttribute, &subroleRef) == kAXErrorSuccess && subroleRef) {
                if (CFGetTypeID(subroleRef) == CFStringGetTypeID()) {
                    NSString *sub = (__bridge NSString *)subroleRef;
                    if ([sub isEqualToString:@"AXCloseButton"] ||
                        [sub isEqualToString:@"AXMinimizeButton"] ||
                        [sub isEqualToString:@"AXZoomButton"] ||
                        [sub isEqualToString:@"AXFullScreenButton"] ||
                        [sub isEqualToString:@"AXSearchField"]) {
                        roleStr = [sub copy];
                    }
                }
                CFRelease(subroleRef);
            }

            // Detect macOS 15/27 52pt unified titlebar hits on AXWindow or child
            // AXGroup / AXStaticText / AXToolbar / AXUnknown elements via kAXWindowAttribute.
            if (!roleStr || (!sheng_pen_ax_role_is_interactive_bypass(roleStr.UTF8String) &&
                             ([roleStr isEqualToString:@"AXWindow"] ||
                              [roleStr isEqualToString:@"AXGroup"] ||
                              [roleStr isEqualToString:@"AXStaticText"] ||
                              [roleStr isEqualToString:@"AXToolbar"] ||
                              [roleStr isEqualToString:@"AXUnknown"]))) {
                AXUIElementRef winElem = NULL;
                CFTypeRef winRef = NULL;
                if (roleStr && [roleStr isEqualToString:@"AXWindow"]) {
                    winElem = elem;
                } else if (AXUIElementCopyAttributeValue(elem, kAXWindowAttribute, &winRef) == kAXErrorSuccess && winRef) {
                    if (CFGetTypeID(winRef) == AXUIElementGetTypeID()) {
                        winElem = (AXUIElementRef)winRef;
                    }
                }
                if (winElem) {
                    CFTypeRef posRef = NULL;
                    if (AXUIElementCopyAttributeValue(winElem, kAXPositionAttribute, &posRef) == kAXErrorSuccess && posRef) {
                        if (CFGetTypeID(posRef) == AXValueGetTypeID()) {
                            CGPoint winPos = CGPointZero;
                            if (AXValueGetValue((AXValueRef)posRef, kAXValueTypeCGPoint, &winPos)) {
                                if (pt.y >= winPos.y && pt.y <= winPos.y + 52.0) {
                                    roleStr = @"AXTitleBar";
                                }
                            }
                        }
                        CFRelease(posRef);
                    }
                }
                if (winRef) {
                    CFRelease(winRef);
                }
            }

            // Detect editable text areas/fields so text editing and selection remain native.
            if (roleStr && ([roleStr isEqualToString:@"AXTextField"] ||
                            [roleStr isEqualToString:@"AXSearchField"] ||
                            [roleStr isEqualToString:@"AXSecureTextField"] ||
                            [roleStr isEqualToString:@"AXComboBox"] ||
                            [roleStr isEqualToString:@"AXTextArea"])) {
                Boolean settable = false;
                if (AXUIElementIsAttributeSettable(elem, kAXValueAttribute, &settable) == kAXErrorSuccess && settable) {
                    editable = YES;
                }
            }

            CFRelease(elem);
        }
    }

    if (outBundleId) *outBundleId = bundleId;
    if (outRole) *outRole = roleStr;
    if (outEditable) *outEditable = editable;
}

- (BOOL)hasAnyInterceptedKeySlot {
    BOOL active = NO;
    os_unfair_lock_lock(&_correlatorLock);
    for (int s = (int)SHENG_PEN_KEY_LOWER; s < (int)SHENG_PEN_KEY_SLOTS; ++s) {
        if (_correlator.cgInterceptedActive[s]) {
            active = YES;
            break;
        }
    }
    os_unfair_lock_unlock(&_correlatorLock);
    return active;
}

- (void)refreshKernelR2BaselineNow {
    ShengPenDockSnapshot diagSnap;
    memset(&diagSnap, 0, sizeof(diagSnap));
    populateKernelDiag(&diagSnap);
    if (diagSnap.diag.present) {
        _lastKernelR2Count = diagSnap.diag.r2Count;
        _hasKernelR2Baseline = YES;
    }
}

- (void)syncKernelR2BaselineFromDiag:(const ShengPenKernelDiag *)diag nowMs:(uint64_t)nowMs {
    if (!diag || !diag->present || atomic_load(&_hidEverDelivered)) return;
    if ([self hasAnyInterceptedKeySlot]) return;
    if (_lastPenKeyDownMs > 0ull && nowMs >= _lastPenKeyDownMs &&
        (nowMs - _lastPenKeyDownMs) < 150ull) {
        return;
    }
    _lastKernelR2Count = diag->r2Count;
    _hasKernelR2Baseline = YES;
}

- (BOOL)matchFocusPenKeyEventForSlot:(ShengPenKeySlot)slot
                           isKeyDown:(BOOL)isKeyDown
                        isAutoRepeat:(BOOL)isAutoRepeat
                               nowMs:(uint64_t)nowMs {
    os_unfair_lock_lock(&_correlatorLock);
    int matched = sheng_pen_key_correlator_match_cg_event(
        &_correlator, slot, isKeyDown ? 1 : 0, isAutoRepeat ? 1 : 0, nowMs);
    os_unfair_lock_unlock(&_correlatorLock);
    if (matched) {
        if (isKeyDown && !isAutoRepeat) {
            _lastPenKeyDownMs = nowMs;
        } else if (!isKeyDown && !atomic_load(&_hidEverDelivered)) {
            // Absorb the BLE Report 2 key-release r2Count increment immediately and
            // once more after 80 ms so it can never hijack a later main keyboard press.
            [self refreshKernelR2BaselineNow];
            __weak ShengPenEventEngine *weakSelf = self;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(80 * NSEC_PER_MSEC)),
                           dispatch_get_main_queue(), ^{
                ShengPenEventEngine *strongSelf = weakSelf;
                if (!strongSelf || atomic_load(&strongSelf->_hidEverDelivered)) return;
                if (![strongSelf hasAnyInterceptedKeySlot]) {
                    [strongSelf refreshKernelR2BaselineNow];
                }
            });
        }
        return YES;
    }

    // Fallback when IOHIDManager has not delivered keyboard reports (e.g. macOS
    // Accessibility granted without separate Input Monitoring permission):
    // sample kernel [pen] r2 counter on PageUp/PageDown/F19 KeyDown to prove
    // the event originated from Focus Pen BLE Report 2, never the main keyboard.
    if (!atomic_load(&_hidEverDelivered) && isKeyDown && !isAutoRepeat) {
        ShengPenDockSnapshot diagSnap;
        memset(&diagSnap, 0, sizeof(diagSnap));
        populateKernelDiag(&diagSnap);
        if (diagSnap.diag.present) {
            uint32_t expectedUsage = sheng_pen_hid_usage_for_slot(slot);
            BOOL r2Advanced = (_hasKernelR2Baseline && diagSnap.diag.r2Count != _lastKernelR2Count);
            _lastKernelR2Count = diagSnap.diag.r2Count;
            _hasKernelR2Baseline = YES;
            if (r2Advanced && diagSnap.diag.lastKey == expectedUsage) {
                os_unfair_lock_lock(&_correlatorLock);
                sheng_pen_key_correlator_record_hid(&_correlator, slot, 1, nowMs);
                matched = sheng_pen_key_correlator_match_cg_event(
                    &_correlator, slot, 1, 0, nowMs);
                os_unfair_lock_unlock(&_correlatorLock);
                if (matched) {
                    _lastPenKeyDownMs = nowMs;
                    return YES;
                }
            }
        }
    }

    return NO;
}

- (CGEventRef)handleTapEvent:(CGEventRef)event type:(CGEventType)type {
    // Safety guard: reset gesture/key state before re-enabling if macOS disabled our tap.
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        [self resetFocusPressState];
        [self cancelButtonGlide];
        ShengPenScrollOutput cancelOut;
        sheng_pen_scroll_on_cancel_all(&_scrollEngine, &cancelOut);
        [self applyScrollOutput:&cancelOut];
        [self stopInertiaTimer];
        [self flushPendingSyntheticLeftUp];
        sheng_pen_scroll_engine_init(&_scrollEngine);
        sheng_pen_btn_glide_init(&_btnGlide);
        os_unfair_lock_lock(&_correlatorLock);
        sheng_pen_key_correlator_init(&_correlator);
        os_unfair_lock_unlock(&_correlatorLock);
        _consumedHoldRightDown = NO;
        _consumedHoldOtherDown = NO;
        if (!atomic_load(&_hidEverDelivered)) {
            [self refreshKernelR2BaselineNow];
        }
        if (_eventTap) {
            CGEventTapEnable(_eventTap, true);
        }
        return event;
    }

    // Zero infinite recursion: immediately pass through any self-synthesized event.
    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == SHENG_PEN_EVENT_MAGIC) {
        return event;
    }

    uint64_t nowMs = monotonicNowMs();

    // Proximity leave cancels active PENDING/SCROLLING touch states cleanly
    // without firing a phantom click and without killing natural inertia coasting.
    if (type == kCGEventTabletProximity) {
        int64_t enterProx = CGEventGetIntegerValueField(event, kCGTabletProximityEventEnterProximity);
        if (enterProx == 0) {
            ShengPenScrollOutput proxOut;
            sheng_pen_scroll_on_proximity_leave(&_scrollEngine, nowMs, &proxOut);
            [self applyScrollOutput:&proxOut];
        }
        return event;
    }

    // Physical scroll wheel cancels any running stylus inertia or button glide immediately.
    if (type == kCGEventScrollWheel) {
        [self cancelButtonGlide];
        ShengPenScrollOutput out;
        sheng_pen_scroll_cancel_inertia(&_scrollEngine, &out);
        [self applyScrollOutput:&out];
        return event;
    }

    // 1. Focus Pen physical key remapping (PageDown / PageUp / F19)
    if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
        // Any real key press cancels running inertia.
        if (type == kCGEventKeyDown && _scrollEngine.state == SHENG_SCROLL_STATE_INERTIA) {
            ShengPenScrollOutput cancelOut;
            sheng_pen_scroll_cancel_inertia(&_scrollEngine, &cancelOut);
            [self applyScrollOutput:&cancelOut];
        }

        int64_t vk = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
        ShengPenKeySlot slot = sheng_pen_key_slot_from_vk(vk);
        if (slot == SHENG_PEN_KEY_NONE) {
            return event;
        }
        ShengPenButtonAction action = sheng_pen_config_action_for_slot(&_config, slot);
        if (action == SHENG_BTN_NATIVE) {
            return event;
        }

        BOOL isKeyDown = (type == kCGEventKeyDown);
        BOOL isRepeat = (CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) != 0);
        if (![self matchFocusPenKeyEventForSlot:slot isKeyDown:isKeyDown isAutoRepeat:isRepeat nowMs:nowMs]) {
            // Originated from Xiaomi Magnetic Keyboard Cover or another keyboard -> passthrough!
            return event;
        }

        if (action == SHENG_BTN_FOCUS_SMART) {
            if (isKeyDown) {
                if (!isRepeat && !_focusPress.active) {
                    _focusPressSlot = slot;
                }
                if (_focusPressSlot == slot) {
                    ShengPenFocusPressOutput fpOut;
                    sheng_pen_focus_press_on_down(&_focusPress, isRepeat ? 1 : 0, nowMs, &fpOut);
                    if (fpOut.startTimer) {
                        [self startFocusLongPressTimerForGeneration:fpOut.timerGeneration];
                    }
                }
            } else {
                if (_focusPress.active && _focusPressSlot == slot) {
                    ShengPenFocusPressOutput fpOut;
                    sheng_pen_focus_press_on_up(&_focusPress, nowMs, &fpOut);
                    _focusPressSlot = SHENG_PEN_KEY_NONE;
                    if (fpOut.cancelTimer) {
                        [self cancelFocusLongPressTimer];
                    }
                    if (fpOut.action != SHENG_FOCUS_ACT_NONE) {
                        [self dispatchFocusAction:fpOut.action nowMs:nowMs];
                    }
                }
            }
            return NULL;
        }

        if (isKeyDown && !isRepeat) {
            [self executeButtonAction:action nowMs:nowMs];
        } else if (isKeyDown && isRepeat &&
                   (action == SHENG_BTN_SCROLL_DOWN || action == SHENG_BTN_SCROLL_UP) &&
                   !_btnGlide.active) {
            [self executeButtonAction:action nowMs:nowMs];
        } else if (!isKeyDown && action == SHENG_BTN_HOLD_SCROLL) {
            ShengPenScrollOutput relOut;
            sheng_pen_scroll_on_hold_key_released(&_scrollEngine, &_config, nowMs, &relOut);
            [self applyScrollOutput:&relOut];
        }
        return NULL; // Consumed Focus Pen key
    }

    // Defensive Right/Other mouse handling ONLY while HoldScroll side button is active
    // (prevents kernel barrel buttons |= 2/4 from popping context menus or blocking hover scroll).
    if (type == kCGEventRightMouseDown || type == kCGEventRightMouseDragged || type == kCGEventRightMouseUp ||
        type == kCGEventOtherMouseDown || type == kCGEventOtherMouseDragged || type == kCGEventOtherMouseUp) {
        BOOL isRight = (type == kCGEventRightMouseDown || type == kCGEventRightMouseDragged || type == kCGEventRightMouseUp);
        BOOL isDown  = (type == kCGEventRightMouseDown || type == kCGEventOtherMouseDown);
        BOOL isDrag  = (type == kCGEventRightMouseDragged || type == kCGEventOtherMouseDragged);
        BOOL holdScroll = [self isHoldScrollKeyHeld];

        if (isDown) {
            if (!holdScroll) return event;
            if (isRight) _consumedHoldRightDown = YES;
            else _consumedHoldOtherDown = YES;
            return NULL;
        }
        if (isDrag) {
            if (!holdScroll) return event;
            CGPoint pt = CGEventGetLocation(event);
            ShengPenScrollOutput out;
            sheng_pen_scroll_on_move(&_scrollEngine, &_config, pt.x, pt.y, nowMs, 0, 1, &out);
            [self applyScrollOutput:&out];
            return NULL;
        }
        // Up: only consume if we consumed the matching Down.
        if (isRight && _consumedHoldRightDown) {
            _consumedHoldRightDown = NO;
            return NULL;
        }
        if (!isRight && _consumedHoldOtherDown) {
            _consumedHoldOtherDown = NO;
            return NULL;
        }
        return event;
    }

    // 2. Smooth stylus scroll engine (Hold-Button & Smart Global)
    if (type == kCGEventLeftMouseDown) {
        [self cancelButtonGlide];
        [self flushPendingSyntheticLeftUp];
        int64_t subtype = CGEventGetIntegerValueField(event, kCGMouseEventSubtype);
        BOOL isStylus = (subtype == kCGEventMouseSubtypeTabletPoint ||
                         subtype == kCGEventMouseSubtypeTabletProximity);
        BOOL holdScroll = [self isHoldScrollKeyHeld];
        CGEventFlags flags = CGEventGetFlags(event);
        BOOL modBypass = ((flags & (kCGEventFlagMaskShift |
                                    kCGEventFlagMaskCommand |
                                    kCGEventFlagMaskAlternate |
                                    kCGEventFlagMaskControl)) != 0);

        CGPoint pt = CGEventGetLocation(event);
        NSString *bundleId = nil;
        NSString *axRole = nil;
        BOOL axEditable = NO;

        // Only pay AX IPC cost on stylus down in Smart Global mode when not already bypassed.
        if (!holdScroll && _config.scrollMode == SHENG_SCROLL_SMART_GLOBAL && isStylus && !modBypass) {
            [self inspectAxElementAt:pt outBundleId:&bundleId outRole:&axRole outEditable:&axEditable];
        }

        ShengPenDragDecision decision = sheng_pen_should_intercept_drag(
            &_config,
            isStylus ? 1 : 0,
            holdScroll ? 1 : 0,
            modBypass ? 1 : 0,
            bundleId ? bundleId.UTF8String : NULL,
            axRole ? axRole.UTF8String : NULL,
            axEditable ? 1 : 0);

        ShengPenScrollOutput out;
        sheng_pen_scroll_on_down(&_scrollEngine, &_config, pt.x, pt.y, nowMs, decision, &out);
        [self applyScrollOutput:&out];
        return out.consumeEvent ? NULL : event;
    }

    if (type == kCGEventLeftMouseDragged || type == kCGEventMouseMoved) {
        BOOL isDragged = (type == kCGEventLeftMouseDragged);
        BOOL holdScroll = [self isHoldScrollKeyHeld];
        if (!isDragged && !holdScroll &&
            _scrollEngine.state != SHENG_SCROLL_STATE_SCROLLING &&
            _scrollEngine.state != SHENG_SCROLL_STATE_PENDING) {
            return event;
        }
        if (isDragged && _scrollEngine.state == SHENG_SCROLL_STATE_IDLE) {
            return event;
        }
        CGPoint pt = CGEventGetLocation(event);
        ShengPenScrollOutput out;
        sheng_pen_scroll_on_move(&_scrollEngine, &_config, pt.x, pt.y, nowMs,
                                 isDragged ? 1 : 0, holdScroll ? 1 : 0, &out);
        [self applyScrollOutput:&out];
        return out.consumeEvent ? NULL : event;
    }

    if (type == kCGEventLeftMouseUp) {
        if (_scrollEngine.state == SHENG_SCROLL_STATE_IDLE) {
            return event;
        }
        ShengPenScrollOutput out;
        sheng_pen_scroll_on_up(&_scrollEngine, &_config, nowMs, &out);
        [self applyScrollOutput:&out];
        return out.consumeEvent ? NULL : event;
    }

    return event;
}

@end

// ============================================================================
// Non-Activating Frosted-Glass Mode Switch HUD Pill (Zero Focus Stealing)
// ============================================================================

@interface ShengPenHudController : NSObject
- (void)showMessage:(NSString *)message duration:(NSTimeInterval)seconds;
- (void)dismissImmediately;
@end

@implementation ShengPenHudController {
    NSPanel            *_panel;
    NSVisualEffectView *_effectView;
    NSTextField        *_label;
    dispatch_source_t   _hideTimer;
    uint64_t            _generation;
}

- (void)ensurePanelCreated {
    if (_panel) return;

    NSRect initRect = NSMakeRect(0, 0, 320, 44);
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:initRect
                                                styleMask:(NSWindowStyleMaskBorderless |
                                                           NSWindowStyleMaskNonactivatingPanel)
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    panel.ignoresMouseEvents = YES;
    panel.level = NSStatusWindowLevel;
    panel.hidesOnDeactivate = NO;
    panel.opaque = NO;
    panel.backgroundColor = [NSColor clearColor];
    panel.hasShadow = YES;
    panel.releasedWhenClosed = NO;
    panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces |
                                NSWindowCollectionBehaviorTransient |
                                NSWindowCollectionBehaviorIgnoresCycle);

    NSVisualEffectView *vev = [[NSVisualEffectView alloc] initWithFrame:NSMakeRect(0, 0, 320, 44)];
    vev.material = NSVisualEffectMaterialHUDWindow;
    vev.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    vev.state = NSVisualEffectStateActive;
    vev.autoresizingMask = (NSViewWidthSizable | NSViewHeightSizable);

    NSTextField *lbl = [NSTextField labelWithString:@""];
    lbl.font = [NSFont systemFontOfSize:14.0 weight:NSFontWeightMedium];
    lbl.textColor = [NSColor labelColor];
    lbl.alignment = NSTextAlignmentCenter;
    lbl.lineBreakMode = NSLineBreakByTruncatingTail;
    [vev addSubview:lbl];

    panel.contentView = vev;
    _panel = panel;
    _effectView = vev;
    _label = lbl;
}

- (void)cancelHideTimer {
    if (_hideTimer) {
        dispatch_source_cancel(_hideTimer);
        _hideTimer = nil;
    }
}

- (void)dismissImmediately {
    _generation++;
    [self cancelHideTimer];
    if (_panel) {
        [_panel orderOut:nil];
    }
}

- (void)dealloc {
    [self cancelHideTimer];
}

- (NSScreen *)screenForCursor {
    NSPoint mouse = [NSEvent mouseLocation];
    for (NSScreen *scr in [NSScreen screens]) {
        if (NSPointInRect(mouse, scr.frame)) {
            return scr;
        }
    }
    return [NSScreen mainScreen] ?: [NSScreen screens].firstObject;
}

- (void)showMessage:(NSString *)message duration:(NSTimeInterval)seconds {
    if (!message || message.length == 0) return;
    [self ensurePanelCreated];
    [self cancelHideTimer];

    uint64_t gen = ++_generation;
    NSTimeInterval holdSec = (seconds > 0.2) ? seconds : 1.2;

    NSDictionary *attrs = @{ NSFontAttributeName: _label.font };
    NSSize textSize = [message sizeWithAttributes:attrs];
    CGFloat w = fmax(240.0, ceil(textSize.width) + 48.0);
    CGFloat h = 44.0;

    NSScreen *screen = [self screenForCursor];
    NSRect vis = screen ? screen.visibleFrame : NSMakeRect(0, 0, 1280, 800);
    if (w > vis.size.width - 40.0 && vis.size.width > 280.0) {
        w = vis.size.width - 40.0;
    }
    CGFloat x = floor(NSMidX(vis) - w / 2.0);
    CGFloat y = floor(vis.origin.y + 110.0);

    _effectView.frame = NSMakeRect(0, 0, w, h);
    _effectView.maskImage = [NSImage imageWithSize:NSMakeSize(w, h)
                                           flipped:NO
                                    drawingHandler:^BOOL(NSRect dstRect) {
        [[NSColor blackColor] setFill];
        [[NSBezierPath bezierPathWithRoundedRect:dstRect xRadius:(h / 2.0) yRadius:(h / 2.0)] fill];
        return YES;
    }];
    _label.stringValue = message;
    _label.frame = NSMakeRect(16.0, floor((h - 20.0) / 2.0), w - 32.0, 20.0);

    [_panel setFrame:NSMakeRect(x, y, w, h) display:YES];
    _panel.alphaValue = 1.0;
    [_panel orderFrontRegardless];

    __weak ShengPenHudController *weakSelf = self;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer,
                              dispatch_time(DISPATCH_TIME_NOW, (int64_t)(holdSec * (double)NSEC_PER_SEC)),
                              DISPATCH_TIME_FOREVER,
                              (uint64_t)(20 * NSEC_PER_MSEC));
    dispatch_source_set_event_handler(timer, ^{
        ShengPenHudController *strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf cancelHideTimer];
        if (strongSelf->_generation != gen) return;
        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
            ctx.duration = 0.22;
            [[strongSelf->_panel animator] setAlphaValue:0.0];
        } completionHandler:^{
            ShengPenHudController *inner = weakSelf;
            if (!inner || inner->_generation != gen) return;
            [inner->_panel orderOut:nil];
        }];
    });
    _hideTimer = timer;
    dispatch_resume(timer);
}

@end

// ============================================================================
// Live Kernel Feel Sysctl Readers & Safe Async Privileged Writer
// ============================================================================

static BOOL readKernelSysctlInt32(const char *key, int32_t *outVal) {
    ShengPenKernelSysctlId oidId = sheng_pen_sysctl_lookup(key, NULL, NULL);
    if (oidId == SHENG_SYSCTL_NONE) return NO;
    const char *canonical = sheng_pen_sysctl_canonical_name(oidId);
    if (!canonical) return NO;

    int32_t val = 0;
    size_t sz = sizeof(val);
    int rc = sysctlbyname(canonical, &val, &sz, NULL, 0);
    if (rc == 0 && sz == sizeof(int32_t)) {
        if (outVal) *outVal = val;
        return YES;
    }
    if (rc != 0 && errno == ENOMEM) {
        int64_t val64 = 0;
        size_t sz64 = sizeof(val64);
        if (sysctlbyname(canonical, &val64, &sz64, NULL, 0) == 0 &&
            sz64 == sizeof(int64_t) &&
            val64 >= INT32_MIN && val64 <= INT32_MAX) {
            if (outVal) *outVal = (int32_t)val64;
            return YES;
        }
    }
    return NO;
}

static BOOL runSysctlHelperTask(NSString *executablePath, NSArray<NSString *> *arguments) {
    if (!executablePath || executablePath.length == 0) return NO;
    @try {
        NSTask *task = [[NSTask alloc] init];
        task.executableURL = [NSURL fileURLWithPath:executablePath];
        task.arguments = arguments ?: @[];
        task.standardInput = [NSFileHandle fileHandleWithNullDevice];
        task.standardOutput = [NSFileHandle fileHandleWithNullDevice];
        task.standardError = [NSFileHandle fileHandleWithNullDevice];
        NSError *err = nil;
        if (![task launchAndReturnError:&err]) {
            return NO;
        }
        [task waitUntilExit];
        return (task.terminationStatus == 0);
    } @catch (NSException *ex) {
        (void)ex;
        return NO;
    }
}

// ============================================================================
// Native Chinese Settings Window (触控笔偏好设置)
// ============================================================================

@interface ShengFlippedView : NSView
@end

@implementation ShengFlippedView
- (BOOL)isFlipped { return YES; }
@end

@protocol ShengPenSettingsDelegate <NSObject>
- (void)settingsDidUpdateUserConfig:(const ShengPenUserConfig *)cfg;
- (void)settingsDidToggleShowPercent:(BOOL)enabled;
- (void)settingsDidToggleNotifications:(BOOL)enabled;
- (void)settingsDidToggleAutoStart:(BOOL)enabled;
@end

@interface ShengPenSettingsWindowController : NSObject <NSWindowDelegate, NSTextFieldDelegate>
@property (nonatomic, weak) id<ShengPenSettingsDelegate> delegate;
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) NSTextField *axStatusLabel;
@property (nonatomic, strong) NSButton *openAxBtn;
@property (nonatomic, strong) NSButton *recheckAxBtn;
@property (nonatomic, strong) NSButton *modeOffRadio;
@property (nonatomic, strong) NSButton *modeHoldRadio;
@property (nonatomic, strong) NSButton *modeSmartRadio;
@property (nonatomic, strong) NSButton *naturalScrollCheck;
@property (nonatomic, strong) NSButton *inertiaCheck;
@property (nonatomic, strong) NSSlider *sensitivitySlider;
@property (nonatomic, strong) NSTextField *sensitivityValueLabel;
@property (nonatomic, strong) NSSlider *thresholdSlider;
@property (nonatomic, strong) NSTextField *thresholdValueLabel;
@property (nonatomic, strong) NSTextField *bypassBundlesField;
@property (nonatomic, strong) NSPopUpButton *lowerKeyPopup;
@property (nonatomic, strong) NSPopUpButton *upperKeyPopup;
@property (nonatomic, strong) NSPopUpButton *focusKeyPopup;
@property (nonatomic, strong) NSButton *hoverMoveCheck;
@property (nonatomic, strong) NSButton *liftDropCheck;
@property (nonatomic, strong) NSSlider *tapSlopSlider;
@property (nonatomic, strong) NSTextField *tapSlopValueLabel;
@property (nonatomic, strong) NSPopUpButton *pmaxPopup;
@property (nonatomic, strong) NSTextField *kernelSysctlStatusLabel;
@property (nonatomic, strong) NSButton *showPercentCheck;
@property (nonatomic, strong) NSButton *notifyCheck;
@property (nonatomic, strong) NSButton *autoStartCheck;
@property (nonatomic, assign) ShengPenUserConfig config;
- (void)showWindowWithConfig:(const ShengPenUserConfig *)cfg;
- (void)syncFromConfig:(const ShengPenUserConfig *)cfg
           showPercent:(BOOL)showPercent
         notifications:(BOOL)notifications
             autoStart:(BOOL)autoStart
         engineRunning:(BOOL)engineRunning;
- (void)refreshKernelSysctlControls;
@end

static NSArray<NSString *> *buttonActionDisplayTitles(void) {
    return @[
        @"系统默认（PageDown / PageUp，透传不拦截）",
        @"右键菜单",
        @"中键点击",
        @"撤销（⌘Z）",
        @"重做（⇧⌘Z）",
        @"截图（⇧⌘4）",
        @"后退（⌘[）",
        @"前进（⌘]）",
        @"平滑向下滚动半屏",
        @"平滑向上滚动半屏",
        @"按住拖动即全局丝滑滚动",
        @"禁用（拦截误触）",
        @"向下滑动（流畅滚动）",
        @"向上滑动（流畅滚动）",
        @"短按切换平板/绘图模式 · 长按截图"
    ];
}

@implementation ShengPenSettingsWindowController {
    dispatch_queue_t _sysctlQueue;
    NSInteger        _sysctlWriteInFlight;
    BOOL             _isDraggingTapSlop;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        sheng_pen_config_init_default(&_config);
        _sysctlQueue = dispatch_queue_create("com.unixnu.sheng-pen-dock.sysctl",
                                             dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                                                     QOS_CLASS_USER_INITIATED, 0));
        [self buildWindow];
    }
    return self;
}

- (NSPopUpButton *)makeActionPopupWithFrame:(NSRect)frame {
    NSPopUpButton *popup = [[NSPopUpButton alloc] initWithFrame:frame pullsDown:NO];
    [popup addItemsWithTitles:buttonActionDisplayTitles()];
    popup.target = self;
    popup.action = @selector(buttonActionChanged:);
    return popup;
}

- (NSBox *)makeSectionBoxWithFrame:(NSRect)frame title:(NSString *)title {
    NSBox *box = [[NSBox alloc] initWithFrame:frame];
    box.title = title;
    box.titleFont = [NSFont boldSystemFontOfSize:13.0];
    box.boxType = NSBoxPrimary;
    ShengFlippedView *inner = [[ShengFlippedView alloc] initWithFrame:box.contentView.bounds];
    inner.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    box.contentView = inner;
    return box;
}

- (void)buildWindow {
    NSRect frame = NSMakeRect(0, 0, 560, 784);
    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:(NSWindowStyleMaskTitled |
                                                         NSWindowStyleMaskClosable |
                                                         NSWindowStyleMaskMiniaturizable)
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"触控笔偏好设置";
    self.window.releasedWhenClosed = NO;
    self.window.delegate = self;

    ShengFlippedView *root = [[ShengFlippedView alloc] initWithFrame:frame];
    self.window.contentView = root;

    // --- Top Accessibility Permission Banner ---
    NSBox *banner = [[NSBox alloc] initWithFrame:NSMakeRect(16, 12, 528, 48)];
    banner.boxType = NSBoxCustom;
    banner.cornerRadius = 8.0;
    banner.borderWidth = 1.0;
    banner.borderColor = [NSColor separatorColor];
    banner.fillColor = [NSColor controlBackgroundColor];
    ShengFlippedView *bannerInner = [[ShengFlippedView alloc] initWithFrame:NSMakeRect(0, 0, 528, 48)];
    banner.contentView = bannerInner;

    self.axStatusLabel = [NSTextField labelWithString:@"正在检测辅助功能权限…"];
    self.axStatusLabel.frame = NSMakeRect(12, 14, 304, 20);
    self.axStatusLabel.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium];
    self.axStatusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    [bannerInner addSubview:self.axStatusLabel];

    self.openAxBtn = [NSButton buttonWithTitle:@"打开系统设置授权" target:self action:@selector(openAccessibilitySettings:)];
    self.openAxBtn.frame = NSMakeRect(322, 9, 126, 28);
    self.openAxBtn.bezelStyle = NSBezelStyleRounded;
    [bannerInner addSubview:self.openAxBtn];

    self.recheckAxBtn = [NSButton buttonWithTitle:@"重新检测" target:self action:@selector(recheckAccessibility:)];
    self.recheckAxBtn.frame = NSMakeRect(452, 9, 66, 28);
    self.recheckAxBtn.bezelStyle = NSBezelStyleRounded;
    [bannerInner addSubview:self.recheckAxBtn];

    [root addSubview:banner];

    // --- Section ①: Smooth Stylus Scroll Mode ---
    NSBox *scrollBox = [self makeSectionBoxWithFrame:NSMakeRect(16, 68, 528, 262)
                                               title:@"① 全场景手写笔滑动模式"];
    NSView *sc = scrollBox.contentView;

    self.modeOffRadio = [NSButton radioButtonWithTitle:@"原生桌面模式（不干预任何落笔拖拽）"
                                                target:self
                                                action:@selector(scrollModeRadioChanged:)];
    self.modeOffRadio.tag = (NSInteger)SHENG_SCROLL_OFF;
    self.modeOffRadio.frame = NSMakeRect(14, 8, 480, 20);
    [sc addSubview:self.modeOffRadio];

    self.modeHoldRadio = [NSButton radioButtonWithTitle:@"按住侧键全局丝滑滚动（零误判：按住指定侧键移动即滚屏）"
                                                 target:self
                                                 action:@selector(scrollModeRadioChanged:)];
    self.modeHoldRadio.tag = (NSInteger)SHENG_SCROLL_HOLD_BUTTON;
    self.modeHoldRadio.frame = NSMakeRect(14, 30, 480, 20);
    [sc addSubview:self.modeHoldRadio];

    self.modeSmartRadio = [NSButton radioButtonWithTitle:@"智能全局触控滑动（类平板：自动识别控件并放行绘图软件）"
                                                  target:self
                                                  action:@selector(scrollModeRadioChanged:)];
    self.modeSmartRadio.tag = (NSInteger)SHENG_SCROLL_SMART_GLOBAL;
    self.modeSmartRadio.frame = NSMakeRect(14, 52, 480, 20);
    [sc addSubview:self.modeSmartRadio];

    self.naturalScrollCheck = [NSButton checkboxWithTitle:@"自然滚动方向（模拟手指 / 平板）"
                                                   target:self
                                                   action:@selector(scrollOptionChanged:)];
    self.naturalScrollCheck.frame = NSMakeRect(14, 80, 240, 20);
    [sc addSubview:self.naturalScrollCheck];

    self.inertiaCheck = [NSButton checkboxWithTitle:@"抬笔惯性滑动"
                                             target:self
                                             action:@selector(scrollOptionChanged:)];
    self.inertiaCheck.frame = NSMakeRect(270, 80, 200, 20);
    [sc addSubview:self.inertiaCheck];

    NSTextField *sensLbl = [NSTextField labelWithString:@"滚动灵敏度："];
    sensLbl.frame = NSMakeRect(14, 108, 96, 20);
    [sc addSubview:sensLbl];

    self.sensitivitySlider = [NSSlider sliderWithValue:1.2 minValue:0.5 maxValue:2.5
                                                target:self action:@selector(sliderChanged:)];
    self.sensitivitySlider.frame = NSMakeRect(114, 106, 326, 22);
    self.sensitivitySlider.continuous = YES;
    [sc addSubview:self.sensitivitySlider];

    self.sensitivityValueLabel = [NSTextField labelWithString:@"1.2×"];
    self.sensitivityValueLabel.frame = NSMakeRect(448, 108, 52, 20);
    self.sensitivityValueLabel.alignment = NSTextAlignmentRight;
    [sc addSubview:self.sensitivityValueLabel];

    NSTextField *threshLbl = [NSTextField labelWithString:@"轻点判定阈值："];
    threshLbl.frame = NSMakeRect(14, 136, 96, 20);
    [sc addSubview:threshLbl];

    self.thresholdSlider = [NSSlider sliderWithValue:SHENG_PEN_DRAG_THRESHOLD_DEFAULT minValue:4.0 maxValue:24.0
                                              target:self action:@selector(sliderChanged:)];
    self.thresholdSlider.frame = NSMakeRect(114, 134, 326, 22);
    self.thresholdSlider.continuous = YES;
    [sc addSubview:self.thresholdSlider];

    self.thresholdValueLabel = [NSTextField labelWithString:@"10 pt"];
    self.thresholdValueLabel.frame = NSMakeRect(448, 136, 52, 20);
    self.thresholdValueLabel.alignment = NSTextAlignmentRight;
    [sc addSubview:self.thresholdValueLabel];

    NSTextField *bypassLbl = [NSTextField labelWithString:@"绘图 / 笔记软件自动放行列表（Bundle ID，逗号分隔）："];
    bypassLbl.frame = NSMakeRect(14, 164, 360, 18);
    bypassLbl.font = [NSFont systemFontOfSize:12.0];
    bypassLbl.textColor = [NSColor secondaryLabelColor];
    [sc addSubview:bypassLbl];

    NSButton *resetBypassBtn = [NSButton buttonWithTitle:@"恢复默认列表"
                                                  target:self
                                                  action:@selector(resetBypassList:)];
    resetBypassBtn.frame = NSMakeRect(404, 159, 98, 24);
    resetBypassBtn.bezelStyle = NSBezelStyleRounded;
    resetBypassBtn.controlSize = NSControlSizeSmall;
    [sc addSubview:resetBypassBtn];

    self.bypassBundlesField = [[NSTextField alloc] initWithFrame:NSMakeRect(14, 188, 488, 42)];
    self.bypassBundlesField.font = [NSFont monospacedSystemFontOfSize:11.0 weight:NSFontWeightRegular];
    self.bypassBundlesField.usesSingleLineMode = NO;
    self.bypassBundlesField.lineBreakMode = NSLineBreakByCharWrapping;
    self.bypassBundlesField.delegate = self;
    [sc addSubview:self.bypassBundlesField];

    [root addSubview:scrollBox];

    // --- Section ②: 3-Button Custom Remapping ---
    NSBox *btnBox = [self makeSectionBoxWithFrame:NSMakeRect(16, 338, 528, 180)
                                            title:@"② 物理按键自定义映射（仅拦截焦点触控笔，不影响主键盘）"];
    NSView *bc = btnBox.contentView;

    NSTextField *lowLbl = [NSTextField labelWithString:@"下侧键（近笔尖）："];
    lowLbl.frame = NSMakeRect(14, 10, 136, 20);
    [bc addSubview:lowLbl];
    self.lowerKeyPopup = [self makeActionPopupWithFrame:NSMakeRect(154, 6, 348, 26)];
    [bc addSubview:self.lowerKeyPopup];

    NSTextField *upLbl = [NSTextField labelWithString:@"上侧键（中段）："];
    upLbl.frame = NSMakeRect(14, 44, 136, 20);
    [bc addSubview:upLbl];
    self.upperKeyPopup = [self makeActionPopupWithFrame:NSMakeRect(154, 40, 348, 26)];
    [bc addSubview:self.upperKeyPopup];

    NSTextField *focLbl = [NSTextField labelWithString:@"顶部焦点键："];
    focLbl.frame = NSMakeRect(14, 78, 136, 20);
    [bc addSubview:focLbl];
    self.focusKeyPopup = [self makeActionPopupWithFrame:NSMakeRect(154, 74, 348, 26)];
    [bc addSubview:self.focusKeyPopup];

    NSTextField *presetLbl = [NSTextField labelWithString:@"一键场景预设："];
    presetLbl.frame = NSMakeRect(14, 118, 100, 20);
    presetLbl.textColor = [NSColor secondaryLabelColor];
    [bc addSubview:presetLbl];

    NSButton *browsePresetBtn = [NSButton buttonWithTitle:@"平板浏览预设"
                                                   target:self
                                                   action:@selector(applyPresetAction:)];
    browsePresetBtn.tag = (NSInteger)SHENG_PRESET_TABLET_BROWSE;
    browsePresetBtn.frame = NSMakeRect(120, 113, 118, 28);
    [bc addSubview:browsePresetBtn];

    NSButton *creativePresetBtn = [NSButton buttonWithTitle:@"绘图创作预设"
                                                     target:self
                                                     action:@selector(applyPresetAction:)];
    creativePresetBtn.tag = (NSInteger)SHENG_PRESET_CREATIVE;
    creativePresetBtn.frame = NSMakeRect(248, 113, 118, 28);
    [bc addSubview:creativePresetBtn];

    NSButton *defaultPresetBtn = [NSButton buttonWithTitle:@"恢复原厂默认"
                                                    target:self
                                                    action:@selector(applyPresetAction:)];
    defaultPresetBtn.tag = (NSInteger)SHENG_PRESET_DEFAULT;
    defaultPresetBtn.frame = NSMakeRect(376, 113, 126, 28);
    [bc addSubview:defaultPresetBtn];

    [root addSubview:btnBox];

    // --- Section ③: Live Kernel Feel Hot-Toggles (kern.unixnu_pen_*) ---
    NSBox *kernBox = [self makeSectionBoxWithFrame:NSMakeRect(16, 526, 528, 148)
                                             title:@"③ 内核手感热切换（实时生效）"];
    NSView *kc = kernBox.contentView;

    self.hoverMoveCheck = [NSButton checkboxWithTitle:@"未触屏悬停时移动指针"
                                               target:self
                                               action:@selector(kernelHoverMoveChanged:)];
    self.hoverMoveCheck.frame = NSMakeRect(14, 8, 224, 20);
    [kc addSubview:self.hoverMoveCheck];

    self.liftDropCheck = [NSButton checkboxWithTitle:@"8ms 电容快抬笔（防抬笔拖尾）"
                                              target:self
                                              action:@selector(kernelLiftDropChanged:)];
    self.liftDropCheck.frame = NSMakeRect(250, 8, 256, 20);
    [kc addSubview:self.liftDropCheck];

    NSTextField *slopLbl = [NSTextField labelWithString:@"单点防抖容差："];
    slopLbl.frame = NSMakeRect(14, 38, 104, 20);
    [kc addSubview:slopLbl];

    self.tapSlopSlider = [NSSlider sliderWithValue:0.0
                                          minValue:(double)SHENG_PEN_SYSCTL_TAP_SLOP_MIN
                                          maxValue:(double)SHENG_PEN_SYSCTL_TAP_SLOP_MAX
                                            target:self
                                            action:@selector(kernelTapSlopChanged:)];
    self.tapSlopSlider.frame = NSMakeRect(122, 36, 318, 22);
    self.tapSlopSlider.continuous = YES;
    [kc addSubview:self.tapSlopSlider];

    self.tapSlopValueLabel = [NSTextField labelWithString:@"0.0 pt"];
    self.tapSlopValueLabel.frame = NSMakeRect(446, 38, 56, 20);
    self.tapSlopValueLabel.alignment = NSTextAlignmentRight;
    [kc addSubview:self.tapSlopValueLabel];

    NSTextField *pmaxLbl = [NSTextField labelWithString:@"压感灵敏度："];
    pmaxLbl.frame = NSMakeRect(14, 70, 104, 20);
    [kc addSubview:pmaxLbl];

    self.pmaxPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(122, 66, 230, 26) pullsDown:NO];
    [self.pmaxPopup addItemsWithTitles:@[
        @"轻柔（3000）",
        @"标准（4095）",
        @"硬朗（6000）"
    ]];
    self.pmaxPopup.target = self;
    self.pmaxPopup.action = @selector(kernelPmaxChanged:);
    [kc addSubview:self.pmaxPopup];

    self.kernelSysctlStatusLabel = [NSTextField labelWithString:@"实时读写 kern.unixnu_pen_*（首次无免密规则时需管理员授权）"];
    self.kernelSysctlStatusLabel.frame = NSMakeRect(14, 100, 488, 18);
    self.kernelSysctlStatusLabel.font = [NSFont systemFontOfSize:11.0];
    self.kernelSysctlStatusLabel.textColor = [NSColor secondaryLabelColor];
    self.kernelSysctlStatusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    [kc addSubview:self.kernelSysctlStatusLabel];

    [root addSubview:kernBox];

    // --- Section ④: Magnetic Dock & General ---
    NSBox *genBox = [self makeSectionBoxWithFrame:NSMakeRect(16, 682, 528, 90)
                                            title:@"④ 磁吸与常规"];
    NSView *gc = genBox.contentView;

    self.showPercentCheck = [NSButton checkboxWithTitle:@"状态栏显示电量百分比"
                                                 target:self
                                                 action:@selector(generalToggleChanged:)];
    self.showPercentCheck.frame = NSMakeRect(14, 10, 220, 20);
    [gc addSubview:self.showPercentCheck];

    self.notifyCheck = [NSButton checkboxWithTitle:@"磁吸与低电量提醒"
                                            target:self
                                            action:@selector(generalToggleChanged:)];
    self.notifyCheck.frame = NSMakeRect(260, 10, 220, 20);
    [gc addSubview:self.notifyCheck];

    self.autoStartCheck = [NSButton checkboxWithTitle:@"开机自动启动（LaunchAgent）"
                                               target:self
                                               action:@selector(generalToggleChanged:)];
    self.autoStartCheck.frame = NSMakeRect(14, 38, 280, 20);
    [gc addSubview:self.autoStartCheck];

    [root addSubview:genBox];
    [self refreshKernelSysctlControls];
    [self.window center];
}

- (void)showWindowWithConfig:(const ShengPenUserConfig *)cfg {
    if (cfg) {
        _config = *cfg;
        sheng_pen_config_sanitize(&_config);
    }
    [self refreshKernelSysctlControls];
    [NSApp activate];
    [self.window makeKeyAndOrderFront:nil];
    [self.window orderFrontRegardless];
}

- (void)syncFromConfig:(const ShengPenUserConfig *)cfg
           showPercent:(BOOL)showPercent
         notifications:(BOOL)notifications
             autoStart:(BOOL)autoStart
         engineRunning:(BOOL)engineRunning {
    if (cfg) {
        _config = *cfg;
        sheng_pen_config_sanitize(&_config);
    }

    BOOL trusted = AXIsProcessTrusted();
    BOOL needsTap = (sheng_pen_config_needs_event_tap(&_config) != 0);
    if (trusted) {
        if (engineRunning) {
            self.axStatusLabel.stringValue = @"✓ 已授权，按键映射与手写笔滑动引擎运行中";
            self.axStatusLabel.textColor = [NSColor systemGreenColor];
        } else if (!needsTap) {
            self.axStatusLabel.stringValue = @"✓ 已授权（当前为原厂默认模式，事件引擎零开销待机）";
            self.axStatusLabel.textColor = [NSColor systemGreenColor];
        } else {
            self.axStatusLabel.stringValue = @"✓ 已授权，正在启动事件引擎…";
            self.axStatusLabel.textColor = [NSColor systemGreenColor];
        }
        self.openAxBtn.hidden = YES;
    } else {
        self.axStatusLabel.stringValue = @"⚠ 按键自定义与全局滑动需要辅助功能权限";
        self.axStatusLabel.textColor = [NSColor systemOrangeColor];
        self.openAxBtn.hidden = NO;
    }

    self.modeOffRadio.state   = (_config.scrollMode == SHENG_SCROLL_OFF) ? NSControlStateValueOn : NSControlStateValueOff;
    self.modeHoldRadio.state  = (_config.scrollMode == SHENG_SCROLL_HOLD_BUTTON) ? NSControlStateValueOn : NSControlStateValueOff;
    self.modeSmartRadio.state = (_config.scrollMode == SHENG_SCROLL_SMART_GLOBAL) ? NSControlStateValueOn : NSControlStateValueOff;

    self.naturalScrollCheck.state = _config.naturalScroll ? NSControlStateValueOn : NSControlStateValueOff;
    self.inertiaCheck.state       = _config.inertiaEnabled ? NSControlStateValueOn : NSControlStateValueOff;

    self.sensitivitySlider.doubleValue = _config.scrollSensitivity;
    self.sensitivityValueLabel.stringValue = [NSString stringWithFormat:@"%.1f×", _config.scrollSensitivity];

    self.thresholdSlider.doubleValue = _config.dragThresholdPx;
    self.thresholdValueLabel.stringValue = [NSString stringWithFormat:@"%.0f pt", round(_config.dragThresholdPx)];

    // Do not clobber user's text while actively typing in the Bundle ID field.
    if (self.window.firstResponder != self.bypassBundlesField.currentEditor) {
        self.bypassBundlesField.stringValue = [NSString stringWithUTF8String:_config.bypassBundles];
    }

    [self.lowerKeyPopup selectItemAtIndex:(NSInteger)_config.lowerKeyAction];
    [self.upperKeyPopup selectItemAtIndex:(NSInteger)_config.upperKeyAction];
    [self.focusKeyPopup selectItemAtIndex:(NSInteger)_config.focusKeyAction];

    self.showPercentCheck.state = showPercent ? NSControlStateValueOn : NSControlStateValueOff;
    self.notifyCheck.state      = notifications ? NSControlStateValueOn : NSControlStateValueOff;
    self.autoStartCheck.state   = autoStart ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)commitConfigToDelegate {
    sheng_pen_copy_str(_config.bypassBundles, sizeof(_config.bypassBundles),
                       self.bypassBundlesField.stringValue.UTF8String);
    sheng_pen_config_sanitize(&_config);
    [self.delegate settingsDidUpdateUserConfig:&_config];
}

- (void)openAccessibilitySettings:(id)sender {
    (void)sender;
    // Prompt once on explicit user click so macOS registers ShengPenDock in the Accessibility list.
    NSDictionary *opts = @{ (__bridge id)kAXTrustedCheckOptionPrompt: @YES };
    (void)AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
    NSURL *url = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"];
    if (url) {
        [[NSWorkspace sharedWorkspace] openURL:url];
    }
}

- (void)recheckAccessibility:(id)sender {
    (void)sender;
    [self commitConfigToDelegate];
}

- (void)scrollModeRadioChanged:(NSButton *)sender {
    _config.scrollMode = sheng_pen_sanitize_scroll_mode((int)sender.tag);
    // If user switches to Hold-Button mode and no button is yet mapped to Hold Scroll,
    // transparently bind the lower side key to Hold Scroll so it works out of the box.
    if (_config.scrollMode == SHENG_SCROLL_HOLD_BUTTON &&
        !sheng_pen_config_has_hold_scroll_button(&_config)) {
        _config.lowerKeyAction = SHENG_BTN_HOLD_SCROLL;
    }
    [self commitConfigToDelegate];
}

- (void)scrollOptionChanged:(id)sender {
    (void)sender;
    _config.naturalScroll  = (self.naturalScrollCheck.state == NSControlStateValueOn) ? 1u : 0u;
    _config.inertiaEnabled = (self.inertiaCheck.state == NSControlStateValueOn) ? 1u : 0u;
    [self commitConfigToDelegate];
}

- (void)sliderChanged:(id)sender {
    (void)sender;
    _config.scrollSensitivity = round(self.sensitivitySlider.doubleValue * 10.0) / 10.0;
    _config.dragThresholdPx   = round(self.thresholdSlider.doubleValue);
    self.sensitivityValueLabel.stringValue = [NSString stringWithFormat:@"%.1f×", _config.scrollSensitivity];
    self.thresholdValueLabel.stringValue   = [NSString stringWithFormat:@"%.0f pt", _config.dragThresholdPx];
    [self commitConfigToDelegate];
}

- (void)resetBypassList:(id)sender {
    (void)sender;
    sheng_pen_copy_str(_config.bypassBundles, sizeof(_config.bypassBundles),
                       SHENG_PEN_DEFAULT_BYPASS_BUNDLES);
    self.bypassBundlesField.stringValue = [NSString stringWithUTF8String:_config.bypassBundles];
    [self commitConfigToDelegate];
}

- (void)buttonActionChanged:(id)sender {
    (void)sender;
    _config.lowerKeyAction = sheng_pen_sanitize_action((int)self.lowerKeyPopup.indexOfSelectedItem);
    _config.upperKeyAction = sheng_pen_sanitize_action((int)self.upperKeyPopup.indexOfSelectedItem);
    _config.focusKeyAction = sheng_pen_sanitize_action((int)self.focusKeyPopup.indexOfSelectedItem);
    [self commitConfigToDelegate];
}

- (void)refreshKernelSysctlControls {
    if (_sysctlWriteInFlight > 0) return;

    int missingCount = 0;
    int32_t val = 0;

    if (readKernelSysctlInt32("kern.unixnu_pen_hover_move", &val)) {
        self.hoverMoveCheck.enabled = YES;
        self.hoverMoveCheck.toolTip = @"kern.unixnu_pen_hover_move (0/1)";
        self.hoverMoveCheck.state = (val != 0) ? NSControlStateValueOn : NSControlStateValueOff;
    } else {
        self.hoverMoveCheck.enabled = NO;
        self.hoverMoveCheck.toolTip = @"当前内核未提供 kern.unixnu_pen_hover_move";
        missingCount++;
    }

    if (readKernelSysctlInt32("kern.unixnu_pen_lift_drop", &val)) {
        self.liftDropCheck.enabled = YES;
        self.liftDropCheck.toolTip = @"kern.unixnu_pen_lift_drop (0 / 55)";
        self.liftDropCheck.state = (val > 0) ? NSControlStateValueOn : NSControlStateValueOff;
    } else {
        self.liftDropCheck.enabled = NO;
        self.liftDropCheck.toolTip = @"当前内核未提供 kern.unixnu_pen_lift_drop";
        missingCount++;
    }

    if (readKernelSysctlInt32("kern.unixnu_pen_tap_slop", &val)) {
        self.tapSlopSlider.enabled = YES;
        self.tapSlopSlider.toolTip = @"kern.unixnu_pen_tap_slop (0..200)";
        if (!_isDraggingTapSlop) {
            int32_t clamped = sheng_pen_clamp_i32(val, SHENG_PEN_SYSCTL_TAP_SLOP_MIN, SHENG_PEN_SYSCTL_TAP_SLOP_MAX);
            self.tapSlopSlider.doubleValue = (double)clamped;
            self.tapSlopValueLabel.stringValue = [NSString stringWithFormat:@"%.1f pt", (double)clamped / 20.0];
        }
    } else {
        self.tapSlopSlider.enabled = NO;
        self.tapSlopSlider.toolTip = @"当前内核未提供 kern.unixnu_pen_tap_slop";
        self.tapSlopValueLabel.stringValue = @"--";
        missingCount++;
    }

    if (readKernelSysctlInt32("kern.unixnu_pen_pmax", &val)) {
        self.pmaxPopup.enabled = YES;
        self.pmaxPopup.toolTip = [NSString stringWithFormat:@"kern.unixnu_pen_pmax（当前 %d）", val];
        [self.pmaxPopup selectItemAtIndex:sheng_pen_sysctl_pmax_to_preset_index(val)];
    } else {
        self.pmaxPopup.enabled = NO;
        self.pmaxPopup.toolTip = @"当前内核未提供 kern.unixnu_pen_pmax";
        missingCount++;
    }

    if (missingCount == 4) {
        self.kernelSysctlStatusLabel.stringValue = @"当前内核未暴露 kern.unixnu_pen_* 热切换接口（已自动禁用）";
    } else if (missingCount > 0) {
        self.kernelSysctlStatusLabel.stringValue = @"部分 kern.unixnu_pen_* 参数在当前内核不可用（其余项可实时生效）";
    }
}

- (void)applyKernelSysctlKey:(NSString *)key value:(int32_t)value {
    char assignBuf[96];
    if (!key || !sheng_pen_sysctl_format_assignment(key.UTF8String, value, assignBuf, sizeof(assignBuf))) {
        [self refreshKernelSysctlControls];
        return;
    }

    NSString *assignStr = [NSString stringWithUTF8String:assignBuf];
    _sysctlWriteInFlight++;
    self.kernelSysctlStatusLabel.stringValue = [NSString stringWithFormat:@"正在实时写入 %@ …", assignStr];

    __weak ShengPenSettingsWindowController *weakSelf = self;
    dispatch_async(_sysctlQueue, ^{
        BOOL ok = runSysctlHelperTask(@"/usr/bin/sudo", @[@"-n", @"/usr/sbin/sysctl", @"-w", assignStr]);
        if (!ok) {
            NSString *appleScript = [NSString stringWithFormat:
                @"do shell script \"/usr/sbin/sysctl -w %@\" with administrator privileges",
                assignStr];
            ok = runSysctlHelperTask(@"/usr/bin/osascript", @[@"-e", appleScript]);
        }

        dispatch_async(dispatch_get_main_queue(), ^{
            ShengPenSettingsWindowController *strongSelf = weakSelf;
            if (!strongSelf) return;
            if (strongSelf->_sysctlWriteInFlight > 0) {
                strongSelf->_sysctlWriteInFlight--;
            }
            [strongSelf refreshKernelSysctlControls];
            if (strongSelf->_sysctlWriteInFlight == 0) {
                strongSelf.kernelSysctlStatusLabel.stringValue = ok
                    ? [NSString stringWithFormat:@"✓ 已实时生效：%@", assignStr]
                    : @"未应用更改（已取消管理员授权或内核拒绝）";
            }
        });
    });
}

- (void)kernelHoverMoveChanged:(NSButton *)sender {
    int32_t target = (sender.state == NSControlStateValueOn) ? 1 : 0;
    [self applyKernelSysctlKey:@"kern.unixnu_pen_hover_move" value:target];
}

- (void)kernelLiftDropChanged:(NSButton *)sender {
    int32_t target = (sender.state == NSControlStateValueOn) ? SHENG_PEN_SYSCTL_LIFT_DROP_ON : 0;
    [self applyKernelSysctlKey:@"kern.unixnu_pen_lift_drop" value:target];
}

- (void)kernelTapSlopChanged:(NSSlider *)sender {
    int32_t raw = sheng_pen_clamp_i32((int32_t)llround(sender.doubleValue),
                                      SHENG_PEN_SYSCTL_TAP_SLOP_MIN,
                                      SHENG_PEN_SYSCTL_TAP_SLOP_MAX);
    self.tapSlopValueLabel.stringValue = [NSString stringWithFormat:@"%.1f pt", (double)raw / 20.0];
    NSEvent *ev = [NSApp currentEvent];
    if (ev && (ev.type == NSEventTypeLeftMouseDragged || ev.type == NSEventTypeLeftMouseDown)) {
        _isDraggingTapSlop = YES;
        return;
    }
    _isDraggingTapSlop = NO;
    [self applyKernelSysctlKey:@"kern.unixnu_pen_tap_slop" value:raw];
}

- (void)kernelPmaxChanged:(NSPopUpButton *)sender {
    int32_t target = sheng_pen_sysctl_preset_index_to_pmax((int)sender.indexOfSelectedItem);
    [self applyKernelSysctlKey:@"kern.unixnu_pen_pmax" value:target];
}

- (void)applyPresetAction:(NSButton *)sender {
    sheng_pen_config_apply_preset(&_config, (ShengPenPreset)sender.tag);
    [self commitConfigToDelegate];
}

- (void)generalToggleChanged:(NSButton *)sender {
    BOOL on = (sender.state == NSControlStateValueOn);
    if (sender == self.showPercentCheck) {
        [self.delegate settingsDidToggleShowPercent:on];
    } else if (sender == self.notifyCheck) {
        [self.delegate settingsDidToggleNotifications:on];
    } else if (sender == self.autoStartCheck) {
        [self.delegate settingsDidToggleAutoStart:on];
    }
}

- (void)controlTextDidEndEditing:(NSNotification *)obj {
    (void)obj;
    [self commitConfigToDelegate];
}

- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    [self commitConfigToDelegate];
}

@end

// ============================================================================
// Native macOS Menu Bar App Delegate
// ============================================================================

@interface ShengPenMenuBarController : NSObject <NSApplicationDelegate, NSMenuDelegate, ShengPenBlePairDelegate, ShengPenSettingsDelegate, ShengPenEventEngineDelegate>
@property (nonatomic, strong) NSStatusItem *statusItem;
@property (nonatomic, strong) NSMenu *menu;
@property (nonatomic, strong) NSMenuItem *statusLineItem;
@property (nonatomic, strong) NSMenuItem *batteryDetailItem;
@property (nonatomic, strong) NSMenuItem *modeSummaryItem;
@property (nonatomic, strong) NSMenuItem *pairNowItem;
@property (nonatomic, strong) NSMenuItem *autoStartItem;
@property (nonatomic, strong) NSMenuItem *showPercentItem;
@property (nonatomic, strong) NSMenuItem *notifyToggleItem;
@property (nonatomic, strong) NSMenuItem *diagHallItem;
@property (nonatomic, strong) NSMenuItem *diagChargeItem;
@property (nonatomic, strong) NSMenuItem *diagBleItem;
@property (nonatomic, strong) NSMenuItem *diagKernelItem;
@property (nonatomic, strong) ShengPenBleManager *ble;
@property (nonatomic, strong) ShengPenEventEngine *eventEngine;
@property (nonatomic, strong) ShengPenHudController *hudController;
@property (nonatomic, strong) ShengPenSettingsWindowController *settingsController;
@property (nonatomic, strong) NSTimer *pollTimer;
@property (nonatomic, assign) uint32_t currentPollMs;
@property (nonatomic, assign) ShengPenDockStateMachine sm;
@property (nonatomic, assign) ShengPenUserConfig userConfig;
@property (nonatomic, assign) ShengPenDockSnapshot lastSnap;
@property (nonatomic, assign) ShengPenDockViewState lastView;
@property (nonatomic, assign) BOOL inRefresh;
@property (nonatomic, assign) BOOL refreshPending;
@property (nonatomic, strong) dispatch_source_t sigIntSrc;
@property (nonatomic, strong) dispatch_source_t sigTermSrc;
@end

@implementation ShengPenMenuBarController

- (void)installMinimalEditMainMenu {
    NSMenu *mainMenu = [[NSMenu alloc] initWithTitle:@""];
    NSMenuItem *appItem = [[NSMenuItem alloc] initWithTitle:@"ShengPenDock" action:nil keyEquivalent:@""];
    NSMenu *appSub = [[NSMenu alloc] initWithTitle:@"ShengPenDock"];
    NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:@"退出 ShengPenDock"
                                                      action:@selector(quitApp:)
                                               keyEquivalent:@"q"];
    quitItem.target = self;
    [appSub addItem:quitItem];
    appItem.submenu = appSub;
    [mainMenu addItem:appItem];

    NSMenuItem *editItem = [[NSMenuItem alloc] initWithTitle:@"编辑" action:nil keyEquivalent:@""];
    NSMenu *editSub = [[NSMenu alloc] initWithTitle:@"编辑"];
    [editSub addItemWithTitle:@"撤销" action:@selector(undo:) keyEquivalent:@"z"];
    [editSub addItemWithTitle:@"重做" action:@selector(redo:) keyEquivalent:@"Z"];
    [editSub addItem:[NSMenuItem separatorItem]];
    [editSub addItemWithTitle:@"剪切" action:@selector(cut:) keyEquivalent:@"x"];
    [editSub addItemWithTitle:@"拷贝" action:@selector(copy:) keyEquivalent:@"c"];
    [editSub addItemWithTitle:@"粘贴" action:@selector(paste:) keyEquivalent:@"v"];
    [editSub addItemWithTitle:@"全选" action:@selector(selectAll:) keyEquivalent:@"a"];
    editItem.submenu = editSub;
    [mainMenu addItem:editItem];

    [NSApp setMainMenu:mainMenu];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    [[NSUserDefaults standardUserDefaults] registerDefaults:@{
        kPrefShowBatteryPercent:  @YES,
        kPrefEnableNotifications: @YES,
        kPrefScrollMode:          @((NSInteger)SHENG_SCROLL_OFF),
        kPrefNaturalScroll:       @YES,
        kPrefInertiaEnabled:      @YES,
        kPrefScrollSensitivity:   @(SHENG_PEN_SENSITIVITY_DEFAULT),
        kPrefDragThresholdPx:     @(SHENG_PEN_DRAG_THRESHOLD_DEFAULT),
        kPrefLowerKeyAction:      @((NSInteger)SHENG_BTN_NATIVE),
        kPrefUpperKeyAction:      @((NSInteger)SHENG_BTN_NATIVE),
        kPrefFocusKeyAction:      @((NSInteger)SHENG_BTN_NATIVE),
        kPrefBypassBundles:       @SHENG_PEN_DEFAULT_BYPASS_BUNDLES
    }];

    loadUserConfigFromDefaults(&_userConfig);
    sheng_pen_dock_sm_init(&_sm);

    self.ble = [[ShengPenBleManager alloc] initWithVerbose:NO];
    self.ble.delegate = self;

    self.eventEngine = [[ShengPenEventEngine alloc] initWithConfig:&_userConfig];
    self.eventEngine.delegate = self;
    [self.eventEngine syncRunningState];

    self.hudController = [[ShengPenHudController alloc] init];

    [self installMinimalEditMainMenu];
    [self buildStatusBarAndMenu];
    requestNotificationPermissionIfBundled();

    [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:self
                                                           selector:@selector(handleSystemWake:)
                                                               name:NSWorkspaceDidWakeNotification
                                                             object:nil];

    __weak ShengPenMenuBarController *weakSelf = self;
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    self.sigIntSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGINT, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(self.sigIntSrc, ^{ [weakSelf quitApp:nil]; });
    dispatch_resume(self.sigIntSrc);

    self.sigTermSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(self.sigTermSrc, ^{ [weakSelf quitApp:nil]; });
    dispatch_resume(self.sigTermSrc);

    [self refreshNow];
}

- (void)applicationWillTerminate:(NSNotification *)notification {
    (void)notification;
    [self.pollTimer invalidate];
    self.pollTimer = nil;
    [self.hudController dismissImmediately];
    [self.eventEngine stop];
    [self.ble stopScan];
    releaseSingleInstanceLock();
}

- (void)handleSystemWake:(NSNotification *)note {
    (void)note;
    dispatch_async(dispatch_get_main_queue(), ^{
        [self.eventEngine syncRunningState];
        [self refreshNow];
    });
}

- (void)syncSettingsWindowUi {
    if (!self.settingsController) return;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [self.settingsController syncFromConfig:&_userConfig
                                showPercent:[ud boolForKey:kPrefShowBatteryPercent]
                              notifications:[ud boolForKey:kPrefEnableNotifications]
                                  autoStart:isLaunchAgentEnabled()
                              engineRunning:self.eventEngine.isRunning];
}

- (void)openPreferencesAction:(id)sender {
    (void)sender;
    if (!self.settingsController) {
        self.settingsController = [[ShengPenSettingsWindowController alloc] init];
        self.settingsController.delegate = self;
    }
    [self.eventEngine syncRunningState];
    [self syncSettingsWindowUi];
    [self.settingsController showWindowWithConfig:&_userConfig];
}

- (void)buildStatusBarAndMenu {
    self.statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    if (self.statusItem.button) {
        self.statusItem.button.imagePosition = NSImageLeft;
        self.statusItem.button.image = cachedStylusStatusIcon(SHENG_PEN_UI_DISCONNECTED);
        self.statusItem.button.toolTip = @"小米焦点触控笔（M80p）";
    }

    self.menu = [[NSMenu alloc] initWithTitle:@"ShengPenDock"];
    self.menu.delegate = self;
    self.menu.autoenablesItems = NO;

    // Header
    NSMenuItem *header = [[NSMenuItem alloc] initWithTitle:@"小米焦点触控笔（M80p）" action:nil keyEquivalent:@""];
    header.enabled = NO;
    header.attributedTitle = [[NSAttributedString alloc] initWithString:@"小米焦点触控笔（M80p）"
                                                             attributes:@{
        NSFontAttributeName: [NSFont boldSystemFontOfSize:13.0]
    }];
    [self.menu addItem:header];

    // Live status & battery detail
    self.statusLineItem = [[NSMenuItem alloc] initWithTitle:@"正在读取状态…" action:nil keyEquivalent:@""];
    self.statusLineItem.enabled = NO;
    [self.menu addItem:self.statusLineItem];

    self.batteryDetailItem = [[NSMenuItem alloc] initWithTitle:@"电量：读取中…" action:nil keyEquivalent:@""];
    self.batteryDetailItem.enabled = NO;
    [self.menu addItem:self.batteryDetailItem];

    self.modeSummaryItem = [[NSMenuItem alloc] initWithTitle:@"交互模式：原厂默认" action:nil keyEquivalent:@""];
    self.modeSummaryItem.enabled = NO;
    [self.menu addItem:self.modeSummaryItem];

    [self.menu addItem:[NSMenuItem separatorItem]];

    // Actions & toggles
    NSMenuItem *prefsItem = [[NSMenuItem alloc] initWithTitle:@"触控笔偏好设置…"
                                                       action:@selector(openPreferencesAction:)
                                                keyEquivalent:@","];
    prefsItem.target = self;
    [self.menu addItem:prefsItem];

    self.pairNowItem = [[NSMenuItem alloc] initWithTitle:@"立即配对 / 重新连接"
                                                  action:@selector(manualPairAction:)
                                           keyEquivalent:@""];
    self.pairNowItem.target = self;
    [self.menu addItem:self.pairNowItem];

    self.autoStartItem = [[NSMenuItem alloc] initWithTitle:@"开机自动启动"
                                                    action:@selector(toggleAutoStart:)
                                             keyEquivalent:@""];
    self.autoStartItem.target = self;
    [self.menu addItem:self.autoStartItem];

    self.showPercentItem = [[NSMenuItem alloc] initWithTitle:@"状态栏显示电量百分比"
                                                      action:@selector(toggleShowPercent:)
                                               keyEquivalent:@""];
    self.showPercentItem.target = self;
    [self.menu addItem:self.showPercentItem];

    self.notifyToggleItem = [[NSMenuItem alloc] initWithTitle:@"磁吸与低电量提醒"
                                                       action:@selector(toggleNotifications:)
                                                keyEquivalent:@""];
    self.notifyToggleItem.target = self;
    [self.menu addItem:self.notifyToggleItem];

    [self.menu addItem:[NSMenuItem separatorItem]];

    // Diagnostics submenu
    NSMenuItem *diagRoot = [[NSMenuItem alloc] initWithTitle:@"诊断信息" action:nil keyEquivalent:@""];
    NSMenu *diagSub = [[NSMenu alloc] initWithTitle:@"诊断信息"];
    diagSub.autoenablesItems = NO;

    self.diagHallItem   = [[NSMenuItem alloc] initWithTitle:@"磁吸霍尔：--" action:nil keyEquivalent:@""];
    self.diagChargeItem = [[NSMenuItem alloc] initWithTitle:@"无线充电：--" action:nil keyEquivalent:@""];
    self.diagBleItem    = [[NSMenuItem alloc] initWithTitle:@"蓝牙 HID：--" action:nil keyEquivalent:@""];
    self.diagKernelItem = [[NSMenuItem alloc] initWithTitle:@"内核驱动：--" action:nil keyEquivalent:@""];
    self.diagHallItem.enabled = NO;
    self.diagChargeItem.enabled = NO;
    self.diagBleItem.enabled = NO;
    self.diagKernelItem.enabled = NO;

    [diagSub addItem:self.diagHallItem];
    [diagSub addItem:self.diagChargeItem];
    [diagSub addItem:self.diagBleItem];
    [diagSub addItem:self.diagKernelItem];
    [diagSub addItem:[NSMenuItem separatorItem]];

    NSMenuItem *copyDiag = [[NSMenuItem alloc] initWithTitle:@"复制完整诊断报告"
                                                      action:@selector(copyDiagnosticsReport:)
                                               keyEquivalent:@""];
    copyDiag.target = self;
    [diagSub addItem:copyDiag];

    diagRoot.submenu = diagSub;
    [self.menu addItem:diagRoot];

    [self.menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:@"退出 ShengPenDock"
                                                      action:@selector(quitApp:)
                                               keyEquivalent:@"q"];
    quitItem.target = self;
    [self.menu addItem:quitItem];

    self.statusItem.menu = self.menu;
}

- (void)reschedulePollTimerIfNeeded:(uint32_t)intervalMs {
    if (intervalMs == self.currentPollMs && self.pollTimer != nil) return;
    [self.pollTimer invalidate];
    self.currentPollMs = intervalMs;
    NSTimeInterval sec = (double)intervalMs / 1000.0;
    __weak ShengPenMenuBarController *weakSelf = self;
    self.pollTimer = [NSTimer scheduledTimerWithTimeInterval:sec
                                                     repeats:YES
                                                       block:^(NSTimer *t) {
        (void)t;
        [weakSelf refreshNow];
    }];
    self.pollTimer.tolerance = 0.5;
    // Keep polling alive even while the NSMenu is open (NSEventTrackingRunLoopMode)
    [[NSRunLoop mainRunLoop] addTimer:self.pollTimer forMode:NSRunLoopCommonModes];
}

- (void)refreshNow {
    if (self.inRefresh) {
        self.refreshPending = YES;
        return;
    }
    self.inRefresh = YES;
    @autoreleasepool {
        ShengPenDockSnapshot snap = captureSnapshot(self.ble.isPoweredOn, self.ble.pairingActive);
        if (snap.bleConnected && self.ble.pairingActive) {
            [self.ble notifyHidAttached];
            snap.pairingInProgress = 0u;
        }

        ShengPenDockViewState view;
        uint32_t notifyMask = SHENG_PEN_NOTIFY_NONE;
        int triggerAutoPair = 0;
        sheng_pen_dock_step(&_sm, &snap, &view, &notifyMask, &triggerAutoPair);

        if (triggerAutoPair) {
            NSString *msb = nil, *lsb = nil;
            formatDockMacPair(&snap, &msb, &lsb);
            if (msb) {
                [self.ble startPairingWithPrimaryMac:msb altMac:lsb timeoutSec:25.0];
                if (self.ble.pairingActive) {
                    snap.pairingInProgress = 1u;
                    view.canManualPair = 0u;
                }
            }
        }

        self.lastSnap = snap;
        self.lastView = view;

        if (self.eventEngine.needsTap || self.eventEngine.isRunning) {
            [self.eventEngine syncRunningState];
        }
        [self.eventEngine syncKernelR2BaselineFromDiag:&snap.diag nowMs:snap.nowMs];

        [self dispatchNotificationsForMask:notifyMask view:&view];
        [self updateUiFromSnapshot:&snap view:&view];
        if (self.settingsController && self.settingsController.window.isVisible) {
            [self syncSettingsWindowUi];
        }
        [self reschedulePollTimerIfNeeded:view.pollIntervalMs];
    }
    self.inRefresh = NO;
    if (self.refreshPending) {
        self.refreshPending = NO;
        __weak ShengPenMenuBarController *weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            [weakSelf refreshNow];
        });
    }
}

- (void)dispatchNotificationsForMask:(uint32_t)mask view:(const ShengPenDockViewState *)view {
    if (mask == SHENG_PEN_NOTIFY_NONE) return;
    if (mask & SHENG_PEN_NOTIFY_CHARGING_STARTED) {
        NSString *body = (view->bestBattery >= 0)
            ? [NSString stringWithFormat:@"小米焦点触控笔已吸附充电，当前电量 %d%%。", view->bestBattery]
            : @"小米焦点触控笔已吸附至顶部磁吸槽并开始充电。";
        postLocalNotificationIfEnabled(@"sheng.pen.charging", @"触控笔开始充电", body);
    }
    if (mask & SHENG_PEN_NOTIFY_MISALIGNED) {
        postLocalNotificationIfEnabled(@"sheng.pen.misaligned",
                                       @"触控笔磁吸未对正",
                                       @"请将小米焦点触控笔平面居中贴合平板顶部磁吸槽。");
    }
    if (mask & SHENG_PEN_NOTIFY_LOW_BATTERY) {
        NSString *body = [NSString stringWithFormat:@"小米焦点触控笔电量仅剩 %d%%，请吸附至顶部磁吸槽充电。",
                          view->bestBattery];
        postLocalNotificationIfEnabled(@"sheng.pen.lowbatt", @"触控笔电量偏低", body);
    }
    if (mask & SHENG_PEN_NOTIFY_PAIRED_CONNECTED) {
        postLocalNotificationIfEnabled(@"sheng.pen.connected",
                                       @"触控笔已连接",
                                       @"小米焦点触控笔（M80p）蓝牙已连接，可直接使用压感与侧键。");
    }
}

- (void)updateUiFromSnapshot:(const ShengPenDockSnapshot *)s view:(const ShengPenDockViewState *)v {
    BOOL showPct = [[NSUserDefaults standardUserDefaults] boolForKey:kPrefShowBatteryPercent];

    if (self.statusItem.button) {
        self.statusItem.button.image = cachedStylusStatusIcon(v->status);
        if (showPct && v->bestBattery >= 0) {
            self.statusItem.button.title = [NSString stringWithFormat:@" %d%%", v->bestBattery];
        } else {
            self.statusItem.button.title = @"";
        }
    }

    // Status line
    NSString *statusText = nil;
    switch (v->status) {
        case SHENG_PEN_UI_MISALIGNED:
            statusText = @"⚠️ 磁吸未对正，请将笔平面居中贴合顶部磁吸槽";
            break;
        case SHENG_PEN_UI_CHARGING: {
            NSString *pct = (v->bestBattery >= 0) ? [NSString stringWithFormat:@" · 电量 %d%%", v->bestBattery] : @"";
            if (s->voutMv > 0u || s->ioutMa > 0u) {
                statusText = [NSString stringWithFormat:@"磁吸充电中%@（%.2fV / %umA）",
                              pct, (double)s->voutMv / 1000.0, s->ioutMa];
            } else {
                statusText = [NSString stringWithFormat:@"磁吸充电中%@", pct];
            }
            break;
        }
        case SHENG_PEN_UI_DOCKED_IDLE:
            statusText = (v->bestBattery >= 0)
                ? [NSString stringWithFormat:@"磁吸已吸附（待机）· 电量 %d%%", v->bestBattery]
                : @"磁吸已吸附（待机）";
            break;
        case SHENG_PEN_UI_CONNECTED:
            statusText = (v->bestBattery >= 0)
                ? [NSString stringWithFormat:@"蓝牙已连接 · 电量 %d%%", v->bestBattery]
                : @"蓝牙已连接（M80p）";
            break;
        case SHENG_PEN_UI_PAIRING:
            statusText = @"正在配对连接小米焦点触控笔…";
            break;
        case SHENG_PEN_UI_DISCONNECTED:
        default:
            statusText = @"未连接（将笔吸至顶部磁吸槽可充电与自动配对）";
            break;
    }
    self.statusLineItem.title = statusText;

    // Battery & power detail line
    NSString *srcName = @"暂不可用";
    if (v->batterySource == SHENG_PEN_BATT_SRC_DOCK) srcName = @"磁吸底座";
    else if (v->batterySource == SHENG_PEN_BATT_SRC_BLE) srcName = @"蓝牙 HID";
    else if (v->batterySource == SHENG_PEN_BATT_SRC_CACHED) srcName = @"最近缓存";

    if (v->bestBattery >= 0 && v->status == SHENG_PEN_UI_CHARGING && v->powerMw > 0u) {
        self.batteryDetailItem.title = [NSString stringWithFormat:@"电量来源：%@ %d%% · 充电功率 %u mW",
                                        srcName, v->bestBattery, v->powerMw];
    } else if (v->bestBattery >= 0) {
        self.batteryDetailItem.title = [NSString stringWithFormat:@"电量来源：%@ %d%%",
                                        srcName, v->bestBattery];
    } else {
        self.batteryDetailItem.title = @"电量：暂不可用";
    }

    // Active stylus mode summary
    if (_userConfig.scrollMode == SHENG_SCROLL_SMART_GLOBAL &&
        _userConfig.lowerKeyAction == SHENG_BTN_SCROLL_DOWN &&
        _userConfig.upperKeyAction == SHENG_BTN_SCROLL_UP) {
        self.modeSummaryItem.title = @"当前模式：平板浏览（下划/上划/智能滚动）";
    } else if (sheng_pen_config_is_drawing_mode(&_userConfig)) {
        self.modeSummaryItem.title = @"当前模式：绘图创作（撤销/重做/原生画布）";
    } else if (!sheng_pen_config_needs_event_tap(&_userConfig)) {
        self.modeSummaryItem.title = @"当前模式：原厂默认（零开销透传）";
    } else {
        self.modeSummaryItem.title = @"当前模式：自定义映射";
    }

    // Manual pair item
    if (s->pairingInProgress) {
        self.pairNowItem.title = @"正在连接…";
        self.pairNowItem.enabled = NO;
    } else if (!s->btPoweredOn) {
        self.pairNowItem.title = @"立即配对 / 重新连接（请先开启蓝牙）";
        self.pairNowItem.enabled = NO;
    } else {
        self.pairNowItem.title = @"立即配对 / 重新连接";
        self.pairNowItem.enabled = YES;
    }

    // Checkmarks
    self.autoStartItem.state    = isLaunchAgentEnabled() ? NSControlStateValueOn : NSControlStateValueOff;
    self.showPercentItem.state  = showPct ? NSControlStateValueOn : NSControlStateValueOff;
    self.notifyToggleItem.state = [[NSUserDefaults standardUserDefaults] boolForKey:kPrefEnableNotifications]
        ? NSControlStateValueOn : NSControlStateValueOff;

    // Diagnostics submenu
    if (s->dockFound) {
        self.diagHallItem.title = [NSString stringWithFormat:@"磁吸霍尔：Hall3=%u / Hall4=%u / PlaceErr=%u (seq=%u)",
                                   s->hall3, s->hall4, s->placeErr, s->sequence];
        NSString *socStr = (s->soc >= 0) ? [NSString stringWithFormat:@"%d%%", s->soc] : @"--";
        self.diagChargeItem.title = [NSString stringWithFormat:@"无线充电：Vout=%umV / Iout=%umA / TxState=%u / Dock SOC=%@",
                                     s->voutMv, s->ioutMa, s->txState, socStr];
    } else {
        self.diagHallItem.title = @"磁吸霍尔：未发布 ShengPenState（需启用 touch-pen）";
        self.diagChargeItem.title = @"无线充电：不可用";
    }

    NSString *msb = nil;
    formatDockMacPair(s, &msb, NULL);
    NSString *bleBattStr = (s->bleBattery >= 0) ? [NSString stringWithFormat:@"%d%%", s->bleBattery] : @"--";
    self.diagBleItem.title = [NSString stringWithFormat:@"蓝牙 HID：%@ · MAC %@ · 0022:%04X 电量 %@",
                              s->bleConnected ? @"已连接" : @"未连接",
                              msb ?: @"未知",
                              s->bleConnected ? s->blePid : kPenPidM80p,
                              bleBattStr];

    if (s->diag.present) {
        self.diagKernelItem.title = [NSString stringWithFormat:@"内核驱动：mode=%u · svc=%u · ble=%u/%u · r5=%u / r2=%u / pmax=%u",
                                     s->diag.mode, s->diag.svcActive, s->diag.bleSeen, s->diag.bleAttached,
                                     s->diag.r5Count, s->diag.r2Count, s->diag.pMax];
    } else {
        self.diagKernelItem.title = @"内核驱动：未检测到 [pen] 诊断行";
    }
}

// ============================================================================
// NSMenuDelegate & Menu Actions
// ============================================================================

- (void)menuWillOpen:(NSMenu *)menu {
    (void)menu;
    [self refreshNow];
}

- (void)manualPairAction:(id)sender {
    (void)sender;
    sheng_pen_dock_reset_backoff(&_sm);
    NSString *msb = nil, *lsb = nil;
    formatDockMacPair(&_lastSnap, &msb, &lsb);
    [self.ble startPairingWithPrimaryMac:msb altMac:lsb timeoutSec:30.0];
    [self refreshNow];
}

- (void)toggleAutoStart:(id)sender {
    (void)sender;
    BOOL target = !isLaunchAgentEnabled();
    setLaunchAgentEnabled(target);
    [self syncSettingsWindowUi];
    [self refreshNow];
}

- (void)toggleShowPercent:(id)sender {
    (void)sender;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setBool:![ud boolForKey:kPrefShowBatteryPercent] forKey:kPrefShowBatteryPercent];
    [self syncSettingsWindowUi];
    [self refreshNow];
}

- (void)toggleNotifications:(id)sender {
    (void)sender;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    BOOL nextVal = ![ud boolForKey:kPrefEnableNotifications];
    [ud setBool:nextVal forKey:kPrefEnableNotifications];
    if (nextVal) requestNotificationPermissionIfBundled();
    [self syncSettingsWindowUi];
    [self refreshNow];
}

// ============================================================================
// ShengPenSettingsDelegate (Bidirectional Sync with Menu Bar & Event Engine)
// ============================================================================

- (void)settingsDidUpdateUserConfig:(const ShengPenUserConfig *)cfg {
    if (!cfg) return;
    _userConfig = *cfg;
    sheng_pen_config_sanitize(&_userConfig);
    saveUserConfigToDefaults(&_userConfig);
    [self.eventEngine updateConfig:&_userConfig];
    [self syncSettingsWindowUi];
    [self updateUiFromSnapshot:&_lastSnap view:&_lastView];
}

- (void)eventEngineDidRequestModeToggle:(ShengPenEventEngine *)engine {
    (void)engine;
    int isTablet = sheng_pen_config_toggle_tablet_drawing(&_userConfig);
    saveUserConfigToDefaults(&_userConfig);
    [self.eventEngine updateConfig:&_userConfig];
    [self syncSettingsWindowUi];
    [self refreshNow];

    NSString *hudMsg = isTablet
        ? @"平板模式 · 下划/上划/智能滚动"
        : @"绘图模式 · 撤销/重做/原生画布";
    [self.hudController showMessage:hudMsg duration:1.2];
}

- (void)settingsDidToggleShowPercent:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:kPrefShowBatteryPercent];
    [self refreshNow];
    [self syncSettingsWindowUi];
}

- (void)settingsDidToggleNotifications:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:kPrefEnableNotifications];
    if (enabled) requestNotificationPermissionIfBundled();
    [self refreshNow];
    [self syncSettingsWindowUi];
}

- (void)settingsDidToggleAutoStart:(BOOL)enabled {
    setLaunchAgentEnabled(enabled);
    [self refreshNow];
    [self syncSettingsWindowUi];
}

- (void)copyDiagnosticsReport:(id)sender {
    (void)sender;
    [self refreshNow];
    const ShengPenDockSnapshot *s = &_lastSnap;
    const ShengPenDockViewState *v = &_lastView;
    NSString *msb = nil, *lsb = nil;
    formatDockMacPair(s, &msb, &lsb);

    NSMutableString *rep = [NSMutableString string];
    [rep appendString:@"=== ShengPenDock Diagnostic Report ===\n"];
    [rep appendFormat:@"Status: %d | DockPresent: %u | BestBattery: %d%% (src=%d) | Power: %u mW\n",
     (int)v->status, v->dockPresent, v->bestBattery, (int)v->batterySource, v->powerMw];
    [rep appendFormat:@"Bluetooth: poweredOn=%u pairing=%u autoPairFails=%u exhausted=%u\n",
     s->btPoweredOn, s->pairingInProgress, _sm.consecutiveFailures, _sm.autoPairExhausted];
    [rep appendFormat:@"Dock: found=%u seq=%u valid=0x%x hall3=%u hall4=%u soc=%d txState=%u placeErr=%u vout=%umV iout=%umA err=%u lastRes=%d\n",
     s->dockFound, s->sequence, s->validMask, s->hall3, s->hall4, s->soc, s->txState, s->placeErr,
     s->voutMv, s->ioutMa, s->errors, s->lastResult];
    [rep appendFormat:@"DockMAC: msb=%@ lsb=%@\n", msb ?: @"none", lsb ?: @"none"];
    [rep appendFormat:@"BLE HID: connected=%u vid=0x%04x pid=0x%04x batt=%d transport=\"%s\" product=\"%s\" serial=\"%s\"\n",
     s->bleConnected, s->bleVid, s->blePid, s->bleBattery, s->bleTransport, s->bleProduct, s->bleSerial];
    [rep appendFormat:@"EventEngine: axTrusted=%d needsTap=%d running=%d scrollMode=%d natural=%u inertia=%u sens=%.1f thresh=%.0f keys=(%d,%d,%d)\n",
     AXIsProcessTrusted() ? 1 : 0, self.eventEngine.needsTap ? 1 : 0, self.eventEngine.isRunning ? 1 : 0,
     (int)_userConfig.scrollMode, _userConfig.naturalScroll, _userConfig.inertiaEnabled,
     _userConfig.scrollSensitivity, _userConfig.dragThresholdPx,
     (int)_userConfig.lowerKeyAction, (int)_userConfig.upperKeyAction, (int)_userConfig.focusKeyAction];
    if (s->diag.present) {
        [rep appendFormat:@"Kernel [pen]: mode=%u init=%u model=%u cmd=%d svc=%u ev=%u f1d=%u dec=%u rng=%u tip=%u palm=%u ble=%u/%u r5=%u r2=%u key=0x%x p=%u pmax=%u dt=%ums\n",
         s->diag.mode, s->diag.initMode, s->diag.model, s->diag.cmdRc,
         s->diag.svcActive, s->diag.svcEvents, s->diag.frames1d, s->diag.decoded,
         s->diag.inRange, s->diag.tip, s->diag.palmDrops,
         s->diag.bleSeen, s->diag.bleAttached, s->diag.r5Count, s->diag.r2Count,
         s->diag.lastKey, s->diag.pressure, s->diag.pMax, s->diag.bleDtMs];
    } else {
        [rep appendString:@"Kernel [pen]: unavailable\n"];
    }

    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:rep forType:NSPasteboardTypeString];
}

- (void)quitApp:(id)sender {
    (void)sender;
    [NSApp terminate:nil];
}

// ============================================================================
// ShengPenBlePairDelegate
// ============================================================================

- (void)blePairingStateDidChange:(BOOL)btPoweredOn pairing:(BOOL)pairing {
    (void)btPoweredOn;
    (void)pairing;
    [self refreshNow];
}

- (void)blePairingDidFinish:(BOOL)succeeded message:(NSString *)message {
    (void)message;
    sheng_pen_dock_record_pair_result(&_sm, succeeded ? 1 : 0, monotonicNowMs());
    [self refreshNow];
}

@end

// ============================================================================
// Headless CLI Pairing / Daemon Runner (100% Backwards Compatible)
// ============================================================================

static volatile sig_atomic_t gCliStopRequested = 0;

static void handleCliSignal(int sig) {
    (void)sig;
    gCliStopRequested = 1;
    CFRunLoopStop(CFRunLoopGetMain());
}

@interface ShengPenCliRunner : NSObject <ShengPenBlePairDelegate>
@property (nonatomic, strong) ShengPenBleManager *ble;
@property (nonatomic, copy) NSString *explicitMac;
@property (nonatomic, assign) BOOL daemonMode;
@property (nonatomic, assign) NSTimeInterval deadline;
@property (nonatomic, assign) BOOL done;
@property (nonatomic, assign) int exitCode;
@property (nonatomic, assign) ShengPenDockStateMachine sm;
@property (nonatomic, strong) NSTimer *pollTimer;
@end

@implementation ShengPenCliRunner

- (instancetype)initWithMac:(NSString *)explicitMac daemon:(BOOL)daemon timeoutSec:(NSTimeInterval)timeoutSec {
    self = [super init];
    if (self) {
        _explicitMac = explicitMac;
        _daemonMode = daemon;
        _deadline = daemon ? 0.0 : ([NSDate timeIntervalSinceReferenceDate] + timeoutSec);
        sheng_pen_dock_sm_init(&_sm);
        _ble = [[ShengPenBleManager alloc] initWithVerbose:YES];
        _ble.delegate = self;
    }
    return self;
}

- (void)finishWithCode:(int)code {
    [self.ble stopScan];
    [self.pollTimer invalidate];
    self.pollTimer = nil;
    self.exitCode = code;
    self.done = YES;
    CFRunLoopStop(CFRunLoopGetMain());
}

- (void)pollTick:(NSTimer *)timer {
    (void)timer;
    if (self.done) return;
    @autoreleasepool {
        ShengPenDockSnapshot snap = captureSnapshot(self.ble.isPoweredOn, self.ble.pairingActive);
        if (snap.bleConnected) {
            [self.ble notifyHidAttached];
            if (!self.daemonMode) {
                printf("dock-pair: 0022:%04x IOHIDUserDevice attached (\"%s\")\n",
                       snap.blePid, snap.bleProduct);
                fflush(stdout);
                [self finishWithCode:0];
                return;
            }
            return;
        }

        if (!self.daemonMode && self.deadline > 0.0 && [NSDate timeIntervalSinceReferenceDate] >= self.deadline) {
            printf("dock-pair: timed out waiting for Focus Pen pairing/HID attachment\n");
            fflush(stdout);
            [self finishWithCode:1];
            return;
        }

        if (self.daemonMode) {
            ShengPenDockViewState view;
            uint32_t notify = 0u;
            int triggerAuto = 0;
            sheng_pen_dock_step(&_sm, &snap, &view, &notify, &triggerAuto);
            if (triggerAuto) {
                NSString *msb = nil, *lsb = nil;
                formatDockMacPair(&snap, &msb, &lsb);
                if (msb) {
                    [self.ble startPairingWithPrimaryMac:msb altMac:lsb timeoutSec:25.0];
                }
            }
        } else if (!self.ble.pairingActive && self.ble.isPoweredOn) {
            NSString *msb = self.explicitMac;
            NSString *lsb = nil;
            if (!msb) formatDockMacPair(&snap, &msb, &lsb);
            if (msb) {
                NSTimeInterval rem = self.deadline - [NSDate timeIntervalSinceReferenceDate];
                [self.ble startPairingWithPrimaryMac:msb altMac:lsb timeoutSec:(rem > 2.0 ? rem : 2.0)];
            }
        }
    }
}

- (void)blePairingStateDidChange:(BOOL)btPoweredOn pairing:(BOOL)pairing {
    (void)btPoweredOn;
    (void)pairing;
    [self pollTick:nil];
}

- (void)blePairingDidFinish:(BOOL)succeeded message:(NSString *)message {
    (void)message;
    sheng_pen_dock_record_pair_result(&_sm, succeeded ? 1 : 0, monotonicNowMs());
}

@end

// ============================================================================
// Entry Point
// ============================================================================

static void printUsage(void) {
    printf("Usage:\n"
           "  ShengPenDock                                     Launch native macOS Menu Bar app\n"
           "  sheng-pen-dock --status | --once                 Print dock, BLE HID, and kernel [pen] status\n"
           "  sheng-pen-dock --pair [--mac XX:XX:XX:XX:XX:XX] [--timeout N]\n"
           "  sheng-pen-dock --daemon                          Run headless auto-pair daemon\n"
           "  sheng-pen-dock --help                            Show this help\n");
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        BOOL modeStatus = NO;
        BOOL modePair   = NO;
        BOOL modeDaemon = NO;
        BOOL modeGui    = NO;
        NSString *explicitMac = nil;
        NSTimeInterval timeoutSec = 30.0;

        for (int i = 1; i < argc; ++i) {
            if (strncmp(argv[i], "-psn_", 5) == 0) {
                // Ignore macOS LaunchServices process serial number argument
                continue;
            } else if (strcmp(argv[i], "--status") == 0 || strcmp(argv[i], "--once") == 0) {
                modeStatus = YES;
            } else if (strcmp(argv[i], "--pair") == 0) {
                modePair = YES;
            } else if (strcmp(argv[i], "--daemon") == 0) {
                modeDaemon = YES;
            } else if (strcmp(argv[i], "--ui") == 0 || strcmp(argv[i], "--menubar") == 0) {
                modeGui = YES;
            } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
                explicitMac = normalizeMacString([NSString stringWithUTF8String:argv[++i]]);
                if (!explicitMac) {
                    fprintf(stderr, "ERROR: invalid --mac format (expected XX:XX:XX:XX:XX:XX)\n");
                    return 2;
                }
            } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
                double t = atof(argv[++i]);
                if (t >= 3.0 && t <= 600.0) timeoutSec = t;
            } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
                printUsage();
                return 0;
            } else {
                fprintf(stderr, "ERROR: unknown argument: %s\n", argv[i]);
                printUsage();
                return 2;
            }
        }

        // Default with no CLI flags: launch native macOS Menu Bar app.
        if (!modeStatus && !modePair && !modeDaemon && !modeGui) {
            modeGui = YES;
        }

        if (modeStatus && !modePair && !modeDaemon && !modeGui) {
            printStatus();
            return 0;
        }

        if (modeGui) {
            if (!acquireSingleInstanceLock()) {
                return 0;
            }
            NSApplication *app = [NSApplication sharedApplication];
            [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
            ShengPenMenuBarController *delegate = [[ShengPenMenuBarController alloc] init];
            app.delegate = delegate;
            [app run];
            releaseSingleInstanceLock();
            return 0;
        }

        if (modeDaemon && !acquireSingleInstanceLock()) {
            printf("dock-daemon: another ShengPenDock instance is already running; exiting\n");
            fflush(stdout);
            return 0;
        }

        signal(SIGINT, handleCliSignal);
        signal(SIGTERM, handleCliSignal);

        ShengPenCliRunner *runner = [[ShengPenCliRunner alloc] initWithMac:explicitMac
                                                                    daemon:modeDaemon
                                                                timeoutSec:timeoutSec];
        runner.pollTimer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                            target:runner
                                                          selector:@selector(pollTick:)
                                                          userInfo:nil
                                                           repeats:YES];
        [runner pollTick:runner.pollTimer];

        while (!runner.done && !gCliStopRequested) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
        }
        releaseSingleInstanceLock();
        return gCliStopRequested ? 0 : runner.exitCode;
    }
}
