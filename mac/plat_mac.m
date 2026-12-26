/* macOS (11.3 and later, Intel): the window and its OpenGL contexts, the keyboard, controllers (DualSense and others the
   system knows), the sound card.  Only frameworks that come with the system.
   Cocoa insists on the process's first thread, so that one runs the application and the game runs on another (start_game). */
#define GL_SILENCE_DEPRECATION
#import <Cocoa/Cocoa.h>
#import <GameController/GameController.h>
#import <AudioToolbox/AudioToolbox.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl3.h>
#ifdef RUMBLE
#import <CoreHaptics/CoreHaptics.h>
#endif
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "plat.h"
#include "plat_posix.h"
#include "input.h"
extern PadState others[3];                         /* input.c */
extern int plugged[3];

static void on_main(dispatch_block_t what) {
    if ([NSThread isMainThread]) what();
    else dispatch_sync(dispatch_get_main_queue(), what);
}
static void leave(void) { fflush(stdout); _exit(0); }     /* other threads are drawing: no tidy-up */

/* ---------------------------------------------------------------- the menu bar: gpu.c does what it asks (menu_set) at the next frame */
static NSWindow* window;
static int four_three(void) { return menu_get(SET_SHAPE) == 0; }
static int size_value(int h) { return (four_three() ? h * 4 / 3 : h * 16 / 9) << 16 | h; }

@interface Bar : NSObject <NSMenuItemValidation>
@end
@implementation Bar
/* an item's tag: what << 16 | value; SET_SIZE: the height; what stands alone switches between two values */
static int item_value(NSMenuItem* i) {
    int what = (int)(i.tag >> 16), v = (int)(i.tag & 0xffff);
    switch (what) {
    case SET_FULL: case SET_PAUSED: return !menu_get(what);
    case SET_SHAPE: return !four_three() ? 0 : menu_get(SET_FULL) ? 3 : 1;
    case SET_SIZE: return size_value(v);
    }
    return v;
}
- (void)choose:(NSMenuItem*)i {
    int what = (int)(i.tag >> 16), h = menu_get(SET_SIZE) & 0xffff;
    if (what == SET_SHAPE && !menu_get(SET_FULL))                         /* a window keeps its height */
        menu_set(SET_SIZE, (four_three() ? h * 16 / 9 : h * 4 / 3) << 16 | h);
    else menu_set(what, item_value(i));
}
- (BOOL)validateMenuItem:(NSMenuItem*)i {
    int what = (int)(i.tag >> 16);
    if (!window) return NO;
    int on = what == SET_FULL ? menu_get(what) : what == SET_SHAPE ? !four_three() : what == SET_STEP || what == SET_SHOT || what == SET_PAUSED ? 0
           : menu_get(what) == item_value(i);
    i.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    if (what == SET_PAUSED) i.title = menu_get(what) ? @"Resume" : @"Pause";
    if (what == SET_STEP) return menu_get(SET_PAUSED) != 0;
    if (what == SET_VOLUME && !getenv("AUDIO")) return NO;               /* started without sound */
    return what == SET_SHOT || what == SET_PAUSED || menu_can(what, item_value(i));
}
@end
static Bar* bar;

static NSMenuItem* put(NSMenu* m, NSString* title, int what, int value, NSString* key) {
    NSMenuItem* i = [m addItemWithTitle:title action:@selector(choose:) keyEquivalent:key];
    i.target = bar;
    i.tag = (NSInteger)what << 16 | value;
    return i;
}
static NSMenu* part(NSMenu* m, NSString* title) {
    NSMenu* n = [[NSMenu alloc] initWithTitle:title];
    [m addItemWithTitle:title action:nil keyEquivalent:@""].submenu = n;
    return n;
}
typedef struct { NSString* title; int value; } Pick;
static void picks(NSMenu* m, int what, const Pick* p, int n) { for (int i = 0; i < n; i++) put(m, p[i].title, what, p[i].value, @""); }
#define PICKS(m, what, ...) do { const Pick p[] = {__VA_ARGS__}; picks(m, what, p, sizeof p / sizeof *p); } while (0)

