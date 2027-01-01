#import <Foundation/Foundation.h>
#import "VIMMachine.h"
#import "VIMMachineCollections.h"
#import "VIMGuestFamilies.h"
#import "VIMCPUBackend.h"
#import "VIMInstallerAssembly.h"
#import "VIMNetworkDefaults.h"
#import "VIMAutomaticSetup.h"
#import "VIMWindowsArchProbe.h"
#import "VIMWindowsProfiles.h"
#import "VIMWindowsOVMFSecureBoot.h"
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>

static NSMutableArray<NSString *> *machineValidationTrace;
#define VIM_TRACE_RULE(key) [machineValidationTrace addObject:(key)]
#import "VIMMachineValidation.h"
#undef VIM_TRACE_RULE

void VIMRecordSettingRule(NSString *key) {
    [machineValidationTrace addObject:key];
}

@interface VIMMachine (PublicationProbe)
- (BOOL)publishPendingForLaunch:(BOOL)launch result:(VIMSettingsResult *)result error:(NSError **)error;
@end

@interface InterleavedMachine : VIMMachine
@property(copy) void (^beforePublication)(void);
@end

@implementation InterleavedMachine
- (BOOL)publishPendingForLaunch:(BOOL)launch result:(VIMSettingsResult *)result error:(NSError **)error {
    if (self.beforePublication) self.beforePublication();
    return [super publishPendingForLaunch:launch result:result error:error];
}
@end

@interface WindowsSharingFixture : NSObject
@property(nonatomic, readonly) NSURL *root;
@property(nonatomic, readonly) NSURL *addURL;
@property(nonatomic, readonly) VIMMachine *machine;
@property(nonatomic, readonly) NSDictionary *snapshot;
- (instancetype)initWithMachineClass:(Class)machineClass locked:(BOOL)locked;
- (void)unlock;
- (void)tearDown;
@end

