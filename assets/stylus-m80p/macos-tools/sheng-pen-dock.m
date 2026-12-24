// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room macOS userland dock telemetry and BLE pairing helper for
// Xiaomi Focus Pen 1st-Gen (M80p, VID 0x0022 PID 0x4D80) on UniXNU-sheng.
//
// Usage:
//   sheng-pen-dock --status
//   sheng-pen-dock --pair [--mac XX:XX:XX:XX:XX:XX] [--timeout 30]
//   sheng-pen-dock --daemon

#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#import <IOBluetooth/IOBluetooth.h>
#import <IOKit/IOKitLib.h>
#import <objc/message.h>
#import <signal.h>
#import <stdio.h>
#import <string.h>

static const uint32_t kPenVidXiaomi = 0x0022u;
static const uint32_t kPenPidM80p   = 0x4d80u;
static const uint32_t kPenPidP81c   = 0x4d81u;

typedef struct {
    BOOL found;
    uint32_t validMask;
    uint32_t sequence;
    uint64_t sampleTimeMs;
    uint32_t errors;
    int32_t lastResult;
    uint32_t macLow;
    uint32_t macHigh;
    uint32_t hall3;
    uint32_t hall4;
    uint32_t soc;
    uint32_t txState;
    uint32_t placeError;
    uint32_t txIout;
    uint32_t txVout;
} DockSnapshot;

typedef struct {
    BOOL attached;
    uint32_t vid;
    uint32_t pid;
    char product[128];
    char transport[64];
} HidPenStatus;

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

static DockSnapshot readDockSnapshot(void) {
    DockSnapshot out;
    memset(&out, 0, sizeof(out));

    CFMutableDictionaryRef matching = IOServiceMatching("ShengBattery");
    if (!matching) return out;

    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) != KERN_SUCCESS) {
        return out;
    }

    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("ShengPenState"), kCFAllocatorDefault, 0);
        IOObjectRelease(svc);
        if (prop) {
            if (CFGetTypeID(prop) == CFDictionaryGetTypeID()) {
                NSDictionary *dict = (__bridge NSDictionary *)prop;
                out.found        = YES;
                out.validMask    = dictU32(dict, @"ValidMask");
                out.sequence     = dictU32(dict, @"Sequence");
                out.sampleTimeMs = dictU64(dict, @"SampleTimeMs");
                out.errors       = dictU32(dict, @"Errors");
                out.lastResult   = dictI32(dict, @"LastResult");
                out.macLow       = dictU32(dict, @"PenMacLow");
                out.macHigh      = dictU32(dict, @"PenMacHigh");
                out.hall3        = dictU32(dict, @"Hall3");
                out.hall4        = dictU32(dict, @"Hall4");
                out.soc          = dictU32(dict, @"Soc");
                out.txState      = dictU32(dict, @"TxState");
                out.placeError   = dictU32(dict, @"PlaceError");
                out.txIout       = dictU32(dict, @"TxIout");
                out.txVout       = dictU32(dict, @"TxVout");
            }
            CFRelease(prop);
            if (out.found) break;
        }
    }
    IOObjectRelease(iter);
    return out;
}

static HidPenStatus readHidPenStatus(void) {
    HidPenStatus out;
    memset(&out, 0, sizeof(out));

    CFMutableDictionaryRef matching = IOServiceMatching("IOHIDUserDevice");
    if (!matching) return out;

    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) != KERN_SUCCESS) {
        return out;
    }

    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        CFMutableDictionaryRef props = NULL;
        if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
            NSDictionary *dict = (__bridge NSDictionary *)props;
            uint32_t vid = dictU32(dict, @"VendorID");
            uint32_t pid = dictU32(dict, @"ProductID");
            if (vid == kPenVidXiaomi && (pid == kPenPidM80p || pid == kPenPidP81c)) {
                out.attached = YES;
                out.vid = vid;
                out.pid = pid;
                id prod = dict[@"Product"];
                if ([prod isKindOfClass:[NSString class]]) {
                    strlcpy(out.product, [(NSString *)prod UTF8String], sizeof(out.product));
                }
                id tr = dict[@"Transport"];
                if ([tr isKindOfClass:[NSString class]]) {
                    strlcpy(out.transport, [(NSString *)tr UTF8String], sizeof(out.transport));
                }
                CFRelease(props);
                IOObjectRelease(svc);
                break;
            }
            CFRelease(props);
        }
        IOObjectRelease(svc);
    }
    IOObjectRelease(iter);
    return out;
}

