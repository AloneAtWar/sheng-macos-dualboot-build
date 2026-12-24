// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room macOS AppKit NSEvent tablet/pointer probe for verifying Xiaomi
// Focus Pen 1st-Gen (M80p) click/drag, pressure (0..1), tilt, and button
// delivery across touch-pen=1 / 2 / 3 modes.
//
// Usage:
//   pen-event-probe [--seconds 30]

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <math.h>
#import <signal.h>
#import <stdio.h>
#import <string.h>

typedef struct {
    uint64_t total;
    uint64_t mouseDown;
    uint64_t mouseDragged;
    uint64_t mouseUp;
    uint64_t mouseMoved;
    uint64_t rightClick;
    uint64_t tabletPoint;
    uint64_t tabletProximity;
    uint64_t nonzeroPressure;
    uint64_t nonzeroTilt;
    float maxPressure;
    double minTiltX, maxTiltX;
    double minTiltY, maxTiltY;
} ProbeStats;

static ProbeStats gStats;
static uint64_t gStartMs;

static uint64_t nowMs(void) {
    return (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000.0);
}

static const char *eventTypeName(NSEventType t) {
    switch (t) {
        case NSEventTypeLeftMouseDown:     return "LDown";
        case NSEventTypeLeftMouseUp:       return "LUp";
        case NSEventTypeLeftMouseDragged:  return "LDrag";
        case NSEventTypeRightMouseDown:    return "RDown";
        case NSEventTypeRightMouseUp:      return "RUp";
        case NSEventTypeRightMouseDragged: return "RDrag";
        case NSEventTypeOtherMouseDown:    return "ODown";
        case NSEventTypeOtherMouseUp:      return "OUp";
        case NSEventTypeOtherMouseDragged: return "ODrag";
        case NSEventTypeMouseMoved:        return "Move";
        case NSEventTypeTabletPoint:       return "TabPt";
        case NSEventTypeTabletProximity:   return "TabProx";
        default:                           return "Other";
    }
}

static const char *subtypeName(NSEventSubtype st) {
    switch (st) {
        case NSEventSubtypeMouseEvent:     return "mouse";
        case NSEventSubtypeTabletPoint:    return "tabPt";
        case NSEventSubtypeTabletProximity:return "tabProx";
        default:                           return "other";
    }
}

@interface PenProbeView : NSView
@property (nonatomic, copy) NSString *hudText;
@property (nonatomic, assign) NSPoint lastPt;
@property (nonatomic, assign) BOOL hasLastPt;
@end

@implementation PenProbeView

- (BOOL)acceptsFirstResponder { return YES; }

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [[NSColor colorWithCalibratedRed:0.08 green:0.09 blue:0.11 alpha:1.0] setFill];
    NSRectFill(self.bounds);

    [[NSColor colorWithCalibratedWhite:0.25 alpha:1.0] setStroke];
    NSBezierPath *grid = [NSBezierPath bezierPath];
    for (CGFloat x = 0; x <= self.bounds.size.width; x += 100.0) {
        [grid moveToPoint:NSMakePoint(x, 0)];
        [grid lineToPoint:NSMakePoint(x, self.bounds.size.height)];
    }
    for (CGFloat y = 0; y <= self.bounds.size.height; y += 100.0) {
        [grid moveToPoint:NSMakePoint(0, y)];
        [grid lineToPoint:NSMakePoint(self.bounds.size.width, y)];
    }
    [grid stroke];

    if (self.hasLastPt) {
        [[NSColor systemCyanColor] setFill];
        NSRect dot = NSMakeRect(self.lastPt.x - 5.0, self.lastPt.y - 5.0, 10.0, 10.0);
        [[NSBezierPath bezierPathWithOvalInRect:dot] fill];
    }

    NSString *text = self.hudText ?: @"Sheng Focus Pen Event Probe — hover, tap, draw, tilt here";
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont monospacedSystemFontOfSize:14 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor whiteColor]
    };
    [text drawAtPoint:NSMakePoint(16.0, self.bounds.size.height - 34.0) withAttributes:attrs];
}

@end

@interface PenProbeAppDelegate : NSObject <NSApplicationDelegate>
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) PenProbeView *probeView;
@property (nonatomic, strong) id monitor;
@property (nonatomic, assign) double durationSec;
@property (nonatomic, strong) dispatch_source_t sigIntSrc;
@property (nonatomic, strong) dispatch_source_t sigTermSrc;
@end

@implementation PenProbeAppDelegate

