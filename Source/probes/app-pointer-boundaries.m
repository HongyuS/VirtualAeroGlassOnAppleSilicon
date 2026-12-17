/* Exercise the actual view's coordinate/filter path, without posting host
 * input, starting a VM, installing an event tap, or requesting permissions.
 * Key/capture state is supplied explicitly; this is not an AppKit focus test. */
#import "VIMMetalView.h"
#import "VIMWindowGeometry.h"
#import <QuartzCore/QuartzCore.h>
@interface VIMMetalView (ReleaseShortcutFixture)
- (void)routeCapturedKey:(NSEvent *)event;
- (void)recordCompletedFrameAt:(CFTimeInterval)now;
@end
@interface PointerWindow : NSWindow
@property BOOL fixtureKey;
@property NSUInteger makeKeyAndOrderFrontCount;
@end
@implementation PointerWindow
- (BOOL)isKeyWindow {return self.fixtureKey;}
- (void)makeKeyAndOrderFront:(id)sender {(void)sender;self.makeKeyAndOrderFrontCount++;}
@end
@interface OtherMouseEvent : NSEvent
@property NSEventType mockType;
@property NSPoint mockLocation;
@property NSInteger mockButtonNumber;
@property(weak) NSWindow *mockWindow;
@end
@implementation OtherMouseEvent
- (NSEventType)type {return self.mockType;}
- (NSPoint)locationInWindow {return self.mockLocation;}
- (NSInteger)buttonNumber {return self.mockButtonNumber;}
- (NSWindow *)window {return self.mockWindow;}
@end
@interface MockRefreshScreen : NSScreen
@property NSInteger mockMaxFPS;
@property NSTimeInterval mockMinInterval;
@end
@implementation MockRefreshScreen
- (NSInteger)maximumFramesPerSecond {return self.mockMaxFPS;}
- (NSTimeInterval)minimumRefreshInterval {return self.mockMinInterval;}
- (NSDictionary<NSDeviceDescriptionKey, id> *)deviceDescription {return @{};}
@end
static NSEvent *Mouse(VIMMetalView *view,NSWindow *window,NSEventType type,NSPoint point)
{
    return [NSEvent mouseEventWithType:type location:[view convertPoint:point toView:nil]
        modifierFlags:0 timestamp:0 windowNumber:window.windowNumber context:nil
        eventNumber:1 clickCount:1 pressure:0];
}
static NSEvent *OtherMouse(VIMMetalView *view,NSWindow *window,NSEventType type,NSPoint point,NSInteger buttonNumber)
{
    OtherMouseEvent *e=[OtherMouseEvent new];
    e.mockType=type;
    e.mockLocation=[view convertPoint:point toView:nil];
    e.mockWindow=window;
    e.mockButtonNumber=buttonNumber;
    return e;
}
int main(void) {@autoreleasepool {
    [NSApplication sharedApplication];[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    PointerWindow *window=[[PointerWindow alloc]initWithContentRect:NSMakeRect(0,0,200,150)
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    PointerWindow *other=[[PointerWindow alloc]initWithContentRect:NSMakeRect(0,0,200,150)
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    VIMMetalView *view=[[VIMMetalView alloc]initWithFrame:NSMakeRect(20,30,100,80)];
    [window.contentView addSubview:view];window.fixtureKey=YES;
    CALayer *presentation=[view valueForKey:@"presentationLayer"];
    presentation.frame=CGRectMake(10,5,80,50); // Include real letterbox margins.
    NSMutableArray *events=[NSMutableArray array];
    NSMutableArray<NSArray *> *batches=[NSMutableArray array];
    view.inputHandler=^(NSArray *batch){[batches addObject:batch];[events addObjectsFromArray:batch];};
    [view mouseMoved:Mouse(view,window,NSEventTypeMouseMoved,NSMakePoint(50,30))];
    NSCAssert(events.count==2,@"An inside hover must reach the guest");
    NSCAssert([events[0][@"data"][@"value"] intValue]==16383&&
              [events[1][@"data"][@"value"] intValue]==16383,@"Map through the actual presentation rectangle");
    [events removeAllObjects];[batches removeAllObjects];
    const NSPoint outside[]={{-1,30},{101,30},{50,-1},{50,81},{5,30},{95,30}};
    for(unsigned i=0;i<sizeof(outside)/sizeof(*outside);++i){
        [view mouseMoved:Mouse(view,window,NSEventTypeMouseMoved,outside[i])];
        [view mouseDragged:Mouse(view,window,NSEventTypeLeftMouseDragged,outside[i])];
        [view mouseDown:Mouse(view,window,NSEventTypeLeftMouseDown,outside[i])];
    }
    NSCAssert(!events.count,@"Outside hovers, uncaptured drags and letterbox clicks must not become edge motion");
    window.fixtureKey=NO;
    [view mouseMoved:Mouse(view,window,NSEventTypeMouseMoved,NSMakePoint(50,30))];
    NSCAssert(!events.count&&window.makeKeyAndOrderFrontCount==0,@"Background hovers must not enter the guest or activate window");
    // U22: Inactive-window click-through activates window and emits [abs_x, abs_y, btn] in ONE atomic batch!
    [view mouseDown:Mouse(view,window,NSEventTypeLeftMouseDown,NSMakePoint(5,30))];
    NSCAssert(!events.count&&window.makeKeyAndOrderFrontCount==0,@"Inactive letterbox click must not emit or click-through");
    [view mouseDown:Mouse(view,window,NSEventTypeLeftMouseDown,NSMakePoint(50,30))];
    NSCAssert(window.makeKeyAndOrderFrontCount==1,@"Inactive inside click must call makeKeyAndOrderFront:");
    NSCAssert(batches.count==1&&events.count==3,
              @"Inactive click-through must emit [abs_x, abs_y, btn] in ONE atomic batch (batches=%lu events=%lu)",
              (unsigned long)batches.count,(unsigned long)events.count);
    NSCAssert([events[0][@"type"] isEqual:@"abs"]&&[events[0][@"data"][@"axis"] isEqual:@"x"]&&[events[0][@"data"][@"value"] intValue]==16383&&
              [events[1][@"type"] isEqual:@"abs"]&&[events[1][@"data"][@"axis"] isEqual:@"y"]&&[events[1][@"data"][@"value"] intValue]==16383&&
              [events[2][@"type"] isEqual:@"btn"]&&[events[2][@"data"][@"button"] isEqual:@"left"]&&[events[2][@"data"][@"down"] boolValue],
              @"Inactive click-through batch must position cursor before pressing button");
    [events removeAllObjects];[batches removeAllObjects];
    window.fixtureKey=YES;
    [view mouseMoved:Mouse(view,other,NSEventTypeMouseMoved,NSMakePoint(50,30))];
    NSCAssert(!events.count,@"Foreign-window hovers must not enter the guest");
    // U22: Side mouse buttons (2 -> middle, 3 -> side, 4 -> extra; >4 ignored).
    NSArray<NSArray *> *otherButtons=@[@[@2,@"middle"],@[@3,@"side"],@[@4,@"extra"]];
    for(NSArray *spec in otherButtons) {
        NSInteger num=[spec[0] integerValue];
        NSString *expected=spec[1];
        [events removeAllObjects];[batches removeAllObjects];
        [view otherMouseDown:OtherMouse(view,window,NSEventTypeOtherMouseDown,NSMakePoint(50,30),num)];
        NSCAssert(batches.count==1&&events.count==3&&
                  [events[0][@"type"] isEqual:@"abs"]&&[events[1][@"type"] isEqual:@"abs"]&&
                  [events[2][@"type"] isEqual:@"btn"]&&[events[2][@"data"][@"button"] isEqual:expected]&&
                  [events[2][@"data"][@"down"] boolValue],
                  @"otherMouseDown buttonNumber=%ld must emit atomic [abs,abs,%@ down]",(long)num,expected);
        [events removeAllObjects];[batches removeAllObjects];
        [view otherMouseUp:OtherMouse(view,window,NSEventTypeOtherMouseUp,NSMakePoint(50,30),num)];
        NSCAssert(batches.count==1&&events.count==3&&
                  [events[2][@"type"] isEqual:@"btn"]&&[events[2][@"data"][@"button"] isEqual:expected]&&
                  ![events[2][@"data"][@"down"] boolValue],
                  @"otherMouseUp buttonNumber=%ld must emit atomic [abs,abs,%@ up]",(long)num,expected);
    }
    [events removeAllObjects];[batches removeAllObjects];
    [view otherMouseDown:OtherMouse(view,window,NSEventTypeOtherMouseDown,NSMakePoint(50,30),5)];
    [view otherMouseUp:OtherMouse(view,window,NSEventTypeOtherMouseUp,NSMakePoint(50,30),5)];
    [view otherMouseDown:OtherMouse(view,window,NSEventTypeOtherMouseDown,NSMakePoint(50,30),99)];
    NSCAssert(!events.count,@"Unknown mouse button numbers >4 must be ignored gracefully");
    [events removeAllObjects];[batches removeAllObjects];
    [view setValue:@YES forKey:@"inputCaptured"]; // No tap/AX prompt in this fixture.
    [view mouseMoved:Mouse(view,window,NSEventTypeMouseMoved,NSMakePoint(200,-10))];
    NSCAssert(!events.count,@"Capture must not admit outside ordinary hover");
    [view mouseDragged:Mouse(view,window,NSEventTypeLeftMouseDragged,NSMakePoint(200,-10))];
    NSCAssert(events.count==2&&[events[0][@"data"][@"value"] intValue]==32767&&
              [events[1][@"data"][@"value"] intValue]==32767,@"A captured drag must still clamp to the boundary");
    [events removeAllObjects];
    [view mouseUp:Mouse(view,window,NSEventTypeLeftMouseUp,NSMakePoint(200,-10))];
    NSCAssert(events.count==1&&[events[0][@"data"][@"button"] isEqual:@"left"]&&
              ![events[0][@"data"][@"down"] boolValue],@"Outside release must not leave a button held");
    [view setValue:@NO forKey:@"inputCaptured"];
    NSEvent *(^modifiers)(NSEventModifierFlags)=^NSEvent *(NSEventModifierFlags flags){
        return [NSEvent keyEventWithType:NSEventTypeFlagsChanged location:NSZeroPoint modifierFlags:flags
            timestamp:0 windowNumber:window.windowNumber context:nil characters:@"" charactersIgnoringModifiers:@""
            isARepeat:NO keyCode:58];
    };
    NSCAssert(view.releaseWithControlOption,@"The default release shortcut is Control–Option");
    [view setValue:@YES forKey:@"inputCaptured"];
    [view routeCapturedKey:modifiers(NSEventModifierFlagCommand|NSEventModifierFlagOption)];
    [view routeCapturedKey:modifiers(NSEventModifierFlagCommand)];
    NSCAssert(view.inputCaptured,@"Command–Option remains available to guest apps by default");
    [view routeCapturedKey:modifiers(NSEventModifierFlagControl|NSEventModifierFlagOption)];
    NSCAssert(view.inputCaptured,@"Pressing Control–Option alone does not release capture until tapped");
    [view routeCapturedKey:modifiers(NSEventModifierFlagControl)];
    NSCAssert(!view.inputCaptured,@"Control–Option releases capture by default");
    view.releaseWithControlOption=NO;[view setValue:@YES forKey:@"inputCaptured"];
    [view routeCapturedKey:modifiers(NSEventModifierFlagControl|NSEventModifierFlagOption)];
    [view routeCapturedKey:modifiers(NSEventModifierFlagControl)];
    NSCAssert(view.inputCaptured,@"The unselected shortcut must not release capture");
    [view routeCapturedKey:modifiers(NSEventModifierFlagCommand|NSEventModifierFlagOption)];
    NSCAssert(view.inputCaptured,@"Pressing Command–Option alone does not release capture until tapped");
    [view routeCapturedKey:modifiers(NSEventModifierFlagCommand)];
    NSCAssert(!view.inputCaptured,@"An explicit Command–Option choice remains supported");
    // U26: 256-slot frame timestamp ring buffer reports true 144 Hz and 240 Hz FPS without capping at 120.
    {
        VIMMetalView *fpsView=[[VIMMetalView alloc] initWithFrame:NSMakeRect(0,0,100,100)];
        CFTimeInterval base=CACurrentMediaTime()-0.9;
        for(NSUInteger i=0;i<144;i++)[fpsView recordCompletedFrameAt:base+(double)i*(0.9/144.0)];
        NSDictionary *snap144=[fpsView livePerformanceSnapshot];
        NSCAssert([snap144[@"FPS"] unsignedIntegerValue]==144,
                  @"256-slot FPS ring buffer must report true 144 FPS (got %@)",snap144[@"FPS"]);
        VIMMetalView *fpsView240=[[VIMMetalView alloc] initWithFrame:NSMakeRect(0,0,100,100)];
        CFTimeInterval base240=CACurrentMediaTime()-0.9;
        for(NSUInteger i=0;i<240;i++)[fpsView240 recordCompletedFrameAt:base240+(double)i*(0.9/240.0)];
        NSDictionary *snap240=[fpsView240 livePerformanceSnapshot];
        NSCAssert([snap240[@"FPS"] unsignedIntegerValue]==240,
                  @"256-slot FPS ring buffer must report true 240 FPS (got %@)",snap240[@"FPS"]);
    }
    // U26 & U14: VIMScreenRefreshPeriodNs ProMotion priority + Auto-Fit persistence & DPI helpers.
    {
        MockRefreshScreen *screen=[MockRefreshScreen new];
        uint32_t mhz=0;
        screen.mockMaxFPS=120;screen.mockMinInterval=1.0/120.0;
        VIMScreenRefreshPeriodNs(screen,&mhz);
        NSCAssert(mhz==120000u,@"ProMotion 120 Hz screen reports 120000 mHz (got %u)",mhz);
        screen.mockMaxFPS=144;screen.mockMinInterval=1.0/144.0;
        VIMScreenRefreshPeriodNs(screen,&mhz);
        NSCAssert(mhz==144000u,@"144 Hz screen reports 144000 mHz (got %u)",mhz);
        screen.mockMaxFPS=60;screen.mockMinInterval=1.0/59.94;
        VIMScreenRefreshPeriodNs(screen,&mhz);
        NSCAssert(mhz==59940u,@"59.94 Hz fractional interval within 1 Hz of maxFPS is preserved (got %u)",mhz);
        screen.mockMaxFPS=120;screen.mockMinInterval=1.0/24.0;
        VIMScreenRefreshPeriodNs(screen,&mhz);
        NSCAssert(mhz==120000u,@"Mismatched idle interval falls back to maximumFramesPerSecond (got %u)",mhz);
        NSCAssert(NSEqualSizes(VIMNormalizedAutoFitLogicalSize(NSMakeSize(1440.4,899.6)),NSMakeSize(1440,900)),
                  @"Auto-Fit logical size rounds to whole points");
        NSCAssert(NSEqualSizes(VIMNormalizedAutoFitLogicalSize(NSMakeSize(0,720)),NSZeroSize)&&
                  NSEqualSizes(VIMNormalizedAutoFitLogicalSize(NSMakeSize(NAN,720)),NSZeroSize),
                  @"Invalid Auto-Fit sizes normalize to NSZeroSize");
        NSDictionary *serialized=VIMAutoFitLogicalSizeDictionary(NSMakeSize(1600,900));
        NSCAssert([serialized[@"Width"] integerValue]==1600&&[serialized[@"Height"] integerValue]==900&&
                  NSEqualSizes(VIMAutoFitLogicalSizeFromDictionary(serialized),NSMakeSize(1600,900)),
                  @"Auto-Fit logical size dictionary round-trips cleanly");
        NSCAssert(NSEqualSizes(VIMEffectiveAutoFitLogicalSize(NSMakeSize(1024,768),NSMakeSize(1600,900),YES),NSMakeSize(1600,900)),
                  @"Mode/refresh transition preserves persisted Auto-Fit target logical size");
        NSCAssert(NSEqualSizes(VIMEffectiveAutoFitLogicalSize(NSMakeSize(1280,720),NSMakeSize(1600,900),NO),NSMakeSize(1280,720)),
                  @"Normal user resize updates effective Auto-Fit logical size");
        NSCAssert(NSEqualSizes(VIMEffectiveAutoFitLogicalSize(NSZeroSize,NSMakeSize(1600,900),NO),NSMakeSize(1600,900)),
                  @"Collapsed view falls back to persisted Auto-Fit target");
        NSCAssert(NSEqualSizes(VIMAutoFitWindowsGuestPixelSize(NSMakeSize(1024,768),NSMakeSize(1600,900),YES,2.0),NSMakeSize(3200,1800)),
                  @"Auto-Fit Windows pixel size uses persisted logical target at 2x Retina");
        NSCAssert(VIMWindowsScalePercentForBackingScale(1.0)==100u&&VIMWindowsLogPixelsForScalePercent(100u)==96u&&
                  VIMWindowsScalePercentForBackingScale(1.25)==125u&&VIMWindowsLogPixelsForScalePercent(125u)==120u&&
                  VIMWindowsScalePercentForBackingScale(1.5)==150u&&VIMWindowsLogPixelsForScalePercent(150u)==144u&&
                  VIMWindowsScalePercentForBackingScale(2.0)==200u&&VIMWindowsLogPixelsForScalePercent(200u)==192u,
                  @"Windows DPI helpers map backing scales to 96/120/144/192 LogPixels");
        NSCAssert(fabs(VIMWindowsMaxRetinaScaleForGuest(@"win7")-1.5)<1e-6&&
                  fabs(VIMWindowsMaxRetinaScaleForGuest(@"vista")-1.5)<1e-6&&
                  fabs(VIMWindowsMaxRetinaScaleForGuest(@"win10")-2.0)<1e-6,
                  @"Win7/Vista cap Retina at 1.5x while future Win10/11 allow 2.0x");
        NSCAssert(fabs(VIMWindowsEffectiveRetinaScale(@"win7",YES,2.0)-1.5)<1e-6&&
                  VIMWindowsDesiredDPI(@"win7",YES,2.0)==144u&&
                  fabs(VIMWindowsEffectiveRetinaScale(@"win7",NO,2.0)-1.0)<1e-6&&
                  VIMWindowsDesiredDPI(@"win7",NO,2.0)==96u&&
                  fabs(VIMWindowsEffectiveRetinaScale(@"win7",YES,1.0)-1.0)<1e-6&&
                  VIMWindowsDesiredDPI(@"win7",YES,1.0)==96u&&
                  fabs(VIMWindowsEffectiveRetinaScale(@"win10",YES,2.0)-2.0)<1e-6&&
                  VIMWindowsDesiredDPI(@"win10",YES,2.0)==192u,
                  @"Per-OS Windows Retina scale and desired DPI stay matched 1:1");
        NSCAssert(NSEqualSizes(VIMAutoFitWindowsGuestPixelSize(NSMakeSize(1440,810),NSMakeSize(1440,810),NO,VIMWindowsEffectiveRetinaScale(@"win7",YES,2.0)),NSMakeSize(2160,1214)),
                  @"Win7 1.5x Retina computes 2160x1214 from 1440x810 logical window");
        NSCAssert(!VIMWindowsRetinaEnabled(@{@"Guest":@"win7"})&&[VIMWindowsDisplayMode(@{@"Guest":@"win7"}) isEqual:@"scaled"],
                  @"Windows defaults to scaled when RetinaEnabled/DisplayMode absent");
        NSCAssert(VIMWindowsRetinaEnabled(@{@"Guest":@"win7",@"RetinaEnabled":@YES})&&
                  [VIMWindowsDisplayMode(@{@"Guest":@"win7",@"RetinaEnabled":@YES}) isEqual:@"space"],
                  @"RetinaEnabled=YES resolves to space even without explicit DisplayMode");
        NSCAssert(!VIMWindowsRetinaEnabled(@{@"Guest":@"win7",@"RetinaEnabled":@NO,@"DisplayMode":@"space"})&&
                  [VIMWindowsDisplayMode(@{@"Guest":@"win7",@"RetinaEnabled":@NO,@"DisplayMode":@"space"}) isEqual:@"scaled"],
                  @"Explicit RetinaEnabled=NO overrides legacy DisplayMode=space");
        NSCAssert(VIMWindowsRetinaEnabled(@{@"Guest":@"win7",@"DisplayMode":@"space"})&&
                  [VIMWindowsDisplayMode(@{@"Guest":@"win7",@"DisplayMode":@"space"}) isEqual:@"space"],
                  @"DisplayMode=space without RetinaEnabled key enables Windows Retina");
        NSCAssert(VIMEffectiveBackingScale(nil)>=1.0,
                  @"VIMEffectiveBackingScale falls back cleanly when window is nil or offscreen");
        view.scalingFilter=VIMMetalScalingFilterMetalFX;
        NSCAssert(view.scalingFilter==VIMMetalScalingFilterMetalFX&&!view.nearestNeighborScaling,
                  @"VIMMetalView MetalFX scaling filter mode updates cleanly");
        view.nearestNeighborScaling=YES;
        NSCAssert(view.scalingFilter==VIMMetalScalingFilterNearest&&view.nearestNeighborScaling,
                  @"VIMMetalView nearestNeighborScaling mirrors scalingFilter");
    }
    puts("PASS actual pointer filtering: inactive atomic click-through, side buttons, 144/240Hz FPS buffer, ProMotion refresh priority, Auto-Fit persistence, viewport/letterbox, key/foreign window, capture, outside drag and button release");
    return 0;
}}
