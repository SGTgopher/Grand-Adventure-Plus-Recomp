/* The launcher: a window with the choices that go into settings.txt, and Play.  It starts program/play.sh, which compiles the game when
   that is needed and then runs it; this program only shows how far it is.  Lies next to Play.command, which makes it (build.sh here). */
#import <Cocoa/Cocoa.h>
#import <GameController/GameController.h>

/* what each key of settings.txt can be; the first value is the default where the file has none */
typedef struct { NSString *key, *label, *standard, *choices; } Choice;           /* choices: value=title|value=title */
static const Choice CHOICES[] = {
    {@"GAME", @"Game", @"ace", @"ace=Grand Adventure+ Saving Ace %ACE|two=Grand Adventure+ %TWO|stock=Grand Adventure (stock)"},
    {@"VOICE", @"Voices", @"jp", @"jp=Japanese|en=English"},
    {@"INTRO", @"Opening", @"gbr", @"gbr=Grand Battle! Rush|gb=Grand Battle (4Kids)|ga=Grand Adventure|none=None (straight to the title)"},
    {@"SCREEN", @"Display", @"1", @"3=Full screen, widescreen|4=Full screen, 4:3|1=Window, 16:9|2=Window, 4:3"},
    {@"SIZE", @"Window size", @"720", @"720=720 pixels high|900=900 pixels high|1080=1080 pixels high|1440=1440 pixels high"},
    {@"RES", @"Resolution", @"2", @"1=1x (the console's)|2=2x|3=3x|4=4x"},
    {@"AA", @"Edge smoothing", @"2", @"0=Off|2=2x|4=4x|8=8x"},
    {@"TEXT", @"Textures", @"1", @"1=Stock|2=Anime Colors|3=Anime Colors, sharp (more memory)"},
    {@"COUNT", @"Frame counter", @"2", @"1=Off|3=Top left|2=Top right|4=Bottom left|5=Bottom right"},
    {@"CARD", @"Models drawn by", @"0", @"0=Processor|1=Graphics card (slower on Intel graphics)"},
};
enum { NCHOICES = sizeof CHOICES / sizeof *CHOICES };

@interface Launcher : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end
@implementation Launcher {
    NSString* home;                                /* the folder with program, saves and so on */
    NSWindow* window;
    NSMutableDictionary<NSString*, NSString*>* set;
    NSMutableDictionary<NSString*, NSPopUpButton*>* menus;
    NSButton *sound, *play;
    NSPopUpButton* saves;                          /* the save files: what cards.py says about them */
    NSButton* manage;
    NSDictionary* cards;
    NSWindow* sheet;
    NSStackView* list;
    NSMutableArray<NSButton*>* tools;
    NSSlider* volume;
    NSTextField *status, *pad;
    NSProgressIndicator* bar;
    NSTask* task;
    NSMutableData* rest;
    NSString* trouble;
    BOOL playing;
    int parts, made;
}

/* ---------------------------------------------------------------- settings.txt */
- (NSString*)file:(NSString*)name { return [home stringByAppendingPathComponent:name]; }
- (NSString*)read:(NSString*)name { return [NSString stringWithContentsOfFile:[self file:name] encoding:NSUTF8StringEncoding error:nil] ?: @""; }

