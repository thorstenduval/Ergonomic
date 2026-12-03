/* Ergonomic.app: Cocoa front-end. A window showing the Audrey -- screen,
 * the five front buttons, the round button and the knob -- with mouse =
 * stylus, the Mac keyboard = the Audrey's infrared keyboard. The emulator
 * runs on its own thread, paced to real time. */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <pthread.h>
#include "emu.h"
#include "log.h"
#include "png.h"
#include "usb.h"

#define SCREEN_W 640
#define SCREEN_H 480
/* Design space of the device artwork (points; scaled to the window). */
#define DW 1010.0
#define DH 760.0
static const NSRect kScreenRect = {{222, 150}, {574, 430}};

static emu_t g_emu;
extern volatile int g_busy_pct;
static volatile int g_quit;
static uint32_t g_px[1024 * 768];
static NSString *g_state_path, *g_firmware_path;

typedef struct { double x, y, r; const char *name; } btn_t;
/* Front panel, as in the photo: three round buttons and two small ones to the
 * right of the screen, one round button and the knob below it. */
static const btn_t kButtons[] = {
    {885, 190, 24, "Datebook"}, {885, 266, 24, "Browser"}, {885, 345, 24, "Address Book"},
    {885, 447, 13, "Actions Palette"}, {885, 498, 13, "On/Off"},
    {304, 650, 31, "Mail"}, {519, 656, 46, "Channel Selector"},
};
#define NBTN (int)(sizeof kButtons / sizeof kButtons[0])

/* macOS virtual key code -> PC set-1 scancode (+0x100 for E0-prefixed keys). */
static int scan_for_keycode(unsigned short kc) {
    switch (kc) {
    case 0: return 0x1e; case 1: return 0x1f; case 2: return 0x20; case 3: return 0x21; case 4: return 0x23;
    case 5: return 0x22; case 6: return 0x2c; case 7: return 0x2d; case 8: return 0x2e; case 9: return 0x2f;
    case 11: return 0x30; case 12: return 0x10; case 13: return 0x11; case 14: return 0x12; case 15: return 0x13;
    case 16: return 0x15; case 17: return 0x14; case 18: return 0x02; case 19: return 0x03; case 20: return 0x04;
    case 21: return 0x05; case 22: return 0x07; case 23: return 0x06; case 24: return 0x0d; case 25: return 0x0a;
    case 26: return 0x08; case 27: return 0x0c; case 28: return 0x09; case 29: return 0x0b; case 30: return 0x1b;
    case 31: return 0x18; case 32: return 0x16; case 33: return 0x1a; case 34: return 0x17; case 35: return 0x19;
    case 36: case 76: return 0x1c; case 37: return 0x26; case 38: return 0x24; case 39: return 0x28; case 40: return 0x25;
    case 41: return 0x27; case 42: return 0x2b; case 43: return 0x33; case 44: return 0x35; case 45: return 0x31;
    case 46: return 0x32; case 47: return 0x34; case 48: return 0x0f; case 49: return 0x39; case 50: return 0x29;
    case 51: return 0x0e; case 53: return 0x01;
    case 123: return 0x14b; case 124: return 0x14d; case 125: return 0x150; case 126: return 0x148;
    case 117: return 0x153; /* forward delete -> E0 53 */
    default: return -1;
    }
}

@interface DeviceView : NSView
@end

@implementation DeviceView {
    CGColorSpaceRef _cs;
    CALayer *_screen;
    BOOL _pressed[8];
    int _penDown;
    NSEventModifierFlags _mods;
}
- (instancetype)initWithFrame:(NSRect)f {
    self = [super initWithFrame:f];
    _cs = CGColorSpaceCreateDeviceRGB();
    self.wantsLayer = YES;
    _screen = [CALayer layer];
    _screen.magnificationFilter = kCAFilterLinear;
    _screen.minificationFilter = kCAFilterLinear;
    _screen.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
    [self.layer addSublayer:_screen];
    [self updateScreenFrame];
    return self;
}
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
- (BOOL)isOpaque { return YES; }

