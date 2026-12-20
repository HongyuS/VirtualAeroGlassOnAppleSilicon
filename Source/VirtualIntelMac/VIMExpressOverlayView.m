#import "VIMExpressOverlayView.h"
#import "VIMLocalization.h"
#import <QuartzCore/QuartzCore.h>

@implementation VIMExpressOverlayStep
+ (instancetype)stepWithIdentifier:(NSString *)identifier title:(NSString *)title status:(VIMExpressStepStatus)status {
    VIMExpressOverlayStep *s = [self new];
    s.identifier = identifier ?: @"";
    s.title = title ?: @"";
    s.status = status;
    return s;
}
@end

@interface VIMExpressStepRowView : NSView
@property(nonatomic, strong) NSImageView *iconView;
@property(nonatomic, strong) NSProgressIndicator *spinner;
@property(nonatomic, strong) NSTextField *titleLabel;
- (void)applyStep:(VIMExpressOverlayStep *)step;
@end

@implementation VIMExpressStepRowView
- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        self.iconView = [NSImageView new];
        self.iconView.imageScaling = NSImageScaleProportionallyDown;
        [self addSubview:self.iconView];

        self.spinner = [NSProgressIndicator new];
        self.spinner.style = NSProgressIndicatorStyleSpinning;
        self.spinner.controlSize = NSControlSizeSmall;
        self.spinner.indeterminate = YES;
        self.spinner.displayedWhenStopped = NO;
        [self addSubview:self.spinner];

        self.titleLabel = [NSTextField labelWithString:@""];
        self.titleLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightRegular];
        self.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        self.titleLabel.maximumNumberOfLines = 1;
        [self addSubview:self.titleLabel];
    }
    return self;
}

- (void)layout {
    [super layout];
    CGFloat h = self.bounds.size.height;
    CGFloat iconSize = 15.0;
    CGFloat y = floor((h - iconSize) * 0.5);
    self.iconView.frame = NSMakeRect(0, y, iconSize, iconSize);
    self.spinner.frame = NSMakeRect(0, y, iconSize, iconSize);
    self.titleLabel.frame = NSMakeRect(iconSize + 9.0, floor((h - 17.0) * 0.5),
                                       MAX(0, self.bounds.size.width - (iconSize + 9.0)), 17.0);
}

- (void)applyStep:(VIMExpressOverlayStep *)step {
    self.titleLabel.stringValue = step.title ?: @"";
    switch (step.status) {
        case VIMExpressStepStatusCompleted: {
            [self.spinner stopAnimation:nil];
            self.spinner.hidden = YES;
            self.iconView.hidden = NO;
            self.iconView.image = [NSImage imageWithSystemSymbolName:@"checkmark.circle.fill" accessibilityDescription:nil];
            self.iconView.contentTintColor = NSColor.systemGreenColor;
            self.titleLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightRegular];
            self.titleLabel.textColor = NSColor.secondaryLabelColor;
            break;
        }
        case VIMExpressStepStatusActive: {
            self.iconView.hidden = YES;
            self.spinner.hidden = NO;
            [self.spinner startAnimation:nil];
            self.titleLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightMedium];
            self.titleLabel.textColor = NSColor.labelColor;
            break;
        }
        case VIMExpressStepStatusFailed: {
            [self.spinner stopAnimation:nil];
            self.spinner.hidden = YES;
            self.iconView.hidden = NO;
            self.iconView.image = [NSImage imageWithSystemSymbolName:@"exclamationmark.triangle.fill" accessibilityDescription:nil];
            self.iconView.contentTintColor = NSColor.systemRedColor;
            self.titleLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightMedium];
            self.titleLabel.textColor = NSColor.systemRedColor;
            break;
        }
        case VIMExpressStepStatusPending:
        default: {
            [self.spinner stopAnimation:nil];
            self.spinner.hidden = YES;
            self.iconView.hidden = NO;
            self.iconView.image = [NSImage imageWithSystemSymbolName:@"circle" accessibilityDescription:nil];
            self.iconView.contentTintColor = NSColor.tertiaryLabelColor;
            self.titleLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightRegular];
            self.titleLabel.textColor = NSColor.tertiaryLabelColor;
            break;
        }
    }
}
@end

