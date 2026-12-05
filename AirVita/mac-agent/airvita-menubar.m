/*
 * airvita-agent - icon in the menu bar (status item)
 *
 *   AirVita agent                      (title, disabled)
 *   Virtual controller: <state>        (disabled)
 *   ---------------------------------
 *   Allowed Vitas
 *     PS Vita  (192.168.1.73)  ▸  Code 352 709 / Forget this Vita…
 *   Forget all the Vitas…
 *   ---------------------------------
 *   Open the log / Open the AirVita folder
 *
 * The menu is rebuilt each time it opens (tokens.txt may have changed: the
 * installer, a new pairing). Forgetting goes through the agent (its file lock):
 * the agent and airvita-vpad read tokens.txt each time, so it applies at once.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#import <AppKit/AppKit.h>
#include "airvita-window.h"
#include "avsec.h"

#define MTR(fr, en) (cfg.lang_en && cfg.lang_en() ? @en : @fr)

static airvita_menubar_t cfg;

@interface AVVita : NSObject
@property (copy) NSString *key;
@property (copy) NSString *name;
@property (copy) NSString *ip;
@end
@implementation AVVita
@end

@interface AVMenuController : NSObject <NSMenuDelegate>
@property (strong) NSStatusItem *item;
@end

@implementation AVMenuController

static NSArray<AVVita *> *load_vitas(void)
{
    NSMutableArray<AVVita *> *out = [NSMutableArray array];
    NSString *text = [NSString stringWithContentsOfFile:@(cfg.tokens_path) encoding:NSUTF8StringEncoding error:nil];
    for (NSString *raw in [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSString *line = [raw stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if (line.length < 32 || [line hasPrefix:@"#"]) continue;
        NSString *key = [line substringToIndex:32];
        uint8_t k[AVSEC_KEY_LEN];
        if (avsec_unhex(key.UTF8String, k, sizeof(k))) continue;
        NSString *rest = [[line substringFromIndex:32] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        NSString *ip = @"";
        NSRange open = [rest rangeOfString:@" (" options:NSBackwardsSearch];
        if ([rest hasSuffix:@")"] && open.location != NSNotFound) {
            NSUInteger start = open.location + 2;
            ip = [rest substringWithRange:NSMakeRange(start, rest.length - 1 - start)];
            rest = [rest substringToIndex:open.location];
        }
        AVVita *v = [AVVita new];
        v.key = key;
        v.name = rest.length ? rest : @"PS Vita";
        v.ip = ip;
        [out addObject:v];
    }
    return out;
}

static NSString *pairing_code(NSString *key_hex)
{
    uint8_t k[AVSEC_KEY_LEN];
    if (avsec_unhex(key_hex.UTF8String, k, sizeof(k))) return @"?";
    unsigned c = (unsigned) avsec_code(k);
    return [NSString stringWithFormat:@"%03u %03u", c / 1000, c % 1000];
}

static NSMenuItem *info_item(NSString *title)
{
    NSMenuItem *i = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    i.enabled = NO;
    return i;
}

- (void)menuNeedsUpdate:(NSMenu *)menu
{
    [menu removeAllItems];
    menu.autoenablesItems = NO;

    [menu addItem:info_item(MTR("Agent AirVita", "AirVita agent"))];
    if (cfg.status) {
        char st[160] = "";
        cfg.status(st, sizeof(st));
        if (st[0]) [menu addItem:info_item([NSString stringWithFormat:@"%@ %s",
                                            MTR("Manette virtuelle :", "Virtual controller:"), st])];
    }
    [menu addItem:NSMenuItem.separatorItem];

    NSArray<AVVita *> *vitas = load_vitas();
    [menu addItem:info_item(MTR("Vitas autorisées", "Allowed Vitas"))];
    if (!vitas.count) [menu addItem:info_item(MTR("    aucune pour l'instant", "    none yet"))];
    for (AVVita *v in vitas) {
        NSString *title = v.ip.length ? [NSString stringWithFormat:@"%@  (%@)", v.name, v.ip] : v.name;
        NSMenuItem *vi = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
        vi.indentationLevel = 1;
        if (@available(macOS 11.0, *))
            vi.image = [NSImage imageWithSystemSymbolName:@"gamecontroller" accessibilityDescription:nil];
        NSMenu *sub = [[NSMenu alloc] initWithTitle:v.name];
        sub.autoenablesItems = NO;
        [sub addItem:info_item([NSString stringWithFormat:@"%@ %@", MTR("Code d'appairage", "Pairing code"),
                                pairing_code(v.key)])];
        [sub addItem:NSMenuItem.separatorItem];
        NSMenuItem *forget = [[NSMenuItem alloc] initWithTitle:MTR("Oublier cette Vita…", "Forget this Vita…")
                                                        action:@selector(forgetOne:) keyEquivalent:@""];
        forget.target = self;
        forget.representedObject = v;
        [sub addItem:forget];
        vi.submenu = sub;
        [menu addItem:vi];
    }
    if (vitas.count > 1) {
        NSMenuItem *all = [[NSMenuItem alloc] initWithTitle:MTR("Oublier toutes les Vitas…", "Forget all the Vitas…")
                                                     action:@selector(forgetAll:) keyEquivalent:@""];
        all.target = self;
        [menu addItem:all];
    }
    [menu addItem:info_item(MTR("    L'adaptateur ESP32 : bouton BOOT 3 s pour l'oublier",
                                "    ESP32 adapter: hold BOOT 3 s to make it forget"))];
    [menu addItem:NSMenuItem.separatorItem];

    NSMenuItem *log = [[NSMenuItem alloc] initWithTitle:MTR("Ouvrir le journal", "Open the log")
                                                 action:@selector(openLog:) keyEquivalent:@""];
    log.target = self;
    [menu addItem:log];
    NSMenuItem *dir = [[NSMenuItem alloc] initWithTitle:MTR("Ouvrir le dossier AirVita", "Open the AirVita folder")
                                                 action:@selector(openFolder:) keyEquivalent:@""];
    dir.target = self;
    [menu addItem:dir];
}

static BOOL confirm(NSString *message, NSString *info)
{
    [NSApp activateIgnoringOtherApps:YES];
    NSAlert *a = [NSAlert new];
    a.messageText = message;
    a.informativeText = info;
    a.alertStyle = NSAlertStyleWarning;
    [a addButtonWithTitle:MTR("Oublier", "Forget")];
    [a addButtonWithTitle:MTR("Annuler", "Cancel")];
    return [a runModal] == NSAlertFirstButtonReturn;
}

- (void)forgetOne:(NSMenuItem *)sender
{
    AVVita *v = sender.representedObject;
    if (!v || !cfg.forget) return;
    NSString *msg = [NSString stringWithFormat:MTR("Oublier « %@ » ?", "Forget \"%@\"?"), v.name];
    if (!confirm(msg, MTR("Cette Vita ne pourra plus piloter ce Mac ni s'en servir de manette. "
                          "Pour la réautoriser, rouvrir AirVita sur la Vita et comparer le code sur les deux écrans.",
                          "This Vita will no longer control this Mac or use it as a controller. "
                          "To allow it again, open AirVita on the Vita and compare the code on both screens.")))
        return;
    cfg.forget(v.key.UTF8String);
}

- (void)forgetAll:(id)sender
{
    if (!cfg.forget) return;
    if (!confirm(MTR("Oublier toutes les Vitas ?", "Forget all the Vitas?"),
                 MTR("Chaque Vita devra être autorisée de nouveau, avec le code affiché sur les deux écrans.",
                     "Each Vita will have to be allowed again, with the code shown on both screens.")))
        return;
    cfg.forget(NULL);
}

- (void)openLog:(id)sender
{
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:@(cfg.log_path)]];   /* .log: Console */
}

- (void)openFolder:(id)sender
{
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:@(cfg.data_dir) isDirectory:YES]];
}

@end

void airvita_menubar_run(const airvita_menubar_t *config)
{
    cfg = *config;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];   /* no Dock icon */

        static AVMenuController *controller;
        controller = [AVMenuController new];
        controller.item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
        NSImage *img = nil;
        if (@available(macOS 11.0, *))
            img = [NSImage imageWithSystemSymbolName:@"gamecontroller.fill" accessibilityDescription:@"AirVita"];
        if (img) {
            img.template = YES;   /* follows the light / dark menu bar */
            controller.item.button.image = img;
        } else {
            controller.item.button.title = @"AV";
        }
        controller.item.button.toolTip = @"AirVita";
        NSMenu *menu = [[NSMenu alloc] initWithTitle:@"AirVita"];
        menu.delegate = controller;
        controller.item.menu = menu;

        [app run];
    }
}
