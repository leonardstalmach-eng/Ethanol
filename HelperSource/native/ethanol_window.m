// The Mac renderer window belongs to this process. Handle AppKit title
// changes so even the recurring diagnostic caption has a stable display name.
// Keep the one-second FPS sample available to Ethanol without touching game files.
#import <AppKit/AppKit.h>
#import <notify.h>
#import <objc/runtime.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>

// Only this already-running game needs a display name. Changing processName
// alone leaves the Dock using the Wine loader's file name. LaunchServices
// exposes this per-process operation as SPI. Resolve it optionally so a
// system without it still gets the icon, title and normal game startup.
static bool setGameDisplayName(void) {
    CFTypeRef (*currentProcess)(void) = dlsym(RTLD_DEFAULT, "_LSGetCurrentApplicationASN");
    OSStatus (*setItem)(int32_t, CFTypeRef, CFStringRef, CFTypeRef, CFDictionaryRef *) =
        dlsym(RTLD_DEFAULT, "_LSSetApplicationInformationItem");
    CFStringRef const *nameKey = dlsym(RTLD_DEFAULT, "_kLSDisplayNameKey");
    if (!currentProcess || !setItem || !nameKey || !*nameKey) return false;
    CFTypeRef process = currentProcess();
    const int32_t defaultSession = -2;
    return process && setItem(defaultSession, process, *nameKey, CFSTR("Ethanol"), NULL) == 0;
}

@interface EthanolGameWindow : NSObject
@end

@implementation EthanolGameWindow {
    NSHashTable<NSWindow *> *_windows;
    Class _rendererType;
    NSImage *_icon;
    NSImageView *_dockView;
    BOOL _named;
    int _meter;
    NSString *_request, *_ticket;
    NSArray<NSWindow *> *_parked;
}

- (instancetype)init {
    if ((self = [super init])) {
        _meter = -1;
        _windows = NSHashTable.weakObjectsHashTable;
        // Don't load AppKit into Wine's command-line helpers. These public
        // notifications arrive from AppKit when the game creates a window.
        NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
        for (NSString *name in @[@"NSWindowDidChangeScreenNotification", @"NSWindowDidBecomeKeyNotification",
                                  @"NSWindowDidChangeOcclusionStateNotification", @"NSWindowDidBecomeMainNotification"]) {
            [center addObserver:self selector:@selector(appeared:) name:name object:nil];
        }
        [center addObserver:self selector:@selector(prepareRenderer:) name:@"NSApplicationWillFinishLaunchingNotification" object:nil];
        [center addObserver:self selector:@selector(becameActive:) name:@"NSApplicationDidBecomeActiveNotification" object:nil];
        [center addObserver:self selector:@selector(closed:) name:@"NSWindowWillCloseNotification" object:nil];
    }
    return self;
}

// Wine may substitute a window snapshot for its application icon. Give the
// renderer a persistent tile and restore it on reactivation if necessary.
// Nothing here polls, activates the app, or changes the user's Dock settings.
- (void)updateDock {
    NSApplication *app = [NSClassFromString(@"NSApplication") sharedApplication];
    if (!app) return;
    if (!_named) {
        NSProcessInfo.processInfo.processName = @"Ethanol";
        _named = setGameDisplayName();
    }
    // Keep the launcher as the single Dock owner. The game is still a normal
    // interactive window and the launcher can bring it forward with Command-1.
    if (app.activationPolicy == NSApplicationActivationPolicyRegular) {
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
    }
    if (app.activationPolicy == NSApplicationActivationPolicyAccessory) return;
    if (!_icon) {
        NSString *path = NSProcessInfo.processInfo.environment[@"ETHANOL_DOCK_ICON"];
        if (!path.length) path = @"/Applications/Ethanol.app/Contents/Resources/AppIcon.icns";
        _icon = [[NSClassFromString(@"NSImage") alloc] initWithContentsOfFile:path];
        if (!_icon) return;
        _dockView = [NSClassFromString(@"NSImageView") imageViewWithImage:_icon];
        _dockView.imageScaling = NSImageScaleProportionallyUpOrDown;
        app.applicationIconImage = _icon;
    }
    NSDockTile *tile = app.dockTile;
    if (_dockView && (tile.contentView != _dockView || _dockView.image != _icon)) {
        _dockView.image = _icon;
        tile.contentView = _dockView;
        [tile display];
    }
}