- (void)recordEvent:(NSEvent *)ev {
    NSEventType type = ev.type;
    BOOL isProx = (type == NSEventTypeTabletProximity);
    BOOL isTabPt = (type == NSEventTypeTabletPoint);
    BOOL isPointer = (type == NSEventTypeLeftMouseDown || type == NSEventTypeLeftMouseUp ||
                      type == NSEventTypeLeftMouseDragged || type == NSEventTypeRightMouseDown ||
                      type == NSEventTypeRightMouseUp || type == NSEventTypeRightMouseDragged ||
                      type == NSEventTypeOtherMouseDown || type == NSEventTypeOtherMouseUp ||
                      type == NSEventTypeOtherMouseDragged || type == NSEventTypeMouseMoved);
    if (!isProx && !isTabPt && !isPointer) return;

    gStats.total++;
    if (type == NSEventTypeLeftMouseDown) gStats.mouseDown++;
    else if (type == NSEventTypeLeftMouseDragged) gStats.mouseDragged++;
    else if (type == NSEventTypeLeftMouseUp) gStats.mouseUp++;
    else if (type == NSEventTypeMouseMoved) gStats.mouseMoved++;
    else if (type == NSEventTypeRightMouseDown) gStats.rightClick++;
    else if (isTabPt) gStats.tabletPoint++;
    else if (isProx) gStats.tabletProximity++;

    NSPoint loc = ev.locationInWindow;
    float pressure = isProx ? 0.0f : ev.pressure;
    NSPoint tilt = isProx ? NSZeroPoint : ev.tilt;
    NSInteger btn = isPointer ? ev.buttonNumber : -1;
    NSEventSubtype st = isPointer ? ev.subtype : (isTabPt ? NSEventSubtypeTabletPoint : NSEventSubtypeTabletProximity);
    NSUInteger devType = (isProx || st == NSEventSubtypeTabletProximity) ? (NSUInteger)ev.pointingDeviceType : 0u;
    BOOL entering = (isProx || st == NSEventSubtypeTabletProximity) ? ev.isEnteringProximity : NO;

    if (!isProx) {
        if (pressure > 0.0f) {
            gStats.nonzeroPressure++;
            if (pressure > gStats.maxPressure) gStats.maxPressure = pressure;
        }
        if (fabs(tilt.x) > 0.001 || fabs(tilt.y) > 0.001) {
            gStats.nonzeroTilt++;
            if (tilt.x < gStats.minTiltX) gStats.minTiltX = tilt.x;
            if (tilt.x > gStats.maxTiltX) gStats.maxTiltX = tilt.x;
            if (tilt.y < gStats.minTiltY) gStats.minTiltY = tilt.y;
            if (tilt.y > gStats.maxTiltY) gStats.maxTiltY = tilt.y;
        }
    }

    uint64_t dt = nowMs() - gStartMs;
    printf("ev t=%llums type=%s sub=%s xy=(%.1f,%.1f) p=%.4f tilt=(%.3f,%.3f) btn=%ld dev=%lu prox=%d\n",
           (unsigned long long)dt, eventTypeName(type), subtypeName(st),
           loc.x, loc.y, pressure, tilt.x, tilt.y, (long)btn, (unsigned long)devType, entering ? 1 : 0);
    fflush(stdout);

    if (self.probeView) {
        self.probeView.lastPt = loc;
        self.probeView.hasLastPt = YES;
        self.probeView.hudText = [NSString stringWithFormat:@"%s (%s) xy=(%.0f,%.0f) p=%.3f tilt=(%.2f,%.2f) total=%llu",
                                  eventTypeName(type), subtypeName(st), loc.x, loc.y,
                                  pressure, tilt.x, tilt.y, (unsigned long long)gStats.total];
        [self.probeView setNeedsDisplay:YES];
    }
}

- (void)finishAndExit {
    if (self.monitor) {
        [NSEvent removeMonitor:self.monitor];
        self.monitor = nil;
    }
    printf("summary: total=%llu LDown=%llu LDrag=%llu LUp=%llu Move=%llu RDown=%llu TabPt=%llu TabProx=%llu "
           "pNonZero=%llu pMax=%.4f tiltNonZero=%llu tiltX=[%.3f..%.3f] tiltY=[%.3f..%.3f]\n",
           (unsigned long long)gStats.total, (unsigned long long)gStats.mouseDown,
           (unsigned long long)gStats.mouseDragged, (unsigned long long)gStats.mouseUp,
           (unsigned long long)gStats.mouseMoved, (unsigned long long)gStats.rightClick,
           (unsigned long long)gStats.tabletPoint, (unsigned long long)gStats.tabletProximity,
           (unsigned long long)gStats.nonzeroPressure, gStats.maxPressure,
           (unsigned long long)gStats.nonzeroTilt,
           gStats.minTiltX, gStats.maxTiltX, gStats.minTiltY, gStats.maxTiltY);
    fflush(stdout);
    [NSApp terminate:nil];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSRect frame = NSMakeRect(120, 120, 1000, 680);
    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:(NSWindowStyleMaskTitled |
                                                         NSWindowStyleMaskClosable |
                                                         NSWindowStyleMaskResizable)
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"Sheng Focus Pen Event Probe";
    self.window.acceptsMouseMovedEvents = YES;

    self.probeView = [[PenProbeView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    self.window.contentView = self.probeView;
    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activate];

    NSEventMask mask = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged |
                       NSEventMaskRightMouseDown | NSEventMaskRightMouseUp | NSEventMaskRightMouseDragged |
                       NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp | NSEventMaskOtherMouseDragged |
                       NSEventMaskMouseMoved | NSEventMaskTabletPoint | NSEventMaskTabletProximity;
    __weak PenProbeAppDelegate *weakSelf = self;
    self.monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask handler:^NSEvent *(NSEvent *ev) {
        [weakSelf recordEvent:ev];
        return ev;
    }];

    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    self.sigIntSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGINT, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(self.sigIntSrc, ^{ [weakSelf finishAndExit]; });
    dispatch_resume(self.sigIntSrc);

    self.sigTermSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(self.sigTermSrc, ^{ [weakSelf finishAndExit]; });
    dispatch_resume(self.sigTermSrc);

    printf("pen-event-probe: listening for %.1fs (Ctrl-C to stop early)\n", self.durationSec);
    fflush(stdout);

    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(self.durationSec * (double)NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        [weakSelf finishAndExit];
    });
}

@end

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        double seconds = 30.0;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
                double s = atof(argv[++i]);
                if (s >= 1.0 && s <= 600.0) seconds = s;
            } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
                printf("Usage: pen-event-probe [--seconds N]\n");
                return 0;
            }
        }
        memset(&gStats, 0, sizeof(gStats));
        gStartMs = nowMs();

        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        PenProbeAppDelegate *delegate = [[PenProbeAppDelegate alloc] init];
        delegate.durationSec = seconds;
        app.delegate = delegate;
        [app run];
        return 0;
    }
}