static void make_bar(void) {
    bar = [Bar new];
    NSMenu* all = [NSMenu new];
    NSMenu* own = part(all, @"GA+ Recomp");
    [own addItemWithTitle:@"Hide GA+ Recomp" action:@selector(hide:) keyEquivalent:@"h"];
    [own addItem:NSMenuItem.separatorItem];
    [own addItemWithTitle:@"Quit GA+ Recomp" action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu* game = part(all, @"Game");
    put(game, @"Pause", SET_PAUSED, 0, @"p");
    put(game, @"Next Frame", SET_STEP, 0, @"n");
    [game addItem:NSMenuItem.separatorItem];
    put(game, @"Take Screenshot", SET_SHOT, 0, @"s");
    NSMenu* view = part(all, @"Picture");
    put(view, @"Full Screen", SET_FULL, 0, @"f");
    put(view, @"Widescreen", SET_SHAPE, 0, @"w");
    PICKS(part(view, @"Window Size"), SET_SIZE, {@"720 Pixels High", 720}, {@"900 Pixels High", 900}, {@"1080 Pixels High", 1080}, {@"1440 Pixels High", 1440});
    [view addItem:NSMenuItem.separatorItem];
    PICKS(part(view, @"Resolution"), SET_SCALE, {@"1x (the Console's)", 1}, {@"2x", 2}, {@"3x", 3}, {@"4x", 4});
    PICKS(part(view, @"Edge Smoothing"), SET_AA, {@"Off", 0}, {@"2x", 2}, {@"4x", 4}, {@"8x", 8});
    PICKS(part(view, @"Textures"), SET_LOOK, {@"Stock", 0}, {@"Anime Colors", 1}, {@"Anime Colors, Sharp", 2});
    PICKS(part(view, @"Frame Counter"), SET_COUNTER, {@"Off", 0}, {@"Top Left", 1}, {@"Top Right", 2}, {@"Bottom Left", 3}, {@"Bottom Right", 4});
    PICKS(part(all, @"Volume"), SET_VOLUME, {@"100 %", 100}, {@"75 %", 75}, {@"50 %", 50}, {@"25 %", 25}, {@"Off", 0});
    NSApp.mainMenu = all;
}

/* a screenshot, rows from the bottom up */
void plat_shot(const char* name, int w, int h, const unsigned char* rgb) {
    NSBitmapImageRep* r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8 samplesPerPixel:3
        hasAlpha:NO isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:w * 3 bitsPerPixel:24];
    if (!r) return;
    for (int y = 0; y < h; y++) memcpy(r.bitmapData + (size_t)y * w * 3, rgb + (size_t)(h - 1 - y) * w * 3, (size_t)w * 3);
    NSString* path = [@(name) stringByAppendingString:@".png"];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{          /* packing it takes a while */
        [NSFileManager.defaultManager createDirectoryAtPath:path.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
        int ok = [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
        printf(ok ? "[mac] screenshot: %s\n" : "[mac] the screenshot could not be written: %s\n", path.UTF8String);
    });
}

/* Full screen is macOS's own: the game gets a Space, so that swiping with three fingers (or Ctrl and an arrow key) goes to the desktop and
   back, and the menu bar comes when the pointer goes to the top.  The pointer is hidden while it rests. */
static int is_full(void) { return (window.styleMask & NSWindowStyleMaskFullScreen) != 0; }
static void rest_pointer(void) {
    [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer* t) {
        static NSPoint was;
        static int still;
        NSPoint now = NSEvent.mouseLocation;
        still = NSEqualPoints(now, was) ? still + 1 : 0;
        was = now;
        if (still >= 2 && NSApp.active && window && window.onActiveSpace && is_full()) [NSCursor setHiddenUntilMouseMoves:YES];
    }];
}

/* ---------------------------------------------------------------- window */
static NSOpenGLContext *render_context, *present_context, *draw_context;
static atomic_int moved;                           /* the window changed: the presenter's context has to be told */