- (double)scale { return fmin(self.bounds.size.width / DW, self.bounds.size.height / DH); }
- (NSPoint)origin { double s = [self scale]; return NSMakePoint((self.bounds.size.width - DW * s) / 2, (self.bounds.size.height - DH * s) / 2); }
/* design (top-left origin) -> view (bottom-left origin) */
- (NSRect)viewRect:(NSRect)d {
    double s = [self scale]; NSPoint o = [self origin];
    return NSMakeRect(o.x + d.origin.x * s, o.y + (DH - d.origin.y - d.size.height) * s, d.size.width * s, d.size.height * s);
}
- (NSPoint)designPoint:(NSPoint)p {
    double s = [self scale]; NSPoint o = [self origin];
    return NSMakePoint((p.x - o.x) / s, DH - (p.y - o.y) / s);
}
- (void)updateScreenFrame {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _screen.frame = [self viewRect:kScreenRect];
    [CATransaction commit];
}
- (void)setFrameSize:(NSSize)s { [super setFrameSize:s]; [self updateScreenFrame]; }
- (void)resizeSubviewsWithOldSize:(NSSize)o { [super resizeSubviewsWithOldSize:o]; [self updateScreenFrame]; }

- (void)refresh {
    static int last_busy = -1;
    if (abs(g_busy_pct - last_busy) >= 8) { last_busy = g_busy_pct; [self setNeedsDisplayInRect:[self viewRect:NSMakeRect(100, 625, 140, 50)]]; }
    int w = 0, h = 0;
    if (video_frame(&g_emu, g_px, &w, &h) != 0) return;
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, g_px, (size_t)w * h * 4, NULL);
    CGImageRef img = CGImageCreate(w, h, 8, 32, (size_t)w * 4, _cs, kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,
                                   dp, NULL, false, kCGRenderingIntentDefault);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _screen.contents = (__bridge id)img;
    [CATransaction commit];
    CGImageRelease(img);
    CGDataProviderRelease(dp);
}

static void fill_round(NSRect r, double rad, NSColor *c) { [c setFill]; [[NSBezierPath bezierPathWithRoundedRect:r xRadius:rad yRadius:rad] fill]; }

- (void)drawRect:(NSRect)dirty {
    double s = [self scale]; NSPoint o = [self origin];
    [[NSColor colorWithCalibratedWhite:0.11 alpha:1] setFill];
    NSRectFill(self.bounds);
    NSAffineTransform *t = [NSAffineTransform transform];
    [t translateXBy:o.x yBy:o.y + DH * s];
    [t scaleXBy:s yBy:-s];
    [NSGraphicsContext saveGraphicsState];
    [t concat];
    /* antenna */
    fill_round(NSMakeRect(492, 20, 14, 90), 6, [NSColor colorWithCalibratedRed:0.82 green:0.84 blue:0.86 alpha:1]);
    /* body */
    NSRect body = NSMakeRect(40, 90, 930, 640);
    NSGradient *g = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithCalibratedRed:0.95 green:0.95 blue:0.92 alpha:1]
                                                  endingColor:[NSColor colorWithCalibratedRed:0.85 green:0.85 blue:0.81 alpha:1]];
    NSBezierPath *bp = [NSBezierPath bezierPathWithRoundedRect:body xRadius:90 yRadius:90];
    [g drawInBezierPath:bp angle:90];
    [[NSColor colorWithCalibratedRed:0.7 green:0.66 blue:0.45 alpha:1] setStroke];
    bp.lineWidth = 3; [bp stroke];
    /* screen frame */
    fill_round(NSInsetRect(kScreenRect, -16, -14), 10, [NSColor colorWithCalibratedRed:0.78 green:0.76 blue:0.62 alpha:1]);
    fill_round(NSInsetRect(kScreenRect, -6, -6), 4, [NSColor colorWithCalibratedWhite:0.08 alpha:1]);
    /* logo */
    NSDictionary *logo = @{NSFontAttributeName: [NSFont fontWithName:@"HelveticaNeue-Light" size:34] ?: [NSFont systemFontOfSize:34],
                           NSForegroundColorAttributeName: [NSColor colorWithCalibratedRed:0.72 green:0.68 blue:0.5 alpha:1]};
    NSDictionary *com = @{NSFontAttributeName: [NSFont boldSystemFontOfSize:24], NSForegroundColorAttributeName: [NSColor colorWithCalibratedRed:0.78 green:0.74 blue:0.55 alpha:1]};
    [NSGraphicsContext saveGraphicsState];
    NSAffineTransform *flip = [NSAffineTransform transform]; [flip translateXBy:470 yBy:128]; [flip scaleXBy:1 yBy:-1]; [flip concat];
    [@"ergo" drawAtPoint:NSMakePoint(0, 0) withAttributes:logo];
    [NSGraphicsContext restoreGraphicsState];
    [NSGraphicsContext saveGraphicsState];
    flip = [NSAffineTransform transform]; [flip translateXBy:790 yBy:690]; [flip scaleXBy:1 yBy:-1]; [flip concat];
    [@"3com" drawAtPoint:NSMakePoint(0, 0) withAttributes:com];
    [NSGraphicsContext restoreGraphicsState];
    /* activity light: glows amber while the Audrey is working, dim when idle */
    {
        double b = g_busy_pct / 100.0;
        NSRect led = NSMakeRect(118, 640, 22, 22);
        [[NSColor colorWithCalibratedWhite:0.25 alpha:1] setFill];
        [[NSBezierPath bezierPathWithOvalInRect:NSInsetRect(led, -3, -3)] fill];
        [[NSColor colorWithCalibratedRed:0.25 + 0.75 * b green:0.2 + 0.55 * b blue:0.05 alpha:1] setFill];
        [[NSBezierPath bezierPathWithOvalInRect:led] fill];
        NSDictionary *cap = @{NSFontAttributeName: [NSFont systemFontOfSize:13], NSForegroundColorAttributeName: [NSColor colorWithCalibratedRed:0.6 green:0.56 blue:0.4 alpha:1]};
        [NSGraphicsContext saveGraphicsState];
        NSAffineTransform *fl = [NSAffineTransform transform]; [fl translateXBy:148 yBy:664]; [fl scaleXBy:1 yBy:-1]; [fl concat];
        [@"working" drawAtPoint:NSMakePoint(0, 0) withAttributes:cap];
        [NSGraphicsContext restoreGraphicsState];
    }
    /* buttons */
    for (int i = 0; i < NBTN; i++) {
        const btn_t *b = &kButtons[i];
        NSRect r = NSMakeRect(b->x - b->r, b->y - b->r, 2 * b->r, 2 * b->r);
        BOOL p = _pressed[i];
        NSGradient *ring = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithCalibratedWhite:p ? 0.25 : 0.55 alpha:1]
                                                         endingColor:[NSColor colorWithCalibratedWhite:p ? 0.5 : 0.18 alpha:1]];
        [ring drawInBezierPath:[NSBezierPath bezierPathWithOvalInRect:r] angle:90];
        NSRect in = NSInsetRect(r, b->r * 0.28, b->r * 0.28);
        NSGradient *cap = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithCalibratedWhite:p ? 0.6 : 0.97 alpha:1]
                                                        endingColor:[NSColor colorWithCalibratedWhite:p ? 0.85 : 0.55 alpha:1]];
        [cap drawInBezierPath:[NSBezierPath bezierPathWithOvalInRect:in] angle:p ? 270 : 90];
    }
    [NSGraphicsContext restoreGraphicsState];
}

