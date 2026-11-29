/*
 * airvita-agent: start / stop AirPlay screen mirroring to the Vita.
 *
 * macOS has no public API for this, so the helper drives Control Center
 * through the accessibility API, like a user would:
 *   menu bar > Control Center > Screen Mirroring (show details)
 *   > the "PS Vita" checkbox > Escape.
 * This is UI automation: a macOS update can change the layout. Every step
 * prints "# ..." lines that end up in ~/Library/Logs/airvita-agent.log.
 *
 * Runs in a fresh helper process: "airvita-agent --mirror <device> <0|1>"
 * (any AirPlay screen of the list, not only the Vita), and
 * "airvita-agent --airplay-list": "DEV <on 0|1> <name>" lines, then "OK <n>".
 * Needs the Accessibility permission.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <unistd.h>

#include "airvita-window.h"

#define AX_ID CFSTR("AXIdentifier")

typedef BOOL (^ax_pred_t)(AXUIElementRef el);

static CFTypeRef copy_attr(AXUIElementRef el, CFStringRef attr)
{
    CFTypeRef v = NULL;
    if (AXUIElementCopyAttributeValue(el, attr, &v) != kAXErrorSuccess) return NULL;
    return v;
}

static NSString *str_attr(AXUIElementRef el, CFStringRef attr)
{
    CFTypeRef v = copy_attr(el, attr);
    if (!v) return nil;
    if (CFGetTypeID(v) == CFStringGetTypeID()) return (__bridge_transfer NSString *) v;
    CFRelease(v);
    return nil;
}

static int int_attr(AXUIElementRef el, CFStringRef attr)
{
    CFTypeRef v = copy_attr(el, attr);
    int r = -1;
    if (!v) return r;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef) v, kCFNumberIntType, &r);
    else if (CFGetTypeID(v) == CFBooleanGetTypeID()) r = CFBooleanGetValue((CFBooleanRef) v) ? 1 : 0;
    CFRelease(v);
    return r;
}

/* depth-first search, returns a retained element */
static AXUIElementRef find_el(AXUIElementRef root, ax_pred_t pred, int depth)
{
    if (pred(root)) return (AXUIElementRef) CFRetain(root);
    if (depth <= 0) return NULL;
    CFTypeRef kids = copy_attr(root, kAXChildrenAttribute);
    if (!kids) return NULL;
    AXUIElementRef found = NULL;
    if (CFGetTypeID(kids) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef) kids;
        for (CFIndex i = 0; i < CFArrayGetCount(arr) && !found; i++)
            found = find_el((AXUIElementRef) CFArrayGetValueAtIndex(arr, i), pred, depth - 1);
    }
    CFRelease(kids);
    return found;
}

/* search every window of an application */
static AXUIElementRef find_in_windows(AXUIElementRef app, ax_pred_t pred, int depth)
{
    CFTypeRef wins = copy_attr(app, kAXWindowsAttribute);
    if (!wins) return NULL;
    AXUIElementRef found = NULL;
    if (CFGetTypeID(wins) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef) wins;
        for (CFIndex i = 0; i < CFArrayGetCount(arr) && !found; i++)
            found = find_el((AXUIElementRef) CFArrayGetValueAtIndex(arr, i), pred, depth);
    }
    CFRelease(wins);
    return found;
}

static AXUIElementRef wait_in_windows(AXUIElementRef app, ax_pred_t pred, int depth, int timeout_ms)
{
    for (int t = 0; t <= timeout_ms; t += 100) {
        AXUIElementRef el = find_in_windows(app, pred, depth);
        if (el) return el;
        usleep(100 * 1000);
    }
    return NULL;
}

static void describe_checkboxes(AXUIElementRef app)
{
    ax_pred_t logger = ^BOOL(AXUIElementRef el) {
        NSString *role = str_attr(el, kAXRoleAttribute);
        if ([role isEqualToString:@"AXCheckBox"]) {
            printf("# checkbox: id=\"%s\" description=\"%s\" title=\"%s\" value=%d\n",
                   (str_attr(el, AX_ID) ?: @"").UTF8String, (str_attr(el, kAXDescriptionAttribute) ?: @"").UTF8String,
                   (str_attr(el, kAXTitleAttribute) ?: @"").UTF8String, int_attr(el, kAXValueAttribute));
        }
        return NO;   /* keep walking */
    };
    AXUIElementRef none = find_in_windows(app, logger, 12);
    if (none) CFRelease(none);
}