- (void)becameActive:(NSNotification *)event {
    if (NSThread.isMainThread && _windows.count) [self updateDock];
}

// Install only on Wine's window class inside this renderer. AppKit already
// observes these windows, so leave the individual KVO subclasses intact.
// Formatting the caption before it reaches AppKit avoids a one-frame flash
// of telemetry on every refresh. Only tracked game windows use the formatter.
- (void)prepareRenderer:(NSNotification *)event {
    if (!NSThread.isMainThread) return;
    if (!_rendererType) {
#ifdef ETHANOL_WINDOW_TEST
        Class base = NSClassFromString(@"TestGameWindow");
#else
        Class base = NSClassFromString(@"WineWindow");
#endif
        if (!base) return;
        SEL setter = @selector(setTitle:);
        Method method = class_getInstanceMethod(base, setter);
        if (!method) return;
        void (*setBaseTitle)(NSWindow *, SEL, NSString *) = (void *)method_getImplementation(method);
        IMP caption = imp_implementationWithBlock(^(NSWindow *game, NSString *value) {
            if (NSThread.isMainThread) {
                if ([self->_windows containsObject:game]) {
                    value = [self displayTitle:value];
                    if ([value isEqualToString:game.title]) return;
                } else if ([value isEqualToString:@"Americas"] && !game.title.length &&
                           game.frame.size.width >= 480 && game.frame.size.height >= 270) {
                    // The initial caption may be submitted before the first
                    // screen notification. Keep it out of the window server.
                    value = @"Ethanol";
                }
            }
            setBaseTitle(game, setter, value);
        });
        // class_replaceMethod adds an override if the original was inherited.
        // Never change NSWindow or shared AppKit methods.
        class_replaceMethod(base, setter, caption, method_getTypeEncoding(method));
        _rendererType = base;
    }
}

// The renderer is a Dock accessory. Hiding NSRunningApplication can be a
// no-op for accessories, so order only our own tracked game windows out.
// Restore on a cancelled request or a dead launcher, even after a long stop.
- (void)restoreStory {
    if (!_parked.count) return;
    NSArray *parked = _parked;
    _parked = nil;
    for (NSWindow *game in parked) {
        if ([_windows containsObject:game]) [game makeKeyAndOrderFront:nil];
    }
    NSString *wake = [NSString stringWithContentsOfFile:[_request stringByAppendingPathExtension:@"wake"]
                                               encoding:NSUTF8StringEncoding error:nil];
    if (![wake isEqualToString:[@"show " stringByAppendingString:_ticket]]) return;
    int pid = 0, parent = 0;
    NSWorkspace *workspace = [NSClassFromString(@"NSWorkspace") sharedWorkspace];
    if (sscanf(_ticket.UTF8String, "%d %d", &pid, &parent) == 2 && pid == getpid() &&
        workspace.frontmostApplication.processIdentifier == parent) {
        NSApplication *app = [NSClassFromString(@"NSApplication") sharedApplication];
        if (@available(macOS 14.0, *)) [app activate];
    }
}

- (void)checkStory:(NSString *)ticket {
    if (!_parked.count || ![_ticket isEqualToString:ticket]) return;
    NSString *current = [NSString stringWithContentsOfFile:_request encoding:NSUTF8StringEncoding error:nil];
    if (![current isEqualToString:ticket] || ![self launcherAlive:ticket]) {
        [self restoreStory];
        return;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        [self checkStory:ticket];
    });
}

- (BOOL)launcherAlive:(NSString *)ticket {
    int pid = 0, parent = 0;
    return ticket.length && sscanf(ticket.UTF8String, "%d %d", &pid, &parent) == 2 &&
           pid == getpid() && parent > 1 && kill(parent, 0) == 0;
}