@interface VIMExpressPreviewBezelView : NSView
@property(nonatomic, copy, nullable) void (^onClick)(void);
@property(nonatomic) BOOL clickable;
@end

@implementation VIMExpressPreviewBezelView
- (void)mouseDown:(NSEvent *)event {
    if (self.clickable && self.onClick) {
        self.onClick();
        return;
    }
    // Consume click so it cannot reach displayView underneath.
    (void)event;
}
@end

@interface VIMExpressOverlayView ()
@property(nonatomic, strong) VIMExpressPreviewBezelView *previewBezel;
@property(nonatomic, strong) NSView *rebootScrimView;
@property(nonatomic, strong) NSProgressIndicator *scrimSpinner;
@property(nonatomic, strong) NSTextField *scrimLabel;
@property(nonatomic, strong) NSView *previewPill;
@property(nonatomic, strong) NSImageView *previewPillIcon;
@property(nonatomic, strong) NSTextField *previewPillLabel;

@property(nonatomic, strong) NSView *statusContainer;
@property(nonatomic, strong) NSTextField *headingLabel;
@property(nonatomic, strong) NSTextField *statusLabel;
@property(nonatomic, strong) NSMutableArray<VIMExpressStepRowView *> *stepRows;
@property(nonatomic, strong) NSProgressIndicator *progressBar;
@property(nonatomic, strong) NSTextField *metaLabel;

@property(nonatomic, strong) NSView *attentionCard;
@property(nonatomic, strong) NSImageView *attentionIcon;
@property(nonatomic, strong) NSTextField *attentionLabel;
@property(nonatomic, strong) NSButton *showLogButton;

@property(nonatomic, strong) NSBox *footerSeparator;
@property(nonatomic, strong) NSImageView *footerLockIcon;
@property(nonatomic, strong) NSTextField *footerLockLabel;
@property(nonatomic, strong) NSButton *takeOverButton;

@property(nonatomic, readwrite) NSRect previewSlotRect;
@end

@implementation VIMExpressOverlayView

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        self.wantsLayer = YES;
        self.layer.backgroundColor = NSColor.clearColor.CGColor;
        _steps = @[];
        _stepRows = [NSMutableArray array];
        _headingText = VIMLocalized(@"express.overlay.heading.default", @"Setting up Windows");
        _statusText = @"";
        _scrimText = VIMLocalized(@"express.overlay.scrim.starting", @"Starting Windows…");
        _attentionText = @"";

        [self buildSubviews];
        [self updateAppearanceColors];
    }
    return self;
}

