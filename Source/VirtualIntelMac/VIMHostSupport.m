#import "VIMLocalization.h"
#import "VIMHostSupport.h"
#import "VIMAlerts.h"
#import "VIMGuestFamilies.h"
@import IOKit;
#import <IOKit/IOKitLib.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOKit/ps/IOPSKeys.h>
#include <stdlib.h>
#include <string.h>
@interface VIMInstallationActivity ()
@property id token;
@end
@implementation VIMInstallationActivity
+ (instancetype)beginWithReason:(NSString *)reason {
    VIMInstallationActivity *activity=[self new];
    activity.token=[NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated reason:reason];
    return activity;
}
- (void)dealloc {if(_token)[NSProcessInfo.processInfo endActivity:_token];}
@end
NSString *VIMDevelopmentSourceRoot(void) {
    NSString *runtime=[NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"Runtime"];
    // Debug download preferences are shared across builds. They must never
    // redirect a self-contained app to stale or restricted developer binaries.
    if([NSFileManager.defaultManager fileExistsAtPath:runtime])return nil;
    NSUserDefaults *defaults=NSUserDefaults.standardUserDefaults;
    return [defaults boolForKey:@"VIMDebugMode"]?[defaults stringForKey:@"VIMDevelopmentSourceRoot"]:nil;
}
BOOL VIMGuestRequiresPVGHostSupport(NSString *guest) {
    return VIMIsModernGuest(guest);
}
BOOL VIMHostHasInternalBattery(void) {
    const char *override=getenv("VAG_FORCE_HOST_BATTERY");
    if(override) {
        if(strcmp(override,"1")==0)return YES;
        if(strcmp(override,"0")==0)return NO;
    }
    static BOOL hasBattery=NO;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        BOOL foundPowerSource=NO;
        CFTypeRef blob=IOPSCopyPowerSourcesInfo();
        if(blob) {
            CFArrayRef list=IOPSCopyPowerSourcesList(blob);
            if(list) {
                CFIndex count=CFArrayGetCount(list);
                if(count>0)foundPowerSource=YES;
                for(CFIndex i=0;i<count;i++) {
                    CFTypeRef source=CFArrayGetValueAtIndex(list,i);
                    CFDictionaryRef desc=IOPSGetPowerSourceDescription(blob,source);
                    if(!desc)continue;
                    CFTypeRef type=CFDictionaryGetValue(desc,CFSTR(kIOPSTypeKey));
                    if(type&&CFGetTypeID(type)==CFStringGetTypeID()&&
                       CFEqual(type,CFSTR(kIOPSInternalBatteryType))) {
                        hasBattery=YES;
                        break;
                    }
                }
                CFRelease(list);
            }
            CFRelease(blob);
        }
        if(!hasBattery&&!foundPowerSource) {
            mach_port_t mainPort=MACH_PORT_NULL;
            if(@available(macOS 12.0,*))mainPort=kIOMainPortDefault;
            io_service_t battery=IOServiceGetMatchingService(mainPort,IOServiceMatching("AppleSmartBattery"));
            if(battery!=IO_OBJECT_NULL) {
                hasBattery=YES;
                IOObjectRelease(battery);
            }
        }
    });
    return hasBattery;
}
NSString *VIMHostUpdateNoticeForGuest(NSOperatingSystemVersion version,NSString *guest) {
    if(version.majorVersion<28||!VIMGuestRequiresPVGHostSupport(guest))return nil;
    NSString *number=[NSString stringWithFormat:@"%ld",version.majorVersion];
    if(version.minorVersion||version.patchVersion)number=[number stringByAppendingFormat:@".%ld",version.minorVersion];
    if(version.patchVersion)number=[number stringByAppendingFormat:@".%ld",version.patchVersion];
    return [NSString stringWithFormat:VIMLocalized(@"hostsupport.virtual-intel-mac-requires-an-update-for-macos", @"Virtual Aero Glass requires an update for macOS %@."),number];
}
void VIMPresentHostUpdateRequiredAlert(NSString *notice,NSWindow *window) {
    NSAlert *alert=[NSAlert new];alert.messageText=notice;
    alert.informativeText=VIMLocalized(@"app.check-the-virtual-intel-mac-releases-page-for-a-version", @"Check the Virtual Aero Glass releases page for a version compatible with this Mac.");
    [alert addButtonWithTitle:VIMLocalized(@"app.check-for-updates", @"Check for Updates")];[alert addButtonWithTitle:VIMLocalized(@"app.not-now", @"Not Now")];
    VIMPresentAlert(alert,window,^(NSModalResponse response){
        if(response==NSAlertFirstButtonReturn)[NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases"]];
    });
}