@implementation WindowsSharingFixture {
    int _sessionFD;
}
- (instancetype)initWithMachineClass:(Class)machineClass locked:(BOOL)locked {
    if (!(self = [super init])) return nil;
    _sessionFD = -1;
    NSFileManager *fm = NSFileManager.defaultManager;
    NSURL *dir = [fm.temporaryDirectory URLByAppendingPathComponent:NSUUID.UUID.UUIDString];
    NSError *error = nil;
    NSCAssert([fm createDirectoryAtURL:dir withIntermediateDirectories:NO attributes:nil error:&error],
              @"Create temporary sharing fixture: %@", error);
    _root = dir.URLByResolvingSymlinksInPath;
    NSURL *package = [_root URLByAppendingPathComponent:@"Windows 7.vintelmac"];
    NSURL *online = [_root URLByAppendingPathComponent:@"Online"];
    NSURL *offline = [_root URLByAppendingPathComponent:@"Offline"];
    _addURL = [_root URLByAppendingPathComponent:@"Added"];
    for (NSURL *url in @[online, _addURL, [package URLByAppendingPathComponent:@"State"]]) {
        NSCAssert([fm createDirectoryAtURL:url withIntermediateDirectories:YES attributes:nil error:&error],
                  @"Create sharing fixture directory: %@", error);
    }
    NSCAssert([@"fixture" writeToURL:[package URLByAppendingPathComponent:@"System.qcow2"]
                         atomically:YES encoding:NSUTF8StringEncoding error:&error], @"Create disk stub: %@", error);
    NSDictionary *config = @{
        @"FormatVersion":@1, @"Identifier":NSUUID.UUID.UUIDString, @"Guest":@"win7",
        @"CPUCount":@2, @"MemoryMiB":@4096, @"Disk":@"System.qcow2", @"FirmwareSource":@"seabios",
        @"SSHEnabled":@NO, @"FileSharingEnabled":@NO, @"SSHPort":@2222, @"FileSharingPort":@1445,
        @"DynamicResolutionEnabled":@NO, @"ClipboardEnabled":@YES, @"NeptuneBackend":@"dxmt",
        @"SharedFolders":@[
            @{@"Name":@"Online", @"Path":online.path, @"ReadOnly":@NO},
            @{@"Name":@"Offline", @"Path":offline.path, @"ReadOnly":@YES}
        ]
    };
    NSCAssert([config writeToURL:[package URLByAppendingPathComponent:@"Machine.plist"] atomically:YES],
              @"Write Windows 7 configuration");
    _machine = [machineClass loadURL:package error:&error];
    NSCAssert(_machine.windowsGuest, @"Load Windows 7 fixture: %@", error);
    if (locked) {
        NSURL *lock = [package URLByAppendingPathComponent:@"State/Session.lock"];
        _sessionFD = open(lock.fileSystemRepresentation, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        NSCAssert(_sessionFD >= 0 && flock(_sessionFD, LOCK_EX | LOCK_NB) == 0, @"Simulate a live session");
        NSDictionary *pending = @{@"Settings":@{@"Description":@"Existing edit"}};
        NSCAssert([pending writeToURL:[package URLByAppendingPathComponent:@"State/PendingConfiguration.plist"]
                           atomically:YES], @"Seed unrelated pending edit");
    }
    return self;
}
- (NSDictionary *)snapshot {
    NSURL *base = [_machine.URL URLByAppendingPathComponent:@"Machine.plist"];
    NSURL *pending = [_machine.URL URLByAppendingPathComponent:@"State/PendingConfiguration.plist"];
    BOOL queued = [NSFileManager.defaultManager fileExistsAtPath:pending.path];
    return @{@"Launch":_machine.configuration, @"Machine":[NSDictionary dictionaryWithContentsOfURL:base],
             @"Pending":queued ? [NSDictionary dictionaryWithContentsOfURL:pending] : @{}};
}
- (void)unlock {
    if (_sessionFD < 0) return;
    close(_sessionFD);
    _sessionFD = -1;
}
- (void)tearDown {
    [self unlock];
    NSError *error = nil;
    NSCAssert([NSFileManager.defaultManager removeItemAtURL:_root error:&error],
              @"Remove temporary sharing fixture: %@", error);
}
@end

static NSURL *Fixture(NSURL *root,NSString *name) {
    NSString *identifier=NSUUID.UUID.UUIDString;
    NSURL *URL=[root URLByAppendingPathComponent:[identifier stringByAppendingString:@".vintelmac"]];
    NSFileManager *fm=NSFileManager.defaultManager;
    for(NSString *dir in @[@"Disks",@"Firmware",@"State"])[fm createDirectoryAtURL:[URL URLByAppendingPathComponent:dir] withIntermediateDirectories:YES attributes:nil error:nil];
    for(NSString *file in @[@"Disks/System.qcow2",@"Firmware/NVRAM.fd"])[@"fixture" writeToURL:[URL URLByAppendingPathComponent:file] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    [@{@"FormatVersion":@1,@"Identifier":identifier,@"Name":name,@"Guest":@"mojave",@"CPUCount":@4,@"MemoryMiB":@4096,
      @"Disk":@"Disks/System.qcow2",@"NVRAM":@"Firmware/NVRAM.fd",@"Firmware":@"Firmware/CODE.fd",@"BootMedia":@"Firmware/EFI.img",@"FirmwareSource":@"application"}
        writeToURL:[URL URLByAppendingPathComponent:@"Machine.plist"] atomically:YES];return URL;
}

static void CheckSettingValue(NSDictionary *base, NSString *key, id value, BOOL expected) {
    NSMutableDictionary *candidate = [base mutableCopy];
    candidate[key] = value;
    NSError *error = nil;
    NSDictionary *changes = ValidatedSettings(@{key:value}, base, nil, &error);
    NSCAssert(SettingsValid(candidate) == expected && (changes != nil) == expected &&
              (expected ? !error : error.userInfo[@"Setting"] != nil),
              @"Full and incremental validation disagree with expected %d for %@ = %@ (%@)", expected, key, value, error);
}

static void TestMachineValidation(void) {
    NSDictionary *windows = @{@"Guest":@"win7", @"CPUCount":@2, @"MemoryMiB":@4096};
    NSDictionary *mac = @{@"Guest":@"mojave", @"CPUCount":@2, @"MemoryMiB":@4096};
    NSDictionary *samples = @{
        @"CPUCount":@64, @"MemoryMiB":@1048576, @"CPUBackend":@"hybrid", @"X87Mode":@"accurate",
        @"MouseRegionAccommodation":@"automatic", @"InputReleaseShortcut":@"command-option",
        @"WindowsKeyboardMapping":@"swap",
        @"NetworkMode":@"bridged", @"BridgeInterface":@"en0",
        @"NetworkConnected":@1, @"ModernHTTPSEnabled":@YES, @"TPMEnabled":@YES, @"MACAddress":@"52:54:00:12:34:56",
        @"SSHEnabled":@NO, @"SSHPort":@1024, @"FileSharingEnabled":@0, @"FileSharingPort":@65535,
        @"Description":@"", @"OpticalMedia":@"", @"AdditionalMedia":@[@"", @"/a", @"/b"],
        @"SharedFolders":@[@{@"Name":@"Offline", @"Path":@"/offline", @"ReadOnly":@1}],
        @"SharedFolderBackend":@"auto",
        @"DisplayMode":@"space", @"DisplayScalingFilter":@"nearest", @"DisplayMetalFXSharpness":@40, @"DisplayFSRSharpness":@50, @"DynamicResolutionEnabled":@0,
        @"AutoDisplayScalingEnabled":@YES, @"AutoFitWidth":@1920, @"AutoFitHeight":@1080,
        @"DisplayRefreshRate":@"60", @"WindowsGPU":@"neptune", @"NeptuneBackend":@"d3dmetal",
        @"WindowsVRAMMiB":@4096,
        @"AudioOutputDevice":@"", @"AudioInputDevice":@"",
        @"AudioEnabled":@1.0, @"RetinaEnabled":@YES, @"ClipboardEnabled":@1,
        @"RelativeMouseRawInput":@YES,
        @"PassthroughOpenGLEnabled":@NO, @"PassPowerStatus":@YES,
        @"DismissedGuestToolsVersion":@"1.2|100.90.104",
        @"GuestToolsFirstRunPromptDismissed":@YES,
        @"WindowsDriverTrack":@"signed",
        @"SecureBootEnabled":@YES,
    };
    NSCAssert([EditableSettingKeys() isEqualToSet:[NSSet setWithArray:samples.allKeys]],
              @"Every editable setting requires a tested value rule");
    NSDictionary *xp = @{@"Guest":@"winxp", @"GuestArch":@"x86", @"CPUCount":@2, @"MemoryMiB":@2048};
    for (NSString *key in samples) {
        NSDictionary *base = [key isEqual:@"PassthroughOpenGLEnabled"] ? mac : ([key isEqual:@"WindowsGPU"] ? xp : windows);
        CheckSettingValue(base, key, samples[key], YES);
        CheckSettingValue(base, key, NSNull.null, NO);
    }
    NSDictionary *package = @{@"FirmwareSource":@"seabios", @"NetworkAdapter":@"rtl8139"};
    for (NSString *key in package) {
        NSMutableDictionary *candidate = [windows mutableCopy];
        candidate[key] = package[key];
        NSCAssert(SettingsValid(candidate) && !ValidatedSettings(@{key:package[key]}, windows, nil, NULL),
                  @"Only packages may specify %@", key);
        candidate[key] = @2;
        NSCAssert(!SettingsValid(candidate), @"Invalid package-only value for %@", key);
    }
    NSCAssert((!SettingsValid(@{@"CPUCount":@1}) && !SettingsValid(@{@"MemoryMiB":@1024})),
              @"Both CPU count and memory are required");
    NSError *error = nil;
    NSDictionary *rejected = ValidatedSettings(@{@"CPUCount":@4, @"PriorityExecutables":@[]}, windows, nil, &error);
    NSCAssert(!rejected && [error.userInfo[@"Setting"] isEqual:@"PriorityExecutables"],
              @"An unsupported setting rejects the whole request");

    CheckSettingValue(windows, @"CPUCount", @1, YES);
    CheckSettingValue(windows, @"MemoryMiB", @1024, YES);
    CheckSettingValue(windows, @"DisplayScalingFilter", @"auto", YES);
    CheckSettingValue(windows, @"DisplayScalingFilter", @"metalfx", YES);
    CheckSettingValue(windows, @"DisplayScalingFilter", @"fsr1", YES);
    CheckSettingValue(windows, @"MACAddress", @"", YES);
    CheckSettingValue(windows, @"PassPowerStatus", @0.0, YES);
    CheckSettingValue(mac, @"PassPowerStatus", @NO, YES);
    CheckSettingValue(windows, @"RelativeMouseRawInput", @NO, YES);
    CheckSettingValue(mac, @"RelativeMouseRawInput", @NO, YES);
    CheckSettingValue(windows, @"GuestToolsFirstRunPromptDismissed", @NO, YES);
    CheckSettingValue(windows, @"TPMEnabled", @NO, YES);
    CheckSettingValue(windows, @"TPMEnabled", @YES, YES);
    CheckSettingValue(windows, @"SecureBootEnabled", @NO, YES);
    CheckSettingValue(windows, @"SecureBootEnabled", @YES, YES);
    CheckSettingValue(windows, @"WindowsDriverTrack", @"auto", YES);
    CheckSettingValue(windows, @"WindowsDriverTrack", @"signed", YES);
    CheckSettingValue(windows, @"WindowsDriverTrack", @"custom", YES);
    CheckSettingValue(windows, @"SharedFolderBackend", @"virtiofs", YES);
    CheckSettingValue(windows, @"SharedFolderBackend", @"webdav", YES);
    CheckSettingValue(windows, @"WindowsVRAMMiB", @2048, YES);
    CheckSettingValue(windows, @"WindowsVRAMMiB", @4096, YES);
    CheckSettingValue(windows, @"WindowsVRAMMiB", @8192, YES);
    NSDictionary *invalid = @{
        @"CPUCount":@[@0, @65, @1.5, @"2"], @"MemoryMiB":@[@1023, @1048577, @4096.5],
        @"WindowsKeyboardMapping":@[@"ctrl", @1, @""],
        @"SharedFolderBackend":@[@"smb", @"9p", @"", @1],
        @"WindowsVRAMMiB":@[@0, @1024, @3072, @6144, @16384, @4096.5, @"4096", @YES],
        @"ModernHTTPSEnabled":@[@2, @"true"],
        @"TPMEnabled":@[@2, @"true", @0.5],
        @"SecureBootEnabled":@[@2, @"true", @0.5],
        @"WindowsDriverTrack":@[@"whql", @"test", @"", @1, @YES],
        @"RelativeMouseRawInput":@[@2, @"true", @0.5],
        @"GuestToolsFirstRunPromptDismissed":@[@-1, @"yes"],
        @"AutoDisplayScalingEnabled":@[@2, @"yes"],
        @"AutoFitWidth":@[@-1, @8193, @1920.5, @"1920"],
        @"AutoFitHeight":@[@-1, @8193, @1080.5, @"1080"],
        @"DisplayMetalFXSharpness":@[@-1, @101, @40.5, @"40"],
        @"DisplayFSRSharpness":@[@-1, @101, @50.5, @"50"],
        @"DisplayScalingFilter":@[@"bicubic", @1],
        @"DismissedGuestToolsVersion":@[@123],
        @"SSHPort":@[@1023, @65536, @2222.5], @"FileSharingPort":@[@0, @"1445"],
        @"ClipboardEnabled":@[@2, @"1", @0.5], @"PassPowerStatus":@[@-1, @"true"],
        @"DynamicResolutionEnabled":@[@2, @"yes"], @"NeptuneBackend":@[@"opengl", @1],
        @"DisplayRefreshRate":@[@60, @"100"],
        @"MACAddress":@[@"01:00:00:00:00:00", @"00:00:00:00:00:00"],
        @"OpticalMedia":@[@"relative.iso"], @"AdditionalMedia":@[@[@"", @"", @"", @""], @[@"relative"]],
        @"SharedFolders":@[@[@{@"Name":@"..", @"Path":@"/a"}], @[@{@"Name":@"A", @"Path":@"a"}],
                           @[@{@"Name":@"A/B", @"Path":@"/b"}], @[@{@"Name":@"A", @"Path":@"/a", @"ReadOnly":@2}]],
    };
    for (NSString *key in invalid)
        for (id value in invalid[key]) CheckSettingValue(windows, key, value, NO);
    NSDictionary *lengths = @{@"Description":@4096, @"BridgeInterface":@64, @"AudioInputDevice":@1024, @"AudioOutputDevice":@1024, @"DismissedGuestToolsVersion":@256};
    for (NSString *key in lengths) {
        NSString *limit = [@"" stringByPaddingToLength:[lengths[key] unsignedIntegerValue] withString:@"x" startingAtIndex:0];
        CheckSettingValue(windows, key, limit, YES);
        CheckSettingValue(windows, key, [limit stringByAppendingString:@"x"], NO);
    }
    NSMutableDictionary *legacy = [mac mutableCopy];
    legacy[@"PassPowerStatus"] = @YES;
    NSCAssert(SettingsValid(legacy) && !ValidatedSettings(@{@"PassPowerStatus":@YES}, mac, nil, NULL),
              @"Legacy package reads retain battery values. Enabling requires a Windows guest");
    legacy = [windows mutableCopy];
    legacy[@"PassthroughOpenGLEnabled"] = @NO;
    NSCAssert(SettingsValid(legacy) && !ValidatedSettings(@{@"PassthroughOpenGLEnabled":@NO}, windows, nil, NULL),
              @"Legacy package reads retain renderer values. Writes require Mojave");
    legacy = [windows mutableCopy];
    legacy[@"WindowsGPU"] = @"vga";
    NSCAssert(SettingsValid(legacy) && !ValidatedSettings(@{@"WindowsGPU":@"vga"}, windows, nil, NULL),
              @"Legacy package reads retain WindowsGPU values. Writes require Windows XP x86");
    NSDictionary *xp64 = @{@"Guest":@"winxp", @"GuestArch":@"x64", @"GuestVersion":@"5.2", @"GuestBuild":@"3790", @"CPUCount":@2, @"MemoryMiB":@2048};
    NSCAssert(!ValidatedSettings(@{@"WindowsGPU":@"neptune"}, xp64, nil, NULL),
              @"Windows XP x64 must reject editable WindowsGPU writes");
    CheckSettingValue(xp, @"WindowsGPU", @"neptune", YES);
    CheckSettingValue(xp, @"WindowsGPU", @"vga", YES);
    legacy = [xp mutableCopy];
    legacy[@"WindowsGPU"] = @"vmware-svga";
    NSCAssert(SettingsValid(legacy) && !ValidatedSettings(@{@"WindowsGPU":@"vmware-svga"}, xp, nil, NULL),
              @"XP x86 package reads retain legacy WindowsGPU values while editable writes allow only neptune/vga");

    machineValidationTrace = [NSMutableArray array];
    NSDictionary *scoped = ValidatedSettings(@{@"NeptuneBackend":@"d3dmetal"}, windows, @{@"SSHEnabled":@[]}, NULL);
    NSArray *trace = [machineValidationTrace copy];
    machineValidationTrace = nil;
    NSCAssert([scoped isEqual:@{@"NeptuneBackend":@"d3dmetal"}] && [trace isEqual:@[@"NeptuneBackend"]],
              @"Scoped edit must run only its submitted validator, got %@", trace);

    CheckSettingValue(windows, @"SSHEnabled", @YES, NO);
    CheckSettingValue(windows, @"FileSharingEnabled", @YES, NO);
    NSDictionary *forwarding = @{@"SSHEnabled":@YES, @"SSHPort":@2222, @"FileSharingEnabled":@YES, @"FileSharingPort":@1445};
    NSMutableDictionary *base = [windows mutableCopy];
    [base addEntriesFromDictionary:forwarding];
    NSDictionary *swap = @{@"SSHPort":@1445, @"FileSharingPort":@2222};
    NSMutableArray *requests = [NSMutableArray arrayWithObjects:swap, forwarding, nil];
    for (NSString *key in forwarding) [requests addObject:@{key:forwarding[key]}];
    for (NSDictionary *request in requests) {
        machineValidationTrace = [NSMutableArray array];
        NSDictionary *changes = ValidatedSettings(request, base, nil, NULL);
        NSArray *tr = machineValidationTrace;
        machineValidationTrace = nil;
        NSCAssert([changes isEqual:request] && tr.count == request.count + 1 && [tr.lastObject isEqual:@"Forwarding"],
                  @"Each forwarding trigger runs the combined dependency once, got %@", tr);
    }
    CheckSettingValue(base, @"SSHPort", @1445, NO);
    CheckSettingValue(base, @"FileSharingPort", @2222, NO);
    for (NSString *flag in @[@"SSHEnabled", @"FileSharingEnabled"]) {
        NSDictionary *pending = @{flag:@NO, @"SSHPort":@1445};
        NSCAssert(!ValidatedSettings(@{flag:@YES}, base, pending, NULL), @"Enabling detects queued conflicts");
        NSCAssert(ValidatedSettings(@{flag:@NO}, base, pending, NULL), @"Disabled service may share an assigned port");
    }
    NSDictionary *bad = @{@"SSHEnabled":@[]};
    NSCAssert(!ValidatedSettings(@{@"FileSharingPort":@8888}, base, bad, NULL) &&
              ValidatedSettings(@{@"SSHEnabled":@NO}, base, bad, NULL), @"Bad pending context can be corrected safely");
    printf("PASS: %lu editable rules, %lu package rules, scoped trace, and forwarding triggers\n",
           (unsigned long)samples.count, (unsigned long)package.count);
}

static void TestMachineLifecycle(NSURL *root) {
    // Publication scope, trace, superseded edit between locks.
    {
        WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:InterleavedMachine.class locked:NO];
        @try {
            InterleavedMachine *machine = (InterleavedMachine *)fixture.machine;
            VIMSettingsResult *result = [machine saveSettingsWithResult:@{}];
            NSCAssert(result.state == VIMSettingsUnchanged && !result.error && ![fixture.snapshot[@"Pending"] count],
                      @"An empty edit succeeds without writing a queue");

            machineValidationTrace = [NSMutableArray array];
            result = [machine saveSettingsWithResult:@{@"DynamicResolutionEnabled":@YES}];
            NSArray *rules = [machineValidationTrace copy];
            machineValidationTrace = nil;
            NSCAssert((result.state == VIMSettingsPublished && !result.error &&
                       [rules isEqual:@[@"DynamicResolutionEnabled", @"DynamicResolutionEnabled"]] &&
                       [result.previousValues isEqual:@{@"DynamicResolutionEnabled":@NO}]),
                      @"Staging and stopped publication check only the submitted field, got %@", rules);

            VIMMachine *other = [VIMMachine loadURL:machine.URL error:nil];
            machine.beforePublication = ^{
                NSCAssert([other saveSettings:@{@"CPUCount":@8} error:nil],
                          @"A second writer can acquire both locks between staging and publication");
            };
            result = [machine saveSettingsWithResult:@{@"CPUCount":@6}];
            NSCAssert(result.state == VIMSettingsSuperseded && [result.error.userInfo[@"Setting"] isEqual:@"CPUCount"] &&
                      [machine.configuration[@"CPUCount"] isEqual:@8] && ![fixture.snapshot[@"Pending"] count],
                      @"A superseded edit cannot be reported as the published value");
        } @finally { machineValidationTrace = nil; [fixture tearDown]; }
    }
    // Launch lock and verifyLaunchConfiguration:.
    {
        WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:NO];
        @try {
            VIMMachine *machine = fixture.machine;
            NSError *error = nil;
            NSCAssert([machine prepareConfigurationForLaunch:&error], @"Prepare a valid launch");
            VIMMachine *prepared = [VIMMachine loadURL:machine.URL error:nil];
            int fd = open([machine.URL URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation, O_RDWR);
            NSCAssert(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB), @"Hold the real session lock");
            @try {
                NSCAssert([prepared verifyLaunchConfiguration:&error] && ![machine prepareConfigurationForLaunch:&error],
                          @"An unchanged snapshot can start only under its own session lock");
                NSCAssert([machine saveSettings:@{@"CPUCount":@4} error:nil] && ![prepared verifyLaunchConfiguration:&error],
                          @"A late queue must not silently start an older snapshot");
                NSURL *pending = [machine.URL URLByAppendingPathComponent:@"State/PendingConfiguration.plist"];
                NSDictionary *invalid = @{@"Settings":@{@"CPUCount":@0}};
                NSCAssert([invalid writeToURL:pending atomically:YES] && ![prepared verifyLaunchConfiguration:&error] &&
                          [error.userInfo[@"Setting"] isEqual:@"CPUCount"], @"Name the late invalid setting");
            } @finally { close(fd); }
            NSCAssert(![machine prepareConfigurationForLaunch:&error] && [error.userInfo[@"Setting"] isEqual:@"CPUCount"] &&
                      [machine saveSettings:@{@"CPUCount":@4} error:nil] &&
                      [machine prepareConfigurationForLaunch:&error], @"Restart succeeds after correction");
            fd = open([machine.URL URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation, O_RDWR);
            NSCAssert(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB), @"Hold the new session lock");
            @try {
                NSCAssert(![prepared verifyLaunchConfiguration:&error] && [machine verifyLaunchConfiguration:nil],
                          @"Detect a newer base even after a second writer retired the late queue");
            } @finally { close(fd); }
        } @finally { [fixture tearDown]; }
    }
    // Two writers, lock contention, rename and retry.
    {
        WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:YES];
        @try {
            VIMMachine *first = fixture.machine, *second = [VIMMachine loadURL:first.URL error:nil];
            NSDictionary *launch = first.configuration;
            NSURL *pending = [first.URL URLByAppendingPathComponent:@"State/PendingConfiguration.plist"];
            NSMutableDictionary *seed = [fixture.snapshot[@"Pending"] mutableCopy];
            seed[@"Metadata"] = @{@"Revision":@7};
            NSCAssert(second && [seed writeToURL:pending atomically:YES] && [first rename:@"Queued" error:nil],
                      @"Seed two writers, a queued description, metadata and a rename");
            VIMSettingsResult *result = [second saveSettingsWithResult:@{@"DynamicResolutionEnabled":@YES, @"NeptuneBackend":@"d3dmetal"}];
            NSCAssert((result.state == VIMSettingsQueued && !result.error &&
                       [result.previousValues isEqual:@{@"DynamicResolutionEnabled":@NO, @"NeptuneBackend":@"dxmt"}]),
                      @"Live edit records previous values");
            result = [first saveSettingsWithResult:@{@"Description":@"Revised", @"SSHEnabled":@YES, @"SSHPort":@1445}];
            NSCAssert(result.state == VIMSettingsQueued && !result.error &&
                      [result.previousValues[@"Description"] isEqual:@"Existing edit"],
                      @"Previous values include another writer's pending work");
            NSDictionary *staged = fixture.snapshot;
            NSCAssert([staged[@"Pending"][@"Metadata"] isEqual:seed[@"Metadata"]] &&
                      [staged[@"Pending"][@"RequestedBundleName"] isEqual:@"Queued"] &&
                      [staged[@"Machine"] isEqual:launch] && [first.configuration isEqual:launch],
                      @"Staging preserves metadata and launch snapshots");
            NSData *bytes = [NSData dataWithContentsOfURL:pending];
            result = [second saveSettingsWithResult:@{@"FileSharingEnabled":@YES, @"CPUCount":@8}];
            NSCAssert(result.state == VIMSettingsRejected && [result.error.userInfo[@"Setting"] isEqual:@"Forwarding"] &&
                      [[NSData dataWithContentsOfURL:pending] isEqual:bytes],
                      @"Queued SSH port blocks a conflicting enable and the entire accompanying CPU edit");

            [fixture unlock];
            NSURL *lock = [first.URL URLByAppendingPathComponent:@"State/Configuration.lock"];
            int fd = open(lock.fileSystemRepresentation, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
            NSCAssert(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0, @"Hold configuration lock");
            @try {
                result = [first saveSettingsWithResult:@{@"CPUCount":@8}];
                NSCAssert(result.state == VIMSettingsRejected && result.error && ![second applyPendingChanges:nil] &&
                          [[NSData dataWithContentsOfURL:pending] isEqual:bytes] && [fixture.snapshot isEqual:staged],
                          @"Busy configuration lock prevents staging and publication");
            } @finally { close(fd); }
            NSMutableDictionary *expected = [launch mutableCopy];
            [expected addEntriesFromDictionary:@{@"Description":@"Revised", @"DynamicResolutionEnabled":@YES,
                @"NeptuneBackend":@"d3dmetal", @"SSHEnabled":@YES, @"SSHPort":@1445}];
            NSCAssert([first applyPendingChanges:nil] && [first.name isEqual:@"Queued"] &&
                      [first.configuration isEqual:expected] && ![fixture.snapshot[@"Pending"] count],
                      @"Retry publishes the complete batch after shutdown");
            VIMMachine *stale = [VIMMachine loadURL:first.URL error:nil];
            NSCAssert([stale.configuration isEqual:expected] && [first saveSettings:@{@"CPUCount":@6} error:nil],
                      @"A second stopped writer starts from the published package");
            result = [stale saveSettingsWithResult:@{@"ClipboardEnabled":@NO}];
            [expected addEntriesFromDictionary:@{@"CPUCount":@6, @"ClipboardEnabled":@NO}];
            NSCAssert(result.state == VIMSettingsPublished && !result.error &&
                      [[VIMMachine loadURL:first.URL error:nil].configuration isEqual:expected],
                      @"An older model preserves a newer writer's published edit");
        } @finally { [fixture tearDown]; }
    }
    // Independent pending groups, blocked publication, corrective edit, and macOS battery restriction.
    {
        WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:NO];
        @try {
            VIMMachine *machine = fixture.machine;
            NSURL *pending = [machine.URL URLByAppendingPathComponent:@"State/PendingConfiguration.plist"];
            NSDictionary *base = machine.configuration;
            NSMutableDictionary *expected = [base mutableCopy];
            expected[@"Description"] = @"Independent";
            for (NSDictionary *bad in @[
                @{@"DragAndDropEnabled":@YES}, @{@"CPUCount":@0}, @{@"PassthroughOpenGLEnabled":@NO},
                @{@"SSHEnabled":@YES, @"FileSharingEnabled":@YES, @"SSHPort":@1445},
                @{@"SharedFolders":@[@{}]}
            ]) {
                NSMutableDictionary *values = [bad mutableCopy];
                values[@"Description"] = expected[@"Description"];
                NSDictionary *queue = @{@"Settings":values, @"RequestedBundleName":@"Waiting"};
                NSCAssert([queue writeToURL:pending atomically:YES], @"Write legacy queue");
                NSData *bytes = [NSData dataWithContentsOfURL:pending];
                NSError *readError = nil, *publishError = nil;
                NSCAssert([[machine editableConfigurationWithError:&readError] isEqual:expected] &&
                          readError.userInfo[@"Setting"] && [machine.configuration isEqual:base],
                          @"Editor isolates the invalid group %@ and reports it", bad.allKeys);
                NSCAssert(![machine applyPendingChanges:&publishError] &&
                          [publishError.userInfo[@"Setting"] isEqual:readError.userInfo[@"Setting"]] &&
                          [[NSData dataWithContentsOfURL:pending] isEqual:bytes] && [fixture.snapshot[@"Machine"] isEqual:base],
                          @"No partial publication or relocation when %@ is invalid", bad.allKeys);
            }
            NSDictionary *legacy = @{@"Settings":@{@"DynamicResolutionEnabled":@YES, @"ClipboardEnabled":@"bad"},
                                     @"RequestedBundleName":@"Repaired", @"Metadata":@"keep"};
            NSCAssert([legacy writeToURL:pending atomically:YES], @"Write mixed pending preferences");
            VIMSettingsResult *result = [machine saveSettingsWithResult:@{@"Description":@"Independent"}];
            [expected addEntriesFromDictionary:@{@"DynamicResolutionEnabled":@YES}];
            NSDictionary *blocked = fixture.snapshot;
            NSCAssert(result.state == VIMSettingsQueued && result.error.userInfo[@"Setting"] &&
                      [machine.editableConfiguration isEqual:expected] && [blocked[@"Machine"] isEqual:base] &&
                      [blocked[@"Pending"][@"Metadata"] isEqual:@"keep"] &&
                      [blocked[@"Pending"][@"Settings"][@"ClipboardEnabled"] isEqual:@"bad"],
                      @"Valid work is durable while a bad queued value blocks publication");
            result = [machine saveSettingsWithResult:@{@"ClipboardEnabled":@NO}];
            [expected addEntriesFromDictionary:@{@"ClipboardEnabled":@NO}];
            NSCAssert(result.state == VIMSettingsPublished && !result.error && [machine.name isEqual:@"Repaired"] &&
                      ![fixture.snapshot[@"Pending"] count] && [[VIMMachine loadURL:machine.URL error:nil].configuration isEqual:expected],
                      @"Correcting the invalid key publishes the entire queue");
        } @finally { [fixture tearDown]; }

        NSURL *mac = Fixture(root, @"Battery Replay");
        VIMMachine *machine = [VIMMachine loadURL:mac error:nil];
        NSDictionary *queue = @{@"Settings":@{@"PassPowerStatus":@YES, @"ClipboardEnabled":@NO}};
        NSURL *pending = [mac URLByAppendingPathComponent:@"State/PendingConfiguration.plist"];
        NSError *error = nil;
        NSCAssert([queue writeToURL:pending atomically:YES] && ![machine applyPendingChanges:&error] &&
                  [error.userInfo[@"Setting"] isEqual:@"PassPowerStatus"] && !machine.editableConfiguration[@"PassPowerStatus"] &&
                  [machine.editableConfiguration[@"ClipboardEnabled"] isEqual:@NO],
                  @"Replay enforces the macOS battery restriction independently of clipboard");
    }
    // Malformed & unreadable PendingConfiguration.plist preservation, and replaced Machine.plist detection.
    {
        WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:NO];
        @try {
            VIMMachine *machine = fixture.machine;
            NSURL *base = [machine.URL URLByAppendingPathComponent:@"Machine.plist"];
            NSURL *pending = [machine.URL URLByAppendingPathComponent:@"State/PendingConfiguration.plist"];
            NSFileManager *fm = NSFileManager.defaultManager;
            NSError *pendingError = nil;
            for (id malformed in @[[@"<plist>" dataUsingEncoding:NSUTF8StringEncoding], @[], @{@"Settings":@[]},
                                   @{@"RequestedBundleName":@"../escape"}]) {
                NSCAssert([malformed writeToURL:pending atomically:YES], @"Seed malformed pending file");
                NSData *bytes = [NSData dataWithContentsOfURL:pending];
                NSError *error = nil;
                NSCAssert([[machine editableConfigurationWithError:&error] isEqual:machine.configuration] && error &&
                          ![machine saveSettings:@{@"CPUCount":@8} error:nil] && ![machine rename:@"Lost" error:nil] &&
                          ![machine applyPendingChanges:nil] && [[NSData dataWithContentsOfURL:pending] isEqual:bytes],
                          @"Malformed pending files must survive reads, edits, renames and publication intact");
                if (!pendingError) pendingError = error;
            }
            NSCAssert([fm removeItemAtURL:pending error:nil] &&
                      [fm createDirectoryAtURL:pending withIntermediateDirectories:NO attributes:nil error:nil],
                      @"Put an unreadable entry at the queue path");
            VIMSettingsResult *result = [machine saveSettingsWithResult:@{@"CPUCount":@8}];
            BOOL directory = NO;
            NSCAssert(result.state == VIMSettingsRejected && result.error && ![machine applyPendingChanges:nil] &&
                      [fm fileExistsAtPath:pending.path isDirectory:&directory] && directory,
                      @"An unreadable entry must never be treated as a missing queue");
            NSCAssert([fm removeItemAtURL:pending error:nil], @"Restore the fixture");
            NSDictionary *queue = @{@"Settings":@{@"Description":@"Preserve"}};
            NSCAssert([queue writeToURL:pending atomically:YES], @"Seed pending work before replacing the base");
            NSData *bytes = [NSData dataWithContentsOfURL:pending];
            for (NSDictionary *mutation in @[@{@"FirmwareSource":@"unknown"}, @{@"Identifier":NSUUID.UUID.UUIDString}]) {
                NSMutableDictionary *replacement = [machine.configuration mutableCopy];
                [replacement addEntriesFromDictionary:mutation];
                NSCAssert([replacement writeToURL:base atomically:YES], @"Replace the disk baseline");
                result = [machine saveSettingsWithResult:@{@"CPUCount":@8}];
                NSCAssert(result.state == VIMSettingsRejected && result.error &&
                          ![result.error.localizedDescription isEqual:pendingError.localizedDescription] &&
                          ![machine rename:@"Lost" error:nil] && ![machine applyPendingChanges:nil] &&
                          [[NSData dataWithContentsOfURL:pending] isEqual:bytes] && [fixture.snapshot[@"Machine"] isEqual:replacement],
                          @"Reject a corrupt or different machine without touching either plist");
            }
            NSMutableDictionary *external = [machine.configuration mutableCopy];
            external[@"SSHPort"] = @1445;
            queue = @{@"Settings":@{@"SSHEnabled":@YES, @"FileSharingEnabled":@YES}};
            NSCAssert([queue writeToURL:pending atomically:YES] && [external writeToURL:base atomically:YES],
                      @"A newer valid baseline introduces a conflict only when combined with pending work");
            NSError *error = nil;
            NSCAssert(![machine applyPendingChanges:&error] && [error.userInfo[@"Setting"] isEqual:@"Forwarding"] &&
                      [fixture.snapshot[@"Machine"] isEqual:external] && [fixture.snapshot[@"Pending"] isEqual:queue],
                      @"Publication rechecks queued dependencies against the latest trusted base");
            result = [machine saveSettingsWithResult:@{@"FileSharingPort":@2222}];
            [external addEntriesFromDictionary:queue[@"Settings"]];
            external[@"FileSharingPort"] = @2222;
            NSCAssert(result.state == VIMSettingsPublished && !result.error && [machine.configuration isEqual:external],
                      @"A corrective port edit combines both queued flags with the latest assignment");
        } @finally { [fixture tearDown]; }
    }
    puts("PASS: safe ReadPending, independent pending groups, launch lock, and two-writer staging lifecycle");
}