- (void)load {
    set = [@{@"SOUND": @"1", @"VOLUME": @"100"} mutableCopy];
    for (int i = 0; i < NCHOICES; i++) set[CHOICES[i].key] = CHOICES[i].standard;
    for (NSString* line in [[self read:@"settings.txt"] componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSRange eq = [line rangeOfString:@"="];
        if (eq.location == NSNotFound) continue;
        NSString *key = [line substringToIndex:eq.location], *value = [line substringFromIndex:eq.location + 1];
        /* play.sh runs this file as part of itself: nothing but plain words gets back into it */
        if (set[key] && value.length && ![value rangeOfCharacterFromSet:NSCharacterSet.alphanumericCharacterSet.invertedSet].length) set[key] = value;
    }
}
- (void)save {
    NSMutableString* s = [NSMutableString new];
    for (NSString* key in @[@"GAME", @"VOICE", @"INTRO", @"SCREEN", @"RES", @"AA", @"TEXT", @"COUNT", @"SOUND", @"CARD", @"VOLUME", @"SIZE"])
        [s appendFormat:@"%@=%@\n", key, set[key]];
    NSError* e = nil;
    if (![s writeToFile:[self file:@"settings.txt"] atomically:YES encoding:NSUTF8StringEncoding error:&e])
        [self say:[@"The settings could not be saved: " stringByAppendingString:e.localizedDescription]];
}
- (void)show {                                     /* the settings, in the window */
    for (int i = 0; i < NCHOICES; i++) {
        NSPopUpButton* m = menus[CHOICES[i].key];
        NSString* value = set[CHOICES[i].key];
        NSInteger at = [m indexOfItemWithRepresentedObject:value];
        if (at < 0) {                              /* something the game's own menu chose */
            [m addItemWithTitle:[CHOICES[i].key isEqual:@"SIZE"] ? [value stringByAppendingString:@" pixels high"] : value];
            m.lastItem.representedObject = value;
            at = m.numberOfItems - 1;
        }
        [m selectItemAtIndex:at];
    }
    sound.state = set[@"SOUND"].intValue ? NSControlStateValueOn : NSControlStateValueOff;
    volume.intValue = set[@"VOLUME"].intValue;
    [self enable];
}
- (void)enable {
    BOOL idle = task == nil, stock = [set[@"GAME"] isEqual:@"stock"], windowed = set[@"SCREEN"].intValue < 3;
    for (NSString* key in menus) menus[key].enabled = idle;
    menus[@"VOICE"].enabled = menus[@"INTRO"].enabled = idle && !stock;
    menus[@"SIZE"].enabled = idle && windowed;
    saves.enabled = manage.enabled = idle && cards;
    sound.enabled = idle;
    volume.enabled = idle && set[@"SOUND"].intValue;
    play.title = idle ? @"Play" : @"Stop";
}

/* ---------------------------------------------------------------- the save files (cards.py does the work) */
- (NSDictionary*)cards:(NSArray<NSString*>*)words {
    NSTask* t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:@"/usr/bin/python3"];
    t.arguments = [@[@"-I", @"-X", @"utf8", [self file:@"program/launcher/cards.py"]] arrayByAddingObjectsFromArray:words];
    t.currentDirectoryURL = [NSURL fileURLWithPath:home];
    NSPipe* pipe = [NSPipe pipe];
    t.standardOutput = pipe;
    t.standardError = NSFileHandle.fileHandleWithNullDevice;
    t.standardInput = NSFileHandle.fileHandleWithNullDevice;
    NSData* d = [t launchAndReturnError:nil] ? pipe.fileHandleForReading.readDataToEndOfFile : nil;
    id answer = d.length ? [NSJSONSerialization JSONObjectWithData:d options:0 error:nil] : nil;
    return [answer isKindOfClass:NSDictionary.class] ? answer : @{@"error": @"the save files could not be read (program/launcher/cards.py)"};
}
- (void)alert:(NSString*)title text:(NSString*)s on:(NSWindow*)w {
    NSAlert* a = [NSAlert new];
    a.messageText = title;
    a.informativeText = s;
    a.window.preventsApplicationTerminationWhenModal = NO;
    [a beginSheetModalForWindow:w completionHandler:nil];
}
/* one thing done with them; what is wrong is shown, and the lists say how it is now */
- (NSDictionary*)card:(NSArray<NSString*>*)words {
    NSDictionary *answer = [self cards:words], *now = answer[@"error"] ? [self cards:@[@"list"]] : answer;
    if (!now[@"error"]) cards = now;
    [self showCards];
    if (answer[@"error"]) [self alert:@"Save file" text:[self sentence:answer[@"error"]] on:sheet.sheetParent ? sheet : window];
    return answer[@"error"] ? nil : answer;
}
- (NSString*)sentence:(NSString*)s {
    if (!s.length) return @"";
    s = [[s substringToIndex:1].localizedUppercaseString stringByAppendingString:[s substringFromIndex:1]];
    return [s hasSuffix:@"."] ? s : [s stringByAppendingString:@"."];
}
- (void)showCards {
    NSString* active = cards[@"active"];
    [saves removeAllItems];
    for (NSString* n in cards[@"names"]) { [saves.menu addItemWithTitle:n action:nil keyEquivalent:@""].representedObject = n; }
    NSInteger at = [saves indexOfItemWithRepresentedObject:active];
    if (at >= 0) [saves selectItemAtIndex:at];
    for (NSView* v in list.arrangedSubviews.copy) [v removeFromSuperview];
    for (NSString* n in cards[@"names"]) {
        NSButton* r = [NSButton radioButtonWithTitle:n target:self action:@selector(useCard:)];
        r.state = [n isEqual:active] ? NSControlStateValueOn : NSControlStateValueOff;
        r.identifier = n;
        NSTextField* t = [NSTextField labelWithString:cards[@"about"][n] ?: @""];
        t.font = [NSFont systemFontOfSize:11];
        t.textColor = NSColor.secondaryLabelColor;
        NSStackView* one = [NSStackView stackViewWithViews:@[r, t]];
        one.orientation = NSUserInterfaceLayoutOrientationVertical, one.alignment = NSLayoutAttributeLeading, one.spacing = 1;
        [t.leadingAnchor constraintEqualToAnchor:one.leadingAnchor constant:20].active = YES;
        [list addArrangedSubview:one];
    }
    BOOL full = [cards[@"full"] boolValue], any = active != nil;
    for (NSButton* b in tools) b.enabled = b.tag < 2 ? any && !full : any;                  /* New, Import; Rename, Delete */
    if (sheet) [sheet setContentSize:sheet.contentView.fittingSize];
    [self enable];
}
- (void)useCard:(id)sender {
    NSString* name = sender == saves ? saves.selectedItem.representedObject : [(NSButton*)sender identifier];
    if (name) [self card:@[@"use", name]];
}
- (void)name:(NSString*)title start:(NSString*)start button:(NSString*)button then:(void (^)(NSString*))then {
    NSAlert* a = [NSAlert new];
    a.messageText = title;
    a.informativeText = @"Name of the save file:";
    NSTextField* f = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 240, 24)];
    f.stringValue = start ?: @"";
    f.accessibilityLabel = @"Name of the save file";
    a.accessoryView = f;
    [a addButtonWithTitle:button];
    [a addButtonWithTitle:@"Cancel"].keyEquivalent = @"\033";
    a.window.initialFirstResponder = f;
    a.window.preventsApplicationTerminationWhenModal = NO;
    [a beginSheetModalForWindow:sheet completionHandler:^(NSModalResponse r) {
        if (r == NSAlertFirstButtonReturn) dispatch_async(dispatch_get_main_queue(), ^{ then(f.stringValue); });      /* its sheet is gone by then */
    }];
}
- (void)newCard:(id)sender {
    [self name:@"New Save File" start:cards[@"free"] button:@"Create" then:^(NSString* n) { [self card:@[@"new", n]]; }];
}
- (void)importCard:(id)sender {
    NSOpenPanel* p = [NSOpenPanel openPanel];
    p.message = @"Choose a memory card (.raw) or a single save (.gci). It is copied; the file itself is not changed.";
    p.prompt = @"Import";
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    p.allowedFileTypes = @[@"raw", @"gci", @"mcd", @"mci", @"bin"];
#pragma clang diagnostic pop
    [p beginSheetModalForWindow:sheet completionHandler:^(NSModalResponse r) {
        NSString* path = p.URL.path;
        if (r == NSModalResponseOK && path) dispatch_async(dispatch_get_main_queue(), ^{ [self takeCard:path]; });
    }];
}
- (void)takeCard:(NSString*)path {
    NSDictionary* ok = [self card:@[@"check", path]];
    if (ok) [self name:@"Import Save File" start:ok[@"said"] button:@"Import" then:^(NSString* n) { [self card:@[@"import", path, n]]; }];
}
- (void)renameCard:(id)sender {
    NSString* old = cards[@"active"];
    [self name:@"Rename Save File" start:old button:@"Rename" then:^(NSString* n) { [self card:@[@"rename", old, n]]; }];
}
- (void)deleteCard:(id)sender {
    NSString* name = cards[@"active"];
    NSAlert* a = [NSAlert new];
    a.alertStyle = NSAlertStyleWarning;
    a.messageText = [NSString stringWithFormat:@"Delete “%@”?", name];
    a.informativeText = @"A copy is kept in the folder saves/deleted.";
    [a addButtonWithTitle:@"Cancel"];
    [a addButtonWithTitle:@"Delete"].hasDestructiveAction = YES;
    a.window.preventsApplicationTerminationWhenModal = NO;
    [a beginSheetModalForWindow:sheet completionHandler:^(NSModalResponse r) {
        if (r != NSAlertSecondButtonReturn) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            NSDictionary* done = [self card:@[@"delete", name]];
            if (done) [self say:[@"Deleted; a copy is in " stringByAppendingString:done[@"said"]]];
        });
    }];
}
- (void)showSaves:(id)sender { [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:[self file:@"saves"]]]; }
- (void)closeSaves:(id)sender { [window endSheet:sheet]; }
- (void)manage:(id)sender {
    if (!sheet) {
        list = [NSStackView new];
        list.orientation = NSUserInterfaceLayoutOrientationVertical, list.alignment = NSLayoutAttributeLeading, list.spacing = 9;
        [list.widthAnchor constraintEqualToConstant:280].active = YES;
        tools = [NSMutableArray new];
        SEL what[] = {@selector(newCard:), @selector(importCard:), @selector(renameCard:), @selector(deleteCard:)};
        NSArray* titles = @[@"New…", @"Import…", @"Rename…", @"Delete…"];
        for (int i = 0; i < 4; i++) {
            NSButton* b = [NSButton buttonWithTitle:titles[i] target:self action:what[i]];
            b.tag = i;
            [b.widthAnchor constraintEqualToConstant:100].active = YES;
            [tools addObject:b];
        }
        NSStackView* column = [NSStackView stackViewWithViews:tools];
        column.orientation = NSUserInterfaceLayoutOrientationVertical, column.spacing = 7;
        NSStackView* middle = [NSStackView stackViewWithViews:@[list, column]];
        middle.alignment = NSLayoutAttributeTop, middle.spacing = 20;
        NSTextField* title = [NSTextField labelWithString:@"Save Files"];
        title.font = [NSFont systemFontOfSize:17 weight:NSFontWeightBold];
        NSTextField* note = [NSTextField wrappingLabelWithString:[NSString stringWithFormat:@"Up to %@. Each works in every version of the game; the dot marks the one in use.", cards[@"limit"] ?: @5]];
        note.textColor = NSColor.secondaryLabelColor;
        [note.widthAnchor constraintEqualToConstant:400].active = YES;
        NSButton *done = [NSButton buttonWithTitle:@"Done" target:self action:@selector(closeSaves:)], *finder = [NSButton buttonWithTitle:@"Show in Finder" target:self action:@selector(showSaves:)];
        done.keyEquivalent = @"\r";
        NSStackView* foot = [NSStackView new];
        [foot addView:finder inGravity:NSStackViewGravityLeading];
        [foot addView:done inGravity:NSStackViewGravityTrailing];
        [foot.widthAnchor constraintEqualToConstant:400].active = YES;
        NSStackView* all = [NSStackView stackViewWithViews:@[title, note, middle, foot]];
        all.orientation = NSUserInterfaceLayoutOrientationVertical, all.alignment = NSLayoutAttributeLeading, all.spacing = 14;
        all.edgeInsets = NSEdgeInsetsMake(20, 24, 20, 24);
        sheet = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 448, 300) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        sheet.releasedWhenClosed = NO;
        sheet.preventsApplicationTerminationWhenModal = NO;
        sheet.contentView = all;
    }
    [self card:@[@"list"]];
    [window beginSheet:sheet completionHandler:nil];
}