- (int)buttonAt:(NSPoint)d {
    for (int i = 0; i < NBTN; i++) {
        double dx = d.x - kButtons[i].x, dy = d.y - kButtons[i].y;
        if (dx * dx + dy * dy <= (kButtons[i].r + 4) * (kButtons[i].r + 4)) return i;
    }
    return -1;
}
- (void)setButton:(int)i down:(BOOL)down {
    if (i < 0 || _pressed[i] == down) return;
    _pressed[i] = down;
    input_front(&g_emu, i, down);
    [self setNeedsDisplayInRect:self.bounds];
}
static int g_mouse_button = -1;
- (void)mouseDown:(NSEvent *)e {
    [self.window makeFirstResponder:self];
    NSPoint d = [self designPoint:[self convertPoint:e.locationInWindow fromView:nil]];
    int b = [self buttonAt:d];
    if (b >= 0) { g_mouse_button = b; [self setButton:b down:YES]; return; }
    [self pointerAt:d down:1];
}
- (void)mouseDragged:(NSEvent *)e {
    if (g_mouse_button >= 0) return;
    [self pointerAt:[self designPoint:[self convertPoint:e.locationInWindow fromView:nil]] down:1];
}
- (void)mouseUp:(NSEvent *)e {
    if (g_mouse_button >= 0) { [self setButton:g_mouse_button down:NO]; g_mouse_button = -1; return; }
    [self pointerAt:[self designPoint:[self convertPoint:e.locationInWindow fromView:nil]] down:0];
}
- (void)pointerAt:(NSPoint)d down:(int)down {
    int x = (int)((d.x - kScreenRect.origin.x) * SCREEN_W / kScreenRect.size.width);
    int y = (int)((d.y - kScreenRect.origin.y) * SCREEN_H / kScreenRect.size.height);
    if (down && (x < 0 || y < 0 || x >= SCREEN_W || y >= SCREEN_H)) return;   /* ignore presses outside the glass */
    x = x < 0 ? 0 : x >= SCREEN_W ? SCREEN_W - 1 : x;
    y = y < 0 ? 0 : y >= SCREEN_H ? SCREEN_H - 1 : y;
    input_pointer(&g_emu, x, y, down);
}
/* wheel: the knob */
- (void)scrollWheel:(NSEvent *)e {
    double dy = e.scrollingDeltaY;
    if (fabs(dy) < 0.5) return;
    input_front(&g_emu, dy > 0 ? 7 : 8, 1);
    input_front(&g_emu, dy > 0 ? 7 : 8, 0);
}

