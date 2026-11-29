/*
 * airvita-agent: put an application window on the Vita screen, in full screen.
 *
 * Runs in a short-lived helper process ("airvita-agent --show <target>
 * <is_path> <screen name>") started by the agent for each SHOW command, so
 * that [NSScreen screens] sees the AirPlay display even if it appeared after
 * the agent started.
 *
 * Needs the Accessibility permission (System Settings > Privacy & Security >
 * Accessibility > airvita-agent).
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <unistd.h>
#include <signal.h>

#include "airvita-window.h"

#define AX_FULLSCREEN CFSTR("AXFullScreen")
#define WAIT_WINDOW_STEPS 60          /* x 250 ms = 15 s for the app to start */
#define WAIT_WINDOW_STEPS_RUNNING 180 /* x 250 ms = 45 s once it runs (games load slowly) */

static AXUIElementRef copy_window(pid_t pid)
{
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    if (!app) return NULL;

    AXUIElementRef win = NULL;
    CFTypeRef value = NULL;
    if (AXUIElementCopyAttributeValue(app, kAXMainWindowAttribute, &value) == kAXErrorSuccess && value) {
        win = (AXUIElementRef) value;
    } else if (AXUIElementCopyAttributeValue(app, kAXFocusedWindowAttribute, &value) == kAXErrorSuccess && value) {
        win = (AXUIElementRef) value;
    } else if (AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &value) == kAXErrorSuccess && value) {
        CFArrayRef wins = (CFArrayRef) value;
        CFIndex count = CFArrayGetCount(wins);
        for (CFIndex i = 0; i < count && !win; i++) {
            AXUIElementRef w = (AXUIElementRef) CFArrayGetValueAtIndex(wins, i);
            CFTypeRef sub = NULL;
            if (AXUIElementCopyAttributeValue(w, kAXSubroleAttribute, &sub) == kAXErrorSuccess && sub) {
                if (CFEqual(sub, kAXStandardWindowSubrole)) win = (AXUIElementRef) CFRetain(w);
                CFRelease(sub);
            }
        }
        if (!win && count > 0) win = (AXUIElementRef) CFRetain(CFArrayGetValueAtIndex(wins, 0));
        CFRelease(value);
    }
    CFRelease(app);
    return win;
}

/* window of one of the pids as seen by the window server (games often have
 * no Accessibility window); 1 = found, *covers = it fills a whole display */
static int cg_window(const pid_t *pids, int n, int *covers)
{
    *covers = 0;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (!list) return 0;
    int found = 0;
    for (CFIndex i = 0; i < CFArrayGetCount(list); i++) {
        NSDictionary *w = (__bridge NSDictionary *) CFArrayGetValueAtIndex(list, i);
        pid_t owner = [w[(__bridge NSString *) kCGWindowOwnerPID] intValue];
        int match = 0;
        for (int k = 0; k < n; k++) if (pids[k] == owner) match = 1;
        if (!match) continue;
        CGRect r;
        if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef) w[(__bridge NSString *) kCGWindowBounds], &r))
            continue;
        if (r.size.width < 200 || r.size.height < 150) continue;
        found = 1;
        for (NSScreen *s in [NSScreen screens]) {
            CGDirectDisplayID d = [s.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
            CGRect b = CGDisplayBounds(d);
            if (CGRectContainsRect(r, b)) *covers = 1;
        }
    }
    CFRelease(list);
    return found;
}

static int get_bool(AXUIElementRef el, CFStringRef attr)
{
    CFTypeRef v = NULL;
    int r = -1;
    if (AXUIElementCopyAttributeValue(el, attr, &v) == kAXErrorSuccess && v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) r = CFBooleanGetValue((CFBooleanRef) v) ? 1 : 0;
        CFRelease(v);
    }
    return r;
}