@interface GameWindow : NSWindow
@end
@implementation GameWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@interface GameView : NSView
@end
@implementation GameView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isOpaque { return YES; }
- (void)tell {
    NSSize s = [self convertRectToBacking:self.bounds].size;
    plat_resized((int)s.width, (int)s.height);
    atomic_store(&moved, 1);
}
- (void)setFrameSize:(NSSize)size { [super setFrameSize:size]; [self tell]; }
- (void)viewDidChangeBackingProperties { [super viewDidChangeBackingProperties]; [self tell]; }
- (void)key:(NSEvent*)e down:(int)down {
    unsigned long sym = 0;
    switch (e.keyCode) {
    case 123: sym = 0xff51; break;                 /* left, up, right, down, return, escape */
    case 126: sym = 0xff52; break;
    case 124: sym = 0xff53; break;
    case 125: sym = 0xff54; break;
    case 36: case 76: sym = 0xff0d; break;
    case 53: sym = 0xff1b; break;
    default: {
        NSString* s = e.charactersIgnoringModifiers.lowercaseString;
        if (s.length == 1 && [s characterAtIndex:0] >= 'a' && [s characterAtIndex:0] <= 'z') sym = [s characterAtIndex:0];
    }
    }
    if (sym) plat_key(sym, down);
}
- (void)keyDown:(NSEvent*)e { if (!e.isARepeat && !(e.modifierFlags & NSEventModifierFlagCommand)) [self key:e down:1]; }
- (void)keyUp:(NSEvent*)e { [self key:e down:0]; }
@end

/* What gpu.c wants the window to be.  Going in and out of full screen takes macOS a second, and it takes no other wish meanwhile. */
static struct { int w, h, full, moving, asked; } wish;
static void settle(void) {
    if (wish.moving) return;
    if (is_full() != wish.full) {
        wish.asked = wish.moving = 1;
        [window toggleFullScreen:nil];
    } else if (!wish.full) {
        CGFloat k = (window.screen ?: NSScreen.mainScreen).backingScaleFactor;
        [window setContentSize:NSMakeSize(wish.w / k, wish.h / k)];
        [window center];
    }
}

@interface Boss : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end
@implementation Boss
- (void)windowWillEnterFullScreen:(NSNotification*)n { wish.moving = 1; }
- (void)windowWillExitFullScreen:(NSNotification*)n { wish.moving = 1; }
- (void)moved {
    int asked = wish.asked;
    wish.moving = wish.asked = 0;
    [window makeFirstResponder:window.contentView];
    [(GameView*)window.contentView tell];
    if (asked) {                                   /* macOS puts the window's old size back after telling us */
        settle();
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ settle(); });
    }
    else if (menu_get(SET_FULL) != is_full()) menu_set(SET_FULL, is_full());       /* the green button, or macOS itself */
}
- (void)windowDidEnterFullScreen:(NSNotification*)n { [self moved]; }
- (void)windowDidExitFullScreen:(NSNotification*)n { [self moved]; }
- (void)windowDidFailToEnterFullScreen:(NSWindow*)w { wish.asked = 0; [self moved]; }
- (void)windowDidFailToExitFullScreen:(NSWindow*)w { wish.asked = 0; [self moved]; }
- (void)windowWillClose:(NSNotification*)n { leave(); }
- (void)applicationWillTerminate:(NSNotification*)n { leave(); }
- (void)applicationDidResignActive:(NSNotification*)n { plat_focus_lost(); pad_host = (PadState){0}; }
@end
static Boss* boss;

void plat_screen(int* w, int* h) {
    on_main(^{
        NSSize s = [NSScreen.mainScreen convertRectToBacking:NSScreen.mainScreen.frame].size;
        *w = (int)s.width, *h = (int)s.height;
    });
}