- (void)keyDown:(NSEvent *)e {
    if (e.isARepeat) return;
    int sc = scan_for_keycode(e.keyCode);
    if (sc >= 0) input_key(&g_emu, sc, 1);
}
- (void)keyUp:(NSEvent *)e {
    int sc = scan_for_keycode(e.keyCode);
    if (sc >= 0) input_key(&g_emu, sc, 0);
}
- (void)flagsChanged:(NSEvent *)e {
    NSEventModifierFlags f = e.modifierFlags;
    struct { unsigned short kc; NSEventModifierFlags mask; int sc; } m[] = {
        {56, NSEventModifierFlagShift, 0x2a}, {60, NSEventModifierFlagShift, 0x36},
        {59, NSEventModifierFlagControl, 0x1d}, {62, NSEventModifierFlagControl, 0x11d},
        {58, NSEventModifierFlagOption, 0x38}, {61, NSEventModifierFlagOption, 0x138},
    };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) if (e.keyCode == m[i].kc) {
        input_key(&g_emu, m[i].sc, (f & m[i].mask) ? 1 : 0);
        return;
    }
    if (e.keyCode == 57) { input_key(&g_emu, 0x3a, 1); input_key(&g_emu, 0x3a, 0); } /* caps lock */
}
/* Cmd+C / Cmd+V drive the keyboard's copy and paste keys; the snapshot key is Cmd+Shift+S. */
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    if (e.type != NSEventTypeKeyDown || !(e.modifierFlags & NSEventModifierFlagCommand)) return NO;
    NSString *c = e.charactersIgnoringModifiers.lowercaseString;
    int sc = -1;
    if ([c isEqualToString:@"c"]) sc = 0x15c;
    else if ([c isEqualToString:@"v"]) sc = 0x15d;
    else if ([c isEqualToString:@"s"] && (e.modifierFlags & NSEventModifierFlagShift)) sc = 0x15b;
    if (sc < 0) return NO;
    input_key(&g_emu, sc, 1);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 80 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ input_key(&g_emu, sc, 0); });
    return YES;
}
@end

static void *emu_thread(void *arg) {
    (void)arg;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    g_emu.pace = 1;
    while (!g_quit) {
        machine_run(&g_emu, 50000000ull);
        if (g_emu.stop_reason) break;
    }
    return NULL;
}

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate, NSMenuItemValidation>
@property(strong) NSWindow *window;
@property(strong) DeviceView *view;
@property(strong) NSTimer *timer;
@property(assign) BOOL usbPlugged;
@end

static NSString *support_dir(void) {
    NSString *d = [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)
        .firstObject stringByAppendingPathComponent:@"Ergonomic"];
    [[NSFileManager defaultManager] createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil];
    return d;
}

/* Firmware image lookup: command line, app support folder, bundle, or ask. */
static NSString *find_firmware(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *args = NSProcessInfo.processInfo.arguments;
    for (NSUInteger i = 1; i < args.count; i++) {
        if (![args[i] hasPrefix:@"-"] && [fm fileExistsAtPath:args[i]]) return args[i];
    }
    NSString *saved = [support_dir() stringByAppendingPathComponent:@"firmware.cf"];
    if ([fm fileExistsAtPath:saved]) return saved;
    NSString *bundled = [NSBundle.mainBundle pathForResource:@"ergo" ofType:@"cf"];
    if (bundled) return bundled;
    NSAlert *a = [NSAlert new];
    a.messageText = @"Audrey firmware image needed";
    a.informativeText = @"Ergonomic emulates the 3Com Audrey but does not include its firmware. "
                         "Choose a firmware image (a 32 MB .cf file, e.g. ergo.cf).";
    [a addButtonWithTitle:@"Choose Image…"];
    [a addButtonWithTitle:@"Quit"];
    if ([a runModal] != NSAlertFirstButtonReturn) return nil;
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseFiles = YES;
    p.canChooseDirectories = NO;
    if ([p runModal] != NSModalResponseOK) return nil;
    NSString *src = p.URL.path;
    [fm copyItemAtPath:src toPath:saved error:nil];
    return [fm fileExistsAtPath:saved] ? saved : src;
}

