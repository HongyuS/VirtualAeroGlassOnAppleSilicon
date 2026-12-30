#import "VIMAboutWindowController.h"
#import "VIMLocalization.h"

#pragma mark - Custom Views & Panel

@interface VIMAboutPanel : NSPanel
@end

@implementation VIMAboutPanel

- (void)cancelOperation:(id)sender {
    [self performClose:sender];
}

@end

@interface VIMAboutFlippedView : NSView
@end

@implementation VIMAboutFlippedView

- (BOOL)isFlipped {
    return YES;
}

@end

@interface VIMAboutLinkButton : NSButton
@property (nonatomic, strong, nullable) NSURL *targetURL;
@property (nonatomic, copy) NSString *linkLabel;
@property (nonatomic, strong) NSFont *linkFont;
@property (nonatomic, assign) BOOL hovered;
@property (nonatomic, strong, nullable) NSTrackingArea *hoverTrackingArea;
@end

@implementation VIMAboutLinkButton

+ (instancetype)buttonWithLabel:(NSString *)label
                           font:(NSFont *)font
                            URL:(nullable NSURL *)url {
    VIMAboutLinkButton *button = [[self alloc] initWithFrame:NSZeroRect];
    button.linkLabel = label;
    button.linkFont = font;
    button.targetURL = url;
    button.bordered = NO;
    button.buttonType = NSButtonTypeMomentaryChange;
    button.alignment = NSTextAlignmentLeft;
    button.lineBreakMode = NSLineBreakByTruncatingTail;
    button.translatesAutoresizingMaskIntoConstraints = NO;
    button.enabled = (url != nil);
    button.toolTip = url.absoluteString;
    button.accessibilityLabel = label;
    [button setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    [button setContentCompressionResistancePriority:NSLayoutPriorityDefaultHigh forOrientation:NSLayoutConstraintOrientationHorizontal];
    [button updateAttributedTitle];
    return button;
}

- (void)updateAttributedTitle {
    NSColor *color = self.targetURL ? NSColor.linkColor : NSColor.labelColor;
    NSMutableParagraphStyle *para = [NSMutableParagraphStyle new];
    para.lineBreakMode = NSLineBreakByTruncatingTail;
    NSDictionary *attrs = @{
        NSFontAttributeName: self.linkFont ?: [NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: color,
        NSUnderlineStyleAttributeName: (self.hovered && self.targetURL) ? @(NSUnderlineStyleSingle) : @(NSUnderlineStyleNone),
        NSParagraphStyleAttributeName: para,
    };
    self.attributedTitle = [[NSAttributedString alloc] initWithString:self.linkLabel ?: @"" attributes:attrs];
}

- (void)resetCursorRects {
    [super resetCursorRects];
    if (self.targetURL) {
        [self addCursorRect:self.bounds cursor:NSCursor.pointingHandCursor];
    }
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (self.hoverTrackingArea) {
        [self removeTrackingArea:self.hoverTrackingArea];
    }
    if (self.targetURL) {
        self.hoverTrackingArea = [[NSTrackingArea alloc] initWithRect:NSZeroRect
                                                              options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
                                                                owner:self
                                                             userInfo:nil];
        [self addTrackingArea:self.hoverTrackingArea];
    }
}

- (void)mouseEntered:(NSEvent *)event {
    [super mouseEntered:event];
    self.hovered = YES;
    [self updateAttributedTitle];
}

- (void)mouseExited:(NSEvent *)event {
    [super mouseExited:event];
    self.hovered = NO;
    [self updateAttributedTitle];
}

- (void)viewDidChangeEffectiveAppearance {
    [super viewDidChangeEffectiveAppearance];
    [self updateAttributedTitle];
}

@end

#pragma mark - License Table Cell

@interface VIMAboutLicenseCellView : NSTableCellView
@property (nonatomic, strong) NSTextField *titleLabel;
@property (nonatomic, strong) NSTextField *subtitleLabel;
@end

@implementation VIMAboutLicenseCellView

- (instancetype)initWithFrame:(NSRect)frameRect {
    if ((self = [super initWithFrame:frameRect])) {
        self.titleLabel = [NSTextField labelWithString:@""];
        self.titleLabel.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        self.titleLabel.textColor = NSColor.labelColor;
        self.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        self.titleLabel.translatesAutoresizingMaskIntoConstraints = NO;

        self.subtitleLabel = [NSTextField labelWithString:@""];
        self.subtitleLabel.font = [NSFont systemFontOfSize:10.5];
        self.subtitleLabel.textColor = NSColor.secondaryLabelColor;
        self.subtitleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        self.subtitleLabel.translatesAutoresizingMaskIntoConstraints = NO;

        NSStackView *stack = [NSStackView stackViewWithViews:@[self.titleLabel, self.subtitleLabel]];
        stack.orientation = NSUserInterfaceLayoutOrientationVertical;
        stack.alignment = NSLayoutAttributeLeading;
        stack.spacing = 1;
        stack.translatesAutoresizingMaskIntoConstraints = NO;

        [self addSubview:stack];
        [NSLayoutConstraint activateConstraints:@[
            [stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:8],
            [stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-8],
            [stack.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
        ]];
    }
    return self;
}

@end

#pragma mark - VIMAboutWindowController

static VIMAboutWindowController *gSharedAboutController = nil;

@interface VIMAboutWindowController () <NSWindowDelegate, NSTableViewDataSource, NSTableViewDelegate>

@property (nonatomic, strong) NSSegmentedControl *tabControl;
@property (nonatomic, strong) NSView *tabContainer;
@property (nonatomic, strong) NSArray<NSView *> *tabViews;
@property (nonatomic, assign) NSInteger selectedTabIndex;

@property (nonatomic, strong) NSTableView *licenseTableView;
@property (nonatomic, strong) NSTextField *licenseHeaderTitle;
@property (nonatomic, strong) NSTextField *licenseHeaderFile;
@property (nonatomic, strong) NSButton *revealLicensesButton;
@property (nonatomic, strong) NSTextView *licenseTextView;

@property (nonatomic, strong, nullable) NSURL *licensesDirectoryURL;
@property (nonatomic, copy) NSArray<NSDictionary<NSString *, NSString *> *> *licenseDocuments;
@property (nonatomic, assign) NSInteger selectedLicenseIndex;
@property (nonatomic, assign) BOOL hasPositionedOnce;

@end

@implementation VIMAboutWindowController

+ (instancetype)sharedController {
    if (!gSharedAboutController) {
        gSharedAboutController = [[self alloc] init];
    }
    return gSharedAboutController;
}

+ (void)showAbout {
    VIMAboutWindowController *controller = [self sharedController];
    NSPanel *panel = controller.aboutPanel;
    if (!controller.hasPositionedOnce) {
        [panel center];
        controller.hasPositionedOnce = YES;
    }
    if (panel.miniaturized) {
        [panel deminiaturize:nil];
    }
    [controller showWindow:nil];
    [panel makeKeyAndOrderFront:nil];
}

- (instancetype)init {
    VIMAboutPanel *panel = [[VIMAboutPanel alloc] initWithContentRect:NSMakeRect(0, 0, 620, 520)
                                                            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                                                              backing:NSBackingStoreBuffered
                                                                defer:NO];
    if ((self = [super initWithWindow:panel])) {
        panel.delegate = self;
        panel.windowController = self;
        panel.releasedWhenClosed = NO;
        panel.hidesOnDeactivate = NO;
        panel.floatingPanel = NO;
        panel.becomesKeyOnlyIfNeeded = NO;
        panel.minSize = NSMakeSize(540, 440);
        panel.title = VIMLocalized(@"about.window-title", @"About Virtual Aero Glass");
        panel.titleVisibility = NSWindowTitleHidden;
        panel.titlebarAppearsTransparent = YES;
        panel.tabbingMode = NSWindowTabbingModeDisallowed;
        panel.collectionBehavior = NSWindowCollectionBehaviorFullScreenNone;

        _selectedTabIndex = VIMAboutTabOverview;
        _selectedLicenseIndex = NSNotFound;
        _licenseDocuments = @[];

        [self buildUI];
        [self reloadLicensesFromDirectory:nil];
        [self selectTabIndex:VIMAboutTabOverview];
    }
    return self;
}

- (NSPanel *)aboutPanel {
    return (NSPanel *)self.window;
}

#pragma mark - UI Construction

- (NSBox *)makeCardBox {
    NSBox *box = [NSBox new];
    box.boxType = NSBoxCustom;
    box.cornerRadius = 10;
    box.borderWidth = 0.75;
    box.borderColor = NSColor.separatorColor;
    box.fillColor = NSColor.controlBackgroundColor;
    box.contentViewMargins = NSMakeSize(14, 12);
    box.translatesAutoresizingMaskIntoConstraints = NO;
    return box;
}

- (NSTextField *)makeSectionHeading:(NSString *)title {
    NSTextField *label = [NSTextField labelWithString:title];
    label.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    label.textColor = NSColor.secondaryLabelColor;
    label.translatesAutoresizingMaskIntoConstraints = NO;
    return label;
}

- (NSString *)formattedVersionString {
    NSDictionary *info = NSBundle.mainBundle.infoDictionary;
    NSString *shortVersion = info[@"CFBundleShortVersionString"];
    NSString *buildVersion = info[@"CFBundleVersion"];
    if (shortVersion.length && buildVersion.length) {
        return [NSString stringWithFormat:VIMLocalized(@"about.version-build", @"Version %@ (Build %@)"), shortVersion, buildVersion];
    }
    if (shortVersion.length) {
        return [NSString stringWithFormat:VIMLocalized(@"about.version-only", @"Version %@"), shortVersion];
    }
    return VIMLocalized(@"about.version-development", @"Development Build");
}

- (void)buildUI {
    NSView *content = self.window.contentView;
    content.translatesAutoresizingMaskIntoConstraints = YES;

    // Header: App icon + Title / Version / Tagline
    NSImage *appIcon = NSApp.applicationIconImage;
    if (!appIcon) {
        appIcon = [NSImage imageWithSystemSymbolName:@"desktopcomputer" accessibilityDescription:nil];
    }
    NSImageView *iconView = [NSImageView new];
    iconView.image = appIcon;
    iconView.imageScaling = NSImageScaleProportionallyUpOrDown;
    iconView.translatesAutoresizingMaskIntoConstraints = NO;
    [iconView.widthAnchor constraintEqualToConstant:60].active = YES;
    [iconView.heightAnchor constraintEqualToConstant:60].active = YES;

    NSTextField *nameLabel = [NSTextField labelWithString:@"Virtual Aero Glass"];
    nameLabel.font = [NSFont systemFontOfSize:20 weight:NSFontWeightBold];
    nameLabel.textColor = NSColor.labelColor;
    nameLabel.translatesAutoresizingMaskIntoConstraints = NO;

    NSTextField *versionLabel = [NSTextField labelWithString:[self formattedVersionString]];
    versionLabel.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    versionLabel.textColor = NSColor.secondaryLabelColor;
    versionLabel.translatesAutoresizingMaskIntoConstraints = NO;

    NSTextField *taglineLabel = [NSTextField wrappingLabelWithString:VIMLocalized(@"about.tagline", @"Hardware-accelerated x86/x64 Windows virtual machines on Apple silicon.")];
    taglineLabel.font = [NSFont systemFontOfSize:12];
    taglineLabel.textColor = NSColor.secondaryLabelColor;
    taglineLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [taglineLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *headerText = [NSStackView stackViewWithViews:@[nameLabel, versionLabel, taglineLabel]];
    headerText.orientation = NSUserInterfaceLayoutOrientationVertical;
    headerText.alignment = NSLayoutAttributeLeading;
    headerText.spacing = 2;
    headerText.translatesAutoresizingMaskIntoConstraints = NO;

    NSStackView *headerRow = [NSStackView stackViewWithViews:@[iconView, headerText]];
    headerRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    headerRow.alignment = NSLayoutAttributeCenterY;
    headerRow.spacing = 14;
    headerRow.translatesAutoresizingMaskIntoConstraints = NO;

    // 3-tab segmented control
    NSArray<NSString *> *tabLabels = @[
        VIMLocalized(@"about.tab.overview", @"Overview"),
        VIMLocalized(@"about.tab.contributors", @"Contributors"),
        VIMLocalized(@"about.tab.licenses", @"Licenses"),
    ];
    self.tabControl = [NSSegmentedControl segmentedControlWithLabels:tabLabels
                                                        trackingMode:NSSegmentSwitchTrackingSelectOne
                                                              target:self
                                                              action:@selector(tabSegmentChanged:)];
    self.tabControl.segmentDistribution = NSSegmentDistributionFillEqually;
    self.tabControl.translatesAutoresizingMaskIntoConstraints = NO;
    self.tabControl.identifier = @"VIMAboutTabControl";

    NSBox *divider = [NSBox new];
    divider.boxType = NSBoxSeparator;
    divider.translatesAutoresizingMaskIntoConstraints = NO;

    self.tabContainer = [NSView new];
    self.tabContainer.translatesAutoresizingMaskIntoConstraints = NO;

    [content addSubview:headerRow];
    [content addSubview:self.tabControl];
    [content addSubview:divider];
    [content addSubview:self.tabContainer];

    NSView *overviewTab = [self buildOverviewTab];
    NSView *contributorsTab = [self buildContributorsTab];
    NSView *licensesTab = [self buildLicensesTab];
    self.tabViews = @[overviewTab, contributorsTab, licensesTab];

    for (NSView *tab in self.tabViews) {
        tab.translatesAutoresizingMaskIntoConstraints = NO;
        [self.tabContainer addSubview:tab];
        [NSLayoutConstraint activateConstraints:@[
            [tab.leadingAnchor constraintEqualToAnchor:self.tabContainer.leadingAnchor],
            [tab.trailingAnchor constraintEqualToAnchor:self.tabContainer.trailingAnchor],
            [tab.topAnchor constraintEqualToAnchor:self.tabContainer.topAnchor],
            [tab.bottomAnchor constraintEqualToAnchor:self.tabContainer.bottomAnchor],
        ]];
    }

    [NSLayoutConstraint activateConstraints:@[
        [headerRow.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:20],
        [headerRow.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-20],
        [headerRow.topAnchor constraintEqualToAnchor:content.topAnchor constant:8],

        [self.tabControl.topAnchor constraintEqualToAnchor:headerRow.bottomAnchor constant:14],
        [self.tabControl.centerXAnchor constraintEqualToAnchor:content.centerXAnchor],
        [self.tabControl.widthAnchor constraintGreaterThanOrEqualToConstant:340],
        [self.tabControl.leadingAnchor constraintGreaterThanOrEqualToAnchor:content.leadingAnchor constant:20],
        [self.tabControl.trailingAnchor constraintLessThanOrEqualToAnchor:content.trailingAnchor constant:-20],

        [divider.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [divider.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [divider.topAnchor constraintEqualToAnchor:self.tabControl.bottomAnchor constant:12],

        [self.tabContainer.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [self.tabContainer.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [self.tabContainer.topAnchor constraintEqualToAnchor:divider.bottomAnchor],
        [self.tabContainer.bottomAnchor constraintEqualToAnchor:content.bottomAnchor],
    ]];
}

#pragma mark - Scroll Container Helper

- (NSScrollView *)makeVerticalScrollViewWithContent:(NSView *)innerView padding:(NSEdgeInsets)insets identifier:(NSString *)identifier {
    NSScrollView *scrollView = [NSScrollView new];
    scrollView.drawsBackground = NO;
    scrollView.borderType = NSNoBorder;
    scrollView.hasVerticalScroller = YES;
    scrollView.hasHorizontalScroller = NO;
    scrollView.autohidesScrollers = YES;
    scrollView.translatesAutoresizingMaskIntoConstraints = NO;
    scrollView.identifier = identifier;

    VIMAboutFlippedView *documentView = [VIMAboutFlippedView new];
    documentView.translatesAutoresizingMaskIntoConstraints = NO;
    [documentView addSubview:innerView];
    innerView.translatesAutoresizingMaskIntoConstraints = NO;

    scrollView.documentView = documentView;
    [NSLayoutConstraint activateConstraints:@[
        [documentView.leadingAnchor constraintEqualToAnchor:scrollView.contentView.leadingAnchor],
        [documentView.trailingAnchor constraintEqualToAnchor:scrollView.contentView.trailingAnchor],
        [documentView.topAnchor constraintEqualToAnchor:scrollView.contentView.topAnchor],
        [documentView.widthAnchor constraintEqualToAnchor:scrollView.contentView.widthAnchor],

        [innerView.leadingAnchor constraintEqualToAnchor:documentView.leadingAnchor constant:insets.left],
        [innerView.trailingAnchor constraintEqualToAnchor:documentView.trailingAnchor constant:-insets.right],
        [innerView.topAnchor constraintEqualToAnchor:documentView.topAnchor constant:insets.top],
        [innerView.bottomAnchor constraintEqualToAnchor:documentView.bottomAnchor constant:-insets.bottom],
    ]];
    return scrollView;
}

- (NSTextField *)makeLinkLabelWithString:(NSString *)text
                                    font:(NSFont *)font
                                   color:(NSColor *)color
                                   links:(NSDictionary<NSString *, NSString *> *)links {
    NSMutableParagraphStyle *para = [NSMutableParagraphStyle new];
    para.lineSpacing = 2.5;
    NSMutableAttributedString *attr = [[NSMutableAttributedString alloc] initWithString:text
                                                                             attributes:@{
                                                                                 NSFontAttributeName: font,
                                                                                 NSForegroundColorAttributeName: color,
                                                                                 NSParagraphStyleAttributeName: para,
                                                                             }];
    for (NSString *token in links) {
        NSRange range = [text rangeOfString:token];
        NSURL *url = [NSURL URLWithString:links[token]];
        if (range.location != NSNotFound && url) {
            [attr addAttributes:@{
                NSLinkAttributeName: url,
                NSForegroundColorAttributeName: NSColor.linkColor,
                NSUnderlineStyleAttributeName: @(NSUnderlineStyleNone),
            } range:range];
        }
    }
    NSTextField *label = [NSTextField wrappingLabelWithString:@""];
    label.editable = NO;
    label.selectable = YES;
    label.allowsEditingTextAttributes = YES;
    label.drawsBackground = NO;
    label.bordered = NO;
    label.attributedStringValue = attr;
    label.translatesAutoresizingMaskIntoConstraints = NO;
    [label setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    return label;
}

#pragma mark - Tab 0: Overview

- (NSView *)buildOverviewTab {
    NSView *root = [NSView new];

    // Card 1: Project Attribution & Highlights
    NSBox *projectCard = [self makeCardBox];

    NSString *authorLine = VIMLocalized(@"about.overview.author-line",
                                        @"Created by HongyuS. Based on VirtualIntelMacOnAppleSilicon by nfzerox and Hybrid Hypervisor by Sam Henri Gold.");
    NSTextField *authorText = [self makeLinkLabelWithString:authorLine
                                                       font:[NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium]
                                                      color:NSColor.labelColor
                                                      links:@{
                                                          @"HongyuS": @"https://github.com/HongyuS",
                                                          @"VirtualIntelMacOnAppleSilicon": @"https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon",
                                                          @"nfzerox": @"https://github.com/nfzerox",
                                                          @"Sam Henri Gold": @"https://github.com/samhenrigold",
                                                      }];

    NSTextField *highlightsLabel = [NSTextField wrappingLabelWithString:VIMLocalized(@"about.overview.highlights",
        @"Supports Windows XP through Windows 11 with Hybrid Hypervisor, DirectX 8–12 (built-in DXMT and optional Apple D3DMetal), Vulkan 1.4 (KosmicKrisp), tiered OpenGL, VirtIO-FS shared folders, virtual TPM 2.0, and USB passthrough.")];
    highlightsLabel.font = [NSFont systemFontOfSize:12];
    highlightsLabel.textColor = NSColor.secondaryLabelColor;
    highlightsLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [highlightsLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *projectStack = [NSStackView stackViewWithViews:@[authorText, highlightsLabel]];
    projectStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    projectStack.alignment = NSLayoutAttributeLeading;
    projectStack.spacing = 8;
    projectStack.translatesAutoresizingMaskIntoConstraints = NO;
    [projectCard.contentView addSubview:projectStack];
    [NSLayoutConstraint activateConstraints:@[
        [projectStack.leadingAnchor constraintEqualToAnchor:projectCard.contentView.leadingAnchor],
        [projectStack.trailingAnchor constraintEqualToAnchor:projectCard.contentView.trailingAnchor],
        [projectStack.topAnchor constraintEqualToAnchor:projectCard.contentView.topAnchor],
        [projectStack.bottomAnchor constraintEqualToAnchor:projectCard.contentView.bottomAnchor],
        [authorText.widthAnchor constraintEqualToAnchor:projectStack.widthAnchor],
        [highlightsLabel.widthAnchor constraintEqualToAnchor:projectStack.widthAnchor],
    ]];

    // Card 2: License, Required WinFsp Notice & Non-Endorsement
    NSBox *noticeCard = [self makeCardBox];

    NSTextField *licenseSummary = [NSTextField wrappingLabelWithString:VIMLocalized(@"about.overview.license-summary",
        @"Licensed under the MIT License. Bundled open-source components and redistributed signed Windows drivers are subject to their respective licenses.")];
    licenseSummary.font = [NSFont systemFontOfSize:12];
    licenseSummary.textColor = NSColor.labelColor;
    licenseSummary.translatesAutoresizingMaskIntoConstraints = NO;
    [licenseSummary setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSString *winfspNotice = @"WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos";
    NSTextField *winfspView = [self makeLinkLabelWithString:winfspNotice
                                                       font:[NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium]
                                                      color:NSColor.secondaryLabelColor
                                                      links:@{winfspNotice: @"https://github.com/winfsp/winfsp"}];

    NSTextField *disclaimerLabel = [NSTextField wrappingLabelWithString:VIMLocalized(@"about.overview.disclaimer",
        @"Independent open-source project. Not affiliated with or endorsed by Apple Inc., Microsoft Corporation, Red Hat, Inc., Turing Software, LLC, or UTM.")];
    disclaimerLabel.font = [NSFont systemFontOfSize:11.5];
    disclaimerLabel.textColor = NSColor.secondaryLabelColor;
    disclaimerLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [disclaimerLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *noticeStack = [NSStackView stackViewWithViews:@[licenseSummary, winfspView, disclaimerLabel]];
    noticeStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    noticeStack.alignment = NSLayoutAttributeLeading;
    noticeStack.spacing = 7;
    noticeStack.translatesAutoresizingMaskIntoConstraints = NO;
    [noticeCard.contentView addSubview:noticeStack];
    [NSLayoutConstraint activateConstraints:@[
        [noticeStack.leadingAnchor constraintEqualToAnchor:noticeCard.contentView.leadingAnchor],
        [noticeStack.trailingAnchor constraintEqualToAnchor:noticeCard.contentView.trailingAnchor],
        [noticeStack.topAnchor constraintEqualToAnchor:noticeCard.contentView.topAnchor],
        [noticeStack.bottomAnchor constraintEqualToAnchor:noticeCard.contentView.bottomAnchor],
        [licenseSummary.widthAnchor constraintEqualToAnchor:noticeStack.widthAnchor],
        [winfspView.widthAnchor constraintEqualToAnchor:noticeStack.widthAnchor],
        [disclaimerLabel.widthAnchor constraintEqualToAnchor:noticeStack.widthAnchor],
    ]];

    NSStackView *cardsStack = [NSStackView stackViewWithViews:@[projectCard, noticeCard]];
    cardsStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    cardsStack.alignment = NSLayoutAttributeLeading;
    cardsStack.spacing = 12;
    cardsStack.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[
        [projectCard.widthAnchor constraintEqualToAnchor:cardsStack.widthAnchor],
        [noticeCard.widthAnchor constraintEqualToAnchor:cardsStack.widthAnchor],
    ]];

    NSScrollView *scrollView = [self makeVerticalScrollViewWithContent:cardsStack
                                                               padding:NSEdgeInsetsMake(16, 20, 12, 20)
                                                            identifier:@"VIMAboutOverviewScroll"];

    // Action bar pinned cleanly at bottom of Overview tab
    NSBox *actionDivider = [NSBox new];
    actionDivider.boxType = NSBoxSeparator;
    actionDivider.translatesAutoresizingMaskIntoConstraints = NO;

    NSButton *githubButton = [self makeActionButtonWithTitle:VIMLocalized(@"about.action.github", @"GitHub")
                                                      symbol:@"link"
                                                      action:@selector(openGitHub:)];
    NSButton *issueButton = [self makeActionButtonWithTitle:VIMLocalized(@"about.action.report-issue", @"Report Issue")
                                                     symbol:@"exclamationmark.bubble"
                                                     action:@selector(openIssues:)];
    NSButton *releasesButton = [self makeActionButtonWithTitle:VIMLocalized(@"about.action.releases", @"Releases")
                                                        symbol:@"arrow.down.circle"
                                                        action:@selector(openReleases:)];

    NSStackView *buttonRow = [NSStackView stackViewWithViews:@[githubButton, issueButton, releasesButton]];
    buttonRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    buttonRow.spacing = 10;
    buttonRow.translatesAutoresizingMaskIntoConstraints = NO;

    [root addSubview:scrollView];
    [root addSubview:actionDivider];
    [root addSubview:buttonRow];

    [NSLayoutConstraint activateConstraints:@[
        [scrollView.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [scrollView.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [scrollView.topAnchor constraintEqualToAnchor:root.topAnchor],
        [scrollView.bottomAnchor constraintEqualToAnchor:actionDivider.topAnchor],

        [actionDivider.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [actionDivider.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [actionDivider.bottomAnchor constraintEqualToAnchor:buttonRow.topAnchor constant:-12],

        [buttonRow.centerXAnchor constraintEqualToAnchor:root.centerXAnchor],
        [buttonRow.leadingAnchor constraintGreaterThanOrEqualToAnchor:root.leadingAnchor constant:20],
        [buttonRow.trailingAnchor constraintLessThanOrEqualToAnchor:root.trailingAnchor constant:-20],
        [buttonRow.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-14],
    ]];

    return root;
}

- (NSButton *)makeActionButtonWithTitle:(NSString *)title symbol:(NSString *)symbolName action:(SEL)action {
    NSButton *button = [NSButton buttonWithTitle:title target:self action:action];
    NSImage *image = [NSImage imageWithSystemSymbolName:symbolName accessibilityDescription:nil];
    if (image) {
        button.image = image;
        button.imagePosition = NSImageLeading;
    }
    button.bezelStyle = NSBezelStylePush;
    button.translatesAutoresizingMaskIntoConstraints = NO;
    return button;
}

#pragma mark - Tab 1: Contributors

- (NSView *)makeFeaturedContributorRowWithName:(NSString *)name
                                        handle:(NSString *)handle
                                          role:(NSString *)role
                                           url:(NSString *)urlString {
    NSURL *url = urlString.length ? [NSURL URLWithString:urlString] : nil;
    VIMAboutLinkButton *nameButton = [VIMAboutLinkButton buttonWithLabel:name
                                                                    font:[NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold]
                                                                     URL:url];
    nameButton.target = self;
    nameButton.action = @selector(openLinkButton:);

    NSMutableArray<NSView *> *topViews = [NSMutableArray arrayWithObject:nameButton];
    if (handle.length && [handle caseInsensitiveCompare:name] != NSOrderedSame) {
        NSTextField *handleLabel = [NSTextField labelWithString:[@"@" stringByAppendingString:handle]];
        handleLabel.font = [NSFont systemFontOfSize:11.5];
        handleLabel.textColor = NSColor.secondaryLabelColor;
        handleLabel.translatesAutoresizingMaskIntoConstraints = NO;
        [handleLabel setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
        [topViews addObject:handleLabel];
    }

    NSStackView *topRow = [NSStackView stackViewWithViews:topViews];
    topRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    topRow.alignment = NSLayoutAttributeFirstBaseline;
    topRow.spacing = 6;
    topRow.translatesAutoresizingMaskIntoConstraints = NO;

    NSTextField *roleLabel = [NSTextField wrappingLabelWithString:role];
    roleLabel.font = [NSFont systemFontOfSize:11.5];
    roleLabel.textColor = NSColor.secondaryLabelColor;
    roleLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [roleLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *row = [NSStackView stackViewWithViews:@[topRow, roleLabel]];
    row.orientation = NSUserInterfaceLayoutOrientationVertical;
    row.alignment = NSLayoutAttributeLeading;
    row.spacing = 2;
    row.translatesAutoresizingMaskIntoConstraints = NO;
    [roleLabel.widthAnchor constraintEqualToAnchor:row.widthAnchor].active = YES;
    return row;
}

- (NSView *)makeCompactContributorRowWithName:(NSString *)name
                                       handle:(NSString *)handle
                                          url:(NSString *)urlString {
    NSURL *url = urlString.length ? [NSURL URLWithString:urlString] : nil;
    VIMAboutLinkButton *nameButton = [VIMAboutLinkButton buttonWithLabel:name
                                                                    font:[NSFont systemFontOfSize:12 weight:NSFontWeightMedium]
                                                                     URL:url];
    nameButton.target = self;
    nameButton.action = @selector(openLinkButton:);

    NSMutableArray<NSView *> *views = [NSMutableArray arrayWithObject:nameButton];
    if (handle.length && [handle caseInsensitiveCompare:name] != NSOrderedSame) {
        NSTextField *handleLabel = [NSTextField labelWithString:[@"@" stringByAppendingString:handle]];
        handleLabel.font = [NSFont systemFontOfSize:11];
        handleLabel.textColor = NSColor.secondaryLabelColor;
        handleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        handleLabel.translatesAutoresizingMaskIntoConstraints = NO;
        [handleLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
        [views addObject:handleLabel];
    }

    NSStackView *row = [NSStackView stackViewWithViews:views];
    row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    row.alignment = NSLayoutAttributeFirstBaseline;
    row.spacing = 5;
    row.translatesAutoresizingMaskIntoConstraints = NO;
    return row;
}

- (NSView *)makeProjectRowWithName:(NSString *)name
                            detail:(NSString *)detail
                               url:(NSString *)urlString {
    NSURL *url = urlString.length ? [NSURL URLWithString:urlString] : nil;
    VIMAboutLinkButton *nameButton = [VIMAboutLinkButton buttonWithLabel:name
                                                                    font:[NSFont systemFontOfSize:12 weight:NSFontWeightSemibold]
                                                                     URL:url];
    nameButton.target = self;
    nameButton.action = @selector(openLinkButton:);

    NSTextField *detailLabel = [NSTextField wrappingLabelWithString:detail];
    detailLabel.font = [NSFont systemFontOfSize:11.5];
    detailLabel.textColor = NSColor.secondaryLabelColor;
    detailLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [detailLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *row = [NSStackView stackViewWithViews:@[nameButton, detailLabel]];
    row.orientation = NSUserInterfaceLayoutOrientationVertical;
    row.alignment = NSLayoutAttributeLeading;
    row.spacing = 1;
    row.translatesAutoresizingMaskIntoConstraints = NO;
    [detailLabel.widthAnchor constraintEqualToAnchor:row.widthAnchor].active = YES;
    return row;
}

- (NSView *)buildContributorsTab {
    NSMutableArray<NSView *> *sections = [NSMutableArray array];

    // Section 1: Virtual Aero Glass Contributors
    [sections addObject:[self makeSectionHeading:VIMLocalized(@"about.contributors.section.project", @"Virtual Aero Glass")]];
    NSArray<NSDictionary<NSString *, NSString *> *> *projectContributors = @[
        @{
            @"name": @"Hongyu Shi",
            @"handle": @"HongyuS",
            @"url": @"https://github.com/HongyuS",
            @"role": VIMLocalized(@"about.contributors.role.hongyu", @"Creator & Lead Maintainer"),
        },
        @{
            @"name": @"AotianNeo",
            @"handle": @"AotianNeo",
            @"url": @"https://github.com/AotianNeo",
            @"role": VIMLocalized(@"about.contributors.role.aotianneo", @"Hypervisor, USB passthrough, display, and power optimization"),
        },
        @{
            @"name": @"Spencer Maqa",
            @"handle": @"maqa588",
            @"url": @"https://github.com/maqa588",
            @"role": VIMLocalized(@"about.contributors.role.spencer", @"VM process accounting, resource sampling, and HVDBT regression tests"),
        },
    ];
    NSBox *projectCard = [self makeCardBox];
    NSMutableArray<NSView *> *projectRows = [NSMutableArray array];
    for (NSDictionary<NSString *, NSString *> *entry in projectContributors) {
        [projectRows addObject:[self makeFeaturedContributorRowWithName:entry[@"name"]
                                                                 handle:entry[@"handle"]
                                                                   role:entry[@"role"]
                                                                    url:entry[@"url"]]];
    }
    NSStackView *projectStack = [NSStackView stackViewWithViews:projectRows];
    projectStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    projectStack.alignment = NSLayoutAttributeLeading;
    projectStack.spacing = 10;
    projectStack.translatesAutoresizingMaskIntoConstraints = NO;
    [projectCard.contentView addSubview:projectStack];
    [NSLayoutConstraint activateConstraints:@[
        [projectStack.leadingAnchor constraintEqualToAnchor:projectCard.contentView.leadingAnchor],
        [projectStack.trailingAnchor constraintEqualToAnchor:projectCard.contentView.trailingAnchor],
        [projectStack.topAnchor constraintEqualToAnchor:projectCard.contentView.topAnchor],
        [projectStack.bottomAnchor constraintEqualToAnchor:projectCard.contentView.bottomAnchor],
    ]];
    for (NSView *row in projectRows) {
        [row.widthAnchor constraintEqualToAnchor:projectStack.widthAnchor].active = YES;
    }
    [sections addObject:projectCard];

    // Section 2: Upstream & Foundations (2-column scalable grid)
    [sections addObject:[self makeSectionHeading:VIMLocalized(@"about.contributors.section.upstream", @"Upstream & Foundations")]];
    NSArray<NSDictionary<NSString *, NSString *> *> *upstreamContributors = @[
        @{@"name": @"nfzerox", @"handle": @"nfzerox", @"url": @"https://github.com/nfzerox"},
        @{@"name": @"Sam Henri Gold", @"handle": @"samhenrigold", @"url": @"https://github.com/samhenrigold"},
        @{@"name": @"Daniel", @"handle": @"yang05051", @"url": @"https://github.com/yang05051"},
        @{@"name": @"Dan Chapman", @"handle": @"dantchapman", @"url": @"https://github.com/dantchapman"},
        @{@"name": @"Ry", @"handle": @"Ry6000", @"url": @"https://github.com/Ry6000"},
        @{@"name": @"timi2506", @"handle": @"timi2506", @"url": @"https://github.com/timi2506"},
        @{@"name": @"netsflex", @"handle": @"netsflex", @"url": @"https://github.com/netsflex"},
        @{@"name": @"Damon Lu", @"handle": @"WhatDamon", @"url": @"https://github.com/WhatDamon"},
        @{@"name": @"nyg", @"handle": @"nyg", @"url": @"https://github.com/nyg"},
        @{@"name": @"UrkiMimi", @"handle": @"UrkiMimi", @"url": @"https://github.com/UrkiMimi"},
        @{@"name": @"Brad Laue", @"handle": @"brad-x", @"url": @"https://github.com/brad-x"},
        @{@"name": @"Ely Wright", @"handle": @"KiwiOnGit", @"url": @"https://github.com/KiwiOnGit"},
        @{@"name": @"Nihaal Sharma", @"handle": @"neon443", @"url": @"https://github.com/neon443"},
        @{@"name": @"Zach Bennoui", @"handle": @"ZachB100", @"url": @"https://github.com/ZachB100"},
        @{@"name": @"いえなが", @"handle": @"ienaga045", @"url": @"https://github.com/ienaga045"},
    ];

    NSBox *upstreamCard = [self makeCardBox];
    NSTextField *upstreamIntro = [NSTextField wrappingLabelWithString:VIMLocalized(@"about.contributors.upstream-note",
        @"Contributors to VirtualIntelMacOnAppleSilicon, Hybrid Hypervisor, Virtualx86onAppleSilicon, and upstream forks integrated into this repository:")];
    upstreamIntro.font = [NSFont systemFontOfSize:11.5];
    upstreamIntro.textColor = NSColor.secondaryLabelColor;
    upstreamIntro.translatesAutoresizingMaskIntoConstraints = NO;
    [upstreamIntro setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSUInteger rowCount = (upstreamContributors.count + 1) / 2;
    NSMutableArray<NSArray<NSView *> *> *gridRows = [NSMutableArray arrayWithCapacity:rowCount];
    for (NSUInteger r = 0; r < rowCount; r++) {
        NSDictionary<NSString *, NSString *> *leftEntry = upstreamContributors[r];
        NSView *leftCell = [self makeCompactContributorRowWithName:leftEntry[@"name"]
                                                            handle:leftEntry[@"handle"]
                                                               url:leftEntry[@"url"]];
        NSUInteger rightIdx = r + rowCount;
        NSView *rightCell = nil;
        if (rightIdx < upstreamContributors.count) {
            NSDictionary<NSString *, NSString *> *rightEntry = upstreamContributors[rightIdx];
            rightCell = [self makeCompactContributorRowWithName:rightEntry[@"name"]
                                                         handle:rightEntry[@"handle"]
                                                            url:rightEntry[@"url"]];
        } else {
            rightCell = NSGridCell.emptyContentView;
        }
        [gridRows addObject:@[leftCell, rightCell]];
    }

    NSGridView *columns = [NSGridView gridViewWithViews:gridRows];
    columns.rowSpacing = 6;
    columns.columnSpacing = 16;
    columns.xPlacement = NSGridCellPlacementLeading;
    columns.yPlacement = NSGridCellPlacementCenter;
    columns.translatesAutoresizingMaskIntoConstraints = NO;
    [columns columnAtIndex:0].xPlacement = NSGridCellPlacementLeading;
    [columns columnAtIndex:1].xPlacement = NSGridCellPlacementLeading;
    [columns columnAtIndex:0].width = 250;

    NSStackView *upstreamStack = [NSStackView stackViewWithViews:@[upstreamIntro, columns]];
    upstreamStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    upstreamStack.alignment = NSLayoutAttributeLeading;
    upstreamStack.spacing = 10;
    upstreamStack.translatesAutoresizingMaskIntoConstraints = NO;

    [upstreamCard.contentView addSubview:upstreamStack];
    [NSLayoutConstraint activateConstraints:@[
        [upstreamStack.leadingAnchor constraintEqualToAnchor:upstreamCard.contentView.leadingAnchor],
        [upstreamStack.trailingAnchor constraintEqualToAnchor:upstreamCard.contentView.trailingAnchor],
        [upstreamStack.topAnchor constraintEqualToAnchor:upstreamCard.contentView.topAnchor],
        [upstreamStack.bottomAnchor constraintEqualToAnchor:upstreamCard.contentView.bottomAnchor],
        [upstreamIntro.widthAnchor constraintEqualToAnchor:upstreamStack.widthAnchor],
        [columns.widthAnchor constraintEqualToAnchor:upstreamStack.widthAnchor],
    ]];
    [sections addObject:upstreamCard];

    // Section 3: Open-Source Projects & Signed Driver Publishers
    [sections addObject:[self makeSectionHeading:VIMLocalized(@"about.contributors.section.projects", @"Open-Source Projects & Signed Driver Publishers")]];
    NSArray<NSDictionary<NSString *, NSString *> *> *projects = @[
        @{
            @"name": @"DXMT (3Shain / utmapp / HongyuS)",
            @"detail": VIMLocalized(@"about.projects.dxmt", @"Direct3D 10/11 on Metal (LGPL-2.1-or-later)"),
            @"url": @"https://github.com/HongyuS/dxmt",
        },
        @{
            @"name": @"KosmicKrisp & Mesa (LunarG / utmapp)",
            @"detail": VIMLocalized(@"about.projects.mesa", @"Vulkan 1.4 on Metal and Windows WDDM/OpenGL user-mode drivers (MIT)"),
            @"url": @"https://github.com/LunarG/KosmicKrisp",
        },
        @{
            @"name": @"QEMU",
            @"detail": VIMLocalized(@"about.projects.qemu", @"x86/x64 machine emulation, devices, and in-process VirtIO-FS (GPL-2.0)"),
            @"url": @"https://www.qemu.org",
        },
        @{
            @"name": @"virglrenderer",
            @"detail": VIMLocalized(@"about.projects.virgl", @"VirtIO-GPU Neptune and Venus host 3D bridge (MIT)"),
            @"url": @"https://gitlab.freedesktop.org/virgl/virglrenderer",
        },
        @{
            @"name": @"Turing Software, LLC (UTM)",
            @"detail": VIMLocalized(@"about.projects.utm", @"Microsoft WHCP-signed viogpu-wddm v0.6 drivers (BSD-2-Clause / MIT) and d3dmetal-native"),
            @"url": @"https://github.com/utmapp/viogpu-wddm",
        },
        @{
            @"name": @"Red Hat, Inc. / Fedora virtio-win",
            @"detail": VIMLocalized(@"about.projects.virtiowin", @"Microsoft WHQL-signed virtio-win 0.1.302-1 VirtIO-FS driver (BSD-3-Clause)"),
            @"url": @"https://github.com/virtio-win/kvm-guest-drivers-windows",
        },
        @{
            @"name": @"WinFsp (Bill Zissimopoulos)",
            @"detail": VIMLocalized(@"about.projects.winfsp", @"Windows File System Proxy for VirtIO-FS shared folders (GPLv3 + FLOSS Exception)"),
            @"url": @"https://github.com/winfsp/winfsp",
        },
        @{
            @"name": @"swtpm & libtpms",
            @"detail": VIMLocalized(@"about.projects.swtpm", @"Local virtual TPM 2.0 emulation for Windows 11 (BSD-3-Clause)"),
            @"url": @"https://github.com/stefanberger/swtpm",
        },
        @{
            @"name": @"EDK II (OVMF)",
            @"detail": VIMLocalized(@"about.projects.edk2", @"UEFI firmware and Secure Boot default key definitions (BSD-2-Clause-Patent)"),
            @"url": @"https://github.com/tianocore/edk2",
        },
        @{
            @"name": @"Zydis",
            @"detail": VIMLocalized(@"about.projects.zydis", @"x86/x64 instruction decoder used by Hybrid Hypervisor (MIT)"),
            @"url": @"https://github.com/zyantific/zydis",
        },
        @{
            @"name": @"libusb & usbredir",
            @"detail": VIMLocalized(@"about.projects.usb", @"USB device capture and redirection (LGPL-2.1)"),
            @"url": @"https://libusb.info",
        },
    ];

    NSBox *projectsCard = [self makeCardBox];
    NSMutableArray<NSView *> *projectItemRows = [NSMutableArray array];
    for (NSDictionary<NSString *, NSString *> *entry in projects) {
        [projectItemRows addObject:[self makeProjectRowWithName:entry[@"name"]
                                                         detail:entry[@"detail"]
                                                            url:entry[@"url"]]];
    }
    NSStackView *projectsList = [NSStackView stackViewWithViews:projectItemRows];
    projectsList.orientation = NSUserInterfaceLayoutOrientationVertical;
    projectsList.alignment = NSLayoutAttributeLeading;
    projectsList.spacing = 8;
    projectsList.translatesAutoresizingMaskIntoConstraints = NO;
    [projectsCard.contentView addSubview:projectsList];
    [NSLayoutConstraint activateConstraints:@[
        [projectsList.leadingAnchor constraintEqualToAnchor:projectsCard.contentView.leadingAnchor],
        [projectsList.trailingAnchor constraintEqualToAnchor:projectsCard.contentView.trailingAnchor],
        [projectsList.topAnchor constraintEqualToAnchor:projectsCard.contentView.topAnchor],
        [projectsList.bottomAnchor constraintEqualToAnchor:projectsCard.contentView.bottomAnchor],
    ]];
    for (NSView *row in projectItemRows) {
        [row.widthAnchor constraintEqualToAnchor:projectsList.widthAnchor].active = YES;
    }
    [sections addObject:projectsCard];

    NSStackView *mainStack = [NSStackView stackViewWithViews:sections];
    mainStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    mainStack.alignment = NSLayoutAttributeLeading;
    mainStack.spacing = 8;
    mainStack.translatesAutoresizingMaskIntoConstraints = NO;
    [mainStack setCustomSpacing:14 afterView:projectCard];
    [mainStack setCustomSpacing:14 afterView:upstreamCard];
    for (NSView *section in sections) {
        [section.widthAnchor constraintEqualToAnchor:mainStack.widthAnchor].active = YES;
    }

    return [self makeVerticalScrollViewWithContent:mainStack
                                           padding:NSEdgeInsetsMake(14, 20, 18, 20)
                                        identifier:@"VIMAboutContributorsScroll"];
}

#pragma mark - Tab 2: Licenses

- (NSView *)buildLicensesTab {
    NSView *root = [NSView new];

    // Left list of bundled license documents
    self.licenseTableView = [NSTableView new];
    self.licenseTableView.headerView = nil;
    self.licenseTableView.rowHeight = 38;
    self.licenseTableView.intercellSpacing = NSMakeSize(0, 2);
    self.licenseTableView.allowsEmptySelection = NO;
    self.licenseTableView.allowsMultipleSelection = NO;
    self.licenseTableView.usesAlternatingRowBackgroundColors = NO;
    self.licenseTableView.style = NSTableViewStyleInset;
    self.licenseTableView.dataSource = self;
    self.licenseTableView.delegate = self;
    self.licenseTableView.identifier = @"VIMAboutLicenseTable";

    NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:@"LicenseColumn"];
    col.resizingMask = NSTableColumnAutoresizingMask;
    [self.licenseTableView addTableColumn:col];

    NSScrollView *listScroll = [NSScrollView new];
    listScroll.documentView = self.licenseTableView;
    listScroll.hasVerticalScroller = YES;
    listScroll.autohidesScrollers = YES;
    listScroll.borderType = NSBezelBorder;
    listScroll.translatesAutoresizingMaskIntoConstraints = NO;

    // Right detail header + Reveal in Finder
    self.licenseHeaderTitle = [NSTextField labelWithString:@""];
    self.licenseHeaderTitle.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    self.licenseHeaderTitle.textColor = NSColor.labelColor;
    self.licenseHeaderTitle.lineBreakMode = NSLineBreakByTruncatingTail;
    self.licenseHeaderTitle.translatesAutoresizingMaskIntoConstraints = NO;
    [self.licenseHeaderTitle setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    self.licenseHeaderFile = [NSTextField labelWithString:@""];
    self.licenseHeaderFile.font = [NSFont systemFontOfSize:11];
    self.licenseHeaderFile.textColor = NSColor.secondaryLabelColor;
    self.licenseHeaderFile.lineBreakMode = NSLineBreakByTruncatingMiddle;
    self.licenseHeaderFile.translatesAutoresizingMaskIntoConstraints = NO;
    [self.licenseHeaderFile setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *detailTitleStack = [NSStackView stackViewWithViews:@[self.licenseHeaderTitle, self.licenseHeaderFile]];
    detailTitleStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    detailTitleStack.alignment = NSLayoutAttributeLeading;
    detailTitleStack.spacing = 1;
    detailTitleStack.translatesAutoresizingMaskIntoConstraints = NO;

    self.revealLicensesButton = [NSButton buttonWithTitle:VIMLocalized(@"about.licenses.reveal", @"Reveal in Finder")
                                                   target:self
                                                   action:@selector(revealLicensesInFinder:)];
    NSImage *folderSymbol = [NSImage imageWithSystemSymbolName:@"folder" accessibilityDescription:nil];
    if (folderSymbol) {
        self.revealLicensesButton.image = folderSymbol;
        self.revealLicensesButton.imagePosition = NSImageLeading;
    }
    self.revealLicensesButton.bezelStyle = NSBezelStylePush;
    self.revealLicensesButton.controlSize = NSControlSizeSmall;
    self.revealLicensesButton.translatesAutoresizingMaskIntoConstraints = NO;
    [self.revealLicensesButton setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    [self.revealLicensesButton setContentCompressionResistancePriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];

    // Right scrollable license text view (Apple's pre-wired TextKit 2 scrollable text view)
    NSScrollView *textScroll = [NSTextView scrollableTextView];
    textScroll.hasVerticalScroller = YES;
    textScroll.hasHorizontalScroller = NO;
    textScroll.autohidesScrollers = YES;
    textScroll.borderType = NSBezelBorder;
    textScroll.translatesAutoresizingMaskIntoConstraints = NO;

    self.licenseTextView = (NSTextView *)textScroll.documentView;
    self.licenseTextView.editable = NO;
    self.licenseTextView.selectable = YES;
    self.licenseTextView.richText = YES;
    self.licenseTextView.usesFindBar = YES;
    self.licenseTextView.incrementalSearchingEnabled = YES;
    self.licenseTextView.drawsBackground = YES;
    self.licenseTextView.backgroundColor = NSColor.textBackgroundColor;
    self.licenseTextView.textColor = NSColor.textColor;
    self.licenseTextView.textContainerInset = NSMakeSize(12, 10);
    self.licenseTextView.linkTextAttributes = @{
        NSForegroundColorAttributeName: NSColor.linkColor,
        NSUnderlineStyleAttributeName: @(NSUnderlineStyleSingle),
        NSCursorAttributeName: NSCursor.pointingHandCursor,
    };
    self.licenseTextView.identifier = @"VIMAboutLicenseTextView";

    [root addSubview:listScroll];
    [root addSubview:detailTitleStack];
    [root addSubview:self.revealLicensesButton];
    [root addSubview:textScroll];

    [NSLayoutConstraint activateConstraints:@[
        [listScroll.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:16],
        [listScroll.topAnchor constraintEqualToAnchor:root.topAnchor constant:14],
        [listScroll.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-16],
        [listScroll.widthAnchor constraintEqualToConstant:196],

        [detailTitleStack.leadingAnchor constraintEqualToAnchor:listScroll.trailingAnchor constant:14],
        [detailTitleStack.topAnchor constraintEqualToAnchor:root.topAnchor constant:14],
        [detailTitleStack.trailingAnchor constraintLessThanOrEqualToAnchor:self.revealLicensesButton.leadingAnchor constant:-10],

        [self.revealLicensesButton.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-16],
        [self.revealLicensesButton.centerYAnchor constraintEqualToAnchor:detailTitleStack.centerYAnchor],

        [textScroll.leadingAnchor constraintEqualToAnchor:listScroll.trailingAnchor constant:14],
        [textScroll.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-16],
        [textScroll.topAnchor constraintEqualToAnchor:detailTitleStack.bottomAnchor constant:8],
        [textScroll.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-16],
    ]];

    return root;
}

#pragma mark - License Discovery & Rendering

- (nullable NSURL *)findDevCheckoutRoot {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSMutableArray<NSURL *> *seeds = [NSMutableArray array];
    if (NSBundle.mainBundle.bundleURL) {
        [seeds addObject:NSBundle.mainBundle.bundleURL];
    }
    NSString *cwd = fm.currentDirectoryPath;
    if (cwd.length) {
        [seeds addObject:[NSURL fileURLWithPath:cwd isDirectory:YES]];
    }
    for (NSURL *seed in seeds) {
        NSURL *cursor = seed.URLByStandardizingPath;
        for (NSInteger depth = 0; depth < 10 && cursor.path.length > 1; depth++) {
            NSURL *notices = [cursor URLByAppendingPathComponent:@"THIRD_PARTY_NOTICES.md"];
            NSURL *license = [cursor URLByAppendingPathComponent:@"LICENSE"];
            if ([fm fileExistsAtPath:notices.path] && [fm fileExistsAtPath:license.path]) {
                return cursor;
            }
            NSURL *parent = [cursor URLByDeletingLastPathComponent];
            if ([parent.path isEqualToString:cursor.path]) {
                break;
            }
            cursor = parent;
        }
    }
    return nil;
}

- (NSDictionary<NSString *, NSArray<NSString *> *> *)curatedLicenseMetadata {
    return @{
        @"THIRD_PARTY_NOTICES.md": @[
            VIMLocalized(@"about.license.third-party-notices", @"Third-Party Notices"),
            VIMLocalized(@"about.license.subtitle.summary", @"Summary & Attributions"),
            @"0",
        ],
        @"VirtualAeroGlass-LICENSE.txt": @[
            VIMLocalized(@"about.license.vag", @"Virtual Aero Glass"),
            @"MIT",
            @"1",
        ],
        @"QEMU-GPL-2.0.txt": @[
            @"QEMU",
            @"GPL-2.0",
            @"2",
        ],
        @"viogpu-wddm-LICENSE.txt": @[
            @"viogpu-wddm",
            @"BSD-2-Clause",
            @"3",
        ],
        @"virtio-win-LICENSE.txt": @[
            @"virtio-win",
            @"BSD-3-Clause",
            @"4",
        ],
        @"Mesa-LICENSE.txt": @[
            @"Mesa / KosmicKrisp",
            @"MIT",
            @"5",
        ],
        @"libusb-LGPL-2.1.txt": @[
            @"libusb",
            @"LGPL-2.1",
            @"6",
        ],
        @"usbredir-LGPL-2.1.txt": @[
            @"usbredir",
            @"LGPL-2.1",
            @"7",
        ],
    };
}

- (NSDictionary<NSString *, NSString *> *)makeLicenseDocumentForFilename:(NSString *)filename
                                                                    path:(NSString *)path
                                                                metadata:(NSDictionary<NSString *, NSArray<NSString *> *> *)meta {
    NSArray<NSString *> *info = meta[filename];
    NSString *title = info ? info[0] : filename.stringByDeletingPathExtension;
    NSString *subtitle = info ? info[1] : filename;
    NSString *order = info ? info[2] : @"999";
    return @{
        @"title": title,
        @"subtitle": subtitle,
        @"filename": filename,
        @"path": path,
        @"order": order,
    };
}

- (void)reloadLicensesFromDirectory:(nullable NSURL *)directoryURL {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSDictionary<NSString *, NSArray<NSString *> *> *meta = [self curatedLicenseMetadata];
    NSMutableArray<NSDictionary<NSString *, NSString *> *> *docs = [NSMutableArray array];

    NSURL *bundleLicensesDir = directoryURL ?: [NSBundle.mainBundle.resourceURL URLByAppendingPathComponent:@"Licenses" isDirectory:YES];
    BOOL isDir = NO;
    if (bundleLicensesDir && [fm fileExistsAtPath:bundleLicensesDir.path isDirectory:&isDir] && isDir) {
        NSArray<NSURL *> *entries = [fm contentsOfDirectoryAtURL:bundleLicensesDir
                                      includingPropertiesForKeys:@[NSURLIsRegularFileKey]
                                                         options:NSDirectoryEnumerationSkipsHiddenFiles
                                                           error:nil];
        for (NSURL *fileURL in entries) {
            NSString *ext = fileURL.pathExtension.lowercaseString;
            if (![ext isEqualToString:@"txt"] && ![ext isEqualToString:@"md"]) {
                continue;
            }
            NSNumber *isRegular = nil;
            [fileURL getResourceValue:&isRegular forKey:NSURLIsRegularFileKey error:nil];
            if (!isRegular.boolValue) {
                continue;
            }
            [docs addObject:[self makeLicenseDocumentForFilename:fileURL.lastPathComponent
                                                            path:fileURL.path
                                                        metadata:meta]];
        }
        if (docs.count > 0) {
            self.licensesDirectoryURL = bundleLicensesDir;
        }
    }

    // Development-tree fallback when running an unbundled binary without Contents/Resources/Licenses.
    if (docs.count == 0 && !directoryURL) {
        NSURL *repoRoot = [self findDevCheckoutRoot];
        if (repoRoot) {
            self.licensesDirectoryURL = repoRoot;
            NSArray<NSArray<NSString *> *> *devCandidates = @[
                @[@"THIRD_PARTY_NOTICES.md", @"THIRD_PARTY_NOTICES.md"],
                @[@"VirtualAeroGlass-LICENSE.txt", @"LICENSE"],
                @[@"QEMU-GPL-2.0.txt", @"Source/vendor/qemu/COPYING"],
                @[@"viogpu-wddm-LICENSE.txt", @"Source/vendor/licenses/viogpu-wddm-LICENSE.txt"],
                @[@"virtio-win-LICENSE.txt", @"Source/vendor/licenses/virtio-win-LICENSE.txt"],
                @[@"Mesa-LICENSE.txt", @"Source/vendor/licenses/Mesa-LICENSE.txt"],
                @[@"usbredir-LGPL-2.1.txt", @"Source/vendor/usbredir/COPYING.LIB"],
            ];
            for (NSArray<NSString *> *pair in devCandidates) {
                NSURL *candidateURL = [repoRoot URLByAppendingPathComponent:pair[1]];
                if ([fm fileExistsAtPath:candidateURL.path]) {
                    [docs addObject:[self makeLicenseDocumentForFilename:pair[0]
                                                                    path:candidateURL.path
                                                                metadata:meta]];
                }
            }
        }
    }

    [docs sortUsingComparator:^NSComparisonResult(NSDictionary<NSString *, NSString *> *a, NSDictionary<NSString *, NSString *> *b) {
        NSInteger oa = a[@"order"].integerValue;
        NSInteger ob = b[@"order"].integerValue;
        if (oa != ob) {
            return oa < ob ? NSOrderedAscending : NSOrderedDescending;
        }
        return [a[@"filename"] localizedCaseInsensitiveCompare:b[@"filename"]];
    }];

    self.licenseDocuments = docs;
    [self.licenseTableView reloadData];
    self.revealLicensesButton.enabled = (self.licensesDirectoryURL != nil);

    if (self.licenseDocuments.count > 0) {
        [self selectLicenseAtIndex:0];
    } else {
        self.selectedLicenseIndex = NSNotFound;
        self.licenseHeaderTitle.stringValue = VIMLocalized(@"about.licenses.empty-title", @"No License Files Found");
        self.licenseHeaderFile.stringValue = @"";
        NSString *emptyMessage = VIMLocalized(@"about.licenses.empty-detail", @"Bundled license files are included in packaged Virtual Aero Glass builds.");
        NSAttributedString *attr = [[NSAttributedString alloc] initWithString:emptyMessage
                                                                 attributes:@{
                                                                     NSFontAttributeName: [NSFont systemFontOfSize:12],
                                                                     NSForegroundColorAttributeName: NSColor.secondaryLabelColor,
                                                                 }];
        [self.licenseTextView.textStorage setAttributedString:attr];
    }
}

- (NSAttributedString *)renderMarkdownText:(NSString *)raw {
    NSMutableAttributedString *out = [NSMutableAttributedString new];
    NSFont *bodyFont = [NSFont systemFontOfSize:12];
    NSFont *boldFont = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    NSFont *codeFont = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular];
    NSFont *h1Font = [NSFont systemFontOfSize:15 weight:NSFontWeightBold];
    NSFont *h2Font = [NSFont systemFontOfSize:13.5 weight:NSFontWeightSemibold];
    NSFont *h3Font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold];

    NSRegularExpression *linkRegex = [NSRegularExpression regularExpressionWithPattern:@"\\[([^\\]]+)\\]\\(([^\\)]+)\\)"
                                                                               options:0
                                                                                 error:nil];
    NSRegularExpression *autoLinkRegex = [NSRegularExpression regularExpressionWithPattern:@"<(https?://[^>]+)>"
                                                                                   options:0
                                                                                     error:nil];
    NSRegularExpression *boldRegex = [NSRegularExpression regularExpressionWithPattern:@"\\*\\*([^\\*]+)\\*\\*"
                                                                               options:0
                                                                                 error:nil];
    NSRegularExpression *codeRegex = [NSRegularExpression regularExpressionWithPattern:@"`([^`]+)`"
                                                                               options:0
                                                                                 error:nil];

    NSArray<NSString *> *lines = [raw componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet];
    for (NSUInteger i = 0; i < lines.count; i++) {
        NSString *line = lines[i];
        NSFont *lineFont = bodyFont;
        NSColor *lineColor = NSColor.textColor;
        NSMutableParagraphStyle *para = [NSMutableParagraphStyle new];
        para.lineSpacing = 2.5;
        para.paragraphSpacing = 4;

        NSString *trimmed = line;
        NSString *stripped = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if ([stripped isEqualToString:@"---"]) {
            trimmed = @"";
            para.paragraphSpacing = 2;
        } else if ([line hasPrefix:@"### "]) {
            trimmed = [line substringFromIndex:4];
            lineFont = h3Font;
            para.paragraphSpacingBefore = 8;
        } else if ([line hasPrefix:@"## "]) {
            trimmed = [line substringFromIndex:3];
            lineFont = h2Font;
            para.paragraphSpacingBefore = 10;
        } else if ([line hasPrefix:@"# "]) {
            trimmed = [line substringFromIndex:2];
            lineFont = h1Font;
            para.paragraphSpacingBefore = 4;
            para.paragraphSpacing = 6;
        } else if ([line hasPrefix:@"> "]) {
            trimmed = [[line substringFromIndex:2] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            para.firstLineHeadIndent = 10;
            para.headIndent = 10;
            para.paragraphSpacing = 3;
        } else if ([line hasPrefix:@"- "] || [line hasPrefix:@"  - "]) {
            BOOL nested = [line hasPrefix:@"  - "];
            trimmed = [@"• " stringByAppendingString:[line substringFromIndex:nested ? 4 : 2]];
            para.firstLineHeadIndent = nested ? 18 : 6;
            para.headIndent = nested ? 28 : 16;
            para.paragraphSpacing = 3;
        }

        NSMutableAttributedString *attrLine = [[NSMutableAttributedString alloc] initWithString:trimmed
                                                                                     attributes:@{
                                                                                         NSFontAttributeName: lineFont,
                                                                                         NSForegroundColorAttributeName: lineColor,
                                                                                         NSParagraphStyleAttributeName: para,
                                                                                     }];

        // Replace markdown links [label](target) from back to front so ranges stay valid.
        NSArray<NSTextCheckingResult *> *linkMatches = [linkRegex matchesInString:attrLine.string options:0 range:NSMakeRange(0, attrLine.length)];
        for (NSTextCheckingResult *m in linkMatches.reverseObjectEnumerator) {
            NSString *label = [attrLine.string substringWithRange:[m rangeAtIndex:1]];
            NSString *target = [attrLine.string substringWithRange:[m rangeAtIndex:2]];
            NSURL *url = ([target hasPrefix:@"https://"] || [target hasPrefix:@"http://"]) ? [NSURL URLWithString:target] : nil;
            NSMutableDictionary *attrs = [[attrLine attributesAtIndex:m.range.location effectiveRange:NULL] mutableCopy];
            if (url) {
                attrs[NSLinkAttributeName] = url;
                attrs[NSForegroundColorAttributeName] = NSColor.linkColor;
            }
            [attrLine replaceCharactersInRange:m.range withAttributedString:[[NSAttributedString alloc] initWithString:label attributes:attrs]];
        }

        // Angle-bracket autolinks <https://...>
        NSArray<NSTextCheckingResult *> *autoMatches = [autoLinkRegex matchesInString:attrLine.string options:0 range:NSMakeRange(0, attrLine.length)];
        for (NSTextCheckingResult *m in autoMatches.reverseObjectEnumerator) {
            NSString *urlStr = [attrLine.string substringWithRange:[m rangeAtIndex:1]];
            NSURL *url = [NSURL URLWithString:urlStr];
            NSMutableDictionary *attrs = [[attrLine attributesAtIndex:m.range.location effectiveRange:NULL] mutableCopy];
            if (url) {
                attrs[NSLinkAttributeName] = url;
                attrs[NSForegroundColorAttributeName] = NSColor.linkColor;
            }
            [attrLine replaceCharactersInRange:m.range withAttributedString:[[NSAttributedString alloc] initWithString:urlStr attributes:attrs]];
        }

        // Bold **text** — mutate in place so nested links retain NSLinkAttributeName and link color.
        NSArray<NSTextCheckingResult *> *boldMatches = [boldRegex matchesInString:attrLine.string options:0 range:NSMakeRange(0, attrLine.length)];
        for (NSTextCheckingResult *m in boldMatches.reverseObjectEnumerator) {
            NSRange innerRange = NSMakeRange(m.range.location, m.range.length - 4);
            [attrLine deleteCharactersInRange:NSMakeRange(m.range.location + m.range.length - 2, 2)];
            [attrLine deleteCharactersInRange:NSMakeRange(m.range.location, 2)];
            [attrLine addAttribute:NSFontAttributeName value:boldFont range:innerRange];
        }

        // Inline code `text` — mutate in place so linked code tokens retain NSLinkAttributeName.
        NSArray<NSTextCheckingResult *> *codeMatches = [codeRegex matchesInString:attrLine.string options:0 range:NSMakeRange(0, attrLine.length)];
        for (NSTextCheckingResult *m in codeMatches.reverseObjectEnumerator) {
            NSRange innerRange = NSMakeRange(m.range.location, m.range.length - 2);
            [attrLine deleteCharactersInRange:NSMakeRange(m.range.location + m.range.length - 1, 1)];
            [attrLine deleteCharactersInRange:NSMakeRange(m.range.location, 1)];
            [attrLine addAttribute:NSFontAttributeName value:codeFont range:innerRange];
        }

        [out appendAttributedString:attrLine];
        if (i + 1 < lines.count) {
            [out appendAttributedString:[[NSAttributedString alloc] initWithString:@"\n"]];
        }
    }
    return out;
}

- (void)selectLicenseAtIndex:(NSInteger)index {
    if (index < 0 || index >= (NSInteger)self.licenseDocuments.count) {
        return;
    }
    self.selectedLicenseIndex = index;
    if (self.licenseTableView.selectedRow != index) {
        [self.licenseTableView selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)index] byExtendingSelection:NO];
    }

    NSDictionary<NSString *, NSString *> *doc = self.licenseDocuments[(NSUInteger)index];
    self.licenseHeaderTitle.stringValue = doc[@"title"] ?: @"";
    self.licenseHeaderFile.stringValue = doc[@"filename"] ?: @"";

    NSError *error = nil;
    NSString *contents = [NSString stringWithContentsOfFile:doc[@"path"] encoding:NSUTF8StringEncoding error:&error];
    if (!contents) {
        contents = [NSString stringWithContentsOfFile:doc[@"path"] encoding:NSISOLatin1StringEncoding error:nil];
    }
    if (!contents) {
        contents = [NSString stringWithFormat:VIMLocalized(@"about.licenses.read-error", @"Unable to read license file: %@"),
                    error.localizedDescription ?: doc[@"filename"]];
    }

    BOOL isMarkdown = [[doc[@"filename"] pathExtension].lowercaseString isEqualToString:@"md"];
    NSAttributedString *rendered = nil;
    if (isMarkdown) {
        rendered = [self renderMarkdownText:contents];
    } else {
        NSMutableParagraphStyle *para = [NSMutableParagraphStyle new];
        para.lineSpacing = 2;
        rendered = [[NSAttributedString alloc] initWithString:contents
                                                   attributes:@{
                                                       NSFontAttributeName: [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular],
                                                       NSForegroundColorAttributeName: NSColor.textColor,
                                                       NSParagraphStyleAttributeName: para,
                                                   }];
    }
    [self.licenseTextView.textStorage setAttributedString:rendered];
    [self.licenseTextView scrollRangeToVisible:NSMakeRange(0, 0)];
}

- (NSString *)currentLicenseText {
    return [self.licenseTextView.string copy] ?: @"";
}

#pragma mark - Tab Switching & Actions

- (void)selectTabIndex:(NSInteger)index {
    if (index < 0 || index >= (NSInteger)self.tabViews.count) {
        return;
    }
    self.selectedTabIndex = index;
    self.tabControl.selectedSegment = index;
    for (NSInteger i = 0; i < (NSInteger)self.tabViews.count; i++) {
        self.tabViews[(NSUInteger)i].hidden = (i != index);
    }
}

- (void)tabSegmentChanged:(NSSegmentedControl *)sender {
    [self selectTabIndex:sender.selectedSegment];
}

- (void)openLinkButton:(VIMAboutLinkButton *)sender {
    if (sender.targetURL) {
        [NSWorkspace.sharedWorkspace openURL:sender.targetURL];
    }
}

- (void)openGitHub:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon"]];
}

- (void)openIssues:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/issues/new/choose"]];
}

- (void)openReleases:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases"]];
}

- (void)revealLicensesInFinder:(id)sender {
    if (self.selectedLicenseIndex >= 0 && self.selectedLicenseIndex < (NSInteger)self.licenseDocuments.count) {
        NSString *path = self.licenseDocuments[(NSUInteger)self.selectedLicenseIndex][@"path"];
        if (path.length && [NSFileManager.defaultManager fileExistsAtPath:path]) {
            [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:path]]];
            return;
        }
    }
    if (self.licensesDirectoryURL) {
        [NSWorkspace.sharedWorkspace openURL:self.licensesDirectoryURL];
    }
}

#pragma mark - NSTableViewDataSource / NSTableViewDelegate

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
    return (NSInteger)self.licenseDocuments.count;
}

- (nullable NSView *)tableView:(NSTableView *)tableView viewForTableColumn:(nullable NSTableColumn *)tableColumn row:(NSInteger)row {
    if (row < 0 || row >= (NSInteger)self.licenseDocuments.count) {
        return nil;
    }
    VIMAboutLicenseCellView *cell = [tableView makeViewWithIdentifier:@"VIMAboutLicenseCell" owner:self];
    if (!cell) {
        cell = [[VIMAboutLicenseCellView alloc] initWithFrame:NSMakeRect(0, 0, 180, 38)];
        cell.identifier = @"VIMAboutLicenseCell";
    }
    NSDictionary<NSString *, NSString *> *doc = self.licenseDocuments[(NSUInteger)row];
    cell.titleLabel.stringValue = doc[@"title"] ?: @"";
    cell.subtitleLabel.stringValue = doc[@"subtitle"] ?: @"";
    return cell;
}

- (void)tableViewSelectionDidChange:(NSNotification *)notification {
    NSInteger row = self.licenseTableView.selectedRow;
    if (row >= 0 && row < (NSInteger)self.licenseDocuments.count && row != self.selectedLicenseIndex) {
        [self selectLicenseAtIndex:row];
    }
}

@end
