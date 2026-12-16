/* Production VIMSession / VIMMetalView / VIMInputCoalescer / Pause-Resume
 * mock-QMP unit tests. No VM launch, no host input injection. */
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#import "VIMMetalView.h"
#import "VIMSession.h"
#import "VIMMachine.h"
#import "VIMMenuController.h"
#import "VIMLibraryViewController.h"

static int gFailures = 0;

static void Expect(BOOL cond, int line, NSString *msg) {
    if (!cond) {
        fprintf(stderr, "FAIL (line %d): %s\n", line, msg.UTF8String);
        gFailures++;
    }
}
#define CHECK(cond, fmt, ...) Expect((cond), __LINE__, [NSString stringWithFormat:@fmt, ##__VA_ARGS__])

typedef void (^VIMTestReply)(NSError *error);

@interface VIMMockMachine : NSObject
@property(copy) NSString *guest;
@property BOOL windowsGuest;
@property BOOL preMetalGuest;
@property(copy) NSString *name;
@property(strong) NSURL *URL;
@property(copy) NSDictionary *configuration;
@property(copy) NSDictionary *editableConfiguration;
@property BOOL requiresInstallerDisplay;
@property CGFloat guestDisplayMaxWidth;
@end
@implementation VIMMockMachine
- (instancetype)init {
    if ((self = [super init])) {
        _name = @"InputTestVM";
        _guest = @"win7";
        _windowsGuest = YES;
        _URL = [NSURL fileURLWithPath:@"/tmp/vim-input-test-nonexistent.vintelmac"];
        _configuration = @{@"Identifier": @"test-session-input-vm", @"CPUCount": @4, @"MemoryMiB": @4096};
        _editableConfiguration = _configuration;
    }
    return self;
}
@end

@interface VIMMockTask : NSObject
@property(getter=isRunning) BOOL running;
@property int processIdentifier;
@end
@implementation VIMMockTask
@end

@interface VIMMockControl : NSObject
@property(copy) NSString *holdCommand;
@property(copy) VIMTestReply heldReply;
@property(strong) NSMutableArray<NSDictionary *> *commands;
@property(strong) NSArray *mockMice;
@property(copy) NSString *mockStatus;
- (void)replyWithError:(NSError *)error;
- (void)close;
@end
@implementation VIMMockControl
- (instancetype)init {
    if ((self = [super init])) {
        _commands = [NSMutableArray array];
        _mockStatus = @"running";
        _mockMice = @[
            @{@"index": @0, @"name": @"QEMU HID Mouse", @"absolute": @NO, @"current": @YES},
            @{@"index": @1, @"name": @"QEMU HID Tablet", @"absolute": @YES, @"current": @NO},
        ];
    }
    return self;
}
- (void)execute:(NSString *)command arguments:(NSDictionary *)arguments completion:(void (^)(id, NSError *))completion {
    [self.commands addObject:@{@"command": command ?: @"", @"arguments": arguments ?: @{}}];
    __weak VIMMockControl *weakSelf = self;
    NSString *statusAtRequest = self.mockStatus;
    VIMTestReply reply = ^(NSError *error) {
        id result = @{};
        if (!error) {
            if ([command isEqual:@"stop"]) weakSelf.mockStatus = @"paused";
            if ([command isEqual:@"cont"]) weakSelf.mockStatus = @"running";
            if ([command isEqual:@"query-status"]) result = @{@"status": statusAtRequest};
            if ([command isEqual:@"query-mice"] && weakSelf.mockMice) result = weakSelf.mockMice;
        }
        if (completion) completion(result, error);
    };
    if ([command isEqual:self.holdCommand]) {
        self.holdCommand = nil;
        self.heldReply = reply;
    } else {
        reply(nil);
    }
}
- (void)replyWithError:(NSError *)error {
    VIMTestReply reply = self.heldReply;
    self.heldReply = nil;
    CHECK(reply != nil, "Expected a delayed QMP reply");
    if (reply) reply(error);
}
- (void)close {}
@end