- (void)buildSubviews {
    // 1. Live preview bezel (transparent center revealing VIMMetalView below)
    self.previewBezel = [[VIMExpressPreviewBezelView alloc] initWithFrame:NSZeroRect];
    self.previewBezel.wantsLayer = YES;
    self.previewBezel.layer.backgroundColor = NSColor.clearColor.CGColor;
    self.previewBezel.layer.cornerRadius = 10.0;
    self.previewBezel.layer.borderWidth = 1.0;
    self.previewBezel.layer.masksToBounds = YES;
    __weak VIMExpressOverlayView *weakSelf = self;
    self.previewBezel.onClick = ^{
        if (weakSelf.onTakeOverManually) weakSelf.onTakeOverManually();
    };
    [self addSubview:self.previewBezel];

    // Opaque Reboot / Starting Scrim covering previewSlotRect (P1-1)
    self.rebootScrimView = [[NSView alloc] initWithFrame:NSZeroRect];
    self.rebootScrimView.wantsLayer = YES;
    self.rebootScrimView.layer.backgroundColor = [NSColor colorWithWhite:0.08 alpha:1.0].CGColor;
    self.rebootScrimView.hidden = YES;
    [self.previewBezel addSubview:self.rebootScrimView];

    self.scrimSpinner = [NSProgressIndicator new];
    self.scrimSpinner.style = NSProgressIndicatorStyleSpinning;
    self.scrimSpinner.controlSize = NSControlSizeRegular;
    self.scrimSpinner.indeterminate = YES;
    self.scrimSpinner.displayedWhenStopped = NO;
    self.scrimSpinner.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    [self.rebootScrimView addSubview:self.scrimSpinner];

    self.scrimLabel = [NSTextField labelWithString:self.scrimText];
    self.scrimLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightMedium];
    self.scrimLabel.textColor = [NSColor colorWithWhite:0.92 alpha:1.0];
    self.scrimLabel.alignment = NSTextAlignmentCenter;
    self.scrimLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    [self.rebootScrimView addSubview:self.scrimLabel];

    // Compact dark pill in bottom-left of preview bezel
    self.previewPill = [[NSView alloc] initWithFrame:NSZeroRect];
    self.previewPill.wantsLayer = YES;
    self.previewPill.layer.backgroundColor = [NSColor colorWithWhite:0.0 alpha:0.62].CGColor;
    self.previewPill.layer.cornerRadius = 10.0;
    [self.previewBezel addSubview:self.previewPill];

    self.previewPillIcon = [NSImageView new];
    self.previewPillIcon.image = [NSImage imageWithSystemSymbolName:@"lock.fill" accessibilityDescription:nil];
    self.previewPillIcon.contentTintColor = [NSColor colorWithWhite:0.95 alpha:0.92];
    [self.previewPill addSubview:self.previewPillIcon];

    self.previewPillLabel = [NSTextField labelWithString:VIMLocalized(@"express.overlay.preview-pill", @"Live Preview")];
    self.previewPillLabel.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium];
    self.previewPillLabel.textColor = [NSColor colorWithWhite:0.96 alpha:0.95];
    [self.previewPill addSubview:self.previewPillLabel];

    // 2. Right/Bottom Status Panel
    self.statusContainer = [[NSView alloc] initWithFrame:NSZeroRect];
    [self addSubview:self.statusContainer];

    self.headingLabel = [NSTextField labelWithString:self.headingText];
    self.headingLabel.font = [NSFont systemFontOfSize:19.0 weight:NSFontWeightSemibold];
    self.headingLabel.textColor = NSColor.labelColor;
    self.headingLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    self.headingLabel.maximumNumberOfLines = 1;
    [self.statusContainer addSubview:self.headingLabel];

    self.statusLabel = [NSTextField labelWithString:@""];
    self.statusLabel.font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightRegular];
    self.statusLabel.textColor = NSColor.secondaryLabelColor;
    self.statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    self.statusLabel.maximumNumberOfLines = 2;
    [self.statusContainer addSubview:self.statusLabel];

    self.progressBar = [NSProgressIndicator new];
    self.progressBar.style = NSProgressIndicatorStyleBar;
    self.progressBar.indeterminate = NO;
    self.progressBar.minValue = 0.0;
    self.progressBar.maxValue = 1.0;
    self.progressBar.doubleValue = 0.0;
    [self.statusContainer addSubview:self.progressBar];

    self.metaLabel = [NSTextField labelWithString:@""];
    self.metaLabel.font = [NSFont monospacedDigitSystemFontOfSize:11.5 weight:NSFontWeightRegular];
    self.metaLabel.textColor = NSColor.secondaryLabelColor;
    self.metaLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    [self.statusContainer addSubview:self.metaLabel];

    // Inline Stall / Error Card
    self.attentionCard = [[NSView alloc] initWithFrame:NSZeroRect];
    self.attentionCard.wantsLayer = YES;
    self.attentionCard.layer.cornerRadius = 8.0;
    self.attentionCard.layer.borderWidth = 1.0;
    self.attentionCard.hidden = YES;
    [self.statusContainer addSubview:self.attentionCard];

    self.attentionIcon = [NSImageView new];
    self.attentionIcon.image = [NSImage imageWithSystemSymbolName:@"exclamationmark.triangle.fill" accessibilityDescription:nil];
    [self.attentionCard addSubview:self.attentionIcon];

    self.attentionLabel = [NSTextField wrappingLabelWithString:@""];
    self.attentionLabel.font = [NSFont systemFontOfSize:12.0 weight:NSFontWeightRegular];
    self.attentionLabel.textColor = NSColor.labelColor;
    self.attentionLabel.maximumNumberOfLines = 3;
    [self.attentionCard addSubview:self.attentionLabel];

    self.showLogButton = [NSButton buttonWithTitle:VIMLocalized(@"express.overlay.show-log", @"Show Log")
                                            target:self action:@selector(showLogClicked:)];
    self.showLogButton.bezelStyle = NSBezelStyleRounded;
    self.showLogButton.controlSize = NSControlSizeSmall;
    self.showLogButton.hidden = YES;
    [self.attentionCard addSubview:self.showLogButton];

    // 3. Footer Bar
    self.footerSeparator = [NSBox new];
    self.footerSeparator.boxType = NSBoxSeparator;
    [self addSubview:self.footerSeparator];

    self.footerLockIcon = [NSImageView new];
    self.footerLockIcon.image = [NSImage imageWithSystemSymbolName:@"lock.fill" accessibilityDescription:nil];
    self.footerLockIcon.contentTintColor = NSColor.secondaryLabelColor;
    [self addSubview:self.footerLockIcon];

    self.footerLockLabel = [NSTextField labelWithString:VIMLocalized(@"express.overlay.footer-locked", @"Input locked during setup")];
    self.footerLockLabel.font = [NSFont systemFontOfSize:12.0 weight:NSFontWeightRegular];
    self.footerLockLabel.textColor = NSColor.secondaryLabelColor;
    self.footerLockLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    [self addSubview:self.footerLockLabel];

    self.takeOverButton = [NSButton buttonWithTitle:VIMLocalized(@"express.overlay.take-over", @"Take Over Manually")
                                             target:self action:@selector(takeOverClicked:)];
    self.takeOverButton.bezelStyle = NSBezelStyleRounded;
    self.takeOverButton.controlSize = NSControlSizeRegular;
    [self addSubview:self.takeOverButton];

    [self updateMetaLabel];
}