void* plat_window(int w, int h, int full, const char* title, int gl) {
    NSString* name = @(title);
    on_main(^{
        NSScreen* screen = NSScreen.mainScreen;
        CGFloat k = screen.backingScaleFactor;
        NSRect r = full ? NSInsetRect(screen.frame, screen.frame.size.width / 8, screen.frame.size.height / 8) : NSMakeRect(0, 0, w / k, h / k);
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        window = [[GameWindow alloc] initWithContentRect:r styleMask:style backing:NSBackingStoreBuffered defer:NO];
        window.releasedWhenClosed = NO;
        window.title = name;
        window.delegate = boss;
        window.backgroundColor = NSColor.blackColor;
        GameView* view = [[GameView alloc] initWithFrame:NSMakeRect(0, 0, r.size.width, r.size.height)];
        view.wantsBestResolutionOpenGLSurface = YES;      /* real pixels on a Retina screen */
        window.contentView = view;
        window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
        [window center];
        NSOpenGLPixelFormatAttribute want[] = {NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion4_1Core, NSOpenGLPFAAccelerated,
                                               NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8, 0};
        NSOpenGLPixelFormat* format = [[NSOpenGLPixelFormat alloc] initWithAttributes:want];
        if (format) {
            render_context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
            present_context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:render_context];
            draw_context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:render_context];
        }
        if (!render_context || !present_context || !draw_context) { puts("STOPPED: cannot set up OpenGL 4.1"); fflush(stdout); _exit(1); }
        [window makeKeyAndOrderFront:nil];
        [window makeFirstResponder:view];
        [present_context setView:view];
        [present_context update];
        [view tell];
        [NSApp activateIgnoringOtherApps:YES];
        wish.w = w, wish.h = h, wish.full = full;
        if (full) settle();
    });
    [render_context makeCurrentContext];
    if (getenv("GLMP")) printf("[mac] OpenGL on a second CPU core: %s\n", CGLEnable(render_context.CGLContextObj, kCGLCEMPEngine) ? "refused" : "on");
    return NULL;
}
void plat_resize(int w, int h, int full) {         /* gpu.c, when the size or kind of window is changed while playing */
    on_main(^{
        wish.w = w, wish.h = h, wish.full = full;
        settle();
        [window makeKeyAndOrderFront:nil];
        [window makeFirstResponder:window.contentView];
        [(GameView*)window.contentView tell];
    });
}
void plat_events(void) {}                          /* the first thread takes them */
void plat_present_current(void) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    [present_context makeCurrentContext];
}
void plat_drawing_current(void) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    [draw_context makeCurrentContext];
}
void plat_swap(void) {
    @autoreleasepool {
        [present_context flushBuffer];
        if (atomic_exchange(&moved, 0)) on_main(^{ [present_context update]; });
    }
}
void plat_swap_interval(int n) {
    GLint v = n;
    [present_context setValues:&v forParameter:NSOpenGLContextParameterSwapInterval];
}
int plat_refresh_rate(void) {
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(CGMainDisplayID());
    double hz = m ? CGDisplayModeGetRefreshRate(m) : 0;      /* 0: a built-in screen, 60 on Intel MacBooks */
    if (m) CGDisplayModeRelease(m);
    return hz > 1 ? (int)(hz + 0.5) : 60;
}
void (*glXGetProcAddress(const unsigned char* name))(void) {
    static void* gl;
    if (!gl) gl = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY);
    void* f = dlsym(gl, (const char*)name);
    if (!f) { printf("STOPPED: OpenGL has no %s\n", name); fflush(stdout); _exit(1); }
    return (void (*)(void))f;
}

/* ---------------------------------------------------------------- controllers: the first is player 1 together with the keyboard */
static GCController* pad[4];
static int stick(float v) { return fabsf(v) < 0.18f ? 0 : (int)(fmaxf(-1, fminf(1, v * 1.024f)) * 100); }

/* By position, as on the PC: Cross A, Circle X, Square B, Triangle Y; Options Start, L2 / R2 the analog L / R.  That is the PS2 version's
   layout too: Cross attack, Circle attack upwards, Square grab, Triangle jump.  There L1 does the same as L2 (specials) and R1 as R2
   (guard), so on a PlayStation controller they do here; Z, which the PS2 has not, is on Create (Share).  On others R1 is Z, as on the PC. */
