/*
 * airvita-agent: choose which Mac screen the Vita shows.
 *
 * Once AirPlay mirroring to the Vita has started, the Vita is a display
 * of the Mac like any other. CoreGraphics can then make it mirror one
 * chosen screen, or turn it into a separate display (extended desktop):
 *   CGBeginDisplayConfiguration / CGConfigureDisplayMirrorOfDisplay /
 *   CGCompleteDisplayConfiguration.
 *
 * Helper processes (fresh display list each time):
 *   airvita-agent --screens <vita name>
 *       SCREEN <id> <main 0|1> <width> <height> <name>   (Mac screens, not the Vita)
 *       VITA <vita display id|0> <screen it mirrors|0>
 *       OK
 *   airvita-agent --screen <vita name> <main|ext|sharp|id> <seconds to wait for the Vita>
 *       sharp: the other way round, the Mac's main screen copies the Vita, set
 *       to its best size (up to the 1280x720 the Vita decodes): the Mac draws
 *       its desktop for the Vita, nothing is shrunk twice, the picture is
 *       sharp on the Vita (and coarse on the Mac meanwhile)
 *       "# ..." lines, then "OK <detail>" or "ERR <reason>"
 *       exit status 4: the Vita display is not there (mirroring not started)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "airvita-window.h"

#define MAX_DISPLAYS 16

static uint32_t online_displays(CGDirectDisplayID *ids)
{
    uint32_t n = 0;
    if (CGGetOnlineDisplayList(MAX_DISPLAYS, ids, &n) != kCGErrorSuccess) n = 0;
    return n;
}

/* name of a display: NSScreen knows the ones that are not hidden mirrors */
static NSString *display_name(CGDirectDisplayID d)
{
    for (NSScreen *s in [NSScreen screens]) {
        NSNumber *num = s.deviceDescription[@"NSScreenNumber"];
        if ((CGDirectDisplayID) num.unsignedIntValue != d) continue;
        if (@available(macOS 10.15, *)) {
            if (s.localizedName.length) return s.localizedName;
        }
    }
    if (CGDisplayIsBuiltin(d)) return airvita_lang_en() ? @"Built-in display" : @"Écran intégré";
    return [NSString stringWithFormat:(airvita_lang_en() ? @"Screen %u" : @"Écran %u"), d];
}

static BOOL name_matches(NSString *name, NSString *hint)
{
    if (hint.length && [name rangeOfString:hint options:NSCaseInsensitiveSearch].location != NSNotFound) return YES;
    return [name rangeOfString:@"Vita" options:NSCaseInsensitiveSearch].location != NSNotFound;
}

/* the other display of the Vita's mirror set (either direction), 0 if none */
static CGDirectDisplayID mirror_partner(CGDirectDisplayID vita, const CGDirectDisplayID *ids, uint32_t n)
{
    CGDirectDisplayID m = CGDisplayMirrorsDisplay(vita);
    if (m != kCGNullDirectDisplay) return m;
    for (uint32_t i = 0; i < n; i++)
        if (ids[i] != vita && CGDisplayMirrorsDisplay(ids[i]) == vita) return ids[i];
    return 0;
}

CGDirectDisplayID airvita_vita_display(const char *hint_c, CGDirectDisplayID *mirror_of)
{
    @autoreleasepool {
        NSString *hint = [NSString stringWithUTF8String:hint_c ? hint_c : ""];
        CGDirectDisplayID ids[MAX_DISPLAYS];
        uint32_t n = online_displays(ids);
        CGDirectDisplayID vita = 0;

        /* separate display (or master of its mirror set): NSScreen has its name.
         * The hint's name first, "Vita" only if no screen has it. */
        CGDirectDisplayID by_vita = 0;
        for (NSScreen *s in [NSScreen screens]) {
            NSString *name = @"";
            if (@available(macOS 10.15, *)) {
                if (s.localizedName) name = s.localizedName;
            }
            CGDirectDisplayID did = (CGDirectDisplayID) [s.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
            if (hint.length && [name rangeOfString:hint options:NSCaseInsensitiveSearch].location != NSNotFound) {
                vita = did;
                break;
            }
            if (!by_vita && name_matches(name, nil)) by_vita = did;
        }
        if (!vita) vita = by_vita;

        /* mirroring: the Vita is hidden behind the screen it copies, so it has
         * no NSScreen. Take the external display that mirrors another one. */
        if (!vita) {
            int count = 0;
            for (uint32_t i = 0; i < n; i++) {
                if (CGDisplayIsBuiltin(ids[i])) continue;
                if (CGDisplayMirrorsDisplay(ids[i]) == kCGNullDirectDisplay) continue;
                count++;
                if (ids[i] > vita) vita = ids[i];   /* the most recent one, usually */
            }
            if (count > 1) printf("# %d mirrored screens: %u taken as the Vita\n", count, vita);
        }

        if (mirror_of) *mirror_of = vita ? mirror_partner(vita, ids, n) : 0;
        return vita;
    }
}

int airvita_screens_main(const char *hint)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        CGDirectDisplayID mirror = 0;
        CGDirectDisplayID vita = airvita_vita_display(hint, &mirror);
        CGDirectDisplayID ids[MAX_DISPLAYS];
        uint32_t n = online_displays(ids);
        int listed = 0;
        for (uint32_t i = 0; i < n; i++) {
            CGDirectDisplayID d = ids[i];
            if (d == vita) continue;
            /* a hidden mirror of another Mac screen shows the same picture */
            CGDirectDisplayID m = CGDisplayMirrorsDisplay(d);
            if (m != kCGNullDirectDisplay && m != vita) continue;
            CGRect b = CGDisplayBounds(d);
            NSString *name = [[display_name(d) componentsSeparatedByCharactersInSet:
                               [NSCharacterSet newlineCharacterSet]] componentsJoinedByString:@" "];
            printf("SCREEN %u %d %.0f %.0f %s\n", d, CGDisplayIsMain(d) ? 1 : 0, b.size.width, b.size.height,
                   name.UTF8String);
            listed++;
        }
        printf("VITA %u %u\n", vita, mirror);
        printf("OK %d\n", listed);
        return 0;
    }
}