static void TestMachineCollections(NSURL *root) {
    WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:YES];
    @try {
        NSError *error = nil;
        VIMMachine *a = fixture.machine;
        VIMMachine *b = [VIMMachine loadURL:a.URL error:&error];
        NSCAssert(b, @"Second writer loads: %@", error);
        NSDictionary *launch = a.configuration;
        NSDictionary *online = launch[@"SharedFolders"][0];
        NSDictionary *offline = @{@"Name":@"aDDeD", @"Path":@"/missing/folder/../backup",
                                  @"ReadOnly":@YES, @"Metadata":@{@"keep":@42}};
        NSDictionary *seed = @{@"SharedFolders":@[online, offline]};
        VIMCollectionEdit add = VIMAddSharedFolder(fixture.addURL);
        NSCAssert([b saveSettings:seed error:&error] && [a saveCollectionEdit:add error:&error],
                  @"Add uses the latest list: %@", error);
        NSArray *entries = b.editableConfiguration[@"SharedFolders"];
        NSCAssert(entries.count == 3 && [entries[1] isEqual:offline] && [entries[2][@"Name"] isEqual:@"Added-2"] &&
                  [entries[2][@"Path"] isEqual:fixture.addURL.path],
                  @"Resolve ASCII name collisions against unavailable shares without changing their paths");
        // Duplicate path add is a clean no-op.
        NSCAssert([a saveCollectionEdit:VIMAddSharedFolder(fixture.addURL) error:&error] &&
                  [b.editableConfiguration[@"SharedFolders"] isEqual:entries],
                  @"Adding an already-shared path is a no-op");

        VIMCollectionEdit change = VIMChangeSharedFolder(offline, @NO);
        NSCAssert([b saveCollectionEdit:VIMChangeSharedFolder(online, nil) error:&error] &&
                  [a saveCollectionEdit:change error:&error], @"Removing a different row must not invalidate a selection: %@", error);
        NSMutableDictionary *edited = [offline mutableCopy];
        edited[@"ReadOnly"] = @NO;
        NSArray *after = @[edited, entries[2]];
        NSCAssert([b.editableConfiguration[@"SharedFolders"] isEqual:after], @"Keep unrelated edits, order, paths and metadata");
        NSDictionary *before = fixture.snapshot;
        NSURL *missing = [root URLByAppendingPathComponent:NSUUID.UUID.UUIDString];
        NSCAssert(![b saveCollectionEdit:VIMChangeSharedFolder(offline, nil) error:&error] &&
                  [error.userInfo[@"Setting"] isEqual:@"SharedFolders"] &&
                  ![a saveCollectionEdit:VIMChangeSharedFolder(online, @YES) error:&error] &&
                  ![b saveCollectionEdit:VIMChangeSharedFolder(edited, @2) error:&error] &&
                  ![a saveCollectionEdit:VIMAddSharedFolder(missing) error:&error] && [before isEqual:fixture.snapshot],
                  @"Changed or missing selections and invalid edits leave older queued work intact");

        VIMCollectionEdit insert = VIMImageSlotEdit(3, @"", @"/images/third.iso");
        NSCAssert([b saveCollectionEdit:VIMImageSlotEdit(1, @"", @"/images/first.iso") error:&error] &&
                  [a saveCollectionEdit:insert error:&error], @"Independent slots merge across writers: %@", error);
        NSArray *images = @[@"/images/first.iso", @"", @"/images/third.iso"];
        NSCAssert([b.editableConfiguration[@"AdditionalMedia"] isEqual:images], @"Retain the earlier slot");
        before = fixture.snapshot;
        NSCAssert(![b saveCollectionEdit:insert error:&error] && [before isEqual:fixture.snapshot],
                  @"Reject changes when the displayed slot has been replaced");
        NSDictionary *removed = @{@1:@"/images/previous.iso", @3:@"/images/third.iso"};
        NSCAssert([b saveCollectionEdit:VIMForgetImages(removed) error:&error] &&
                  [a.editableConfiguration[@"AdditionalMedia"] isEqual:@[@"/images/first.iso"]],
                  @"Background cleanup skips newer selections and trims cleared slots");

        NSDictionary *queued = a.editableConfiguration;
        NSCAssert([launch isEqual:a.configuration] && [launch isEqual:b.configuration], @"Launch snapshots stay frozen");
        [fixture unlock];
        NSCAssert([b applyPendingChanges:&error] && [[[VIMMachine loadURL:a.URL error:&error] configuration] isEqual:queued],
                  @"Publish and reopen all independent collection changes: %@", error);
    } @finally {
        [fixture tearDown];
    }
    puts("PASS: two-writer shared-folder and image-slot edits preserve independent changes and reject stale selections");
}
static void TestSettingsNotifications(void) {
    WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:YES];
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    __block unsigned edits = 0, scans = 0;
    __block NSDictionary *lastInfo = nil;
    id library = [center addObserverForName:@"VIMLibraryChanged" object:nil queue:nil
                                usingBlock:^(NSNotification *note) { scans++; }];
    id settings = [center addObserverForName:VIMMachineSettingsChanged object:fixture.machine queue:nil
                                 usingBlock:^(NSNotification *note) {
        edits++;
        lastInfo = note.userInfo;
        // Lock must already be released when the notification is delivered.
        NSError *err = nil;
        NSDictionary *values = [fixture.machine editableConfigurationWithError:&err];
        NSCAssert(!err && values != nil, @"Configuration lock must be released before VIMMachineSettingsChanged");
    }];
    @try {
        NSCAssert([fixture.machine saveSettings:@{@"ClipboardEnabled":@NO} error:nil], @"Queue valid edit");
        NSCAssert(edits == 1 && !scans &&
                  [lastInfo[@"Identifier"] isEqual:fixture.machine.configuration[@"Identifier"]] &&
                  [lastInfo[@"Keys"] isEqual:[NSSet setWithObject:@"ClipboardEnabled"]] &&
                  [lastInfo[@"Changes"] isEqual:@{@"ClipboardEnabled":@NO}] &&
                  ![lastInfo[@"Published"] boolValue],
                  @"Queued edit posts targeted VIMMachineSettingsChanged without VIMLibraryChanged");
        NSCAssert(![fixture.machine saveSettings:@{@"ClipboardEnabled":@2} error:nil] && edits == 1 && !scans,
                  @"Rejected edit must not post VIMMachineSettingsChanged");
        NSCAssert([fixture.machine saveSettingsWithResult:@{}].state == VIMSettingsUnchanged && edits == 1 && !scans,
                  @"Unchanged edit must not post VIMMachineSettingsChanged");
        [fixture unlock];
        NSCAssert([fixture.machine saveSettings:@{@"CPUCount":@4} error:nil], @"Publish stopped edit");
        NSCAssert(edits == 2 && !scans &&
                  [lastInfo[@"Keys"] isEqual:[NSSet setWithObject:@"CPUCount"]] &&
                  [lastInfo[@"Published"] boolValue],
                  @"Published edit sets Published=@YES without broad library scan");
    } @finally {
        [center removeObserver:settings];
        [center removeObserver:library];
        [fixture tearDown];
    }
    puts("PASS: VIMMachineSettingsChanged delivers targeted keys outside locks without VIMLibraryChanged");
}