- (void)viewDidChangeEffectiveAppearance {
    [super viewDidChangeEffectiveAppearance];
    [self updateAppearanceColors];
}

- (void)updateAppearanceColors {
    [self.effectiveAppearance performAsCurrentDrawingAppearance:^{
        self.previewBezel.layer.borderColor = [NSColor.separatorColor colorWithAlphaComponent:0.55].CGColor;
        if (self.attentionIsError) {
            self.attentionCard.layer.backgroundColor = [NSColor.systemRedColor colorWithAlphaComponent:0.10].CGColor;
            self.attentionCard.layer.borderColor = [NSColor.systemRedColor colorWithAlphaComponent:0.45].CGColor;
            self.attentionIcon.contentTintColor = NSColor.systemRedColor;
        } else {
            self.attentionCard.layer.backgroundColor = [NSColor.systemOrangeColor colorWithAlphaComponent:0.10].CGColor;
            self.attentionCard.layer.borderColor = [NSColor.systemOrangeColor colorWithAlphaComponent:0.45].CGColor;
            self.attentionIcon.contentTintColor = NSColor.systemOrangeColor;
        }
    }];
}

- (void)takeOverClicked:(id)sender {
    (void)sender;
    if (self.onTakeOverManually) self.onTakeOverManually();
}

- (void)showLogClicked:(id)sender {
    (void)sender;
    if (self.onShowLog) self.onShowLog();
}

- (void)mouseDown:(NSEvent *)event {
    // Absorb clicks outside controls so they never fall through to VIMMetalView.
    (void)event;
}

- (void)rightMouseDown:(NSEvent *)event { (void)event; }
- (void)otherMouseDown:(NSEvent *)event { (void)event; }
- (void)scrollWheel:(NSEvent *)event { (void)event; }

#pragma mark - Property Setters

- (void)setHeadingText:(NSString *)headingText {
    _headingText = [headingText copy] ?: @"";
    self.headingLabel.stringValue = _headingText;
}