static int get_frame(AXUIElementRef win, CGRect *out)
{
    CFTypeRef pos = NULL, size = NULL;
    int ok = 0;
    if (AXUIElementCopyAttributeValue(win, kAXPositionAttribute, &pos) == kAXErrorSuccess && pos &&
        AXUIElementCopyAttributeValue(win, kAXSizeAttribute, &size) == kAXErrorSuccess && size) {
        ok = AXValueGetValue((AXValueRef) pos, kAXValueTypeCGPoint, &out->origin) &&
             AXValueGetValue((AXValueRef) size, kAXValueTypeCGSize, &out->size);
    }
    if (pos) CFRelease(pos);
    if (size) CFRelease(size);
    return ok;
}

static AXError set_position(AXUIElementRef win, CGPoint p)
{
    AXValueRef v = AXValueCreate(kAXValueTypeCGPoint, &p);
    AXError e = AXUIElementSetAttributeValue(win, kAXPositionAttribute, v);
    CFRelease(v);
    return e;
}

static AXError set_size(AXUIElementRef win, CGSize s)
{
    AXValueRef v = AXValueCreate(kAXValueTypeCGSize, &s);
    AXError e = AXUIElementSetAttributeValue(win, kAXSizeAttribute, v);
    CFRelease(v);
    return e;
}

/* screen whose name contains the hint; bounds are in the same global
 * top-left coordinates as the accessibility API */
/* the screen whose name contains the hint (the Vita, or the AirPlay screen the
 * mirroring was moved to); "Vita" only when no screen has the hint's name */
static int find_screen(NSString *hint, CGRect *bounds, NSString **name_out)
{
    int found = 0, fallback = 0;
    CGRect fallback_bounds = CGRectZero;
    NSString *fallback_name = nil;
    for (NSScreen *s in [NSScreen screens]) {
        NSString *name = @"?";
        if (@available(macOS 10.15, *)) {
            if (s.localizedName) name = s.localizedName;
        }
        NSNumber *num = s.deviceDescription[@"NSScreenNumber"];
        CGDirectDisplayID did = (CGDirectDisplayID) num.unsignedIntValue;
        CGRect b = CGDisplayBounds(did);
        printf("# screen \"%s\" %.0fx%.0f at %.0f,%.0f%s\n", name.UTF8String, b.size.width, b.size.height,
               b.origin.x, b.origin.y, CGDisplayIsMain(did) ? " (main)" : "");
        BOOL by_name = hint.length && ([name rangeOfString:hint options:NSCaseInsensitiveSearch].location != NSNotFound ||
                                       (name.length >= 3 && [hint rangeOfString:name options:NSCaseInsensitiveSearch].location != NSNotFound));
        if (!found && by_name) {
            *bounds = b;
            *name_out = name;
            found = 1;
        }
        if (!fallback && [name rangeOfString:@"Vita" options:NSCaseInsensitiveSearch].location != NSNotFound) {
            fallback_bounds = b;
            fallback_name = name;
            fallback = 1;
        }
    }
    if (!found && fallback) {
        *bounds = fallback_bounds;
        *name_out = fallback_name;
        found = 1;
    }
    return found;
}