static NSString *normalizeMacString(NSString *raw) {
    if (!raw) return nil;
    NSString *trimmed = [[raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] uppercaseString];
    NSString *clean = [trimmed stringByReplacingOccurrencesOfString:@"-" withString:@":"];
    NSArray<NSString *> *parts = [clean componentsSeparatedByString:@":"];
    if (parts.count != 6) return nil;
    NSMutableArray<NSString *> *out = [NSMutableArray arrayWithCapacity:6];
    for (NSString *p in parts) {
        if (p.length == 0 || p.length > 2) return nil;
        unsigned v = 0;
        NSScanner *sc = [NSScanner scannerWithString:p];
        if (![sc scanHexInt:&v] || !sc.atEnd || v > 0xffu) return nil;
        [out addObject:[NSString stringWithFormat:@"%02X", v]];
    }
    return [out componentsJoinedByString:@":"];
}

// PMIC GLINK stores the 48-bit BT MAC in PenMacLow (bytes 0..3) and PenMacHigh (bytes 4..5).
// Provide canonical MSB-first (macHigh:macLow) and reversed (byte-swapped) strings so status
// output is explicit and matching handles either firmware byte order cleanly.
static NSString *formatDockMacMsb(uint32_t low, uint32_t high) {
    return [NSString stringWithFormat:@"%02X:%02X:%02X:%02X:%02X:%02X",
            (high >> 8) & 0xffu, high & 0xffu,
            (low >> 24) & 0xffu, (low >> 16) & 0xffu, (low >> 8) & 0xffu, low & 0xffu];
}

static NSString *formatDockMacLsb(uint32_t low, uint32_t high) {
    return [NSString stringWithFormat:@"%02X:%02X:%02X:%02X:%02X:%02X",
            low & 0xffu, (low >> 8) & 0xffu, (low >> 16) & 0xffu, (low >> 24) & 0xffu,
            high & 0xffu, (high >> 8) & 0xffu];
}

static BOOL dockHasValidMac(const DockSnapshot *s) {
    return s && s->found && ((s->validMask & 0x3u) == 0x3u) && (s->macLow != 0u || (s->macHigh & 0xffffu) != 0u);
}

static void printStatus(void) {
    DockSnapshot d = readDockSnapshot();
    HidPenStatus h = readHidPenStatus();

    if (!d.found) {
        printf("dock: unavailable (ShengPenState not published on ShengBattery; check touch-pen!=0)\n");
    } else {
        NSString *macMsb = dockHasValidMac(&d) ? formatDockMacMsb(d.macLow, d.macHigh) : @"none";
        NSString *macLsb = dockHasValidMac(&d) ? formatDockMacLsb(d.macLow, d.macHigh) : @"none";
        printf("dock: seq=%u valid=0x%x sampleMs=%llu err=%u lastRes=%d\n",
               d.sequence, d.validMask, (unsigned long long)d.sampleTimeMs, d.errors, d.lastResult);
        printf("dock: hall3=%u hall4=%u soc=%u txState=%u placeErr=%u iout=%u vout=%u\n",
               d.hall3, d.hall4, d.soc, d.txState, d.placeError, d.txIout, d.txVout);
        printf("dock: macRaw=0x%04x:%08x macMsb=%s macLsb=%s\n",
               d.macHigh & 0xffffu, d.macLow, macMsb.UTF8String, macLsb.UTF8String);
    }

    if (h.attached) {
        printf("hid: attached=1 vid=0x%04x pid=0x%04x transport=\"%s\" product=\"%s\"\n",
               h.vid, h.pid, h.transport, h.product);
    } else {
        printf("hid: attached=0 (no 0022:4D80/4D81 IOHIDUserDevice)\n");
    }
    fflush(stdout);
}

@interface ShengPenDockController : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate>
@property (nonatomic, strong) CBCentralManager *central;
@property (nonatomic, strong) CBPeripheral *activePeripheral;
@property (nonatomic, copy) NSString *targetMacPrimary;
@property (nonatomic, copy) NSString *targetMacAlt;
@property (nonatomic, assign) BOOL daemonMode;
@property (nonatomic, assign) BOOL scanning;
@property (nonatomic, assign) BOOL done;
@property (nonatomic, assign) int exitCode;
@property (nonatomic, assign) NSTimeInterval deadline;
@property (nonatomic, assign) NSTimeInterval lastPairAttempt;
@property (nonatomic, strong) NSTimer *pollTimer;
@end

@implementation ShengPenDockController