@interface VIMTestKeyWindow : NSWindow
@property(strong) NSScreen *mockScreen;
@property BOOL mockKey;
@end
@implementation VIMTestKeyWindow
- (NSScreen *)screen { return self.mockScreen ?: [super screen]; }
- (BOOL)isKeyWindow { return self.mockKey; }
@end

@interface VIMTestActiveMetalView : VIMMetalView
@property BOOL simulatedAppActive;
@end
@implementation VIMTestActiveMetalView
- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) _simulatedAppActive = YES;
    return self;
}
- (BOOL)canCaptureInput {
    return self.inputHandler && self.simulatedAppActive && self.window.isKeyWindow && !self.window.attachedSheet;
}
- (void)captureInput {
    if (self.window && (![self canCaptureInput] || self.window.firstResponder != self)) return;
    [self setValue:@YES forKey:@"inputCaptured"];
}
- (void)applyRelativeMouseWarpAndAssociation:(BOOL)relative {
    (void)relative;
}
@end

@interface VIMMetalView (SessionInputTestPrivate)
- (void)sendKey:(id)key down:(BOOL)down;
@end

@interface VIMSession (SessionInputTestPrivate)
- (void)installInputHandler;
- (void)installWindowControls:(BOOL)running;
- (void)refreshRunState;
- (void)retirePointerSelection;
- (void)selectPointerDevice;
- (void)cleanUp;
@end

static NSDictionary *KeyEvent(NSString *key, BOOL down) {
    return @{@"type": @"key", @"data": @{@"key": @{@"type": @"qcode", @"data": key}, @"down": @(down)}};
}

static NSDictionary *LeftButton(BOOL down) {
    return @{@"type": @"btn", @"data": @{@"button": @"left", @"down": @(down)}};
}

static void CheckFreshKey(VIMMetalView *view, VIMMockControl *control) {
    [control.commands removeAllObjects];
    [view sendKey:@"s" down:YES];
    [view sendKey:@"s" down:NO];
    CHECK(control.commands.count == 2 &&
          [control.commands[0][@"arguments"][@"events"] isEqual:@[KeyEvent(@"s", YES)]] &&
          [control.commands[1][@"arguments"][@"events"] isEqual:@[KeyEvent(@"s", NO)]],
          "Fresh key must reach QMP exactly once in each direction");
}

