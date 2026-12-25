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
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <UserNotifications/UserNotifications.h>
#import <errno.h>
#import <fcntl.h>
#import <objc/message.h>
#import <signal.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/file.h>
#import <sys/stat.h>
#import <sys/sysctl.h>
#import <unistd.h>

#import "ShengPenDockCore.h"

static const uint32_t kPenVidXiaomi = 0x0022u;
static const uint32_t kPenPidM80p   = 0x4d80u;
static const uint32_t kPenPidP81c   = 0x4d81u;

static NSString *const kPrefShowBatteryPercent  = @"ShowBatteryPercent";
static NSString *const kPrefEnableNotifications = @"EnableNotifications";
static NSString *const kLaunchAgentLabel        = @"com.unixnu.sheng-pen-dock";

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

static void populateBleHidTelemetry(ShengPenDockSnapshot *snap) {
    CFMutableDictionaryRef matching = IOServiceMatching("IOHIDUserDevice");
    if (!matching) return;

    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) != KERN_SUCCESS) {
        return;
    }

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
// Native macOS Menu Bar App Delegate
// ============================================================================

@interface ShengPenMenuBarController : NSObject <NSApplicationDelegate, NSMenuDelegate, ShengPenBlePairDelegate>
@property (nonatomic, strong) NSStatusItem *statusItem;
@property (nonatomic, strong) NSMenu *menu;
@property (nonatomic, strong) NSMenuItem *statusLineItem;
@property (nonatomic, strong) NSMenuItem *batteryDetailItem;
@property (nonatomic, strong) NSMenuItem *pairNowItem;
@property (nonatomic, strong) NSMenuItem *autoStartItem;
@property (nonatomic, strong) NSMenuItem *showPercentItem;
@property (nonatomic, strong) NSMenuItem *notifyToggleItem;
@property (nonatomic, strong) NSMenuItem *diagHallItem;
@property (nonatomic, strong) NSMenuItem *diagChargeItem;
@property (nonatomic, strong) NSMenuItem *diagBleItem;
@property (nonatomic, strong) NSMenuItem *diagKernelItem;
@property (nonatomic, strong) ShengPenBleManager *ble;
@property (nonatomic, strong) NSTimer *pollTimer;
@property (nonatomic, assign) uint32_t currentPollMs;
@property (nonatomic, assign) ShengPenDockStateMachine sm;
@property (nonatomic, assign) ShengPenDockSnapshot lastSnap;
@property (nonatomic, assign) ShengPenDockViewState lastView;
@property (nonatomic, assign) BOOL inRefresh;
@property (nonatomic, assign) BOOL refreshPending;
@property (nonatomic, strong) dispatch_source_t sigIntSrc;
@property (nonatomic, strong) dispatch_source_t sigTermSrc;
@end

@implementation ShengPenMenuBarController

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    [[NSUserDefaults standardUserDefaults] registerDefaults:@{
        kPrefShowBatteryPercent: @YES,
        kPrefEnableNotifications: @YES
    }];

    sheng_pen_dock_sm_init(&_sm);
    self.ble = [[ShengPenBleManager alloc] initWithVerbose:NO];
    self.ble.delegate = self;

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
    [self.ble stopScan];
    releaseSingleInstanceLock();
}

- (void)handleSystemWake:(NSNotification *)note {
    (void)note;
    dispatch_async(dispatch_get_main_queue(), ^{
        [self refreshNow];
    });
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

    [self.menu addItem:[NSMenuItem separatorItem]];

    // Actions & toggles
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

        [self dispatchNotificationsForMask:notifyMask view:&view];
        [self updateUiFromSnapshot:&snap view:&view];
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
    [self refreshNow];
}

- (void)toggleShowPercent:(id)sender {
    (void)sender;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setBool:![ud boolForKey:kPrefShowBatteryPercent] forKey:kPrefShowBatteryPercent];
    [self refreshNow];
}

- (void)toggleNotifications:(id)sender {
    (void)sender;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    BOOL nextVal = ![ud boolForKey:kPrefEnableNotifications];
    [ud setBool:nextVal forKey:kPrefEnableNotifications];
    if (nextVal) requestNotificationPermissionIfBundled();
    [self refreshNow];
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