- (void)setStatusText:(NSString *)statusText {
    _statusText = [statusText copy] ?: @"";
    self.statusLabel.stringValue = _statusText;
    self.needsLayout = YES;
}

- (void)setSteps:(NSArray<VIMExpressOverlayStep *> *)steps {
    _steps = [steps copy] ?: @[];
    while (self.stepRows.count < _steps.count) {
        VIMExpressStepRowView *row = [[VIMExpressStepRowView alloc] initWithFrame:NSZeroRect];
        [self.statusContainer addSubview:row];
        [self.stepRows addObject:row];
    }
    while (self.stepRows.count > _steps.count) {
        VIMExpressStepRowView *row = self.stepRows.lastObject;
        [row removeFromSuperview];
        [self.stepRows removeLastObject];
    }
    for (NSUInteger i = 0; i < _steps.count; i++) {
        [self.stepRows[i] applyStep:_steps[i]];
    }
    self.needsLayout = YES;
}

- (void)setProgress:(double)progress {
    double clamped = MAX(0.0, MIN(1.0, progress));
    if (fabs(_progress - clamped) < 0.0005) return;
    _progress = clamped;
    self.progressBar.doubleValue = clamped;
    [self updateMetaLabel];
}

- (void)setElapsedSeconds:(NSTimeInterval)elapsedSeconds {
    NSTimeInterval clamped = MAX(0.0, elapsedSeconds);
    if ((NSInteger)floor(_elapsedSeconds) == (NSInteger)floor(clamped) && _elapsedSeconds > 0.0) return;
    _elapsedSeconds = clamped;
    [self updateMetaLabel];
}

- (void)updateMetaLabel {
    NSInteger pct = (NSInteger)llround(self.progress * 100.0);
    NSInteger secs = (NSInteger)floor(self.elapsedSeconds);
    NSInteger mins = secs / 60;
    NSInteger rem = secs % 60;
    NSString *elapsed = [NSString stringWithFormat:@"%02ld:%02ld", (long)mins, (long)rem];
    self.metaLabel.stringValue = [NSString stringWithFormat:VIMLocalized(@"express.overlay.progress-meta", @"%ld%% · Elapsed %@"), (long)pct, elapsed];
}

- (void)setScrimVisible:(BOOL)scrimVisible {
    if (_scrimVisible == scrimVisible) return;
    _scrimVisible = scrimVisible;
    self.rebootScrimView.hidden = !scrimVisible;
    self.previewPill.hidden = scrimVisible;
    if (scrimVisible) [self.scrimSpinner startAnimation:nil];
    else [self.scrimSpinner stopAnimation:nil];
}

- (void)setScrimText:(NSString *)scrimText {
    _scrimText = [scrimText copy] ?: @"";
    self.scrimLabel.stringValue = _scrimText;
}

- (void)setAttentionVisible:(BOOL)attentionVisible {
    if (_attentionVisible == attentionVisible) return;
    _attentionVisible = attentionVisible;
    self.attentionCard.hidden = !attentionVisible;
    self.previewBezel.clickable = attentionVisible;
    self.takeOverButton.bezelColor = attentionVisible ? NSColor.controlAccentColor : nil;
    self.needsLayout = YES;
}

- (void)setAttentionIsError:(BOOL)attentionIsError {
    if (_attentionIsError == attentionIsError) return;
    _attentionIsError = attentionIsError;
    [self updateAppearanceColors];
}

- (void)setAttentionText:(NSString *)attentionText {
    _attentionText = [attentionText copy] ?: @"";
    self.attentionLabel.stringValue = _attentionText;
    self.needsLayout = YES;
}

- (void)setShowLogButtonVisible:(BOOL)showLogButtonVisible {
    if (_showLogButtonVisible == showLogButtonVisible) return;
    _showLogButtonVisible = showLogButtonVisible;
    self.showLogButton.hidden = !showLogButtonVisible;
    self.needsLayout = YES;
}

#pragma mark - Layout