/* fixed_pid > 0: that process; otherwise the processes of target */
static int show_core(const char *target, int is_path, pid_t fixed_pid, const char *screen_hint)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);

        NSDictionary *opts = @{ (__bridge NSString *) kAXTrustedCheckOptionPrompt: @YES };
        if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) opts)) {
            printf(TR("ERR autoriser airvita-agent : Réglages Système > Confidentialité et sécurité > Accessibilité\n", "ERR allow airvita-agent: System Settings > Privacy & Security > Accessibility\n"));
            return 2;
        }

        /* wait for the application and one of its windows */
        AXUIElementRef win = NULL;
        pid_t pid = 0;
        int seen_process = 0;
        pid_t pids[16];
        int n = 0;
        for (int step = 0; step < (seen_process ? WAIT_WINDOW_STEPS_RUNNING : WAIT_WINDOW_STEPS) && !win; step++) {
            if (fixed_pid > 0) {
                pids[0] = fixed_pid;
                n = kill(fixed_pid, 0) == 0 ? 1 : 0;
            } else {
                n = airvita_find_app_pids(target, is_path, pids, 16);
            }
            if (n > 0) seen_process = 1;
            for (int i = 0; i < n && !win; i++) {
                win = copy_window(pids[i]);
                if (win) pid = pids[i];
            }
            if (!win) usleep(250 * 1000);
        }
        if (!win) {
            int covers = 0;
            if (seen_process && n > 0 && cg_window(pids, n, &covers)) {
                if (covers) {
                    /* exclusive full screen on the main display: the mirroring already shows it */
                    printf(TR("OK le jeu occupe déjà tout l'écran (visible sur la Vita avec la recopie)\n", "OK the game already fills the screen (visible on the Vita while mirroring)\n"));
                    return 0;
                }
                printf(TR("ERR fenêtre non déplaçable : choisir « plein écran » dans les options du jeu\n", "ERR window cannot be moved: choose \"full screen\" in the game options\n"));
                return 3;
            }
            printf("ERR %s\n", seen_process ? TR("aucune fenêtre après 45 s (le jeu se lance encore ?)", "no window after 45 s (is the game still starting?)") : TR("application non ouverte", "application not open"));
            return 3;
        }

        /* bring it to the front */
        AXUIElementRef app = AXUIElementCreateApplication(pid);
        AXUIElementSetAttributeValue(app, kAXFrontmostAttribute, kCFBooleanTrue);
        CFRelease(app);
        NSRunningApplication *ra = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        [ra unhide];
        AXUIElementSetAttributeValue(win, kAXMinimizedAttribute, kCFBooleanFalse);

        /* the Vita screen, when the Mac uses it as a separate display */
        CGRect target_bounds = CGRectZero;
        NSString *screen_name = nil;
        /* "@<display id>:<name>": the AirPlay screen the mirroring was moved to */
        CGDirectDisplayID wanted = 0;
        const char *hint_c = screen_hint ? screen_hint : "";
        if (hint_c[0] == '@') {
            char *end = NULL;
            wanted = (CGDirectDisplayID) strtoul(hint_c + 1, &end, 10);
            hint_c = end && *end == ':' ? end + 1 : "";
        }
        NSString *hint = [NSString stringWithUTF8String:hint_c];
        int separate = 0;
        CGDirectDisplayID mirrored = 0;
        if (wanted && CGDisplayIsOnline(wanted)) {
            CGDirectDisplayID master = CGDisplayMirrorsDisplay(wanted);
            printf("# AirPlay screen %u \"%s\"%s\n", wanted, hint.UTF8String,
                   master ? " (mirroring another screen)" : " (separate display)");
            if (master) {
                mirrored = master;                    /* it copies that screen: go there */
                target_bounds = CGDisplayBounds(master);
            } else {
                separate = 1;
                target_bounds = CGDisplayBounds(wanted);
                screen_name = hint.length ? hint : @"AirPlay";
            }
        } else {
            if (wanted) printf("# AirPlay screen %u is gone, looking for \"%s\" by name\n", wanted, hint.UTF8String);
            separate = find_screen(hint, &target_bounds, &screen_name);
        }
        if (!separate && !mirrored) {
            /* mirroring: the Vita shows the screen it copies (the main one by default) */
            uint32_t m = 0;
            if (airvita_vita_display(hint_c, &m) && m) mirrored = m;
            target_bounds = CGDisplayBounds(mirrored ? mirrored : CGMainDisplayID());
        }

        CGRect cur = CGRectZero;
        get_frame(win, &cur);
        CGPoint center = CGPointMake(CGRectGetMidX(cur), CGRectGetMidY(cur));
        int on_target = CGRectContainsPoint(target_bounds, center);

        if (!on_target && get_bool(win, AX_FULLSCREEN) == 1) {
            /* a full-screen window cannot be moved: leave full screen first */
            AXUIElementSetAttributeValue(win, AX_FULLSCREEN, kCFBooleanFalse);
            usleep(1200 * 1000);
        }

        if (get_bool(win, AX_FULLSCREEN) != 1) {
            /* move, then fill the screen (below the menu bar) */
            CGFloat top = 25;
            set_position(win, CGPointMake(target_bounds.origin.x + 10, target_bounds.origin.y + top + 10));
            usleep(250 * 1000);
            set_size(win, CGSizeMake(target_bounds.size.width, target_bounds.size.height - top));
            set_position(win, CGPointMake(target_bounds.origin.x, target_bounds.origin.y + top));
            usleep(250 * 1000);
            get_frame(win, &cur);
            printf("# window %.0fx%.0f at %.0f,%.0f\n", cur.size.width, cur.size.height, cur.origin.x, cur.origin.y);
        }
        AXUIElementPerformAction(win, kAXRaiseAction);

        Boolean settable = false;
        int full = 0;
        if (AXUIElementIsAttributeSettable(win, AX_FULLSCREEN, &settable) == kAXErrorSuccess && settable) {
            if (get_bool(win, AX_FULLSCREEN) == 1) {
                full = 1;
            } else if (AXUIElementSetAttributeValue(win, AX_FULLSCREEN, kCFBooleanTrue) == kAXErrorSuccess) {
                full = 1;
            }
        }
        CFRelease(win);

        const char *where = separate ? screen_name.UTF8String
                          : wanted && mirrored ? TR("l'écran recopié sur la télé", "the screen mirrored on the TV")
                          : (mirrored && mirrored != CGMainDisplayID()) ? TR("l'écran recopié sur la Vita", "the screen mirrored on the Vita")
                          : TR("l'écran principal (recopié)", "the main screen (mirrored)");
        printf(TR("OK %s sur %s\n", "OK %s on %s\n"), full ? TR("plein écran", "full screen") : TR("agrandie", "enlarged"), where);
        return 0;
    }
}