- (void)changed:(id)sender {
    for (NSString* key in menus) if (menus[key] == sender) set[key] = menus[key].selectedItem.representedObject;
    set[@"SOUND"] = sound.state == NSControlStateValueOn ? @"1" : @"0";
    set[@"VOLUME"] = [NSString stringWithFormat:@"%d", volume.intValue];
    [self save];
    [self enable];
}

/* ---------------------------------------------------------------- the window */
- (void)say:(NSString*)text { status.stringValue = text; }

static NSTextField* text(NSString* s, CGFloat size, NSFontWeight weight, NSColor* colour) {
    NSTextField* t = [NSTextField labelWithString:s];
    t.font = [NSFont systemFontOfSize:size weight:weight];
    t.textColor = colour;
    return t;
}
- (NSGridView*)grid:(NSArray<NSArray<NSView*>*>*)rows {
    NSGridView* g = [NSGridView gridViewWithViews:rows];
    g.rowSpacing = 9, g.columnSpacing = 12;
    g.rowAlignment = NSGridRowAlignmentFirstBaseline;
    [g columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    [g columnAtIndex:0].width = 120;
    [g columnAtIndex:1].width = 330;
    return g;
}
- (NSView*)heading:(NSString*)s { return text(s.uppercaseString, 11, NSFontWeightSemibold, NSColor.secondaryLabelColor); }

- (void)build {
    NSString* games = [self read:@"program/games.sh"];
    NSString* (^version)(NSString*) = ^(NSString* key) {
        NSRange r = [games rangeOfString:[NSString stringWithFormat:@"\\b%@=[0-9.]+", key] options:NSRegularExpressionSearch];
        return r.length ? [games substringWithRange:NSMakeRange(r.location + key.length + 1, r.length - key.length - 1)] : @"";
    };
    menus = [NSMutableDictionary new];
    NSMutableArray* rows = [NSMutableArray new];
    for (int i = 0; i < NCHOICES; i++) {
        NSPopUpButton* m = [NSPopUpButton new];
        NSString* all = [[CHOICES[i].choices stringByReplacingOccurrencesOfString:@"%ACE" withString:version(@"ACE")]
                         stringByReplacingOccurrencesOfString:@"%TWO" withString:version(@"TWO")];
        for (NSString* one in [all componentsSeparatedByString:@"|"]) {
            NSRange eq = [one rangeOfString:@"="];
            [m addItemWithTitle:[one substringFromIndex:eq.location + 1]];
            m.lastItem.representedObject = [one substringToIndex:eq.location];
        }
        m.target = self, m.action = @selector(changed:);
        m.accessibilityLabel = CHOICES[i].label;
        [m.widthAnchor constraintEqualToConstant:330].active = YES;
        menus[CHOICES[i].key] = m;
        [rows addObject:@[[NSTextField labelWithString:CHOICES[i].label], m]];
    }
    saves = [NSPopUpButton new];
    saves.target = self, saves.action = @selector(useCard:);
    saves.accessibilityLabel = @"Save file";
    [saves.widthAnchor constraintEqualToConstant:224].active = YES;
    manage = [NSButton buttonWithTitle:@"Manage…" target:self action:@selector(manage:)];
    [manage.widthAnchor constraintEqualToConstant:98].active = YES;
    NSStackView* file = [NSStackView stackViewWithViews:@[saves, manage]];
    file.alignment = NSLayoutAttributeFirstBaseline, file.spacing = 8;
    [rows insertObject:@[[NSTextField labelWithString:@"Save file"], file] atIndex:3];
    sound = [NSButton checkboxWithTitle:@"On" target:self action:@selector(changed:)];
    sound.accessibilityLabel = @"Sound";
    volume = [NSSlider sliderWithValue:100 minValue:0 maxValue:100 target:self action:@selector(changed:)];
    volume.continuous = NO;
    volume.accessibilityLabel = @"Volume";
    [volume.widthAnchor constraintEqualToConstant:200].active = YES;
    NSStackView* loud = [NSStackView stackViewWithViews:@[sound, [NSTextField labelWithString:@"Volume"], volume]];
    loud.spacing = 14;

    NSImageView* icon = [NSImageView imageViewWithImage:[NSImage imageNamed:@"GA_Game"] ?: NSApp.applicationIconImage];
    icon.imageScaling = NSImageScaleProportionallyUpOrDown;
    [icon.widthAnchor constraintEqualToConstant:76].active = YES;
    [icon.heightAnchor constraintEqualToConstant:76].active = YES;
    NSStackView* names = [NSStackView stackViewWithViews:@[text(@"GA+ Recomp", 26, NSFontWeightBold, NSColor.labelColor),
                                                           text(@"One Piece: Grand Adventure on your Mac", 13, NSFontWeightRegular, NSColor.secondaryLabelColor)]];
    names.orientation = NSUserInterfaceLayoutOrientationVertical, names.alignment = NSLayoutAttributeLeading, names.spacing = 3;
    NSStackView* top = [NSStackView stackViewWithViews:@[icon, names]];
    top.spacing = 16;

    play = [NSButton buttonWithTitle:@"Play" target:self action:@selector(play:)];
    play.keyEquivalent = @"\r";
    play.controlSize = NSControlSizeLarge;
    play.font = [NSFont systemFontOfSize:15 weight:NSFontWeightSemibold];
    [play.widthAnchor constraintEqualToConstant:130].active = YES;
    NSButton* controls = [NSButton buttonWithTitle:@"Controls…" target:self action:@selector(controls:)];
    NSButton* folder = [NSButton buttonWithTitle:@"Show Folder" target:self action:@selector(folder:)];
    pad = text(@"", 12, NSFontWeightRegular, NSColor.secondaryLabelColor);
    status = text(@"", 12, NSFontWeightRegular, NSColor.secondaryLabelColor);
    status.lineBreakMode = NSLineBreakByTruncatingTail;
    [status setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    bar = [NSProgressIndicator new];
    bar.style = NSProgressIndicatorStyleBar, bar.indeterminate = NO, bar.hidden = YES;
    [bar.widthAnchor constraintEqualToConstant:462].active = YES;
    NSStackView* bottom = [NSStackView new];
    [bottom addView:controls inGravity:NSStackViewGravityLeading];
    [bottom addView:folder inGravity:NSStackViewGravityLeading];
    [bottom addView:play inGravity:NSStackViewGravityTrailing];
    [bottom.widthAnchor constraintEqualToConstant:462].active = YES;

    NSStackView* all = [NSStackView stackViewWithViews:@[
        top, [self heading:@"Game"], [self grid:[rows subarrayWithRange:NSMakeRange(0, 4)]],
        [self heading:@"Picture"], [self grid:[rows subarrayWithRange:NSMakeRange(4, NCHOICES - 3)]],
        [self heading:@"Sound"], [self grid:@[@[[NSTextField labelWithString:@"Sound"], loud]]],
        pad, bar, status, bottom]];
    all.orientation = NSUserInterfaceLayoutOrientationVertical, all.alignment = NSLayoutAttributeLeading, all.spacing = 10;
    all.edgeInsets = NSEdgeInsetsMake(20, 28, 20, 28);
    for (NSView* v in @[top, all.arrangedSubviews[2], all.arrangedSubviews[4], all.arrangedSubviews[6]]) [all setCustomSpacing:18 afterView:v];
    [status.widthAnchor constraintEqualToConstant:462].active = YES;

    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 518, 600)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                           backing:NSBackingStoreBuffered defer:NO];
    window.title = @"GA+ Recomp";
    window.releasedWhenClosed = NO;
    window.delegate = self;
    window.contentView = all;
    [all.widthAnchor constraintEqualToConstant:518].active = YES;
    [window setContentSize:all.fittingSize];
    [window center];
    window.initialFirstResponder = play;
}