/* the Vita display's mode for "sharp": the largest one the Vita decodes
 * (1280x720 at most), drawn 1:1 (no HiDPI), closest to the Vita's 16:9-ish
 * shape. Lists the modes in the log. */
static CGDisplayModeRef best_vita_mode(CGDirectDisplayID vita)
{
    NSDictionary *opts = @{ (__bridge NSString *) kCGDisplayShowDuplicateLowResolutionModes: @YES };
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(vita, (__bridge CFDictionaryRef) opts);
    if (!modes) return NULL;
    CGDisplayModeRef best = NULL;
    double best_score = -1;
    for (CFIndex i = 0; i < CFArrayGetCount(modes); i++) {
        CGDisplayModeRef m = (CGDisplayModeRef) CFArrayGetValueAtIndex(modes, i);
        size_t w = CGDisplayModeGetWidth(m), h = CGDisplayModeGetHeight(m);
        size_t pw = CGDisplayModeGetPixelWidth(m), ph = CGDisplayModeGetPixelHeight(m);
        printf("# Vita mode %zux%zu (pixels %zux%zu)%s\n", w, h, pw, ph,
               CGDisplayModeIsUsableForDesktopGUI(m) ? "" : " (not for the desktop)");
        if (!CGDisplayModeIsUsableForDesktopGUI(m) || pw > 1280 || ph > 720) continue;
        double aspect = (double) pw / (double) ph;
        double score = (double) pw * ph * (pw == w ? 1.0 : 0.8) / (1.0 + 4.0 * fabs(aspect - 960.0 / 544.0));
        if (score > best_score) {
            best_score = score;
            best = m;
        }
    }
    if (best) CGDisplayModeRetain(best);
    CFRelease(modes);
    return best;
}