int airvita_show_main(const char *target, int is_path, const char *screen_hint)
{
    return show_core(target, is_path, 0, screen_hint);
}

/* only ordinary applications (the ones in the Dock) */
static NSRunningApplication *regular_app(pid_t pid)
{
    NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    if (!a || a.terminated || a.activationPolicy != NSApplicationActivationPolicyRegular) return nil;
    return a;
}

int airvita_show_pid_main(pid_t pid, const char *screen_hint)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (!regular_app(pid)) {
            printf(TR("ERR application introuvable (déjà fermée ?)\n", "ERR application not found (already closed?)\n"));
            return 3;
        }
    }
    return show_core("", 0, pid, screen_hint);
}

static NSString *one_line(NSString *s)
{
    NSArray *parts = [s componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]];
    return [parts componentsJoinedByString:@" "];
}

int airvita_running_main(void)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        pid_t me = getpid(), parent = getppid();
        NSMutableArray *list = [NSMutableArray array];
        for (NSRunningApplication *a in [[NSWorkspace sharedWorkspace] runningApplications]) {
            if (a.terminated || a.activationPolicy != NSApplicationActivationPolicyRegular) continue;
            if (a.processIdentifier == me || a.processIdentifier == parent) continue;
            [list addObject:a];
        }
        [list sortUsingComparator:^NSComparisonResult(NSRunningApplication *x, NSRunningApplication *y) {
            return [(x.localizedName ?: @"") localizedCaseInsensitiveCompare:(y.localizedName ?: @"")];
        }];
        int n = 0;
        for (NSRunningApplication *a in list) {
            NSString *name = a.localizedName ?: a.bundleURL.lastPathComponent.stringByDeletingPathExtension ?: @"?";
            printf("RUN %d %s\n", (int) a.processIdentifier, one_line(name).UTF8String);
            if (++n >= AIRVITA_MAX_RUNNING) break;
        }
        printf("OK %d\n", n);
        return 0;
    }
}