- (void)pads {
    GCController* c = GCController.controllers.firstObject;
    pad.stringValue = c ? [NSString stringWithFormat:@"🎮  %@ connected", c.vendorName ?: @"Controller"] : @"No controller connected: the keyboard works too (see Controls).";
}
- (void)folder:(id)sender { [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:home]]; }
- (void)controls:(id)sender {
    NSArray* lines = @[@[@"In a fight", @"DualSense", @"Keyboard", @"GameCube"], @[@"Attack", @"Cross", @"J", @"A"], @[@"Attack upwards", @"Circle", @"L", @"X"],
                       @[@"Grab, throw", @"Square", @"K", @"B"], @[@"Jump", @"Triangle", @"I", @"Y"], @[@"Specials (hold)", @"L1 or L2", @"U", @"L"],
                       @[@"Guard", @"R1 or R2", @"O", @"R"], @[@"", @"Create", @"H", @"Z"], @[@"Pause", @"Options", @"Return", @"Start"],
                       @[@"Move", @"Left stick", @"W A S D", @"Stick"], @[@"Directions", @"Directional buttons", @"Arrow keys", @"D-pad"],
                       @[@"End the game", @"", @"Esc or ⌘Q", @""]];
    NSMutableArray* rows = [NSMutableArray new];
    for (NSArray* l in lines) {
        NSMutableArray* r = [NSMutableArray new];
        for (NSString* s in l) [r addObject:text(s, 13, l == lines[0] ? NSFontWeightSemibold : NSFontWeightRegular, NSColor.labelColor)];
        [rows addObject:r];
    }
    NSGridView* g = [NSGridView gridViewWithViews:rows];
    g.columnSpacing = 28, g.rowSpacing = 6;
    g.frame = (NSRect){NSZeroPoint, g.fittingSize};
    NSAlert* a = [NSAlert new];
    a.messageText = @"Controls";
    a.informativeText = @"As on the PlayStation 2. By Bluetooth: hold Create and PS until the light blinks, then choose the controller in System Settings > Bluetooth.";
    a.accessoryView = g;
    a.window.preventsApplicationTerminationWhenModal = NO;       /* Cmd+Q works with it open */
    [a beginSheetModalForWindow:window completionHandler:nil];
}

