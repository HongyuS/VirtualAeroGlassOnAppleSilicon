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

        // 6) H9+H5 integration: pending coalesced abs + fast click while query-mice is pending
        {
            VIMInputCoalescer *sessionCoalescer = [session valueForKey:@"inputCoalescer"];
            [sessionCoalescer reset];
            __block NSTimeInterval t = 100.0;
            sessionCoalescer.clockProvider = ^{ return t; };
            sessionCoalescer.minDispatchInterval = 0.008;
            [session setValue:@NO forKey:@"pointerDeviceSynced"];
            [nextControl.commands removeAllObjects];
            nextControl.mockMice = ctl.mockMice;
            // First abs dispatches immediately
            view.inputHandler(@[
                @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @100}},
                @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @200}},
            ]);
            // Second abs within interval buffers in coalescer
            t += 0.001;
            view.inputHandler(@[
                @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @777}},
                @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @888}},
            ]);
            CHECK(sessionCoalescer.hasPendingPointerMove, "Rapid second abs must buffer in session coalescer");
            nextControl.holdCommand = @"query-mice";
            view.inputHandler(@[LeftButton(YES)]);
            view.inputHandler(@[LeftButton(NO)]);
            [nextControl replyWithError:nil];
            // Expect: [0] initial abs, [1] query-mice, [2] mouse_set, [3] [abs(777,888), btn down], [4] [btn up]
            CHECK(nextControl.commands.count == 5 &&
                  [nextControl.commands[1][@"command"] isEqual:@"query-mice"] &&
                  [nextControl.commands[2][@"command"] isEqual:@"human-monitor-command"] &&
                  [nextControl.commands[3][@"arguments"][@"events"] count] == 3 &&
                  [nextControl.commands[3][@"arguments"][@"events"][0][@"data"][@"value"] isEqual:@777] &&
                  [nextControl.commands[3][@"arguments"][@"events"][2] isEqual:LeftButton(YES)] &&
                  [nextControl.commands[4][@"arguments"][@"events"] isEqual:@[LeftButton(NO)]] &&
                  sessionCoalescer.inFlightCount == 0 && !sessionCoalescer.hasPendingPointerMove,
                  "Pending coalesced abs must flush strictly before fast click behind pointer sync");

            // 7) diagnosticInputObserver bypass: every rapid abs event must dispatch 1:1 immediately
            [nextControl.commands removeAllObjects];
            // Seed a pending normal AppKit abs move first
            t += 0.020;
            view.inputHandler(@[
                @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @10}},
                @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @20}},
            ]);
            t += 0.001;
            view.inputHandler(@[
                @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @30}},
                @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @40}},
            ]);
            CHECK(sessionCoalescer.hasPendingPointerMove && nextControl.commands.count == 1,
                  "Normal AppKit abs move buffers prior to diagnostic burst");
            __block NSUInteger observerReplies = 0;
            void (^diagObserver)(CFTimeInterval, NSError *) = ^(CFTimeInterval queued, NSError *err) {
                (void)queued; (void)err;
                observerReplies++;
            };
            for (int i = 0; i < 50; i++) {
                t += 0.0005;
                view.diagnosticInputObserver = diagObserver;
                view.inputHandler(@[
                    @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @(1000 + i)}},
                    @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @(2000 + i)}},
                ]);
                view.diagnosticInputObserver = nil;
            }
            // Commands: 1 initial normal + 1 flushed pending normal + 50 diagnostic = 52
            CHECK(observerReplies == 50 && nextControl.commands.count == 52 && !sessionCoalescer.hasPendingPointerMove,
                  "diagnosticInputObserver must bypass coalescing 1:1 (replies=%lu cmds=%lu)",
                  (unsigned long)observerReplies, (unsigned long)nextControl.commands.count);
        }

        task.running = NO;
        [session setValue:nil forKey:@"task"];
        [session setValue:nil forKey:@"control"];
        win.contentView = nil;
        [win orderOut:nil];
    }

    // --- H9: VIMInputCoalescer unit tests + 10,000-event stress burst ---
    {
        __block NSTimeInterval mockNow = 100.0;
        NSMutableArray<NSArray<NSDictionary *> *> *batches = [NSMutableArray array];
        NSMutableArray<void (^)(void)> *pendingDone = [NSMutableArray array];

        VIMInputCoalescer *coalescer = [VIMInputCoalescer new];
        coalescer.minDispatchInterval = 0.008;
        coalescer.clockProvider = ^NSTimeInterval { return mockNow; };
        coalescer.dispatchHandler = ^(NSArray<NSDictionary *> *evBatch, void (^done)(void)) {
            [batches addObject:evBatch];
            [pendingDone addObject:[done copy]];
        };

        // 1) Pure abs moves coalesce cleanly while in-flight / within interval
        [coalescer enqueueEvents:@[
            @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @100}},
            @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @200}},
        ]];
        CHECK(batches.count == 1 && coalescer.inFlightCount == 1,
              "First abs move must dispatch immediately (batches=%lu inFlight=%lu)",
              (unsigned long)batches.count, (unsigned long)coalescer.inFlightCount);

        for (int i = 1; i <= 100; i++) {
            mockNow += 0.0005;
            [coalescer enqueueEvents:@[
                @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @(100 + i)}},
                @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @(200 + i * 2)}},
            ]];
        }
        CHECK(batches.count == 1 && coalescer.hasPendingPointerMove,
              "100 high-frequency abs moves while in-flight must coalesce into 1 pending move");

        mockNow += 0.020;
        void (^done1)(void) = pendingDone.firstObject;
        [pendingDone removeObjectAtIndex:0];
        done1();
        CHECK(batches.count == 2 &&
              [batches[1][0][@"data"][@"value"] isEqual:@200] &&
              [batches[1][1][@"data"][@"value"] isEqual:@400],
              "Coalesced abs move must flush latest coordinates (200, 400)");
        pendingDone.firstObject();
        [pendingDone removeAllObjects];
        CHECK(coalescer.inFlightCount == 0 && !coalescer.hasPendingPointerMove, "Coalescer idle after drain");

        // 2) Pure rel moves accumulate dx/dy without loss
        [batches removeAllObjects];
        mockNow += 0.020;
        [coalescer enqueueEvents:@[
            @{@"type": @"rel", @"data": @{@"axis": @"x", @"value": @5}},
            @{@"type": @"rel", @"data": @{@"axis": @"y", @"value": @-3}},
        ]];
        CHECK(batches.count == 1 && coalescer.inFlightCount == 1, "First rel move dispatches immediately");
        for (int i = 0; i < 50; i++) {
            mockNow += 0.0005;
            [coalescer enqueueEvents:@[
                @{@"type": @"rel", @"data": @{@"axis": @"x", @"value": @2}},
                @{@"type": @"rel", @"data": @{@"axis": @"y", @"value": @1}},
            ]];
        }
        CHECK(batches.count == 1 && coalescer.hasPendingPointerMove, "50 rapid rel moves accumulate while in-flight");
        mockNow += 0.020;
        void (^relDone1)(void) = pendingDone.firstObject;
        [pendingDone removeObjectAtIndex:0];
        relDone1();
        CHECK(batches.count == 2 &&
              [batches[1][0][@"data"][@"value"] isEqual:@100] &&
              [batches[1][1][@"data"][@"value"] isEqual:@50],
              "Accumulated rel dx/dy must be lossless (100, 50)");
        pendingDone.firstObject();
        [pendingDone removeAllObjects];

        // 3) Discrete event barrier (btn / key / wheel)
        [batches removeAllObjects];
        mockNow += 0.020;
        [coalescer enqueueEvents:@[
            @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @10}},
            @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @10}},
        ]];
        [coalescer enqueueEvents:@[
            @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @500}},
            @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @600}},
        ]];
        [coalescer enqueueEvents:@[
            @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @777}},
            @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @888}},
        ]];
        [coalescer enqueueEvents:@[LeftButton(YES)]];
        CHECK(batches.count == 2 && !coalescer.hasPendingPointerMove && batches[1].count == 3 &&
              [batches[1][0][@"data"][@"value"] isEqual:@777] &&
              [batches[1][1][@"data"][@"value"] isEqual:@888] &&
              [batches[1][2][@"type"] isEqual:@"btn"],
              "Flushed abs(777,888) must strictly precede btn(left)");

        [coalescer enqueueEvents:@[
            @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @111}},
            @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @222}},
        ]];
        [coalescer enqueueEvents:@[KeyEvent(@"a", YES)]];
        CHECK(batches.count == 3 &&
              [batches[2][0][@"data"][@"value"] isEqual:@111] &&
              [batches[2][1][@"data"][@"value"] isEqual:@222] &&
              [batches[2][2][@"type"] isEqual:@"key"],
              "Flushed abs(111,222) must strictly precede key event");

        [coalescer enqueueEvents:@[
            @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @333}},
            @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @444}},
        ]];
        [coalescer enqueueEvents:@[@{@"type": @"btn", @"data": @{@"button": @"wheel-down", @"down": @YES}}]];
        CHECK(batches.count == 4 &&
              [batches[3][0][@"data"][@"value"] isEqual:@333] &&
              [batches[3][1][@"data"][@"value"] isEqual:@444] &&
              [batches[3][2][@"data"][@"button"] isEqual:@"wheel-down"],
              "Flushed abs(333,444) must strictly precede wheel event");

        // 4) Main-thread affinity enforcement across all 4 entrypoints
        __block NSInteger bgCaught = 0;
        dispatch_semaphore_t bgSem = dispatch_semaphore_create(0);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            @try { (void)coalescer.hasPendingPointerMove; } @catch (NSException *ex) {
                if ([ex.name isEqualToString:NSInternalInconsistencyException]) bgCaught++;
            }
            @try { [coalescer enqueueEvents:@[]]; } @catch (NSException *ex) {
                if ([ex.name isEqualToString:NSInternalInconsistencyException]) bgCaught++;
            }
            @try { [coalescer flushNow]; } @catch (NSException *ex) {
                if ([ex.name isEqualToString:NSInternalInconsistencyException]) bgCaught++;
            }
            @try { [coalescer reset]; } @catch (NSException *ex) {
                if ([ex.name isEqualToString:NSInternalInconsistencyException]) bgCaught++;
            }
            dispatch_semaphore_signal(bgSem);
        });
        dispatch_semaphore_wait(bgSem, DISPATCH_TIME_FOREVER);
        CHECK(bgCaught == 4, "VIMInputCoalescer must assert main thread across all 4 entrypoints (caught=%ld)", (long)bgCaught);

        // 5) 10,000-event interleaved stress burst (abs + rel + btn + key + wheel + flushNow)
        __block NSTimeInterval stressNow = 200.0;
        NSMutableArray<NSDictionary *> *emitted = [NSMutableArray array];
        NSMutableArray<void (^)(void)> *stressDone = [NSMutableArray array];
        VIMInputCoalescer *sc = [VIMInputCoalescer new];
        sc.minDispatchInterval = 0.008;
        sc.clockProvider = ^NSTimeInterval { return stressNow; };
        sc.dispatchHandler = ^(NSArray<NSDictionary *> *evBatch, void (^done)(void)) {
            [emitted addObjectsFromArray:evBatch];
            [stressDone addObject:[done copy]];
        };

        int64_t expectedRelX = 0, expectedRelY = 0;
        int64_t lastAbsX = -1, lastAbsY = -1;
        BOOL haveAbs = NO;
        NSUInteger discreteSent = 0;
        for (int i = 0; i < 10000; i++) {
            stressNow += (i % 20 == 0) ? 0.010 : 0.0004;
            int kind = i % 11;
            if (kind < 4) {
                lastAbsX = (i * 37) % 32768;
                lastAbsY = (i * 53) % 32768;
                haveAbs = YES;
                [sc enqueueEvents:@[
                    @{@"type": @"abs", @"data": @{@"axis": @"x", @"value": @(lastAbsX)}},
                    @{@"type": @"abs", @"data": @{@"axis": @"y", @"value": @(lastAbsY)}},
                ]];
            } else if (kind < 8) {
                int64_t dx = (i % 2 == 0) ? ((i % 7) + 1) : -((i % 5) + 1);
                int64_t dy = (i % 3 == 0) ? -2 : 3;
                expectedRelX += dx;
                expectedRelY += dy;
                [sc enqueueEvents:@[
                    @{@"type": @"rel", @"data": @{@"axis": @"x", @"value": @(dx)}},
                    @{@"type": @"rel", @"data": @{@"axis": @"y", @"value": @(dy)}},
                ]];
            } else if (kind == 8) {
                BOOL down = ((i / 11) % 2 == 0);
                [sc enqueueEvents:@[LeftButton(down)]];
                discreteSent++;
                if (haveAbs && emitted.count > 0) {
                    int64_t seenX = -1, seenY = -1;
                    for (NSInteger j = (NSInteger)emitted.count - 2; j >= 0; j--) {
                        NSDictionary *cev = emitted[(NSUInteger)j];
                        if ([cev[@"type"] isEqual:@"abs"]) {
                            if (seenX < 0 && [cev[@"data"][@"axis"] isEqual:@"x"]) seenX = [cev[@"data"][@"value"] longLongValue];
                            if (seenY < 0 && [cev[@"data"][@"axis"] isEqual:@"y"]) seenY = [cev[@"data"][@"value"] longLongValue];
                            if (seenX >= 0 && seenY >= 0) break;
                        }
                    }
                    CHECK(seenX == lastAbsX && seenY == lastAbsY,
                          "Stress pre-btn abs mismatch at %d: (%lld,%lld) != (%lld,%lld)",
                          i, seenX, seenY, lastAbsX, lastAbsY);
                }
            } else if (kind == 9) {
                [sc enqueueEvents:@[KeyEvent(@"a", YES)]];
                discreteSent++;
            } else {
                [sc enqueueEvents:@[@{@"type": @"btn", @"data": @{@"button": @"wheel-down", @"down": @YES}}]];
                discreteSent++;
            }
            if (i % 5 == 0 && stressDone.count > 0) {
                void (^d)(void) = stressDone.firstObject;
                [stressDone removeObjectAtIndex:0];
                d();
            }
        }
        [sc flushNow];
        stressNow += 0.050;
        while (stressDone.count > 0) {
            void (^d)(void) = stressDone.firstObject;
            [stressDone removeObjectAtIndex:0];
            d();
        }
        [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
        int64_t gotRelX = 0, gotRelY = 0;
        NSUInteger gotDiscrete = 0;
        for (NSDictionary *cev in emitted) {
            if ([cev[@"type"] isEqual:@"rel"]) {
                if ([cev[@"data"][@"axis"] isEqual:@"x"]) gotRelX += [cev[@"data"][@"value"] longLongValue];
                else gotRelY += [cev[@"data"][@"value"] longLongValue];
            } else if (![cev[@"type"] isEqual:@"abs"]) {
                gotDiscrete++;
            }
        }
        CHECK(gotRelX == expectedRelX && gotRelY == expectedRelY,
              "10k coalescer stress dropped rel delta: got (%lld,%lld) expected (%lld,%lld)",
              gotRelX, gotRelY, expectedRelX, expectedRelY);
        CHECK(gotDiscrete == discreteSent && sc.inFlightCount == 0 && !sc.hasPendingPointerMove &&
              [sc valueForKey:@"flushTimer"] == nil,
              "10k coalescer stress dangling state after flush+drain");
    }

    if (gFailures > 0) {
        fprintf(stderr, "TOTAL FAILURES: %d\n", gFailures);
        return 1;
    }
    puts("PASS: app-session-input (H5 fast-click ordering, H9 VIMInputCoalescer 10k stress & diagnostic bypass)");
    return 0;
}}