int airvita_screen_main(const char *hint, const char *choice, int wait_s)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        int separate = !strcmp(choice, "ext");
        int sharp = !strcmp(choice, "sharp");
        int want_main = !strcmp(choice, "main") || sharp;
        CGDirectDisplayID wanted = separate || want_main ? 0 : (CGDirectDisplayID) strtoul(choice, NULL, 10);
        if (!separate && !want_main && !wanted) {
            printf(TR("ERR choix d'écran invalide : %s\n", "ERR invalid screen choice: %s\n"), choice);
            return 2;
        }

        /* the AirPlay display appears a few seconds after the mirroring starts */
        CGDirectDisplayID mirror = 0, vita = 0;
        for (int i = 0; i <= wait_s * 2; i++) {
            vita = airvita_vita_display(hint, &mirror);
            if (vita) break;
            if (i < wait_s * 2) usleep(500 * 1000);
        }
        if (!vita) {
            printf(TR("ERR écran de la Vita introuvable (recopie arrêtée)\n", "ERR Vita screen not found (mirroring stopped)\n"));
            return 4;
        }
        if (want_main) {
            wanted = CGMainDisplayID();
            if (wanted == vita) {
                /* the Vita became the main display: take another one */
                CGDirectDisplayID ids[MAX_DISPLAYS];
                uint32_t n = online_displays(ids);
                wanted = 0;
                for (uint32_t i = 0; i < n && !wanted; i++)
                    if (ids[i] != vita && CGDisplayIsBuiltin(ids[i])) wanted = ids[i];
                for (uint32_t i = 0; i < n && !wanted; i++)
                    if (ids[i] != vita) wanted = ids[i];
            }
        }
        if (!separate) {
            if (!wanted || wanted == vita || !CGDisplayIsOnline(wanted)) {
                printf(TR("ERR écran %u débranché : en choisir un autre\n", "ERR screen %u unplugged: choose another one\n"), wanted);
                return 3;
            }
        }

        NSString *vname = display_name(vita);
        printf("# Vita = screen %u \"%s\", now mirroring: %u\n", vita, vname.UTF8String, mirror);
        int already = separate ? mirror == 0
                    : sharp ? CGDisplayMirrorsDisplay(wanted) == vita
                    : mirror == wanted && CGDisplayMirrorsDisplay(wanted) != vita;
        if (already && sharp) {
            printf(TR("OK déjà en netteté maximale\n", "OK already at maximum sharpness\n"));
            return 0;
        }
        if (already) {
            printf(TR("OK déjà %s\n", "OK already %s\n"), separate ? TR("en écran séparé", "a separate display")
                   : [NSString stringWithFormat:(airvita_lang_en() ? @"on \"%@\"" : @"sur « %@ »"), display_name(wanted)].UTF8String);
            return 0;
        }

        CGDisplayConfigRef cfg = NULL;
        CGError e = CGBeginDisplayConfiguration(&cfg);
        if (e != kCGErrorSuccess) {
            printf(TR("ERR configuration des écrans impossible (%d)\n", "ERR cannot configure the displays (%d)\n"), e);
            return 5;
        }
        /* undo the screens that copy the Vita (Vita master of its set) */
        CGDirectDisplayID ids[MAX_DISPLAYS];
        uint32_t n = online_displays(ids);
        for (uint32_t i = 0; i < n; i++)
            if (ids[i] != vita && CGDisplayMirrorsDisplay(ids[i]) == vita)
                CGConfigureDisplayMirrorOfDisplay(cfg, ids[i], kCGNullDirectDisplay);
        CGDisplayModeRef mode = NULL;
        if (sharp) {
            /* the Mac's screen copies the Vita: the desktop is drawn at the Vita's size */
            CGConfigureDisplayMirrorOfDisplay(cfg, vita, kCGNullDirectDisplay);
            e = CGConfigureDisplayMirrorOfDisplay(cfg, wanted, vita);
            mode = e == kCGErrorSuccess ? best_vita_mode(vita) : NULL;
            if (mode) {
                printf("# Vita set to %zux%zu\n", CGDisplayModeGetPixelWidth(mode), CGDisplayModeGetPixelHeight(mode));
                CGConfigureDisplayWithDisplayMode(cfg, vita, mode, NULL);
            }
        } else {
            e = CGConfigureDisplayMirrorOfDisplay(cfg, vita, separate ? kCGNullDirectDisplay : wanted);
        }
        if (e != kCGErrorSuccess) {
            if (mode) CGDisplayModeRelease(mode);
            CGCancelDisplayConfiguration(cfg);
            printf(TR("ERR recopie refusée par macOS (%d)\n", "ERR mirroring refused by macOS (%d)\n"), e);
            return 5;
        }
        e = CGCompleteDisplayConfiguration(cfg, kCGConfigureForSession);
        if (mode) CGDisplayModeRelease(mode);
        if (e != kCGErrorSuccess) {
            printf(TR("ERR macOS n'a pas appliqué le réglage (%d)\n", "ERR macOS did not apply the setting (%d)\n"), e);
            return 5;
        }

        /* check (the display list settles after a moment) */
        usleep(1500 * 1000);
        CGDirectDisplayID now_mirror = 0;
        CGDirectDisplayID now = airvita_vita_display(hint, &now_mirror);
        printf("# after: Vita = %u, mirroring: %u\n", now, now_mirror);
        if (sharp) {
            CGDisplayModeRef now_mode = CGDisplayCopyDisplayMode(now ? now : vita);
            size_t pw = now_mode ? CGDisplayModeGetPixelWidth(now_mode) : 0, ph = now_mode ? CGDisplayModeGetPixelHeight(now_mode) : 0;
            if (now_mode) CGDisplayModeRelease(now_mode);
            printf(TR("OK netteté maximale : « %s » recopie la Vita (%zux%zu)\n",
                      "OK maximum sharpness: \"%s\" copies the Vita (%zux%zu)\n"), display_name(wanted).UTF8String, pw, ph);
        } else if (separate) printf(TR("OK la Vita est un écran séparé\n", "OK the Vita is a separate display\n"));
        else printf(TR("OK la Vita recopie « %s »\n", "OK the Vita mirrors \"%s\"\n"), display_name(wanted).UTF8String);
        return 0;
    }
}

/* "airvita-agent --displays": "IDS <id>,<id>,..." (all online displays, mirrors included) */
int airvita_displays_main(void)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        CGDirectDisplayID ids[MAX_DISPLAYS];
        uint32_t n = online_displays(ids);
        printf("IDS ");
        for (uint32_t i = 0; i < n; i++) printf("%s%u", i ? "," : "", ids[i]);
        printf("\nOK %u\n", n);
        return 0;
    }
}