/* ---------------------------------------------------------------- playing */
- (void)play:(id)sender {
    if (task) {                                    /* Stop: only while compiling, the window is away during the game */
        trouble = @"";
        kill(-task.processIdentifier, SIGTERM);    /* what play.sh started, too; if it leads no group, itself */
        [task terminate];
        return;
    }
    NSDictionary* both = [self cards:@[@"list"]][@"two"];
    if ([both isKindOfClass:NSDictionary.class]) { [self chooseSave:both]; return; }
    [self start];
}
/* a card that came with a stock save and a Grand Adventure+ save: one of them for every version, or each its own */
- (void)chooseSave:(NSDictionary*)both {
    NSString *newer = both[@"newer"], *what = [newer isEqual:@"stock"] ? @"the stock save" : @"the Grand Adventure+ save";
    NSAlert* a = [NSAlert new];
    a.messageText = @"Two saves in this file";
    a.informativeText = [NSString stringWithFormat:@"“%@” holds the stock save, saved %@, and the Grand Adventure+ save, saved %@.\n\nUse the newer one, %@, in every "
        "version? A copy of the file as it is now is kept in saves/deleted.", cards[@"active"], both[@"stock"], both[@"plus"], what];
    [a addButtonWithTitle:@"Use the Newer One"];
    [a addButtonWithTitle:@"Each Its Own"];
    [a addButtonWithTitle:@"Cancel"];
    a.window.preventsApplicationTerminationWhenModal = NO;
    [a beginSheetModalForWindow:window completionHandler:^(NSModalResponse r) {
        if (r != NSAlertFirstButtonReturn && r != NSAlertSecondButtonReturn) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            if ([self card:r == NSAlertFirstButtonReturn ? @[@"keep", newer] : @[@"separate"]]) [self start];
        });
    }];
}
- (void)start {
    [self save];
    NSTask* t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:@"/bin/bash"];
    t.arguments = @[[self file:@"program/play.sh"]];
    t.currentDirectoryURL = [NSURL fileURLWithPath:home];
    NSPipe* pipe = [NSPipe pipe];
    t.standardOutput = t.standardError = pipe;
    t.standardInput = NSFileHandle.fileHandleWithNullDevice;
    rest = [NSMutableData new];
    trouble = nil, playing = NO, made = 0;
    parts = 11 + (int)[[[NSFileManager.defaultManager contentsOfDirectoryAtPath:[self file:@"builds/game/src/out"] error:nil]
                        filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"self ENDSWITH '.c'"]] count];
    pipe.fileHandleForReading.readabilityHandler = ^(NSFileHandle* h) {
        NSData* d = h.availableData;
        if (!d.length) {                           /* all of it is over: play.sh and what it started */
            h.readabilityHandler = nil;
            dispatch_async(dispatch_get_main_queue(), ^{ [t waitUntilExit]; [self ended:t.terminationReason == NSTaskTerminationReasonExit ? t.terminationStatus : 1]; });
            return;
        }
        dispatch_async(dispatch_get_main_queue(), ^{ [self take:d]; });
    };
    NSError* e = nil;
    if (![t launchAndReturnError:&e]) { pipe.fileHandleForReading.readabilityHandler = nil; [self say:e.localizedDescription]; return; }
    task = t;
    [self say:@"Starting…"];
    [self enable];
}
- (void)take:(NSData*)d {
    [rest appendData:d];
    for (;;) {
        const char *b = rest.bytes, *end = rest.length ? memchr(b, '\n', rest.length) : 0;
        if (!end) return;
        NSString* line = [[NSString alloc] initWithBytes:b length:end - b encoding:NSUTF8StringEncoding] ?: @"";
        [rest replaceBytesInRange:NSMakeRange(0, end - b + 1) withBytes:0 length:0];
        [self line:line];
    }
}
- (void)line:(NSString*)s {
    if ([s hasPrefix:@"Compiling"]) {
        bar.hidden = NO, bar.maxValue = parts, bar.doubleValue = 0;
        [self say:@"Preparing the game for this Mac. This takes a few minutes, only once."];
    } else if (!bar.hidden && [s hasPrefix:@"  "] && ([s hasSuffix:@".c"] || [s hasSuffix:@".m"])) {
        bar.doubleValue = ++made;
        [self say:[NSString stringWithFormat:@"Preparing the game for this Mac: part %d of %d. This is needed only once.", made, parts]];
    } else if ([s hasPrefix:@"STOPPED"]) {
        if (!trouble) trouble = s;
    } else if ([s hasPrefix:@"Starting."]) {       /* the game's own window comes up: out of its way, and out of the Dock */
        playing = YES;
        bar.hidden = YES;
        [window orderOut:nil];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    }
}
- (void)ended:(int)code {
    task = nil;
    bar.hidden = YES;
    [self load];                                   /* the game's menu may have changed them */
    [self show];
    [self card:@[@"list"]];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    if (trouble && !trouble.length) { [self say:@"Stopped. Next time it goes on where it was."]; return; }
    [self say:@""];
    if (!trouble && !code) return;
    NSAlert* a = [NSAlert new];
    a.messageText = playing ? @"The game stopped unexpectedly" : @"The game could not be started";
    NSString* why = trouble ? [trouble stringByReplacingOccurrencesOfString:@"STOPPED: " withString:@""] : [NSString stringWithFormat:@"It ended with code %d.", code];
    a.informativeText = [NSString stringWithFormat:@"%@\n\nThe details are in %@.", why, playing ? @"last_game.txt" : @"last_build.txt"];
    [a addButtonWithTitle:@"OK"];
    [a addButtonWithTitle:@"Show the Details"];
    NSString* log = [self file:playing ? @"last_game.txt" : @"last_build.txt"];
    a.window.preventsApplicationTerminationWhenModal = NO;       /* Cmd+Q works with it open */
    [a beginSheetModalForWindow:window completionHandler:^(NSModalResponse r) {
        if (r == NSAlertSecondButtonReturn) [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:log]];
    }];
}

