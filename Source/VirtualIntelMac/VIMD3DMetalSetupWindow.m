#import "VIMD3DMetalSetupWindow.h"
#import "VIMD3DMetalManager.h"
#import "VIMAlerts.h"
#import "VIMLocalization.h"
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

typedef NS_ENUM(NSInteger, VIMD3DMetalBadgeState) {
    VIMD3DMetalBadgeNeutral = 0,
    VIMD3DMetalBadgePass,
    VIMD3DMetalBadgeWarn,
    VIMD3DMetalBadgeFail
};

@interface VIMD3DMetalStatusRow : NSView
@property(nonatomic, strong) NSImageView *iconView;
@property(nonatomic, strong) NSTextField *titleLabel;
@property(nonatomic, strong) NSTextField *valueLabel;
- (instancetype)initWithTitle:(NSString *)title;
- (void)setBadgeState:(VIMD3DMetalBadgeState)state detail:(NSString *)detail toolTip:(nullable NSString *)toolTip;
@end

@implementation VIMD3DMetalStatusRow
- (instancetype)initWithTitle:(NSString *)title {
    if ((self = [super initWithFrame:NSZeroRect])) {
        self.translatesAutoresizingMaskIntoConstraints = NO;

        self.iconView = [NSImageView new];
        self.iconView.translatesAutoresizingMaskIntoConstraints = NO;
        self.iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightMedium];

        self.titleLabel = [NSTextField labelWithString:title];
        self.titleLabel.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium];
        self.titleLabel.textColor = NSColor.labelColor;
        self.titleLabel.translatesAutoresizingMaskIntoConstraints = NO;
        [self.titleLabel setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
        [self.titleLabel setContentCompressionResistancePriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];

        self.valueLabel = [NSTextField wrappingLabelWithString:@""];
        self.valueLabel.font = [NSFont systemFontOfSize:12];
        self.valueLabel.textColor = NSColor.secondaryLabelColor;
        self.valueLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
        self.valueLabel.maximumNumberOfLines = 2;
        self.valueLabel.translatesAutoresizingMaskIntoConstraints = NO;
        [self.valueLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

        [self addSubview:self.iconView];
        [self addSubview:self.titleLabel];
        [self addSubview:self.valueLabel];

        [NSLayoutConstraint activateConstraints:@[
            [self.iconView.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
            [self.iconView.topAnchor constraintEqualToAnchor:self.topAnchor constant:2],
            [self.iconView.widthAnchor constraintEqualToConstant:18],
            [self.iconView.heightAnchor constraintEqualToConstant:18],

            [self.titleLabel.leadingAnchor constraintEqualToAnchor:self.iconView.trailingAnchor constant:8],
            [self.titleLabel.topAnchor constraintEqualToAnchor:self.topAnchor constant:2],
            [self.titleLabel.widthAnchor constraintEqualToConstant:112],

            [self.valueLabel.leadingAnchor constraintEqualToAnchor:self.titleLabel.trailingAnchor constant:10],
            [self.valueLabel.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
            [self.valueLabel.topAnchor constraintEqualToAnchor:self.topAnchor constant:2],
            [self.valueLabel.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-2],
            [self.heightAnchor constraintGreaterThanOrEqualToConstant:22]
        ]];
    }
    return self;
}

- (void)setBadgeState:(VIMD3DMetalBadgeState)state detail:(NSString *)detail toolTip:(nullable NSString *)toolTip {
    NSString *symbolName = @"circle.dashed";
    NSColor *tint = NSColor.tertiaryLabelColor;
    NSColor *textColor = NSColor.secondaryLabelColor;
    switch (state) {
        case VIMD3DMetalBadgePass:
            symbolName = @"checkmark.circle.fill";
            tint = NSColor.systemGreenColor;
            textColor = NSColor.labelColor;
            break;
        case VIMD3DMetalBadgeWarn:
            symbolName = @"exclamationmark.triangle.fill";
            tint = NSColor.systemOrangeColor;
            textColor = NSColor.labelColor;
            break;
        case VIMD3DMetalBadgeFail:
            symbolName = @"xmark.circle.fill";
            tint = NSColor.systemRedColor;
            textColor = NSColor.systemRedColor;
            break;
        case VIMD3DMetalBadgeNeutral:
            break;
    }
    self.iconView.image = [NSImage imageWithSystemSymbolName:symbolName accessibilityDescription:nil];
    self.iconView.contentTintColor = tint;
    self.valueLabel.stringValue = detail ?: @"";
    self.valueLabel.textColor = textColor;
    self.valueLabel.toolTip = toolTip;
}
@end

static VIMD3DMetalSetupWindow *gSharedSetupWindow = nil;

@interface VIMD3DMetalSetupWindow () <NSWindowDelegate>
@property(nonatomic, copy, nullable) void (^completionHandler)(void);
@property(nonatomic, strong) VIMD3DMetalStatusRow *pathRow;
@property(nonatomic, strong) VIMD3DMetalStatusRow *versionRow;
@property(nonatomic, strong) VIMD3DMetalStatusRow *slicesRow;
@property(nonatomic, strong) VIMD3DMetalStatusRow *minOSRow;
@property(nonatomic, strong) VIMD3DMetalStatusRow *selfTestRow;
@property(nonatomic, strong) NSTextField *diagnosticLabel;
@property(nonatomic, strong) NSButton *importDMGButton;
@property(nonatomic, strong) NSButton *chooseFrameworkButton;
@property(nonatomic, strong) NSButton *autoDetectButton;
@property(nonatomic, strong) NSButton *selfTestButton;
@property(nonatomic, strong) NSButton *removeButton;
@property(nonatomic, strong) NSButton *openDownloadsButton;
@property(nonatomic, strong) NSButton *closeButton;
@property(nonatomic, strong) NSProgressIndicator *spinner;
@property(nonatomic, strong) NSTextField *footerStatusLabel;
@property(nonatomic, strong, nullable) VIMD3DMetalValidationResult *lastValidation;
@property(nonatomic, strong, nullable) VIMD3DMetalSelfTestResult *lastSelfTest;
@property(nonatomic, assign) BOOL busy;
@end

@implementation VIMD3DMetalSetupWindow

+ (void)showFromWindow:(nullable NSWindow *)parentWindow {
    [self showFromWindow:parentWindow completion:nil];
}

+ (void)showFromWindow:(nullable NSWindow *)parentWindow completion:(nullable void (^)(void))completion {
    if (!gSharedSetupWindow) {
        gSharedSetupWindow = [[self alloc] init];
    }
    gSharedSetupWindow.completionHandler = completion;
    [gSharedSetupWindow refreshStatus];
    if (gSharedSetupWindow.window.miniaturized) {
        [gSharedSetupWindow.window deminiaturize:nil];
    }
    if (parentWindow && !gSharedSetupWindow.window.visible) {
        NSRect pf = parentWindow.frame;
        NSRect wf = gSharedSetupWindow.window.frame;
        wf.origin.x = round(NSMidX(pf) - NSWidth(wf) * 0.5);
        wf.origin.y = round(NSMidY(pf) - NSHeight(wf) * 0.5);
        [gSharedSetupWindow.window setFrame:wf display:NO];
    }
    [gSharedSetupWindow showWindow:nil];
    [gSharedSetupWindow.window makeKeyAndOrderFront:nil];
}

- (instancetype)init {
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 580, 470)
                                                   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
    if ((self = [super initWithWindow:window])) {
        window.releasedWhenClosed = NO;
        window.delegate = self;
        window.windowController = self;
        window.minSize = NSMakeSize(540, 440);
        window.title = VIMLocalized(@"d3dmetal.setup.window-title", @"Apple D3DMetal Setup");
        window.tabbingMode = NSWindowTabbingModeDisallowed;
        window.collectionBehavior = NSWindowCollectionBehaviorFullScreenNone;

        [self buildUI];
        [NSNotificationCenter.defaultCenter addObserver:self
                                               selector:@selector(configurationDidChange:)
                                                   name:VIMD3DMetalConfigurationChangedNotification
                                                 object:nil];
        [self refreshStatus];
        [window center];
    }
    return self;
}

- (void)dealloc {
    [NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)buildUI {
    NSView *content = self.window.contentView;

    // 1. Header
    NSImage *headerSymbol = [NSImage imageWithSystemSymbolName:@"cube.transparent.fill" accessibilityDescription:nil];
    NSImageView *headerIcon = [NSImageView imageViewWithImage:headerSymbol];
    headerIcon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:28 weight:NSFontWeightRegular];
    headerIcon.contentTintColor = NSColor.controlAccentColor;
    headerIcon.translatesAutoresizingMaskIntoConstraints = NO;
    [headerIcon.widthAnchor constraintEqualToConstant:36].active = YES;
    [headerIcon.heightAnchor constraintEqualToConstant:36].active = YES;

    NSTextField *titleLabel = [NSTextField labelWithString:VIMLocalized(@"d3dmetal.setup.header-title", @"Apple D3DMetal")];
    titleLabel.font = [NSFont systemFontOfSize:16 weight:NSFontWeightSemibold];
    NSTextField *subtitleLabel = [NSTextField wrappingLabelWithString:VIMLocalized(@"d3dmetal.setup.header-subtitle", @"Built-in DXMT Neptune is the default high-performance DirectX 9–11 backend. Apple D3DMetal 4.0b4+ is an optional Apple-supplied alternative backend for compatibility and testing on macOS 27+.")];
    subtitleLabel.font = [NSFont systemFontOfSize:12];
    subtitleLabel.textColor = NSColor.secondaryLabelColor;

    NSStackView *headerText = [NSStackView stackViewWithViews:@[titleLabel, subtitleLabel]];
    headerText.orientation = NSUserInterfaceLayoutOrientationVertical;
    headerText.alignment = NSLayoutAttributeLeading;
    headerText.spacing = 3;

    NSStackView *headerRow = [NSStackView stackViewWithViews:@[headerIcon, headerText]];
    headerRow.spacing = 12;
    headerRow.alignment = NSLayoutAttributeTop;
    headerRow.translatesAutoresizingMaskIntoConstraints = NO;

    // 2. License & Minimum Version Notice Banner
    NSBox *bannerBox = [NSBox new];
    bannerBox.boxType = NSBoxCustom;
    bannerBox.cornerRadius = 8;
    bannerBox.borderWidth = 0.75;
    bannerBox.borderColor = NSColor.separatorColor;
    bannerBox.fillColor = NSColor.controlBackgroundColor;
    bannerBox.contentViewMargins = NSMakeSize(12, 10);
    bannerBox.translatesAutoresizingMaskIntoConstraints = NO;

    NSImageView *infoIcon = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:@"info.circle.fill" accessibilityDescription:nil]];
    infoIcon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightMedium];
    infoIcon.contentTintColor = NSColor.systemBlueColor;
    [infoIcon.widthAnchor constraintEqualToConstant:18].active = YES;
    [infoIcon.heightAnchor constraintEqualToConstant:18].active = YES;

    NSTextField *bannerText = [NSTextField wrappingLabelWithString:VIMLocalized(@"d3dmetal.setup.license-banner", @"Requires native ARM64 D3DMetal 4.0 beta 4 or later (4.0 beta 3 and older are x86_64-only). Supplied directly by you under Apple’s license and never bundled.")];
    bannerText.font = [NSFont systemFontOfSize:11.5];
    bannerText.textColor = NSColor.secondaryLabelColor;

    NSStackView *bannerStack = [NSStackView stackViewWithViews:@[infoIcon, bannerText]];
    bannerStack.spacing = 8;
    bannerStack.alignment = NSLayoutAttributeTop;
    bannerStack.translatesAutoresizingMaskIntoConstraints = NO;
    [bannerBox.contentView addSubview:bannerStack];
    [NSLayoutConstraint activateConstraints:@[
        [bannerStack.leadingAnchor constraintEqualToAnchor:bannerBox.contentView.leadingAnchor],
        [bannerStack.trailingAnchor constraintEqualToAnchor:bannerBox.contentView.trailingAnchor],
        [bannerStack.topAnchor constraintEqualToAnchor:bannerBox.contentView.topAnchor],
        [bannerStack.bottomAnchor constraintEqualToAnchor:bannerBox.contentView.bottomAnchor]
    ]];

    // 3. Structured Status Checklist Card
    NSBox *statusBox = [NSBox new];
    statusBox.boxType = NSBoxCustom;
    statusBox.cornerRadius = 8;
    statusBox.borderWidth = 0.75;
    statusBox.borderColor = NSColor.separatorColor;
    statusBox.fillColor = NSColor.controlBackgroundColor;
    statusBox.contentViewMargins = NSMakeSize(14, 12);
    statusBox.translatesAutoresizingMaskIntoConstraints = NO;

    NSTextField *checklistHeading = [NSTextField labelWithString:VIMLocalized(@"d3dmetal.setup.checklist-heading", @"Status")];
    checklistHeading.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold];
    checklistHeading.textColor = NSColor.labelColor;

    self.pathRow = [[VIMD3DMetalStatusRow alloc] initWithTitle:VIMLocalized(@"d3dmetal.setup.row.path", @"Framework:")];
    self.versionRow = [[VIMD3DMetalStatusRow alloc] initWithTitle:VIMLocalized(@"d3dmetal.setup.row.version", @"Version:")];
    self.slicesRow = [[VIMD3DMetalStatusRow alloc] initWithTitle:VIMLocalized(@"d3dmetal.setup.row.arm64", @"Architecture:")];
    self.minOSRow = [[VIMD3DMetalStatusRow alloc] initWithTitle:VIMLocalized(@"d3dmetal.setup.row.minos", @"macOS:")];
    self.selfTestRow = [[VIMD3DMetalStatusRow alloc] initWithTitle:VIMLocalized(@"d3dmetal.setup.row.selftest", @"Self-Test:")];

    self.diagnosticLabel = [NSTextField wrappingLabelWithString:@""];
    self.diagnosticLabel.font = [NSFont systemFontOfSize:11.5];
    self.diagnosticLabel.textColor = NSColor.systemRedColor;
    self.diagnosticLabel.hidden = YES;

    NSStackView *statusStack = [NSStackView stackViewWithViews:@[
        checklistHeading,
        self.pathRow,
        self.versionRow,
        self.slicesRow,
        self.minOSRow,
        self.selfTestRow,
        self.diagnosticLabel
    ]];
    statusStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    statusStack.alignment = NSLayoutAttributeLeading;
    statusStack.spacing = 8;
    statusStack.translatesAutoresizingMaskIntoConstraints = NO;
    [statusBox.contentView addSubview:statusStack];

    NSMutableArray<NSLayoutConstraint *> *statusConstraints = [NSMutableArray arrayWithArray:@[
        [statusStack.leadingAnchor constraintEqualToAnchor:statusBox.contentView.leadingAnchor],
        [statusStack.trailingAnchor constraintEqualToAnchor:statusBox.contentView.trailingAnchor],
        [statusStack.topAnchor constraintEqualToAnchor:statusBox.contentView.topAnchor],
        [statusStack.bottomAnchor constraintEqualToAnchor:statusBox.contentView.bottomAnchor],
        [self.diagnosticLabel.widthAnchor constraintEqualToAnchor:statusStack.widthAnchor]
    ]];
    for (VIMD3DMetalStatusRow *row in @[self.pathRow, self.versionRow, self.slicesRow, self.minOSRow, self.selfTestRow]) {
        [statusConstraints addObject:[row.widthAnchor constraintEqualToAnchor:statusStack.widthAnchor]];
    }
    [NSLayoutConstraint activateConstraints:statusConstraints];

    // 4. Action Buttons (2 tidy rows so they fit comfortably at minSize without wrapping/clipping)
    self.importDMGButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.import-dmg", @"Import DMG…") target:self action:@selector(importFromDMG:)];
    self.importDMGButton.bezelStyle = NSBezelStyleRounded;
    self.chooseFrameworkButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.choose-framework", @"Choose Framework…") target:self action:@selector(chooseFramework:)];
    self.autoDetectButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.auto-detect", @"Auto-Detect") target:self action:@selector(autoDetect:)];
    self.selfTestButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.run-selftest", @"Run Self-Test") target:self action:@selector(runSelfTest:)];
    self.removeButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.remove", @"Remove") target:self action:@selector(removeConfiguration:)];
    self.openDownloadsButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.open-apple-downloads", @"Open Apple Developer Downloads…") target:self action:@selector(openAppleDeveloperDownloads:)];
    self.openDownloadsButton.image = [NSImage imageWithSystemSymbolName:@"arrow.up.right.square" accessibilityDescription:nil];
    self.openDownloadsButton.imagePosition = NSImageLeading;

    NSStackView *primaryActions = [NSStackView stackViewWithViews:@[self.importDMGButton, self.chooseFrameworkButton, self.autoDetectButton]];
    primaryActions.spacing = 8;
    primaryActions.alignment = NSLayoutAttributeCenterY;
    primaryActions.translatesAutoresizingMaskIntoConstraints = NO;

    NSView *actionSpacer = [NSView new];
    [actionSpacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *secondaryActions = [NSStackView stackViewWithViews:@[self.selfTestButton, self.removeButton, actionSpacer, self.openDownloadsButton]];
    secondaryActions.spacing = 8;
    secondaryActions.alignment = NSLayoutAttributeCenterY;
    secondaryActions.translatesAutoresizingMaskIntoConstraints = NO;

    // 5. Footer Status + Close
    self.spinner = [NSProgressIndicator new];
    self.spinner.style = NSProgressIndicatorStyleSpinning;
    self.spinner.controlSize = NSControlSizeSmall;
    self.spinner.displayedWhenStopped = NO;
    self.spinner.translatesAutoresizingMaskIntoConstraints = NO;

    self.footerStatusLabel = [NSTextField wrappingLabelWithString:@""];
    self.footerStatusLabel.font = [NSFont systemFontOfSize:11.5];
    self.footerStatusLabel.textColor = NSColor.secondaryLabelColor;
    self.footerStatusLabel.translatesAutoresizingMaskIntoConstraints = NO;

    self.closeButton = [NSButton buttonWithTitle:VIMLocalized(@"d3dmetal.setup.done", @"Done") target:self action:@selector(closeWindow:)];
    self.closeButton.keyEquivalent = @"\r";

    NSStackView *footerLeft = [NSStackView stackViewWithViews:@[self.spinner, self.footerStatusLabel]];
    footerLeft.spacing = 8;
    footerLeft.alignment = NSLayoutAttributeCenterY;
    [footerLeft setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSView *footerSpacer = [NSView new];
    [footerSpacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *footerRow = [NSStackView stackViewWithViews:@[footerLeft, footerSpacer, self.closeButton]];
    footerRow.spacing = 12;
    footerRow.alignment = NSLayoutAttributeCenterY;
    footerRow.translatesAutoresizingMaskIntoConstraints = NO;

    NSBox *separator = [NSBox new];
    separator.boxType = NSBoxSeparator;
    separator.translatesAutoresizingMaskIntoConstraints = NO;

    for (NSView *sub in @[headerRow, bannerBox, statusBox, primaryActions, secondaryActions, separator, footerRow]) {
        [content addSubview:sub];
    }

    [NSLayoutConstraint activateConstraints:@[
        [headerRow.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:20],
        [headerRow.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-20],
        [headerRow.topAnchor constraintEqualToAnchor:content.topAnchor constant:18],

        [bannerBox.leadingAnchor constraintEqualToAnchor:headerRow.leadingAnchor],
        [bannerBox.trailingAnchor constraintEqualToAnchor:headerRow.trailingAnchor],
        [bannerBox.topAnchor constraintEqualToAnchor:headerRow.bottomAnchor constant:12],

        [statusBox.leadingAnchor constraintEqualToAnchor:headerRow.leadingAnchor],
        [statusBox.trailingAnchor constraintEqualToAnchor:headerRow.trailingAnchor],
        [statusBox.topAnchor constraintEqualToAnchor:bannerBox.bottomAnchor constant:12],

        [primaryActions.leadingAnchor constraintEqualToAnchor:headerRow.leadingAnchor],
        [primaryActions.trailingAnchor constraintLessThanOrEqualToAnchor:headerRow.trailingAnchor],
        [primaryActions.topAnchor constraintEqualToAnchor:statusBox.bottomAnchor constant:14],

        [secondaryActions.leadingAnchor constraintEqualToAnchor:headerRow.leadingAnchor],
        [secondaryActions.trailingAnchor constraintEqualToAnchor:headerRow.trailingAnchor],
        [secondaryActions.topAnchor constraintEqualToAnchor:primaryActions.bottomAnchor constant:8],

        [separator.leadingAnchor constraintEqualToAnchor:headerRow.leadingAnchor],
        [separator.trailingAnchor constraintEqualToAnchor:headerRow.trailingAnchor],
        [separator.topAnchor constraintGreaterThanOrEqualToAnchor:secondaryActions.bottomAnchor constant:12],
        [separator.bottomAnchor constraintEqualToAnchor:footerRow.topAnchor constant:-12],

        [footerRow.leadingAnchor constraintEqualToAnchor:headerRow.leadingAnchor],
        [footerRow.trailingAnchor constraintEqualToAnchor:headerRow.trailingAnchor],
        [footerRow.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-16]
    ]];
}

#pragma mark - State & Rendering

- (void)configurationDidChange:(NSNotification *)notification {
    (void)notification;
    if (!self.busy) {
        [self refreshStatus];
    }
}

- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    if (self.completionHandler) {
        void (^cb)(void) = self.completionHandler;
        self.completionHandler = nil;
        cb();
    }
}

- (void)setBusyState:(BOOL)busy message:(nullable NSString *)message {
    self.busy = busy;
    if (busy) {
        [self.spinner startAnimation:nil];
        self.footerStatusLabel.stringValue = message ?: @"";
    } else {
        [self.spinner stopAnimation:nil];
        if (message.length) self.footerStatusLabel.stringValue = message;
    }
    [self updateButtons];
}

- (void)updateButtons {
    BOOL hasConfigured = [VIMD3DMetalManager configuredFrameworkPath].length > 0
        || [NSFileManager.defaultManager fileExistsAtPath:[VIMD3DMetalManager managedFrameworkURL].path];
    self.importDMGButton.enabled = !self.busy;
    self.chooseFrameworkButton.enabled = !self.busy;
    self.autoDetectButton.enabled = !self.busy;
    self.selfTestButton.enabled = !self.busy && self.lastValidation.valid;
    self.removeButton.enabled = !self.busy && hasConfigured;
    self.closeButton.enabled = !self.busy;
}

- (void)refreshStatus {
    NSString *configuredPath = [VIMD3DMetalManager configuredFrameworkPath];
    if (self.lastSelfTest && ![self.lastSelfTest.frameworkPath isEqualToString:configuredPath ?: @""]) {
        self.lastSelfTest = nil;
    }

    VIMD3DMetalValidationResult *v = [VIMD3DMetalManager validateFrameworkAtPath:configuredPath];
    self.lastValidation = v;

    if (!configuredPath.length) {
        [self.pathRow setBadgeState:VIMD3DMetalBadgeNeutral
                             detail:VIMLocalized(@"d3dmetal.setup.status.not-configured", @"Not configured")
                            toolTip:nil];
        [self.versionRow setBadgeState:VIMD3DMetalBadgeNeutral
                                detail:VIMLocalized(@"d3dmetal.setup.status.requires-4b4", @"Requires 4.0 beta 4+")
                               toolTip:nil];
        [self.slicesRow setBadgeState:VIMD3DMetalBadgeNeutral
                               detail:VIMLocalized(@"d3dmetal.setup.status.arm64-pending", @"Requires native ARM64 (5/5)")
                              toolTip:nil];
        [self.minOSRow setBadgeState:VIMD3DMetalBadgeNeutral
                              detail:[NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.host-os", @"Running macOS %@"), v.hostOSString]
                             toolTip:nil];
        [self.selfTestRow setBadgeState:VIMD3DMetalBadgeNeutral
                                 detail:VIMLocalized(@"d3dmetal.setup.status.selftest-unconfigured", @"Not configured")
                                toolTip:nil];
        self.diagnosticLabel.hidden = YES;
        self.diagnosticLabel.stringValue = @"";
        if (!self.busy) {
            self.footerStatusLabel.stringValue = VIMLocalized(@"d3dmetal.setup.footer.default", @"Built-in DXMT is ready with zero setup.");
        }
        [self updateButtons];
        return;
    }

    // Framework Path row
    NSString *originTag = v.isManagedCopy
        ? VIMLocalized(@"d3dmetal.setup.origin.managed", @"Managed")
        : VIMLocalized(@"d3dmetal.setup.origin.external", @"External");
    NSString *pathDisplay = [NSString stringWithFormat:@"%@ (%@)", configuredPath.stringByAbbreviatingWithTildeInPath, originTag];
    [self.pathRow setBadgeState:(v.valid ? VIMD3DMetalBadgePass : VIMD3DMetalBadgeFail)
                         detail:pathDisplay
                        toolTip:configuredPath];

    // Version row
    NSString *verDetail = v.displayVersion;
    BOOL verOK = v.versionSupported && v.sourceVersionSupported;
    [self.versionRow setBadgeState:(verOK ? VIMD3DMetalBadgePass : VIMD3DMetalBadgeFail)
                            detail:verOK
                                ? [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.version-ok", @"%@ · Compatible"), verDetail]
                                : [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.version-bad", @"%@ · Requires ≥ 4.0b4"), verDetail]
                           toolTip:v.sourceVersionDisplay.length ? [NSString stringWithFormat:@"Source %@", v.sourceVersionDisplay] : nil];

    // ARM64 Slices row
    if (v.allARM64Present) {
        [self.slicesRow setBadgeState:VIMD3DMetalBadgePass
                               detail:[NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.arm64-ok", @"Native ARM64 (%lu/%lu)"), (unsigned long)v.arm64SliceCount, (unsigned long)v.expectedBinaryCount]
                              toolTip:nil];
    } else if (v.x86_64Only) {
        [self.slicesRow setBadgeState:VIMD3DMetalBadgeFail
                               detail:[NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.arm64-x86only", @"x86_64 only (0/%lu ARM64)"), (unsigned long)v.expectedBinaryCount]
                              toolTip:nil];
    } else {
        [self.slicesRow setBadgeState:VIMD3DMetalBadgeFail
                               detail:[NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.arm64-partial", @"Partial ARM64 (%lu/%lu)"), (unsigned long)v.arm64SliceCount, (unsigned long)v.expectedBinaryCount]
                              toolTip:nil];
    }

    // macOS minos row
    if (v.hasMinOS) {
        NSString *osDetail = v.hostOSCompatible
            ? [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.minos-ok", @"macOS %@+ · Compatible"), v.requiredMinOSString]
            : [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.minos-bad", @"Requires macOS %@+ (current %@)"), v.requiredMinOSString, v.hostOSString];
        [self.minOSRow setBadgeState:(v.hostOSCompatible ? VIMD3DMetalBadgePass : VIMD3DMetalBadgeFail)
                              detail:osDetail
                             toolTip:nil];
    } else {
        [self.minOSRow setBadgeState:VIMD3DMetalBadgeWarn
                              detail:[NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.host-os", @"Running macOS %@"), v.hostOSString]
                             toolTip:nil];
    }

    // Live Self-Test row
    if (self.lastSelfTest) {
        if (self.lastSelfTest.passed) {
            NSString *gpuDetail = [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.status.selftest-pass", @"Passed · %@ (D3D %@)"),
                                   self.lastSelfTest.gpuName ?: @"Apple GPU",
                                   self.lastSelfTest.featureLevel ?: @"11.1"];
            NSString *tip = [NSString stringWithFormat:@"ABI v%u · D3DMetal %@", self.lastSelfTest.abiVersion, self.lastSelfTest.frameworkVersion ?: v.displayVersion];
            [self.selfTestRow setBadgeState:VIMD3DMetalBadgePass detail:gpuDetail toolTip:tip];
        } else {
            [self.selfTestRow setBadgeState:VIMD3DMetalBadgeFail
                                     detail:self.lastSelfTest.errorMessage ?: VIMLocalized(@"d3dmetal.setup.status.selftest-fail", @"Self-test failed.")
                                    toolTip:self.lastSelfTest.errorMessage];
        }
    } else if (v.valid) {
        [self.selfTestRow setBadgeState:VIMD3DMetalBadgeWarn
                                 detail:VIMLocalized(@"d3dmetal.setup.status.selftest-ready", @"Not run yet")
                                toolTip:nil];
    } else {
        [self.selfTestRow setBadgeState:VIMD3DMetalBadgeFail
                                 detail:VIMLocalized(@"d3dmetal.setup.status.selftest-blocked", @"Requires compatible 4.0b4+ framework")
                                toolTip:nil];
    }

    // Diagnostic message
    if (!v.valid && v.failureReason.length) {
        self.diagnosticLabel.stringValue = v.failureReason;
        self.diagnosticLabel.hidden = NO;
    } else {
        self.diagnosticLabel.stringValue = @"";
        self.diagnosticLabel.hidden = YES;
    }

    if (!self.busy) {
        self.footerStatusLabel.stringValue = v.valid
            ? VIMLocalized(@"d3dmetal.setup.footer.ready", @"Ready. Select Apple D3DMetal in a VM’s Graphics settings to use it.")
            : VIMLocalized(@"d3dmetal.setup.footer.invalid", @"Unavailable. Windows VMs will use built-in DXMT.");
    }
    [self updateButtons];
}

#pragma mark - Actions

- (void)importFromDMG:(id)sender {
    (void)sender;
    if (self.busy) return;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.allowedContentTypes = @[UTTypeDiskImage];
    panel.prompt = VIMLocalized(@"d3dmetal.setup.panel.import", @"Import");
    panel.message = VIMLocalized(@"d3dmetal.setup.panel.import-dmg-message", @"Select Apple’s Evaluation environment for Windows games 4.0 beta 4 or newer (.dmg). The disk image will be mounted read-only, validated, copied into Application Support, and detached immediately.");

    __weak typeof(self) weakSelf = self;
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response != NSModalResponseOK || !panel.URL) return;
        [weakSelf setBusyState:YES message:VIMLocalized(@"d3dmetal.setup.busy.importing-dmg", @"Mounting DMG read-only, validating ARM64 slices, and importing…")];
        [VIMD3DMetalManager importFromDMGAtURL:panel.URL completion:^(VIMD3DMetalValidationResult *result, NSError *error) {
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            [strongSelf setBusyState:NO message:nil];
            if (error || !result.valid) {
                [strongSelf refreshStatus];
                NSAlert *alert = [NSAlert new];
                alert.alertStyle = NSAlertStyleWarning;
                alert.messageText = VIMLocalized(@"d3dmetal.setup.alert.import-failed-title", @"Could Not Import D3DMetal.framework");
                alert.informativeText = error.localizedDescription ?: result.failureReason ?: VIMLocalized(@"d3dmetal.error.dmg-import-failed", @"Failed to import D3DMetal.framework from the disk image.");
                [alert addButtonWithTitle:VIMLocalized(@"common.ok", @"OK")];
                VIMPresentAlert(alert, strongSelf.window, nil);
                return;
            }
            strongSelf.lastSelfTest = nil;
            [strongSelf refreshStatus];
            [strongSelf runSelfTest:nil];
        }];
    }];
}

- (void)chooseFramework:(id)sender {
    (void)sender;
    if (self.busy) return;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = YES;
    panel.treatsFilePackagesAsDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.allowedContentTypes = @[UTTypeFramework];
    panel.prompt = VIMLocalized(@"d3dmetal.setup.panel.choose", @"Choose");
    panel.message = VIMLocalized(@"d3dmetal.setup.panel.choose-framework-message", @"Choose an existing Apple D3DMetal.framework (version 4.0 beta 4 or newer with native ARM64 binaries).");

    __weak typeof(self) weakSelf = self;
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response != NSModalResponseOK || !panel.URL) return;
        [weakSelf validateAndPromptInstallForFrameworkURL:panel.URL sourceLabel:nil];
    }];
}

- (void)validateAndPromptInstallForFrameworkURL:(NSURL *)frameworkURL sourceLabel:(nullable NSString *)sourceLabel {
    VIMD3DMetalValidationResult *check = [VIMD3DMetalManager validateFrameworkAtPath:frameworkURL.path];
    if (!check.valid) {
        NSAlert *alert = [NSAlert new];
        alert.alertStyle = NSAlertStyleWarning;
        alert.messageText = VIMLocalized(@"d3dmetal.setup.alert.incompatible-title", @"Incompatible D3DMetal.framework");
        alert.informativeText = check.failureReason ?: VIMLocalized(@"d3dmetal.error.invalid-framework", @"The selected D3DMetal.framework is not compatible.");
        [alert addButtonWithTitle:VIMLocalized(@"common.ok", @"OK")];
        VIMPresentAlert(alert, self.window, nil);
        return;
    }

    if ([VIMD3DMetalManager isManagedFrameworkPath:check.frameworkPath]) {
        NSError *setErr = nil;
        if (![VIMD3DMetalManager setConfiguredFrameworkPath:check.frameworkPath error:&setErr]) {
            VIMPresentError(setErr, self.window);
            return;
        }
        self.lastSelfTest = nil;
        [self refreshStatus];
        [self runSelfTest:nil];
        return;
    }

    NSAlert *choice = [NSAlert new];
    choice.messageText = [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.alert.install-mode-title", @"Use D3DMetal %@ (ARM64)?"), check.displayVersion];
    NSString *fromLine = sourceLabel.length
        ? [NSString stringWithFormat:@"%@ (%@)", sourceLabel, check.frameworkPath.stringByAbbreviatingWithTildeInPath]
        : check.frameworkPath.stringByAbbreviatingWithTildeInPath;
    choice.informativeText = [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.alert.install-mode-detail", @"Validated %lu/5 native ARM64 binaries (macOS %@+).\n%@\n\nCopy into Virtual Aero Glass’s Application Support folder so it stays available even if the original location moves, or reference it in place."),
                              (unsigned long)check.arm64SliceCount,
                              check.requiredMinOSString ?: @"27.0",
                              fromLine];
    [choice addButtonWithTitle:VIMLocalized(@"d3dmetal.setup.alert.copy-recommended", @"Copy to Application Support")];
    [choice addButtonWithTitle:VIMLocalized(@"d3dmetal.setup.alert.use-in-place", @"Use in Place")];
    [choice addButtonWithTitle:VIMLocalized(@"common.cancel", @"Cancel")];

    __weak typeof(self) weakSelf = self;
    VIMPresentAlert(choice, self.window, ^(NSModalResponse resp) {
        if (resp != NSAlertFirstButtonReturn && resp != NSAlertSecondButtonReturn) return;
        BOOL shouldCopy = (resp == NSAlertFirstButtonReturn);
        [weakSelf setBusyState:YES message:shouldCopy
            ? VIMLocalized(@"d3dmetal.setup.busy.copying", @"Copying D3DMetal.framework into Application Support…")
            : VIMLocalized(@"d3dmetal.setup.busy.validating", @"Validating D3DMetal.framework…")];
        [VIMD3DMetalManager installFrameworkAtURL:[NSURL fileURLWithPath:check.frameworkPath isDirectory:YES]
                         copyToApplicationSupport:shouldCopy
                                       completion:^(VIMD3DMetalValidationResult *result, NSError *error) {
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            [strongSelf setBusyState:NO message:nil];
            if (error || !result.valid) {
                [strongSelf refreshStatus];
                VIMPresentError(error, strongSelf.window);
                return;
            }
            strongSelf.lastSelfTest = nil;
            [strongSelf refreshStatus];
            [strongSelf runSelfTest:nil];
        }];
    });
}

- (void)autoDetect:(id)sender {
    (void)sender;
    if (self.busy) return;
    NSArray<VIMD3DMetalDetectedCandidate *> *candidates = [VIMD3DMetalManager detectLocalInstallations];
    NSMutableArray<VIMD3DMetalDetectedCandidate *> *validCandidates = [NSMutableArray new];
    NSMutableArray<VIMD3DMetalDetectedCandidate *> *invalidCandidates = [NSMutableArray new];
    for (VIMD3DMetalDetectedCandidate *c in candidates) {
        if (c.validation.valid) [validCandidates addObject:c];
        else [invalidCandidates addObject:c];
    }

    NSMutableString *incompatibleSummary = [NSMutableString new];
    if (invalidCandidates.count) {
        [incompatibleSummary appendString:VIMLocalized(@"d3dmetal.setup.detect.incompatible-header", @"Incompatible local copies skipped:")];
        for (VIMD3DMetalDetectedCandidate *c in invalidCandidates) {
            [incompatibleSummary appendFormat:@"\n• %@: %@", c.sourceLabel, c.validation.failureReason ?: c.validation.displayVersion];
        }
    }

    if (!validCandidates.count) {
        NSAlert *alert = [NSAlert new];
        alert.alertStyle = NSAlertStyleInformational;
        alert.messageText = VIMLocalized(@"d3dmetal.setup.detect.none-title", @"No Compatible ARM64 D3DMetal 4.0 beta 4+ Found");
        if (incompatibleSummary.length) {
            alert.informativeText = [NSString stringWithFormat:@"%@\n\n%@",
                                     incompatibleSummary,
                                     VIMLocalized(@"d3dmetal.setup.detect.import-hint", @"Download Apple’s Evaluation environment for Windows games 4.0 beta 4 or newer DMG and click Import DMG…")];
        } else {
            alert.informativeText = VIMLocalized(@"d3dmetal.setup.detect.none-detail", @"No local D3DMetal.framework was found in standard paths. Download Apple’s Evaluation environment for Windows games 4.0 beta 4 or newer DMG and click Import DMG…");
        }
        [alert addButtonWithTitle:VIMLocalized(@"common.ok", @"OK")];
        [alert addButtonWithTitle:VIMLocalized(@"d3dmetal.setup.open-apple-downloads", @"Open Apple Developer Downloads…")];
        __weak typeof(self) weakSelf = self;
        VIMPresentAlert(alert, self.window, ^(NSModalResponse resp) {
            if (resp == NSAlertSecondButtonReturn) [weakSelf openAppleDeveloperDownloads:nil];
        });
        return;
    }

    NSAlert *alert = [NSAlert new];
    alert.messageText = validCandidates.count == 1
        ? [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.detect.found-one-title", @"Found Compatible D3DMetal %@"), validCandidates.firstObject.validation.displayVersion]
        : [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.detect.found-many-title", @"Found %lu Compatible D3DMetal Installations"), (unsigned long)validCandidates.count];

    NSMutableString *detail = [NSMutableString new];
    if (validCandidates.count == 1) {
        VIMD3DMetalDetectedCandidate *only = validCandidates.firstObject;
        [detail appendFormat:@"%@ — %@\n%@",
         only.sourceLabel,
         only.validation.displayVersion,
         only.frameworkPath.stringByAbbreviatingWithTildeInPath];
    } else {
        [detail appendString:VIMLocalized(@"d3dmetal.setup.detect.choose-below", @"Choose a compatible ARM64 D3DMetal 4.0 beta 4+ installation below:")];
    }
    if (incompatibleSummary.length) {
        [detail appendFormat:@"\n\n%@", incompatibleSummary];
    }
    alert.informativeText = detail;

    NSPopUpButton *picker = nil;
    if (validCandidates.count > 1) {
        picker = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 380, 26) pullsDown:NO];
        for (VIMD3DMetalDetectedCandidate *c in validCandidates) {
            [picker addItemWithTitle:[NSString stringWithFormat:@"%@ — D3DMetal %@", c.sourceLabel, c.validation.displayVersion]];
            picker.lastItem.representedObject = c;
        }
        alert.accessoryView = picker;
    }

    [alert addButtonWithTitle:VIMLocalized(@"d3dmetal.setup.detect.use-selected", @"Configure Selected…")];
    [alert addButtonWithTitle:VIMLocalized(@"common.cancel", @"Cancel")];

    __weak typeof(self) weakSelf = self;
    VIMPresentAlert(alert, self.window, ^(NSModalResponse resp) {
        if (resp != NSAlertFirstButtonReturn) return;
        VIMD3DMetalDetectedCandidate *chosen = picker ? picker.selectedItem.representedObject : validCandidates.firstObject;
        if (!chosen) return;
        [weakSelf validateAndPromptInstallForFrameworkURL:[NSURL fileURLWithPath:chosen.frameworkPath isDirectory:YES]
                                              sourceLabel:chosen.sourceLabel];
    });
}

- (void)runSelfTest:(id)sender {
    (void)sender;
    if (self.busy) return;
    NSString *path = [VIMD3DMetalManager configuredFrameworkPath];
    if (!path.length) return;
    [self setBusyState:YES message:VIMLocalized(@"d3dmetal.setup.busy.selftest", @"Running isolated ARM64 D3DMetal self-test…")];
    __weak typeof(self) weakSelf = self;
    [VIMD3DMetalManager runSelfTestForFrameworkAtPath:path completion:^(VIMD3DMetalSelfTestResult *result) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        strongSelf.lastSelfTest = result;
        [strongSelf setBusyState:NO message:result.passed
            ? [NSString stringWithFormat:VIMLocalized(@"d3dmetal.setup.footer.selftest-pass", @"Self-test passed on %@."), result.gpuName ?: @"Apple GPU"]
            : VIMLocalized(@"d3dmetal.setup.footer.selftest-fail", @"Self-test failed. See status checklist for details.")];
        [strongSelf refreshStatus];
    }];
}

- (void)removeConfiguration:(id)sender {
    (void)sender;
    if (self.busy) return;
    BOOL hasManaged = [NSFileManager.defaultManager fileExistsAtPath:[VIMD3DMetalManager managedFrameworkURL].path];
    NSAlert *confirm = [NSAlert new];
    confirm.alertStyle = NSAlertStyleWarning;
    confirm.messageText = VIMLocalized(@"d3dmetal.setup.remove-confirm-title", @"Remove D3DMetal Configuration?");
    confirm.informativeText = hasManaged
        ? VIMLocalized(@"d3dmetal.setup.remove-confirm-managed", @"This deletes Virtual Aero Glass’s user-imported copy of D3DMetal.framework from Application Support and resets the saved path. External installations such as CrossOver are never modified.")
        : VIMLocalized(@"d3dmetal.setup.remove-confirm-external", @"This clears the saved external D3DMetal.framework path from Virtual Aero Glass. The external framework on disk will not be deleted.");
    [confirm addButtonWithTitle:VIMLocalized(@"d3dmetal.setup.remove", @"Remove")];
    [confirm addButtonWithTitle:VIMLocalized(@"common.cancel", @"Cancel")];

    __weak typeof(self) weakSelf = self;
    VIMPresentAlert(confirm, self.window, ^(NSModalResponse resp) {
        if (resp != NSAlertFirstButtonReturn) return;
        NSError *error = nil;
        if (![VIMD3DMetalManager removeManagedCopyAndResetWithError:&error]) {
            VIMPresentError(error, weakSelf.window);
            return;
        }
        weakSelf.lastSelfTest = nil;
        [weakSelf refreshStatus];
    });
}

- (void)openAppleDeveloperDownloads:(id)sender {
    (void)sender;
    NSURL *url = [NSURL URLWithString:@"https://developer.apple.com/download/all/?q=Game%20Porting%20Toolkit"];
    if (url) [NSWorkspace.sharedWorkspace openURL:url];
}

- (void)closeWindow:(id)sender {
    (void)sender;
    [self.window close];
}

@end
