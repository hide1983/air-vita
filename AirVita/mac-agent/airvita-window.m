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
#define WAIT_WINDOW_STEPS 60          /* x 250 ms = 15 s for the app to show a window */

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
static int find_screen(NSString *hint, CGRect *bounds, NSString **name_out)
{
    int found = 0;
    for (NSScreen *s in [NSScreen screens]) {
        NSString *name = @"?";
        if (@available(macOS 10.15, *)) {
            if (s.localizedName) name = s.localizedName;
        }
        NSNumber *num = s.deviceDescription[@"NSScreenNumber"];
        CGDirectDisplayID did = (CGDirectDisplayID) num.unsignedIntValue;
        CGRect b = CGDisplayBounds(did);
        printf("# écran \"%s\" %.0fx%.0f en %.0f,%.0f%s\n", name.UTF8String, b.size.width, b.size.height,
               b.origin.x, b.origin.y, CGDisplayIsMain(did) ? " (principal)" : "");
        if (found) continue;
        BOOL match = hint.length && [name rangeOfString:hint options:NSCaseInsensitiveSearch].location != NSNotFound;
        if (!match) match = [name rangeOfString:@"Vita" options:NSCaseInsensitiveSearch].location != NSNotFound;
        if (match) {
            *bounds = b;
            *name_out = name;
            found = 1;
        }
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
            printf("ERR autoriser airvita-agent : Réglages Système > Confidentialité et sécurité > Accessibilité\n");
            return 2;
        }

        /* wait for the application and one of its windows */
        AXUIElementRef win = NULL;
        pid_t pid = 0;
        int seen_process = 0;
        for (int step = 0; step < WAIT_WINDOW_STEPS && !win; step++) {
            pid_t pids[16];
            int n;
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
            printf("ERR %s\n", seen_process ? "aucune fenêtre (jeu en plein écran exclusif ?)" : "application non ouverte");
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
        CGRect target_bounds;
        NSString *screen_name = nil;
        NSString *hint = [NSString stringWithUTF8String:screen_hint ? screen_hint : ""];
        int separate = find_screen(hint, &target_bounds, &screen_name);
        if (!separate) {
            /* mirroring: the Vita shows the main screen */
            target_bounds = CGDisplayBounds(CGMainDisplayID());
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
            printf("# fenêtre %.0fx%.0f en %.0f,%.0f\n", cur.size.width, cur.size.height, cur.origin.x, cur.origin.y);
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

        const char *where = separate ? screen_name.UTF8String : "l'écran principal (recopié)";
        printf("OK %s sur %s\n", full ? "plein écran" : "agrandie", where);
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
            printf("ERR application introuvable (déjà fermée ?)\n");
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
            printf("ERR application introuvable (déjà fermée ?)\n");
            return 3;
        }
        if ([a.bundleIdentifier isEqualToString:@"com.apple.finder"]) {
            printf("ERR le Finder ne se ferme pas\n");
            return 4;
        }
        NSString *name = a.localizedName ?: @"?";
        if (![a terminate]) {
            printf("ERR %s refuse de se fermer\n", name.UTF8String);
            return 5;
        }
        for (int i = 0; i < 30; i++) {          /* up to 3 s */
            usleep(100 * 1000);
            if (kill(pid, 0) != 0) {
                printf("OK %s fermée\n", name.UTF8String);
                return 0;
            }
        }
        printf("OK fermeture demandée (%s demande peut-être d'enregistrer, voir le Mac)\n", name.UTF8String);
        return 0;
    }
}