static void relaunch(void) {
    NSTask *t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:NSBundle.mainBundle.executablePath];
    [t launchAndReturnError:nil];
    [NSApp terminate:nil];
}

@implementation App
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    /* Keep macOS from throttling the emulator (App Nap) when the window is idle or covered. */
    [[NSProcessInfo processInfo] beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical) reason:@"Emulating an Audrey"];
    NSString *fw = find_firmware();
    if (!fw) { [NSApp terminate:nil]; return; }
    g_firmware_path = fw;
    if (boot_image(&g_emu, fw.UTF8String, 0) != 0 || boot_finish(&g_emu) != 0) {
        NSAlert *a = [NSAlert new];
        a.messageText = @"Could not load firmware";
        a.informativeText = @"That file is not a valid Audrey firmware image.";
        [a runModal];
        [[NSFileManager defaultManager] removeItemAtPath:[support_dir() stringByAppendingPathComponent:@"firmware.cf"] error:nil];
        [NSApp terminate:nil];
        return;
    }
    g_state_path = [support_dir() stringByAppendingPathComponent:@"flash-state.bin"];
    flash_set_state(&g_emu, g_state_path.UTF8String);
    self.usbPlugged = YES;
    NSString *cf = [NSUserDefaults.standardUserDefaults stringForKey:@"cfImage"];
    if (cf.length) cf_insert(cf.UTF8String);
    NSRect r = NSMakeRect(0, 0, 840, 640);
    self.window = [[NSWindow alloc] initWithContentRect:r
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"Ergonomic — 3Com Audrey";
    self.window.contentAspectRatio = NSMakeSize(DW, DH);
    self.window.contentMinSize = NSMakeSize(505, 380);
    self.window.delegate = self;
    self.view = [[DeviceView alloc] initWithFrame:r];
    self.window.contentView = self.view;
    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:self.view];
    pthread_t t;
    pthread_create(&t, NULL, emu_thread, NULL);
    pthread_detach(t);
    const char *snap = getenv("ERGO_UI_SNAPSHOT"); /* test hook: render the window to a PNG and quit */
    if (snap) {
        NSString *path = @(snap);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            [self.view refresh];
            CGFloat w = self.view.bounds.size.width, h = self.view.bounds.size.height;
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            CGContextRef c = CGBitmapContextCreate(NULL, (size_t)w * 2, (size_t)h * 2, 8, 0, cs, kCGImageAlphaPremultipliedLast);
            CGContextScaleCTM(c, 2, 2);
            [self.view.layer renderInContext:c];
            CGImageRef img = CGBitmapContextCreateImage(c);
            NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:img];
            [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
            CGImageRelease(img); CGContextRelease(c); CGColorSpaceRelease(cs);
            [NSApp terminate:nil];
        });
    }
    self.timer = [NSTimer scheduledTimerWithTimeInterval:1.0 / 30 repeats:YES block:^(NSTimer *tm) { [self.view refresh]; }];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }
- (void)applicationWillTerminate:(NSNotification *)n { g_quit = 1; usleep(150000); flash_save(&g_emu); }