static void CheckModernSetupProfiles(NSURL *root) {
    for(NSString *guest in @[@"mojave",@"catalina",@"bigsur"]){
        NSCAssert([VIMAutomaticSetup supportsGuest:guest],@"Modern creation controls are supported");
        NSURL *URL=Fixture(root,@"Automatic Setup");
        NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:[URL URLByAppendingPathComponent:@"Machine.plist"]] mutableCopy];
        config[@"Guest"]=guest;config[@"InstallState"]=@"installing";config[@"InstallerMedia"]=@"Installation/Installer.iso";
        [NSFileManager.defaultManager createDirectoryAtURL:[URL URLByAppendingPathComponent:@"Installation"] withIntermediateDirectories:YES attributes:nil error:nil];
        [@"fixture" writeToURL:[URL URLByAppendingPathComponent:@"Installation/Installer.iso"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
        [config writeToURL:[URL URLByAppendingPathComponent:@"Machine.plist"] atomically:YES];
        NSString *volume=NSUUID.UUID.UUIDString;
        [@{@"FormatVersion":@1,@"VolumeUUID":volume,@"Filesystem":@"HFS+"} writeToURL:[URL URLByAppendingPathComponent:@"State/InstallationTarget.plist"] atomically:YES];
        NSError *error=nil;VIMMachine *machine=[VIMMachine loadURL:URL error:&error];NSCAssert(machine,@"Modern target loads: %@",error);
        NSDictionary *profile=@{@"FormatVersion":@1,@"Enabled":@YES,@"Username":@"newuser",@"FileSharing":@YES,@"RemoteLogin":@YES,@"AutomaticLogin":@YES,@"CredentialIdentifier":NSUUID.UUID.UUIDString};
        NSCAssert([machine saveAutomaticSetup:profile error:&error],@"Native setup policy saves for %@: %@",guest,error);
        NSDictionary *saved=[NSDictionary dictionaryWithContentsOfURL:[URL URLByAppendingPathComponent:@"State/AutomaticSetup.plist"]];
        NSCAssert([saved[@"Guest"] isEqual:guest]&&[saved[@"VolumeUUID"] isEqual:volume]&&!saved[@"Password"],@"New-disk identity, no password on setup media");
    }
    puts("PASS: Mojave Catalina Big Sur native automatic-setup profiles, owned new-disk identity, no password in VM policy");
}
static void CheckUpdateRepairs(NSURL *root) {
    NSFileManager *fm=NSFileManager.defaultManager;
    for(NSString *guest in @[@"mojave",@"catalina",@"bigsur"]) {
        NSURL *URL=Fixture(root,@"Update");
        NSURL *configuration=[URL URLByAppendingPathComponent:@"Machine.plist"];
        NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:configuration] mutableCopy];
        config[@"Guest"]=guest;config[@"InstallState"]=@"installed";[config writeToURL:configuration atomically:YES];
        VIMMachine *machine=[VIMMachine loadURL:URL error:nil];NSCAssert(machine,@"Update fixture loads");
        NSString *identity=NSUUID.UUID.UUIDString;
        NSDictionary *prior=@{@"FormatVersion":@1,@"TransactionID":identity,@"Phase":@"graphics-verified",
            @"Preparation":@{@"TransactionID":identity,@"GuestReport":@{@"Guest":guest,@"ProductBuildVersion":@"old-build",@"VolumeUUID":@"same-volume"}},
            @"GuestResult":@{@"TransactionID":identity,@"Phase":@"awaiting-reboot",@"FilesPublished":@YES,@"RebootRequired":@YES,
                @"ProductBuildVersion":@"old-build",@"VolumeUUID":@"same-volume"},
            @"PostBootVerification":@{@"TransactionID":identity,@"VerifiedAfterReboot":@YES,@"MetalCommandVerified":@YES,
                @"ProductBuildVersion":@"old-build",@"VolumeUUID":@"same-volume",@"BootSessionUUID":@"old-boot"}};
        NSDictionary *live=@{@"Guest":guest,@"InstalledSystemCandidate":@YES,@"DesktopRunning":@YES,
            @"LiveRoot":@YES,@"KernelMatchesSystem":@YES,@"ProductBuildVersion":@"new-build",
            @"VolumeUUID":@"same-volume",@"BootSessionUUID":@"new-boot"};
        NSURL *journal=[URL URLByAppendingPathComponent:@"State/GuestInstallation.plist"];
        NSURL *claims=[URL URLByAppendingPathComponent:@"State/UpdateRepairs"];
        for(NSUInteger test=0;test<16;test++) {
            NSMutableDictionary *state=[prior mutableCopy],*report=[live mutableCopy];
            switch(test) {
                case 0:report[@"ProductBuildVersion"]=@"old-build";break;
                case 1:report[@"VolumeUUID"]=@"different-volume";break;
                case 2:report[@"InstalledSystemCandidate"]=@NO;break;
                case 3:report[@"KernelMatchesSystem"]=@NO;break;
                case 4:report[@"LiveRoot"]=@NO;break;
                case 5:report[@"BootSessionUUID"]=@"old-boot";break;
                case 6:report[@"Guest"]=@"unsupported";break;
                case 7:report[@"ProductBuildVersion"]=@"../../outside";break;
                case 8:[state removeObjectForKey:@"PostBootVerification"];break;
                case 9:state[@"Phase"]=@"publishing";break;
                case 10:state[@"Phase"]=@"outcome-unknown";break;
                case 11:state[@"Phase"]=@"rolled-back";break;
                case 12:{NSMutableDictionary *v=[state[@"PostBootVerification"] mutableCopy];v[@"MetalCommandVerified"]=@NO;state[@"PostBootVerification"]=v;break;}
                case 13:state[@"TransactionID"]=@"not-a-uuid";break;
                case 14:state[@"Preparation"]=@"invalid";break;
                case 15:state[@"GuestResult"]=@{};break;
            }
            [state writeToURL:journal atomically:YES];NSError *error=nil;
            NSCAssert(![machine claimAutomaticUpdateRepairWithGuestReport:report error:&error]&&!error,@"Ineligible update case %lu rejected without a write: %@",test,error);
            NSCAssert(![fm fileExistsAtPath:claims.path],@"No claim for ineligible evidence");
        }
        [prior writeToURL:journal atomically:YES];NSError *error=nil;
        NSCAssert([machine claimAutomaticUpdateRepairWithGuestReport:live error:&error],@"New build on verified same-volume desktop claims repair: %@",error);
        NSDictionary *record=[NSDictionary dictionaryWithContentsOfURL:[claims URLByAppendingPathComponent:@"new-build.plist"]];
        NSCAssert([record[@"GuestReport"] isEqual:live]&&[record[@"PreviousTransactionID"] isEqual:identity]&&[record[@"MachineIdentifier"] isEqual:config[@"Identifier"]],@"Claim retains both sides of the update");
        NSCAssert([[NSDictionary dictionaryWithContentsOfURL:journal] isEqual:prior],@"Claim never archives or rewrites the old transaction");
        VIMMachine *reopened=[VIMMachine loadURL:URL error:nil];error=nil;
        NSCAssert(![reopened claimAutomaticUpdateRepairWithGuestReport:live error:&error]&&!error,@"Relaunch never repeats a claimed attempt: %@",error);
        NSMutableDictionary *missing=[prior mutableCopy];
        missing[@"PreviousPostBootVerification"]=missing[@"PostBootVerification"];
        [missing removeObjectForKey:@"PostBootVerification"];
        missing[@"Phase"]=@"outcome-unknown";missing[@"ReconciliationError"]=@"Old verifier removed by update";
        [missing writeToURL:journal atomically:YES];
        NSCAssert([reopened claimAutomaticUpdateRepairWithGuestReport:live error:&error],@"Recover pre-dispatch read failure of a verified old transaction");
        NSCAssert(![reopened claimAutomaticUpdateRepairWithGuestReport:live error:&error],@"Missing-verifier recovery is durable and runs at most once");
        NSMutableDictionary *newAttempt=[missing mutableCopy];newAttempt[@"TransactionID"]=NSUUID.UUID.UUIDString;
        [newAttempt writeToURL:journal atomically:YES];
        NSCAssert(![reopened claimAutomaticUpdateRepairWithGuestReport:live error:&error],@"An uncertain new write cannot reuse old verification or claim");
        // A failed read-only old-build verification must not erase the proven
        // earlier success needed to repair the newly installed guest build.
        NSMutableDictionary *reconciled=[prior mutableCopy];
        reconciled[@"PreviousPostBootVerification"]=reconciled[@"PostBootVerification"];
        [reconciled removeObjectForKey:@"PostBootVerification"];reconciled[@"Phase"]=@"awaiting-reboot";
        [reconciled writeToURL:journal atomically:YES];
        NSMutableDictionary *next=[live mutableCopy];next[@"ProductBuildVersion"]=@"another-build";next[@"BootSessionUUID"]=@"another-boot";
        NSCAssert([reopened claimAutomaticUpdateRepairWithGuestReport:next error:&error],@"Earlier read-only failure retains valid update evidence: %@",error);
        next[@"ProductBuildVersion"]=@"headless-build";next[@"DesktopRunning"]=@NO;
        NSCAssert([reopened claimAutomaticUpdateRepairWithGuestReport:next error:&error],@"A verified update can repair before WindowServer/Finder becomes usable: %@",error);
        NSCAssert([fm contentsOfDirectoryAtPath:claims.path error:nil].count==3,@"One claim per target build");
        NSURL *display=[URL URLByAppendingPathComponent:@"State/UpdateDisplay.plist"];
        [@{@"FormatVersion":@1,@"Guest":guest,@"PreviousTransactionID":identity,
           @"PreviousBuild":@"old-build",@"VolumeUUID":@"same-volume"} writeToURL:display atomically:YES];
        NSCAssert(machine.requiresInstallerDisplay,@"Software display persists even after updater clears NVRAM");
        NSCAssert(machine.hasPendingGuestUpdate,@"Update keeps the installation activity after updater clears NVRAM");
        NSString *fresh=NSUUID.UUID.UUIDString;
        NSMutableDictionary *repaired=[prior mutableCopy];repaired[@"Phase"]=@"awaiting-reboot";repaired[@"TransactionID"]=fresh;
        repaired[@"Preparation"]=@{@"TransactionID":fresh,@"GuestReport":live};
        repaired[@"GuestResult"]=@{@"TransactionID":fresh,@"Phase":@"awaiting-reboot",@"FilesPublished":@YES,@"RebootRequired":@YES,
            @"ProductBuildVersion":@"new-build",@"VolumeUUID":@"same-volume"};
        [repaired removeObjectForKey:@"PostBootVerification"];[repaired writeToURL:journal atomically:YES];
        NSCAssert(!machine.requiresInstallerDisplay,@"Fresh completed repair returns to PVG for postboot verification");
        NSCAssert(machine.hasPendingGuestUpdate,@"Published graphics still await new-boot verification");
        repaired[@"Phase"]=@"graphics-verified";
        repaired[@"PostBootVerification"]=@{@"TransactionID":fresh,@"VerifiedAfterReboot":@YES,@"MetalCommandVerified":@YES,
            @"ProductBuildVersion":@"new-build",@"VolumeUUID":@"same-volume",@"BootSessionUUID":@"new-boot"};
        [repaired writeToURL:journal atomically:YES];
        NSCAssert(!machine.hasPendingGuestUpdate,@"Verified new-build recovery releases the update activity");
        repaired[@"Phase"]=@"publishing";[repaired writeToURL:journal atomically:YES];
        NSCAssert(machine.requiresInstallerDisplay,@"Interrupted publication never enables PVG");
        NSCAssert(machine.hasPendingGuestUpdate,@"Interrupted publication does not release update activity");
    }
    puts("PASS: minor-update repair claims for Mojave/Catalina/Big Sur, evidence guards, old-journal preservation, relaunch deduplication");
}
static void CheckNativeBigSurDisplay(NSURL *root) {
    NSURL *URL=Fixture(root,@"Native Big Sur");
    NSURL *configuration=[URL URLByAppendingPathComponent:@"Machine.plist"];
    NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:configuration] mutableCopy];
    config[@"Guest"]=@"bigsur";config[@"InstallState"]=@"installing";config[@"InstallerMedia"]=@"Installation/Installer.iso";
    [NSFileManager.defaultManager createDirectoryAtURL:[URL URLByAppendingPathComponent:@"Installation"] withIntermediateDirectories:YES attributes:nil error:nil];
    [@"fixture" writeToURL:[URL URLByAppendingPathComponent:@"Installation/Installer.iso"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    [config writeToURL:configuration atomically:YES];
    VIMMachine *machine=[VIMMachine loadURL:URL error:nil];NSCAssert(machine,@"Native display fixture loads");
    NSDictionary *report=@{@"Guest":@"bigsur",@"LiveRoot":@YES,@"KernelMatchesSystem":@YES,
        @"InstalledRootPresent":@YES,@"NativePVGAvailable":@YES,@"SetupComplete":@NO,
        @"RecoveryToolsPresent":@NO,@"InstallerMarkers":@[],@"VolumeUUID":NSUUID.UUID.UUIDString,
        @"BootSessionUUID":NSUUID.UUID.UUIDString,@"ProductBuildVersion":@"20G1426"};
    for(NSString *key in @[@"Guest",@"LiveRoot",@"KernelMatchesSystem",@"InstalledRootPresent",@"NativePVGAvailable",@"SetupComplete",@"RecoveryToolsPresent",@"InstallerMarkers",@"VolumeUUID",@"BootSessionUUID"]){
        NSMutableDictionary *wrong=[report mutableCopy];[wrong removeObjectForKey:key];
        NSCAssert(![machine prepareNativeBigSurDisplayWithGuestReport:wrong error:nil],@"Incomplete %@ evidence refused",key);
    }
    NSCAssert(machine.requiresInstallerDisplay,@"New Big Sur starts with installer VGA");
    NSCAssert([machine prepareNativeBigSurDisplayWithGuestReport:report error:nil],@"Installed native PVG admitted before Setup Assistant completes");
    NSCAssert(!machine.requiresInstallerDisplay&&!machine.hasPublishedGuestGraphics,@"Native display does not fabricate graphics setup completion");
    NSCAssert([machine.configuration[@"InstallState"] isEqual:@"installing"]&&machine.configuration[@"InstallerMedia"],@"Native handoff retains installation and media");
    puts("PASS: native Big Sur display handoff before account setup, no fabricated graphics completion or installer cleanup");
}
static void CheckHostAssemblyGraphics(NSURL *root) {
    NSURL *URL=Fixture(root,@"Host Assembly"),*configuration=[URL URLByAppendingPathComponent:@"Machine.plist"];
    NSMutableDictionary *settings=[[NSDictionary dictionaryWithContentsOfURL:configuration] mutableCopy];
    settings[@"InstallState"]=@"installed";[settings writeToURL:configuration atomically:YES];
    NSString *volume=NSUUID.UUID.UUIDString,*boot=NSUUID.UUID.UUIDString,*build=@"18G103";
    [@{@"FormatVersion":@1,@"VolumeUUID":volume,@"Filesystem":@"APFS"}
        writeToURL:[URL URLByAppendingPathComponent:@"State/InstallationTarget.plist"] atomically:YES];
    [@{@"FormatVersion":@1,@"Guest":@"mojave",@"VolumeUUID":volume,@"ProductBuildVersion":build,@"Phase":@"awaiting-first-boot"}
        writeToURL:[URL URLByAppendingPathComponent:@"State/HostAssembly.plist"] atomically:YES];
    VIMMachine *machine=[VIMMachine loadURL:URL error:nil];NSCAssert(machine,@"Host fixture loads");
    NSDictionary *live=@{@"Guest":@"mojave",@"InstalledSystemCandidate":@YES,@"LiveRoot":@YES,@"KernelMatchesSystem":@YES,
        @"DesktopRunning":@YES,@"ProductBuildVersion":build,@"VolumeUUID":volume,@"BootSessionUUID":boot};
    NSDictionary *proof=@{@"MetalCommandVerified":@YES,@"ProductBuildVersion":build,@"VolumeUUID":volume,@"BootSessionUUID":boot};
    NSMutableDictionary *next=[live mutableCopy];next[@"ProductBuildVersion"]=@"18G9323";next[@"BootSessionUUID"]=NSUUID.UUID.UUIDString;next[@"DesktopRunning"]=@NO;
    NSCAssert([machine hostAssemblyNeedsGraphicsVerificationWithGuestReport:live]&&!machine.hasPublishedGuestGraphics,@"Unverified build is eligible to check, not yet evidence");
    NSCAssert(machine.hasPendingHostAssemblyVerification,@"Host assembly keeps its first-boot installation activity");
    NSCAssert(![machine canRepairUpdatedSystemWithGuestReport:next error:nil],@"An assembly receipt alone cannot authorize update repair");
    for(NSString *key in @[@"MetalCommandVerified",@"ProductBuildVersion",@"VolumeUUID",@"BootSessionUUID"]){
        NSMutableDictionary *wrong=[proof mutableCopy];wrong[key]=@"wrong";
        NSCAssert(![machine recordHostAssemblyGraphicsVerification:wrong guestReport:live error:nil],@"Unmatched %@ proof rejected",key);
    }
    NSCAssert([machine recordHostAssemblyGraphicsVerification:proof guestReport:live error:nil]&&machine.hasPublishedGuestGraphics,@"Live Metal proof accepted");
    NSCAssert(![machine hostAssemblyNeedsGraphicsVerificationWithGuestReport:live],@"Recorded proof does not poll again");
    NSCAssert(!machine.hasPendingHostAssemblyVerification,@"Verified host assembly releases first-boot activity");
    NSURL *journal=[URL URLByAppendingPathComponent:@"State/GuestInstallation.plist"];
    NSCAssert(![NSFileManager.defaultManager fileExistsAtPath:journal.path],@"No fabricated guest installation transaction");
    NSCAssert(![machine canRepairUpdatedSystemWithGuestReport:live error:nil],@"Same build is not an update");
    NSCAssert([machine claimAutomaticUpdateRepairWithGuestReport:next error:nil],@"Verified same-volume new build can repair before login");
    NSCAssert([machine claimAutomaticUpdateRepairWithGuestReport:next error:nil],@"An untouched preflight claim can recover once without guest journals");
    NSCAssert(![machine claimAutomaticUpdateRepairWithGuestReport:next error:nil],@"A recovered preflight claim is not repeated again");
    [@{@"Phase":@"dispatching"} writeToURL:journal atomically:YES];
    NSCAssert(![machine canRepairUpdatedSystemWithGuestReport:next error:nil],@"An uncertain guest transaction cannot fall back to older host evidence");
    puts("PASS: host-assembled PVG evidence, boot/build/volume matching, and once-per-build update repair");
}
static void CheckOpenGLHostAssemblyActivity(NSURL *root) {
    for(NSString *guest in @[@"tiger",@"leopard",@"snowleopard",@"lion",@"mountainlion",@"mavericks",
                            @"yosemite",@"elcapitan",@"sierra",@"highsierra"]) {
        NSURL *URL=Fixture(root,@"First Desktop"),*configuration=[URL URLByAppendingPathComponent:@"Machine.plist"];
        NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:configuration] mutableCopy];
        config[@"Guest"]=guest;config[@"InstallState"]=@"installed";[config writeToURL:configuration atomically:YES];
        VIMMachine *machine=[VIMMachine loadURL:URL error:nil];NSCAssert(machine,@"OpenGL fixture loads");
        NSCAssert(!machine.hasPendingHostAssemblyVerification&&!machine.hasPendingGuestUpdate,@"Ordinary %@ session needs no installation activity",guest);
        [@{@"FormatVersion":@1,@"Guest":guest,@"Phase":@"awaiting-first-boot"}
            writeToURL:[URL URLByAppendingPathComponent:@"State/HostAssembly.plist"] atomically:YES];
        NSCAssert(machine.hasPendingHostAssemblyVerification,@"%@ first desktop is pending",guest);
        [@{@"Phase":@"graphics-verified",@"Guest":guest,@"MachineIdentifier":config[@"Identifier"]}
            writeToURL:[URL URLByAppendingPathComponent:@"State/LegacyGuestInstallation.plist"] atomically:YES];
        NSCAssert(!machine.hasPendingHostAssemblyVerification,@"%@ pixel-verification completion releases activity",guest);
    }
    puts("PASS: Tiger through High Sierra host-assembly activity ends with OpenGL graphics verification");
}
static void CheckHostStagedBigSurGraphics(NSURL *root) {
    NSURL *URL=Fixture(root,@"Host Big Sur First Boot");
    NSURL *configURL=[URL URLByAppendingPathComponent:@"Machine.plist"];
    NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:configURL] mutableCopy];
    config[@"Guest"]=@"bigsur";config[@"InstallState"]=@"installed";
    [config writeToURL:configURL atomically:YES];
    NSString *volume=NSUUID.UUID.UUIDString;
    [@{@"FormatVersion":@1,@"VolumeUUID":volume,@"Filesystem":@"APFS"}
        writeToURL:[URL URLByAppendingPathComponent:@"State/InstallationTarget.plist"] atomically:YES];
    NSURL *assemblyURL=[URL URLByAppendingPathComponent:@"State/HostAssembly.plist"];
    NSDictionary *valid=@{@"FormatVersion":@1,@"Guest":@"bigsur",@"VolumeUUID":volume,
        @"ProductBuildVersion":@"20G1443",@"Phase":@"awaiting-first-boot",
        @"MachineIdentifier":config[@"Identifier"],@"BootSnapshotUUID":NSUUID.UUID.UUIDString,
        @"BigSurGraphicsStaged":@YES};
    VIMMachine *machine=[VIMMachine loadURL:URL error:nil];NSCAssert(machine,@"Host Big Sur fixture loads");
    [valid writeToURL:assemblyURL atomically:YES];
    NSCAssert(machine.hasHostStagedAssistantGraphics&&!machine.hasPublishedGuestGraphics,
        @"First boot enables registration without inventing Metal readback");
    for(NSString *key in @[@"Guest",@"VolumeUUID",@"Phase",@"MachineIdentifier",@"BootSnapshotUUID",@"BigSurGraphicsStaged"]) {
        NSMutableDictionary *incorrect=[valid mutableCopy];incorrect[key]=@"not verified";
        [incorrect writeToURL:assemblyURL atomically:YES];
        NSCAssert(!machine.hasHostStagedAssistantGraphics,@"Incorrect %@ cannot enable first-boot EFI admission",key);
    }
    puts("PASS: host-built Big Sur EFI admission is separate from live graphics verification");
}
static void CheckMissingSharedInstaller(NSURL *root) {
    NSFileManager *fm = NSFileManager.defaultManager;
    // 1. Relocated library Machines/ + Installers/<UUID>/Media/Installer.iso
    NSURL *lib = [root URLByAppendingPathComponent:[@"RelocatedLib-" stringByAppendingString:NSUUID.UUID.UUIDString]];
    NSURL *machines = [lib URLByAppendingPathComponent:@"Machines"];
    NSString *attemptUUID = NSUUID.UUID.UUIDString;
    NSURL *relocatedISO = [[lib URLByAppendingPathComponent:@"Installers"]
        URLByAppendingPathComponent:[NSString pathWithComponents:@[attemptUUID, @"Media", @"Installer.iso"]]];
    NSCAssert([fm createDirectoryAtURL:machines withIntermediateDirectories:YES attributes:nil error:nil] &&
              [fm createDirectoryAtURL:relocatedISO.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil],
              @"Create relocated library fixture");
    NSCAssert([@"iso-data" writeToURL:relocatedISO atomically:YES encoding:NSUTF8StringEncoding error:nil], @"Write relocated ISO");

    NSString *oldPath = [NSString stringWithFormat:@"/nonexistent/OldLibrary/Installers/%@/Media/Installer.iso", attemptUUID];
    NSURL *vmURL = Fixture(machines, @"Relocated Installer");
    NSURL *configURL = [vmURL URLByAppendingPathComponent:@"Machine.plist"];
    NSMutableDictionary *config = [[NSDictionary dictionaryWithContentsOfURL:configURL] mutableCopy];
    config[@"InstallState"] = @"installing";
    config[@"InstallerMedia"] = oldPath;
    config[@"InstallerMediaKind"] = @"optical";
    config[@"InstallerMediaShared"] = @YES;
    NSCAssert([config writeToURL:configURL atomically:YES], @"Write shared installer config");
    NSURL *ownershipURL = [vmURL URLByAppendingPathComponent:@"Installation/Ownership.plist"];
    NSCAssert([fm createDirectoryAtURL:ownershipURL.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil], @"Create Installation dir");
    NSMutableDictionary *owner = [@{@"FormatVersion":@1, @"MachineIdentifier":config[@"Identifier"],
                                    @"Media":oldPath, @"Size":@8} mutableCopy];
    NSCAssert([owner writeToURL:ownershipURL atomically:YES], @"Write Ownership.plist");

    NSError *error = nil;
    VIMMachine *relocated = [VIMMachine loadURL:vmURL error:&error];
    NSCAssert(relocated && !error, @"VM with relocated shared installer loads: %@", error);
    NSCAssert(!relocated.missingSharedInstaller &&
              [relocated.sharedInstallerURL.URLByResolvingSymlinksInPath.path isEqual:relocatedISO.URLByResolvingSymlinksInPath.path],
              @"Resolve relocated Installers/<UUID>/Media/Installer.iso via Ownership.plist");
    NSCAssert(![relocated detachMissingSharedInstaller:&error] && error && relocated.configuration[@"InstallerMedia"],
              @"Refuse detach while shared installer resolves to an existing file");

    // Size mismatch breaks relocation match, so installer is treated as missing.
    owner[@"Size"] = @99;
    NSCAssert([owner writeToURL:ownershipURL atomically:YES], @"Mutate Ownership size");
    NSCAssert(relocated.missingSharedInstaller && [relocated.sharedInstallerURL.path isEqual:oldPath],
              @"Mismatched Ownership.plist size must not resolve relocated candidate");

    // Running VM (Session.lock held) cannot detach missing shared installer.
    int lockFD = open([vmURL URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation, O_CREAT | O_RDWR, 0600);
    NSCAssert(lockFD >= 0 && flock(lockFD, LOCK_EX | LOCK_NB) == 0, @"Hold Session.lock");
    error = nil;
    NSCAssert(![relocated detachMissingSharedInstaller:&error] && error && relocated.configuration[@"InstallerMedia"],
              @"Refuse detach while VM is running");
    close(lockFD);

    // Stopped VM with missing shared installer detaches cleanly and keeps cache in sync.
    error = nil;
    NSCAssert([relocated detachMissingSharedInstaller:&error] && !error,
              @"Detach missing shared installer while stopped: %@", error);
    NSCAssert(!relocated.missingSharedInstaller && !relocated.sharedInstallerURL &&
              !relocated.configuration[@"InstallerMedia"] &&
              !relocated.configuration[@"InstallerMediaKind"] &&
              !relocated.configuration[@"InstallerMediaShared"],
              @"Detached installer keys removed from in-memory configuration");
    VIMMachine *reloaded = [VIMMachine loadURL:vmURL error:&error];
    NSCAssert(reloaded && !reloaded.configuration[@"InstallerMedia"] && !reloaded.missingSharedInstaller,
              @"Detached installer persisted to Machine.plist: %@", error);
    NSCAssert([relocated saveSettings:@{@"CPUCount":@6} error:&error] && [relocated.configuration[@"CPUCount"] isEqual:@6],
              @"Subsequent saveSettings works after detach: %@", error);

    // 2. Windows 7 VM with missing shared installer ISO stays loadable and detachable.
    NSURL *winURL = Fixture(root, @"Win7 Missing ISO");
    NSURL *winConfigURL = [winURL URLByAppendingPathComponent:@"Machine.plist"];
    NSMutableDictionary *winConfig = [[NSDictionary dictionaryWithContentsOfURL:winConfigURL] mutableCopy];
    winConfig[@"Guest"] = @"win7";
    winConfig[@"FirmwareSource"] = @"seabios";
    winConfig[@"InstallState"] = @"installing";
    winConfig[@"InstallerMedia"] = @"/nonexistent/Windows7SP1.iso";
    winConfig[@"InstallerMediaKind"] = @"optical";
    winConfig[@"InstallerMediaShared"] = @YES;
    NSCAssert([winConfig writeToURL:winConfigURL atomically:YES], @"Write Win7 missing ISO config");
    error = nil;
    VIMMachine *win = [VIMMachine loadURL:winURL error:&error];
    NSCAssert(win && !error && win.windowsGuest && win.missingSharedInstaller &&
              [win.sharedInstallerURL.path isEqual:@"/nonexistent/Windows7SP1.iso"],
              @"Windows 7 VM with missing shared installer ISO remains accessible in Library: %@", error);
    NSCAssert([win detachMissingSharedInstaller:&error] && !win.missingSharedInstaller && !win.configuration[@"InstallerMedia"],
              @"Windows 7 missing shared installer detaches cleanly: %@", error);
    puts("PASS: missing shared installer stays loadable, resolves relocated library media, and detaches safely");
}

static void CheckBatteryPassthrough(NSURL *root) {
    for(NSString *guest in @[@"vista",@"win7"])
        NSCAssert(VIMGuestSupportsBatteryPassthrough(guest),@"%@ should support battery passthrough",guest);
    for(NSString *guest in @[@"tiger",@"mojave",@"catalina",@"bigsur",@"monterey",@"ventura",@"sonoma",@"sequoia",@"tahoe"])
        NSCAssert(!VIMGuestSupportsBatteryPassthrough(guest),@"macOS %@ must not support battery passthrough",guest);

    NSFileManager *fm=NSFileManager.defaultManager;
    NSString *qemuImg=[VIMMachine resolvedQemuImgPath];
    if(!qemuImg.length) {
        NSString *localTool=[fm.currentDirectoryPath stringByAppendingPathComponent:@"Source/Build/QEMU-arm64/qemu-img"];
        if([fm isExecutableFileAtPath:localTool])qemuImg=localTool;
    }
    for(NSString *guest in @[@"win7",@"vista"]) {
        NSError *error=nil;
        VIMMachine *machine=nil;
        if(qemuImg.length&&[fm isExecutableFileAtPath:qemuImg]) {
            NSURL *lib=[root URLByAppendingPathComponent:[@"BatteryLib-" stringByAppendingString:guest] isDirectory:YES];
            machine=[VIMMachine createWindowsGuest:guest name:[@"Battery-" stringByAppendingString:guest] diskGiB:20 cores:2 memoryMiB:2048
                                      installerISO:nil library:lib qemuImage:[NSURL fileURLWithPath:qemuImg] error:&error];
            NSCAssert(machine&&!error,@"%@ createWindowsGuest succeeds: %@",guest,error);
            NSCAssert([machine.configuration[@"PassPowerStatus"] isEqual:@YES],@"%@ defaults PassPowerStatus ON",guest);
            NSCAssert([machine.configuration[@"ModernHTTPSEnabled"] isEqual:@YES],@"%@ defaults ModernHTTPSEnabled ON",guest);
            NSCAssert([machine.configuration[@"RelativeMouseRawInput"] isEqual:@YES],@"%@ defaults RelativeMouseRawInput ON",guest);
        } else {
            NSURL *URL=Fixture(root,[@"Battery-" stringByAppendingString:guest]);
            NSURL *configURL=[URL URLByAppendingPathComponent:@"Machine.plist"];
            NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:configURL] mutableCopy];
            config[@"Guest"]=guest;
            config[@"PassPowerStatus"]=@YES;
            [config writeToURL:configURL atomically:YES];
            machine=[VIMMachine loadURL:URL error:&error];
            NSCAssert(machine&&!error,@"%@ fixture loads: %@",guest,error);
            NSCAssert([machine.configuration[@"PassPowerStatus"] isEqual:@YES],@"%@ defaults PassPowerStatus ON",guest);
        }
        NSCAssert([machine saveSettings:@{@"PassPowerStatus":@NO} error:&error],@"%@ saves PassPowerStatus=@NO: %@",guest,error);
        NSCAssert([machine.configuration[@"PassPowerStatus"] isEqual:@NO],@"%@ persists PassPowerStatus=@NO",guest);
        VIMMachine *reloaded=[VIMMachine loadURL:machine.URL error:&error];
        NSCAssert(reloaded&&[reloaded.configuration[@"PassPowerStatus"] isEqual:@NO],@"%@ reloads PassPowerStatus=@NO: %@",guest,error);
        NSCAssert([reloaded saveSettings:@{@"PassPowerStatus":@YES} error:&error],@"%@ saves PassPowerStatus=@YES: %@",guest,error);
        NSCAssert([reloaded.configuration[@"PassPowerStatus"] isEqual:@YES],@"%@ persists PassPowerStatus=@YES",guest);
        NSCAssert([reloaded saveSettings:@{@"PassPowerStatus":@NO} error:&error],@"%@ resets PassPowerStatus=@NO before live staging: %@",guest,error);

        int lockFd=open([reloaded.URL URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation,O_CREAT|O_RDWR,0600);
        NSCAssert(lockFd>=0&&flock(lockFd,LOCK_EX|LOCK_NB)==0,@"Own live lock for %@",guest);
        NSCAssert([reloaded saveSettings:@{@"PassPowerStatus":@YES} error:&error],@"%@ queues live PassPowerStatus=@YES: %@",guest,error);
        NSCAssert([reloaded.configuration[@"PassPowerStatus"] isEqual:@NO]&&[reloaded.editableConfiguration[@"PassPowerStatus"] isEqual:@YES],
            @"%@ live edit stages without mutating active launch snapshot",guest);
        flock(lockFd,LOCK_UN);close(lockFd);
        NSCAssert([reloaded applyPendingChanges:&error]&&[reloaded.configuration[@"PassPowerStatus"] isEqual:@YES],
            @"%@ applies pending PassPowerStatus=@YES after stop: %@",guest,error);

        for(id invalid in @[@"yes",@2,@(-1),@[],@{}]) {
            error=nil;
            NSCAssert(![reloaded saveSettings:@{@"PassPowerStatus":invalid} error:&error],
                @"%@ rejects non-boolean PassPowerStatus %@",guest,invalid);
        }
    }

    NSURL *macURL=Fixture(root,@"Battery-Mojave");
    NSError *macErr=nil;
    VIMMachine *mojave=[VIMMachine loadURL:macURL error:&macErr];
    NSCAssert(mojave&&!macErr,@"Mojave fixture loads: %@",macErr);
    macErr=nil;
    NSCAssert(![mojave saveSettings:@{@"PassPowerStatus":@YES} error:&macErr]&&macErr!=nil,
        @"Mojave rejects PassPowerStatus=@YES");
    NSCAssert(![mojave.configuration[@"PassPowerStatus"] boolValue],@"Mojave configuration stays without PassPowerStatus");
    puts("PASS: PassPowerStatus persistence, live staging, and macOS rejection");
}