/* the custom "show details" action of the Screen Mirroring module */
static BOOL show_details(AXUIElementRef el)
{
    CFArrayRef names = NULL;
    BOOL done = NO;
    if (AXUIElementCopyActionNames(el, &names) == kAXErrorSuccess && names) {
        for (CFIndex i = 0; i < CFArrayGetCount(names) && !done; i++) {
            NSString *n = (__bridge NSString *) CFArrayGetValueAtIndex(names, i);
            printf("# action: %s\n", [n stringByReplacingOccurrencesOfString:@"\n" withString:@" | "].UTF8String);
            if ([n rangeOfString:@"show details" options:NSCaseInsensitiveSearch].location != NSNotFound) {
                done = AXUIElementPerformAction(el, (__bridge CFStringRef) n) == kAXErrorSuccess;
            }
        }
        CFRelease(names);
    }
    if (!done) done = AXUIElementPerformAction(el, kAXPressAction) == kAXErrorSuccess;
    return done;
}

static void press_escape(void)
{
    for (int i = 0; i < 2; i++) {
        CGEventRef down = CGEventCreateKeyboardEvent(NULL, 53, true);
        CGEventRef up = CGEventCreateKeyboardEvent(NULL, 53, false);
        CGEventPost(kCGHIDEventTap, down);
        CGEventPost(kCGHIDEventTap, up);
        CFRelease(down);
        CFRelease(up);
        usleep(150 * 1000);
    }
}

/* macOS 15.2+ may ask "Mirror / Extend" before starting: press the confirm button */
static void confirm_if_asked(AXUIElementRef cc)
{
    NSArray *labels = @[ @"Start Mirroring", @"Démarrer la recopie", @"Lancer la recopie",
                         @"Commencer la recopie", @"Recopier", @"Start", @"Démarrer", @"OK" ];
    ax_pred_t is_confirm = ^BOOL(AXUIElementRef el) {
        if (![str_attr(el, kAXRoleAttribute) isEqualToString:@"AXButton"]) return NO;
        NSString *title = str_attr(el, kAXTitleAttribute) ?: str_attr(el, kAXDescriptionAttribute);
        if (!title.length) return NO;
        for (NSString *l in labels)
            if ([title caseInsensitiveCompare:l] == NSOrderedSame) return YES;
        return NO;
    };

    NSMutableArray *apps = [NSMutableArray array];
    [apps addObject:@((int) 0)];   /* placeholder for Control Center itself */
    for (NSString *bid in @[ @"com.apple.AirPlayUIAgent" ]) {
        for (NSRunningApplication *ra in [NSRunningApplication runningApplicationsWithBundleIdentifier:bid])
            [apps addObject:@(ra.processIdentifier)];
    }
    for (int t = 0; t < 15; t++) {
        for (NSNumber *p in apps) {
            AXUIElementRef app = p.intValue ? AXUIElementCreateApplication(p.intValue) : (AXUIElementRef) CFRetain(cc);
            AXUIElementRef b = find_in_windows(app, is_confirm, 12);
            if (b) {
                printf("# confirmation: \"%s\"\n", (str_attr(b, kAXTitleAttribute) ?: @"?").UTF8String);
                AXUIElementPerformAction(b, kAXPressAction);
                CFRelease(b);
                CFRelease(app);
                return;
            }
            CFRelease(app);
        }
        usleep(200 * 1000);
    }
}

#define DEVICE_PREFIX @"screen-mirroring-device-"