- (void)toggleUSB:(id)sender {
    self.usbPlugged = !self.usbPlugged;
    ohci_plug(self.usbPlugged ? klsi_device() : NULL);
}
- (void)insertCF:(id)sender {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.message = @"Choose a CompactFlash card image (raw disk image)";
    if ([p runModal] != NSModalResponseOK) return;
    if (cf_insert(p.URL.path.UTF8String) == 0) [NSUserDefaults.standardUserDefaults setObject:p.URL.path forKey:@"cfImage"];
}
- (void)ejectCF:(id)sender { cf_eject(); [NSUserDefaults.standardUserDefaults removeObjectForKey:@"cfImage"]; }
- (void)saveScreenshot:(id)sender {
    static uint8_t rgb[1024 * 768 * 3];
    int w = 0, h = 0;
    if (video_frame(&g_emu, g_px, &w, &h) != 0) return;
    for (int i = 0; i < w * h; i++) { rgb[3 * i] = (uint8_t)(g_px[i] >> 16); rgb[3 * i + 1] = (uint8_t)(g_px[i] >> 8); rgb[3 * i + 2] = (uint8_t)g_px[i]; }
    NSSavePanel *p = [NSSavePanel savePanel];
    p.nameFieldStringValue = @"Audrey screenshot.png";
    if ([p runModal] == NSModalResponseOK) png_write_rgb(p.URL.path.UTF8String, rgb, w, h);
}
- (void)restartAudrey:(id)sender { flash_save(&g_emu); g_quit = 1; usleep(200000); relaunch(); }
- (void)factoryReset:(id)sender {
    NSAlert *a = [NSAlert new];
    a.messageText = @"Reset the Audrey to factory settings?";
    a.informativeText = @"This erases the saved screen calibration, ISP setup, mail and all other data stored in the emulated flash.";
    [a addButtonWithTitle:@"Erase and Restart"]; [a addButtonWithTitle:@"Cancel"];
    if ([a runModal] != NSAlertFirstButtonReturn) return;
    g_quit = 1; usleep(200000);
    [[NSFileManager defaultManager] removeItemAtPath:g_state_path error:nil];
    relaunch();
}
- (void)chooseFirmware:(id)sender {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.message = @"Choose an Audrey firmware image";
    if ([p runModal] != NSModalResponseOK) return;
    [[NSFileManager defaultManager] removeItemAtPath:[support_dir() stringByAppendingPathComponent:@"firmware.cf"] error:nil];
    [[NSFileManager defaultManager] copyItemAtPath:p.URL.path toPath:[support_dir() stringByAppendingPathComponent:@"firmware.cf"] error:nil];
    [[NSFileManager defaultManager] removeItemAtPath:g_state_path error:nil];
    g_quit = 1; usleep(200000);
    relaunch();
}
- (void)pressFront:(NSMenuItem *)sender {
    int i = (int)sender.tag;
    input_front(&g_emu, i, 1);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ input_front(&g_emu, i, 0); });
}
- (BOOL)validateMenuItem:(NSMenuItem *)item {
    if (item.action == @selector(toggleUSB:)) { item.state = self.usbPlugged ? NSControlStateValueOn : NSControlStateValueOff; }
    if (item.action == @selector(ejectCF:)) return cf_inserted();
    return YES;
}
@end

static NSMenuItem *add_item(NSMenu *m, NSString *title, SEL sel, NSString *key, id target) {
    NSMenuItem *i = [m addItemWithTitle:title action:sel keyEquivalent:key];
    i.target = target;
    return i;
}

int main(int argc, const char **argv) {
    (void)argc; (void)argv;
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        App *d = [App new];
        NSMenu *bar = [NSMenu new];
        NSMenuItem *appItem = [NSMenuItem new]; [bar addItem:appItem];
        NSMenu *appMenu = [NSMenu new];
        [appMenu addItemWithTitle:@"Quit Ergonomic" action:@selector(terminate:) keyEquivalent:@"q"];
        appItem.submenu = appMenu;

        NSMenuItem *devItem = [NSMenuItem new]; [bar addItem:devItem];
        NSMenu *dev = [[NSMenu alloc] initWithTitle:@"Audrey"];
        add_item(dev, @"USB Ethernet Adapter (plugged in)", @selector(toggleUSB:), @"", d);
        [dev addItem:NSMenuItem.separatorItem];
        add_item(dev, @"Insert CompactFlash Card Image…", @selector(insertCF:), @"", d);
        add_item(dev, @"Eject CompactFlash Card", @selector(ejectCF:), @"", d);
        [dev addItem:NSMenuItem.separatorItem];
        NSArray *names = @[@"Datebook button", @"Browser button", @"Address Book button", @"Actions Palette button", @"On/Off button", @"Mail button", @"Channel Selector (push)"];
        for (NSUInteger i = 0; i < names.count; i++) add_item(dev, names[i], @selector(pressFront:), @"", d).tag = (NSInteger)i;
        [dev addItem:NSMenuItem.separatorItem];
        add_item(dev, @"Save Screenshot…", @selector(saveScreenshot:), @"s", d);
        add_item(dev, @"Restart Audrey", @selector(restartAudrey:), @"r", d);
        add_item(dev, @"Factory Reset…", @selector(factoryReset:), @"", d);
        add_item(dev, @"Choose Firmware Image…", @selector(chooseFirmware:), @"", d);
        devItem.submenu = dev;

        app.mainMenu = bar;
        app.delegate = d;
        [app activateIgnoringOtherApps:YES];
        [app run];
    }
    return 0;
}