static void CheckNewWindowsSettingsMoveResizeAndArchProbe(NSURL *root) {
    NSFileManager *fm = NSFileManager.defaultManager;
    WindowsSharingFixture *fixture = [[WindowsSharingFixture alloc] initWithMachineClass:VIMMachine.class locked:NO];
    @try {
        VIMMachine *machine = fixture.machine;
        NSError *error = nil;
        NSCAssert([machine.windowsKeyboardMapping isEqual:@"default"], @"Default WindowsKeyboardMapping");
        NSCAssert(!machine.retinaEnabled && !machine.autoDisplayScalingEnabled, @"Default Retina/AutoDisplayScaling");
        NSCAssert(machine.autoFitWidth == 0 && machine.autoFitHeight == 0, @"Default AutoFit dimensions");
        NSCAssert(machine.modernHTTPSEnabled && machine.relativeMouseRawInputEnabled &&
                  !machine.guestToolsFirstRunPromptDismissed && machine.dismissedGuestToolsVersion == nil,
                  @"Default ModernHTTPS, RelativeMouseRawInput, GuestToolsFirstRunPromptDismissed & DismissedGuestToolsVersion");

        NSDictionary *updates = @{
            @"WindowsKeyboardMapping":@"command-to-control",
            @"RetinaEnabled":@YES,
            @"AutoDisplayScalingEnabled":@YES,
            @"AutoFitWidth":@1600,
            @"AutoFitHeight":@900,
            @"ModernHTTPSEnabled":@NO,
            @"RelativeMouseRawInput":@NO,
            @"GuestToolsFirstRunPromptDismissed":@YES,
            @"DismissedGuestToolsVersion":@"1.2|100.90",
        };
        NSCAssert([machine saveSettings:updates error:&error], @"Save new Windows config keys: %@", error);
        NSCAssert([machine.windowsKeyboardMapping isEqual:@"command-to-control"] &&
                  machine.retinaEnabled && machine.autoDisplayScalingEnabled &&
                  machine.autoFitWidth == 1600 && machine.autoFitHeight == 900 &&
                  !machine.modernHTTPSEnabled && !machine.relativeMouseRawInputEnabled &&
                  machine.guestToolsFirstRunPromptDismissed &&
                  [machine.dismissedGuestToolsVersion isEqual:@"1.2|100.90"],
                  @"Read back typed VIMMachine accessors after save");
        VIMMachine *reloaded = [VIMMachine loadURL:machine.URL error:&error];
        NSCAssert(reloaded && [reloaded.windowsKeyboardMapping isEqual:@"command-to-control"] &&
                  reloaded.autoFitWidth == 1600 && reloaded.autoFitHeight == 900 &&
                  !reloaded.modernHTTPSEnabled && !reloaded.relativeMouseRawInputEnabled &&
                  reloaded.guestToolsFirstRunPromptDismissed &&
                  [reloaded.dismissedGuestToolsVersion isEqual:@"1.2|100.90"],
                  @"Reload persisted Windows config keys: %@", error);
        NSDictionary *reenable = @{@"ModernHTTPSEnabled":@YES, @"RelativeMouseRawInput":@YES};
        NSCAssert([machine saveSettings:reenable error:&error] &&
                  machine.modernHTTPSEnabled && machine.relativeMouseRawInputEnabled,
                  @"Toggle ModernHTTPSEnabled and RelativeMouseRawInput back ON: %@", error);

        // Test movePackageToDirectory:error:
        NSURL *destDir = [root URLByAppendingPathComponent:@"MovedVMs" isDirectory:YES];
        NSCAssert([fm createDirectoryAtURL:destDir withIntermediateDirectories:YES attributes:nil error:&error], @"Create move dest: %@", error);
        // Reject moving inside self
        NSCAssert(![machine movePackageToDirectory:machine.URL error:&error] && error, @"Reject moving package inside itself");
        // Reject moving while running (Session.lock held)
        int lockFD = open([machine.URL URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation, O_CREAT | O_RDWR, 0600);
        NSCAssert(lockFD >= 0 && flock(lockFD, LOCK_EX | LOCK_NB) == 0, @"Hold Session.lock for move test");
        error = nil;
        NSCAssert(![machine movePackageToDirectory:destDir error:&error] && error, @"Reject moving while Session.lock held");
        close(lockFD);
        // Reject collision
        NSURL *colliding = [destDir URLByAppendingPathComponent:machine.URL.lastPathComponent];
        NSCAssert([fm createDirectoryAtURL:colliding withIntermediateDirectories:YES attributes:nil error:&error], @"Create colliding item");
        error = nil;
        NSCAssert(![machine movePackageToDirectory:destDir error:&error] && error, @"Reject destination name collision");
        NSCAssert([fm removeItemAtURL:colliding error:&error], @"Remove colliding item");
        // Same-parent no-op
        NSURL *originalURL = machine.URL;
        error = nil;
        NSURL *sameURL = [machine movePackageToDirectory:originalURL.URLByDeletingLastPathComponent error:&error];
        NSCAssert([sameURL isEqual:originalURL] && !error, @"Same-parent move is a no-op");
        // Successful move
        error = nil;
        NSURL *movedURL = [machine movePackageToDirectory:destDir error:&error];
        NSCAssert(movedURL && !error && [movedURL.URLByDeletingLastPathComponent.path isEqual:destDir.URLByResolvingSymlinksInPath.path],
                  @"Move stopped VM package cleanly: %@", error);
        NSCAssert([machine.URL isEqual:movedURL] && ![fm fileExistsAtPath:originalURL.path] && [fm fileExistsAtPath:movedURL.path],
                  @"Package exists only at new destination and machine.URL updated");
    } @finally {
        [fixture tearDown];
    }

    // Test resizePrimaryDiskToGiB:qemuImgPath:error: with real qemu-img when available in workspace
    NSString *qemuImg = [VIMMachine resolvedQemuImgPath];
    if (!qemuImg.length) {
        NSString *localTool = [fm.currentDirectoryPath stringByAppendingPathComponent:@"Source/Build/QEMU-arm64/qemu-img"];
        if ([fm isExecutableFileAtPath:localTool]) qemuImg = localTool;
    }
    if (qemuImg.length && [fm isExecutableFileAtPath:qemuImg]) {
        NSURL *lib = [root URLByAppendingPathComponent:@"ResizeLib" isDirectory:YES];
        NSError *error = nil;
        VIMMachine *vm = [VIMMachine createWindowsGuest:@"win7" name:@"Resize Test" diskGiB:20 cores:2 memoryMiB:2048
                                           installerISO:nil library:lib qemuImage:[NSURL fileURLWithPath:qemuImg] error:&error];
        NSCAssert(vm && !error && vm.diskCapacityBytes == (20ULL << 30), @"Create Windows VM for resize test: %@", error);
        // Reject shrink / same size / over-max
        NSCAssert(![vm resizePrimaryDiskToGiB:20 qemuImgPath:qemuImg error:&error] && error, @"Reject unchanged size");
        error = nil;
        NSCAssert(![vm resizePrimaryDiskToGiB:10 qemuImgPath:qemuImg error:&error] && error, @"Reject shrink");
        error = nil;
        NSCAssert(![vm resizePrimaryDiskToGiB:4096 qemuImgPath:qemuImg error:&error] && error, @"Reject >2048 GiB");
        // Reject when running
        int lockFD = open([vm.URL URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation, O_CREAT | O_RDWR, 0600);
        NSCAssert(lockFD >= 0 && flock(lockFD, LOCK_EX | LOCK_NB) == 0, @"Hold Session.lock for resize test");
        error = nil;
        NSCAssert(![vm resizePrimaryDiskToGiB:32 qemuImgPath:qemuImg error:&error] && error, @"Reject resize while running");
        close(lockFD);
        // Reject when QCOW2 snapshot exists
        NSURL *diskURL = [vm.URL URLByAppendingPathComponent:@"Disks/System.qcow2"];
        NSTask *snapTask = [NSTask new];
        snapTask.executableURL = [NSURL fileURLWithPath:qemuImg];
        snapTask.arguments = @[@"snapshot", @"-c", @"test-snap", diskURL.path];
        NSCAssert([snapTask launchAndReturnError:&error], @"Launch qemu-img snapshot -c");
        [snapTask waitUntilExit];
        NSCAssert(snapTask.terminationStatus == 0, @"Create QCOW2 snapshot");
        error = nil;
        NSCAssert(![vm resizePrimaryDiskToGiB:32 qemuImgPath:qemuImg error:&error] && error, @"Reject resize with QCOW2 snapshot");
        // Delete snapshot and resize cleanly
        NSTask *delSnap = [NSTask new];
        delSnap.executableURL = [NSURL fileURLWithPath:qemuImg];
        delSnap.arguments = @[@"snapshot", @"-d", @"test-snap", diskURL.path];
        NSCAssert([delSnap launchAndReturnError:&error], @"Launch qemu-img snapshot -d");
        [delSnap waitUntilExit];
        NSCAssert(delSnap.terminationStatus == 0, @"Delete QCOW2 snapshot");
        __block BOOL notifiedDiskGiB = NO;
        id observer = [NSNotificationCenter.defaultCenter addObserverForName:VIMMachineSettingsChanged object:vm queue:nil usingBlock:^(NSNotification *note) {
            if ([note.userInfo[@"Keys"] containsObject:@"DiskGiB"]) notifiedDiskGiB = YES;
        }];
        @try {
            error = nil;
            NSCAssert([vm resizePrimaryDiskToGiB:32 qemuImgPath:qemuImg error:&error] && !error, @"Resize disk 20->32 GiB: %@", error);
            NSCAssert(vm.diskCapacityBytes == (32ULL << 30) && [vm.configuration[@"DiskGiB"] isEqual:@32], @"Updated DiskGiB and diskCapacityBytes");
            NSCAssert(notifiedDiskGiB, @"Posted VIMMachineSettingsChanged for DiskGiB");
            VIMMachine *reloaded = [VIMMachine loadURL:vm.URL error:&error];
            NSCAssert(reloaded && reloaded.diskCapacityBytes == (32ULL << 30) && [reloaded.configuration[@"DiskGiB"] isEqual:@32],
                      @"Reload resized VM disk capacity: %@", error);
        } @finally {
            [NSNotificationCenter.defaultCenter removeObserver:observer];
        }
        puts("PASS: movePackageToDirectory and resizePrimaryDiskToGiB (including snapshot & shrink rejection)");
    } else {
        puts("PASS: movePackageToDirectory (qemu-img resize skipped: no local qemu-img binary)");
    }

    // Test VIMWindowsArchProbe.h register & KUSER_SHARED_DATA parsing
    NSString *win7x64Regs = @"RAX=0000000000000000\nCR0=80050031 CR2=0000000000000000\nEFER=0000000000000d01\nCPL=0 SMM=0";
    NSString *win7x86Regs = @"EAX=00000000\nCR0=80050031 CR2=00000000\nEFER=0000000000000800\nCPL=0 SMM=0";
    NSString *realModeRegs = @"EAX=00000000\nCR0=00000010\nEFER=0000000000000000\nCPL=0 SMM=0";
    NSString *smmRegs = @"CR0=80050031\nEFER=0000000000000d01\nCPL=0 SMM=1";
    NSCAssert([VIMWindowsKernelMode(win7x64Regs) isEqual:@"x64"], @"Detect x64 kernel mode");
    NSCAssert([VIMWindowsKernelMode(win7x86Regs) isEqual:@"x86"], @"Detect x86 kernel mode");
    NSCAssert(VIMWindowsKernelMode(realModeRegs) == nil, @"Reject SeaBIOS real mode");
    NSCAssert(VIMWindowsKernelMode(smmRegs) == nil, @"Reject SMM");
    NSCAssert([VIMWindowsSharedArchitecture(@"x64", @"fffff78000000264: 0x00000001 0x00000001 0x00000006 0x00000001\n") isEqual:@"x64"], @"Confirm Win7 x64 KUSER_SHARED_DATA");
    NSCAssert([VIMWindowsSharedArchitecture(@"x86", @"ffdf0264: 0x00000001 0x00000001 0x00000006 0x00000001\n") isEqual:@"x86"], @"Confirm Win7 x86 KUSER_SHARED_DATA");
    NSCAssert([VIMWindowsSharedArchitecture(@"x64", @"000000007ffe0264: 0x00000001 0x00000001 0x00000006 0x00000000\n") isEqual:@"x64"], @"Confirm Vista x64 via user alias");
    NSCAssert(VIMWindowsSharedArchitecture(@"x64", @"00000000ffdf0264: 0x00000001 0x00000001 0x00000006 0x00000001\n") == nil, @"Reject x86 kernel address for x64 mode");
    NSCAssert(VIMWindowsSharedArchitecture(@"x64", @"fffff78000000264: 0x00000000 0x00000001 0x00000006 0x00000001\n") == nil, @"Reject invalid NtProductType 0");
    NSCAssert(VIMWindowsSharedArchitecture(@"x64", @"fffff78000000264: 0x00000001 0x00000000 0x00000006 0x00000001\n") == nil, @"Reject ProductTypeIsValid=0");
    puts("PASS: Windows config accessors and VIMWindowsArchProbe register/KUSER_SHARED_DATA parsing");
}
static NSData *BuildSyntheticOVMFVarsStore(NSUInteger totalSize, NSUInteger varStoreSize) {
    NSMutableData *data = [NSMutableData dataWithLength:totalSize];
    memset(data.mutableBytes, 0xFF, totalSize);
    uint8_t *b = (uint8_t *)data.mutableBytes;
    // Minimal Firmware Volume header (0x48 bytes): length at +0x20, "_FVH" at +0x28, headerLen at +0x30.
    memset(b, 0, 0x48);
    uint64_t fvLen = (uint64_t)totalSize;
    uint16_t fvHdrLen = 0x48;
    memcpy(b + 0x20, &fvLen, sizeof(fvLen));
    memcpy(b + 0x28, "_FVH", 4);
    memcpy(b + 0x30, &fvHdrLen, sizeof(fvHdrLen));
    VIMOVMFVariableStoreHeader vsHdr;
    memset(&vsHdr, 0, sizeof(vsHdr));
    vsHdr.signature = kVIMOVMFAuthVarStoreGuid;
    vsHdr.size = (uint32_t)varStoreSize;
    vsHdr.format = kVIMOVMFStoreFormat;
    vsHdr.state = kVIMOVMFStoreHealthy;
    memcpy(b + fvHdrLen, &vsHdr, sizeof(vsHdr));
    return data;
}

static void TestWindowsSignedDriverTrackAndSecureBootPolicy(void) {
    NSCAssert(VIMWindowsBuildWin11SignedDrivers == 22000, @"Signed driver track cutoff must be Windows 11 build 22000");

    // Build / architecture eligibility (Windows 11 x64 build >= 22000 only; Win10 < 22000 BSODs 0x7E).
    NSCAssert(!VIMWindowsSupportsSignedDriverTrack(@"win10", @{@"GuestArch": @"x64"}), @"Win10 default (19045) must not support signed track");
    NSCAssert(!VIMWindowsSupportsSignedDriverTrack(@"win10", @{@"GuestArch": @"x64", @"GuestBuild": @"16299"}), @"Win10 1709 (16299) must not support signed track");
    NSCAssert(!VIMWindowsSupportsSignedDriverTrack(@"win10", @{@"GuestArch": @"x64", @"GuestBuild": @"19045"}), @"Win10 22H2 (19045) must not support signed track");
    NSCAssert(!VIMWindowsSupportsSignedDriverTrack(@"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"21996"}), @"Pre-RTM Win11 21996 must not support signed track");
    NSCAssert(VIMWindowsSupportsSignedDriverTrack(@"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"22000"}), @"Win11 21H2 (22000) x64 must support signed track");
    NSCAssert(VIMWindowsSupportsSignedDriverTrack(@"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26100"}), @"Win11 24H2 (26100) x64 must support signed track");
    NSCAssert(VIMWindowsSupportsSignedDriverTrack(@"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26300"}), @"Win11 26H2 (26300) x64 must support signed track");
    NSCAssert(VIMWindowsSupportsSignedDriverTrack(@"win11", @{@"GuestArch": @"x64"}), @"Win11 default x64 must support signed track");
    NSCAssert(!VIMWindowsSupportsSignedDriverTrack(@"win11", @{@"GuestArch": @"x86", @"GuestBuild": @"26100"}), @"32-bit Win11 must not support signed track");
    NSCAssert(!VIMWindowsSupportsSignedDriverTrack(@"win7", @{@"GuestArch": @"x64"}), @"Win7 x64 must not support signed track");

    // Effective track resolution.
    NSCAssert([VIMWindowsEffectiveDriverTrack(@"win10", @{@"GuestArch": @"x64", @"WindowsDriverTrack": @"signed"}) isEqualToString:@"custom"],
              @"Win10 must clamp explicit WindowsDriverTrack=signed to custom");
    NSCAssert([VIMWindowsEffectiveDriverTrack(@"win11", @{@"GuestArch": @"x64"}) isEqualToString:@"signed"],
              @"Win11 x64 defaults to signed when omitted");
    NSCAssert([VIMWindowsEffectiveDriverTrack(@"win11", @{@"GuestArch": @"x64", @"WindowsDriverTrack": @"custom"}) isEqualToString:@"custom"],
              @"Win11 x64 honors explicit custom");

    // Config-level Secure Boot eligibility.
    NSDictionary *w11UefiSigned = @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64", @"WindowsDriverTrack": @"signed"};
    NSDictionary *w11UefiSignedSB = @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64", @"WindowsDriverTrack": @"signed", @"SecureBootEnabled": @YES};
    NSDictionary *w11UefiCustomSB = @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64", @"WindowsDriverTrack": @"custom", @"SecureBootEnabled": @YES};
    NSDictionary *w11BiosSignedSB = @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"seabios", @"WindowsDriverTrack": @"signed", @"SecureBootEnabled": @YES};
    NSDictionary *w10UefiSignedSB = @{@"GuestArch": @"x64", @"GuestBuild": @"19045", @"FirmwareSource": @"ovmf-x64", @"WindowsDriverTrack": @"signed", @"SecureBootEnabled": @YES};
    NSCAssert(!VIMWindowsSecureBootEnabled(@"win11", w11UefiSigned), @"Omitted SecureBootEnabled must default to NO");
    NSCAssert(VIMWindowsSecureBootEnabled(@"win11", w11UefiSignedSB), @"Win11 UEFI signed + SecureBootEnabled=YES must be YES");
    NSCAssert(!VIMWindowsSecureBootEnabled(@"win11", w11UefiCustomSB), @"Custom track must disable Secure Boot");
    NSCAssert(!VIMWindowsSecureBootEnabled(@"win11", w11BiosSignedSB), @"SeaBIOS must disable Secure Boot");
    NSCAssert(!VIMWindowsSecureBootEnabled(@"win10", w10UefiSignedSB), @"Win10 must disable Secure Boot");

    // UI Secure Boot gating against GuestToolsStatus (U-1).
    NSDictionary *w11LegacyOmitted = @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64"};
    NSCAssert(VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", w11UefiSigned, @{@"Installed": @NO}),
              @"Fresh uninstalled Win11 signed VM may enable Secure Boot");
    NSCAssert(!VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", w11LegacyOmitted, @{@"Installed": @YES, @"DriverTrack": @"custom", @"ReportedDriverTrack": @"", @"DriverTrackVerified": @NO, @"TestSigningEnabled": @YES}),
              @"Legacy unmigrated custom-driver Win11 VM must block enabling Secure Boot");
    NSCAssert(!VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", w11UefiSigned, @{@"Installed": @YES, @"DriverTrack": @"signed", @"ReportedDriverTrack": @"signed", @"DriverTrackVerified": @YES, @"TestSigningEnabled": @YES}),
              @"Active TestSigning must block enabling Secure Boot even if DriverTrack reports signed");
    NSCAssert(!VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", w11LegacyOmitted, @{@"Installed": @YES, @"DriverTrack": @"signed", @"ReportedDriverTrack": @"", @"DriverTrackVerified": @NO, @"TestSigningEnabled": @NO}),
              @"Unverified legacy agent telemetry must block enabling Secure Boot");
    NSCAssert(VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", w11UefiSigned, @{@"Installed": @YES, @"DriverTrack": @"signed", @"ReportedDriverTrack": @"signed", @"DriverTrackVerified": @YES, @"TestSigningEnabled": @NO}),
              @"Verified signed Win11 VM with TestSigning=NO may enable Secure Boot");
    NSCAssert(VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", w11LegacyOmitted, @{@"Installed": @YES, @"DriverTrack": @"signed", @"ReportedDriverTrack": @"", @"DriverTrackVerified": @YES, @"TestSigningEnabled": @NO}),
              @"Exact bundled signed version match with TestSigning=NO may enable Secure Boot");
    NSCAssert(!VIMWindowsCanEnableSecureBootForGuestToolsStatus(@"win11", @{@"GuestArch": @"x64", @"GuestBuild": @"26100", @"FirmwareSource": @"ovmf-x64", @"WindowsDriverTrack": @"custom"}, @{@"Installed": @NO}),
              @"Custom track must block enabling Secure Boot");

    // GuestToolsVersion.json v2 slot resolution.
    NSString *drv = nil, *vfs = nil;
    VIMWindowsResolveGuestToolsSlots(@"winxp", @{@"GuestArch": @"x86"}, 0, &drv, &vfs);
    NSCAssert([drv isEqualToString:@"xp_x86"] && [vfs isEqualToString:@""], @"XP x86 slot");
    VIMWindowsResolveGuestToolsSlots(@"win7", @{@"GuestArch": @"x64"}, 7601, &drv, &vfs);
    NSCAssert([drv isEqualToString:@"win7_x64"] && [vfs isEqualToString:@"win7_x64"], @"Win7 SP1 x64 slot");
    VIMWindowsResolveGuestToolsSlots(@"win81", @{@"GuestArch": @"x86"}, 9600, &drv, &vfs);
    NSCAssert([drv isEqualToString:@"win8_x86"] && [vfs isEqualToString:@"modern_x86"], @"Win8.1 x86 slot");
    VIMWindowsResolveGuestToolsSlots(@"win11", @{@"GuestArch": @"x64"}, 26100, &drv, &vfs);
    NSCAssert([drv isEqualToString:@"modern_x64"] && [vfs isEqualToString:@"modern_x64"], @"Win11 x64 slot");
    puts("PASS: Windows 11 (>=22000) signed driver track, Secure Boot UI gating, and GuestTools slot resolution");
}

static void TestOVMFSecureBootVarsHelper(void) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *dir = [NSTemporaryDirectory() stringByAppendingPathComponent:[@"vag-ovmf-test-" stringByAppendingString:NSUUID.UUID.UUIDString]];
    NSError *err = nil;
    NSCAssert([fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:&err], @"create temp dir: %@", err);
    NSString *varsPath = [dir stringByAppendingPathComponent:@"OVMF_VARS.fd"];
    NSData *fresh = BuildSyntheticOVMFVarsStore(540672, 0x3FFB8);
    NSCAssert([fresh writeToFile:varsPath options:NSDataWritingAtomic error:&err], @"write fresh OVMF_VARS: %@", err);

    BOOL hasPK = YES, enabled = YES;
    NSCAssert(VIMOVMFVarsReadSecureBootState(varsPath, &hasPK, &enabled) && !hasPK && !enabled, @"Fresh store has no PK and SB off");
    NSCAssert(VIMOVMFVarsSetSecureBootEnabled(varsPath, NO, &err), @"Disable on fresh store succeeds: %@", err);
    NSCAssert(VIMOVMFVarsSetSecureBootEnabled(varsPath, YES, &err), @"Enroll + enable Secure Boot succeeds: %@", err);
    NSCAssert(VIMOVMFVarsReadSecureBootState(varsPath, &hasPK, &enabled) && hasPK && enabled, @"Enrolled store has PK and SB on");
    NSCAssert(VIMOVMFVarsSetSecureBootEnabled(varsPath, NO, &err), @"Toggle Secure Boot off succeeds: %@", err);
    NSCAssert(VIMOVMFVarsReadSecureBootState(varsPath, &hasPK, &enabled) && hasPK && !enabled, @"Toggle off retains PK and disables SB");
    NSCAssert(VIMOVMFVarsSetSecureBootEnabled(varsPath, YES, &err), @"Toggle Secure Boot back on succeeds: %@", err);
    NSCAssert(VIMOVMFVarsReadSecureBootState(varsPath, &hasPK, &enabled) && hasPK && enabled, @"Toggle back on restores SB");

    // S-1: Append a custom 0x3E (VAR_ADDED & VAR_IN_DELETED_TRANSITION) record without a 0x3F successor,
    // a superseded 0x3E record WITH a 0x3F successor, and a trailing 0x7F (VAR_HEADER_VALID_ONLY) interrupted write.
    NSMutableData *mut = [[NSData dataWithContentsOfFile:varsPath] mutableCopy];
    NSUInteger start = 0, end = 0;
    NSCAssert(VIMOVMFParseStoreBounds(mut, &start, &end, &err), @"parse enrolled store: %@", err);
    uint8_t *b = (uint8_t *)mut.mutableBytes;
    NSUInteger off = start;
    while (off + sizeof(VIMOVMFAuthVariableHeader) <= end) {
        VIMOVMFAuthVariableHeader h;
        memcpy(&h, b + off, sizeof(h));
        if (h.startId != kVIMOVMFVarStartId) break;
        off = (off + sizeof(h) + h.nameSize + h.dataSize + 3u) & ~3u;
    }
    NSMutableData *extra = [NSMutableData data];
    const uint8_t orphanVal = 0x42;
    NSUInteger orphanPos = extra.length;
    VIMOVMFAppendVariableRecord(extra, @"VAGOrphanTransition", kVIMOVMFPlatformOwnerGuid, kVIMOVMFAttrNV | kVIMOVMFAttrBS, NO, &orphanVal, 1);
    ((uint8_t *)extra.mutableBytes)[orphanPos + offsetof(VIMOVMFAuthVariableHeader, state)] = kVIMOVMFVarInDeletedTransition;

    const uint8_t oldVal = 0x11, newVal = 0x22;
    NSUInteger supOldPos = extra.length;
    VIMOVMFAppendVariableRecord(extra, @"VAGSuperseded", kVIMOVMFPlatformOwnerGuid, kVIMOVMFAttrNV | kVIMOVMFAttrBS, NO, &oldVal, 1);
    ((uint8_t *)extra.mutableBytes)[supOldPos + offsetof(VIMOVMFAuthVariableHeader, state)] = kVIMOVMFVarInDeletedTransition;
    VIMOVMFAppendVariableRecord(extra, @"VAGSuperseded", kVIMOVMFPlatformOwnerGuid, kVIMOVMFAttrNV | kVIMOVMFAttrBS, NO, &newVal, 1);

    NSCAssert(off + extra.length + sizeof(VIMOVMFAuthVariableHeader) <= end, @"room for synthetic transition records");
    memcpy(b + off, extra.bytes, extra.length);
    off += extra.length;
    // Interrupted flash write at tail: startId=0x55AA, state=0x7F, rest 0xFF (nameSize=dataSize=0xFFFFFFFF).
    b[off] = 0xAA; b[off + 1] = 0x55; b[off + 2] = kVIMOVMFVarHeaderValidOnly;
    NSCAssert([mut writeToFile:varsPath options:NSDataWritingAtomic error:&err], @"write transition+0x7F store: %@", err);

    err = nil;
    NSCAssert(VIMOVMFVarsReadSecureBootState(varsPath, &hasPK, &enabled) && hasPK && enabled, @"Read handles 0x7F tail cleanly");
    NSCAssert(VIMOVMFVarsSetSecureBootEnabled(varsPath, NO, &err), @"SetSecureBootEnabled(NO) must recover 0x7F tail cleanly: %@", err);
    NSCAssert(VIMOVMFVarsReadSecureBootState(varsPath, &hasPK, &enabled) && hasPK && !enabled, @"After 0x7F recovery, SB is OFF");

    // Verify VAGOrphanTransition was preserved and promoted to 0x3F, and VAGSuperseded has only newVal (0x22).
    NSData *after = [NSData dataWithContentsOfFile:varsPath];
    const uint8_t *ab = (const uint8_t *)after.bytes;
    BOOL sawOrphan = NO;
    int supersededCount = 0;
    uint8_t supersededVal = 0;
    off = start;
    while (off + sizeof(VIMOVMFAuthVariableHeader) <= end) {
        VIMOVMFAuthVariableHeader h;
        memcpy(&h, ab + off, sizeof(h));
        if (h.startId != kVIMOVMFVarStartId) break;
        NSString *name = [[NSString alloc] initWithBytes:ab + off + sizeof(h) length:h.nameSize - 2 encoding:NSUTF16LittleEndianStringEncoding];
        const uint8_t *vp = ab + off + sizeof(h) + h.nameSize;
        if ([name isEqualToString:@"VAGOrphanTransition"] && h.state == kVIMOVMFVarAdded && h.dataSize == 1 && vp[0] == 0x42) sawOrphan = YES;
        if ([name isEqualToString:@"VAGSuperseded"]) { supersededCount++; if (h.dataSize == 1) supersededVal = vp[0]; }
        off = (off + sizeof(h) + h.nameSize + h.dataSize + 3u) & ~3u;
    }
    NSCAssert(sawOrphan, @"Orphan 0x3E record must be preserved and promoted to 0x3F");
    NSCAssert(supersededCount == 1 && supersededVal == 0x22, @"Superseded 0x3E must be dropped in favor of 0x3F (count=%d val=0x%x)", supersededCount, supersededVal);

    // Tiny store must fail with code 4 (store full) rather than corrupting memory.
    NSString *tinyPath = [dir stringByAppendingPathComponent:@"OVMF_VARS_tiny.fd"];
    NSData *tiny = BuildSyntheticOVMFVarsStore(4096, 512);
    NSCAssert([tiny writeToFile:tinyPath options:NSDataWritingAtomic error:&err], @"write tiny store");
    err = nil;
    NSCAssert(!VIMOVMFVarsSetSecureBootEnabled(tinyPath, YES, &err) && err.code == 4, @"Tiny store must fail with code 4 (got %@)", err);

    [fm removeItemAtPath:dir error:nil];
    puts("PASS: OVMF_VARS Secure Boot enroll, toggle, 0x7F half-write recovery, 0x3E preservation, and store-full checks");
}
int main(int argc,const char **argv) {@autoreleasepool {
    id previousKeep=[NSUserDefaults.standardUserDefaults objectForKey:@"VIMKeepInstallers"];
    [NSUserDefaults.standardUserDefaults setBool:NO forKey:@"VIMKeepInstallers"];
    NSFileManager *fm=NSFileManager.defaultManager;NSURL *root=[[fm.temporaryDirectory URLByAppendingPathComponent:[@"vim-model-" stringByAppendingString:NSUUID.UUID.UUIDString]] URLByResolvingSymlinksInPath];
    [fm createDirectoryAtURL:root withIntermediateDirectories:NO attributes:nil error:nil];
    CheckHostAssemblyGraphics(root);
    CheckOpenGLHostAssemblyActivity(root);
    CheckHostStagedBigSurGraphics(root);
    if(argc==2&&!strcmp(argv[1],"--host-assembly-only")){
        [fm removeItemAtURL:root error:nil];
        if(previousKeep)[NSUserDefaults.standardUserDefaults setObject:previousKeep forKey:@"VIMKeepInstallers"];
        else [NSUserDefaults.standardUserDefaults removeObjectForKey:@"VIMKeepInstallers"];
        return 0;
    }
    TestMachineValidation();
    TestWindowsSignedDriverTrackAndSecureBootPolicy();
    TestOVMFSecureBootVarsHelper();
    TestMachineLifecycle(root);
    TestMachineCollections(root);
    TestSettingsNotifications();
    CheckUpdateRepairs(root);
    CheckModernSetupProfiles(root);
    CheckNativeBigSurDisplay(root);
    CheckMissingSharedInstaller(root);
    CheckBatteryPassthrough(root);
    CheckNewWindowsSettingsMoveResizeAndArchProbe(root);
    NSURL *original=Fixture(root,@"Mojave");NSError *error=nil;VIMMachine *machine=[VIMMachine loadURL:original error:&error];NSCAssert(machine,@"Fixture loads: %@",error);
    NSString *defaultMAC=VIMNetworkMACAddress(machine.configuration);
    NSCAssert(VIMNetworkMACAddressIsValid(defaultMAC),@"UUID default MAC is valid");
    for(id invalid in @[@"01:00:5E:00:00:01",@"00:00:00:00:00:00",@"52:54:00:12:34:GG",@"52:54:0:12:34:56",@"52:54:00:12:34:56,netdev=x",@1])
        NSCAssert(!VIMNetworkMACAddressIsValid(invalid),@"Reject malformed, multicast or injectable MAC");
    int fd=open([original URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation,O_CREAT|O_RDWR,0600);NSCAssert(fd>=0&&flock(fd,LOCK_EX|LOCK_NB)==0,@"Own simulated live session");
    NSCAssert(([machine saveSettings:@{@"MACAddress":@"02:34:56:78:9A:BC",@"DisplayMode":@"space",@"NetworkConnected":@NO,@"AudioOutputDevice":@"default",@"AudioInputDevice":@"disabled"} error:&error]),@"New device settings queue: %@",error);
    NSCAssert([VIMNetworkMACAddress(machine.editableConfiguration) isEqual:@"02:34:56:78:9A:BC"],@"Custom MAC takes precedence");
    NSCAssert(![machine saveSettings:@{@"MACAddress":@1} error:nil]&&![machine saveSettings:@{@"DisplayMode":@"bogus"} error:nil],@"Reject invalid device settings");
    NSCAssert(([machine saveSettings:@{@"CPUCount":@8,@"Description":@"Personal Mac"} error:&error]),@"Live edits queue: %@",error);
    NSCAssert([machine.configuration[@"CPUCount"] isEqual:@4]&&[machine.editableConfiguration[@"CPUCount"] isEqual:@8],@"Launch snapshot remains unchanged");
    NSCAssert(!machine.configuration[@"SSHEnabled"]&&!machine.configuration[@"FileSharingEnabled"],@"Do not migrate ports in a live launch snapshot");
    NSCAssert([machine rename:@"Work Mac" error:&error]&&[machine.URL isEqual:original.URLByResolvingSymlinksInPath]&&[machine.pendingName isEqual:@"Work Mac"],@"Live package is not moved");
    NSCAssert(![machine saveSettings:@{@"CPUCount":@128} error:&error],@"Invalid pending values rejected");
    NSCAssert([VIMX87Mode(machine.editableConfiguration) isEqual:@"balanced"],@"Missing X87Mode defaults to balanced");
    for(NSString *mode in @[@"accurate",@"balanced",@"fast"]) {
        NSCAssert([machine saveSettings:@{@"X87Mode":mode} error:&error],@"Valid X87Mode %@ accepted: %@",mode,error);
        NSCAssert([VIMX87Mode(machine.editableConfiguration) isEqual:mode],@"Saved X87Mode %@ read back",mode);
    }
    NSCAssert(![machine saveSettings:@{@"X87Mode":@"turbo"} error:nil],@"Invalid X87Mode rejected");
    NSCAssert([machine saveSettings:@{@"X87Mode":@"balanced"} error:&error],@"Reset X87Mode to balanced: %@",error);
    NSCAssert([fm fileExistsAtPath:[original URLByAppendingPathComponent:@"Disks/System.qcow2"].path],@"Live disk stays put");
    flock(fd,LOCK_UN);close(fd);
    NSCAssert([machine applyPendingChanges:&error],@"Stopped changes publish: %@",error);
    NSCAssert([machine.name isEqual:@"Work Mac"]&&[machine.URL.lastPathComponent isEqual:@"Work Mac.vintelmac"],@"Name is the package filename");
    NSCAssert(!machine.configuration[@"Name"]&&[machine.configuration[@"CPUCount"] isEqual:@8]&&!machine.pendingName,@"No duplicated name; changes persisted");
    NSCAssert(!machine.configuration[@"SSHPort"]&&!machine.configuration[@"FileSharingPort"]&&
              !machine.configuration[@"SSHEnabled"]&&!machine.configuration[@"FileSharingEnabled"],
              @"Ordinary publication leaves legacy network defaults absent");
    NSCAssert([machine prepareConfigurationForLaunch:&error],@"Explicit prelaunch migration: %@",error);
    NSCAssert([machine.configuration[@"SSHEnabled"] boolValue]&&[machine.configuration[@"FileSharingEnabled"] boolValue]&&
        machine.configuration[@"SSHPort"]&&machine.configuration[@"FileSharingPort"],@"Stopped legacy packages gain persistent local forwarding before launch");
    NSDictionary *networkSnapshot=machine.configuration;
    NSCAssert([machine prepareConfigurationForLaunch:&error]&&[machine.configuration isEqual:networkSnapshot],@"Assigned ports remain stable on later starts");
    NSCAssert(([machine saveSettings:@{@"SSHEnabled":@NO,@"FileSharingEnabled":@NO} error:&error]),@"Users may opt out");
    NSCAssert([machine prepareConfigurationForLaunch:&error]&&![machine.configuration[@"SSHEnabled"] boolValue]&&![machine.configuration[@"FileSharingEnabled"] boolValue],@"Later boots preserve explicit opt-outs");
    NSCAssert([machine.configuration[@"Description"] isEqual:@"Personal Mac"]&&[VIMMachine loadURL:machine.URL error:nil],@"Fresh reader accepts nameless configuration");
    NSCAssert([[NSString stringWithContentsOfURL:[machine.URL URLByAppendingPathComponent:@"Disks/System.qcow2"] encoding:NSUTF8StringEncoding error:nil] isEqual:@"fixture"],@"Disk contents untouched");
    VIMMachine *legacy=[VIMMachine loadURL:Fixture(root,@"Mojave") error:nil];NSCAssert([legacy applyPendingChanges:&error]&&[legacy.URL.lastPathComponent isEqual:@"Mojave.vintelmac"]&&!legacy.configuration[@"Name"],@"Legacy migration");
    VIMMachine *duplicate=[VIMMachine loadURL:Fixture(root,@"Mojave") error:nil];NSCAssert([duplicate applyPendingChanges:&error]&&[duplicate.name isEqual:@"Mojave 2"],@"Collision-safe migration");
    NSURL *app=[root URLByAppendingPathComponent:@"Install macOS Mojave.app"];
    [fm createDirectoryAtURL:[app URLByAppendingPathComponent:@"Contents/Resources"] withIntermediateDirectories:YES attributes:nil error:nil];
    [fm createDirectoryAtURL:[app URLByAppendingPathComponent:@"Contents/SharedSupport"] withIntermediateDirectories:YES attributes:nil error:nil];
    [@{@"CFBundleIdentifier":@"com.apple.InstallAssistant.Mojave"} writeToURL:[app URLByAppendingPathComponent:@"Contents/Info.plist"] atomically:YES];
    [@{@"System Image Info":@{@"version":@"10.14.6"}} writeToURL:[app URLByAppendingPathComponent:@"Contents/SharedSupport/InstallInfo.plist"] atomically:YES];
    for(NSString *file in @[@"Resources/createinstallmedia",@"SharedSupport/BaseSystem.dmg",@"SharedSupport/InstallESD.dmg"])[@"fixture" writeToURL:[app URLByAppendingPathComponent:[@"Contents/" stringByAppendingString:file]] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    NSCAssert([VIMInstallerAssembly validateInstallerApplication:app guest:@"mojave" error:nil],@"Complete matching app accepted");
    NSCAssert([[VIMInstallerAssembly guestForInstallerApplication:app error:nil] isEqual:@"mojave"],@"Installer detection is independent of UI selection");
    NSCAssert(![VIMInstallerAssembly validateInstallerApplication:app guest:@"catalina" error:nil],@"Different OS rejected");
    [fm removeItemAtURL:[app URLByAppendingPathComponent:@"Contents/SharedSupport/InstallESD.dmg"] error:nil];
    NSCAssert(![VIMInstallerAssembly validateInstallerApplication:app guest:@"mojave" error:nil],@"Incomplete app rejected");
    NSCAssert(![VIMInstallerAssembly guestForInstallerApplication:app error:nil],@"Auto detection still refuses incomplete installers");
    // Simulate a verified guest whose app session disappeared before shutdown.
    NSURL *cleanup=Fixture(root,@"Cleanup");
    NSURL *media=[cleanup URLByAppendingPathComponent:@"Installation/Installer.iso"];
    [fm createDirectoryAtURL:media.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    [@"fixture" writeToURL:media atomically:YES encoding:NSUTF8StringEncoding error:nil];
    NSMutableDictionary *config=[[NSDictionary dictionaryWithContentsOfURL:[cleanup URLByAppendingPathComponent:@"Machine.plist"]] mutableCopy];
    config[@"InstallerMedia"]=@"Installation/Installer.iso";config[@"InstallState"]=@"installing";
    [config writeToURL:[cleanup URLByAppendingPathComponent:@"Machine.plist"] atomically:YES];
    [@{@"FormatVersion":@1,@"MachineIdentifier":config[@"Identifier"],@"Media":@"Installation/Installer.iso",@"Size":@7}
        writeToURL:[cleanup URLByAppendingPathComponent:@"Installation/Ownership.plist"] atomically:YES];
    NSDictionary *report=@{@"InstalledSystemCandidate":@YES,@"LiveRoot":@YES,@"KernelMatchesSystem":@YES,@"Guest":@"mojave",
        @"VolumeUUID":@"volume",@"BootSessionUUID":@"boot",@"ProductBuildVersion":@"18G103"};
    NSMutableDictionary *verified=[report mutableCopy];verified[@"TransactionID"]=@"transaction";
    verified[@"VerifiedAfterReboot"]=@YES;verified[@"MetalCommandVerified"]=@YES;
    [@{@"Phase":@"graphics-verified",@"TransactionID":@"transaction",@"PostBootVerification":verified}
        writeToURL:[cleanup URLByAppendingPathComponent:@"State/GuestInstallation.plist"] atomically:YES];
    [@{@"Report":report} writeToURL:[cleanup URLByAppendingPathComponent:@"State/GuestStatus.plist"] atomically:YES];
    VIMMachine *recover=[VIMMachine loadURL:cleanup error:&error];NSCAssert(recover,@"Cleanup fixture loads: %@",error);
    fd=open([cleanup URLByAppendingPathComponent:@"State/Session.lock"].fileSystemRepresentation,O_CREAT|O_RDWR,0600);
    NSCAssert(fd>=0&&flock(fd,LOCK_EX|LOCK_NB)==0,@"Own live cleanup session");
    NSCAssert(![recover retryInstallerCleanup:&error]&&[fm fileExistsAtPath:media.path],@"Never delete live installer media");
    flock(fd,LOCK_UN);close(fd);
    NSMutableDictionary *wrong=[report mutableCopy];wrong[@"VolumeUUID"]=@"other-volume";
    [@{@"Report":wrong} writeToURL:[cleanup URLByAppendingPathComponent:@"State/GuestStatus.plist"] atomically:YES];
    NSCAssert(![recover retryInstallerCleanup:&error]&&[fm fileExistsAtPath:media.path],@"Reject mismatching persisted evidence");
    NSMutableDictionary *laterBoot=[report mutableCopy];laterBoot[@"BootSessionUUID"]=@"later-ordinary-boot";
    [@{@"Report":laterBoot} writeToURL:[cleanup URLByAppendingPathComponent:@"State/GuestStatus.plist"] atomically:YES];
    NSCAssert([recover retryInstallerCleanup:&error],@"Recover cleanup after another ordinary boot without in-memory session: %@",error);
    NSCAssert(![fm fileExistsAtPath:media.path]&&!recover.configuration[@"InstallerMedia"],@"Owned installer removed and detached");
    NSCAssert([recover retryInstallerCleanup:&error],@"Cleanup recovery is idempotent");
    [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"VIMKeepInstallers"];
    [@"fixture" writeToURL:media atomically:YES encoding:NSUTF8StringEncoding error:nil];
    [config writeToURL:[cleanup URLByAppendingPathComponent:@"Machine.plist"] atomically:YES];
    VIMMachine *retaining=[VIMMachine loadURL:cleanup error:&error];
    NSCAssert([retaining finishInstallationWithGuestReport:report error:&error]&&[fm fileExistsAtPath:media.path]&&!retaining.configuration[@"InstallerMedia"],@"Retention still detaches the verified installer without deleting it");
    // Cache lookup is opt-in, OS-specific and requires an exact completed size.
    NSURL *attempt=[root URLByAppendingPathComponent:[@"Installers/" stringByAppendingString:NSUUID.UUID.UUIDString]];
    NSURL *cachedMedia=[attempt URLByAppendingPathComponent:@"Media/Installer.iso"];
    [fm createDirectoryAtURL:cachedMedia.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    [@"fixture" writeToURL:cachedMedia atomically:YES encoding:NSUTF8StringEncoding error:nil];
    NSMutableDictionary *cacheReceipt=[@{@"FormatVersion":@1,@"Guest":@"mojave",@"Stage":@"media-created",
        @"Media":@"Installer.iso",@"Size":@7,@"SerialRecoveryVersion":@2} mutableCopy];
    NSURL *cacheRecord=[cachedMedia.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"Media.plist"];
    [cacheReceipt writeToURL:cacheRecord atomically:YES];
    NSDictionary *retainedMedia=[VIMInstallerAssembly retainedInstallerForGuest:@"mojave" library:root];
    NSCAssert([[[retainedMedia[@"Media"] URLByResolvingSymlinksInPath] path] isEqual:cachedMedia.URLByResolvingSymlinksInPath.path],@"Reuse retained finished media: %@ expected %@",retainedMedia,cachedMedia);
    NSCAssert(![VIMInstallerAssembly retainedInstallerForGuest:@"catalina" library:root][@"Media"],@"Never reuse another OS");
    cacheReceipt[@"Size"]=@8;[cacheReceipt writeToURL:cacheRecord atomically:YES];
    NSCAssert(![VIMInstallerAssembly retainedInstallerForGuest:@"mojave" library:root][@"Media"],@"Reject truncated media");
    [NSUserDefaults.standardUserDefaults setBool:NO forKey:@"VIMKeepInstallers"];
    cacheReceipt[@"Size"]=@7;[cacheReceipt writeToURL:cacheRecord atomically:YES];
    NSCAssert(![VIMInstallerAssembly retainedInstallerForGuest:@"mojave" library:root][@"Media"],@"Retention/reuse is opt-in");
    NSURL *download=[root URLByAppendingPathComponent:@"Downloads/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/Payload.pkg"];
    [fm createDirectoryAtURL:download.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    [@"fixture" writeToURL:download atomically:YES encoding:NSUTF8StringEncoding error:nil];
    [@{@"FormatVersion":@1,@"SourceURL":@"https://swcdn.apple.com/content/downloads/fixture.pkg",@"Complete":@YES,@"Length":@7} writeToURL:[download.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"Download.plist"] atomically:YES];
    int downloadLock=open([download.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"Download.lock"].fileSystemRepresentation,O_CREAT|O_RDWR,0600);
    flock(downloadLock,LOCK_EX|LOCK_NB);
    [VIMInstallerAssembly retireCompletedDownloads:@{@"assistant":download}];
    NSCAssert([fm fileExistsAtPath:download.path],@"Active transfer cannot be retired");
    close(downloadLock);[VIMInstallerAssembly retireCompletedDownloads:@{@"assistant":download,@"user":cachedMedia}];
    NSCAssert(![fm fileExistsAtPath:download.path]&&[fm fileExistsAtPath:cachedMedia.path],@"Retire completed payload only, never caller-owned media");
    if(previousKeep)[NSUserDefaults.standardUserDefaults setObject:previousKeep forKey:@"VIMKeepInstallers"];else [NSUserDefaults.standardUserDefaults removeObjectForKey:@"VIMKeepInstallers"];
    [fm removeItemAtURL:root error:nil];puts("PASS: live staging, safe deferred rename, filename-only identity, legacy/collision migration, installer matching");
}return 0;}