- (void)layout {
    [super layout];
    NSRect b = self.bounds;
    if (b.size.width <= 0 || b.size.height <= 0) return;

    CGFloat footerH = 52.0;
    CGFloat pad = 24.0;

    // Footer bar (bottom)
    self.footerSeparator.frame = NSMakeRect(0, footerH, b.size.width, 1.0);
    [self.takeOverButton sizeToFit];
    CGFloat btnW = MAX(140.0, self.takeOverButton.frame.size.width + 12.0);
    CGFloat btnH = MAX(28.0, self.takeOverButton.frame.size.height);
    self.takeOverButton.frame = NSMakeRect(b.size.width - pad - btnW,
                                           floor((footerH - btnH) * 0.5), btnW, btnH);

    CGFloat lockIconSize = 14.0;
    self.footerLockIcon.frame = NSMakeRect(pad, floor((footerH - lockIconSize) * 0.5), lockIconSize, lockIconSize);
    CGFloat lockTextX = pad + lockIconSize + 7.0;
    CGFloat lockTextW = MAX(0, NSMinX(self.takeOverButton.frame) - 16.0 - lockTextX);
    self.footerLockLabel.frame = NSMakeRect(lockTextX, floor((footerH - 16.0) * 0.5), lockTextW, 16.0);

    // Main content area above footer
    NSRect content = NSMakeRect(pad, footerH + pad,
                                MAX(0, b.size.width - pad * 2.0),
                                MAX(0, b.size.height - footerH - pad * 2.0));

    BOOL wide = (b.size.width >= 820.0);
    NSRect previewArea = NSZeroRect;
    NSRect statusArea = NSZeroRect;

    if (wide) {
        CGFloat gap = 28.0;
        CGFloat statusW = MIN(380.0, MAX(290.0, floor(content.size.width * 0.38)));
        CGFloat previewW = MAX(200.0, content.size.width - statusW - gap);
        previewArea = NSMakeRect(NSMinX(content), NSMinY(content), previewW, content.size.height);
        statusArea = NSMakeRect(NSMaxX(previewArea) + gap, NSMinY(content), statusW, content.size.height);
    } else {
        CGFloat gap = 18.0;
        CGFloat statusH = MIN(260.0, MAX(200.0, floor(content.size.height * 0.45)));
        CGFloat previewH = MAX(140.0, content.size.height - statusH - gap);
        statusArea = NSMakeRect(NSMinX(content), NSMinY(content), content.size.width, statusH);
        previewArea = NSMakeRect(NSMinX(content), NSMaxY(statusArea) + gap, content.size.width, previewH);
    }

    // Fit a 16:10 preview box nicely inside previewArea (VIMMetalView fits actual guest aspect inside it)
    CGFloat targetAspect = 16.0 / 10.0;
    CGFloat slotW = previewArea.size.width;
    CGFloat slotH = slotW / targetAspect;
    if (slotH > previewArea.size.height) {
        slotH = previewArea.size.height;
        slotW = slotH * targetAspect;
    }
    NSRect slot = NSIntegralRect(NSMakeRect(NSMidX(previewArea) - slotW * 0.5,
                                            NSMidY(previewArea) - slotH * 0.5,
                                            MAX(1.0, slotW), MAX(1.0, slotH)));
    self.previewBezel.frame = slot;

    // Reboot Scrim fills preview bezel 100%
    NSRect bezelBounds = self.previewBezel.bounds;
    self.rebootScrimView.frame = bezelBounds;
    CGFloat spinSize = 24.0;
    self.scrimSpinner.frame = NSMakeRect(floor((bezelBounds.size.width - spinSize) * 0.5),
                                         floor(bezelBounds.size.height * 0.5 + 4.0), spinSize, spinSize);
    self.scrimLabel.frame = NSMakeRect(16.0, floor(bezelBounds.size.height * 0.5 - 24.0),
                                       MAX(0, bezelBounds.size.width - 32.0), 20.0);

    // Preview pill in top-left of bezel so it never overlaps WinPE bottom-left step bar
    [self.previewPillLabel sizeToFit];
    CGFloat pillW = 8.0 + 11.0 + 5.0 + self.previewPillLabel.frame.size.width + 9.0;
    CGFloat pillH = 20.0;
    self.previewPill.frame = NSMakeRect(10.0, MAX(10.0, bezelBounds.size.height - pillH - 10.0), pillW, pillH);
    self.previewPillIcon.frame = NSMakeRect(8.0, 4.5, 11.0, 11.0);
    self.previewPillLabel.frame = NSMakeRect(24.0, 3.0, self.previewPillLabel.frame.size.width + 2.0, 14.0);
    self.previewPill.hidden = self.scrimVisible || (slot.size.width < 220.0 || slot.size.height < 140.0);

    // Status panel internal vertical layout (vertically centered in statusArea)
    CGFloat sw = statusArea.size.width;
    CGFloat headingH = 24.0;
    CGFloat statusH = (self.statusText.length > 0) ? 32.0 : 0.0;
    CGFloat stepRowH = 26.0;
    CGFloat stepsBlockH = self.stepRows.count * stepRowH;
    CGFloat progressH = 10.0;
    CGFloat metaH = 16.0;
    CGFloat attentionH = 0.0;
    if (self.attentionVisible) {
        CGFloat textAvail = MAX(100.0, sw - 46.0);
        NSSize measured = [self.attentionLabel.cell cellSizeForBounds:NSMakeRect(0, 0, textAvail, 120.0)];
        attentionH = MAX(42.0, ceil(measured.height) + 20.0 + (self.showLogButtonVisible ? 28.0 : 0.0));
    }

    CGFloat totalH = headingH + (statusH > 0 ? 4.0 + statusH : 0.0) + 14.0 + stepsBlockH + 16.0 + progressH + 6.0 + metaH + (attentionH > 0 ? 14.0 + attentionH : 0.0);
    CGFloat containerH = MIN(statusArea.size.height, totalH);
    CGFloat containerY = floor(NSMidY(statusArea) - containerH * 0.5);
    self.statusContainer.frame = NSMakeRect(statusArea.origin.x, containerY, sw, containerH);

    // Layout from top of statusContainer downward
    CGFloat y = containerH;
    y -= headingH;
    self.headingLabel.frame = NSMakeRect(0, y, sw, headingH);

    if (statusH > 0) {
        y -= (4.0 + statusH);
        self.statusLabel.hidden = NO;
        self.statusLabel.frame = NSMakeRect(0, y, sw, statusH);
    } else {
        self.statusLabel.hidden = YES;
    }

    y -= 14.0;
    for (VIMExpressStepRowView *row in self.stepRows) {
        y -= stepRowH;
        row.frame = NSMakeRect(0, y, sw, stepRowH);
    }

    y -= (16.0 + progressH);
    self.progressBar.frame = NSMakeRect(0, y, sw, progressH);

    y -= (6.0 + metaH);
    self.metaLabel.frame = NSMakeRect(0, y, sw, metaH);

    if (self.attentionVisible && attentionH > 0) {
        y -= (14.0 + attentionH);
        self.attentionCard.frame = NSMakeRect(0, MAX(0, y), sw, attentionH);
        CGFloat cardH = self.attentionCard.bounds.size.height;
        self.attentionIcon.frame = NSMakeRect(10.0, cardH - 25.0, 15.0, 15.0);
        CGFloat labelX = 32.0;
        CGFloat labelW = MAX(40.0, sw - labelX - 10.0);
        CGFloat labelBottom = self.showLogButtonVisible ? 34.0 : 8.0;
        self.attentionLabel.frame = NSMakeRect(labelX, labelBottom, labelW, MAX(18.0, cardH - labelBottom - 9.0));
        if (self.showLogButtonVisible) {
            [self.showLogButton sizeToFit];
            self.showLogButton.frame = NSMakeRect(labelX, 7.0, MAX(76.0, self.showLogButton.frame.size.width + 8.0), 22.0);
        }
    }

    // Notify VIMSession / VIMMetalView whenever previewSlotRect changes
    if (!NSEqualRects(self.previewSlotRect, slot)) {
        self.previewSlotRect = slot;
        if (self.onPreviewSlotRectChanged) {
            self.onPreviewSlotRectChanged(slot);
        }
    }
}

@end