static PadState pad_state(GCExtendedGamepad* g, int sony) {
    PadState s = {0};
    if (g.buttonA.pressed) s.buttons |= PAD_A;
    if (g.buttonB.pressed) s.buttons |= PAD_X;
    if (g.buttonX.pressed) s.buttons |= PAD_B;
    if (g.buttonY.pressed) s.buttons |= PAD_Y;
    if (g.buttonMenu.pressed) s.buttons |= PAD_START;
    if (sony ? g.buttonOptions.pressed : g.rightShoulder.pressed) s.buttons |= PAD_Z;
    if (g.dpad.left.pressed) s.buttons |= PAD_LEFT;
    if (g.dpad.right.pressed) s.buttons |= PAD_RIGHT;
    if (g.dpad.up.pressed) s.buttons |= PAD_UP;
    if (g.dpad.down.pressed) s.buttons |= PAD_DOWN;
    float l = g.leftTrigger.value, r = g.rightTrigger.value;
    if (sony && g.leftShoulder.pressed) l = 1;                                      /* the moves want the pressure as well */
    if (sony && g.rightShoulder.pressed) r = 1;
    if (l > 0.7f) s.buttons |= PAD_L;
    if (r > 0.7f) s.buttons |= PAD_R;
    s.lt = (int)(l * 200), s.rt = (int)(r * 200);
    s.sx = stick(g.leftThumbstick.xAxis.value), s.sy = stick(g.leftThumbstick.yAxis.value);
    s.cx = stick(g.rightThumbstick.xAxis.value), s.cy = stick(g.rightThumbstick.yAxis.value);
    return s;
}
static int is_sony(GCController* c) {
    return [c.productCategory hasPrefix:@"DualSense"] || [c.productCategory hasPrefix:@"DualShock"];
}

static void read_pad(int i, GCExtendedGamepad* g, int sony) {
    PadState s = pad_state(g, sony);
    if (i) others[i - 1] = s;
    else pad_host = s;
    static unsigned was[4];
    if (getenv("PADTEST") && was[i] != s.buttons) printf("[mac] pad %d buttons %04x stick %d,%d\n", i + 1, s.buttons, s.sx, s.sy);
    was[i] = s.buttons;
}

static void pad_added(GCController* c) {
    GCExtendedGamepad* g = c.extendedGamepad;
    printf("[mac] controller found: %s (%s)%s\n", c.vendorName.UTF8String ?: "?", c.productCategory.UTF8String ?: "?", g ? "" : ": not a full gamepad, ignored");
    if (!g) return;
    int i = 0;
    for (int k = 0; k < 4; k++) if (pad[k] == c) return;
    while (i < 4 && pad[i]) i++;
    if (i == 4) return;
    pad[i] = c;
    c.playerIndex = (GCControllerPlayerIndex)i;
    g.buttonMenu.preferredSystemGestureState = GCSystemGestureStateDisabled;       /* every press goes to the game */
    g.buttonOptions.preferredSystemGestureState = GCSystemGestureStateDisabled;
    if (i) plugged[i - 1] = 1;
    int sony = is_sony(c);
    g.valueChangedHandler = ^(GCExtendedGamepad* now, GCControllerElement* element) { read_pad(i, now, sony); };
    printf("[mac] it is player %d\n", i + 1);
}
static void pad_gone(GCController* c) {
    for (int i = 0; i < 4; i++)
        if (pad[i] == c) {
            pad[i] = nil;
            printf("[mac] controller of player %d disconnected\n", i + 1);
            if (i) { others[i - 1] = (PadState){0}; plugged[i - 1] = 0; }
            else pad_host = (PadState){0};
        }
}