- (instancetype)initWithMac:(NSString *)explicitMac daemon:(BOOL)daemon timeoutSec:(NSTimeInterval)timeoutSec {
    self = [super init];
    if (self) {
        _daemonMode = daemon;
        _targetMacPrimary = explicitMac;
        _deadline = daemon ? 0.0 : ([NSDate timeIntervalSinceReferenceDate] + timeoutSec);
        _central = [[CBCentralManager alloc] initWithDelegate:self
                                                        queue:dispatch_get_main_queue()
                                                      options:@{CBCentralManagerOptionShowPowerAlertKey: @NO}];
        [self attachPairingAgentIfAvailable];
    }
    return self;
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
        printf("dock-pair: requesting native BLE pairing for %s\n",
               peripheral.identifier.UUIDString.UTF8String);
        fflush(stdout);
        void (*pairPeer)(id, SEL, id) = (void (*)(id, SEL, id))objc_msgSend;
        pairPeer(agent, pairSel, peripheral);
    }
}

// Runtime callback for CoreBluetooth pairing agent: accept ONLY Type-0 Just Works
// when the requesting peer matches our active target peripheral.
- (void)pairingAgent:(id)agent peerDidRequestPairing:(id)peer type:(NSInteger)type passkey:(NSNumber *)passkey {
    (void)passkey;
    BOOL match = (self.activePeripheral != nil && [peer isEqual:self.activePeripheral]);
    BOOL accept = (match && type == 0);
    printf("dock-pair: pairing request type=%ld match=%d -> %s\n",
           (long)type, match ? 1 : 0, accept ? "accept" : "reject");
    fflush(stdout);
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
    printf("dock-pair: pairing completed\n");
    fflush(stdout);
}

- (void)pairingAgent:(id)agent peerDidFailToCompletePairing:(id)peer error:(NSError *)error {
    (void)agent;
    (void)peer;
    printf("dock-pair: pairing failed: %s\n", error ? error.localizedDescription.UTF8String : "unknown");
    fflush(stdout);
}

- (void)startScanIfReady {
    if (self.central.state != CBManagerStatePoweredOn) return;
    if (!self.targetMacPrimary) return;
    if (self.scanning) return;
    self.scanning = YES;
    self.lastPairAttempt = [NSDate timeIntervalSinceReferenceDate];
    printf("dock-pair: scanning BLE for target MAC %s%s%s\n",
           self.targetMacPrimary.UTF8String,
           self.targetMacAlt ? " / " : "",
           self.targetMacAlt ? self.targetMacAlt.UTF8String : "");
    fflush(stdout);
    [self.central scanForPeripheralsWithServices:nil
                                         options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
}

- (void)stopScan {
    if (self.scanning) {
        [self.central stopScan];
        self.scanning = NO;
    }
}

- (void)finishWithCode:(int)code {
    [self stopScan];
    [self.pollTimer invalidate];
    self.pollTimer = nil;
    self.exitCode = code;
    self.done = YES;
    CFRunLoopStop(CFRunLoopGetMain());
}

- (void)pollTick:(NSTimer *)timer {
    (void)timer;
    HidPenStatus hid = readHidPenStatus();
    if (hid.attached) {
        if (!self.daemonMode) {
            printf("dock-pair: 0022:%04x IOHIDUserDevice attached (\"%s\")\n", hid.pid, hid.product);
            fflush(stdout);
            [self finishWithCode:0];
            return;
        }
        [self stopScan];
        return;
    }

    if (!self.daemonMode && self.deadline > 0.0 && [NSDate timeIntervalSinceReferenceDate] >= self.deadline) {
        printf("dock-pair: timed out waiting for Focus Pen pairing/HID attachment\n");
        fflush(stdout);
        [self finishWithCode:1];
        return;
    }

    if (!self.targetMacPrimary || self.daemonMode) {
        DockSnapshot d = readDockSnapshot();
        if (dockHasValidMac(&d)) {
            NSString *msb = formatDockMacMsb(d.macLow, d.macHigh);
            NSString *lsb = formatDockMacLsb(d.macLow, d.macHigh);
            if (!self.targetMacPrimary || ![self.targetMacPrimary isEqualToString:msb]) {
                self.targetMacPrimary = msb;
                self.targetMacAlt = lsb;
                printf("dock-pair: dock reported pen MAC msb=%s lsb=%s (hall3=%u hall4=%u soc=%u)\n",
                       msb.UTF8String, lsb.UTF8String, d.hall3, d.hall4, d.soc);
                fflush(stdout);
            }
            NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
            if (!self.scanning && (self.lastPairAttempt == 0.0 || now - self.lastPairAttempt >= 15.0)) {
                [self startScanIfReady];
            }
        }
    } else if (!self.scanning && self.central.state == CBManagerStatePoweredOn && !self.activePeripheral) {
        [self startScanIfReady];
    }
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)central {
    printf("dock-pair: CoreBluetooth state=%ld\n", (long)central.state);
    fflush(stdout);
    if (central.state == CBManagerStatePoweredOn) {
        [self startScanIfReady];
    }
}

- (void)centralManager:(CBCentralManager *)central
 didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)advertisementData
                  RSSI:(NSNumber *)RSSI {
    (void)central;
    if (self.activePeripheral) return;

    NSString *addr = [self addressForPeripheral:peripheral];
    NSString *name = peripheral.name ?: advertisementData[CBAdvertisementDataLocalNameKey];
    BOOL macMatched = [self matchesTargetMac:addr];
    BOOL nameLooksFocusPen = (name &&
        ([name rangeOfString:@"Focus Pen" options:NSCaseInsensitiveSearch].location != NSNotFound ||
         [name rangeOfString:@"Xiaomi" options:NSCaseInsensitiveSearch].location != NSNotFound));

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

    printf("dock-pair: matched peripheral uuid=%s addr=%s name=\"%s\" rssi=%d\n",
           peripheral.identifier.UUIDString.UTF8String,
           addr ? addr.UTF8String : "n/a",
           name ? name.UTF8String : "",
           RSSI ? RSSI.intValue : 0);
    fflush(stdout);

    [self stopScan];
    self.activePeripheral = peripheral;
    peripheral.delegate = self;
    [self.central connectPeripheral:peripheral options:nil];
    [self requestPairIfSupported:peripheral];
}