- (void)updateStory {
    NSString *ticket = [NSString stringWithContentsOfFile:_request encoding:NSUTF8StringEncoding error:nil];
    if (![self launcherAlive:ticket]) { [self restoreStory]; return; }
    if ([_ticket isEqualToString:ticket] && _parked.count) return;
    [self restoreStory];
    _ticket = ticket;
    NSMutableArray *parked = [NSMutableArray array];
    for (NSWindow *game in _windows.allObjects) {
        if (!game.isVisible || game.isMiniaturized) continue;
        [parked addObject:game];
        [game orderOut:nil];
    }
    if (!parked.count) return;
    _parked = parked;
    [self checkStory:ticket];
    if (!_parked.count) return;
    for (NSWindow *game in parked) if (game.isVisible) { [self restoreStory]; return; }
    if (![ticket writeToFile:[_request stringByAppendingPathExtension:@"hidden"]
                atomically:YES encoding:NSUTF8StringEncoding error:nil]) [self restoreStory];
}

- (void)listenForStory {
    if (_request) return;
    const char *path = getenv("ETHANOL_STORY_HOLD");
    if (!path || *path != '/') return;
    _request = [NSString stringWithUTF8String:path];
    NSString *key = [NSString stringWithFormat:@"user.uid.%u.org.ethanol.%@", getuid(), _request.lastPathComponent];
    int token;
    notify_register_dispatch(key.UTF8String, &token, dispatch_get_main_queue(), ^(int ignored) { (void)ignored;
        [self updateStory];
    });
}

- (void)appeared:(NSNotification *)event {
    NSWindow *window = event.object;
    [self prepareRenderer:event];
    if (!NSThread.isMainThread || !_rendererType || ![window isKindOfClass:NSClassFromString(@"NSWindow")] ||
        window.frame.size.width < 480 || window.frame.size.height < 270) return;
    if (![window isKindOfClass:_rendererType] || [_windows containsObject:window]) return;
    NSString *title = window.title;
    if (title.length && ![title isEqualToString:@"Ethanol"] && ![title isEqualToString:@"Americas"] && ![title isEqualToString:@"VODKA"] &&
        ![title containsString:@" | VODKA "]) return;
    [_windows addObject:window];
    [self listenForStory];
    if (title.length) window.title = title;
    [self updateDock];
}

- (void)closed:(NSNotification *)event {
    if (NSThread.isMainThread) [_windows removeObject:event.object];
}

- (void)publish:(unsigned)fps {
    if (_meter < 0) {
        NSString *name = [NSString stringWithFormat:@"user.uid.%u.org.ethanol.fps.%d", getuid(), getpid()];
        int token;
        if (notify_register_check(name.UTF8String, &token) != NOTIFY_STATUS_OK) return;
        _meter = token;
    }
    // One monotonic timestamp in milliseconds, followed by 10 bits for FPS.
    uint64_t stamp = NSProcessInfo.processInfo.systemUptime * 1000;
    notify_set_state(_meter, (stamp << 10) | fps);
}

- (NSString *)displayTitle:(NSString *)caption {
    if (!caption.length) return caption;
    NSRange suffix = [caption rangeOfString:@" | VODKA " options:NSBackwardsSearch];
    if (suffix.location != NSNotFound) {
        const char *sample = [caption substringFromIndex:NSMaxRange(suffix)].UTF8String;
        unsigned fps, draws;
        double ms;
        int end = 0;
        if (sample && sscanf(sample, "%3u fps %lf ms/frame %u draws/frame%n", &fps, &ms, &draws, &end) == 3 &&
            end > 0 && !sample[end] && isfinite(ms) && ms > 0 && fps <= 999) [self publish:fps];
    } else if (![caption isEqualToString:@"Americas"] && ![caption isEqualToString:@"VODKA"]) {
        return caption; // Leave dialogs and other windows alone.
    }
    return @"Ethanol";
}
@end

#ifndef ETHANOL_WINDOW_TEST
__attribute__((constructor)) static void startEthanolWindow(int argc, char **argv) {
    // Limit this to Ethanol's renderer, excluding servers, setup, and menu processes.
    if (!getprogname() || !strstr(getprogname(), "wine")) return;
    for (int i = 1; i < argc; ++i) {
        size_t length = strlen(argv[i]);
        if (length < 9 || strcasecmp(argv[i] + length - 9, "vodka.exe")) continue;
        if (length > 9 && argv[i][length-10] != '/' && argv[i][length-10] != '\\') continue;
        @autoreleasepool {
            static EthanolGameWindow *observer;
            if (!observer) observer = [EthanolGameWindow new];
        }
        break;
    }
}
#endif