/* trusted + Control Center application element (retained), or NULL after printing ERR */
static AXUIElementRef control_center(int *code)
{
    NSDictionary *opts = @{ (__bridge NSString *) kAXTrustedCheckOptionPrompt: @YES };
    if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) opts)) {
        printf(TR("ERR autoriser airvita-agent : Réglages Système > Confidentialité et sécurité > Accessibilité\n", "ERR allow airvita-agent: System Settings > Privacy & Security > Accessibility\n"));
        *code = 2;
        return NULL;
    }
    NSArray *ccs = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.controlcenter"];
    if (!ccs.count) {
        printf(TR("ERR Centre de contrôle introuvable\n", "ERR Control Center not found\n"));
        *code = 3;
        return NULL;
    }
    AXUIElementRef cc = AXUIElementCreateApplication(((NSRunningApplication *) ccs.firstObject).processIdentifier);
    AXUIElementSetMessagingTimeout(cc, 3.0f);
    return cc;
}

/* opens the Screen Mirroring device list and waits for an element matching
 * "wanted" (retained). NULL: *code set; the list may be open (press Escape). */
static AXUIElementRef open_device_list(AXUIElementRef cc, ax_pred_t wanted, int *code)
{
    /* 1. a dedicated "Screen Mirroring" menu bar item opens the device list directly */
    ax_pred_t is_mirror_extra = ^BOOL(AXUIElementRef el) {
        NSString *ident = str_attr(el, AX_ID);
        return [ident hasPrefix:@"com.apple.menuextra."] &&
               ([ident rangeOfString:@"mirroring" options:NSCaseInsensitiveSearch].location != NSNotFound ||
                [ident rangeOfString:@"airplay" options:NSCaseInsensitiveSearch].location != NSNotFound);
    };
    ax_pred_t is_cc_extra = ^BOOL(AXUIElementRef el) {
        return [str_attr(el, AX_ID) isEqualToString:@"com.apple.menuextra.controlcenter"];
    };

    AXUIElementRef found = NULL;
    AXUIElementRef extra = find_el(cc, is_mirror_extra, 4);
    if (extra) {
        printf("# Screen Mirroring menu bar item: %s\n", (str_attr(extra, AX_ID) ?: @"").UTF8String);
        AXUIElementPerformAction(extra, kAXPressAction);
        CFRelease(extra);
        found = wait_in_windows(cc, wanted, 12, 2500);
        if (!found) press_escape();
    }

    /* 2. otherwise: Control Center > Screen Mirroring > show details */
    if (!found) {
        extra = find_el(cc, is_cc_extra, 4);
        if (!extra) {
            printf(TR("ERR icône du Centre de contrôle introuvable dans la barre des menus\n", "ERR Control Center icon not found in the menu bar\n"));
            *code = 4;
            return NULL;
        }
        AXUIElementPerformAction(extra, kAXPressAction);
        CFRelease(extra);

        ax_pred_t is_module = ^BOOL(AXUIElementRef el) {
            return [str_attr(el, AX_ID) isEqualToString:@"controlcenter-screen-mirroring"];
        };
        AXUIElementRef module = wait_in_windows(cc, is_module, 8, 2500);
        if (!module) {
            printf(TR("ERR module « Recopie de l'écran » introuvable dans le Centre de contrôle\n", "ERR Screen Mirroring module not found in Control Center\n"));
            *code = 5;
            return NULL;
        }
        show_details(module);
        CFRelease(module);
        found = wait_in_windows(cc, wanted, 12, 4000);
    }
    if (!found) *code = 6;
    return found;
}

/* name of an AirPlay device checkbox, nil if it is not one */
static NSString *device_name(AXUIElementRef el)
{
    if (![str_attr(el, kAXRoleAttribute) isEqualToString:@"AXCheckBox"]) return nil;
    NSString *ident = str_attr(el, AX_ID);
    if (![ident hasPrefix:DEVICE_PREFIX]) return nil;
    /* the identifier ends with a device id ("AirPlay:68:FC:...", "Sidecar:<uuid>"):
     * the name shown in Control Center is the description or the title */
    NSString *name = str_attr(el, kAXDescriptionAttribute);
    if (!name.length) name = str_attr(el, kAXTitleAttribute);
    if (!name.length) name = [ident substringFromIndex:DEVICE_PREFIX.length];
    return name.length ? name : nil;
}

