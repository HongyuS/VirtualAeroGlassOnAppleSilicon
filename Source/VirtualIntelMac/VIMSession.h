#import <Cocoa/Cocoa.h>
@class VIMMachine;
NS_ASSUME_NONNULL_BEGIN
/// Lossless, low-latency pointer-move coalescer and discrete-event serializer
/// for QEMU `input-send-event`. Coalesces consecutive pure `abs` moves to the
/// latest coordinates, accumulates consecutive pure `rel` moves without loss,
/// and flushes any pending pointer state strictly before any discrete event
/// (`btn`, `key`, `wheel`, or mixed batch).
@interface VIMInputCoalescer : NSObject
@property(nonatomic) NSTimeInterval minDispatchInterval;
@property(nonatomic, readonly) NSUInteger inFlightCount;
@property(nonatomic, readonly) BOOL hasPendingPointerMove;
@property(nonatomic, copy, nullable) void (^dispatchHandler)(NSArray<NSDictionary *> *events, void (^done)(void));
@property(nonatomic, copy, nullable) NSTimeInterval (^clockProvider)(void);
- (void)enqueueEvents:(NSArray<NSDictionary *> *)events;
- (void)flushNow;
- (void)reset;
@end

@interface VIMSession : NSWindowController <NSMenuItemValidation>
@property(nonatomic, readonly) NSString *machineIdentifier;
@property(nonatomic, readonly) BOOL retinaEnabled;
@property(nonatomic, readonly) NSString *displayMode;
@property(nonatomic, readonly) BOOL supportsRetinaDisplay;
@property(nonatomic, readonly) NSString *displayScalingFilter;
@property(nonatomic, readonly) NSString *effectiveDisplayScalingFilter;
@property(nonatomic, readonly) NSString *automaticDisplayScalingFilter;
@property(nonatomic, readonly) BOOL windowsGuest;
@property(nonatomic, readonly) BOOL dynamicResolutionEnabled;
@property(nonatomic, readonly) NSString *displayRefreshRate;
@property(nonatomic, readonly) NSUInteger activeRefreshRateHz;
@property(nonatomic, readonly) NSUInteger detectedHostRefreshRateHz;
@property(nonatomic, readonly) BOOL guestToolsUpdateAvailable;
@property(nonatomic, readonly) BOOL supportsSignedDriverTrack;
@property(nonatomic, readonly) NSString *activeWindowsDriverTrack;
@property(nonatomic, readonly, getter=isPaused) BOOL paused;
/// Live or cached (from State/GuestToolsStatus.plist) Guest Tools & Modern HTTPS status dictionary.
/// Keys: @"Running" (NSNumber BOOL), @"Connected" (NSNumber BOOL), @"Installed" (NSNumber BOOL),
/// @"UpdateAvailable" (NSNumber BOOL), @"DriverVersion" (NSString), @"AgentVersion" (NSString),
/// @"BundledDriverVersion" (NSString), @"BundledAgentVersion" (NSString),
/// @"BundledRootCertVersion" (NSString), @"GuestOSVersion" (NSString),
/// @"TLS12Enabled" (NSNumber BOOL), @"TLSRebootRequired" (NSNumber BOOL),
/// @"KB3140245Present" (NSNumber BOOL), @"KB4019276Present" (NSNumber BOOL),
/// @"RootCertBundleVersion" (NSString), @"RootCertsOutdated" (NSNumber BOOL),
/// @"InstallerRunning" (NSNumber BOOL).
+ (NSDictionary<NSString *, id> *)guestToolsStatusForMachine:(VIMMachine *)machine;
+ (void)applyModernHTTPSForMachine:(VIMMachine *)machine window:(NSWindow *)window completion:(void (^_Nullable)(BOOL ok, NSString *_Nullable message))completion;
+ (void)restartGuestForMachine:(VIMMachine *)machine;
+ (void)installGuestToolsForMachine:(VIMMachine *)machine window:(NSWindow *)window;
+ (void)switchWindowsDriverTrack:(NSString *)track
                      forMachine:(VIMMachine *)machine
                          window:(nullable NSWindow *)window
                      completion:(void (^_Nullable)(void))completion;