int main(void) { @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

    // --- H5: Fast-click down/up ordering & inputGeneration stale QMP callback retirement ---
    {
        VIMMockMachine *vm = [VIMMockMachine new];
        VIMTestKeyWindow *win = [[VIMTestKeyWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 480)
                                                                    styleMask:NSWindowStyleMaskTitled
                                                                      backing:NSBackingStoreBuffered defer:NO];
        win.mockKey = YES;
        VIMTestActiveMetalView *view = [[VIMTestActiveMetalView alloc] initWithFrame:NSMakeRect(0, 0, 640, 480)];
        view.relativeMouseSupported = YES;
        win.contentView = view;
        [win makeFirstResponder:view];

        VIMSession *session = [[VIMSession alloc] initWithWindow:win];
        win.windowController = session;
        VIMMockTask *task = [VIMMockTask new];
        task.running = YES;
        VIMMockControl *ctl = [VIMMockControl new];
        NSTextField *statusField = [NSTextField labelWithString:@"Running"];
        [session setValue:vm forKey:@"machine"];
        [session setValue:task forKey:@"task"];
        [session setValue:ctl forKey:@"control"];
        [session setValue:view forKey:@"displayView"];
        [session setValue:statusField forKey:@"status"];
        __weak VIMSession *weakSession = session;
        view.relativeMouseModeObserver = ^{
            [weakSession retirePointerSelection];
            [weakSession selectPointerDevice];
        };
        [session installInputHandler];
        [view captureInput];

        // 1) Release-only button-up must NOT trigger pointer device query
        [session setValue:@NO forKey:@"pointerDeviceSynced"];
        [ctl.commands removeAllObjects];
        view.inputHandler(@[LeftButton(NO)]);
        CHECK(ctl.commands.count == 1 &&
              [ctl.commands[0][@"command"] isEqual:@"input-send-event"] &&
              [ctl.commands[0][@"arguments"][@"events"] isEqual:@[LeftButton(NO)]],
              "Release-only button-up must skip query-mice and dispatch directly");

        // 2) Fast click (down + up while query-mice is pending) must preserve exact order
        [session setValue:@NO forKey:@"pointerDeviceSynced"];
        [ctl.commands removeAllObjects];
        ctl.holdCommand = @"query-mice";
        view.inputHandler(@[LeftButton(YES)]);
        view.inputHandler(@[LeftButton(NO)]);
        CHECK(ctl.commands.count == 1 && [ctl.commands[0][@"command"] isEqual:@"query-mice"],
              "Both down and up must wait behind pending query-mice");
        [ctl replyWithError:nil];
        CHECK(ctl.commands.count == 4 &&
              [ctl.commands[0][@"command"] isEqual:@"query-mice"] &&
              [ctl.commands[1][@"command"] isEqual:@"human-monitor-command"] &&
              [ctl.commands[2][@"arguments"][@"events"] isEqual:@[LeftButton(YES)]] &&
              [ctl.commands[3][@"arguments"][@"events"] isEqual:@[LeftButton(NO)]],
              "Fast click must deliver mouse_set, then btn down, then btn up in order");

        // 3) Pointer mode toggle increments inputGeneration and retires stale query-mice / mouse_set
        for (NSString *delayed in @[@"query-mice", @"human-monitor-command"]) {
            [session setValue:@NO forKey:@"pointerDeviceSynced"];
            [ctl.commands removeAllObjects];
            ctl.holdCommand = delayed;
            view.inputHandler(@[LeftButton(YES)]);
            CHECK(ctl.heldReply != nil, "Must defer %@ before pointer mode toggle", delayed);
            VIMTestReply staleReply = ctl.heldReply;
            ctl.heldReply = nil;
            view.relativeMouseMode = YES;
            NSUInteger countAfterToggle = ctl.commands.count;
            staleReply(nil);
            CHECK(ctl.commands.count == countAfterToggle,
                  "Stale %@ callback after pointer mode toggle must be retired", delayed);
            view.relativeMouseMode = NO;
        }

        // 4) Stale query-status callback after generation bump cannot overwrite state
        [ctl.commands removeAllObjects];
        ctl.mockStatus = @"running";
        ctl.holdCommand = @"query-status";
        [session refreshRunState];
        VIMTestReply staleStatusReply = ctl.heldReply;
        ctl.heldReply = nil;
        [session retirePointerSelection];
        [session setValue:@"paused" forKey:@"lastRunState"];
        staleStatusReply(nil);
        CHECK([[session valueForKey:@"lastRunState"] isEqual:@"paused"],
              "Stale query-status reply must not overwrite newer run state");
        [session setValue:@"running" forKey:@"lastRunState"];

        // 5) cleanUp retires in-flight query-mice so it cannot target a restarted session
        [session setValue:@NO forKey:@"pointerDeviceSynced"];
        ctl.holdCommand = @"query-mice";
        view.inputHandler(@[LeftButton(YES)]);
        task.running = NO;
        [session setValue:nil forKey:@"machine"];
        [session cleanUp];
        [session setValue:vm forKey:@"machine"];
        VIMMockControl *nextControl = [VIMMockControl new];
        [session setValue:nextControl forKey:@"control"];
        task.running = YES;
        [session installInputHandler];
        [ctl replyWithError:nil];
        CHECK(nextControl.commands.count == 0,
              "Previous pointer query cannot target a restarted guest after cleanUp");
        CheckFreshKey(view, nextControl);

        task.running = NO;
        [session setValue:nil forKey:@"task"];
        [session setValue:nil forKey:@"control"];
        win.contentView = nil;
        [win orderOut:nil];
    }

    if (gFailures > 0) {
        fprintf(stderr, "TOTAL FAILURES: %d\n", gFailures);
        return 1;
    }
    puts("PASS: app-session-input (H5 fast-click ordering & inputGeneration stale callback retirement)");
    return 0;
}}