#ifdef RUMBLE
static CHHapticEngine* engine[4];
static id<CHHapticPatternPlayer> shaker[4];
static GCController* shaken[4];
void plat_rumble(int port, int on) {
    if (getenv("NORUMBLE")) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        NSError* e = nil;
        if (!pad[port]) return;
        if (shaken[port] != pad[port]) {                   /* first use of this controller */
            shaken[port] = pad[port];
            shaker[port] = nil;
            engine[port] = [pad[port].haptics createEngineWithLocality:GCHapticsLocalityDefault];
            if (!engine[port]) { printf("[mac] controller %d offers no rumble\n", port + 1); return; }
            CHHapticEventParameter* full = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:0.8f];
            CHHapticEvent* hum = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:@[full] relativeTime:0 duration:10];
            CHHapticPattern* pattern = [[CHHapticPattern alloc] initWithEvents:@[hum] parameters:@[] error:&e];
            if (pattern && [engine[port] startAndReturnError:&e]) shaker[port] = [engine[port] createPlayerWithPattern:pattern error:&e];
            printf("[mac] rumble for controller %d: %s\n", port + 1, shaker[port] ? "ready" : e.localizedDescription.UTF8String ?: "failed");
        }
        if (on) [shaker[port] startAtTime:0 error:&e];
        else [shaker[port] stopAtTime:0 error:&e];
    });
}
#else
void plat_rumble(int port, int on) {}
#endif

/* ---------------------------------------------------------------- sound */
#include "sound_store.h"
static int out_silent;
static void more_sound(void* unused, AudioQueueRef q, AudioQueueBufferRef b) {
    store_take(b->mAudioData, (int)b->mAudioDataBytesCapacity / 4, out_silent);
    b->mAudioDataByteSize = b->mAudioDataBytesCapacity;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}
int plat_sound_open(int silent) {
        out_silent = silent;
        AudioStreamBasicDescription f = {0};
        f.mSampleRate = 32000;
        f.mFormatID = kAudioFormatLinearPCM;
        f.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        f.mBytesPerPacket = f.mBytesPerFrame = 4;
        f.mFramesPerPacket = 1, f.mChannelsPerFrame = 2, f.mBitsPerChannel = 16;
        AudioQueueRef q;
        OSStatus e = AudioQueueNewOutput(&f, more_sound, NULL, NULL, NULL, 0, &q);
        for (int i = 0; i < 3 && !e; i++) {        /* 3 x 10 ms */
            AudioQueueBufferRef b;
            if (!(e = AudioQueueAllocateBuffer(q, 1280, &b))) more_sound(NULL, q, b);
        }
        if (!e) e = AudioQueueStart(q, NULL);
        printf(e ? "[mac] no sound (error %d)\n" : "[mac] sound on\n", (int)e);
        return !e;
}
void plat_sound(const short* lr, int n) { store_put(lr, n); }
void plat_urgent(void) { pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); }

/* ---------------------------------------------------------------- start */
int main(int argc, char** argv) {
    @autoreleasepool {
        setvbuf(stdout, 0, _IOLBF, 0);
        char model[64] = "?", cpu[128] = "?";
        size_t n = sizeof model;
        sysctlbyname("hw.model", model, &n, 0, 0);
        n = sizeof cpu;
        sysctlbyname("machdep.cpu.brand_string", cpu, &n, 0, 0);
        printf("[mac] %s, %s, macOS %s\n", model, cpu, NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String);

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        boss = [Boss new];
        NSApp.delegate = boss;
        make_bar();
        rest_pointer();
        static id<NSObject> awake;                 /* no dimming, no slowing down while playing */
        awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical | NSActivityIdleDisplaySleepDisabled
                                                             reason:@"playing"];
        NSNotificationCenter* news = NSNotificationCenter.defaultCenter;
        [news addObserverForName:GCControllerDidConnectNotification object:nil queue:NSOperationQueue.mainQueue
                      usingBlock:^(NSNotification* note) { pad_added(note.object); }];
        [news addObserverForName:GCControllerDidDisconnectNotification object:nil queue:NSOperationQueue.mainQueue
                      usingBlock:^(NSNotification* note) { pad_gone(note.object); }];
        for (GCController* c in GCController.controllers) pad_added(c);
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        start_game(argc, argv);
        [NSApp run];
    }
    return 0;
}