- (void)centralManager:(CBCentralManager *)central didConnectPeripheral:(CBPeripheral *)peripheral {
    (void)central;
    printf("dock-pair: connected to %s; discovering HID service 0x1812\n",
           peripheral.identifier.UUIDString.UTF8String);
    fflush(stdout);
    [peripheral discoverServices:@[[CBUUID UUIDWithString:@"1812"]]];
}

- (void)centralManager:(CBCentralManager *)central didFailToConnectPeripheral:(CBPeripheral *)peripheral error:(NSError *)error {
    (void)central;
    (void)peripheral;
    printf("dock-pair: connect failed: %s\n", error ? error.localizedDescription.UTF8String : "unknown");
    fflush(stdout);
    self.activePeripheral = nil;
}

- (void)centralManager:(CBCentralManager *)central didDisconnectPeripheral:(CBPeripheral *)peripheral error:(NSError *)error {
    (void)central;
    (void)peripheral;
    printf("dock-pair: disconnected: %s\n", error ? error.localizedDescription.UTF8String : "clean");
    fflush(stdout);
    self.activePeripheral = nil;
}

- (void)peripheral:(CBPeripheral *)peripheral didDiscoverServices:(NSError *)error {
    if (error) {
        printf("dock-pair: service discovery error: %s\n", error.localizedDescription.UTF8String);
        fflush(stdout);
        return;
    }
    for (CBService *svc in peripheral.services) {
        [peripheral discoverCharacteristics:nil forService:svc];
    }
}

- (void)peripheral:(CBPeripheral *)peripheral didDiscoverCharacteristicsForService:(CBService *)service error:(NSError *)error {
    (void)peripheral;
    if (error) return;
    printf("dock-pair: discovered %lu characteristics on service %s\n",
           (unsigned long)service.characteristics.count, service.UUID.UUIDString.UTF8String);
    fflush(stdout);
}

@end

static volatile sig_atomic_t gStopRequested = 0;

static void handleSignal(int sig) {
    (void)sig;
    gStopRequested = 1;
    CFRunLoopStop(CFRunLoopGetMain());
}

static void printUsage(void) {
    printf("Usage:\n"
           "  sheng-pen-dock --status\n"
           "  sheng-pen-dock --pair [--mac XX:XX:XX:XX:XX:XX] [--timeout N]\n"
           "  sheng-pen-dock --daemon\n");
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        BOOL modeStatus = NO;
        BOOL modePair   = NO;
        BOOL modeDaemon = NO;
        NSString *explicitMac = nil;
        NSTimeInterval timeoutSec = 30.0;

        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--status") == 0) {
                modeStatus = YES;
            } else if (strcmp(argv[i], "--pair") == 0) {
                modePair = YES;
            } else if (strcmp(argv[i], "--daemon") == 0) {
                modeDaemon = YES;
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

        if (!modeStatus && !modePair && !modeDaemon) modeStatus = YES;

        if (modeStatus && !modePair && !modeDaemon) {
            printStatus();
            return 0;
        }

        signal(SIGINT, handleSignal);
        signal(SIGTERM, handleSignal);

        ShengPenDockController *ctrl = [[ShengPenDockController alloc] initWithMac:explicitMac
                                                                            daemon:modeDaemon
                                                                        timeoutSec:timeoutSec];
        ctrl.pollTimer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                          target:ctrl
                                                        selector:@selector(pollTick:)
                                                        userInfo:nil
                                                         repeats:YES];
        [ctrl pollTick:ctrl.pollTimer];

        while (!ctrl.done && !gStopRequested) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
        }
        return gStopRequested ? 0 : ctrl.exitCode;
    }
}