int airvita_quit_pid_main(pid_t pid)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        NSRunningApplication *a = regular_app(pid);
        if (!a) {
            printf(TR("ERR application introuvable (déjà fermée ?)\n", "ERR application not found (already closed?)\n"));
            return 3;
        }
        if ([a.bundleIdentifier isEqualToString:@"com.apple.finder"]) {
            printf(TR("ERR le Finder ne se ferme pas\n", "ERR the Finder does not quit\n"));
            return 4;
        }
        NSString *name = a.localizedName ?: @"?";
        if (![a terminate]) {
            printf(TR("ERR %s refuse de se fermer\n", "ERR %s refuses to quit\n"), name.UTF8String);
            return 5;
        }
        for (int i = 0; i < 30; i++) {          /* up to 3 s */
            usleep(100 * 1000);
            if (kill(pid, 0) != 0) {
                printf(TR("OK %s fermée\n", "OK %s closed\n"), name.UTF8String);
                return 0;
            }
        }
        printf(TR("OK fermeture demandée (%s demande peut-être d'enregistrer, voir le Mac)\n",
                  "OK quit requested (%s may ask to save, see the Mac)\n"), name.UTF8String);
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* application icons for the Vita                                     */
/* ------------------------------------------------------------------ */

/* "Safari" -> /Applications/Safari.app (same places "open -a" looks first) */
static NSString *app_path_for_name(NSString *name)
{
    NSString *file = [name hasSuffix:@".app"] ? name : [name stringByAppendingString:@".app"];
    NSArray *dirs = @[ @"/Applications", @"/System/Applications", @"/Applications/Utilities",
                       @"/System/Applications/Utilities",
                       [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"] ];
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *d in dirs) {
        NSString *p = [d stringByAppendingPathComponent:file];
        if ([fm fileExistsAtPath:p]) return p;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    return [[NSWorkspace sharedWorkspace] fullPathForApplication:name];
#pragma clang diagnostic pop
}

int airvita_icon_main(const char *target, int is_path, pid_t pid, int size, const char *out_path)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (size < 16 || size > 256) size = 48;
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        NSImage *icon = nil;
        if (pid > 0) {
            NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
            if (a.bundleURL) icon = [ws iconForFile:a.bundleURL.path];
            if (!icon) icon = a.icon;
        } else if (target && target[0]) {
            NSString *t = [NSString stringWithUTF8String:target];
            NSString *path = is_path ? t : app_path_for_name(t);
            if (path && [[NSFileManager defaultManager] fileExistsAtPath:path]) icon = [ws iconForFile:path];
        }
        if (!icon) {
            printf(TR("ERR icône introuvable\n", "ERR icon not found\n"));
            return 3;
        }

        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:NULL pixelsWide:size pixelsHigh:size bitsPerSample:8
                     samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                         bytesPerRow:0 bitsPerPixel:0];
        if (!rep) {
            printf(TR("ERR mémoire\n", "ERR out of memory\n"));
            return 4;
        }
        rep.size = NSMakeSize(size, size);
        NSGraphicsContext *ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:ctx];
        ctx.imageInterpolation = NSImageInterpolationHigh;
        [[NSColor clearColor] set];
        NSRectFill(NSMakeRect(0, 0, size, size));
        [icon drawInRect:NSMakeRect(0, 0, size, size) fromRect:NSZeroRect
               operation:NSCompositingOperationSourceOver fraction:1.0];
        [ctx flushGraphics];
        [NSGraphicsContext restoreGraphicsState];

        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (!png.length || ![png writeToFile:[NSString stringWithUTF8String:out_path] atomically:YES]) {
            printf(TR("ERR écriture de l'icône impossible\n", "ERR cannot write the icon\n"));
            return 5;
        }
        printf("OK %lu\n", (unsigned long) png.length);
        return 0;
    }
}