/* ---------------------------------------------------------------- the application */
- (void)applicationDidFinishLaunching:(NSNotification*)n {
    home = NSBundle.mainBundle.bundlePath.stringByDeletingLastPathComponent;
    if (![NSFileManager.defaultManager fileExistsAtPath:[self file:@"program/play.sh"]]) {
        NSAlert* a = [NSAlert new];
        a.messageText = @"The game's files are not here";
        a.informativeText = @"This app has to stay in the folder “GA+ Recomp Mac”, next to Play.command. To have it elsewhere, make an alias of it.";
        [a runModal];
        [NSApp terminate:nil];
        return;
    }
    [self load];
    [self build];
    [self show];
    [self card:@[@"list"]];
    [self pads];
    for (NSString* what in @[GCControllerDidConnectNotification, GCControllerDidDisconnectNotification])
        [NSNotificationCenter.defaultCenter addObserverForName:what object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification* x) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self pads]; });
        }];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
#ifdef TEST
    void launcher_test(Launcher*, NSWindow*);
    launcher_test(self, window);
#endif
}
- (BOOL)applicationShouldHandleReopen:(NSApplication*)a hasVisibleWindows:(BOOL)any {
    if (!any && !playing) [window makeKeyAndOrderFront:nil];
    return NO;
}
- (void)windowWillClose:(NSNotification*)n { [NSApp terminate:nil]; }
- (void)applicationWillTerminate:(NSNotification*)n { if (task && !playing) { trouble = @""; [task terminate]; } }
@end

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        static Launcher* it;
        NSApp.delegate = it = [Launcher new];
        NSMenu *menu = [NSMenu new], *own = [NSMenu new], *win = [[NSMenu alloc] initWithTitle:@"Window"];
        [menu addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = own;
        [own addItemWithTitle:@"About GA+ Recomp" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
        [own addItem:NSMenuItem.separatorItem];
        [own addItemWithTitle:@"Hide GA+ Recomp" action:@selector(hide:) keyEquivalent:@"h"];
        [own addItemWithTitle:@"Quit GA+ Recomp" action:@selector(terminate:) keyEquivalent:@"q"];
        [menu addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = win;
        [win addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
        [win addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
        NSApp.mainMenu = menu;
        [NSApp run];
    }
    return 0;
}