int airvita_mirror_main(const char *device, int on)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        int code = 0;
        AXUIElementRef cc = control_center(&code);
        if (!cc) return code;

        NSString *dev = [NSString stringWithUTF8String:device ? device : "PS Vita"];
        NSString *dev_id = [DEVICE_PREFIX stringByAppendingString:dev];
        ax_pred_t is_device = ^BOOL(AXUIElementRef el) {
            if (![str_attr(el, kAXRoleAttribute) isEqualToString:@"AXCheckBox"]) return NO;
            NSString *ident = str_attr(el, AX_ID), *desc = str_attr(el, kAXDescriptionAttribute);
            NSString *title = str_attr(el, kAXTitleAttribute);
            return [ident isEqualToString:dev_id] || (desc && [desc caseInsensitiveCompare:dev] == NSOrderedSame) ||
                   (title && [title caseInsensitiveCompare:dev] == NSOrderedSame);
        };

        AXUIElementRef checkbox = open_device_list(cc, is_device, &code);
        if (!checkbox) {
            if (code == 6) {
                printf("# \"%s\" not in the list. Items seen:\n", dev.UTF8String);
                describe_checkboxes(cc);
                printf(TR("ERR « %s » introuvable dans Recopie de l'écran (allumé et sur le même réseau ?)\n",
                          "ERR \"%s\" not found in Screen Mirroring (on, and on the same network?)\n"), dev.UTF8String);
            }
            press_escape();
            CFRelease(cc);
            return code;
        }

        int value = int_attr(checkbox, kAXValueAttribute);
        printf("# \"%s\" found, current state %d\n", dev.UTF8String, value);
        if (value != (on ? 1 : 0)) {
            AXUIElementPerformAction(checkbox, kAXPressAction);
            if (on) confirm_if_asked(cc);
        }
        CFRelease(checkbox);
        usleep(300 * 1000);
        press_escape();
        CFRelease(cc);

        if (value == (on ? 1 : 0)) printf(TR("OK recopie déjà %s\n", "OK mirroring already %s\n"), on ? TR("active", "on") : TR("arrêtée", "stopped"));
        else printf(TR("OK recopie %s\n", "OK mirroring %s\n"), on ? TR("demandée", "requested") : TR("arrêtée", "stopped"));
        return 0;
    }
}

int airvita_airplay_list_main(void)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        int code = 0;
        AXUIElementRef cc = control_center(&code);
        if (!cc) return code;

        ax_pred_t any_device = ^BOOL(AXUIElementRef el) { return device_name(el) != nil; };
        AXUIElementRef first = open_device_list(cc, any_device, &code);
        if (!first) {
            if (code == 6) {
                printf("# no AirPlay device in the list. Items seen:\n");
                describe_checkboxes(cc);
                printf(TR("ERR aucun écran AirPlay trouvé par le Mac\n", "ERR no AirPlay screen found by the Mac\n"));
            }
            press_escape();
            CFRelease(cc);
            return code;
        }
        CFRelease(first);
        usleep(1500 * 1000);   /* the list fills in as devices answer */

        NSMutableArray<NSString *> *names = [NSMutableArray array];
        NSMutableArray<NSNumber *> *states = [NSMutableArray array];
        ax_pred_t collect = ^BOOL(AXUIElementRef el) {
            NSString *name = device_name(el);
            if (name && ![names containsObject:name] && names.count < 12) {
                [names addObject:name];
                [states addObject:@(int_attr(el, kAXValueAttribute) == 1)];
            }
            return NO;   /* keep walking */
        };
        AXUIElementRef none = find_in_windows(cc, collect, 12);
        if (none) CFRelease(none);
        press_escape();
        CFRelease(cc);

        for (NSUInteger i = 0; i < names.count; i++) {
            NSString *n = [[names[i] componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]
                           componentsJoinedByString:@" "];
            printf("DEV %d %s\n", states[i].boolValue ? 1 : 0, n.UTF8String);
        }
        printf("OK %lu\n", (unsigned long) names.count);
        return 0;
    }
}