+ (nullable NSString *)guestToolsISOPath;
+ (void)displayScalingPreferencesChangedForMachine:(VIMMachine *)machine;
+ (void)previewMetalFXSharpness:(NSInteger)percent forMachine:(VIMMachine *)machine;
+ (void)previewFSRSharpness:(NSInteger)percent forMachine:(VIMMachine *)machine;
+ (void)displayRefreshPreferencesChangedForMachine:(VIMMachine *)machine;
+ (void)dynamicResolutionPreferencesChangedForMachine:(VIMMachine *)machine;
+ (void)inputPreferencesChangedForMachine:(VIMMachine *)machine;
+ (void)fullScreenMenuBarPreferenceChanged;
/// Opens/focuses the window without starting an emulator or acquiring the disk.
+ (void)showMachineWindow:(VIMMachine *)machine;
/// Read-only toolbar layout inspection, without booting or opening menus.
+ (NSDictionary *)inspectToolbarForMachine:(VIMMachine *)machine;
/// YES accepts the request; Apple silicon first verifies Rosetta asynchronously.
/// Missing Rosetta cancels that start and presents Apple's installation option.
+ (BOOL)openMachine:(VIMMachine *)machine error:(NSError **)error;
+ (BOOL)openMachine:(VIMMachine *)machine bootToFirmware:(BOOL)bootToFirmware error:(NSError **)error;
+ (void)startMachineToBootMenu:(VIMMachine *)machine;
/// Development/production-path preparation entry point; does not install yet.
+ (BOOL)prepareMachine:(VIMMachine *)machine error:(NSError **)error;
/// Prepare and install using the native transaction; leaves reboot explicit.
+ (BOOL)installMachine:(VIMMachine *)machine error:(NSError **)error;
+ (BOOL)repairMachine:(VIMMachine *)machine error:(NSError **)error;
+ (BOOL)hasRunningMachines;
+ (BOOL)isRunningMachine:(VIMMachine *)machine;
+ (BOOL)isPausedMachine:(VIMMachine *)machine;
+ (void)togglePauseForMachine:(VIMMachine *)machine;
+ (NSDictionary *)networkDetailsForMachine:(VIMMachine *)machine;
+ (void)changeNetworkMode:(NSString *)mode connected:(BOOL)connected machine:(VIMMachine *)machine window:(NSWindow *)window completion:(void (^)(NSError *_Nullable))completion;
+ (void)setNetworkConnected:(BOOL)connected machine:(VIMMachine *)machine completion:(void (^)(NSError *_Nullable))completion;
+ (void)enableGuestRemoteLogin:(VIMMachine *)machine completion:(void (^)(NSError *_Nullable))completion;
+ (void)clipboardPreferencesChangedForMachine:(VIMMachine *)machine;
+ (void)sharedFoldersChangedForMachine:(VIMMachine *)machine;
+ (void)openGuestPreferences:(NSString *)pane machine:(VIMMachine *)machine completion:(void (^)(NSError *_Nullable))completion;
+ (void)openHostConnection:(NSURL *)URL inMachine:(VIMMachine *)machine completion:(void (^)(NSError *_Nullable))completion;
+ (NSString *)statusForMachine:(VIMMachine *)machine;
+ (void)stopAll;
+ (NSArray<NSString *> *)runningMachineNames;
+ (void)requestShutdownAll;
- (IBAction)configureMachine:(id)sender;
- (IBAction)showSnapshots:(id)sender;
- (IBAction)startAgain:(id)sender;
- (IBAction)shutdown:(id)sender;
- (IBAction)forceStop:(id)sender;
- (IBAction)togglePause:(nullable id)sender;
- (IBAction)pauseMachine:(nullable id)sender;
- (IBAction)resumeMachine:(nullable id)sender;
- (void)syncWindowsRefreshRate;
- (IBAction)showInstallationGuide:(id)sender;
- (IBAction)showSessionDetails:(id)sender;
- (IBAction)finishGraphicsSetup:(id)sender;
- (IBAction)checkGraphicsSetup:(id)sender;
- (IBAction)showGuestDiagnostics:(id)sender;
- (IBAction)togglePerformanceHUD:(id)sender;
- (void)releaseGuestKeys;
- (NSMenu *)deviceMenuForKind:(NSString *)kind;
- (IBAction)sendMenuShortcut:(NSMenuItem *)sender;
- (IBAction)resetMachine:(id)sender;
- (IBAction)restartToBIOSBootMenu:(nullable id)sender;
- (IBAction)changeRetinaMode:(NSMenuItem *)sender;
- (IBAction)changeDisplayScalingFilter:(NSMenuItem *)sender;
- (IBAction)changeDisplayRefreshRate:(NSMenuItem *)sender;
- (IBAction)toggleDynamicResolution:(id)sender;
- (IBAction)resetToRecommendedWindowSize:(id)sender;
- (IBAction)takeScreenshot:(id)sender;
- (IBAction)showNetworkSettings:(id)sender;
- (IBAction)showSoundSettings:(id)sender;
- (IBAction)showMicrophoneSettings:(id)sender;
- (IBAction)showSharingSettings:(id)sender;
- (IBAction)showSSHSettings:(id)sender;
- (IBAction)showKeyboardSettings:(id)sender;
- (IBAction)sendForceQuitKey:(id)sender;
- (IBAction)toggleDeviceToolbar:(id)sender;
- (IBAction)downloadApps:(id)sender;
- (IBAction)installGuestTools:(id)sender;
- (IBAction)switchWindowsDriverTrackMenuAction:(NSMenuItem *)sender;
- (IBAction)chooseOpticalMedia:(id)sender;
- (IBAction)ejectOpticalMedia:(id)sender;
+ (void)chooseOpticalMediaForMachine:(VIMMachine *)machine window:(NSWindow *)window;
+ (void)ejectOpticalMediaForMachine:(VIMMachine *)machine window:(NSWindow *)window;
+ (NSString *)connectedOpticalMediaForMachine:(VIMMachine *)machine;
+ (NSArray<NSDictionary *> *)connectedImagesForMachine:(VIMMachine *)machine;
+ (void)chooseImageForMachine:(VIMMachine *)machine slot:(NSUInteger)slot window:(NSWindow *)window;
+ (void)ejectImageForMachine:(VIMMachine *)machine slot:(NSUInteger)slot window:(NSWindow *)window;
+ (void)insertImage:(NSString *)path slot:(NSUInteger)slot machine:(VIMMachine *)machine completion:(void (^)(NSError *_Nullable))completion;
/// Same media operation used by the picker/eject UI. Empty path ejects.
+ (void)insertOpticalMedia:(NSString *)path machine:(VIMMachine *)machine completion:(void (^)(NSError *_Nullable))completion;
@end
NS_ASSUME_NONNULL_END
