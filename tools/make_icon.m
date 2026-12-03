/* Draws the app icon (a cream Audrey console with its screen, buttons and knob)
 * and writes app/Ergonomic.icns.  Usage: make icon */
#import <Cocoa/Cocoa.h>

static NSBitmapImageRep *render(int px) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:px pixelsHigh:px
        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];
    CGFloat s = px / 1024.0;
    NSAffineTransform *t = [NSAffineTransform transform]; [t scaleBy:s]; [t concat];

    /* soft shadow + body */
    NSShadow *sh = [NSShadow new]; sh.shadowColor = [NSColor colorWithWhite:0 alpha:0.35]; sh.shadowOffset = NSMakeSize(0, -14); sh.shadowBlurRadius = 28;
    [NSGraphicsContext saveGraphicsState]; [sh set];
    NSBezierPath *body = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(70, 190, 884, 660) xRadius:170 yRadius:170];
    [[NSColor colorWithCalibratedRed:0.93 green:0.92 blue:0.86 alpha:1] setFill]; [body fill];
    [NSGraphicsContext restoreGraphicsState];
    NSGradient *g = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithCalibratedRed:0.98 green:0.97 blue:0.93 alpha:1]
                                                  endingColor:[NSColor colorWithCalibratedRed:0.86 green:0.85 blue:0.78 alpha:1]];
    [g drawInBezierPath:body angle:-90];
    [[NSColor colorWithCalibratedRed:0.72 green:0.70 blue:0.62 alpha:1] setStroke]; body.lineWidth = 6; [body stroke];

    /* screen bezel + screen */
    NSBezierPath *bez = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(130, 330, 640, 470) xRadius:36 yRadius:36];
    [[NSColor colorWithCalibratedRed:0.80 green:0.78 blue:0.62 alpha:1] setFill]; [bez fill];
    NSBezierPath *scr = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(160, 360, 580, 410) xRadius:14 yRadius:14];
    NSGradient *sg = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithCalibratedRed:0.70 green:0.80 blue:0.82 alpha:1]
                                                    endingColor:[NSColor colorWithCalibratedRed:0.52 green:0.66 blue:0.72 alpha:1]];
    [sg drawInBezierPath:scr angle:-60];
    [[NSColor colorWithCalibratedRed:0.20 green:0.25 blue:0.28 alpha:1] setStroke]; scr.lineWidth = 10; [scr stroke];
    /* a stylised "welcome" swirl and text lines */
    [NSGraphicsContext saveGraphicsState]; [scr addClip];
    [[NSColor colorWithCalibratedRed:1 green:1 blue:1 alpha:0.28] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(130, 470, 330, 360)] fill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(400, 330, 380, 330)] fill];
    [NSGraphicsContext restoreGraphicsState];
    [[NSColor colorWithCalibratedRed:0.22 green:0.32 blue:0.42 alpha:0.9] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(210, 660, 260, 38) xRadius:10 yRadius:10] fill];
    for (int i = 0; i < 3; i++) [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(210, 590 - i * 60, 420 - i * 50, 24) xRadius:8 yRadius:8] fill];

    /* buttons right of the screen */
    NSColor *light = [NSColor colorWithCalibratedWhite:0.97 alpha:1], *dark = [NSColor colorWithCalibratedWhite:0.62 alpha:1];
    double by[3] = {735, 625, 515};
    for (int i = 0; i < 3; i++) {
        NSRect r = NSMakeRect(812, by[i], 84, 84);
        NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:r];
        [[[NSGradient alloc] initWithStartingColor:light endingColor:dark] drawInBezierPath:p angle:-90];
        [[NSColor colorWithWhite:0.45 alpha:1] setStroke]; p.lineWidth = 4; [p stroke];
    }
    for (int i = 0; i < 2; i++) {
        NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(836, 438 - i * 62, 36, 36)];
        [[[NSGradient alloc] initWithStartingColor:light endingColor:dark] drawInBezierPath:p angle:-90];
        [[NSColor colorWithWhite:0.45 alpha:1] setStroke]; p.lineWidth = 3; [p stroke];
    }
    /* round Mail button and the big knob */
    NSBezierPath *m = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(160, 214, 96, 96)];
    [[[NSGradient alloc] initWithStartingColor:light endingColor:dark] drawInBezierPath:m angle:-90];
    [[NSColor colorWithWhite:0.45 alpha:1] setStroke]; m.lineWidth = 4; [m stroke];
    NSBezierPath *k = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(398, 200, 150, 150)];
    [[[NSGradient alloc] initWithStartingColor:[NSColor colorWithCalibratedWhite:0.9 alpha:1] endingColor:[NSColor colorWithCalibratedWhite:0.45 alpha:1]] drawInBezierPath:k angle:-90];
    [[NSColor colorWithWhite:0.3 alpha:1] setStroke]; k.lineWidth = 5; [k stroke];
    [[NSColor colorWithCalibratedWhite:1 alpha:0.5] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(430, 262, 86, 68)] fill];

    [NSGraphicsContext restoreGraphicsState];
    return rep;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        NSString *dir = argc > 1 ? @(argv[1]) : @"app/Ergonomic.iconset";
        [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        int sizes[] = {16, 32, 128, 256, 512};
        for (int i = 0; i < 5; i++) for (int r = 1; r <= 2; r++) {
            NSData *png = [render(sizes[i] * r) representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSString *name = r == 1 ? [NSString stringWithFormat:@"icon_%dx%d.png", sizes[i], sizes[i]]
                                    : [NSString stringWithFormat:@"icon_%dx%d@2x.png", sizes[i], sizes[i]];
            [png writeToFile:[dir stringByAppendingPathComponent:name] atomically:YES];
        }
    }
    return 0;
}
