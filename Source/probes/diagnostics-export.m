// Bounded native check of the production archive/redaction path; no VM needed.
#import "../VirtualIntelMac/VIMDiagnostics.m"
#import "../VirtualIntelMac/VIMLibraryLocation.m"
void VIMPresentError(NSError *error,NSWindow *window) { abort(); }
void VIMPresentAlert(NSAlert *alert,NSWindow *window,void (^completion)(NSModalResponse)) { abort(); }
int main(int argc,const char **argv) { @autoreleasepool {
    if(argc!=2)return 2;
    NSURL *scratch=[NSURL fileURLWithPath:@(argv[1]) isDirectory:YES];
    NSURL *library=[scratch URLByAppendingPathComponent:@"Library"];
    NSURL *state=[library URLByAppendingPathComponent:@"Private Name.vintelmac/State"];
    NSFileManager *fm=NSFileManager.defaultManager;NSError *error=nil;
    if(![fm createDirectoryAtURL:state withIntermediateDirectories:YES attributes:nil error:&error])return 1;
    NSURL *machine=[state URLByDeletingLastPathComponent];
    NSString *privatePath=[@"/Users/" stringByAppendingString:@"private-person/item"];
    [@{@"CPUCount":@4,@"Guest":@"win7",@"NeptuneBackend":@"dxmt",@"DisplayRefreshRate":@"120",
        @"DynamicResolutionEnabled":@YES,@"X87Mode":@"turbo",@"PassPowerStatus":@YES,
        @"ModernHTTPSEnabled":@YES,@"RelativeMouseRawInput":@YES,@"GuestToolsFirstRunPromptDismissed":@NO,
        @"ClipboardEnabled":@YES,@"AudioOutputDevice":@"default",@"AudioInputDevice":@"disabled",
        @"SharedFolders":@[@{@"Name":@"Work",@"Path":privatePath,@"ReadOnly":@NO}],
        @"SSHUsername":@"NeverExportThisAccount",
        @"Disk":@"NeverExportThisDisk"} writeToURL:[machine URLByAppendingPathComponent:@"Machine.plist"] atomically:YES];
    [@{@"Phase":@"failed",@"Error":[NSString stringWithFormat:@"Cannot read %@ at 10.0.0.42",privatePath]}
        writeToURL:[state URLByAppendingPathComponent:@"GuestInstallation.plist"] atomically:YES];
    [@{@"AgentVersion":@"1.1.0",@"DriverVersion":@"8.17.1.58153",@"UpdatedAt":NSDate.date}
        writeToURL:[state URLByAppendingPathComponent:@"GuestToolsStatus.plist"] atomically:YES];
    NSString *fault=@"qemu-system-x86_64: hvdbt: monitor fault: esr 0x2000000 far 0xffffff7f9fad6880 elr 0xf00000af1a6c arm-word 0x00000000";
    NSString *retry=@"hvdbt: vCPU 2 re-fetching translated code after a stale Unknown instruction; arm-pc 0xf000008157f0 x86-rip 0xffffff8000123456 retry 1";
    NSString *startup=[@"" stringByPaddingToLength:280000 withString:@"ordinary QEMU startup data\n" startingAtIndex:0];
    if(![[NSString stringWithFormat:@"%@\nRuntime %@ and /Volumes/PrivateDrive/VM; mac=52:54:00:12:34:56 password=secret-value\n%@\n%@\n[Virtual Aero Glass] QEMU state: internal-error\n",startup,privatePath,retry,fault]
        writeToURL:[state URLByAppendingPathComponent:@"session.log"] atomically:YES encoding:NSUTF8StringEncoding error:&error])return 1;
    if(![[NSString stringWithFormat:@"viogpu3d: DxgkDdiStartDevice ok path=%@\r\n",privatePath]
        writeToURL:[state URLByAppendingPathComponent:@"com1.log"] atomically:YES encoding:NSUTF8StringEncoding error:&error])return 1;
    NSURL *output=[scratch URLByAppendingPathComponent:@"Diagnostics.zip"];
    if(![VIMDiagnostics writeArchiveToURL:output library:library error:&error]) {
        fprintf(stderr,"%s\n",error.description.UTF8String);return 1;
    }
    // Read the real archive members using fixed patterns; no file extraction.
    NSData *(^readMember)(NSString *)=^NSData *(NSString *pattern){
        NSTask *unzip=[NSTask new];NSPipe *result=[NSPipe pipe];
        unzip.executableURL=[NSURL fileURLWithPath:@"/usr/bin/unzip"];
        unzip.arguments=@[@"-p",output.path,pattern];
        unzip.standardOutput=result;
        NSError *taskError=nil;
        if(![unzip launchAndReturnError:&taskError])return nil;
        NSData *bytes=[result.fileHandleForReading readDataToEndOfFile];[unzip waitUntilExit];
        return unzip.terminationStatus==0?bytes:nil;
    };
    NSData *bytes=readMember(@"Virtual Aero Glass Diagnostics/VM 1/session.log");
    NSString *log=bytes?[[NSString alloc] initWithData:bytes encoding:NSUTF8StringEncoding]:nil;
    if(!bytes||bytes.length>262144||![log containsString:fault]||![log containsString:retry]||
        ![log containsString:@"QEMU state: internal-error"]||![log containsString:@"<redacted>/item"]||
        [log containsString:privatePath]||[log containsString:@"secret-value"])return 1;
    NSData *com1Bytes=readMember(@"Virtual Aero Glass Diagnostics/VM 1/com1.log");
    NSString *com1=com1Bytes?[[NSString alloc] initWithData:com1Bytes encoding:NSUTF8StringEncoding]:nil;
    if(!com1||![com1 containsString:@"viogpu3d: DxgkDdiStartDevice ok"]||![com1 containsString:@"<redacted>/item"]||[com1 containsString:privatePath])return 1;
    NSData *cfgBytes=readMember(@"Virtual Aero Glass Diagnostics/VM 1/Configuration.plist");
    NSDictionary *cfg=cfgBytes?[NSPropertyListSerialization propertyListWithData:cfgBytes options:NSPropertyListImmutable format:NULL error:NULL]:nil;
    if(![cfg[@"NeptuneBackend"] isEqual:@"dxmt"]||![cfg[@"DisplayRefreshRate"] isEqual:@"120"]||
        ![cfg[@"DynamicResolutionEnabled"] isEqual:@YES]||![cfg[@"X87Mode"] isEqual:@"turbo"]||
        ![cfg[@"PassPowerStatus"] isEqual:@YES]||![cfg[@"ModernHTTPSEnabled"] isEqual:@YES]||
        ![cfg[@"RelativeMouseRawInput"] isEqual:@YES]||![cfg[@"GuestToolsFirstRunPromptDismissed"] isEqual:@NO]||
        ![cfg[@"ClipboardEnabled"] isEqual:@YES]||
        ![cfg[@"AudioOutputDevice"] isEqual:@"default"]||![cfg[@"AudioInputDevice"] isEqual:@"disabled"]||
        ![cfg[@"SharedFolders"][0][@"Path"] isEqual:@"<redacted>/item"]||
        cfg[@"SSHUsername"]||cfg[@"Disk"])return 1;
    NSData *toolsBytes=readMember(@"Virtual Aero Glass Diagnostics/VM 1/GuestToolsStatus.plist");
    NSDictionary *tools=toolsBytes?[NSPropertyListSerialization propertyListWithData:toolsBytes options:NSPropertyListImmutable format:NULL error:NULL]:nil;
    if(![tools[@"AgentVersion"] isEqual:@"1.1.0"]||![tools[@"DriverVersion"] isEqual:@"8.17.1.58153"])return 1;
    NSData *appBytes=readMember(@"Virtual Aero Glass Diagnostics/App.plist");
    NSDictionary *appInfo=appBytes?[NSPropertyListSerialization propertyListWithData:appBytes options:NSPropertyListImmutable format:NULL error:NULL]:nil;
    if(![appInfo[@"D3DMetal"] isKindOfClass:NSDictionary.class])return 1;
    // Property-list XML stays valid after redaction (no raw '<redacted>' tags).
    NSURL *record=[scratch URLByAppendingPathComponent:@"Redaction.plist"];
    if(!WriteRecord(@{@"Error":privatePath},record,&error))return 1;
    NSDictionary *restored=ReadRecord(record);
    if(![restored[@"Error"] isEqual:@"<redacted>/item"])return 1;
    puts(output.path.UTF8String);return 0;
} }
