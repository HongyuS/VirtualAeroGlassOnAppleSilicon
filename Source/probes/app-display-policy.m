#import <Foundation/Foundation.h>
#import "../VirtualIntelMac/VIMHostAudio.h"
#import "../VirtualIntelMac/VIMWindowGeometry.h"
#include <assert.h>
#include <stdio.h>

int main(void) { @autoreleasepool {
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(1149,719),1,YES,NO,NO),NSMakeSize(1149,719)));
    // A width limit lowers density, keeping the shape and even pixels.
    assert(NSEqualSizes(VIMRequestedGuestPixelSizeWithin(NSMakeSize(1280,800),2,NO,YES,NO,2048),NSMakeSize(2048,1280)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSizeWithin(NSMakeSize(1000,700),2,NO,YES,NO,2048),NSMakeSize(2000,1400)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSizeWithin(NSMakeSize(1280,800),2,NO,YES,NO,0),NSMakeSize(2560,1600)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(1149,719),2,YES,NO,NO),NSMakeSize(2298,1438)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(1149,719),2,YES,YES,NO),NSMakeSize(2298,1438)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(641,401),1,YES,NO,NO),NSMakeSize(800,600)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(1149,719),1,NO,NO,NO),NSMakeSize(1148,718)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(4000,3000),1,YES,NO,YES),NSMakeSize(4000,3000)));
    assert(NSEqualSizes(VIMRequestedGuestPixelSize(NSMakeSize(3840,2160),2,YES,YES,YES),NSMakeSize(7680,4320)));
    NSSize beforeUpdate=VIMRequestedGuestPixelSize(NSMakeSize(3840,2160),2,YES,YES,NO);
    assert(beforeUpdate.width>=5120 && beforeUpdate.width*beforeUpdate.height*4<64*1024*1024);
    for(NSString *guest in @[@"tiger",@"leopard",@"snowleopard"]) {
        NSDictionary *base=@{@"Guest":guest};
        assert(!VIMGuestSupportsRetinaDisplay(base));
        assert([VIMDisplayMode(base) isEqual:@"scaled"]);
        assert([VIMDisplayMode(@{@"Guest":guest,@"DisplayMode":@"retina"}) isEqual:@"scaled"]);
        assert([VIMDisplayMode(@{@"Guest":guest,@"DisplayMode":@"space"}) isEqual:@"space"]);
        assert([VIMDisplayScalingFilter(base) isEqual:@"nearest"]);
        assert([VIMDisplayScalingFilter(@{@"Guest":guest,@"DisplayScalingFilter":@"linear"}) isEqual:@"linear"]);
    }
    for(NSString *guest in @[@"lion",@"mountainlion",@"mavericks",@"mojave",@"catalina",@"bigsur"]) {
        NSDictionary *base=@{@"Guest":guest};
        assert(VIMGuestSupportsRetinaDisplay(base));
        assert([VIMDisplayMode(base) isEqual:@"retina"]);
        assert([VIMDisplayScalingFilterPreference(base) isEqual:@"auto"]);
        assert([VIMDisplayScalingFilter(base) isEqual:@"linear"]);
    }
    // Windows 7 defaults: 60Hz refresh rate, Retina off, Auto scaling filter resolves by Retina state.
    NSDictionary *win7Base=@{@"Guest":@"win7"};
    assert([VIMDefaultDisplayRefreshRate(win7Base) isEqual:@"60"]);
    assert([VIMDisplayRefreshRatePreference(win7Base) isEqual:@"60"]);
    assert(VIMConfiguredRefreshRateMHz(win7Base,nil)==60000u);
    assert([VIMDisplayRefreshRatePreference(@{@"Guest":@"win7",@"DisplayRefreshRate":@"120"}) isEqual:@"120"]);
    assert(VIMConfiguredRefreshRateMHz(@{@"Guest":@"win7",@"DisplayRefreshRate":@"120"},nil)==120000u);
    assert([VIMDisplayRefreshRatePreference(@{@"Guest":@"vista"}) isEqual:@"auto"]);
    assert([VIMDisplayScalingFilterPreference(win7Base) isEqual:@"auto"]);
    assert([VIMDisplayScalingFilter(win7Base) isEqual:@"nearest"]);
    assert([VIMEffectiveDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@YES,@"DisplayScalingFilter":@"auto"},YES) isEqual:@"metalfx"]);
    assert([VIMEffectiveDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@YES,@"DisplayScalingFilter":@"auto"},NO) isEqual:@"linear"]);
    assert([VIMDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@YES,@"DisplayScalingFilter":@"nearest"}) isEqual:@"nearest"]);
    assert([VIMDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@NO,@"DisplayScalingFilter":@"metalfx"}) isEqual:@"metalfx"]);
    assert([VIMDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@NO,@"DisplayScalingFilter":@"fsr1"}) isEqual:@"fsr1"]);
    assert([VIMDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@YES,@"DisplayScalingFilter":@"fsr1"}) isEqual:@"fsr1"]);
    // VIMAutomaticDisplayScalingFilter must ignore explicit manual overrides (fsr1, linear, nearest, metalfx).
    NSArray<NSString *> *overrides=@[@"auto",@"fsr1",@"linear",@"nearest",@"metalfx"];
    for(NSString *override in overrides) {
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@YES,@"DisplayScalingFilter":override},YES) isEqual:@"metalfx"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@YES,@"DisplayScalingFilter":override},NO) isEqual:@"linear"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@NO,@"DisplayScalingFilter":override},YES) isEqual:@"nearest"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"win7",@"RetinaEnabled":@NO,@"DisplayScalingFilter":override},NO) isEqual:@"nearest"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"vista",@"RetinaEnabled":@YES,@"DisplayScalingFilter":override},YES) isEqual:@"metalfx"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"vista",@"RetinaEnabled":@YES,@"DisplayScalingFilter":override},NO) isEqual:@"linear"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"vista",@"RetinaEnabled":@NO,@"DisplayScalingFilter":override},YES) isEqual:@"nearest"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"mojave",@"DisplayScalingFilter":override},YES) isEqual:@"linear"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"mojave",@"DisplayScalingFilter":override},NO) isEqual:@"linear"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"snowleopard",@"DisplayScalingFilter":override},YES) isEqual:@"nearest"]);
        assert([VIMAutomaticDisplayScalingFilter(@{@"Guest":@"snowleopard",@"DisplayScalingFilter":override},NO) isEqual:@"nearest"]);
    }
    assert(VIMDisplayFSRSharpness(@{})==50);
    assert(VIMDisplayFSRSharpness(@{@"DisplayFSRSharpness":@0})==0);
    assert(VIMDisplayFSRSharpness(@{@"DisplayFSRSharpness":@120})==100);
    puts("PASS: pre-HiDPI guests default to Scaled/Nearest; Win7 defaults to 60Hz/Auto filter; VIMAutomaticDisplayScalingFilter ignores explicit overrides");
    return 0;
}}
